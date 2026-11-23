#pragma once
#include "executor_runtime.h"
#include "worker_runtime.h"
#include <array>

namespace gloin::tasks {
// Native operation and completion layouts used by the checked read adapter.
struct ReadRequest {
    uint64_t connection, start, end;
};
struct ReadChunk {
    uint64_t count;
    std::array<uint8_t, 256> bytes;
};
struct ReadReply {
    uint8_t failed;
    ReadChunk value;
    const char *message;
    uint64_t length;
    int32_t code, os_error;
};
// 0 completes, 1 requests a read. A non-null reply enters the continuation.
using Step = int32_t (*)(const void *args, void *result, void *saved, ReadRequest *request,
                         const ReadReply *reply);

class Driver {
  public:
    // The embedder transfers sole ownership of a connected stream descriptor.
    Driver(size_t slots, size_t bytes, int connection);
    ~Driver();
    Driver(const Driver &) = delete;
    Driver &operator=(const Driver &) = delete;
    // Borrow this one-byte @task.Executor value for the synchronous Gloin driver call.
    const void *reference() const { return &capability; }
    uint64_t connection_key() const { return key; }
    void schedule(workers::Launch *out, Step step, const void *args, size_t args_size,
                  size_t saved_size, size_t result_size);
    void join(void *handle, void *result, size_t size);

  private:
    struct Record;
    static Continuation run(void *frame, Wake wake) noexcept;
    bool read(Record &record);
    void poll_read(int timeout);
    const uint8_t capability = 0;
    Executor executor;
    const size_t limit;
    int socket;
    uint64_t key;
    Driver *previous;
    std::vector<Record> records;
    Record *pending = nullptr;
};
} // namespace gloin::tasks

extern "C" void gloin_task_schedule(gloin::workers::Launch *out, const void *executor,
                                    gloin::tasks::Step step, const void *args, uint64_t args_size,
                                    uint64_t saved_size, uint64_t result_size);
extern "C" void gloin_task_join(const void *executor, void *handle, void *result, uint64_t size);
