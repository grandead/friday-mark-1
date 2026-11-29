#include "speaker.h"
#include "reply_wav.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "driver/i2s_std.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

enum { BCLK = 26, LRC = 25, DIN = 22, DMA_FRAMES = 256, DMA_BUFFERS = 5 };
#define PIN_AVAILABLE(pin) ((pin) != CONFIG_FRIDAY_LCD_SCLK && (pin) != CONFIG_FRIDAY_LCD_MOSI && \
                            (pin) != CONFIG_FRIDAY_LCD_DC && (pin) != CONFIG_FRIDAY_LCD_RESET && \
                            (pin) != CONFIG_FRIDAY_BUTTON_GPIO && (pin) != CONFIG_FRIDAY_MIC_GPIO)
_Static_assert(PIN_AVAILABLE(BCLK) && PIN_AVAILABLE(LRC) && PIN_AVAILABLE(DIN),
               "Speaker pins overlap another peripheral");

// Queue compressed blocks. Only the I2S worker uses the decoded buffers.
static uint8_t incoming[REPLY_BLOCK_BYTES], current[REPLY_BLOCK_BYTES];
static int16_t mono[REPLY_BLOCK_FRAMES], stereo[2 * REPLY_BLOCK_FRAMES];

typedef struct {
    esp_http_client_handle_t http;
    uint32_t start, end;
    bool matched;
} download_t;

static esp_err_t range_header(esp_http_client_event_t *event)
{
    download_t *download = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_HEADER && !strcasecmp(event->header_key, "Content-Range")) {
        uint32_t first, last;
        download->matched = sscanf(event->header_value, "bytes %" SCNu32 "-%" SCNu32 "/", &first, &last) == 2 &&
                            first == download->start && last == download->end;
    }
    return ESP_OK;
}

static bool open_range(download_t *download, uint32_t start, size_t count)
{
    download->start = start;
    download->end = start + count - 1;
    download->matched = false;
    char range[48];
    snprintf(range, sizeof(range), "bytes=%" PRIu32 "-%" PRIu32, start, download->end);
    esp_http_client_handle_t http = download->http;
    if (esp_http_client_set_header(http, "Range", range) != ESP_OK ||
        esp_http_client_open(http, 0) != ESP_OK) return false;
    int64_t length = esp_http_client_fetch_headers(http);
    return esp_http_client_get_status_code(http) == 206 && download->matched &&
           (length == 0 || length == (int64_t)count);
}

typedef struct {
    QueueHandle_t blocks;
    SemaphoreHandle_t done;
    uint32_t rate, frames;
    unsigned refill_blocks, stalls;
    atomic_bool cancelled;
    bool played;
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

// A failed read can end mid-block. Resume from the first block not yet queued.
static bool fill_buffer(download_t *download, playback_t *play, uint32_t first, uint32_t end)
{
    unsigned failures = 0;
    while (first < end && !atomic_load(&play->cancelled)) {
        uint32_t count = end - first;
        if (count > 64) count = 64;
        uint32_t before = first;
        uint32_t offset = REPLY_WAV_HEADER_SIZE + first * REPLY_BLOCK_BYTES;
        if (open_range(download, offset, count * REPLY_BLOCK_BYTES)) {
            while (count && !atomic_load(&play->cancelled)) {
                if (!read_exact(download->http, incoming, sizeof(incoming))) break;
                if (xQueueSend(play->blocks, incoming, pdMS_TO_TICKS(1500)) != pdTRUE) break;
                ++first;
                --count;
            }
        }
        esp_http_client_close(download->http);
        if (first != before) failures = 0;
        if (count) {
            if (++failures >= 5) return false;
            vTaskDelay(pdMS_TO_TICKS(300));
        }
    }
    return first == end;
}

static bool write_frames(i2s_chan_handle_t tx, size_t frames)
{
    size_t written = 0;
    size_t bytes = frames * 2 * sizeof(int16_t);
    return i2s_channel_write(tx, stereo, bytes, &written, 1000) == ESP_OK && written == bytes;
}

static bool play_blocks(i2s_chan_handle_t tx, playback_t *play)
{
    uint32_t left = play->frames;
    while (left && !atomic_load(&play->cancelled)) {
        if (xQueueReceive(play->blocks, &current, 0) != pdTRUE) {
            ++play->stalls;
            unsigned target = 1 + (left - 1) / REPLY_BLOCK_FRAMES;
            if (target > play->refill_blocks) target = play->refill_blocks;
            while (uxQueueMessagesWaiting(play->blocks) < target) {
                if (atomic_load(&play->cancelled)) return false;
                vTaskDelay(1);
            }
            continue;
        }
        if (!reply_decode_block(current, mono)) return false;
        unsigned frames = left < REPLY_BLOCK_FRAMES ? left : REPLY_BLOCK_FRAMES;
        for (size_t i = 0; i < frames; ++i) {
            int value = mono[i];
            int magnitude = value < 0 ? -value : value;
            int amplified = magnitude <= 12288 ? magnitude * 2 : 24576 + (magnitude - 12288) * 2 / 5;
            stereo[2 * i] = stereo[2 * i + 1] = value < 0 ? -amplified : amplified;
        }
        if (!write_frames(tx, frames)) return false;
        left -= frames;
    }
    if (left) return false;
    // Flush the complete DMA ring, including a partly filled final descriptor.
    memset(stereo, 0, sizeof(stereo));
    for (unsigned i = 0; i <= DMA_BUFFERS; ++i) {
        if (!write_frames(tx, DMA_FRAMES)) return false;
    }
    return true;
}

static bool run_output(playback_t *play)
{
    // The continuous ADC uses I2S0 on the original ESP32.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_BUFFERS;
    channel.dma_frame_num = DMA_FRAMES;
    channel.auto_clear = true;
    i2s_chan_handle_t tx = NULL;
    if (i2s_new_channel(&channel, &tx, NULL) != ESP_OK) return false;
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(play->rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = BCLK, .ws = LRC, .dout = DIN, .din = I2S_GPIO_UNUSED },
    };
    bool ok = i2s_channel_init_std_mode(tx, &config) == ESP_OK && i2s_channel_enable(tx) == ESP_OK;
    if (ok) {
        ok = play_blocks(tx, play);
        i2s_channel_disable(tx);
    }
    i2s_del_channel(tx);
    return ok;
}

