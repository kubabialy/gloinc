#include "deferred_runtime.h"
#include "net_runtime.h"
#include "stdlib_runtime.h"
#include "time_runtime.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace gloin::tasks {
namespace {
thread_local Driver *active;
// Source-owned executors are bound to their original local and opening generation.
thread_local std::unique_ptr<Driver> owned;
std::atomic<uint64_t> next_key{1};
constexpr size_t alignment = alignof(std::max_align_t);
static_assert(sizeof(IoRequest) == 40 && offsetof(IoRequest, start) == 8 &&
              offsetof(IoRequest, end) == 16 && offsetof(IoRequest, size) == 24 &&
              offsetof(IoRequest, offset) == 32);
static_assert(sizeof(ReadChunk) == 264 && offsetof(ReadChunk, bytes) == 8);
static_assert(sizeof(IoReply) == 296 && offsetof(IoReply, value) == 8 &&
              offsetof(IoReply, message) == 272 && offsetof(IoReply, length) == 280 &&
              offsetof(IoReply, code) == 288 && offsetof(IoReply, os_error) == 292);

void fail(workers::Launch &out, const char *message, int32_t code) {
    out = {1, nullptr, message, std::strlen(message), code, 0};
}

void fail(IoReply &reply, const char *message, int32_t code, int32_t os = 0) {
    reply = {1, {}, message, std::strlen(message), code, os};
}

bool append(size_t &end, size_t bytes, size_t limit) {
    if (bytes > limit - end)
        return false;
    end += bytes;
    const size_t padding = (alignment - end % alignment) % alignment;
    if (padding > limit - end)
        return false;
    end += padding;
    return true;
}
} // namespace

struct Driver::Record {
    Driver *driver = nullptr;
    Step step;
    Task task;
    Wake wake;
    Connection *connection = nullptr;
    size_t deadline_index = 0;
    size_t args, saved, saved_size, output, result_size;
    IoRequest request;
    uint8_t *buffer = nullptr;
    IoReply reply;
    bool writing = false;
    bool resumed = false;
    bool finished = false;
    bool cancelled = false;
};

Driver::Driver(Limits bounds, uint64_t *owner)
    : capability(next_key.fetch_add(1)), address(owner ? owner : &capability),
      executor(bounds.slots, bounds.bytes, bounds.allocator), limit(bounds.bytes),
      connections(bounds.connections), previous(active), records(bounds.slots) {
    deadlines.reserve(std::min(bounds.slots, 2 * bounds.connections));
    if (!capability)
        std::abort();
    if (owner)
        *owner = capability;
    active = this;
}

Driver::Driver(size_t slots, size_t bytes, int connection) : Driver(Limits{slots, bytes, 1}) {
    if (connection >= 0) {
        uint64_t key;
        if (attach(connection, key) != GLOIN_STD_OK)
            std::abort();
    }
}

Driver::~Driver() {
    if (active != this)
        std::abort();
    active = previous;
    for (auto &c : connections)
        if (c.fd >= 0)
            close(c.fd);
}

uint64_t Driver::connection_key() const {
    return connections.empty() ? 0 : connections.front().key;
}

Driver::Connection *Driver::lookup(uint64_t key) {
    // A ConnectionKey is opaque. Its low 16 bits index the executor's u16 socket
    // table. Match the complete generation before consulting either direction.
    const size_t index = key & UINT16_MAX;
    if (!key || index >= connections.size() || connections[index].key != key)
        return nullptr;
    return &connections[index];
}

int32_t Driver::attach(int fd, uint64_t &key) {
    if (fd < 0)
        return GLOIN_STD_CLOSED;
    for (auto &c : connections) {
        if (c.fd >= 0)
            continue;
        // Embedders may transfer a blocking socket. Per-send flags alone can
        // still block on Darwin when the stream's send buffer is full.
        const int flags = fcntl(fd, F_GETFL);
        if (flags < 0 || (!(flags & O_NONBLOCK) && fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0))
            return GLOIN_STD_IO_ERROR;
        const auto generation = next_key.fetch_add(1);
        const size_t index = &c - connections.data();
        if (index > UINT16_MAX || generation > (UINT64_MAX >> 16))
            return GLOIN_STD_OVERFLOW;
        key = (generation << 16) | index;
        c = {fd, key};
        return GLOIN_STD_OK;
    }
    return GLOIN_STD_WOULD_BLOCK;
}

