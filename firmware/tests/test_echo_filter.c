#include "echo_filter.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

enum { BLOCK = 512, BLOCKS = 192, TRAIN = 128 };

int main(void)
{
    echo_filter_t filter = {0};
    int16_t reference[BLOCK];
    int16_t mic[BLOCK];
    int16_t near_end[BLOCK];
    int16_t delay[128] = {0};
    float last_reference = 0, last_highpass = 0;
    uint32_t noise = 1;
    double echo_energy = 0, residual_energy = 0, near_energy = 0, near_correlation = 0;
    for (unsigned block = 0; block < BLOCKS; ++block) {
        for (unsigned i = 0; i < BLOCK; ++i) {
            const unsigned pos = block * BLOCK + i;
            noise = 1664525 * noise + 1013904223;
            reference[i] = ((int32_t)(noise >> 16) - 32768) / 4;
            // The user keeps speaking even when the reply drops to a quiet passage.
            if (block >= TRAIN && block % 16 < 8) reference[i] /= 64;
            last_highpass = reference[i] - last_reference + 0.96907243f * last_highpass;
            last_reference = reference[i];
            delay[pos % 128] = last_highpass;
            const float echo = 0.45f * delay[(pos - 20) % 128] - 0.17f * delay[(pos - 76) % 128];
            near_end[i] = block < TRAIN ? 0 : 2100 * sinf(pos * 0.17f);
            mic[i] = echo + near_end[i];
            if (block >= TRAIN) echo_energy += echo * echo;
        }
        echo_filter_process(&filter, reference, mic, BLOCK);
        if (block < TRAIN) continue;
        for (unsigned i = 0; i < BLOCK; ++i) {
            const int residual = mic[i] - near_end[i];
            residual_energy += (double)residual * residual;
            near_energy += (double)near_end[i] * near_end[i];
            near_correlation += (double)mic[i] * near_end[i];
        }
    }
    assert(residual_energy < 0.05 * echo_energy);
    assert(near_correlation > 0.95 * near_energy && near_correlation < 1.05 * near_energy);
    printf("PASS: echo suppression %.1f dB with simultaneous near-end signal\n",
           10 * log10(echo_energy / residual_energy));
}
