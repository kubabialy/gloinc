#include "deferred_peer.h"
#include "deferred_runtime.h"
#include "stdlib_runtime.h"
#include "time_runtime.h"
#include <sys/socket.h>
#include <unistd.h>

// A thread-local clock makes scheduling observable without racing a peer thread.
// The first clock read belongs to the waiting reader. Only collection of the
// marker permits sending. Virtual time advances even if a regression stalls it.
namespace {
struct Peer {
    int socket;
    uint32_t phase = 0;
    uint64_t tick = 0;
    bool sent = false;
    bool withholding;
    ~Peer() { close(socket); }
};
int32_t read_clock(void *data, uint64_t *now, int32_t *) {
    auto &peer = *static_cast<Peer *>(data);
    if (peer.phase == 7 && !peer.sent && !peer.withholding) {
        const unsigned char byte = 31;
        if (send(peer.socket, &byte, 1, 0) != 1)
            return GLOIN_STD_IO_ERROR;
        peer.sent = true;
        peer.tick = 100;
    }
    *now = peer.tick++;
    return GLOIN_STD_OK;
}

int32_t exercise(GloinDrive drive, bool withholding) {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0)
        return -1;
    gloin::tasks::Driver executor(2, 512, sockets[0]);
    Peer peer{sockets[1], 0, 0, false, withholding};
    GloinClockSource clock{read_clock, &peer};
    auto *scope = gloin_time_clock_push(&clock);
    if (!scope)
        return -2;
    const auto key = executor.connection_key();
    const uint64_t deadline[]{0, 120};
    const auto result = drive(executor.reference(), &key, deadline, &peer.phase);
    if (gloin_time_clock_pop(scope) || peer.phase != 7 || peer.sent == withholding)
        return -3;
    return result;
}
} // namespace

extern "C" int32_t test_deferred_peer(GloinDrive drive) {
    if (exercise(drive, true) != GLOIN_STD_TIMED_OUT)
        return -4;
    return exercise(drive, false);
}
