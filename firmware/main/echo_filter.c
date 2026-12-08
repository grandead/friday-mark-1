#include "echo_filter.h"
#include <math.h>
#include <stdbool.h>

void echo_filter_process(echo_filter_t *filter, const int16_t *reference, int16_t *mic, size_t count)
{
    // Recompute once per block so round-off cannot accumulate across a long answer.
    float energy = 0;
    for (unsigned tap = 0; tap < ECHO_TAPS; ++tap) energy += filter->history[tap] * filter->history[tap];
    for (size_t i = 0; i < count; ++i) {
        // Match the microphone's 80 Hz high-pass before fitting the echo path.
        float sample = reference[i] - filter->previous_input + 0.96907243f * filter->previous_output;
        filter->previous_input = reference[i];
        filter->previous_output = sample;

        const unsigned head = (filter->head - 1) & (ECHO_TAPS - 1);
        filter->head = head;
        const float expired = filter->history[head];
        energy += sample * sample - expired * expired;
        filter->history[head + ECHO_TAPS] = filter->history[head] = sample;
        const float *history = filter->history + head;

        float echo = 0;
        for (unsigned tap = 0; tap < ECHO_TAPS; ++tap) echo += filter->weights[tap] * history[tap];
        const float residual = mic[i] - echo;
        if (i % 4 == 0) {
            filter->recent_energy = fmaxf(energy, 0.9992f * filter->recent_energy);
            filter->echo_level += 0.015625f * (fabsf(echo) - filter->echo_level);
            filter->residual_level += 0.0625f * (fabsf(residual) - filter->residual_level);
            const bool warmup = filter->warmup_updates < 4000;
            // Avoid fitting the user's speech during quiet playback or strong overlap.
            const bool overlap = !warmup && filter->residual_level > 0.6f * filter->echo_level + 32;
            if (energy > 1048576 && energy > 0.08f * filter->recent_energy &&
                mic[i] != INT16_MIN && mic[i] != INT16_MAX) {
                if (warmup) ++filter->warmup_updates;
                const float rate = warmup ? 0.35f : overlap ? 0.001f : 0.10f;
                const float bounded = fminf(4096, fmaxf(-4096, residual));
                const float step = rate * bounded / (energy + 0.05f * filter->recent_energy + 1048576);
                for (unsigned tap = 0; tap < ECHO_TAPS; ++tap) filter->weights[tap] += step * history[tap];
            }
        }
        mic[i] = residual < INT16_MIN ? INT16_MIN : residual > INT16_MAX ? INT16_MAX : (int16_t)residual;
    }
}
