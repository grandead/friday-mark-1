#include "wakeword.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wakeword_model.inc"

#include "log_mel.h"

enum { FEATURES = 13 };
#ifndef WAKEWORD_THRESHOLD
#define WAKEWORD_THRESHOLD 0.190629252116168f
#endif
#ifndef WAKEWORD_MATCH_COUNT
#define WAKEWORD_MATCH_COUNT 2
#endif
_Static_assert(WAKEWORD_MATCH_COUNT == 1 || WAKEWORD_MATCH_COUNT == 2, "Invalid match count");
typedef struct { float best, second; } match_scores_t;

struct wakeword {
    int16_t pcm[WAKEWORD_WINDOW];
    unsigned filled, cooldown, column;
    float window[WAKEWORD_WINDOW];
    complex_pair_t fft[WAKEWORD_WINDOW];
    float dp[2][TEMPLATE_FRAMES + TEMPLATE_COUNT];
    float previous_cost[TEMPLATE_FRAMES + TEMPLATE_COUNT];
};

void wakeword_reset(wakeword_t *s)
{
    s->filled = s->cooldown = s->column = 0;
    // Column zero permits starting at any input offset. The column before it
    // is unreachable, including by the two-input-frame DTW step.
    for (unsigned i = 0; i < TEMPLATE_FRAMES + TEMPLATE_COUNT; ++i) {
        s->dp[0][i] = s->dp[1][i] = s->previous_cost[i] = INFINITY;
    }
    unsigned offset = 0;
    for (unsigned t = 0; t < TEMPLATE_COUNT; ++t) {
        s->dp[0][offset] = 0;
        offset += template_lengths[t] + 1;
    }
}

wakeword_t *wakeword_create(void)
{
    wakeword_t *s = malloc(sizeof(*s));
    if (s) wakeword_reset(s);
    return s;
}

float wakeword_threshold(void)
{
    return WAKEWORD_THRESHOLD;
}

static void features(wakeword_t *s, float vector[FEATURES])
{
    float bands[BANDS];
    log_mel(s->pcm, s->window, s->fft, bands);
    float norm = 0;
    for (unsigned k = 0; k < FEATURES; ++k) {
        float value = 0;
        for (unsigned b = 0; b < BANDS; ++b) value += bands[b] * dct[k*BANDS + b];
        vector[k] = value;
        norm += value * value;
    }
    const float scale = 1.0f / fmaxf(sqrtf(norm), 1e-9f);
    for (unsigned k = 0; k < FEATURES; ++k) vector[k] *= scale;
}

static match_scores_t match(wakeword_t *s, const float vector[FEATURES])
{
    float best = INFINITY, second = INFINITY;
    float *prev = s->dp[s->column], *dest = s->dp[1 - s->column];
    float *last_cost = s->previous_cost;
    const float *ref = template_vectors;
    for (int t = 0; t < TEMPLATE_COUNT; ++t) {
        const int n = template_lengths[t];
        float older = dest[0], preceding_cost = INFINITY;
        dest[0] = 0;
        for (int i = 1; i <= n; ++i) {
            float dot = 0;
            for (int k = 0; k < FEATURES; ++k) dot += vector[k] * *ref++;
            const float cost = fmaxf(0, 1.0f - dot);
            float next = prev[i-1] + cost;
            if (i > 1) next = fminf(next, prev[i-2] + preceding_cost + cost);
            next = fminf(next, older + 0.5f * (last_cost[i] + cost));
            older = dest[i];
            dest[i] = next;
            last_cost[i] = preceding_cost = cost;
        }
        float score = dest[n] / n;
#ifdef WAKEWORD_INDIVIDUAL_THRESHOLDS
        score -= template_offsets[t];
#endif
        if (score < best) { second = best; best = score; }
        else if (score < second) second = score;
        prev += n + 1;
        dest += n + 1;
        last_cost += n + 1;
    }
    s->column ^= 1;
    return (match_scores_t){best, second};
}

size_t wakeword_push(wakeword_t *s, const int16_t *pcm, size_t count, float *score, bool *hit)
{
    const size_t space = WAKEWORD_WINDOW - s->filled;
    const size_t take = count < space ? count : space;
    memcpy(s->pcm + s->filled, pcm, take * sizeof(*pcm));
    s->filled += take;
    *score = INFINITY;
    *hit = false;
    if (s->filled == WAKEWORD_WINDOW) {
        float vector[FEATURES];
        features(s, vector);
        const match_scores_t matches = match(s, vector);
#ifdef WAKEWORD_INDIVIDUAL_THRESHOLDS
        // Two different templates must clear their own cutoff in the same frame.
        *score = matches.second;
#else
        *score = WAKEWORD_MATCH_COUNT == 1 ? matches.best : 0.5f * (matches.best + matches.second);
#endif
        if (s->cooldown) --s->cooldown;
        if (!s->cooldown && *score <= WAKEWORD_THRESHOLD) {
            *hit = true;
            s->cooldown = WAKEWORD_RATE / WAKEWORD_HOP;
        }
        s->filled -= WAKEWORD_HOP;
        memmove(s->pcm, s->pcm + WAKEWORD_HOP, s->filled * sizeof(*pcm));
    }
    return take;
}