static void output_task(void *arg)
{
    playback_t *play = arg;
    play->played = run_output(play);
    if (!play->played) atomic_store(&play->cancelled, true);
    xSemaphoreGive(play->done);
    vTaskDelete(NULL);
}

static bool play_wav(download_t *download, uint8_t *storage, size_t size, unsigned *stalls)
{
    uint8_t header[REPLY_WAV_HEADER_SIZE];
    reply_wav_t wav;
    bool received = false;
    for (unsigned attempt = 0; attempt < 5 && !received; ++attempt) {
        received = open_range(download, 0, sizeof(header)) && read_exact(download->http, header, sizeof(header));
        esp_http_client_close(download->http);
        if (!received) vTaskDelay(pdMS_TO_TICKS(300));
    }
    if (!received || !reply_wav_parse(header, &wav)) return false;

    StaticQueue_t queue_control;
    StaticSemaphore_t done_control;
    const size_t slots = size / REPLY_BLOCK_BYTES;
    if (!slots) return false;
    // Start after four seconds of speech (or the entire reply if shorter).
    unsigned target = (4 * wav.rate + REPLY_BLOCK_FRAMES - 1) / REPLY_BLOCK_FRAMES;
    if (target > slots) target = slots;
    playback_t play = {
        .blocks = xQueueCreateStatic(slots, REPLY_BLOCK_BYTES, storage, &queue_control),
        .done = xSemaphoreCreateBinaryStatic(&done_control),
        .rate = wav.rate,
        .frames = wav.frames,
        .refill_blocks = target,
    };
    uint32_t prefill = wav.blocks < target ? wav.blocks : target;
    bool ok = fill_buffer(download, &play, 0, prefill);
    if (ok) ok = xTaskCreatePinnedToCore(output_task, "speaker_tx", 4096, &play, 6, NULL, 1) == pdPASS;
    if (ok) {
        ok = fill_buffer(download, &play, prefill, wav.blocks);
        if (!ok) atomic_store(&play.cancelled, true);
        // The worker has bounded I2S writes. Cancellation also breaks its refill wait.
        xSemaphoreTake(play.done, portMAX_DELAY);
        ok = ok && play.played;
        *stalls = play.stalls;
    }
    vSemaphoreDelete(play.done);
    vQueueDelete(play.blocks);
    return ok;
}

bool speaker_play(const char *websocket_uri, const char *interaction_id, uint8_t *storage, size_t size,
                  unsigned *stalls)
{
    const char *authority = websocket_uri + strlen("ws://");
    const char *path = strchr(authority, '/');
    if (!path) return false;
    char url[320];
    int n = snprintf(url, sizeof(url), "http://%.*s/api/audio/%s/speaker",
                     (int)(path - authority), authority, interaction_id);
    if (n < 0 || n >= sizeof(url)) return false;
    download_t download = {0};
    esp_http_client_config_t config = {
        .url = url, .timeout_ms = 5000, .buffer_size = 2048,
        .event_handler = range_header, .user_data = &download,
    };
    download.http = esp_http_client_init(&config);
    if (!download.http) return false;
    bool ok = play_wav(&download, storage, size, stalls);
    esp_http_client_cleanup(download.http);
    if (!ok) ESP_LOGW("speaker", "Could not play reply %s", interaction_id);
    return ok;
}