int32_t Driver::close_connection(uint64_t key) {
    auto *c = lookup(key);
    if (!c)
        return GLOIN_STD_CLOSED;
    for (auto **slot : {&c->reader, &c->writer}) {
        if (*slot) {
            fail((*slot)->reply, "executor connection closed", GLOIN_STD_CLOSED);
            wake_pending(**slot);
        }
    }
    int fd = c->fd;
    *c = {};
    return close(fd) == 0 ? GLOIN_STD_OK : GLOIN_STD_IO_ERROR;
}

bool Driver::empty() const {
    return std::none_of(records.begin(), records.end(), [](const Record &r) { return r.driver; }) &&
           std::none_of(connections.begin(), connections.end(),
                        [](const Connection &c) { return c.fd >= 0; });
}

void Driver::schedule(workers::Launch *out, Step step, const void *args, size_t args_size,
                      size_t saved_size, size_t result_size) {
    if (!step || (args_size && !args)) {
        fail(*out, "invalid deferred entry or arguments", GLOIN_STD_INVALID);
        return;
    }
    size_t end = 0;
    auto free =
        std::find_if(records.begin(), records.end(), [](const Record &r) { return !r.driver; });
    if (free == records.end() || !append(end, sizeof(Record *), limit)) {
        fail(*out, "executor capacity exhausted", GLOIN_STD_WOULD_BLOCK);
        return;
    }
    const size_t arguments = end;
    const bool args_fit = append(end, args_size, limit);
    const size_t saved = end;
    if (!args_fit || !append(end, saved_size, limit)) {
        fail(*out, "deferred frame exceeds executor budget", GLOIN_STD_WOULD_BLOCK);
        return;
    }
    const size_t output = end;
    if (!append(end, result_size, limit)) {
        fail(*out, "deferred result exceeds executor budget", GLOIN_STD_WOULD_BLOCK);
        return;
    }
    auto *record = &*free;
    const auto header = std::as_bytes(std::span(&record, 1));
    const std::span<const std::byte> captured{static_cast<const std::byte *>(args), args_size};
    Task task;
    const auto code = executor.schedule_frame(run, {end, output, result_size},
                                              {{0, header}, {arguments, captured}}, task);
    if (code) {
        fail(*out,
             code == GLOIN_STD_NO_MEMORY ? "cannot allocate deferred frame"
                                         : "cannot admit deferred task",
             code);
        return;
    }
    *record = {};
    record->driver = this;
    record->step = step;
    record->task = task;
    record->args = arguments;
    record->saved = saved;
    record->saved_size = saved_size;
    record->output = output;
    record->result_size = result_size;
    *out = {0, record, nullptr, 0, 0, 0};
}

// Returns false only for a pending operation. Re-check the absolute deadline on every attempt.
bool Driver::try_io(Record &r, Connection *c) {
    auto &req = r.request;
    uint64_t now = 0;
    int32_t os = 0;
    if (!c)
        fail(r.reply, "invalid executor connection", GLOIN_STD_CLOSED);
    else if (auto *pending = c->pending(r.writing); pending && pending != &r)
        fail(r.reply, r.writing ? "write already pending" : "read already pending",
             GLOIN_STD_IN_PROGRESS);
    else if (auto status = gloin_time_monotonic(&now, &os))
        fail(r.reply, "clock read failed", status, os);
    else if (now < req.start || req.end < req.start)
        fail(r.reply, r.writing ? "invalid write deadline" : "invalid read deadline",
             GLOIN_STD_INVALID);
    else if (now >= req.end)
        fail(r.reply, r.writing ? "write deadline expired" : "read deadline expired",
             GLOIN_STD_TIMED_OUT);
    else {
        if (r.writing && !req.size)
            return true;
        auto &value = r.reply.value;
        const auto code = r.writing ? gloin_net_send(c->fd, r.buffer, req.size, &value.count, &os)
                                    : gloin_net_recv(c->fd, r.buffer, req.size, &value.count, &os);
        if (code == GLOIN_STD_WOULD_BLOCK)
            return false;
        if (code != GLOIN_STD_OK && code != GLOIN_STD_EOF)
            fail(r.reply, r.writing ? "socket write failed" : "socket read failed", code, os);
    }
    return true;
}

