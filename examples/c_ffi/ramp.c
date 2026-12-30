#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

// Only C knows the handle layout. The public interface uses a byte pointer.
struct ramp {
    uint32_t next;
};

uint8_t *ramp_open(uint32_t first) {
    if (first > UINT8_MAX)
        return NULL;
    struct ramp *state = malloc(sizeof(*state));
    if (state)
        state->next = first;
    return (uint8_t *)state;
}

int32_t ramp_write(uint8_t *handle, uint8_t *out, size_t count) {
    struct ramp *state = (struct ramp *)handle;
    if (!state || (!out && count))
        return -1;
    if (count > 256u - state->next)
        return -2;
    for (size_t i = 0; i < count; ++i)
        out[i] = (uint8_t)state->next++;
    return 0;
}

void ramp_close(uint8_t *handle) { free(handle); }
