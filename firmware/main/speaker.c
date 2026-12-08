#include "speaker.h"
#include "reply_wav.h"

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#if FRIDAY_BARGE_IN_TEST
#include "reply_echo.h"
#include "esp_attr.h"
#include "esp_timer.h"
#endif

enum { BCLK = 26, LRC = 25, DIN = 22, AMP_ENABLE = 19, DMA_FRAMES = 256, DMA_BUFFERS = 5 };
#define PIN_AVAILABLE(pin) ((pin) != CONFIG_FRIDAY_LCD_SCLK && (pin) != CONFIG_FRIDAY_LCD_MOSI && \
                            (pin) != CONFIG_FRIDAY_LCD_DC && (pin) != CONFIG_FRIDAY_LCD_RESET && \
                            (pin) != CONFIG_FRIDAY_BUTTON_GPIO && (pin) != CONFIG_FRIDAY_MIC_GPIO)
_Static_assert(PIN_AVAILABLE(BCLK) && PIN_AVAILABLE(LRC) && PIN_AVAILABLE(DIN) && PIN_AVAILABLE(AMP_ENABLE),
               "Speaker pins overlap another peripheral");

static void park_i2s_pins(void)
{
    ESP_ERROR_CHECK(gpio_set_level(BCLK, 0));
    ESP_ERROR_CHECK(gpio_set_level(LRC, 0));
    ESP_ERROR_CHECK(gpio_set_level(DIN, 0));
    const gpio_config_t pins = {
        .pin_bit_mask = (1ULL << BCLK) | (1ULL << LRC) | (1ULL << DIN),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&pins));
}

void speaker_init(void)
{
    ESP_ERROR_CHECK(gpio_set_level(AMP_ENABLE, 0));
    const gpio_config_t enable = {.pin_bit_mask = 1ULL << AMP_ENABLE, .mode = GPIO_MODE_OUTPUT};
    ESP_ERROR_CHECK(gpio_config(&enable));
    park_i2s_pins();
}

// Queue compressed blocks. Only the I2S worker uses the decoded buffers.
static uint8_t incoming[REPLY_BLOCK_BYTES], current[REPLY_BLOCK_BYTES];
static int16_t mono[REPLY_BLOCK_FRAMES], stereo[2 * REPLY_BLOCK_FRAMES];

#if FRIDAY_BARGE_IN_TEST
static atomic_bool reply_interrupted;

void speaker_arm_reply(void) { atomic_store(&reply_interrupted, false); }
void speaker_interrupt_reply(void) { atomic_store(&reply_interrupted, true); }
bool speaker_reply_interrupted(void) { return atomic_load(&reply_interrupted); }

static bool IRAM_ATTR reply_sent(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    (void)channel; (void)context;
    return reply_echo_tx_isr(event->dma_buf, esp_timer_get_time());
}
_Static_assert(DMA_FRAMES == (int)REPLY_ECHO_TX_FRAMES, "Capture the complete TX reference block");
#else
static bool speaker_reply_interrupted(void) { return false; }
#endif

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
        if (speaker_reply_interrupted()) return false;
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
    while (first < end && !atomic_load(&play->cancelled) && !speaker_reply_interrupted()) {
        uint32_t count = end - first;
        if (count > 64) count = 64;
        uint32_t before = first;
        uint32_t offset = REPLY_WAV_HEADER_SIZE + first * REPLY_BLOCK_BYTES;
        if (open_range(download, offset, count * REPLY_BLOCK_BYTES)) {
            while (count && !atomic_load(&play->cancelled) && !speaker_reply_interrupted()) {
                if (!read_exact(download->http, incoming, sizeof(incoming))) break;
                if (xQueueSend(play->blocks, incoming, pdMS_TO_TICKS(1500)) != pdTRUE) break;
                ++first;
                --count;
            }
        }
        esp_http_client_close(download->http);
        if (speaker_reply_interrupted()) return false;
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
    const unsigned timeout_ms = FRIDAY_BARGE_IN_TEST ? 75 : 1000;
    return i2s_channel_write(tx, stereo, bytes, &written, timeout_ms) == ESP_OK && written == bytes;
}

