#include "deferred_readiness.h"
#include "deferred_runtime.h"
#include "executor_runtime.h"
#include "net_runtime.h"
#include "stdlib_runtime.h"
#include "time_runtime.h"
#include "time_runtime_internal.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {
using namespace gloin::tasks;
struct Peer {
    int sockets[2]{-1, -1};
    ~Peer() {
        for (int fd : sockets)
            if (fd >= 0)
                close(fd);
    }
};

struct Observation {
    std::thread::id driver = std::this_thread::get_id();
    std::string order;
    Wake pending{};
    void record(char event) {
        EXPECT_EQ(std::this_thread::get_id(), driver);
        order.push_back(event);
    }
};

struct Frame {
    int result;
    int fd;
    Observation *observed; // Test instrumentation owned by the driver for the entire run.
};

Continuation resume_read(void *storage, Wake) noexcept {
    auto &frame = *static_cast<Frame *>(storage);
    frame.observed->record('R');
    unsigned char byte = 0;
    EXPECT_EQ(recv(frame.fd, &byte, 1, MSG_DONTWAIT), 1);
    frame.result += byte;
    return {};
}

Continuation start_read(void *storage, Wake key) noexcept {
    auto &frame = *static_cast<Frame *>(storage);
    frame.observed->record('A');
    unsigned char byte = 0;
    auto count = recv(frame.fd, &byte, 1, MSG_DONTWAIT);
    const int reason = errno;
    EXPECT_EQ(count, -1);
    EXPECT_TRUE(reason == EAGAIN || reason == EWOULDBLOCK);
    ++frame.result;
    frame.observed->pending = key;
    return {resume_read};
}

Continuation marker(void *storage, Wake) noexcept {
    auto &frame = *static_cast<Frame *>(storage);
    frame.observed->record('B');
    frame.result = 7;
    return {};
}
} // namespace

TEST(ExecutorRuntimeTest, PendingReaderLetsMarkerFinishOnTheDriverThread) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    Observation observed;
    Frame frame{10, peer.sockets[0], &observed};
    const auto initial = std::as_bytes(std::span(&frame, 1));
    Executor exec(2, 2 * sizeof(Frame) + 2 * alignof(std::max_align_t));
    Task reader, other;
    int result = -1;
    auto output = std::as_writable_bytes(std::span(&result, 1));
    ASSERT_EQ(exec.schedule(start_read, initial, sizeof(result), reader), GLOIN_STD_OK);
    ASSERT_EQ(exec.schedule(marker, initial, sizeof(result), other), GLOIN_STD_OK);
    frame.result = -100;
    EXPECT_TRUE(observed.order.empty());

    EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(observed.order, "A");
    EXPECT_EQ(exec.collect(reader, output), GLOIN_STD_IN_PROGRESS);
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(other, output), GLOIN_STD_OK);
    EXPECT_EQ(result, 7);
    EXPECT_EQ(observed.order, "AB");
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_WOULD_BLOCK);

    // Only now can the suspended operation become readable.
    const unsigned char byte = 31;
    ASSERT_EQ(send(peer.sockets[1], &byte, 1, 0), 1);
    int32_t ready = 0, error = 0;
    ASSERT_EQ(gloin_net_wait(frame.fd, 1, 0, &ready, &error), GLOIN_STD_OK);
    ASSERT_EQ(ready, 1);
    EXPECT_TRUE(exec.wake(observed.pending));
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(reader, output), GLOIN_STD_OK);
    EXPECT_EQ(result, 42);
    EXPECT_EQ(observed.order, "ABR");
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_WOULD_BLOCK);
}

TEST(ExecutorRuntimeTest, SlotsAndAlignedBytesStayChargedUntilCollection) {
    constexpr size_t unit = alignof(std::max_align_t);
    auto finish = [](void *, Wake) noexcept -> Continuation { return {}; };
    std::byte value{42};
    auto bytes = std::span(&value, 1);
    Task task;
    Executor zero_slots(0, unit), too_small(1, unit - 1);
    EXPECT_EQ(zero_slots.schedule(finish, bytes, 1, task), GLOIN_STD_WOULD_BLOCK);
    EXPECT_EQ(too_small.schedule(finish, bytes, 1, task), GLOIN_STD_WOULD_BLOCK);

    // Each executor runs out of a different resource on its second admission.
    Executor slot_limited(1, 2 * unit), byte_limited(2, unit);
    for (auto *exec : {&slot_limited, &byte_limited}) {
        ASSERT_EQ(exec->schedule(finish, bytes, 1, task), GLOIN_STD_OK);
        Task original = task;
        EXPECT_EQ(exec->schedule(finish, bytes, 1, task), GLOIN_STD_WOULD_BLOCK);
        ASSERT_EQ(exec->drive_one(), GLOIN_STD_OK);
        EXPECT_EQ(exec->collect(task, {}), GLOIN_STD_INVALID);
        EXPECT_EQ(exec->schedule(finish, bytes, 1, task), GLOIN_STD_WOULD_BLOCK);
        value = std::byte{0};
        EXPECT_EQ(exec->collect(task, bytes), GLOIN_STD_OK);
        EXPECT_EQ(value, std::byte{42});
        EXPECT_EQ(exec->collect(original, bytes), GLOIN_STD_INVALID);

        ASSERT_EQ(exec->schedule(finish, {}, 0, task), GLOIN_STD_OK);
        EXPECT_EQ(exec->drive_one(), GLOIN_STD_OK);
        EXPECT_EQ(exec->collect(task, {}), GLOIN_STD_OK);
    }
}

namespace {
struct FrameProbe {
    size_t calls = 0;
    size_t bytes = 0;
    bool fail = false;
    std::byte *frame = nullptr;

    FrameAllocator allocator() {
        return {this, [](void *context, size_t size) noexcept -> void * {
                    auto &probe = *static_cast<FrameProbe *>(context);
                    ++probe.calls;
                    probe.bytes = size;
                    probe.frame =
                        probe.fail ? nullptr : static_cast<std::byte *>(std::calloc(1, size));
                    return probe.frame;
                }};
    }
};

constexpr size_t unit = alignof(std::max_align_t);
} // namespace

