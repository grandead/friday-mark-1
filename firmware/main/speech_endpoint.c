#include "speech_endpoint.h"

#include <string.h>

_Static_assert(AUDIO_SAMPLE_RATE == 16000, "Live INMP441 speech detector needs 16 kHz");

void speech_endpoint_reset(speech_endpoint_t *state)
{
    fvad_reset(state->vad);
    fvad_set_sample_rate(state->vad, AUDIO_SAMPLE_RATE);
    fvad_set_mode(state->vad, 3);
    state->filled = 0;
}

bool speech_endpoint_init(speech_endpoint_t *state)
{
    state->vad = fvad_new();
    if (!state->vad) return false;
    speech_endpoint_reset(state);
    return true;
}

bool speech_endpoint_elapsed(speech_endpoint_t *state, voice_silence_t *timer,
                             const int16_t *pcm, size_t count)
{
    // A microphone block contains 512 samples. Carry the unfinished 10 ms
    // analysis frame into the next call without padding or dropping samples.
    while (count) {
        size_t take = SPEECH_FRAME_SAMPLES - state->filled;
        if (take > count) take = count;
        memcpy(state->frame + state->filled, pcm, take * sizeof(*pcm));
        state->filled += take;
        pcm += take;
        count -= take;
        if (state->filled == SPEECH_FRAME_SAMPLES) {
            state->filled = 0;
            bool speech = fvad_process(state->vad, state->frame, SPEECH_FRAME_SAMPLES) == 1;
            if (voice_silence_elapsed(timer, speech, SPEECH_FRAME_SAMPLES)) return true;
        }
    }
    return false;
}
