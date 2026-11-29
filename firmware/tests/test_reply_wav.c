#include "reply_wav.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    // Two blocks, only one real sample in the second block.
    uint8_t header[REPLY_WAV_HEADER_SIZE] = {
        'R','I','F','F',0x34,2,0,0,'W','A','V','E','f','m','t',' ',20,0,0,0,
        17,0,1,0,0xe0,0x2e,0,0,0xc3,0x17,0,0,0,1,4,0,2,0,0xf9,1,
        'f','a','c','t',4,0,0,0,0xfa,1,0,0,'d','a','t','a',0,2,0,0,
    };
    reply_wav_t wav;
    assert(reply_wav_parse(header, &wav));
    assert(wav.frames == 506 && wav.blocks == 2 && wav.rate == 12000);
    header[48]--; // Only 505 samples would fit in one block.
    assert(!reply_wav_parse(header, &wav));
    uint8_t block[REPLY_BLOCK_BYTES] = { 0xe8, 3, 0, 0, 0xf7 };
    int16_t pcm[REPLY_BLOCK_FRAMES];
    assert(reply_decode_block(block, pcm));
    assert(pcm[0] == 1000 && pcm[1] == 1011 && pcm[2] == 981);
    block[2] = 89;
    assert(!reply_decode_block(block, pcm));
    puts("PASS: IMA ADPCM block decoding and final WAV sample count");
}
