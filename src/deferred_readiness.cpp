#include "deferred_readiness.h"
#include <cerrno>
#include <unistd.h>
#if defined(__APPLE__)
#include <fcntl.h>
#include <sys/event.h>
#elif defined(__linux__)
#include <sys/epoll.h>
#endif

namespace gloin::tasks {
Readiness::~Readiness() { reset(); }

void Readiness::reset() {
    if (queue >= 0)
        close(queue);
    queue = -1;
}

int Readiness::update(int fd, uint64_t key, unsigned before, unsigned after) {
    const unsigned changed = before ^ after;
    if (changed != read && changed != write)
        return EINVAL;
    // Computation-only drivers and immediate I/O need no kernel descriptor.
    if (queue < 0) {
#if defined(__APPLE__)
        queue = kqueue();
        if (queue >= 0 && fcntl(queue, F_SETFD, FD_CLOEXEC) < 0) {
            const int error = errno;
            reset();
            return error;
        }
#elif defined(__linux__)
        queue = epoll_create1(EPOLL_CLOEXEC);
#endif
        if (queue < 0)
            return errno;
    }
#if defined(__APPLE__)
    // kqueue tracks the two filters independently, including on half-close.
    const bool adding = (after & changed) != 0;
    struct kevent64_s change{};
    EV_SET64(&change, fd, changed == read ? EVFILT_READ : EVFILT_WRITE, adding ? EV_ADD : EV_DELETE,
             0, 0, key, 0, 0);
    while (kevent64(queue, &change, 1, nullptr, 0, KEVENT_FLAG_IMMEDIATE, nullptr) < 0) {
        if (!adding && errno == ENOENT)
            return 0;
        if (errno != EINTR)
            return errno;
    }
#elif defined(__linux__)
    // epoll has one interest mask per descriptor. Preserve the opposite direction.
    struct epoll_event event{};
    event.data.u64 = key;
    if (after & read)
        event.events |= EPOLLIN | EPOLLRDHUP;
    if (after & write)
        event.events |= EPOLLOUT;
    const int op = !after ? EPOLL_CTL_DEL : before ? EPOLL_CTL_MOD : EPOLL_CTL_ADD;
    if (epoll_ctl(queue, op, fd, &event) < 0)
        return errno;
#endif
    return 0;
}

int Readiness::wait(Batch &batch, int timeout_ms) {
#if defined(__APPLE__)
    struct kevent64_s events[std::tuple_size_v<Batch>];
    const timespec limit{timeout_ms / 1000, (timeout_ms % 1000) * 1000000L};
    const int n = kevent64(queue, nullptr, 0, events, batch.size(),
                           timeout_ms ? 0 : KEVENT_FLAG_IMMEDIATE, &limit);
    for (int i = 0; i < n; ++i) {
        const auto &event = events[i];
        // EV_EOF can accompany buffered data. Let recv/send determine the outcome.
        batch[i] = {event.udata, event.filter == EVFILT_READ ? read : write,
                    event.flags & EV_ERROR ? static_cast<int>(event.data) : 0};
    }
#elif defined(__linux__)
    struct epoll_event events[std::tuple_size_v<Batch>];
    const int n = epoll_wait(queue, events, batch.size(), timeout_ms);
    for (int i = 0; i < n; ++i) {
        const auto flags = events[i].events;
        unsigned ready = 0;
        if (flags & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR))
            ready |= read;
        if (flags & (EPOLLOUT | EPOLLHUP | EPOLLERR))
            ready |= write;
        batch[i] = {events[i].data.u64, ready, 0};
    }
#endif
    return n < 0 ? (errno == EINTR ? 0 : -errno) : n;
}
} // namespace gloin::tasks
