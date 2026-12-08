#pragma once

#include <stddef.h>
#include <stdint.h>

// L/R is grounded. Philips I2S carries the signed 24-bit sample MSB first
// in the left 32-bit slot. Ignore the right slot and the unused low bits.
static inline void inmp441_unpack_left(const int32_t *stereo, int16_t *mono, size_t frames)
{
    for (size_t i = 0; i < frames; ++i) mono[i] = stereo[2 * i] >> 16;
}
