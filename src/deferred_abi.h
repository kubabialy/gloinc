#pragma once
#include <array>
#include <cstdint>

namespace gloin::tasks {
inline constexpr uint64_t io_capacity = 256;
inline constexpr int32_t step_complete = 0, step_read = 1, step_write = 2, step_read_into = 3;

// step_read returns an owned ReadChunk. step_read_into and step_write use a
// checked byte range in this task's saved storage, never a borrowed address.
struct IoRequest {
    uint64_t connection, start, end;
    uint64_t size = 0, offset = 0;
};
struct ReadChunk {
    uint64_t count;
    std::array<uint8_t, io_capacity> bytes;
};
// Only step_read uses the inline bytes. Frame I/O returns just the count.
struct IoReply {
    uint8_t failed;
    ReadChunk value;
    const char *message;
    uint64_t length;
    int32_t code, os_error;
};
// A null request asks the adapter to publish the failure in reply as its typed result.
// The step returns one of the codes above. A non-null reply resumes the continuation.
using Step = int32_t (*)(const void *args, void *result, void *saved, IoRequest *request,
                         const IoReply *reply);
} // namespace gloin::tasks
