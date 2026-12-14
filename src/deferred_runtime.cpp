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
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace gloin::tasks {
namespace {
thread_local Driver *active;
// Source-owned executors are bound to their original local and opening generation.
thread_local std::unique_ptr<Driver> owned;
std::atomic<uint64_t> next_key{1};
constexpr size_t alignment = alignof(std::max_align_t);
static_assert(sizeof(ReadRequest) == 24 && offsetof(ReadRequest, start) == 8 &&
              offsetof(ReadRequest, end) == 16);
static_assert(sizeof(ReadChunk) == 264 && offsetof(ReadChunk, bytes) == 8);
static_assert(sizeof(ReadReply) == 296 && offsetof(ReadReply, value) == 8 &&
              offsetof(ReadReply, message) == 272 && offsetof(ReadReply, length) == 280 &&
              offsetof(ReadReply, code) == 288 && offsetof(ReadReply, os_error) == 292);

void fail(workers::Launch &out, const char *message, int32_t code) {
    out = {1, nullptr, message, std::strlen(message), code, 0};
}

void fail(ReadReply &reply, const char *message, int32_t code, int32_t os = 0) {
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
    ReadRequest request;
    ReadReply reply;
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
        const auto fresh = next_key.fetch_add(1);
        if (!fresh)
            std::abort();
        c = {fd, fresh, nullptr};
        key = fresh;
        return GLOIN_STD_OK;
    }
    return GLOIN_STD_WOULD_BLOCK;
}

int32_t Driver::close_connection(uint64_t key) {
    auto *c = lookup(key);
    if (!c)
        return GLOIN_STD_CLOSED;
    if (c->pending) {
        fail(c->pending->reply, "executor connection closed", GLOIN_STD_CLOSED);
        wake_reader(*c);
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

// Returns false only for a pending read. Re-check the absolute deadline on every attempt.
bool Driver::read(Record &r, Connection *c) {
    auto &req = r.request;
    uint64_t now = 0;
    int32_t os = 0;
    if (!c)
        fail(r.reply, "invalid executor connection", GLOIN_STD_CLOSED);
    else if (c->pending && c->pending != &r)
        fail(r.reply, "read already pending", GLOIN_STD_IN_PROGRESS);
    else if (auto status = gloin_time_monotonic(&now, &os))
        fail(r.reply, "clock read failed", status, os);
    else if (now < req.start || req.end < req.start)
        fail(r.reply, "invalid read deadline", GLOIN_STD_INVALID);
    else if (now >= req.end)
        fail(r.reply, "read deadline expired", GLOIN_STD_TIMED_OUT);
    else {
        auto n = recv(c->fd, r.reply.value.bytes.data(), r.reply.value.bytes.size(), MSG_DONTWAIT);
        if (n >= 0)
            r.reply.value.count = static_cast<uint64_t>(n);
        else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            return false;
        else
            fail(r.reply, "socket read failed", GLOIN_STD_IO_ERROR, errno);
    }
    return true;
}

Continuation Driver::run(void *frame, Wake wake) noexcept {
    Record *r;
    std::memcpy(&r, frame, sizeof(r));
    auto *data = static_cast<std::byte *>(frame);
    auto invoke = [&](const ReadReply *reply) {
        return r->step(data + r->args, data + r->output, data + r->saved, &r->request, reply);
    };
    if (r->cancelled) {
        if (r->step(data + r->args, data + r->output, data + r->saved, nullptr, &r->reply))
            std::abort();
        r->finished = true;
        return {};
    }
    if (invoke(r->resumed ? &r->reply : nullptr) == 0) {
        r->finished = true;
        return {};
    }
    if (r->resumed)
        std::abort(); // Verified single suspension point per frame.
    r->resumed = true;
    auto *connection = r->driver->lookup(r->request.connection);
    if (r->driver->read(*r, connection)) {
        if (invoke(&r->reply) != 0)
            std::abort();
        r->finished = true;
        return {};
    }
    r->wake = wake;
    connection->pending = r;
    ++r->driver->waiting;
    return {run};
}

void Driver::poll_read(int timeout) {
    uint64_t now = 0;
    int32_t os = 0;
    auto status = gloin_time_monotonic(&now, &os);
    int wait_ms = timeout ? INT_MAX : 0;
    size_t count = 0;
    for (auto &c : connections) {
        if (!c.pending)
            continue;
        pollset[count++] = {c.fd, POLLIN, 0};
        auto &req = c.pending->request;
        if (status || now < req.start || now >= req.end)
            wait_ms = 0;
        else
            wait_ms =
                static_cast<int>(std::min<uint64_t>(wait_ms, 1 + (req.end - now - 1) / 1000000));
    }
    int poll_error = 0;
    if (!status && poll(pollset.data(), count, wait_ms) < 0 && errno != EINTR)
        poll_error = errno;
    if (!status && !poll_error)
        status = gloin_time_monotonic(&now, &os);
    size_t index = 0;
    for (auto &c : connections) {
        if (!c.pending)
            continue;
        const auto events = pollset[index++].revents;
        auto &r = *c.pending;
        if (status)
            fail(r.reply, "clock read failed", status, os);
        else if (poll_error)
            fail(r.reply, "socket poll failed", GLOIN_STD_IO_ERROR, poll_error);
        else {
            if (!events && now >= r.request.start && now < r.request.end)
                continue;
            if (!read(r, &c))
                continue;
        }
        wake_reader(c);
    }
}

void Driver::wake_reader(Connection &c) {
    auto wake = c.pending->wake;
    c.pending = nullptr;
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
    if (c && c->pending == r)
        wake_reader(*c);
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
            poll_read(code == GLOIN_STD_WOULD_BLOCK ? -1 : 0);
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
