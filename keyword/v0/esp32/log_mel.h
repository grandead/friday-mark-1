#pragma once

// Include after the model tables, audio constants and math declarations.
enum { BANDS = 32 };
typedef struct { float re, im; } complex_pair_t;

// Mixed-radix FFT, 500 = 4 * 5 * 5 * 5. Keeping the original window length
// preserves the 40 Hz bin grid used to train and test the templates on Mac.
static void fft(complex_pair_t *out, const float *in, int n, int stride)
{
    const int radix = n == WAKEWORD_WINDOW ? 4 : 5;
    const int width = n / radix;
    if (width == 1) {
        for (int j = 0; j < radix; ++j) out[j] = (complex_pair_t){in[j * stride], 0};
    } else {
        for (int j = 0; j < radix; ++j)
            fft(out + j * width, in + j * stride, width, stride * radix);
    }
    for (int k = 0; k < width; ++k) {
        complex_pair_t inputs[5];
        for (int j = 0; j < radix; ++j) inputs[j] = out[k + j * width];
        for (int bin = k; bin < n; bin += width) {
            complex_pair_t sum = inputs[0];
            const int step = bin * stride;
            int phase = step;
            for (int j = 1; j < radix; ++j) {
                const float c = fft_cos[phase], s = fft_sin[phase];
                sum.re += inputs[j].re * c - inputs[j].im * s;
                sum.im += inputs[j].im * c + inputs[j].re * s;
                phase += step;
                if (phase >= WAKEWORD_WINDOW) phase -= WAKEWORD_WINDOW;
            }
            out[bin] = sum;
        }
    }
}

static void log_mel(const int16_t *pcm, float *window, complex_pair_t *spectrum, float bands[BANDS])
{
    int32_t sum = 0;
    for (unsigned i = 0; i < WAKEWORD_WINDOW; ++i) sum += pcm[i];
    const float mean = sum * (1.0f / WAKEWORD_WINDOW);
    for (unsigned i = 0; i < WAKEWORD_WINDOW; ++i)
        window[i] = (pcm[i] - mean) * hann[i];
    fft(spectrum, window, WAKEWORD_WINDOW, 1);
    const float *weight = mel_weights;
    for (unsigned b = 0; b < BANDS; ++b) {
        float power = 0;
        for (int j = 0; j < mel_count[b]; ++j) {
            const complex_pair_t z = spectrum[mel_start[b] + j];
            power += (z.re*z.re + z.im*z.im) * *weight++;
        }
        bands[b] = logf(power > 1 ? power : 1);
    }
}