Continuation Driver::run(void *frame, Wake wake) noexcept {
    Record *r;
    std::memcpy(&r, frame, sizeof(r));
    auto *data = static_cast<std::byte *>(frame);
    auto invoke = [&](const IoReply *reply) {
        return r->step(data + r->args, data + r->output, data + r->saved, &r->request, reply);
    };
    if (r->cancelled) {
        if (r->step(data + r->args, data + r->output, data + r->saved, nullptr, &r->reply))
            std::abort();
        r->finished = true;
        return {};
    }
    const auto operation = invoke(r->resumed ? &r->reply : nullptr);
    if (operation == step_complete) {
        r->finished = true;
        return {};
    }
    r->resumed = true;
    r->reply = {}; // Every compact read owns a fresh, zero-filled chunk.
    r->writing = operation == step_write;
    auto &req = r->request;
    if (operation == step_read) {
        r->buffer = r->reply.value.bytes.data();
        req.size = r->reply.value.bytes.size();
    } else if (r->writing || operation == step_read_into) {
        // Check before pointer arithmetic. Alignment padding and the completion
        // slot are outside the saved region, even for an otherwise valid offset.
        if (req.offset > r->saved_size || req.size > r->saved_size - req.offset ||
            (!r->writing && !req.size)) {
            fail(r->reply, "invalid deferred buffer range", GLOIN_STD_INVALID);
            return {run, true};
        }
        r->buffer = reinterpret_cast<uint8_t *>(data + r->saved + req.offset);
    } else
        std::abort();
    auto *connection = r->driver->lookup(r->request.connection);
    if (r->driver->try_io(*r, connection))
        return {run, true};
    r->wake = wake;
    if (!r->driver->park(*r, *connection))
        return {run, true};
    return {run};
}

// The heap stores at most one entry per suspended task. Moving the last
// entry into a removed slot can require a repair in either direction.
void Driver::repair_deadline(size_t index) {
    auto earlier = [&](size_t a, size_t b) {
        return deadlines[a]->request.end < deadlines[b]->request.end;
    };
    auto move = [&](size_t to) {
        std::swap(deadlines[index], deadlines[to]);
        deadlines[index]->deadline_index = index;
        deadlines[to]->deadline_index = to;
        index = to;
    };
    while (index && earlier(index, (index - 1) / 2))
        move((index - 1) / 2);
    while (2 * index + 1 < deadlines.size()) {
        size_t child = 2 * index + 1;
        if (child + 1 < deadlines.size() && earlier(child + 1, child))
            ++child;
        if (!earlier(child, index))
            break;
        move(child);
    }
}

bool Driver::park(Record &r, Connection &c) {
    const bool writing = r.writing;
    const unsigned before = c.interests();
    const unsigned after = before | (writing ? Readiness::write : Readiness::read);
    if (int os = readiness.update(c.fd, c.key, before, after)) {
        fail(r.reply, "cannot register socket readiness", GLOIN_STD_IO_ERROR, os);
        return false;
    }
    c.pending(writing) = &r;
    r.connection = &c;
    r.deadline_index = deadlines.size();
    deadlines.push_back(&r);
    repair_deadline(r.deadline_index);
    latest_start = std::max(latest_start, r.request.start);
    return true;
}

