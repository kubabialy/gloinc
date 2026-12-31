#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

// The Gloin package only sees pointers to this private C type.
struct ramp {
    uint32_t next;
};

struct ramp *ramp_open(uint32_t first) {
    if (first > UINT8_MAX)
        return NULL;
    struct ramp *state = malloc(sizeof(*state));
    if (state)
        state->next = first;
    return state;
}

int32_t ramp_write(struct ramp *state, uint8_t *out, size_t count) {
    if (!state || (!out && count))
        return -1;
    if (count > 256u - state->next)
        return -2;
    for (size_t i = 0; i < count; ++i)
        out[i] = (uint8_t)state->next++;
    return 0;
}

void ramp_close(struct ramp *state) { free(state); }
