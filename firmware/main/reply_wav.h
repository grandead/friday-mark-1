#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { REPLY_WAV_HEADER_SIZE = 44 };
typedef struct {
    uint32_t rate, pcm_bytes;
} reply_wav_t;

// ESP-IDF reports zero HTTP length for a chunked response.
bool reply_wav_parse(const uint8_t header[REPLY_WAV_HEADER_SIZE], int64_t http_length,
                     reply_wav_t *wav);