TEST(ExecutorRuntimeTest, DeferredAdmissionReusesOneZeroedFrameAndCapturesArguments) {
    // Both the arguments and saved bytes need padding. The final unit holds the result.
    constexpr size_t saved_bytes = 16383;
    constexpr size_t charge = 4 * unit + 16384;
    FrameProbe probe;
    Driver driver({2, charge, 0, probe.allocator()});
    std::array<uint8_t, unit + 1> args{};
    args.front() = 19;
    args.back() = 23;
    auto step = [](const void *input, void *out, void *saved, IoRequest *,
                   const IoReply *) -> int32_t {
        const auto *bytes = static_cast<const uint8_t *>(input);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(input) % unit, 0u);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(saved) % unit, 0u);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(out) % unit, 0u);
        auto *scratch = static_cast<uint8_t *>(saved);
        EXPECT_TRUE(std::all_of(scratch, scratch + saved_bytes, [](uint8_t b) { return b == 0; }));
        scratch[saved_bytes - 1] = 77;
        *static_cast<int *>(out) = bytes[0] + bytes[unit];
        return step_complete;
    };
    for (size_t attempt = 1; attempt <= 2; ++attempt) {
        gloin::workers::Launch launch{};
        driver.schedule(&launch, step, args.data(), args.size(), saved_bytes, sizeof(int));
        ASSERT_FALSE(launch.failed);
        EXPECT_EQ(probe.calls, 1u);
        EXPECT_EQ(probe.bytes, charge);
        // The final allocation already owns the capture, with zero padding,
        // fresh saved storage and a zeroed result, before the first turn.
        EXPECT_NE(probe.frame, nullptr);
        if (probe.frame && probe.bytes == charge) {
            EXPECT_EQ(probe.frame[unit], std::byte{19});
            EXPECT_EQ(probe.frame[2 * unit], std::byte{23});
            EXPECT_TRUE(std::all_of(probe.frame + 2 * unit + 1, probe.frame + charge,
                                    [](std::byte b) { return b == std::byte{}; }));
        }
        args.front() = 0;
        gloin::workers::Launch blocked{};
        driver.schedule(&blocked, step, args.data(), args.size(), saved_bytes, sizeof(int));
        EXPECT_TRUE(blocked.failed);
        EXPECT_EQ(blocked.code, GLOIN_STD_WOULD_BLOCK);
        EXPECT_EQ(blocked.handle, nullptr);
        EXPECT_EQ(probe.calls, 1u);
        int result = 0;
        driver.join(launch.handle, &result, sizeof(result));
        EXPECT_EQ(result, 42);
        EXPECT_TRUE(driver.empty());
        args.front() = 19;
        probe.fail = true; // A second allocation would fail.
    }
}

TEST(ExecutorRuntimeTest, CollectedFramesMatchByAlignedSizeAndClearThePreviousLayout) {
    FrameProbe probe;
    Executor exec(2, 3 * unit, probe.allocator());
    auto finish = [](void *, Wake) noexcept -> Continuation { return {}; };
    std::array<std::byte, 2 * unit> dirty;
    dirty.fill(std::byte{91});
    Task task;
    // Alternate layouts in a single-task loop. Both sizes fit in the executor.
    for (size_t size : {unit, 2 * unit}) {
        ASSERT_EQ(exec.schedule(finish, std::span(dirty).first(size), 0, task), GLOIN_STD_OK);
        ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
        ASSERT_EQ(exec.collect(task, {}), GLOIN_STD_OK);
    }
    EXPECT_EQ(probe.calls, 2u);
    probe.fail = true;
    for (size_t size : {2 * unit, unit}) {
        std::array<std::byte, 2 * unit> result;
        result.fill(std::byte{13});
        // A shorter layout has the same aligned charge as its predecessor.
        const auto count = size - 1;
        ASSERT_EQ(exec.schedule_frame(finish, {count, 0, count}, {}, task), GLOIN_STD_OK);
        ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
        ASSERT_EQ(exec.collect(task, std::span(result).first(count)), GLOIN_STD_OK);
        EXPECT_TRUE(std::all_of(result.begin(), result.begin() + count,
                                [](std::byte b) { return b == std::byte{}; }));
        EXPECT_EQ(result[count], std::byte{13});
    }
    EXPECT_EQ(probe.calls, 2u);
}

TEST(ExecutorRuntimeTest, SingleSlotReusesItsLargestFrameAndClearsReexposedBytes) {
    FrameProbe probe;
    Executor exec(1, 4 * unit, probe.allocator());
    auto finish = [](void *, Wake) noexcept -> Continuation { return {}; };
    std::array<std::byte, 4 * unit> bytes;
    bytes.fill(std::byte{91});
    Task task;
    ASSERT_EQ(exec.schedule(finish, std::span(bytes).first(unit), 0, task), GLOIN_STD_OK);
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    ASSERT_EQ(exec.collect(task, {}), GLOIN_STD_OK);
    ASSERT_EQ(exec.schedule(finish, bytes, 0, task), GLOIN_STD_OK);
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    ASSERT_EQ(exec.collect(task, {}), GLOIN_STD_OK);
    EXPECT_EQ(probe.calls, 2u);
    probe.fail = true;
    for (size_t size : {unit, size_t{0}, 3 * unit, 4 * unit}) {
        ASSERT_EQ(exec.schedule_frame(finish, {size, 0, size}, {}, task), GLOIN_STD_OK);
        EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
        auto result = std::span(bytes).first(size);
        EXPECT_EQ(exec.collect(task, result), GLOIN_STD_OK);
        EXPECT_TRUE(std::all_of(result.begin(), result.end(),
                                [](std::byte b) { return b == std::byte{}; }));
    }
    EXPECT_EQ(probe.calls, 2u);
}

