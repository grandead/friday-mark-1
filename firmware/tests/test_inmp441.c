#include "audio_level.h"
#include "audio_pcm.h"
#include "inmp441.h"
#include "voice_capture.h"
#include "../../keyword/v0/esp32/wakeword_upsample.h"

#include <assert.h>
#include <math.h>
#include <string.h>

static void check_command_wait(void)
{
    voice_silence_t timer = {0};
    assert(!voice_silence_elapsed(&timer, false, VOICE_START_WAIT_SAMPLES - 513));
    assert(!voice_silence_elapsed(&timer, true, 512)); // isolated noise
    assert(voice_silence_elapsed(&timer, false, 1));
    timer = (voice_silence_t){0};
    assert(!voice_silence_elapsed(&timer, false, VOICE_START_WAIT_SAMPLES - 512));
    assert(!voice_silence_elapsed(&timer, true, 512));
    assert(!voice_silence_elapsed(&timer, true, VOICE_CONFIRM_SAMPLES - 512)); // late command
    assert(timer.heard_command);
    assert(!voice_silence_elapsed(&timer, false, AUDIO_SAMPLE_RATE));
    assert(!voice_silence_elapsed(&timer, true, 512));
    assert(!voice_silence_elapsed(&timer, true, VOICE_CONFIRM_SAMPLES - 512)); // resumed speech starts a new timeout
    assert(!voice_silence_elapsed(&timer, false, 2 * AUDIO_SAMPLE_RATE - 1));
    assert(voice_silence_elapsed(&timer, false, 1));
}

static void check_detector_rate(void)
{
    _Static_assert(AUDIO_SAMPLE_RATE == 16000, "Live I2S and WAV must use 16 kHz");
    int16_t input[512], whole[640], chunks[640];
    for (unsigned i = 0; i < 512; ++i) input[i] = i < 256 ? 1000 : -2000;
    wake_upsampler_t a = {0}, b = {0};
    assert(wake_upsample(&a, input, 512, whole) == 640);
    size_t written = wake_upsample(&b, input, 17, chunks);
    written += wake_upsample(&b, input + 17, 495, chunks + written);
    assert(written == 640 && memcmp(whole, chunks, sizeof(whole)) == 0);
    for (unsigned i = 50; i < 300; ++i) assert(whole[i] == 1000);
    for (unsigned i = 400; i < 640; ++i) assert(whole[i] == -2000);
    assert(wake_input_end(640, 0) == 512 - WAKE_FIR_DELAY);
    assert(17 + wake_input_end(619, 1) == 512 - WAKE_FIR_DELAY);
}

static void check_voice_endpoint(void)
{
    int16_t block[512];
    voice_band_t band = {0};
    voice_silence_t gate = {0};
    audio_calibration_t room = {.threshold_rms = 20};
    const float threshold = voice_activity_threshold(&room);
    assert(threshold == 48);
    room.threshold_rms = 100;
    assert(voice_activity_threshold(&room) == 140);
    unsigned first_quiet = 0;
    for (unsigned frame = 0; frame < 34 + VOICE_QUIET_SAMPLES / 512; ++frame) {
        for (unsigned i = 0; i < 512; ++i) {
            double t = (frame * 512 + i) * 6.28318530718 / AUDIO_SAMPLE_RATE;
            block[i] = (int16_t)(250 * sin(90 * t) + (frame < 32 ? 150 * sin(900 * t) : 0));
        }
        bool loud = voice_band_rms(&band, block, 512) > threshold;
        if (frame < 32) assert(loud);
        if (frame > 32) {
            assert(!loud);
            assert(audio_level_measure(block, 512).rms > threshold);
        }
        if (!loud && !first_quiet) first_quiet = frame;
        bool ended = voice_silence_elapsed(&gate, loud, 512);
        assert(ended == (first_quiet && (frame - first_quiet + 1) * 512 >= VOICE_QUIET_SAMPLES));
    }
}

int main(void)
{
    check_voice_endpoint();
    check_command_wait();
    check_detector_rate();
    const int32_t stereo[] = {
        INT32_MAX, INT32_MIN, INT32_MIN, INT32_MAX, -256, 0, 0x1234ff00, -1,
    };
    int16_t mono[4];
    inmp441_unpack_left(stereo, mono, 4);
    assert(mono[0] == INT16_MAX && mono[1] == INT16_MIN);
    assert(mono[2] == -1 && mono[3] == 0x1234);
    assert(audio_level_measure(mono, 4).clipped);

    const int16_t silent_line[] = {0, 0, 0, 0};
    audio_calibration_t calibration;
    audio_calibration_reset(&calibration);
    audio_level_t level = audio_level_measure(silent_line, 4);
    assert(!level.bias_ok);
    audio_calibration_apply(&calibration, &level, AUDIO_SAMPLE_RATE * 3);
    assert(!calibration.ready);

    const int16_t room[] = {-4, 4, -4, 4};
    level = audio_level_measure(room, 4);
    assert(level.dc == 0 && level.rms == 4 && level.bias_ok && !level.clipped);
    audio_calibration_apply(&calibration, &level, AUDIO_SAMPLE_RATE * 3);
    assert(calibration.ready && level.rms < calibration.threshold_rms);
    const int16_t voice[] = {0, 1000, -1000, 0};
    assert(audio_level_measure(voice, 4).rms > calibration.threshold_rms * 1.4f);
    audio_pcm_filter_t filter = {0};
    audio_pcm_convert(&filter, voice, mono, 4);
    assert(mono[0] == 0 && mono[1] == 1000 && mono[2] < -1000);
}