void Driver::wake_pending(Record &r) {
    auto &c = *r.connection;
    const unsigned before = c.interests();
    c.pending(r.writing) = nullptr;
    r.connection = nullptr;
    const size_t index = r.deadline_index;
    deadlines[index] = deadlines.back();
    deadlines[index]->deadline_index = index;
    deadlines.pop_back();
    if (index < deadlines.size())
        repair_deadline(index);
    if (deadlines.empty())
        latest_start = 0;
    const int os = readiness.update(c.fd, c.key, before, c.interests());
    if (!executor.wake(r.wake))
        std::abort();
    // An unremovable watch could spin forever. Preserve this completed result,
    // retire every other registration and recreate the queue on the next wait.
    if (os)
        fail_pending(GLOIN_STD_IO_ERROR, os);
}

void Driver::fail_pending(int32_t code, int32_t os) {
    readiness.reset();
    for (auto *r : deadlines) {
        r->connection->pending(r->writing) = nullptr;
        r->connection = nullptr;
        fail(r->reply, "executor readiness wait failed", code, os);
        if (!executor.wake(r->wake))
            std::abort();
    }
    deadlines.clear();
    latest_start = 0;
}

void Driver::wait_io(bool idle) {
    uint64_t now = 0;
    int32_t os = 0;
    int wait_ms = 0;
    if (idle) {
        if (auto status = gloin_time_monotonic(&now, &os)) {
            fail_pending(status, os);
            return;
        }
        const auto end = deadlines.front()->request.end;
        if (now >= latest_start && now < end)
            wait_ms = static_cast<int>(std::min<uint64_t>(INT_MAX, 1 + (end - now - 1) / 1000000));
    }
    Readiness::Batch events;
    const int count = readiness.wait(events, wait_ms);
    if (count < 0) {
        fail_pending(GLOIN_STD_IO_ERROR, -count);
        return;
    }
    if (auto status = gloin_time_monotonic(&now, &os)) {
        fail_pending(status, os);
        return;
    }
    // A broken or replaced monotonic clock can precede a task's supplied start.
    // Only that exceptional case needs to inspect all registered starts.
    if (now < latest_start) {
        latest_start = 0;
        for (auto &r : records) {
            if (!r.connection)
                continue;
            if (now < r.request.start) {
                fail(r.reply, "invalid I/O deadline", GLOIN_STD_INVALID);
                wake_pending(r);
            } else {
                latest_start = std::max(latest_start, r.request.start);
            }
        }
    }
    while (!deadlines.empty() && now >= deadlines.front()->request.end) {
        auto &r = *deadlines.front();
        fail(r.reply, r.writing ? "write deadline expired" : "read deadline expired",
             GLOIN_STD_TIMED_OUT);
        wake_pending(r);
    }
    // Only the owner changes registrations. Drain this batch before running
    // another continuation, so a retired operation cannot be rearmed mid-batch.
    for (int i = 0; i < count; ++i) {
        const auto &event = events[i];
        auto *c = lookup(event.key);
        if (!c)
            continue;
        auto ready = [&](Record *r, unsigned direction) {
            if (!r || !(event.directions & direction))
                return;
            if (event.error)
                fail(r->reply, "socket readiness failed", GLOIN_STD_IO_ERROR, event.error);
            else if (!try_io(*r, c))
                return;
            wake_pending(*r);
        };
        ready(c->reader, Readiness::read);
        ready(c->writer, Readiness::write);
    }
}

void Driver::cancel(void *handle) {
    auto *r = static_cast<Record *>(handle);
    if (!r || r->driver != this)
        std::abort();
    if (r->finished || r->cancelled)
        return;
    r->cancelled = true;
    fail(r->reply, "deferred task cancelled", GLOIN_STD_CANCELLED);
    if (r->connection)
        wake_pending(*r);
}