TEST(ExecutorRuntimeTest, IdleFramesYieldBudgetWithoutDisturbingUncollectedTasks) {
    FrameProbe probe;
    Executor exec(3, 6 * unit, probe.allocator());
    auto finish = [](void *, Wake) noexcept -> Continuation { return {}; };
    Task small, medium, live;
    std::byte value{42};
    auto bytes = std::span(&value, 1);
    ASSERT_EQ(exec.schedule_frame(finish, {unit, 0, 0}, {}, small), GLOIN_STD_OK);
    ASSERT_EQ(exec.schedule_frame(finish, {2 * unit, 0, 0}, {}, medium), GLOIN_STD_OK);
    ASSERT_EQ(exec.schedule_frame(finish, {3 * unit, 0, 1}, {{0, bytes}}, live), GLOIN_STD_OK);
    for (int i = 0; i < 3; ++i)
        ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(small, {}), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(medium, {}), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(live, {}), GLOIN_STD_INVALID);
    Task replacement = live;
    EXPECT_EQ(exec.schedule_frame(finish, {3 * unit + 1, 0, 0}, {}, replacement),
              GLOIN_STD_WOULD_BLOCK);
    EXPECT_EQ(probe.calls, 3u);
    // The only block of the right size is still live. The idle pair must
    // yield all its storage to fit a second block of that size.
    probe.fail = true;
    EXPECT_EQ(exec.schedule_frame(finish, {3 * unit, 0, 0}, {}, replacement), GLOIN_STD_NO_MEMORY);
    EXPECT_EQ(replacement.slot, live.slot);
    EXPECT_EQ(replacement.generation, live.generation);
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_WOULD_BLOCK);
    probe.fail = false;
    ASSERT_EQ(exec.schedule_frame(finish, {3 * unit, 0, 0}, {}, replacement), GLOIN_STD_OK);
    EXPECT_EQ(probe.calls, 5u);
    value = std::byte{};
    EXPECT_EQ(exec.collect(live, bytes), GLOIN_STD_OK);
    EXPECT_EQ(value, std::byte{42});
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(replacement, {}), GLOIN_STD_OK);
    // Neither of the original idle blocks could have remained within budget.
    ASSERT_EQ(exec.schedule_frame(finish, {unit, 0, 0}, {}, small), GLOIN_STD_OK);
    ASSERT_EQ(exec.schedule_frame(finish, {2 * unit, 0, 0}, {}, medium), GLOIN_STD_OK);
    EXPECT_EQ(probe.calls, 7u);
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(small, {}), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(medium, {}), GLOIN_STD_OK);
}

TEST(ExecutorRuntimeTest, LoopCleanupSharesFrameBudgetAndReleasesInReverseOrder) {
    // Prime the cache with a large task. A single slot can use its spare tail.
    // With two slots the idle block must yield to the live task's cleanup.
    for (size_t slots : {1, 2}) {
        SCOPED_TRACE(slots);
        FrameProbe probe;
        Driver driver({slots, 6 * unit, 0, probe.allocator()});
        auto finish = [](const void *, void *, void *, IoRequest *, const IoReply *) -> int32_t {
            return step_complete;
        };
        auto step = [](const void *, void *, void *, IoRequest *, const IoReply *) -> int32_t {
            gloin::workers::Launch a{}, b{}, extra{};
            gloin_task_defer_alloc(&a, unit);
            gloin_task_defer_alloc(&b, 3 * unit);
            EXPECT_EQ(a.failed, 0);
            EXPECT_EQ(b.failed, 0);
            EXPECT_NE(a.handle, b.handle);
            gloin_task_defer_alloc(&extra, unit);
            EXPECT_TRUE(extra.failed);
            EXPECT_EQ(extra.code, GLOIN_STD_WOULD_BLOCK);
            gloin_task_defer_free(b.handle, 3 * unit);
            gloin_task_defer_free(a.handle, unit);
            return step_complete;
        };
        int out = 0;
        gloin::workers::Launch task{};
        driver.schedule(&task, finish, nullptr, 0, 4 * unit, sizeof(out));
        ASSERT_FALSE(task.failed);
        driver.join(task.handle, &out, sizeof(out));
        for (int i = 0; i < 2; ++i) {
            driver.schedule(&task, step, nullptr, 0, 0, sizeof(out));
            ASSERT_FALSE(task.failed);
            driver.join(task.handle, &out, sizeof(out));
        }
        EXPECT_EQ(probe.calls, slots == 1 ? 1u : 6u);
    }
}

TEST(ExecutorRuntimeTest, LoopCleanupAllocationFailureLeavesTheBudgetAvailable) {
    FrameProbe probe;
    Driver driver({1, 3 * unit, 0, probe.allocator()});
    auto step = [](const void *, void *out, void *, IoRequest *, const IoReply *) -> int32_t {
        gloin::workers::Launch node{};
        gloin_task_defer_alloc(&node, unit);
        *static_cast<int *>(out) = node.code;
        if (!node.failed)
            gloin_task_defer_free(node.handle, unit);
        return step_complete;
    };
    for (bool fail : {true, false}) {
        int out = -1;
        gloin::workers::Launch task{};
        driver.schedule(&task, step, nullptr, 0, 0, sizeof(out));
        ASSERT_FALSE(task.failed);
        probe.fail = fail;
        driver.join(task.handle, &out, sizeof(out));
        EXPECT_EQ(out, fail ? GLOIN_STD_NO_MEMORY : GLOIN_STD_OK);
    }
}

TEST(ExecutorRuntimeTest, DeferredAdmissionFailureKeepsTheSlotAndBudgetAvailable) {
    FrameProbe probe;
    Driver driver({1, 2 * unit, 0, probe.allocator()});
    auto step = [](const void *, void *out, void *, IoRequest *, const IoReply *) -> int32_t {
        *static_cast<int *>(out) = 42;
        return step_complete;
    };
    gloin::workers::Launch launch{};
    driver.schedule(&launch, nullptr, nullptr, 0, 0, sizeof(int));
    EXPECT_TRUE(launch.failed);
    EXPECT_EQ(launch.code, GLOIN_STD_INVALID);
    driver.schedule(&launch, step, nullptr, 1, 0, sizeof(int));
    EXPECT_TRUE(launch.failed);
    EXPECT_EQ(launch.code, GLOIN_STD_INVALID);
    driver.schedule(&launch, step, nullptr, 0, SIZE_MAX, sizeof(int));
    EXPECT_TRUE(launch.failed);
    EXPECT_EQ(launch.code, GLOIN_STD_WOULD_BLOCK);
    EXPECT_EQ(probe.calls, 0u);
    probe.fail = true;
    driver.schedule(&launch, step, nullptr, 0, 0, sizeof(int));
    EXPECT_TRUE(launch.failed);
    EXPECT_EQ(launch.code, GLOIN_STD_NO_MEMORY);
    EXPECT_EQ(launch.handle, nullptr);
    EXPECT_EQ(probe.calls, 1u);
    EXPECT_TRUE(driver.empty());
    probe.fail = false;
    driver.schedule(&launch, step, nullptr, 0, 0, sizeof(int));
    ASSERT_FALSE(launch.failed);
    EXPECT_EQ(probe.calls, 2u);
    int result = 0;
    driver.join(launch.handle, &result, sizeof(result));
    EXPECT_EQ(result, 42);
    EXPECT_TRUE(driver.empty());
}

