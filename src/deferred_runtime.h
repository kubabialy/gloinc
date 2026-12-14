#pragma once
#include "executor_runtime.h"
#include "worker_runtime.h"
#include <array>
#include <poll.h>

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
// A null request asks the adapter to publish the failure in reply as its typed result.
// 0 completes, 1 requests a read. A non-null reply enters the continuation.
using Step = int32_t (*)(const void *args, void *result, void *saved, ReadRequest *request,
                         const ReadReply *reply);

class Driver {
  public:
    struct Limits {
        size_t slots, bytes, connections;
    };
    explicit Driver(Limits limits, uint64_t *owner = nullptr);
    // The embedder transfers sole ownership of a connected stream descriptor.
    Driver(size_t slots, size_t bytes, int connection);
    ~Driver();
    Driver(const Driver &) = delete;
    Driver &operator=(const Driver &) = delete;
    // Borrow this @task.Executor value for the synchronous Gloin driver call.
    const void *reference() const { return address; }
    bool matches(const void *ref) const { return ref == address && *address == capability; }
    uint64_t connection_key() const;
    // Transfer ownership only on success. Closing retires the key and wakes any pending read.
    int32_t attach(int fd, uint64_t &key);
    int32_t close_connection(uint64_t key);
    int32_t accept_connection(int listener, uint64_t &key, int32_t &os);
    bool empty() const;
    void schedule(workers::Launch *out, Step step, const void *args, size_t args_size,
                  size_t saved_size, size_t result_size);
    void cancel(void *handle);
    void join(void *handle, void *result, size_t size);

  private:
    struct Record;
    struct Connection {
        int fd = -1;
        uint64_t key = 0;
        Record *pending = nullptr;
    };
    Connection *lookup(uint64_t key);
    static Continuation run(void *frame, Wake wake) noexcept;
    bool read(Record &record, Connection *connection);
    void wake_reader(Connection &connection);
    void poll_read(int timeout);
    const uint64_t capability;
    const uint64_t *const address;
    Executor executor;
    const size_t limit;
    std::vector<Connection> connections;
    std::vector<pollfd> pollset;
    Driver *previous;
    std::vector<Record> records;
    size_t waiting = 0;
};
} // namespace gloin::tasks

extern "C" void gloin_task_schedule(gloin::workers::Launch *out, const void *executor,
                                    gloin::tasks::Step step, const void *args, uint64_t args_size,
                                    uint64_t saved_size, uint64_t result_size);
extern "C" void gloin_task_join(const void *executor, void *handle, void *result, uint64_t size);
extern "C" int32_t gloin_task_open(uint64_t *owner, uint16_t slots, uint64_t bytes,
                                   uint16_t sockets);
extern "C" int32_t gloin_task_close(uint64_t *owner);
extern "C" int32_t gloin_task_accept(const void *exec, int32_t listener, uint64_t *key,
                                     int32_t *os);
extern "C" int32_t gloin_task_disconnect(const void *exec, uint64_t key);
extern "C" void gloin_task_cancel(const void *exec, void *handle);
