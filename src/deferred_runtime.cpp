#include "deferred_runtime.h"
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
};

Driver::Driver(size_t slots, size_t bytes, int connection)
    : executor(slots, bytes), limit(bytes), socket(connection), key(next_key.fetch_add(1)),
      previous(active), records(slots) {
    if (!key)
        std::abort();
    active = this;
}
Driver::~Driver() {
    if (active != this)
        std::abort();
    active = previous;
    if (socket >= 0)
        close(socket);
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
bool Driver::read(Record &r) {
    auto &req = r.request;
    uint64_t now = 0;
    int32_t os = 0;
    if (socket < 0 || req.connection != key)
        fail(r.reply, "invalid executor connection", GLOIN_STD_CLOSED);
    else if (pending && pending != &r)
        fail(r.reply, "read already pending", GLOIN_STD_IN_PROGRESS);
    else if (auto status = gloin_time_monotonic(&now, &os))
        fail(r.reply, "clock read failed", status, os);
    else if (now < req.start || req.end < req.start)
        fail(r.reply, "invalid read deadline", GLOIN_STD_INVALID);
    else if (now >= req.end)
        fail(r.reply, "read deadline expired", GLOIN_STD_TIMED_OUT);
    else {
        auto n = recv(socket, r.reply.value.bytes.data(), r.reply.value.bytes.size(), MSG_DONTWAIT);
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
    if (invoke(r->resumed ? &r->reply : nullptr) == 0)
        return {};
    if (r->resumed)
        std::abort(); // Verified single suspension point per frame.
    r->resumed = true;
    if (r->driver->read(*r)) {
        if (invoke(&r->reply) != 0)
            std::abort();
        return {};
    }
    r->wake = wake;
    r->driver->pending = r;
    return {run};
}

void Driver::poll_read(int timeout) {
    auto &r = *pending;
    uint64_t now = 0;
    int32_t os = 0;
    int32_t clock_status = gloin_time_monotonic(&now, &os);
    if (clock_status)
        fail(r.reply, "clock read failed", clock_status, os);
    else {
        if (timeout && now >= r.request.start && now < r.request.end)
            timeout = static_cast<int>(
                std::min<uint64_t>(INT_MAX, 1 + (r.request.end - now - 1) / 1000000));
        else
            timeout = 0;
        pollfd fd{socket, POLLIN, 0};
        int n = poll(&fd, 1, timeout);
        if (n < 0 && errno != EINTR)
            fail(r.reply, "socket poll failed", GLOIN_STD_IO_ERROR, errno);
        else if (!read(r))
            return;
    }
    pending = nullptr;
    if (!executor.wake(r.wake))
        std::abort();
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
        if (pending)
            poll_read(code == GLOIN_STD_WOULD_BLOCK ? -1 : 0);
        else if (code != GLOIN_STD_OK)
            std::abort();
    }
    record->driver = nullptr;
}

extern "C" void gloin_task_schedule(workers::Launch *out, const void *exec, Step step,
                                    const void *args, uint64_t args_size, uint64_t saved_size,
                                    uint64_t result_size) {
    if (!active || exec != active->reference()) {
        fail(*out, "inactive executor", GLOIN_STD_INVALID);
        return;
    }
    active->schedule(out, step, args, args_size, saved_size, result_size);
}
extern "C" void gloin_task_join(const void *exec, void *handle, void *result, uint64_t size) {
    if (!active || exec != active->reference())
        std::abort();
    active->join(handle, result, size);
}
} // namespace gloin::tasks
