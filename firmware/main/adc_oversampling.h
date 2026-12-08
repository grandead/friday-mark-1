#pragma once

#include <stdbool.h>
#include <stdint.h>

#if FRIDAY_ADC_OVERSAMPLING
enum { ADC_READINGS_PER_SAMPLE = 4 };
#else
enum { ADC_READINGS_PER_SAMPLE = 1 };
#endif

enum { ADC_CLIP_LOW = 5, ADC_CLIP_HIGH = 4090 };

typedef struct {
    unsigned count;
    uint16_t sum;
} adc_average_t;

// Keep the sum so PCM conversion can retain fractional ADC counts.
static inline bool adc_average_push(adc_average_t *state, uint16_t reading, uint16_t *sample)
{
    state->sum += reading;
    if (++state->count < ADC_READINGS_PER_SAMPLE) return false;
    *sample = state->sum;
    state->sum = 0;
    state->count = 0;
    return true;
}
