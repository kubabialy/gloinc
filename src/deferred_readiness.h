#pragma once

#include <array>
#include <cstdint>

namespace gloin::tasks {

// Each driver owns one level-triggered queue. Only a blocked direction is watched.
// The kernel returns the connection key, never a pointer into a task frame.
class Readiness {
  public:
    static constexpr unsigned read = 1, write = 2;
    struct Event {
        uint64_t key;
        unsigned directions;
        int error;
    };
    using Batch = std::array<Event, 64>;

    Readiness() = default;
    ~Readiness();
    Readiness(const Readiness &) = delete;
    Readiness &operator=(const Readiness &) = delete;

    // Change one direction at a time. Return zero or the native error number.
    int update(int fd, uint64_t key, unsigned before, unsigned after);
    // Return the event count or a negative errno. Interruption returns control
    // to the driver to recompute the remaining time from its absolute deadline.
    int wait(Batch &batch, int timeout_ms);
    void reset();

  private:
    int queue = -1;
};
} // namespace gloin::tasks
