#pragma once
#include "audio_level.h"

// Quiet is relative to the room calibration. Two consecutive loud blocks
// count as speech; a single ADC spike should not extend a recording.
enum { VOICE_START_WAIT_SAMPLES = AUDIO_SAMPLE_RATE * 5,
       VOICE_QUIET_SAMPLES = AUDIO_SAMPLE_RATE * 3 };

static inline float voice_activity_threshold(const audio_calibration_t *calibration)
{
    float threshold = calibration->threshold_rms * 1.4f;
#if FRIDAY_INMP441
    // At unity PCM16 gain, a very quiet boot should not classify faint room
    // fluctuations as speech. Calibration can raise this floor in louder rooms.
    if (threshold < 48.0f) threshold = 48.0f;
#endif
    return threshold;
}

typedef struct { unsigned quiet_samples, loud_samples; bool heard_command; } voice_silence_t;
static inline bool voice_silence_elapsed(voice_silence_t *gate, bool loud, unsigned samples)
{
    gate->loud_samples = loud ? gate->loud_samples + samples : 0;
    if (gate->loud_samples >= AUDIO_SAMPLE_RATE / 25) {
        gate->heard_command = true;
        gate->quiet_samples = 0;
    }
    else gate->quiet_samples += samples;
    unsigned limit = gate->heard_command ? VOICE_QUIET_SAMPLES : VOICE_START_WAIT_SAMPLES;
    return !loud && gate->quiet_samples >= limit;
}