TEST(ExecutorRuntimeTest, AdmissionValidatesAllRangesBeforeAllocationOrPublication) {
    FrameProbe probe;
    Executor exec(1, unit, probe.allocator());
    auto finish = [](void *, Wake) noexcept -> Continuation { return {}; };
    Task task{&exec, 7, 9};
    std::byte byte{73};
    auto bytes = std::span(&byte, 1);
    EXPECT_EQ(exec.schedule_frame(finish, {unit, unit, 1}, {}, task), GLOIN_STD_INVALID);
    EXPECT_EQ(exec.schedule_frame(finish, {unit, 0, 1}, {{0, bytes}, {unit, bytes}}, task),
              GLOIN_STD_INVALID);
    EXPECT_EQ(exec.schedule_frame(finish, {unit, 0, 1}, {{SIZE_MAX, bytes}}, task),
              GLOIN_STD_INVALID);
    EXPECT_EQ(exec.schedule_frame(finish, {SIZE_MAX, 0, 0}, {}, task), GLOIN_STD_OVERFLOW);
    EXPECT_EQ(task.slot, 7u);
    EXPECT_EQ(task.generation, 9u);
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_WOULD_BLOCK);
    EXPECT_EQ(probe.calls, 0u);
    ASSERT_EQ(exec.schedule_frame(finish, {unit, unit - 1, 1}, {{unit - 1, bytes}}, task),
              GLOIN_STD_OK);
    byte = std::byte{};
    EXPECT_EQ(probe.calls, 1u);
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(task, bytes), GLOIN_STD_OK);
    EXPECT_EQ(byte, std::byte{73});
}

namespace {
struct RetryFrame {
    Executor *driver;
    Wake *key;
    int remaining;
};
Continuation retry(void *storage, Wake current) noexcept {
    auto &frame = *static_cast<RetryFrame *>(storage);
    *frame.key = current;
    EXPECT_EQ(frame.driver->drive_one(), GLOIN_STD_IN_PROGRESS);
    return {--frame.remaining ? retry : nullptr};
}
} // namespace

TEST(ExecutorRuntimeTest, WakeBelongsToOneSuspensionOfOneTask) {
    Executor exec(1, 128), foreign(1, 128);
    Wake key{}, foreign_key{};
    RetryFrame frame{&exec, &key, 3}, foreign_frame{&foreign, &foreign_key, 2};
    Task task;
    const auto initial = std::as_bytes(std::span(&frame, 1));
    ASSERT_EQ(exec.schedule(retry, initial, 0, task), GLOIN_STD_OK);
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    Wake first = key;
    Task foreign_task;
    ASSERT_EQ(foreign.schedule(retry, std::as_bytes(std::span(&foreign_frame, 1)), 0, foreign_task),
              GLOIN_STD_OK);
    ASSERT_EQ(foreign.drive_one(), GLOIN_STD_OK);
    EXPECT_FALSE(foreign.wake(first));
    EXPECT_TRUE(foreign.wake(foreign_key));
    EXPECT_EQ(foreign.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(foreign.collect(task, {}), GLOIN_STD_INVALID);
    EXPECT_EQ(foreign.collect(foreign_task, {}), GLOIN_STD_OK);
    std::thread other([&] {
        EXPECT_FALSE(exec.wake(first));
        EXPECT_EQ(exec.drive_one(), GLOIN_STD_INVALID);
        EXPECT_EQ(exec.collect(task, {}), GLOIN_STD_INVALID);
    });
    other.join();
    EXPECT_TRUE(exec.wake(first));
    EXPECT_FALSE(exec.wake(first));
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_FALSE(exec.wake(first));
    EXPECT_EQ(exec.drive_one(), GLOIN_STD_WOULD_BLOCK);
    EXPECT_TRUE(exec.wake(key));
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(task, {}), GLOIN_STD_OK);

    // The same executor slot and the same first operation now belong to a new task.
    Task replacement;
    ASSERT_EQ(exec.schedule(retry, initial, 0, replacement), GLOIN_STD_OK);
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_FALSE(exec.wake(first));
    EXPECT_EQ(exec.collect(task, {}), GLOIN_STD_INVALID);
    EXPECT_TRUE(exec.wake(key));
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_TRUE(exec.wake(key));
    ASSERT_EQ(exec.drive_one(), GLOIN_STD_OK);
    EXPECT_EQ(exec.collect(replacement, {}), GLOIN_STD_OK);
}

TEST(ExecutorRuntimeTest, PersistentReadinessKeepsTheOppositeDirectionAndBufferedEOF) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    const int fd = peer.sockets[0];
    Readiness queue;
    Readiness::Batch events;
    constexpr unsigned both = Readiness::read | Readiness::write;
    ASSERT_EQ(queue.update(fd, 71, 0, Readiness::read), 0);
    EXPECT_EQ(queue.wait(events, 0), 0);
    ASSERT_EQ(queue.update(fd, 71, Readiness::read, both), 0);
    ASSERT_EQ(queue.wait(events, 1000), 1);
    EXPECT_EQ(events[0].key, 71u);
    EXPECT_EQ(events[0].directions, Readiness::write);
    EXPECT_EQ(events[0].error, 0);
    ASSERT_EQ(queue.update(fd, 71, both, Readiness::read), 0);
    EXPECT_EQ(queue.wait(events, 0), 0);
    ASSERT_EQ(send(peer.sockets[1], "x", 1, 0), 1);
    ASSERT_EQ(shutdown(peer.sockets[1], SHUT_WR), 0);
    // Both the unread byte and the subsequent EOF stay observable until removal.
    for (int expected : {1, 0}) {
        ASSERT_EQ(queue.wait(events, 1000), 1);
        EXPECT_EQ(events[0].key, 71u);
        EXPECT_EQ(events[0].directions, Readiness::read);
        EXPECT_EQ(events[0].error, 0);
        char byte;
        EXPECT_EQ(recv(fd, &byte, 1, MSG_DONTWAIT), expected);
    }
    ASSERT_EQ(queue.update(fd, 71, Readiness::read, 0), 0);
    EXPECT_EQ(queue.wait(events, 0), 0);
}

