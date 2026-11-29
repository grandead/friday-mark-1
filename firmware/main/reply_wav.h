#pragma once

#include <stdbool.h>
#include <stdint.h>

// Mono IMA ADPCM WAV written by the server's speaker endpoint.
enum { REPLY_WAV_HEADER_SIZE = 60, REPLY_BLOCK_BYTES = 256, REPLY_BLOCK_FRAMES = 505 };
typedef struct {
    uint32_t rate, frames, blocks;
} reply_wav_t;

bool reply_wav_parse(const uint8_t header[REPLY_WAV_HEADER_SIZE], reply_wav_t *wav);
bool reply_decode_block(const uint8_t block[REPLY_BLOCK_BYTES], int16_t pcm[REPLY_BLOCK_FRAMES]);
