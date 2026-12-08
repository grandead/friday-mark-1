/* Exercise the normal streaming entry point with blocks crossing frame boundaries. */
#include "../v0/esp32/wakeword.h"
#include <math.h>
#include <stdlib.h>

int replay(const int16_t *audio, size_t count, float *scores, bool *hits) {
    wakeword_t *state = wakeword_create();
    if (!state) return -1;
    int frames = 0;
    for (size_t pos = 0; pos < count;) {
        size_t left = count - pos;
        float score;
        bool hit;
        pos += wakeword_push(state, audio + pos, left < 313 ? left : 313, &score, &hit);
        if (pos >= WAKEWORD_WINDOW && (pos - WAKEWORD_WINDOW) % WAKEWORD_HOP == 0) {
            scores[frames] = score;
            hits[frames++] = hit;
        }
    }
    free(state);
    return frames;
}