TEST(ExecutorRuntimeTest, RemovingQueuedReadinessRetiresTheOldKey) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    const int fd = peer.sockets[0];
    Readiness queue;
    Readiness::Batch events;
    ASSERT_EQ(queue.update(fd, 81, 0, Readiness::read), 0);
    ASSERT_EQ(send(peer.sockets[1], "a", 1, 0), 1);
    ASSERT_EQ(queue.update(fd, 81, Readiness::read, 0), 0);
    ASSERT_EQ(queue.update(fd, 82, 0, Readiness::read), 0);
    ASSERT_EQ(queue.wait(events, 1000), 1);
    EXPECT_EQ(events[0].key, 82u);
    EXPECT_EQ(events[0].directions, Readiness::read);
    // No edge was consumed. The original byte must still be readable.
    ASSERT_EQ(queue.wait(events, 0), 1);
    EXPECT_EQ(events[0].key, 82u);
    queue.reset();
    ASSERT_EQ(queue.update(fd, 83, 0, Readiness::write), 0);
    ASSERT_EQ(queue.wait(events, 1000), 1);
    EXPECT_EQ(events[0].key, 83u);
    EXPECT_EQ(events[0].directions, Readiness::write);
}

TEST(ExecutorRuntimeTest, GeneratedStepBridgeCopiesCompletionAndResumesPendingRead) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    Driver driver(2, 256, std::exchange(peer.sockets[0], -1));
    uint64_t key = driver.connection_key();
    auto reader = [](const void *args, void *result, void *saved, IoRequest *request,
                     const IoReply *reply) -> int32_t {
        if (!reply) {
            *request = {*static_cast<const uint64_t *>(args), 0, UINT64_MAX};
            *static_cast<int *>(saved) = 11;
            return 1;
        }
        EXPECT_FALSE(reply->failed);
        EXPECT_EQ(reply->value.count, 1u);
        *static_cast<int *>(result) = *static_cast<int *>(saved) + reply->value.bytes[0];
        return 0;
    };
    auto marker_step = [](const void *, void *result, void *, IoRequest *,
                          const IoReply *) -> int32_t {
        *static_cast<int *>(result) = 7;
        return 0;
    };
    gloin::workers::Launch a{}, b{};
    // Copying the source facade does not borrow the executor it represents.
    const uint8_t copied = *static_cast<const uint8_t *>(driver.reference());
    gloin_task_schedule(&a, &copied, reader, &key, sizeof(key), sizeof(int), sizeof(int));
    ASSERT_TRUE(a.failed);
    EXPECT_EQ(a.code, GLOIN_STD_INVALID);
    gloin_task_schedule(&a, driver.reference(), reader, &key, sizeof(key), sizeof(int),
                        sizeof(int));
    gloin_task_schedule(&b, driver.reference(), marker_step, nullptr, 0, 0, sizeof(int));
    ASSERT_FALSE(a.failed);
    ASSERT_FALSE(b.failed);
    int value = 0;
    gloin_task_join(driver.reference(), b.handle, &value, sizeof(value));
    EXPECT_EQ(value, 7);
    unsigned char byte = 31;
    ASSERT_EQ(send(peer.sockets[1], &byte, 1, 0), 1);
    gloin_task_join(driver.reference(), a.handle, &value, sizeof(value));
    EXPECT_EQ(value, 42);
}

namespace {
int32_t read_byte(const void *args, void *out, void *, IoRequest *req, const IoReply *reply) {
    if (!reply) {
        *req = *static_cast<const IoRequest *>(args);
        return step_read;
    }
    *static_cast<int *>(out) = reply->failed ? -reply->code : reply->value.bytes[0];
    return step_complete;
}
} // namespace

TEST(ExecutorRuntimeTest, ReadsRemainIndependentAcrossConnectionSlots) {
    Peer first, second;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, first.sockets), 0);
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, second.sockets), 0);
    Driver driver(Driver::Limits{3, 512, 2});
    uint64_t a = 0, b = 0, extra = 0;
    ASSERT_EQ(driver.attach(std::exchange(first.sockets[0], -1), a), GLOIN_STD_OK);
    ASSERT_EQ(driver.attach(std::exchange(second.sockets[0], -1), b), GLOIN_STD_OK);
    EXPECT_EQ(driver.attach(first.sockets[1], extra), GLOIN_STD_WOULD_BLOCK);
    uint64_t start = 0;
    int32_t os = 0;
    ASSERT_EQ(gloin_time_monotonic(&start, &os), GLOIN_STD_OK);
    IoRequest read_a{a, start, start + 5000000000}, read_b{b, read_a.start, read_a.end};
    gloin::workers::Launch left{}, right{}, duplicate{};
    driver.schedule(&left, read_byte, &read_a, sizeof(read_a), 0, sizeof(int));
    driver.schedule(&right, read_byte, &read_b, sizeof(read_b), 0, sizeof(int));
    driver.schedule(&duplicate, read_byte, &read_a, sizeof(read_a), 0, sizeof(int));
    ASSERT_FALSE(left.failed || right.failed || duplicate.failed);
    int value;
    driver.join(duplicate.handle, &value, sizeof(value));
    EXPECT_EQ(value, -GLOIN_STD_IN_PROGRESS);
    ASSERT_EQ(send(second.sockets[1], "B", 1, 0), 1);
    driver.join(right.handle, &value, sizeof(value));
    EXPECT_EQ(value, 'B');
    EXPECT_EQ(driver.close_connection(b), GLOIN_STD_OK);
    EXPECT_EQ(driver.close_connection(a), GLOIN_STD_OK);
    driver.join(left.handle, &value, sizeof(value));
    EXPECT_EQ(value, -GLOIN_STD_CLOSED);
    ASSERT_EQ(driver.attach(std::exchange(second.sockets[1], -1), extra), GLOIN_STD_OK);
    EXPECT_NE(extra, b);
    EXPECT_EQ(driver.close_connection(b), GLOIN_STD_CLOSED);
    EXPECT_EQ(driver.close_connection(extra), GLOIN_STD_OK);
    EXPECT_EQ(driver.close_connection(a), GLOIN_STD_CLOSED);
    EXPECT_TRUE(driver.empty());
}

namespace {
// Fill a bounded socket buffer down to the last byte, without a timing race.
void fill_sender(int fd, size_t &total) {
    const int flags = fcntl(fd, F_GETFL);
    ASSERT_GE(flags, 0);
    ASSERT_EQ(fcntl(fd, F_SETFL, flags | O_NONBLOCK), 0);
    int capacity = 4096;
    ASSERT_EQ(setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &capacity, sizeof(capacity)), 0);
    std::array<uint8_t, 4096> zeros{};
    for (size_t size : {zeros.size(), size_t{1}}) {
        while (total < 1024 * 1024) {
            auto n = send(fd, zeros.data(), size, MSG_DONTWAIT);
            if (n < 0) {
                ASSERT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
                break;
            }
            ASSERT_GT(n, 0);
            total += n;
        }
    }
    ASSERT_EQ(fcntl(fd, F_SETFL, flags), 0);
    ASSERT_GT(total, 0u);
    ASSERT_LT(total, 1024 * 1024u);
}