extern "C" void gloin_task_defer_alloc(workers::Launch *out, uint64_t charge) {
    if (!active)
        std::abort();
    void *record = nullptr;
    const auto code = active->executor.allocate_cleanup(charge, record);
    if (code != GLOIN_STD_OK) {
        fail(*out,
             code == GLOIN_STD_NO_MEMORY ? "cannot allocate task cleanup"
                                         : "task cleanup exceeds executor budget",
             code);
        return;
    }
    *out = {0, record, nullptr, 0, 0, 0};
}

extern "C" void gloin_task_defer_free(void *record, uint64_t charge) {
    if (!active)
        std::abort();
    active->executor.release_cleanup(record, charge);
}

extern "C" void gloin_task_cancel(const void *exec, void *handle) {
    if (!active || exec != active->reference())
        std::abort();
    active->cancel(handle);
}

void Driver::join(void *handle, void *result, size_t size) {
    auto *record = static_cast<Record *>(handle);
    if (!record || record->driver != this || size != record->result_size)
        std::abort();
    while (true) {
        auto code = executor.collect(record->task, {static_cast<std::byte *>(result), size});
        if (code == GLOIN_STD_OK)
            break;
        if (code != GLOIN_STD_IN_PROGRESS)
            std::abort();
        code = executor.drive_one();
        if (!deadlines.empty())
            wait_io(code == GLOIN_STD_WOULD_BLOCK);
        else if (code != GLOIN_STD_OK)
            std::abort();
    }
    record->driver = nullptr;
}

extern "C" int32_t gloin_task_open(uint64_t *owner, uint16_t slots, uint64_t bytes,
                                   uint16_t sockets) {
    if (!owner || *owner || !slots || !bytes)
        return GLOIN_STD_INVALID;
    if (active)
        return GLOIN_STD_IN_PROGRESS;
    try {
        owned = std::make_unique<Driver>(Driver::Limits{slots, bytes, sockets}, owner);
    } catch (const std::bad_alloc &) {
        return GLOIN_STD_NO_MEMORY;
    }
    return GLOIN_STD_OK;
}

extern "C" int32_t gloin_task_close(uint64_t *owner) {
    if (!owned || active != owned.get() || !active->matches(owner))
        return GLOIN_STD_INVALID;
    if (!active->empty())
        return GLOIN_STD_IN_PROGRESS;
    owned.reset();
    *owner = 0;
    return GLOIN_STD_OK;
}

int32_t Driver::accept_connection(int listener, uint64_t &key, int32_t &os) {
    if (std::none_of(connections.begin(), connections.end(),
                     [](const Connection &c) { return c.fd < 0; }))
        return GLOIN_STD_WOULD_BLOCK;
    int32_t fd;
    uint32_t host;
    uint16_t port;
    auto code = gloin_net_accept(listener, &fd, &host, &port, &os);
    if (code != GLOIN_STD_OK)
        return code;
    code = attach(fd, key);
    if (code != GLOIN_STD_OK)
        close(fd);
    return code;
}

extern "C" int32_t gloin_task_accept(const void *exec, int32_t listener, uint64_t *key,
                                     int32_t *os) {
    if (!active || !active->matches(exec) || !key || !os)
        return GLOIN_STD_INVALID;
    return active->accept_connection(listener, *key, *os);
}

extern "C" int32_t gloin_task_disconnect(const void *exec, uint64_t key) {
    return active && active->matches(exec) ? active->close_connection(key) : GLOIN_STD_INVALID;
}

extern "C" void gloin_task_schedule(workers::Launch *out, const void *exec, Step step,
                                    const void *args, uint64_t args_size, uint64_t saved_size,
                                    uint64_t result_size) {
    if (!active || !active->matches(exec)) {
        fail(*out, "inactive executor", GLOIN_STD_INVALID);
        return;
    }
    active->schedule(out, step, args, args_size, saved_size, result_size);
}
extern "C" void gloin_task_join(const void *exec, void *handle, void *result, uint64_t size) {
    // A checked handle still belongs to the admitting local even if its value was overwritten.
    if (!active || exec != active->reference())
        std::abort();
    active->join(handle, result, size);
}
} // namespace gloin::tasks
