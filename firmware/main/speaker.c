#include "speaker.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "driver/i2s_std.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "sdkconfig.h"

enum { BCLK = 26, LRC = 25, DIN = 22, DMA_FRAMES = 256, DMA_BUFFERS = 5, BLOCK = 256 };
#define PIN_AVAILABLE(pin) ((pin) != CONFIG_FRIDAY_LCD_SCLK && (pin) != CONFIG_FRIDAY_LCD_MOSI && \
                            (pin) != CONFIG_FRIDAY_LCD_DC && (pin) != CONFIG_FRIDAY_LCD_RESET && \
                            (pin) != CONFIG_FRIDAY_BUTTON_GPIO && (pin) != CONFIG_FRIDAY_MIC_GPIO)
_Static_assert(PIN_AVAILABLE(BCLK) && PIN_AVAILABLE(LRC) && PIN_AVAILABLE(DIN),
               "Speaker pins overlap another peripheral");

// Only the sender task plays replies. Keep audio buffers off its network stack.
static int16_t mono[BLOCK], stereo[BLOCK * 2];

static uint16_t le16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool read_exact(esp_http_client_handle_t http, void *buffer, size_t bytes)
{
    char *p = buffer;
    while (bytes) {
        int n = esp_http_client_read(http, p, bytes);
        if (n <= 0) return false;
        p += n;
        bytes -= n;
    }
    return true;
}

static bool write_frames(i2s_chan_handle_t tx, size_t frames)
{
    size_t written = 0;
    size_t bytes = frames * 2 * sizeof(int16_t);
    return i2s_channel_write(tx, stereo, bytes, &written, 1000) == ESP_OK && written == bytes;
}

static bool stream_pcm(esp_http_client_handle_t http, i2s_chan_handle_t tx, uint32_t bytes)
{
    while (bytes) {
        size_t take = bytes < sizeof(mono) ? bytes : sizeof(mono);
        if (!read_exact(http, mono, take)) return false;
        size_t frames = take / sizeof(int16_t);
        for (size_t i = 0; i < frames; ++i) {
            // Conservative initial volume. Send the same sample to either amp channel.
            stereo[2 * i] = stereo[2 * i + 1] = mono[i] / 4;
        }
        if (!write_frames(tx, frames)) return false;
        bytes -= take;
    }
    // Writes finish when queued. Clock the last audio through the DMA ring before stopping.
    memset(stereo, 0, sizeof(stereo));
    for (int i = 0; i <= DMA_BUFFERS; ++i) {
        if (!write_frames(tx, DMA_FRAMES)) return false;
    }
    return true;
}

static bool play_wav(esp_http_client_handle_t http, int64_t length)
{
    uint8_t h[44];
    if (length < (int64_t)sizeof(h) || !read_exact(http, h, sizeof(h))) return false;
    uint32_t rate = le32(h + 24);
    uint32_t bytes = le32(h + 40);
    if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVEfmt ", 8) || le32(h + 16) != 16 ||
        le16(h + 20) != 1 || le16(h + 22) != 1 || le16(h + 34) != 16 ||
        rate < 8000 || rate > 48000 || le32(h + 28) != rate * 2 || le16(h + 32) != 2 ||
        memcmp(h + 36, "data", 4) || !bytes || bytes % 2 || length - 44 != bytes ||
        length - 8 != le32(h + 4)) return false;

    // The continuous ADC uses I2S0 on the original ESP32.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_BUFFERS;
    channel.dma_frame_num = DMA_FRAMES;
    channel.auto_clear = true;
    i2s_chan_handle_t tx = NULL;
    if (i2s_new_channel(&channel, &tx, NULL) != ESP_OK) return false;
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = BCLK, .ws = LRC, .dout = DIN, .din = I2S_GPIO_UNUSED },
    };
    bool ok = i2s_channel_init_std_mode(tx, &config) == ESP_OK && i2s_channel_enable(tx) == ESP_OK;
    if (ok) {
        ok = stream_pcm(http, tx, bytes);
        i2s_channel_disable(tx);
    }
    i2s_del_channel(tx);
    return ok;
}

void speaker_play(const char *websocket_uri, const char *interaction_id)
{
    const char *authority = websocket_uri + strlen("ws://");
    const char *path = strchr(authority, '/');
    if (!path) return;
    char url[320];
    int n = snprintf(url, sizeof(url), "http://%.*s/api/audio/%s/output",
                     (int)(path - authority), authority, interaction_id);
    if (n < 0 || n >= sizeof(url)) return;
    esp_http_client_config_t config = { .url = url, .timeout_ms = 5000, .buffer_size = 1024 };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    bool ok = false;
    if (http && esp_http_client_open(http, 0) == ESP_OK) {
        int64_t length = esp_http_client_fetch_headers(http);
        if (esp_http_client_get_status_code(http) == 200) ok = play_wav(http, length);
    }
    if (http) esp_http_client_cleanup(http);
    if (!ok) ESP_LOGW("speaker", "Could not play reply %s", interaction_id);
}