int32_t write_byte(const void *args, void *out, void *saved, IoRequest *req, const IoReply *reply) {
    if (!reply) {
        *req = *static_cast<const IoRequest *>(args);
        *static_cast<uint8_t *>(saved) = 0xa7;
        return step_write;
    }
    *static_cast<int *>(out) = reply->failed ? -reply->code : static_cast<int>(reply->value.count);
    return step_complete;
}

gloin::workers::Launch start_io(Driver &driver, Step step, IoRequest request) {
    gloin::workers::Launch launch{};
    driver.schedule(&launch, step, &request, sizeof(request), step == write_byte ? io_capacity : 0,
                    sizeof(int));
    EXPECT_FALSE(launch.failed);
    return launch;
}

int collect_io(Driver &driver, gloin::workers::Launch launch) {
    int value = 0;
    if (!launch.failed)
        driver.join(launch.handle, &value, sizeof(value));
    return value;
}

// A marker at the FIFO tail proves earlier readers have reached their wait.
void drive_marker(Driver &driver) {
    auto done = [](const void *, void *out, void *, IoRequest *, const IoReply *) -> int32_t {
        *static_cast<int *>(out) = 7;
        return step_complete;
    };
    EXPECT_EQ(collect_io(driver, start_io(driver, done, {})), 7);
}
} // namespace

TEST(ExecutorRuntimeTest, ReadinessProgressesWhileAnotherTaskRemainsRunnable) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    Driver driver(2, 1024, std::exchange(peer.sockets[0], -1));
    struct State {
        int peer;
        int turns = 0;
        int observed = 0;
    } state{peer.sockets[1]};
    struct Args {
        State *state;
        uint64_t key;
    } args{&state, driver.connection_key()};
    auto reader = [](const void *input, void *out, void *, IoRequest *req,
                     const IoReply *reply) -> int32_t {
        auto &a = *static_cast<const Args *>(input);
        if (!reply) {
            *req = {a.key, 0, UINT64_MAX};
            return step_read;
        }
        a.state->observed = a.state->turns;
        *static_cast<int *>(out) = reply->failed ? -reply->code : reply->value.bytes[0];
        return step_complete;
    };
    auto busy = [](const void *input, void *out, void *, IoRequest *req,
                   const IoReply *) -> int32_t {
        auto &a = *static_cast<const Args *>(input);
        if (++a.state->turns == 1)
            EXPECT_EQ(send(a.state->peer, "R", 1, 0), 1);
        if (a.state->turns < 16) {
            // An empty write always yields a ready continuation.
            *req = {a.key, 0, UINT64_MAX, 0};
            return step_write;
        }
        *static_cast<int *>(out) = a.state->turns;
        return step_complete;
    };
    gloin::workers::Launch first{}, second{};
    driver.schedule(&first, reader, &args, sizeof(args), 0, sizeof(int));
    driver.schedule(&second, busy, &args, sizeof(args), io_capacity, sizeof(int));
    ASSERT_FALSE(first.failed || second.failed);
    EXPECT_EQ(collect_io(driver, second), 16);
    EXPECT_EQ(collect_io(driver, first), 'R');
    // The writer's already queued turn runs before the newly ready reader.
    EXPECT_EQ(state.observed, 2);
}

TEST(ExecutorRuntimeTest, ReadySocketsBeyondOneBatchAreDeliveredOnce) {
    constexpr size_t count = std::tuple_size_v<Readiness::Batch> + 1;
    std::array<Peer, count> peers;
    std::array<gloin::workers::Launch, count> reads{};
    Driver driver(Driver::Limits{count + 1, 128 * (count + 1), count});
    for (auto &peer : peers)
        ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    uint64_t now;
    int32_t os;
    ASSERT_EQ(gloin_time_monotonic(&now, &os), GLOIN_STD_OK);
    for (size_t i = 0; i < count; ++i) {
        uint64_t key;
        ASSERT_EQ(driver.attach(std::exchange(peers[i].sockets[0], -1), key), GLOIN_STD_OK);
        reads[i] = start_io(driver, read_byte, {key, now, now + 5000000000});
    }
    drive_marker(driver);
    for (size_t i = 0; i < count; ++i) {
        auto byte = static_cast<uint8_t>(i + 1);
        EXPECT_EQ(send(peers[i].sockets[1], &byte, 1, 0), 1);
    }
    for (size_t i = count; i-- > 0;)
        EXPECT_EQ(collect_io(driver, reads[i]), static_cast<int>(i + 1));
}

TEST(ExecutorRuntimeTest, DeadlinesSurviveCancellationAndWinOverQueuedData) {
    uint64_t now = 5;
    GloinClockSource clock{[](void *data, uint64_t *ticks, int32_t *) -> int32_t {
                               *ticks = *static_cast<uint64_t *>(data);
                               return GLOIN_STD_OK;
                           },
                           &now};
    gloin::time::ClockScope scope(&clock);
    ASSERT_TRUE(scope.valid());
    constexpr std::array<uint64_t, 7> ends{70, 40, 50, 20, 10, 30, 60};
    std::array<Peer, ends.size()> peers;
    std::array<uint64_t, ends.size()> keys{};
    std::array<gloin::workers::Launch, ends.size()> waits{};
    Driver driver(Driver::Limits{ends.size() + 1, 2048, ends.size()});
    for (size_t i = 0; i < ends.size(); ++i) {
        ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peers[i].sockets), 0);
        ASSERT_EQ(driver.attach(std::exchange(peers[i].sockets[0], -1), keys[i]), GLOIN_STD_OK);
        waits[i] = start_io(driver, read_byte, {keys[i], now, ends[i]});
    }
    drive_marker(driver);
    driver.cancel(waits[1].handle);
    EXPECT_EQ(driver.close_connection(keys[4]), GLOIN_STD_OK);
    for (size_t i : {0, 2, 3, 5, 6})
        EXPECT_EQ(send(peers[i].sockets[1], "D", 1, 0), 1);
    now = 30;
    drive_marker(driver);
    EXPECT_EQ(collect_io(driver, waits[1]), -GLOIN_STD_CANCELLED);
    EXPECT_EQ(collect_io(driver, waits[4]), -GLOIN_STD_CLOSED);
    for (size_t i : {0, 2, 6})
        EXPECT_EQ(collect_io(driver, waits[i]), 'D');
    for (size_t i : {3, 5}) {
        EXPECT_EQ(collect_io(driver, waits[i]), -GLOIN_STD_TIMED_OUT);
        // Expiry left the queued byte for a fresh operation on the same socket.
        EXPECT_EQ(collect_io(driver, start_io(driver, read_byte, {keys[i], now, 80})), 'D');
    }
}

