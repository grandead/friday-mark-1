#include "speaker.h"
#include "reply_wav.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "driver/i2s_std.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "sdkconfig.h"

enum { BCLK = 26, LRC = 25, DIN = 22, DMA_FRAMES = 256, DMA_BUFFERS = 5, READ_SAMPLES = 1024 };
#define PIN_AVAILABLE(pin) ((pin) != CONFIG_FRIDAY_LCD_SCLK && (pin) != CONFIG_FRIDAY_LCD_MOSI && \
                            (pin) != CONFIG_FRIDAY_LCD_DC && (pin) != CONFIG_FRIDAY_LCD_RESET && \
                            (pin) != CONFIG_FRIDAY_BUTTON_GPIO && (pin) != CONFIG_FRIDAY_MIC_GPIO)
_Static_assert(PIN_AVAILABLE(BCLK) && PIN_AVAILABLE(LRC) && PIN_AVAILABLE(DIN),
               "Speaker pins overlap another peripheral");

// HTTP runs in the sender task. The I2S interrupt consumes already buffered
// samples even while Wi-Fi is blocked. There is only one playback at a time.
static int16_t incoming[READ_SAMPLES];
static int16_t mono[DMA_FRAMES];

typedef struct {
    StreamBufferHandle_t pcm;
    SemaphoreHandle_t drained;
    uint32_t frames_left;
    size_t refill_bytes;
    unsigned drain_periods, stalls;
    bool rebuffering;
} playback_t;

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

static bool fill_buffer(esp_http_client_handle_t http, StreamBufferHandle_t pcm, uint32_t bytes)
{
    while (bytes) {
        size_t take = bytes < sizeof(incoming) ? bytes : sizeof(incoming);
        if (!read_exact(http, incoming, take)) return false;
        for (size_t i = 0; i < take / sizeof(int16_t); ++i) {
            // Double the speech level. Gradually compress louder peaks into the PCM16 range.
            int value = incoming[i];
            int magnitude = value < 0 ? -value : value;
            int amplified = magnitude <= 12288 ? magnitude * 2 : 24576 + (magnitude - 12288) * 2 / 5;
            incoming[i] = value < 0 ? -amplified : amplified;
        }
        if (xStreamBufferSend(pcm, incoming, take, pdMS_TO_TICKS(1500)) != take) return false;
        bytes -= take;
    }
    return true;
}

static bool refill_dma(i2s_chan_handle_t tx, i2s_event_data_t *event, void *context)
{
    (void)tx;
    playback_t *play = context;
    BaseType_t wake = pdFALSE;
    // auto_clear_before_cb has already silenced the complete descriptor.
    if (!play->frames_left) {
        if (play->drain_periods && --play->drain_periods == 0)
            xSemaphoreGiveFromISR(play->drained, &wake);
        return wake == pdTRUE;
    }
    size_t frames = play->frames_left < DMA_FRAMES ? play->frames_left : DMA_FRAMES;
    size_t need = frames * sizeof(int16_t);
    size_t available = xStreamBufferBytesAvailable(play->pcm);
    if (play->rebuffering) {
        size_t left = play->frames_left * sizeof(int16_t);
        size_t target = left < play->refill_bytes ? left : play->refill_bytes;
        if (available < target) return false;
        play->rebuffering = false;
    }
    if (available < need) {
        ++play->stalls;
        play->rebuffering = true;
        return false;
    }
    size_t received = xStreamBufferReceiveFromISR(play->pcm, mono, need, &wake);
    int16_t *out = event->dma_buf;
    for (size_t i = 0; i < received / sizeof(int16_t); ++i) {
        out[2 * i] = out[2 * i + 1] = mono[i];
    }
    play->frames_left -= received / sizeof(int16_t);
    return wake == pdTRUE;
}

static bool play_wav(esp_http_client_handle_t http, int64_t length, uint8_t *storage, size_t size)
{
    uint8_t header[REPLY_WAV_HEADER_SIZE];
    reply_wav_t wav;
    if (length < 0 || !read_exact(http, header, sizeof(header)) ||
        !reply_wav_parse(header, length, &wav)) return false;

    // The continuous ADC uses I2S0 on the original ESP32.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_BUFFERS;
    channel.dma_frame_num = DMA_FRAMES;
    channel.auto_clear_before_cb = true;
    i2s_chan_handle_t tx = NULL;
    if (i2s_new_channel(&channel, &tx, NULL) != ESP_OK) return false;
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(wav.rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = BCLK, .ws = LRC, .dout = DIN, .din = I2S_GPIO_UNUSED },
    };
    StaticStreamBuffer_t pcm_control;
    StaticSemaphore_t drain_control;
    // A FreeRTOS static stream buffer reserves one byte to distinguish full from empty.
    // Give it an even usable capacity so partial transfers cannot split a PCM16 sample.
    const size_t capacity = (size - 1) & ~(size_t)1;
    playback_t play = {
        .pcm = xStreamBufferCreateStatic(capacity + 1, 1, storage, &pcm_control),
        .drained = xSemaphoreCreateBinaryStatic(&drain_control),
        .frames_left = wav.pcm_bytes / sizeof(int16_t),
        .refill_bytes = capacity / 2,
        .drain_periods = DMA_BUFFERS,
    };
    const i2s_event_callbacks_t callbacks = { .on_sent = refill_dma };
    uint32_t prefill = wav.pcm_bytes < capacity ? wav.pcm_bytes : capacity;
    bool ok = i2s_channel_init_std_mode(tx, &config) == ESP_OK &&
              i2s_channel_register_event_callback(tx, &callbacks, &play) == ESP_OK &&
              fill_buffer(http, play.pcm, prefill) && i2s_channel_enable(tx) == ESP_OK;
    if (ok) {
        uint32_t drain_ms = 1000 + (capacity / sizeof(int16_t) + DMA_BUFFERS * DMA_FRAMES) * 1000 / wav.rate;
        ok = fill_buffer(http, play.pcm, wav.pcm_bytes - prefill) &&
             xSemaphoreTake(play.drained, pdMS_TO_TICKS(drain_ms)) == pdTRUE;
        i2s_channel_disable(tx);
        ESP_LOGI("speaker", "Playback: %lu Hz, %lu bytes prebuffered, %u underruns",
                 (unsigned long)wav.rate, (unsigned long)prefill, play.stalls);
    }
    i2s_del_channel(tx);
    vStreamBufferDelete(play.pcm);
    vSemaphoreDelete(play.drained);
    return ok;
}

void speaker_play(const char *websocket_uri, const char *interaction_id, uint8_t *storage, size_t size)
{
    const char *authority = websocket_uri + strlen("ws://");
    const char *path = strchr(authority, '/');
    if (!path) return;
    char url[320];
    int n = snprintf(url, sizeof(url), "http://%.*s/api/audio/%s/output",
                     (int)(path - authority), authority, interaction_id);
    if (n < 0 || n >= sizeof(url)) return;
    esp_http_client_config_t config = { .url = url, .timeout_ms = 5000, .buffer_size = 2048 };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    bool ok = false;
    if (http && esp_http_client_open(http, 0) == ESP_OK) {
        int64_t length = esp_http_client_fetch_headers(http);
        if (esp_http_client_get_status_code(http) == 200) ok = play_wav(http, length, storage, size);
    }
    if (http) esp_http_client_cleanup(http);
    if (!ok) ESP_LOGW("speaker", "Could not play reply %s", interaction_id);
}
