#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { REPLY_ECHO_RATE = 12000, REPLY_ECHO_TX_FRAMES = 256 };

void reply_echo_init(void);
void reply_echo_output(bool active);
bool reply_echo_tx_isr(const int16_t *stereo, uint32_t end_us);

// Replaces PCM with the preceding microphone frame so its TX DMA can finish first.
// Returns false while the speaker is active and its reference is incomplete.
bool reply_echo_process(int16_t *pcm, size_t count, uint32_t end_us, bool lost);
