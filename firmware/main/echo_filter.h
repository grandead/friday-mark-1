#pragma once

#include <stddef.h>
#include <stdint.h>

enum { ECHO_TAPS = 256 };

typedef struct {
    float weights[ECHO_TAPS];
    float history[ECHO_TAPS * 2];
    float recent_energy, echo_level, residual_level;
    float previous_input, previous_output;
    unsigned head, warmup_updates;
} echo_filter_t;

void echo_filter_process(echo_filter_t *filter, const int16_t *reference, int16_t *mic, size_t count);
