#include "executor_runtime.h"
#include "stdlib_runtime.h"
#include <cstdlib>
#include <cstring>
#include <limits>

namespace gloin::tasks {
enum class State { empty, ready, running, pending, complete };

struct Executor::Slot {
    State state = State::empty;
    uint64_t generation = 0;
    uint64_t operation = 0;
    size_t charge = 0;
    size_t result_bytes = 0;
    size_t result_offset = 0;
    std::unique_ptr<void, decltype(&std::free)> frame{nullptr, &std::free};
    Continuation::Step step = nullptr;
    int32_t status = GLOIN_STD_OK;
};

Executor::Executor(size_t frame_slots, size_t frame_bytes, FrameAllocator backing)
    : owner(std::this_thread::get_id()), byte_limit(frame_bytes), allocator(backing),
      slots(frame_slots), ready(frame_slots) {}

Executor::~Executor() {
    if (owner != std::this_thread::get_id() || used_bytes)
        std::abort(); // The driver must collect every live frame before teardown.
}

Executor::Slot *Executor::lookup(Task task) {
    if (task.owner != this || task.slot >= slots.size())
        return nullptr;
    auto &slot = slots[task.slot];
    return slot.state != State::empty && slot.generation == task.generation ? &slot : nullptr;
}

size_t Executor::available_slot(size_t charge) const {
    size_t spare = slots.size();
    size_t unseen = allocated_bytes - used_bytes;
    for (size_t i = 0; i < slots.size(); ++i) {
        const auto &slot = slots[i];
        if (slot.state != State::empty || slot.generation == UINT64_MAX)
            continue;
        // An exact match keeps all remaining bytes available to other tasks.
        if (slot.charge == charge)
            return i;
        if (spare == slots.size() || !slot.frame)
            spare = i;
        unseen -= slot.charge;
        if (unseen < charge && !slots[spare].frame)
            break; // No possible match. Preserve the other sizes.
    }
    return spare;
}

void *Executor::allocate_block(size_t charge) {
    // Both admission and loop cleanup may reclaim idle blocks, never live ones.
    if (allocated_bytes > byte_limit - charge) {
        for (auto &idle : slots) {
            if (idle.state != State::empty || !idle.frame)
                continue;
            allocated_bytes -= idle.charge;
            idle.frame.reset();
            idle.charge = 0;
            if (allocated_bytes <= byte_limit - charge)
                break;
        }
    }
    auto *block =
        allocator.zeroed ? allocator.zeroed(allocator.context, charge) : std::calloc(1, charge);
    if (block)
        allocated_bytes += charge;
    return block;
}

bool Executor::prepare_frame(Slot &slot, size_t charge) {
    // A lone slot can also use its spare tail for loop cleanup records.
    if (slots.size() == 1)
        single_end = charge;
    if (slot.charge == charge || (slots.size() == 1 && slot.charge > charge)) {
        std::memset(slot.frame.get(), 0, charge);
        return true;
    }

    allocated_bytes -= slot.charge;
    slot.frame.reset();
    slot.charge = 0;
    slot.frame.reset(allocate_block(charge));
    if (!slot.frame)
        return false;
    slot.charge = charge;
    return true;
}

int32_t Executor::allocate_cleanup(size_t charge, void *&record) {
    if (owner != std::this_thread::get_id() || !driving || !charge ||
        charge % alignof(std::max_align_t))
        return GLOIN_STD_INVALID;
    if (slots.size() == 1 && charge <= slots.front().charge - single_end) {
        record = static_cast<std::byte *>(slots.front().frame.get()) + single_end;
        single_end += charge;
        return GLOIN_STD_OK;
    }
    if (charge > byte_limit - used_bytes)
        return GLOIN_STD_WOULD_BLOCK;
    auto *block = allocate_block(charge);
    if (!block)
        return GLOIN_STD_NO_MEMORY;
    used_bytes += charge;
    record = block;
    return GLOIN_STD_OK;
}

void Executor::release_cleanup(void *record, size_t charge) {
    if (owner != std::this_thread::get_id() || !driving || !record || !charge ||
        charge % alignof(std::max_align_t) || charge > used_bytes)
        std::abort();
    if (slots.size() == 1 && single_end >= charge &&
        record == static_cast<std::byte *>(slots.front().frame.get()) + (single_end - charge)) {
        single_end -= charge;
        return;
    }
    std::free(record);
    used_bytes -= charge;
    allocated_bytes -= charge;
}

void Executor::enqueue(size_t index) {
    // One preallocated queue entry per slot. Only admission and pending -> ready enqueue.
    ready[(head + queued) % ready.size()] = index;
    ++queued;
    slots[index].state = State::ready;
}

int32_t Executor::schedule(Continuation::Step entry, std::span<const std::byte> initial,
                           size_t result_bytes, Task &out, size_t result_offset) {
    return schedule_frame(entry, {initial.size(), result_offset, result_bytes}, {{0, initial}},
                          out);
}

int32_t Executor::schedule_frame(Continuation::Step entry, Layout layout,
                                 std::initializer_list<Part> parts, Task &out) {
    auto fits = [&](size_t offset, size_t length) {
        return offset <= layout.bytes && length <= layout.bytes - offset;
    };
    if (owner != std::this_thread::get_id() || !entry ||
        !fits(layout.result_offset, layout.result_bytes))
        return GLOIN_STD_INVALID;
    for (const auto &part : parts)
        if (!fits(part.offset, part.bytes.size()))
            return GLOIN_STD_INVALID;
    constexpr size_t alignment = alignof(std::max_align_t);
    if (layout.bytes > std::numeric_limits<size_t>::max() - (alignment - 1))
        return GLOIN_STD_OVERFLOW;
    const size_t charge =
        layout.bytes ? (layout.bytes + alignment - 1) / alignment * alignment : alignment;
    if (charge > byte_limit - used_bytes)
        return GLOIN_STD_WOULD_BLOCK;
    const size_t i = available_slot(charge);
    if (i == slots.size())
        return GLOIN_STD_WOULD_BLOCK;
    auto &slot = slots[i];
    if (!prepare_frame(slot, charge))
        return GLOIN_STD_NO_MEMORY;
    auto *frame = static_cast<std::byte *>(slot.frame.get());
    for (const auto &part : parts)
        if (!part.bytes.empty())
            std::memcpy(frame + part.offset, part.bytes.data(), part.bytes.size());
    slot.result_bytes = layout.result_bytes;
    slot.result_offset = layout.result_offset;
    slot.step = entry;
    slot.status = GLOIN_STD_OK;
    slot.operation = 0;
    ++slot.generation;
    used_bytes += slot.charge;
    enqueue(i);
    out = {this, i, slot.generation};
    return GLOIN_STD_OK;
}

int32_t Executor::drive_one() {
    if (owner != std::this_thread::get_id())
        return GLOIN_STD_INVALID;
    if (driving)
        return GLOIN_STD_IN_PROGRESS;
    if (!queued)
        return GLOIN_STD_WOULD_BLOCK;
    const size_t index = ready[head];
    head = (head + 1) % ready.size();
    --queued;
    auto &slot = slots[index];
    if (slot.operation == UINT64_MAX) {
        slot.state = State::complete;
        slot.status = GLOIN_STD_OVERFLOW;
        return GLOIN_STD_OK;
    }
    driving = true;
    slot.state = State::running;
    Wake key{{this, index, slot.generation}, ++slot.operation};
    auto next = slot.step(slot.frame.get(), key);
    slot.step = next.resume;
    slot.state = slot.step ? State::pending : State::complete;
    if (next.ready && slot.step)
        enqueue(index);
    driving = false;
    return GLOIN_STD_OK;
}

bool Executor::wake(Wake key) {
    if (owner != std::this_thread::get_id())
        return false;
    auto *slot = lookup(key.task);
    if (!slot || slot->state != State::pending || slot->operation != key.operation)
        return false;
    enqueue(key.task.slot);
    return true;
}

int32_t Executor::collect(Task task, std::span<std::byte> result) {
    if (owner != std::this_thread::get_id())
        return GLOIN_STD_INVALID;
    auto *slot = lookup(task);
    if (!slot || result.size() != slot->result_bytes)
        return GLOIN_STD_INVALID;
    if (slot->state != State::complete)
        return GLOIN_STD_IN_PROGRESS;
    if (slot->status == GLOIN_STD_OK && !result.empty())
        std::memcpy(result.data(),
                    static_cast<const std::byte *>(slot->frame.get()) + slot->result_offset,
                    result.size());
    // Reuse advances the generation and clears the new task's aligned range.
    used_bytes -= slot->charge;
    slot->state = State::empty;
    return slot->status;
}
} // namespace gloin::tasks
