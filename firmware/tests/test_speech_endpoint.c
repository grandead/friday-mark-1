#include "speech_endpoint.h"

#include <assert.h>
#include <math.h>

int main(void)
{
    speech_endpoint_t endpoint = {0};
    assert(speech_endpoint_init(&endpoint));
    voice_silence_t timer = {0};
    int16_t block[512] = {0};

    // 512-sample DMA packets do not divide evenly into 160-sample VAD frames.
    unsigned remaining = 5 * AUDIO_SAMPLE_RATE - 1;
    while (remaining) {
        size_t count = remaining < 512 ? remaining : 512;
        assert(!speech_endpoint_elapsed(&endpoint, &timer, block, count));
        remaining -= count;
    }
    assert(speech_endpoint_elapsed(&endpoint, &timer, block, 1));
    assert(!timer.heard_command);

    // Interrupted voiced harmonics with a one-second pause, followed by quiet.
    speech_endpoint_reset(&endpoint);
    timer = (voice_silence_t){0};
    unsigned end = 0;
    for (unsigned frame = 0; frame < 5 * AUDIO_SAMPLE_RATE / 512; ++frame) {
        for (unsigned i = 0; i < 512; ++i) {
            double t = (frame * 512 + i) / (double)AUDIO_SAMPLE_RATE;
            double phase = 2 * 3.14159265 * (140 * t + 15 * t * t);
            block[i] = 0;
            if (t < 0.6 || (t > 1.6 && t < 2.2))
                block[i] = (int16_t)(1600 * sin(phase) + 600 * sin(4 * phase) + 400 * sin(9 * phase));
        }
        if (speech_endpoint_elapsed(&endpoint, &timer, block, 512)) {
            end = (frame + 1) * 512;
            break;
        }
    }
    assert(timer.heard_command);
    assert(end >= 4 * AUDIO_SAMPLE_RATE && end < 4.7 * AUDIO_SAMPLE_RATE);
    fvad_free(endpoint.vad);
}