static bool play_blocks(i2s_chan_handle_t tx, playback_t *play)
{
    uint32_t left = play->frames;
    while (left && !atomic_load(&play->cancelled) && !speaker_reply_interrupted()) {
        if (xQueueReceive(play->blocks, &current, 0) != pdTRUE) {
            ++play->stalls;
            unsigned target = 1 + (left - 1) / REPLY_BLOCK_FRAMES;
            if (target > play->refill_blocks) target = play->refill_blocks;
            while (uxQueueMessagesWaiting(play->blocks) < target) {
                if (atomic_load(&play->cancelled) || speaker_reply_interrupted()) return false;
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
    return left == 0;
}

static bool drain_output(i2s_chan_handle_t tx, bool reply)
{
    // Flush the complete DMA ring, including a partly filled final descriptor.
    memset(stereo, 0, sizeof(stereo));
    for (unsigned i = 0; i <= DMA_BUFFERS; ++i) {
        if (reply && speaker_reply_interrupted()) return false;
        if (!write_frames(tx, DMA_FRAMES)) return false;
    }
    return true;
}

static void close_output(i2s_chan_handle_t tx, bool reply)
{
    ESP_ERROR_CHECK(gpio_set_level(AMP_ENABLE, 0));
    i2s_channel_disable(tx);
    i2s_del_channel(tx);
    park_i2s_pins();
#if FRIDAY_BARGE_IN_TEST
    if (reply) reply_echo_output(false);
#else
    (void)reply;
#endif
}

static i2s_chan_handle_t open_output(unsigned rate, bool reply)
{
    // I2S0 is reserved for microphone capture.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_BUFFERS;
    channel.dma_frame_num = DMA_FRAMES;
    channel.auto_clear = true;
    i2s_chan_handle_t tx = NULL;
    if (i2s_new_channel(&channel, &tx, NULL) != ESP_OK) return NULL;
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = BCLK, .ws = LRC, .dout = DIN, .din = I2S_GPIO_UNUSED },
    };
    bool configured = i2s_channel_init_std_mode(tx, &config) == ESP_OK;
#if FRIDAY_BARGE_IN_TEST
    if (configured && reply) {
        const i2s_event_callbacks_t callbacks = {.on_sent = reply_sent};
        configured = i2s_channel_register_event_callback(tx, &callbacks, NULL) == ESP_OK;
        if (configured) reply_echo_output(true);
    }
#endif
    if (!configured || i2s_channel_enable(tx) != ESP_OK) {
        i2s_del_channel(tx);
        park_i2s_pins();
#if FRIDAY_BARGE_IN_TEST
        if (reply) reply_echo_output(false);
#endif
        return NULL;
    }
    // Raise SD_MODE only with clocks running. One silent DMA block at either
    // playback rate exceeds the amplifier's specified 7.5 ms turn-on time.
    ESP_ERROR_CHECK(gpio_set_level(AMP_ENABLE, 1));
    memset(stereo, 0, sizeof(stereo));
    if (write_frames(tx, DMA_FRAMES)) return tx;
    close_output(tx, reply);
    return NULL;
}

static bool run_output(playback_t *play)
{
    if (speaker_reply_interrupted()) return false;
    i2s_chan_handle_t tx = open_output(play->rate, true);
    if (!tx) return false;
    bool ok = play_blocks(tx, play) && drain_output(tx, true);
    close_output(tx, true);
    return ok;
}

bool speaker_cue(speaker_cue_t cue)
{
    enum { RATE = 16000, FIRST = RATE * 55 / 1000, GAP = RATE * 15 / 1000,
           SECOND = RATE * 90 / 1000, RAMP = RATE / 200, TOTAL = FIRST + GAP + SECOND };
    const unsigned low = 660, high = 990;
    i2s_chan_handle_t tx = open_output(RATE, false);
    if (!tx) return false;
    bool ok = true;
    for (unsigned offset = 0; ok && offset < TOTAL; offset += DMA_FRAMES) {
        unsigned frames = TOTAL - offset < DMA_FRAMES ? TOTAL - offset : DMA_FRAMES;
        for (unsigned i = 0; i < frames; ++i) {
            unsigned pos = offset + i;
            int16_t sample = 0;
            if (pos < FIRST || pos >= FIRST + GAP) {
                bool first = pos < FIRST;
                unsigned n = first ? pos : pos - FIRST - GAP;
                unsigned length = first ? FIRST : SECOND;
                unsigned hz = (first == (cue == SPEAKER_WAKE)) ? low : high;
                unsigned edge = n < length - 1 - n ? n : length - 1 - n;
                float gain = edge < RAMP ? (float)edge / RAMP : 1.0f;
                sample = (int16_t)(2600 * gain * sinf(n * (6.28318531f * hz / RATE)));
            }
            stereo[2 * i] = stereo[2 * i + 1] = sample;
        }
        ok = write_frames(tx, frames);
    }
    ok = ok && drain_output(tx, false);
    close_output(tx, false);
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
    for (unsigned attempt = 0; attempt < 5 && !received && !speaker_reply_interrupted(); ++attempt) {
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
    if (!ok && !speaker_reply_interrupted()) ESP_LOGW("speaker", "Could not play reply %s", interaction_id);
    return ok;
}
