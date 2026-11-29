#include "reply_wav.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    // A mono 44.1 kHz reply with four bytes of PCM.
    uint8_t header[REPLY_WAV_HEADER_SIZE] = {
        'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,
        1,0,1,0,0x44,0xac,0,0,0x88,0x58,1,0,2,0,16,0,'d','a','t','a',4,0,0,0,
    };
    reply_wav_t wav;
    assert(reply_wav_parse(header, 0, &wav)); // chunked
    assert(wav.rate == 44100 && wav.pcm_bytes == 4);
    assert(reply_wav_parse(header, 48, &wav)); // Content-Length
    assert(!reply_wav_parse(header, 46, &wav));
    assert(!reply_wav_parse(header, -1, &wav));
    header[4] = 38;
    assert(!reply_wav_parse(header, 0, &wav)); // conflicting RIFF and data lengths
    puts("PASS: chunked and fixed-length WAV replies");
}
