#include <math.h>
#include <stdint.h>

// Compiled by the platform C compiler, independently of Gloin lowering.
int8_t probe_i8(uint8_t x) { return x == UINT8_MAX ? INT8_MIN : 0; }
uint8_t probe_u8(int8_t x) { return x == INT8_MIN ? UINT8_MAX : 0; }
int16_t probe_i16(uint16_t x) { return x == UINT16_MAX ? INT16_MIN : 0; }
uint16_t probe_u16(int16_t x) { return x == INT16_MIN ? UINT16_MAX : 0; }

double probe_mixed(int32_t i, uint32_t u, int64_t wide, uint64_t bits, float a, double b,
                   const uint8_t *input, int8_t c, uint8_t d, int16_t e, uint16_t f) {
    if (i != INT32_MIN || u != UINT32_MAX || wide != INT64_MIN || bits != UINT64_MAX || !input ||
        *input != 255 || c != -119 || d != 254 || e != -32000 || f != 64000)
        return -1.0;
    return a + b;
}

float probe_float(int32_t finite) { return finite ? -0.5f : INFINITY; }

// The library owns the object. Its address must survive the round trip unchanged.
struct probe {
    int32_t value;
};
static const struct probe shared = {42};

const struct probe *probe_borrow(int32_t available) { return available ? &shared : 0; }

int32_t probe_read(const struct probe *handle) { return handle == &shared ? handle->value : -1; }
