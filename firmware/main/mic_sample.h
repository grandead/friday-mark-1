#pragma once
#include <stdint.h>

#if FRIDAY_INMP441
typedef int16_t mic_sample_t;  // Signed PCM16, unity gain.
#else
typedef uint16_t mic_sample_t; // Sum of one or more 12-bit ADC readings.
#endif
