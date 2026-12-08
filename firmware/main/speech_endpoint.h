#pragma once

#include "fvad.h"
#include "voice_capture.h"

enum { SPEECH_FRAME_SAMPLES = AUDIO_SAMPLE_RATE / 100 };

typedef struct {
    Fvad *vad;
    int16_t frame[SPEECH_FRAME_SAMPLES];
    size_t filled;
} speech_endpoint_t;

bool speech_endpoint_init(speech_endpoint_t *state);
void speech_endpoint_reset(speech_endpoint_t *state);
bool speech_endpoint_elapsed(speech_endpoint_t *state, voice_silence_t *timer,
                             const int16_t *pcm, size_t count);
