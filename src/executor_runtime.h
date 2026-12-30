#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <span>
#include <thread>
#include <vector>

namespace gloin::tasks {
class Executor;

// Keys are scoped to the lifetime of their executor. Reusing a slot or starting a
// new operation on the same frame invalidates notifications for the old one.
struct Task {
    const Executor *owner = nullptr;
    size_t slot = 0;
    uint64_t generation = 0;
};
struct Wake {
    Task task;
    uint64_t operation;
};

// A generated step runs until return or suspension. On suspension it returns
// the next instruction to execute and the poller retains this turn's wake key.
struct Continuation {
    using Step = Continuation (*)(void *frame, Wake wake) noexcept;
    Step resume = nullptr;
    bool ready = false; // A buffered reply can resume on the next FIFO turn.
};

// Optional native backing for new frames. Return zeroed, free-compatible
// storage with malloc alignment, or null. The callback must not reenter.
struct FrameAllocator {
    void *context = nullptr;
    void *(*zeroed)(void *, size_t) noexcept = nullptr;
};

class Executor {
  public:
    Executor(size_t frame_slots, size_t frame_bytes, FrameAllocator allocator = {});
    ~Executor();
    Executor(const Executor &) = delete;
    Executor &operator=(const Executor &) = delete;

    // Fill the final, zeroed frame before publication. The parts are borrowed
    // only during admission. Failure leaves the queue and output untouched.
    struct Layout {
        size_t bytes, result_offset, result_bytes;
    };
    struct Part {
        size_t offset;
        std::span<const std::byte> bytes;
    };
    int32_t schedule_frame(Continuation::Step entry, Layout layout,
                           std::initializer_list<Part> parts, Task &out);
    // Native callers can also supply a complete trivially copyable frame.
    int32_t schedule(Continuation::Step entry, std::span<const std::byte> initial,
                     size_t result_bytes, Task &out, size_t result_offset = 0);
    int32_t drive_one(); // WOULD_BLOCK when no task is ready. Never waits.
    bool wake(Wake key);
    int32_t collect(Task task, std::span<std::byte> result);
    // Called only by the running step. Repeated defer sites acquire aligned
    // records in registration order and release them in reverse order.
    int32_t allocate_cleanup(size_t charge, void *&record);
    void release_cleanup(void *record, size_t charge);

  private:
    struct Slot;
    Slot *lookup(Task task);
    size_t available_slot(size_t charge) const;
    void *allocate_block(size_t charge);
    bool prepare_frame(Slot &slot, size_t charge);
    void enqueue(size_t index);

    const std::thread::id owner;
    const size_t byte_limit;
    const FrameAllocator allocator;
    std::vector<Slot> slots;
    std::vector<size_t> ready;
    size_t head = 0;
    size_t queued = 0;
    size_t used_bytes = 0;      // Includes completed tasks until collection.
    size_t allocated_bytes = 0; // Includes reusable storage in empty slots.
    size_t single_end = 0;      // First available byte in a single retained oversized frame.
    bool driving = false;
};
} // namespace gloin::tasks
