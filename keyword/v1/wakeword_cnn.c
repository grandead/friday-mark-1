#include "../v0/esp32/wakeword.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "wakeword_cnn.inc"
#include "../v0/esp32/log_mel.h"

struct wakeword {
    int16_t pcm[WAKEWORD_WINDOW];
    unsigned filled, cooldown, skip;
    float window[WAKEWORD_WINDOW];
    complex_pair_t fft[WAKEWORD_WINDOW];
    float history[CNN_HISTORY];
    unsigned position[CNN_LAYERS];
};

void wakeword_reset(wakeword_t *state) {
    memset(state, 0, sizeof(*state));
}

wakeword_t *wakeword_create(void) {
    return calloc(1, sizeof(wakeword_t));
}

float wakeword_threshold(void) {
    // All firmware backends report a lower-is-better score.
    return -CNN_CUTOFF;
}

static float infer(wakeword_t *state) {
    float bands[BANDS];
    log_mel(state->pcm, state->window, state->fft, bands);
    float mean = 0;
    for (unsigned i = 0; i < BANDS; ++i) mean += bands[i];
    mean /= BANDS;
    for (unsigned i = 0; i < BANDS; ++i)
        bands[i] = fminf(4, fmaxf(-4, (bands[i] - mean) * .25f));

    float activations[2][CNN_CHANNELS];
    const float *current = bands;
    float *ring = state->history;
    unsigned width = BANDS;
    for (unsigned layer = 0; layer < CNN_LAYERS; ++layer) {
        const unsigned d = dilations[layer], pos = state->position[layer];
        float *oldest = ring + pos * width;
        const float *middle = ring + ((pos + d) % (2 * d)) * width;
        const float *kernel = kernels[layer];
        float *output = activations[layer % 2];
        for (unsigned out = 0; out < CNN_CHANNELS; ++out) {
            float sum = biases[layer][out];
            for (unsigned i = 0; i < width; ++i) sum += oldest[i] * *kernel++;
            for (unsigned i = 0; i < width; ++i) sum += middle[i] * *kernel++;
            for (unsigned i = 0; i < width; ++i) sum += current[i] * *kernel++;
            output[out] = fmaxf(0, sum);
        }
        memcpy(oldest, current, width * sizeof(float));
        state->position[layer] = (pos + 1) % (2 * d);
        ring += 2 * d * width;
        current = output;
        width = CNN_CHANNELS;
    }
    float logit = readout_bias[0];
    for (unsigned i = 0; i < CNN_CHANNELS; ++i) logit += current[i] * readout[i];
    return -logit;
}

size_t wakeword_push(wakeword_t *s, const int16_t *pcm, size_t count, float *score, bool *hit) {
    const size_t space = WAKEWORD_WINDOW - s->filled;
    const size_t take = count < space ? count : space;
    memcpy(s->pcm + s->filled, pcm, take * sizeof(*pcm));
    s->filled += take;
    *score = INFINITY;
    *hit = false;
    if (s->filled == WAKEWORD_WINDOW) {
        if (s->cooldown) --s->cooldown;
        if (!s->skip) {
            *score = infer(s);
            if (!s->cooldown && *score <= wakeword_threshold()) {
                *hit = true;
                s->cooldown = WAKEWORD_RATE / WAKEWORD_HOP;
            }
        }
        s->skip ^= 1;
        s->filled -= WAKEWORD_HOP;
        memmove(s->pcm, s->pcm + WAKEWORD_HOP, s->filled * sizeof(*pcm));
    }
    return take;
}