TEST(ExecutorRuntimeTest, ClockFailureRetiresWatchesAndTheNextReadCanRearm) {
    struct Clock {
        uint64_t ticks = 10;
        bool failed = false;
    } clock;
    GloinClockSource source{[](void *data, uint64_t *now, int32_t *os) -> int32_t {
                                auto &state = *static_cast<Clock *>(data);
                                *now = state.ticks;
                                *os = state.failed ? EIO : 0;
                                return state.failed ? GLOIN_STD_IO_ERROR : GLOIN_STD_OK;
                            },
                            &clock};
    gloin::time::ClockScope scope(&source);
    ASSERT_TRUE(scope.valid());
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    Driver driver(2, 1024, std::exchange(peer.sockets[0], -1));
    const IoRequest read{driver.connection_key(), 10, 1000};
    auto first = start_io(driver, read_byte, read);
    drive_marker(driver);
    clock.failed = true;
    drive_marker(driver);
    EXPECT_EQ(collect_io(driver, first), -GLOIN_STD_IO_ERROR);

    clock.failed = false;
    auto second = start_io(driver, read_byte, read);
    drive_marker(driver);
    clock.ticks = 9;
    drive_marker(driver);
    EXPECT_EQ(collect_io(driver, second), -GLOIN_STD_INVALID);

    clock.ticks = 11;
    auto third = start_io(driver, read_byte, read);
    drive_marker(driver);
    EXPECT_EQ(send(peer.sockets[1], "C", 1, 0), 1);
    EXPECT_EQ(collect_io(driver, third), 'C');
}

TEST(ExecutorRuntimeTest, FrameIoRejectsPaddingOverflowAndEmptyReadBeforeTouchingSocket) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    Driver driver(1, 1024, std::exchange(peer.sockets[0], -1));
    struct Args {
        IoRequest range;
        int32_t step;
    };
    auto issue = [](const void *input, void *out, void *, IoRequest *req,
                    const IoReply *reply) -> int32_t {
        if (!reply) {
            const auto &args = *static_cast<const Args *>(input);
            *req = args.range;
            return args.step;
        }
        *static_cast<int *>(out) =
            reply->failed ? -reply->code : static_cast<int>(reply->value.count);
        return step_complete;
    };
    auto transfer = [&](int32_t step, uint64_t offset, uint64_t size) {
        Args args{{driver.connection_key(), 0, UINT64_MAX, size, offset}, step};
        gloin::workers::Launch launch{};
        driver.schedule(&launch, issue, &args, sizeof(args), 257, sizeof(int));
        EXPECT_FALSE(launch.failed);
        return collect_io(driver, launch);
    };
    ASSERT_EQ(send(peer.sockets[1], "A", 1, 0), 1);
    for (auto step : {step_read_into, step_write}) {
        EXPECT_EQ(transfer(step, 256, 2), -GLOIN_STD_INVALID);
        EXPECT_EQ(transfer(step, 258, 0), -GLOIN_STD_INVALID);
        EXPECT_EQ(transfer(step, UINT64_MAX, 2), -GLOIN_STD_INVALID);
        EXPECT_EQ(transfer(step, 1, UINT64_MAX), -GLOIN_STD_INVALID);
    }
    EXPECT_EQ(transfer(step_read_into, 0, 0), -GLOIN_STD_INVALID);
    EXPECT_EQ(transfer(step_write, 257, 0), 0);
    EXPECT_EQ(
        collect_io(driver, start_io(driver, read_byte, {driver.connection_key(), 0, UINT64_MAX})),
        'A');
    uint8_t byte;
    EXPECT_EQ(recv(peer.sockets[1], &byte, 1, MSG_DONTWAIT), -1);
    EXPECT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
}

TEST(ExecutorRuntimeTest, PendingFrameReadPreservesGuardsAndShortReadTail) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    Driver driver(2, 8192, std::exchange(peer.sockets[0], -1));
    auto read = [](const void *input, void *out, void *saved, IoRequest *req,
                   const IoReply *reply) -> int32_t {
        auto *data = static_cast<uint8_t *>(saved);
        if (!reply) {
            std::fill_n(data, 4098, 0xcc);
            *req = {*static_cast<const uint64_t *>(input), 0, UINT64_MAX, 4096, 1};
            return step_read_into;
        }
        EXPECT_FALSE(reply->failed);
        EXPECT_EQ(data[0], 0xcc);
        for (size_t i = 1; i < 4098; ++i)
            EXPECT_EQ(data[i], i <= reply->value.count ? 0x37 : 0xcc);
        *static_cast<int *>(out) = static_cast<int>(reply->value.count);
        return step_complete;
    };
    uint64_t key = driver.connection_key();
    gloin::workers::Launch launch{};
    driver.schedule(&launch, read, &key, sizeof(key), 4098, sizeof(int));
    ASSERT_FALSE(launch.failed);
    drive_marker(driver);
    std::array<uint8_t, 1025> bytes;
    bytes.fill(0x37);
    ASSERT_EQ(send(peer.sockets[1], bytes.data(), bytes.size(), 0), bytes.size());
    EXPECT_EQ(collect_io(driver, launch), bytes.size());
    ASSERT_EQ(shutdown(peer.sockets[1], SHUT_WR), 0);
    driver.schedule(&launch, read, &key, sizeof(key), 4098, sizeof(int));
    ASSERT_FALSE(launch.failed);
    EXPECT_EQ(collect_io(driver, launch), 0);
}

