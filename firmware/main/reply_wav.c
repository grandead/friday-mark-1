#include "reply_wav.h"

#include <string.h>

static uint16_t le16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool reply_wav_parse(const uint8_t h[REPLY_WAV_HEADER_SIZE], int64_t http_length,
                     reply_wav_t *wav)
{
    const uint32_t bytes = le32(h + 40);
    const uint32_t rate = le32(h + 24);
    const int64_t file_size = (int64_t)bytes + REPLY_WAV_HEADER_SIZE;
    if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVEfmt ", 8) || le32(h + 16) != 16 ||
        le16(h + 20) != 1 || le16(h + 22) != 1 || le16(h + 34) != 16 ||
        rate < 8000 || rate > 48000 || le32(h + 28) != rate * 2 || le16(h + 32) != 2 ||
        memcmp(h + 36, "data", 4) || !bytes || bytes % 2 || file_size - 8 != le32(h + 4) ||
        (http_length != 0 && http_length != file_size)) return false;
    wav->rate = rate;
    wav->pcm_bytes = bytes;
    return true;
}
