#pragma once

#include "audio_level.h"

enum { FRAME_SAMPLES = 512 };

void microphone_input_start(void);
size_t microphone_input_read(mic_sample_t *samples, bool *raw_clipped);
void microphone_input_stop(void);
#if FRIDAY_BARGE_IN_TEST
uint32_t microphone_input_frame_end_us(void);
#endif