TEST(ExecutorRuntimeTest, PendingWriteAllowsReadingAndResumesOnlyAfterPeerDrains) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    size_t queued = 0;
    ASSERT_NO_FATAL_FAILURE(fill_sender(peer.sockets[0], queued));
    Driver driver(3, 4096, std::exchange(peer.sockets[0], -1));
    uint64_t now;
    int32_t os;
    ASSERT_EQ(gloin_time_monotonic(&now, &os), GLOIN_STD_OK);
    IoRequest req{driver.connection_key(), now, now + 5000000000, 1};
    auto send_range = [](const void *input, void *out, void *saved, IoRequest *request,
                         const IoReply *reply) -> int32_t {
        if (!reply) {
            *request = *static_cast<const IoRequest *>(input);
            request->offset = 23;
            request->size = 1024;
            std::fill_n(static_cast<uint8_t *>(saved) + 23, 1024, 0xa7);
            return step_write;
        }
        *static_cast<int *>(out) =
            reply->failed ? -reply->code : static_cast<int>(reply->value.count);
        return step_complete;
    };
    gloin::workers::Launch writer{};
    driver.schedule(&writer, send_range, &req, sizeof(req), 1047, sizeof(int));
    ASSERT_FALSE(writer.failed);
    auto reader = start_io(driver, read_byte, req);
    // Both directions are pending by the time the duplicate runs.
    EXPECT_EQ(collect_io(driver, start_io(driver, write_byte, req)), -GLOIN_STD_IN_PROGRESS);
    EXPECT_EQ(send(peer.sockets[1], "Q", 1, 0), 1);
    EXPECT_EQ(collect_io(driver, reader), 'Q');
    std::array<uint8_t, 4096> drain{};
    while (queued) {
        auto n = recv(peer.sockets[1], drain.data(), std::min(queued, drain.size()), MSG_DONTWAIT);
        EXPECT_GT(n, 0);
        if (n <= 0)
            break;
        queued -= n;
    }
    EXPECT_EQ(collect_io(driver, writer), 1024);
    ASSERT_EQ(recv(peer.sockets[1], drain.data(), drain.size(), MSG_DONTWAIT), 1024);
    EXPECT_TRUE(
        std::all_of(drain.begin(), drain.begin() + 1024, [](uint8_t b) { return b == 0xa7; }));
    EXPECT_EQ(driver.close_connection(req.connection), GLOIN_STD_OK);
    EXPECT_TRUE(driver.empty());
}

TEST(ExecutorRuntimeTest, CancelAndCloseRetireOnlyTheAffectedPendingOperations) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    size_t queued = 0;
    ASSERT_NO_FATAL_FAILURE(fill_sender(peer.sockets[0], queued));
    FrameProbe probe;
    Driver driver({3, 1024, 1, probe.allocator()});
    uint64_t key;
    ASSERT_EQ(driver.attach(std::exchange(peer.sockets[0], -1), key), GLOIN_STD_OK);
    IoRequest req{key, 0, UINT64_MAX, 1};
    auto reader = start_io(driver, read_byte, req);
    auto writer = start_io(driver, write_byte, req);
    EXPECT_EQ(collect_io(driver, start_io(driver, write_byte, req)), -GLOIN_STD_IN_PROGRESS);
    EXPECT_EQ(probe.calls, 3u);
    probe.fail = true; // Reuse both writers while the original read stays parked.
    driver.cancel(writer.handle);
    EXPECT_EQ(collect_io(driver, writer), -GLOIN_STD_CANCELLED);
    auto next = start_io(driver, write_byte, req);
    EXPECT_EQ(collect_io(driver, start_io(driver, write_byte, req)), -GLOIN_STD_IN_PROGRESS);
    EXPECT_EQ(driver.close_connection(req.connection), GLOIN_STD_OK);
    EXPECT_EQ(collect_io(driver, reader), -GLOIN_STD_CLOSED);
    EXPECT_EQ(collect_io(driver, next), -GLOIN_STD_CLOSED);
    EXPECT_EQ(collect_io(driver, start_io(driver, write_byte, req)), -GLOIN_STD_CLOSED);
    EXPECT_EQ(probe.calls, 3u);
    EXPECT_TRUE(driver.empty());
}

TEST(ExecutorRuntimeTest, WriteHonorsBoundsDeadlineAndPeerShutdown) {
    Peer peer;
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, peer.sockets), 0);
    Driver driver(1, 512, std::exchange(peer.sockets[0], -1));
    auto write = [&](uint64_t size, uint64_t end) {
        return collect_io(driver,
                          start_io(driver, write_byte, {driver.connection_key(), 0, end, size}));
    };
    EXPECT_EQ(write(1, 0), -GLOIN_STD_TIMED_OUT);
    EXPECT_EQ(write(io_capacity + 1, UINT64_MAX), -GLOIN_STD_INVALID);
    EXPECT_EQ(write(0, UINT64_MAX), 0);
    uint8_t byte;
    EXPECT_EQ(recv(peer.sockets[1], &byte, 1, MSG_DONTWAIT), -1);
    EXPECT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
    ASSERT_EQ(close(std::exchange(peer.sockets[1], -1)), 0);
    EXPECT_EQ(write(1, UINT64_MAX), -GLOIN_STD_IO_ERROR);
}

TEST(ExecutorRuntimeTest, LocalOwnerClosesOnlyAfterCollectionAndCanReopen) {
    uint64_t owner = 0, other = 0;
    EXPECT_EQ(gloin_task_open(&owner, 0, 256, 0), GLOIN_STD_INVALID);
    ASSERT_EQ(gloin_task_open(&owner, 1, 256, 0), GLOIN_STD_OK);
    auto previous = owner;
    uint64_t copy = owner;
    EXPECT_EQ(gloin_task_close(&copy), GLOIN_STD_INVALID);
    EXPECT_EQ(gloin_task_open(&other, 1, 256, 0), GLOIN_STD_IN_PROGRESS);
    std::thread foreign([&] { EXPECT_EQ(gloin_task_close(&owner), GLOIN_STD_INVALID); });
    foreign.join();
    auto finish = [](const void *, void *out, void *, IoRequest *, const IoReply *) -> int32_t {
        *static_cast<int *>(out) = 42;
        return 0;
    };
    gloin::workers::Launch receipt{};
    gloin_task_schedule(&receipt, &owner, finish, nullptr, 0, 0, sizeof(int));
    ASSERT_FALSE(receipt.failed);
    EXPECT_EQ(gloin_task_close(&owner), GLOIN_STD_IN_PROGRESS);
    int value;
    gloin_task_join(&owner, receipt.handle, &value, sizeof(value));
    EXPECT_EQ(value, 42);
    EXPECT_EQ(gloin_task_close(&owner), GLOIN_STD_OK);
    EXPECT_EQ(gloin_task_close(&owner), GLOIN_STD_INVALID);
    ASSERT_EQ(gloin_task_open(&owner, 1, 256, 0), GLOIN_STD_OK);
    EXPECT_NE(owner, previous);
    EXPECT_EQ(gloin_task_close(&owner), GLOIN_STD_OK);
}
