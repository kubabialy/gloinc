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
#include <poll.h>
#include <unistd.h>

namespace gloin::tasks {
namespace {
thread_local Driver *active;
// Source-owned executors are bound to their original local and opening generation.
thread_local std::unique_ptr<Driver> owned;
std::atomic<uint64_t> next_key{1};
constexpr size_t alignment = alignof(std::max_align_t);
static_assert(sizeof(IoRequest) == 32 && offsetof(IoRequest, start) == 8 &&
              offsetof(IoRequest, end) == 16 && offsetof(IoRequest, write_size) == 24);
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
    size_t args, saved, output, result_size;
    IoRequest request;
    const uint8_t *write_data = nullptr;
    IoReply reply;
    bool resumed = false;
    bool finished = false;
    bool cancelled = false;
};

Driver::Driver(Limits bounds, uint64_t *owner)
    : capability(next_key.fetch_add(1)), address(owner ? owner : &capability),
      executor(bounds.slots, bounds.bytes), limit(bounds.bytes), connections(bounds.connections),
      pollset(bounds.connections), previous(active), records(bounds.slots) {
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
    for (auto &c : connections)
        if (c.fd >= 0 && c.key == key)
            return &c;
    return nullptr;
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
        const auto fresh = next_key.fetch_add(1);
        if (!fresh)
            std::abort();
        c = {fd, fresh};
        key = fresh;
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
            wake_pending(*slot);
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
    size_t end = 0;
    auto free =
        std::find_if(records.begin(), records.end(), [](const Record &r) { return !r.driver; });
    if (free == records.end() || !append(end, sizeof(Record *), limit)) {
        fail(*out, "executor capacity exhausted", GLOIN_STD_WOULD_BLOCK);
        return;
    }
    const size_t arguments = end;
    if (!append(end, args_size, limit) || !append(end, saved_size, limit)) {
        fail(*out, "deferred frame exceeds executor budget", GLOIN_STD_WOULD_BLOCK);
        return;
    }
    const size_t output = end;
    if (!append(end, result_size, limit)) {
        fail(*out, "deferred result exceeds executor budget", GLOIN_STD_WOULD_BLOCK);
        return;
    }
    std::unique_ptr<std::byte[]> frame(new (std::nothrow) std::byte[end]{});
    if (!frame) {
        fail(*out, "cannot allocate deferred frame", GLOIN_STD_NO_MEMORY);
        return;
    }
    auto *record = &*free;
    std::memcpy(frame.get(), &record, sizeof(record));
    if (args_size)
        std::memcpy(frame.get() + arguments, args, args_size);
    Task task;
    int32_t code = executor.schedule(run, {frame.get(), end}, result_size, task, output);
    if (code) {
        fail(*out, "cannot admit deferred task", code);
        return;
    }
    *record = {};
    record->driver = this;
    record->step = step;
    record->task = task;
    record->args = arguments;
    record->saved = arguments + (args_size + alignment - 1) / alignment * alignment;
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
    else if (auto *pending = c->pending(r.write_data != nullptr); pending && pending != &r)
        fail(r.reply, r.write_data ? "write already pending" : "read already pending",
             GLOIN_STD_IN_PROGRESS);
    else if (auto status = gloin_time_monotonic(&now, &os))
        fail(r.reply, "clock read failed", status, os);
    else if (now < req.start || req.end < req.start)
        fail(r.reply, r.write_data ? "invalid write deadline" : "invalid read deadline",
             GLOIN_STD_INVALID);
    else if (now >= req.end)
        fail(r.reply, r.write_data ? "write deadline expired" : "read deadline expired",
             GLOIN_STD_TIMED_OUT);
    else {
        if (r.write_data && !req.write_size)
            return true;
        auto &value = r.reply.value;
        const auto code =
            r.write_data
                ? gloin_net_send(c->fd, r.write_data, req.write_size, &value.count, &os)
                : gloin_net_recv(c->fd, value.bytes.data(), value.bytes.size(), &value.count, &os);
        if (code == GLOIN_STD_WOULD_BLOCK)
            return false;
        if (code != GLOIN_STD_OK && code != GLOIN_STD_EOF)
            fail(r.reply, r.write_data ? "socket write failed" : "socket read failed", code, os);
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
    r->reply = {}; // Every short read owns a fresh, zero-filled chunk.
    if (operation != step_read && operation != step_write)
        std::abort();
    r->write_data = nullptr;
    if (operation == step_write) {
        if (r->request.write_size > io_capacity || r->request.write_size > r->output - r->saved) {
            fail(r->reply, "invalid deferred write size", GLOIN_STD_INVALID);
            return {run, true};
        }
        r->write_data = reinterpret_cast<const uint8_t *>(data + r->saved);
    }
    auto *connection = r->driver->lookup(r->request.connection);
    if (r->driver->try_io(*r, connection))
        return {run, true};
    r->wake = wake;
    connection->pending(operation == step_write) = r;
    ++r->driver->waiting;
    return {run};
}

void Driver::poll_io(bool idle) {
    uint64_t now = 0;
    int32_t os = 0;
    auto status = gloin_time_monotonic(&now, &os);
    int wait_ms = idle ? INT_MAX : 0;
    size_t count = 0;
    // Poll each descriptor once, even with both directions pending.
    for (auto &c : connections) {
        if (!c.reader && !c.writer)
            continue;
        auto &entry = pollset[count++];
        entry = {c.fd, 0, 0};
        for (auto *r : {c.reader, c.writer}) {
            if (!r)
                continue;
            entry.events |= r == c.reader ? POLLIN : POLLOUT;
            auto &req = r->request;
            if (status || now < req.start || now >= req.end)
                wait_ms = 0;
            else
                wait_ms = static_cast<int>(
                    std::min<uint64_t>(wait_ms, 1 + (req.end - now - 1) / 1000000));
        }
    }
    int poll_error = 0;
    if (!status && poll(pollset.data(), count, wait_ms) < 0 && errno != EINTR)
        poll_error = errno;
    if (!status && !poll_error)
        status = gloin_time_monotonic(&now, &os);
    auto ready = [&](Connection &c, Record *&pending, short events) {
        if (!pending)
            return;
        auto &r = *pending;
        if (status)
            fail(r.reply, "clock read failed", status, os);
        else if (poll_error)
            fail(r.reply, "socket poll failed", GLOIN_STD_IO_ERROR, poll_error);
        else {
            if (!events && now >= r.request.start && now < r.request.end)
                return;
            if (!try_io(r, &c))
                return;
        }
        wake_pending(pending);
    };
    size_t index = 0;
    for (auto &c : connections) {
        if (!c.reader && !c.writer)
            continue;
        const auto events = pollset[index++].revents;
        constexpr short errors = POLLERR | POLLHUP | POLLNVAL;
        ready(c, c.reader, events & (POLLIN | errors));
        ready(c, c.writer, events & (POLLOUT | errors));
    }
}

void Driver::wake_pending(Record *&pending) {
    auto wake = pending->wake;
    pending = nullptr;
    --waiting;
    if (!executor.wake(wake))
        std::abort();
}

void Driver::cancel(void *handle) {
    auto *r = static_cast<Record *>(handle);
    if (!r || r->driver != this)
        std::abort();
    if (r->finished || r->cancelled)
        return;
    r->cancelled = true;
    fail(r->reply, "deferred task cancelled", GLOIN_STD_CANCELLED);
    auto *c = lookup(r->request.connection);
    if (c) {
        auto &pending = c->pending(r->write_data != nullptr);
        if (pending == r)
            wake_pending(pending);
    }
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
        if (waiting)
            poll_io(code == GLOIN_STD_WOULD_BLOCK);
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
