#pragma once
#include "audio_level.h"

// WebRTC VAD can mark several frames after a click as speech. Require a
// longer run of positive decisions before starting or extending the command.
enum { VOICE_START_WAIT_SAMPLES = AUDIO_SAMPLE_RATE * 5,
       VOICE_QUIET_SAMPLES = AUDIO_SAMPLE_RATE * 2,
#if FRIDAY_INMP441 && !FRIDAY_RAM_CAPTURE_TEST
       VOICE_CONFIRM_SAMPLES = AUDIO_SAMPLE_RATE * 150 / 1000
#else
       VOICE_CONFIRM_SAMPLES = AUDIO_SAMPLE_RATE / 25
#endif
};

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
    if (gate->loud_samples >= VOICE_CONFIRM_SAMPLES) {
        gate->heard_command = true;
        gate->quiet_samples = 0;
    }
    else gate->quiet_samples += samples;
    unsigned limit = gate->heard_command ? VOICE_QUIET_SAMPLES : VOICE_START_WAIT_SAMPLES;
    return !loud && gate->quiet_samples >= limit;
}
