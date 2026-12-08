#include "audio_level.h"
#include "adc_oversampling.h"

#include <math.h>
#include <string.h>

#if FRIDAY_INMP441
float voice_band_rms(voice_band_t *state, const int16_t *pcm, size_t count)
{
    if (!count) return 0;
    if (!state->initialized) {
        state->x1 = state->x2 = pcm[0];
        state->initialized = true;
    }
    // Second-order Butterworth high-pass (300 Hz) followed by
    // a one-pole low-pass (3.7 kHz). Preserve both histories across DMA frames.
#if FRIDAY_RAM_CAPTURE_TEST
    const float b0 = 0.93552671f, a1 = 1.86689228f, a2 = -0.87521455f, lp = 0.68726193f;
#else
    const float b0 = 0.920066158f, a1 = 1.833732659f, a2 = -0.846531975f, lp = 0.766129235f;
#endif
    float energy = 0;
    for (size_t i = 0; i < count; ++i) {
        float x = pcm[i];
        float high = b0 * (x - 2 * state->x1 + state->x2)
                   + a1 * state->y1 + a2 * state->y2;
        state->x2 = state->x1;
        state->x1 = x;
        state->y2 = state->y1;
        state->y1 = high;
        state->lowpass += lp * (high - state->lowpass);
        energy += state->lowpass * state->lowpass;
    }
    return sqrtf(energy / count);
}
#endif

audio_level_t audio_level_measure(const mic_sample_t *samples, size_t count)
{
    audio_level_t result = {0};
    if (samples == NULL || count == 0) {
        return result;
    }

    double sum = 0;
    double sum_squared = 0;
    for (size_t i = 0; i < count; ++i) {
        const double sample = samples[i];
        sum += sample;
        sum_squared += sample * sample;
#if FRIDAY_INMP441
        result.clipped |= samples[i] == INT16_MIN || samples[i] == INT16_MAX;
#else
        result.clipped |= samples[i] <= ADC_CLIP_LOW * ADC_READINGS_PER_SAMPLE ||
                          samples[i] >= ADC_CLIP_HIGH * ADC_READINGS_PER_SAMPLE;
#endif
    }
    const double mean = sum / count;
    const double variance = fmax(0, sum_squared / count - mean * mean);
#if FRIDAY_INMP441
    result.dc = (float)mean;
    result.rms = (float)sqrt(variance);
    // A working MEMS microphone produces varying samples even in a quiet room.
    result.bias_ok = variance > 0;
#else
    result.dc = (float)(mean / ADC_READINGS_PER_SAMPLE);
    result.rms = (float)(sqrt(variance) / ADC_READINGS_PER_SAMPLE);
    result.bias_ok = result.dc >= 100 && result.dc <= 3900;
#endif

    return result;
}

void audio_calibration_reset(audio_calibration_t *calibration)
{
    memset(calibration, 0, sizeof(*calibration));
    calibration->warmup_left = AUDIO_CAL_WARMUP_SAMPLES;
}

void audio_calibration_apply(audio_calibration_t *calibration, audio_level_t *level,
                             unsigned sample_count)
{
    if (!calibration->ready) {
        level->calibrating = true;
        // A disconnected/railed input must not become the background reference.
        if (!level->bias_ok || level->clipped) {
            audio_calibration_reset(calibration);
            return;
        }
        const unsigned settling = sample_count < calibration->warmup_left
                                      ? sample_count : calibration->warmup_left;
        calibration->warmup_left -= settling;
        sample_count -= settling;
        const unsigned remaining = AUDIO_CAL_MEASURE_SAMPLES - calibration->measured_samples;
        if (sample_count > remaining) sample_count = remaining;

        // A sample-weighted histogram approximates the 90th percentile RMS.
        // A brief click during setup does not define the entire noise floor.
        int bin = (int)(fmaxf(0, level->rms) / 16.0f);
        if (bin >= AUDIO_CAL_BINS) bin = AUDIO_CAL_BINS - 1;
        calibration->histogram[bin] += sample_count;
        calibration->measured_samples += sample_count;
        if (calibration->measured_samples < AUDIO_CAL_MEASURE_SAMPLES) return;

        unsigned cumulative = 0;
        for (int i = 0; i < AUDIO_CAL_BINS; ++i) {
            cumulative += calibration->histogram[i];
            if (cumulative >= (AUDIO_CAL_MEASURE_SAMPLES * 9) / 10) {
                calibration->noise_rms = (i + 1) * 16.0f;
                break;
            }
        }
        // Margin suppresses normal fluctuations. A very loud calibration has
        // insufficient headroom: wait for a quieter interval and try again.
        calibration->threshold_rms = calibration->noise_rms * 1.25f;
        if (calibration->threshold_rms >= 1800.0f) {
            audio_calibration_reset(calibration);
            return;
        }
        calibration->ready = true;
    }

    level->calibrating = false;
    level->noise_rms = calibration->noise_rms;
}
