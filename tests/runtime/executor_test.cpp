#include "executor_runtime.h"
#include "net_runtime.h"
#include "stdlib_runtime.h"
#include <cerrno>
#include <gtest/gtest.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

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
