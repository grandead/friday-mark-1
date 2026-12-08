#pragma once
#include <stddef.h>
#include <stdint.h>

// 16 kHz microphone -> 20 kHz detector only. Five fractional delays, 33
// Blackman-windowed sinc taps, unity DC gain in Q15, 16 input samples latency.
enum { WAKE_FIR_TAPS = 33, WAKE_FIR_DELAY = 16 };
typedef struct {
    int16_t history[2 * WAKE_FIR_TAPS];
    unsigned head, phase;
} wake_upsampler_t;
static const int32_t wake_fir[5][WAKE_FIR_TAPS] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32768, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, -1, 6, -16, 33, -61, 104, -166, 254, -378, 549, -787, 1130, -1661, 2617, -5032, 30676, 7548, -3199, 1898, -1249, 853, -587, 400, -267, 173, -108, 63, -35, 17, -7, 1, 0},
    {0, -2, 10, -26, 53, -97, 165, -263, 403, -596, 862, -1229, 1748, -2534, 3889, -6992, 24862, 16315, -5833, 3314, -2137, 1442, -985, 668, -445, 287, -178, 105, -57, 28, -11, 2, 0},
    {0, -2, 10, -26, 53, -96, 162, -258, 394, -582, 839, -1189, 1678, -2401, 3601, -6137, 16627, 24550, -6688, 3601, -2270, 1513, -1025, 692, -458, 295, -183, 107, -58, 28, -11, 2, 0},
    {0, -1, 6, -16, 32, -59, 99, -157, 239, -352, 505, -712, 998, -1412, 2076, -3387, 7741, 30480, -4844, 2439, -1497, 984, -661, 443, -292, 188, -116, 68, -37, 18, -7, 2, 0},
};

static inline size_t wake_upsample(wake_upsampler_t *s, const int16_t *in, size_t count, int16_t *out)
{
    size_t written = 0;
    for (size_t i = 0; i < count; ++i) {
        s->head = s->head ? s->head - 1 : WAKE_FIR_TAPS - 1;
        s->history[s->head] = s->history[s->head + WAKE_FIR_TAPS] = in[i];
        s->phase += 5;
        while (s->phase >= 4) {
            s->phase -= 4;
            int64_t sum = 0;
            for (unsigned k = 0; k < WAKE_FIR_TAPS; ++k)
                sum += (int32_t)s->history[s->head + k] * wake_fir[s->phase][k];
            int32_t sample = (sum + 16384) >> 15;
            out[written++] = sample > INT16_MAX ? INT16_MAX : sample < INT16_MIN ? INT16_MIN : sample;
        }
    }
    return written;
}

// Map an exclusive detector endpoint back to the original capture timeline.
static inline unsigned wake_input_end(unsigned outputs, unsigned initial_phase)
{
    return (outputs * 4 - initial_phase + 4) / 5 - WAKE_FIR_DELAY;
}
