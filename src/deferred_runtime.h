#pragma once
#include "deferred_abi.h"
#include "deferred_readiness.h"
#include "executor_runtime.h"
#include "worker_runtime.h"

namespace gloin::tasks {
extern "C" void gloin_task_defer_alloc(workers::Launch *out, uint64_t charge);
extern "C" void gloin_task_defer_free(void *record, uint64_t charge);

class Driver {
  public:
    struct Limits {
        size_t slots, bytes, connections;
        FrameAllocator allocator{};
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
    // Transfer ownership only on success. Closing retires the key and wakes both directions.
    int32_t attach(int fd, uint64_t &key);
    int32_t close_connection(uint64_t key);
    int32_t accept_connection(int listener, uint64_t &key, int32_t &os);
    bool empty() const;
    void schedule(workers::Launch *out, Step step, const void *args, size_t args_size,
                  size_t saved_size, size_t result_size);
    void cancel(void *handle);
    void join(void *handle, void *result, size_t size);

  private:
    friend void gloin_task_defer_alloc(workers::Launch *, uint64_t);
    friend void gloin_task_defer_free(void *, uint64_t);
    struct Record;
    struct Connection {
        int fd = -1;
        uint64_t key = 0;
        Record *reader = nullptr;
        Record *writer = nullptr;
        Record *&pending(bool writing) { return writing ? writer : reader; }
        unsigned interests() const {
            return (reader ? Readiness::read : 0) | (writer ? Readiness::write : 0);
        }
    };
    Connection *lookup(uint64_t key);
    static Continuation run(void *frame, Wake wake) noexcept;
    bool try_io(Record &record, Connection *connection);
    bool park(Record &record, Connection &connection);
    void wake_pending(Record &record);
    void fail_pending(int32_t code, int32_t os);
    void repair_deadline(size_t index);
    void wait_io(bool idle);
    const uint64_t capability;
    const uint64_t *const address;
    Executor executor;
    const size_t limit;
    std::vector<Connection> connections;
    Readiness readiness;
    Driver *previous;
    std::vector<Record> records;
    std::vector<Record *> deadlines;
    uint64_t latest_start = 0;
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
