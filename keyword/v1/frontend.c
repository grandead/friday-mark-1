#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include "../v0/esp32/wakeword.h"
#include "dsp.inc"
#include "../v0/esp32/log_mel.h"

int extract(const int16_t *pcm, size_t count, float *result) {
    float window[WAKEWORD_WINDOW];
    complex_pair_t spectrum[WAKEWORD_WINDOW];
    int frames = 0;
    for (size_t pos = 0; pos + WAKEWORD_WINDOW <= count; pos += 2 * WAKEWORD_HOP) {
        log_mel(pcm + pos, window, spectrum, result);
        result += BANDS;
        frames++;
    }
    return frames;
}
