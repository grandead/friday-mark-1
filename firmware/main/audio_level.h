#pragma once
#include "mic_sample.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    float dc;
    float rms;
    bool clipped;
    bool bias_ok;
    bool calibrating;
    float noise_rms;
} audio_level_t;

enum {
#if FRIDAY_INMP441 && !FRIDAY_RAM_CAPTURE_TEST
    AUDIO_SAMPLE_RATE = 16000,
#else
    AUDIO_SAMPLE_RATE = 20000,
#endif
    AUDIO_CAL_WARMUP_SAMPLES = AUDIO_SAMPLE_RATE / 2,
    AUDIO_CAL_MEASURE_SAMPLES = AUDIO_SAMPLE_RATE * 5 / 2,
    AUDIO_CAL_BINS = 128,
};

typedef struct {
    unsigned warmup_left;
    unsigned measured_samples;
    unsigned histogram[AUDIO_CAL_BINS];
    float noise_rms;
    float threshold_rms;
    bool ready;
} audio_calibration_t;

// Measure AC RMS in PCM16 units for I2S or ADC counts for MAX9814.
audio_level_t audio_level_measure(const mic_sample_t *samples, size_t count);

#if FRIDAY_INMP441
typedef struct {
    float x1, x2, y1, y2, lowpass;
    bool initialized;
} voice_band_t;

// Continuous speech-band RMS for calibration and voice endpoint detection.
float voice_band_rms(voice_band_t *state, const int16_t *pcm, size_t count);
#endif

void audio_calibration_reset(audio_calibration_t *calibration);
// First 0.5 s settles the input; the following 2.5 s measures the background.
// The calibrated noise floor is used for voice endpoint detection.
void audio_calibration_apply(audio_calibration_t *calibration, audio_level_t *level,
                             unsigned sample_count);
