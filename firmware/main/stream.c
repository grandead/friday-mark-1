#include "stream.h"
#include "audio_level.h"
#include "audio_pcm.h"
#include "voice_capture.h"
#if FRIDAY_INMP441 && !FRIDAY_RAM_CAPTURE_TEST
#include "speech_endpoint.h"
static speech_endpoint_t speech_endpoint;
#endif
#include "wakeword_monitor.h"
#include "touch_input.h"
#include "speaker.h"
#include "cJSON.h"
#if FRIDAY_BARGE_IN_TEST
#include "microphone_input.h"
#include "reply_echo.h"
#include "reply_wav.h"
#endif

#include <stdatomic.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_transport_tcp.h"
#include "esp_transport_ws.h"
#include "lwip/sockets.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#if __has_include("network_config.h")
#include "network_config.h"
#else
#define FRIDAY_WIFI_SSID ""
#define FRIDAY_WIFI_PASSWORD ""
#define FRIDAY_SERVER_URI "ws://localhost:33000/audio"
#endif

static const char *TAG = "stream";
enum { PACKET_SAMPLES = 512, QUEUE_PACKETS = FRIDAY_RAM_CAPTURE_TEST ? 1 : FRIDAY_BARGE_IN_TEST ? 48 : 72,
       BLOCKS_PER_MESSAGE = 6,
       MESSAGE_SAMPLES = PACKET_SAMPLES * BLOCKS_PER_MESSAGE,
       PAUSE_CONNECTION = FRIDAY_WIFI_OFF_CAPTURE || FRIDAY_NOISE_CAPTURE,
       RECORDING_RATE = FRIDAY_RAM_CAPTURE_TEST && !FRIDAY_NOISE_CAPTURE ? PCM_RATE : AUDIO_SAMPLE_RATE };
typedef enum { PACKET_START, PACKET_WAKE_START, PACKET_AUDIO, PACKET_END, PACKET_RAM_CLIP, PACKET_PAUSE_CONNECTION, PACKET_REPLY } packet_kind_t;
typedef char reply_id_t[37];
typedef struct {
    packet_kind_t kind;
    unsigned session;
    unsigned count;
    union {
        int16_t pcm[PACKET_SAMPLES];
        reply_id_t reply_id;
    };
} packet_t;
enum { CAPTURE_STORAGE_BYTES = FRIDAY_RAM_CAPTURE_TEST ? 8193 : QUEUE_PACKETS * sizeof(packet_t) };
#if FRIDAY_BARGE_IN_TEST
// Keep enough compressed audio to prefill four seconds even while capture starts.
enum { REPLY_STORAGE_BYTES = ((4 * REPLY_ECHO_RATE + REPLY_BLOCK_FRAMES - 1) / REPLY_BLOCK_FRAMES) * REPLY_BLOCK_BYTES };
static TaskHandle_t reply_player;
static reply_id_t reply_job;
#else
// Normal playback exclusively borrows the capture queue's backing storage.
enum { REPLY_STORAGE_BYTES = 0 };
#endif
enum { AUDIO_STORAGE_BYTES = CAPTURE_STORAGE_BYTES + REPLY_STORAGE_BYTES };
static uint8_t *audio_storage;
static StaticQueue_t outgoing_control;
static QueueHandle_t outgoing, replies;
static atomic_bool playing;
static TaskHandle_t sender;
typedef enum { CONNECTION_NORMAL, CONNECTION_STOPPING, CONNECTION_PAUSED, CONNECTION_RESTORING } connection_phase_t;
static _Atomic(connection_phase_t) connection_phase;
static atomic_uint offline_samples;
static esp_websocket_client_handle_t websocket;
static esp_transport_handle_t websocket_transport;
static atomic_bool wifi_up, socket_up, capturing, busy, capture_error, input_overflow;
static atomic_uint failed_session;
static _Atomic(const char *) failure_reason;
typedef struct {
    const char *event, *reason;
    unsigned session, samples, queued;
    int64_t time_ms;
} capture_event_t;
static QueueHandle_t capture_events;
static atomic_uint wake_cue_finished;
// Only the microphone task accesses these variables.
static unsigned session, sample_total;
static size_t discard_samples;
static bool active, armed, button_stable;
static atomic_bool voice_session;
static voice_silence_t silence;
static bool silence_elapsed;
#if !FRIDAY_RAM_CAPTURE_TEST
// Replay samples acquired while the detector task was finishing its match.
enum { HISTORY = 4096 };
static int16_t history[HISTORY];
static unsigned sample_clock, history_count;

static void remember_audio(const int16_t *pcm, unsigned count, unsigned start)
{
    unsigned pos = start % HISTORY;
    unsigned first = count < HISTORY - pos ? count : HISTORY - pos;
    memcpy(history + pos, pcm, first * sizeof(*pcm));
    memcpy(history, pcm + first, (count - first) * sizeof(*pcm));
    history_count += count;
    if (history_count > HISTORY) history_count = HISTORY;
}
#endif
static int64_t started_at;
static audio_pcm_filter_t filter;
static int16_t *pcm_buffer;
#if FRIDAY_RAM_CAPTURE_TEST && !FRIDAY_NOISE_CAPTURE
static pcm_resampler_t resampler;
#if FRIDAY_FIR_PAIR_TEST
_Static_assert(PACKET_SAMPLES == (int)FIR_TEST_FRAME, "FIR diagnostic frame capacity mismatch");
static pcm_pair_t fir_pair;
#endif
#endif
enum { PAGE_SAMPLES = 1024, MAX_PAGES = 160, HEAP_RESERVE = 32 * 1024 };
static int16_t *pages[MAX_PAGES];
static unsigned ram_capacity;
static atomic_bool clip_full;

// NodeMCU-32S LED1 is active high. Recording indication belongs to noise capture.
static void recording_led(bool on)
{
    if (FRIDAY_NOISE_CAPTURE) ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_2, on));
}

static void allocate_clip(void)
{
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const size_t bytes = PAGE_SAMPLES * sizeof(int16_t);
    for (unsigned i = 0; i < MAX_PAGES; ++i) {
        if (heap_caps_get_free_size(caps) < HEAP_RESERVE + bytes + 32) break;
        pages[i] = heap_caps_malloc(bytes, caps);
        if (!pages[i]) break;
        ram_capacity += PAGE_SAMPLES;
    }
    ESP_LOGI(TAG, "PCM16 RAM: %u samples at %d Hz (%u ms), free heap %u bytes",
             ram_capacity, RECORDING_RATE, ram_capacity * 1000 / RECORDING_RATE, (unsigned)heap_caps_get_free_size(caps));
}
#define FRIDAY_DEVICE_ID "01a20858-a582-724b-950b-855d0dfa5bec"
#define FRIDAY_USER_ID "01a20858-a582-7fa5-b8a6-a8b5bccf8b4a"
static char start_message[192];

static bool radio_suspended(void)
{
    connection_phase_t phase = atomic_load(&connection_phase);
    return phase == CONNECTION_STOPPING || phase == CONNECTION_PAUSED;
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START && !radio_suspended()) esp_wifi_connect();
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        atomic_store(&wifi_up, false);
        atomic_store(&socket_up, false);
        if (radio_suspended()) return;
        if (atomic_load(&connection_phase) == CONNECTION_NORMAL && atomic_load(&busy)) atomic_store(&capture_error, true);
        ESP_LOGW(TAG, "Wi-Fi disconnected; reconnecting");
        esp_wifi_connect();
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        atomic_store(&wifi_up, true);
        ESP_LOGI(TAG, "Wi-Fi connected");
    }
}

bool network_configured(void) { return strlen(FRIDAY_WIFI_SSID) > 0; }
bool network_connected(void) { return atomic_load(&wifi_up); }
void network_start(void)
{
    if (!network_configured()) {
        ESP_LOGW(TAG, "Run scripts/configure-network.py and rebuild to configure Wi-Fi");
        return;
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_sta() ? ESP_OK : ESP_ERR_NO_MEM);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    wifi_config_t config = {0};
    _Static_assert(sizeof(FRIDAY_WIFI_SSID) <= 33, "SSID too long");
    _Static_assert(sizeof(FRIDAY_WIFI_PASSWORD) <= 64, "Password too long");
    memcpy(config.sta.ssid, FRIDAY_WIFI_SSID, strlen(FRIDAY_WIFI_SSID));
    memcpy(config.sta.password, FRIDAY_WIFI_PASSWORD, strlen(FRIDAY_WIFI_PASSWORD));
    config.sta.pmf_cfg.capable = true;
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
}

static void receive_reply(const esp_websocket_event_data_t *event)
{
    // The server sends one text frame per event. TCP may split even a short frame.
    static char frame[96];
    if (event->op_code != 1 || !event->fin || event->payload_len <= 0 ||
        event->payload_len >= sizeof(frame) || event->data_len <= 0) return;
    memcpy(frame + event->payload_offset, event->data_ptr, event->data_len);
    if (event->payload_offset + event->data_len != event->payload_len) return;
    frame[event->payload_len] = '\0';
    cJSON *body = cJSON_Parse(frame);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "type"));
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "id"));
    if (type && strcmp(type, "reply_audio") == 0 && id && strlen(id) == 36 &&
        strspn(id, "0123456789abcdef-") == 36 && xQueueSend(replies, id, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Reply queue full");
    }
    cJSON_Delete(body);
}

// A Wi-Fi-only terminal can report resets and playback without a USB console.
// Diagnostics go only to the machine serving this connection, with no audio or transcript.
static bool report_message(const char *message)
{
    struct sockaddr_in peer;
    socklen_t length = sizeof(peer);
    int ws = esp_transport_get_socket(websocket_transport);
    if (ws < 0 || getpeername(ws, (struct sockaddr *)&peer, &length) || peer.sin_family != AF_INET) return false;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return false;
    peer.sin_port = htons(33002);
    size_t size = strlen(message);
    int sent = sendto(fd, message, size, MSG_DONTWAIT, (struct sockaddr *)&peer, length);
    close(fd);
    return sent == (int)size;
}

static void report_audio(const char *event, unsigned underruns)
{
    char message[160];
    snprintf(message, sizeof(message), "event=%s uptime_ms=%lld reset=%d heap=%lu underruns=%u\n",
             event, (long long)(esp_timer_get_time() / 1000), (int)esp_reset_reason(),
             (unsigned long)esp_get_free_heap_size(), underruns);
    report_message(message);
}

// Called by the microphone task. Never wait for the network while draining I2S.
static void log_capture(const char *event, const char *reason)
{
    capture_event_t item = {event, reason, session, sample_total,
                            uxQueueMessagesWaiting(outgoing), esp_timer_get_time() / 1000};
    if (xQueueSend(capture_events, &item, 0) != pdTRUE)
        ESP_LOGW(TAG, "Capture diagnostic queue full");
}

static void flush_capture_events(void)
{
    capture_event_t item;
    char line[192];
    while (atomic_load(&socket_up) && xQueuePeek(capture_events, &item, 0) == pdTRUE) {
        snprintf(line, sizeof(line), "event=%s uptime_ms=%lld session=%u samples=%u queued=%u/%d reason=%s\n",
                 item.event, (long long)item.time_ms, item.session, item.samples, item.queued, QUEUE_PACKETS, item.reason);
        if (!report_message(line)) break;
        xQueueReceive(capture_events, &item, 0);
    }
}

static void websocket_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == WEBSOCKET_EVENT_CONNECTED) {
        const int enabled = 1;
        const int socket = esp_transport_get_socket(websocket_transport);
        if (setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) != 0) {
            ESP_LOGW(TAG, "Could not enable TCP_NODELAY");
        }
        atomic_store(&socket_up, true);
        ESP_LOGI(TAG, "Audio server connected");
        report_audio("connected", 0);
    } else if (id == WEBSOCKET_EVENT_DATA) {
        receive_reply(data);
    } else if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_CLOSED || id == WEBSOCKET_EVENT_ERROR) {
        ESP_LOGW(TAG, "Audio server event %ld; connection unavailable", (long)id);
        atomic_store(&socket_up, false);
        xQueueReset(replies);
        // Latch the failure even if reconnection finishes between microphone frames.
        if (atomic_load(&connection_phase) == CONNECTION_NORMAL && atomic_load(&busy)) atomic_store(&capture_error, true);
    }
}

static bool send_text(const char *text)
{
    const int size = strlen(text);
    return atomic_load(&socket_up) &&
        esp_websocket_client_send_text(websocket, text, size, pdMS_TO_TICKS(3000)) == size;
}

static bool send_pcm(const int16_t *pcm, unsigned count)
{
    const int size = count * sizeof(*pcm);
    const int64_t before = esp_timer_get_time();
    const bool ok = atomic_load(&socket_up) &&
        esp_websocket_client_send_bin(websocket, (const char *)pcm, size, pdMS_TO_TICKS(3000)) == size;
    const int elapsed_ms = (esp_timer_get_time() - before) / 1000;
    if (elapsed_ms > 100) {
        ESP_LOGW(TAG, "Audio send took %d ms; queued=%u/%d", elapsed_ms,
                 (unsigned)uxQueueMessagesWaiting(outgoing), QUEUE_PACKETS);
    }
    return ok;
}

static bool send_end(unsigned samples)
{
    char end[80];
    snprintf(end, sizeof(end), "{\"type\":\"end\",\"samples\":%u}", samples);
    return send_text(end);
}

static bool send_buffer(unsigned samples)
{
    if (FRIDAY_RAM_CAPTURE_TEST) {
        for (unsigned i = 0; i < samples; i += PAGE_SAMPLES) {
            unsigned remaining = samples - i;
            if (!send_pcm(pages[i / PAGE_SAMPLES], remaining < PAGE_SAMPLES ? remaining : PAGE_SAMPLES)) return false;
        }
        return true;
    }
    for (unsigned i = 0; i < samples; i += MESSAGE_SAMPLES) {
        unsigned remaining = samples - i;
        if (!send_pcm(pcm_buffer + i, remaining < MESSAGE_SAMPLES ? remaining : MESSAGE_SAMPLES)) return false;
    }
    return true;
}

// The microphone task keeps draining DMA while the sender stops and restarts the network.
static void send_buffered_clip(unsigned id)
{
    bool ws_stopped = esp_websocket_client_stop(websocket) == ESP_OK;
    bool wifi_stopped = ws_stopped && FRIDAY_WIFI_OFF_CAPTURE && esp_wifi_stop() == ESP_OK;
    if (ws_stopped && (!FRIDAY_WIFI_OFF_CAPTURE || wifi_stopped)) {
        if (wifi_stopped) atomic_store(&wifi_up, false);
        atomic_store(&socket_up, false);
        ESP_LOGI(TAG, "Clip %u: WebSocket stopped, Wi-Fi %s", id, wifi_stopped ? "off" : "connected");
        atomic_store(&connection_phase, CONNECTION_PAUSED);
    } else {
        ESP_LOGE(TAG, "Clip %u: could not stop network", id);
        atomic_store(&capture_error, true);
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY); // release or capture failure, including a short tap
    const unsigned count = atomic_load(&offline_samples);
    atomic_store(&connection_phase, CONNECTION_RESTORING);
    ESP_LOGI(TAG, "Clip %u: restoring network, %u samples buffered", id, count);
    if (wifi_stopped) {
        while (esp_wifi_start() != ESP_OK) vTaskDelay(pdMS_TO_TICKS(1000));
    } else if (!network_connected()) {
        esp_wifi_connect();
    }
    if (ws_stopped) {
        while (!network_connected()) vTaskDelay(pdMS_TO_TICKS(100));
        while (esp_websocket_client_start(websocket) != ESP_OK) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (count) {
        while (!atomic_load(&socket_up)) vTaskDelay(pdMS_TO_TICKS(100));
        if (send_text(start_message) && send_buffer(count) && send_end(count)) {
            ESP_LOGI(TAG, "Clip %u: upload complete", id);
        } else {
            atomic_store(&capture_error, true);
            esp_websocket_client_stop(websocket);
            atomic_store(&socket_up, false);
            esp_websocket_client_start(websocket);
        }
    }
    atomic_store(&connection_phase, CONNECTION_NORMAL);
    atomic_store(&busy, false);
}

static void send_abort(unsigned id)
{
    const char *reason = id == atomic_load(&failed_session) ? atomic_load(&failure_reason) : NULL;
    if (!reason) reason = atomic_load(&wifi_up) ? "send failed" : "Wi-Fi lost";
    // Reasons come exclusively from the firmware's fixed diagnostic strings.
    char message[112];
    snprintf(message, sizeof(message), "{\"type\":\"abort\",\"reason\":\"%s\"}", reason);
    send_text(message);
}

static void play_reply(const char *id, uint8_t *storage, size_t size)
{
    unsigned stalls = 0;
    report_audio("reply_start", 0);
    const bool ok = speaker_play(FRIDAY_SERVER_URI, id, storage, size, &stalls);
    const char *event = ok ? "reply_done" : "reply_failed";
#if FRIDAY_BARGE_IN_TEST
    if (speaker_reply_interrupted()) event = "reply_interrupted";
#endif
    report_audio(event, stalls);
    ESP_LOGI(TAG, "%s, %u underruns", event, stalls);
    atomic_store(&playing, false);
}

#if FRIDAY_BARGE_IN_TEST
static void reply_player_task(void *argument)
{
    (void)argument;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        play_reply(reply_job, audio_storage + CAPTURE_STORAGE_BYTES, REPLY_STORAGE_BYTES);
    }
}
#endif

static void sender_task(void *argument)
{
    (void)argument;
    static packet_t packet;
    unsigned buffered = 0;
    unsigned sending = 0;
    while (true) {
        if (xQueueReceive(outgoing, &packet, pdMS_TO_TICKS(50)) != pdTRUE) {
            flush_capture_events();
            // An overflow may leave no space for an explicit abort packet.
            if (sending && (atomic_load(&failed_session) == sending || atomic_load(&capture_error))) {
                send_abort(sending);
                sending = 0;
                atomic_store(&busy, false);
            }
            continue;
        }
        if (packet.kind == PACKET_REPLY) {
            play_reply(packet.reply_id, audio_storage, AUDIO_STORAGE_BYTES);
            continue;
        }
        if (PAUSE_CONNECTION && packet.kind == PACKET_PAUSE_CONNECTION) {
            send_buffered_clip(packet.session);
            continue;
        }
        if (packet.session == atomic_load(&failed_session) || atomic_load(&capture_error)) {
            if (sending) send_abort(sending);
            sending = 0;
            atomic_store(&busy, false);
            continue;
        }
        bool ok = true;
        if (FRIDAY_RAM_CAPTURE_TEST && packet.kind == PACKET_RAM_CLIP) {
            ok = send_text(start_message) && send_buffer(packet.count) && send_end(packet.count);
            if (ok) atomic_store(&busy, false);
        } else if (packet.kind == PACKET_START || packet.kind == PACKET_WAKE_START) {
            if (packet.kind == PACKET_WAKE_START) {
                if (!speaker_cue(SPEAKER_WAKE)) ESP_LOGW(TAG, "Wake cue unavailable");
                atomic_store(&wake_cue_finished, packet.session);
            }
            buffered = 0;
            sending = packet.session;
            ok = send_text(start_message);
        } else if (packet.session == sending && packet.kind == PACKET_AUDIO) {
            unsigned offset = 0;
            while (ok && offset < packet.count) {
                const unsigned room = MESSAGE_SAMPLES - buffered;
                const unsigned left = packet.count - offset;
                const unsigned take = left < room ? left : room;
                memcpy(pcm_buffer + buffered, packet.pcm + offset, take * sizeof(*pcm_buffer));
                buffered += take;
                offset += take;
                if (buffered == MESSAGE_SAMPLES) {
                    ok = send_buffer(buffered);
                    buffered = 0;
                }
            }
        } else if (packet.session == sending && packet.kind == PACKET_END) {
            ok = send_buffer(buffered) && send_end(packet.count);
            // Keep the detector and network reply player disarmed until the cue drains.
            if (ok && !FRIDAY_RAM_CAPTURE_TEST && !atomic_load(&playing) && !speaker_cue(SPEAKER_FINISHED))
                ESP_LOGW(TAG, "End cue unavailable");
            sending = 0;
            atomic_store(&busy, false);
        }
        if (!ok) {
            atomic_store(&failed_session, packet.session);
            atomic_store(&capture_error, true);
            // Stop the session entirely; never finalize a recording with missing frames.
            esp_websocket_client_stop(websocket);
            atomic_store(&socket_up, false);
            sending = 0;
            atomic_store(&busy, false);
            esp_websocket_client_start(websocket);
        }
    }
}

void stream_start(void)
{
    if (FRIDAY_NOISE_CAPTURE || FRIDAY_WAKEWORD_LED) {
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_2, 0));
        const gpio_config_t led = {
            .pin_bit_mask = 1ULL << GPIO_NUM_2,
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_ERROR_CHECK(gpio_config(&led));
    }
    snprintf(start_message, sizeof(start_message),
             "{\"type\":\"start\",\"deviceId\":\"" FRIDAY_DEVICE_ID "\","
             "\"userId\":\"" FRIDAY_USER_ID "\",\"sampleRate\":%d,"
             "\"channels\":1,\"format\":\"s16le\"}", RECORDING_RATE);
#if FRIDAY_RAM_CAPTURE_TEST && FRIDAY_FIR_PAIR_TEST
    ESP_LOGI(TAG, "FIR diagnostic: %s, emit previous PCM frame",
             FRIDAY_FIR_PAIR_CONTROL ? "resample each microphone frame" : "resample every two microphone frames");
#endif
    ESP_ERROR_CHECK((CONFIG_FRIDAY_BUTTON_GPIO != CONFIG_FRIDAY_LCD_SCLK &&
                     CONFIG_FRIDAY_BUTTON_GPIO != CONFIG_FRIDAY_LCD_MOSI &&
                     CONFIG_FRIDAY_BUTTON_GPIO != CONFIG_FRIDAY_LCD_RESET &&
                     CONFIG_FRIDAY_BUTTON_GPIO != CONFIG_FRIDAY_LCD_DC &&
                     CONFIG_FRIDAY_BUTTON_GPIO != CONFIG_FRIDAY_MIC_GPIO) ? ESP_OK : ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(CONFIG_FRIDAY_BUTTON_GPIO == 27 ? ESP_OK : ESP_ERR_INVALID_ARG);
    // The touch driver owns GPIO27: no digital input pulls or module output.
    touch_input_start();
#if FRIDAY_INMP441 && !FRIDAY_RAM_CAPTURE_TEST
    ESP_ERROR_CHECK(speech_endpoint_init(&speech_endpoint) ? ESP_OK : ESP_ERR_NO_MEM);
#endif
    capture_events = xQueueCreate(8, sizeof(capture_event_t));
    ESP_ERROR_CHECK(capture_events ? ESP_OK : ESP_ERR_NO_MEM);
    replies = xQueueCreate(4, sizeof(reply_id_t));
    ESP_ERROR_CHECK(replies ? ESP_OK : ESP_ERR_NO_MEM);
    audio_storage = heap_caps_malloc(AUDIO_STORAGE_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(audio_storage ? ESP_OK : ESP_ERR_NO_MEM);
    outgoing = xQueueCreateStatic(QUEUE_PACKETS, sizeof(packet_t), audio_storage, &outgoing_control);
    ESP_ERROR_CHECK(outgoing ? ESP_OK : ESP_ERR_NO_MEM);
#if FRIDAY_BARGE_IN_TEST
    reply_echo_init();
    ESP_ERROR_CHECK(xTaskCreate(reply_player_task, "reply_player", 6144, NULL, 4, &reply_player) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
#endif
    esp_transport_handle_t tcp = esp_transport_tcp_init();
    ESP_ERROR_CHECK(tcp ? ESP_OK : ESP_ERR_NO_MEM);
    websocket_transport = esp_transport_ws_init(tcp);
    ESP_ERROR_CHECK(websocket_transport ? ESP_OK : ESP_ERR_NO_MEM);
    esp_transport_set_default_port(websocket_transport, 80);
    const char *path = strchr(FRIDAY_SERVER_URI + strlen("ws://"), '/');
    const esp_transport_ws_config_t transport_config = {
        .ws_path = path ? path : "/audio",
        .propagate_control_frames = true,
    };
    ESP_ERROR_CHECK(esp_transport_ws_set_config(websocket_transport, &transport_config));
    const esp_websocket_client_config_t config = {
        .uri = FRIDAY_SERVER_URI,
        .ext_transport = websocket_transport,
        .reconnect_timeout_ms = 2000,
        .enable_close_reconnect = true,
        .network_timeout_ms = 5000,
        .buffer_size = MESSAGE_SAMPLES * sizeof(int16_t),
        .task_stack = 4096,
    };
    websocket = esp_websocket_client_init(&config);
    ESP_ERROR_CHECK(websocket ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_websocket_register_events(websocket, WEBSOCKET_EVENT_ANY, websocket_event, NULL));
    ESP_ERROR_CHECK(esp_websocket_client_start(websocket));
    ESP_ERROR_CHECK(xTaskCreate(sender_task, "audio_sender", 6144, NULL, 4, &sender) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    if (FRIDAY_WIFI_OFF_CAPTURE) ESP_LOGI(TAG, "Wi-Fi off during RAM capture enabled");
    if (!FRIDAY_RAM_CAPTURE_TEST) {
        pcm_buffer = heap_caps_malloc(MESSAGE_SAMPLES * sizeof(*pcm_buffer), MALLOC_CAP_8BIT);
        ESP_ERROR_CHECK(pcm_buffer ? ESP_OK : ESP_ERR_NO_MEM);
        ESP_LOGI(TAG, "Audio messages: %d samples (%d ms)", MESSAGE_SAMPLES, MESSAGE_SAMPLES * 1000 / RECORDING_RATE);
    }
    ESP_LOGI(TAG, "Audio queue: %d frames; free heap: %lu bytes", QUEUE_PACKETS,
             (unsigned long)esp_get_free_heap_size());
}

void stream_audio_lost(void) { atomic_store(&input_overflow, true); }

static void fail_capture(const char *reason)
{
    recording_led(false);
    ESP_LOGW(TAG, "Recording %u interrupted: %s; queued=%u/%d", session, reason,
             (unsigned)uxQueueMessagesWaiting(outgoing), QUEUE_PACKETS);
    log_capture("capture_aborted", reason);
    atomic_store(&failure_reason, reason);
    atomic_store(&failed_session, session);
    atomic_store(&capture_error, true);
    atomic_store(&capturing, false);
    // An aborted RAM capture has never been handed to the sender.
    if (PAUSE_CONNECTION && active) {
        atomic_store(&offline_samples, 0);
        xTaskNotifyGive(sender);
    } else if (FRIDAY_RAM_CAPTURE_TEST) {
        atomic_store(&busy, false);
    }
    active = false;
}

void stream_audio(const mic_sample_t *samples, size_t count, bool calibrated, bool loud)
{
    if (!outgoing) return;
#if FRIDAY_WAKEWORD_LED
    // The microphone task also runs during capture and playback, so a hit never blocks audio.
    static int64_t led_until_us;
    if (led_until_us && esp_timer_get_time() >= led_until_us) {
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_2, 0));
        led_until_us = 0;
    }
#endif
    packet_t packet = {.kind = PACKET_AUDIO, .session = session, .count = count};
    if (count > PACKET_SAMPLES) { if (active) fail_capture("oversized microphone frame"); return; }
    audio_pcm_convert(&filter, samples, packet.pcm, count);
    const bool lost = atomic_exchange(&input_overflow, false);
    bool echo_ready = true;
#if FRIDAY_BARGE_IN_TEST
    const uint32_t microphone_end = microphone_input_frame_end_us();
    echo_ready = reply_echo_process(packet.pcm, count, microphone_end, lost);
    if (!active && !atomic_load(&busy) && !atomic_load(&playing) && atomic_load(&socket_up) &&
        xQueueReceive(replies, reply_job, 0) == pdTRUE) {
        speaker_arm_reply();
        atomic_store(&playing, true);
        xTaskNotifyGive(reply_player);
    }
#else
    // Recording and reply playback share the capture queue in the normal build.
    if (!active && !atomic_load(&busy) && !atomic_load(&playing) && atomic_load(&socket_up) &&
        xQueueReceive(replies, packet.reply_id, 0) == pdTRUE) {
        packet.kind = PACKET_REPLY;
        atomic_store(&playing, true);
        if (xQueueSend(outgoing, &packet, 0) != pdTRUE) {
            atomic_store(&playing, false);
            ESP_LOGW(TAG, "Could not queue playback");
        }
        // reply_id shares storage with this frame's PCM.
        return;
    }
#endif
    const bool speaking = atomic_load(&playing);
    bool voice_start = false;
    bool interrupt = false;
#if !FRIDAY_RAM_CAPTURE_TEST
    const unsigned frame_start = sample_clock;
    sample_clock += count;
    unsigned endpoint = 0;
    const bool detected = wakeword_take_hit(&endpoint);
#if FRIDAY_WAKEWORD_LED
    if (detected) {
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_2, 1));
        led_until_us = esp_timer_get_time() + 500000;
    }
#endif
    const bool listen = (FRIDAY_BARGE_IN_TEST || !speaking) && echo_ready && calibrated &&
                        !lost && !active && !atomic_load(&busy) &&
                        !atomic_load(&capture_error) && atomic_load(&socket_up) && network_connected();
    if (!listen) history_count = 0;
    const unsigned back = frame_start - endpoint;
    voice_start = detected && listen && history_count && back <= history_count;
#if FRIDAY_BARGE_IN_TEST
    if (voice_start && speaking) {
        interrupt = true;
        speaker_interrupt_reply();
    }
#endif
    wakeword_monitor_audio(packet.pcm, count, listen, lost, frame_start);
    if (listen && !voice_start) remember_audio(packet.pcm, count, frame_start);
#endif
#if FRIDAY_RAM_CAPTURE_TEST && FRIDAY_FIR_PAIR_TEST
    count = pcm_resample_pair(&fir_pair, &resampler, packet.pcm, count);
#elif FRIDAY_RAM_CAPTURE_TEST && !FRIDAY_NOISE_CAPTURE
    count = pcm_resample(&resampler, packet.pcm, count);
#endif
    if (speaking && !active && !interrupt) {
        armed = false;
        return;
    }
    const int64_t now = esp_timer_get_time();
    bool touch_valid = false;
    button_stable = touch_input_read(&touch_valid);
    const bool microphone_ready = calibrated;
    calibrated = calibrated && touch_valid;
    if (FRIDAY_RAM_CAPTURE_TEST && !ram_capacity && calibrated && atomic_load(&socket_up)) {
        allocate_clip();
        if (!ram_capacity) { atomic_store(&capture_error, true); return; }
    }
    if (active) {
        const char *reason = lost ? "microphone overflow" : !atomic_load(&voice_session) && !touch_valid ? "invalid touch input"
            : !microphone_ready ? "invalid microphone input"
            : !FRIDAY_WIFI_OFF_CAPTURE && !network_connected() ? "Wi-Fi lost"
            : !PAUSE_CONNECTION && !atomic_load(&socket_up) ? "server disconnected"
            : atomic_load(&capture_error) ? "send failed" : !FRIDAY_RAM_CAPTURE_TEST && now - started_at > 120000000 ? "time limit" : NULL;
        if (reason) fail_capture(reason);
    }
    const bool voice_active = active && atomic_load(&voice_session);
    const bool end_voice = voice_active && silence_elapsed;
    if (end_voice || (!voice_active && !button_stable && !voice_start)) {
        if (active) {
            recording_led(false);
            const char *reason = !end_voice ? "button released" :
                silence.heard_command ? "2 s without speech" : "5 s without command";
            ESP_LOGI(TAG, "%s: ending recording %u (%u samples)", reason, session, sample_total);
            packet.kind = FRIDAY_RAM_CAPTURE_TEST ? PACKET_RAM_CLIP : PACKET_END;
            packet.count = sample_total;
            if (PAUSE_CONNECTION) {
                atomic_store(&offline_samples, sample_total);
                xTaskNotifyGive(sender);
            } else if (xQueueSend(outgoing, &packet, 0) != pdTRUE) fail_capture("queue full at end");
            if (active) log_capture("capture_ended", reason);
            active = false;
            atomic_store(&capturing, false);
        }
        // Require a released button after boot, calibration or any failed attempt.
        if (calibrated && !atomic_load(&busy) && uxQueueMessagesWaiting(outgoing) == 0) {
            armed = true;
            atomic_store(&capture_error, false);
        }
        return;
    }
    if (!active && (armed || voice_start)) {
        armed = false;
        if (!(voice_start ? microphone_ready : calibrated) || !atomic_load(&socket_up) || !network_connected() || atomic_load(&busy)) {
            atomic_store(&capture_error, true);
            return;
        }
        ++session;
        atomic_store(&failure_reason, NULL);
        atomic_store(&voice_session, voice_start && (interrupt || !button_stable));
        silence = (voice_silence_t){0};
#if FRIDAY_INMP441 && !FRIDAY_RAM_CAPTURE_TEST
        if (atomic_load(&voice_session)) speech_endpoint_reset(&speech_endpoint);
#endif
        silence_elapsed = false;
        ESP_LOGI(TAG, "%s: starting recording %u", atomic_load(&voice_session) ? "Wake word" : "Button pressed", session);
        atomic_store(&clip_full, false);
        sample_total = 0;
        started_at = now;
        if (interrupt) log_capture("barge_in_hit", "wake word during playback");
        log_capture("capture_started", interrupt ? "barge in" : atomic_load(&voice_session) ? "wake word" : "button");
        packet.session = session;
        packet.kind = atomic_load(&voice_session) && !interrupt ? PACKET_WAKE_START : PACKET_START;
        if (interrupt) atomic_store(&wake_cue_finished, session);
        atomic_store(&busy, true);
        if (PAUSE_CONNECTION) {
            atomic_store(&connection_phase, CONNECTION_STOPPING);
            packet.kind = PACKET_PAUSE_CONNECTION;
            // Discard 300 ms of PCM after stopping the connection to clear the input DMA queue and FIR history.
            discard_samples = RECORDING_RATE * 3 / 10;
            if (xQueueSend(outgoing, &packet, 0) != pdTRUE) {
                atomic_store(&connection_phase, CONNECTION_NORMAL);
                fail_capture("queue full when pausing connection");
                return;
            }
        }
        if (!FRIDAY_RAM_CAPTURE_TEST && xQueueSend(outgoing, &packet, 0) != pdTRUE) { fail_capture("queue full at start"); return; }
#if !FRIDAY_RAM_CAPTURE_TEST
        if (atomic_load(&voice_session)) {
            packet_t replay = {.kind = PACKET_AUDIO, .session = session};
            for (unsigned left = back; left;) {
                unsigned pos = (frame_start - left) % HISTORY;
                unsigned n = left < PACKET_SAMPLES ? left : PACKET_SAMPLES;
                if (n > HISTORY - pos) n = HISTORY - pos;
                memcpy(replay.pcm, history + pos, n * sizeof(*history));
                replay.count = n;
                if (xQueueSend(outgoing, &replay, 0) != pdTRUE) { fail_capture("queue full at wake"); return; }
                sample_total += n;
                left -= n;
            }
        }
        history_count = 0;
#endif
        active = true;
        if (!PAUSE_CONNECTION) atomic_store(&capturing, true);
        packet.kind = PACKET_AUDIO;
    }
    if (active) {
        if (PAUSE_CONNECTION && !atomic_load(&capturing)) {
            if (atomic_load(&connection_phase) != CONNECTION_PAUSED) return;
            if (discard_samples) {
                discard_samples -= count < discard_samples ? count : discard_samples;
                return;
            }
            ESP_LOGI(TAG, "Clip %u: first buffered PCM frame", session);
            recording_led(true);
            atomic_store(&capturing, true);
        }
        if (FRIDAY_RAM_CAPTURE_TEST) {
            if (sample_total == ram_capacity) return;
            unsigned offset = 0;
            while (offset < count && sample_total < ram_capacity) {
                unsigned used = sample_total % PAGE_SAMPLES;
                unsigned take = PAGE_SAMPLES - used;
                if (take > count - offset) take = count - offset;
                memcpy(pages[sample_total / PAGE_SAMPLES] + used, packet.pcm + offset,
                       take * sizeof(int16_t));
                sample_total += take;
                offset += take;
            }
            if (sample_total == ram_capacity) {
                recording_led(false);
                atomic_store(&clip_full, true);
            }
            return;
        }
        packet.session = session;
        packet.count = count;
        if (xQueueSend(outgoing, &packet, 0) != pdTRUE) fail_capture("network queue full");
        else {
            sample_total += count;
            // Capture continuously so speech overlapping the cue is still sent.
            // Start the five-second window only after playback (including DMA drain).
            if (atomic_load(&voice_session) && atomic_load(&wake_cue_finished) == session) {
#if FRIDAY_INMP441 && !FRIDAY_RAM_CAPTURE_TEST
                silence_elapsed = speech_endpoint_elapsed(&speech_endpoint, &silence, packet.pcm, count);
#else
                silence_elapsed = voice_silence_elapsed(&silence, loud, count);
#endif
            }
        }
    }
}

const char *stream_status(void)
{
    if (!network_configured()) return "SETUP WIFI";
    if (PAUSE_CONNECTION && atomic_load(&connection_phase) != CONNECTION_NORMAL) {
        if (atomic_load(&capture_error)) return "RECORD ERROR";
        if (atomic_load(&capturing)) return atomic_load(&clip_full) ? "FULL" : "RECORD";
        return atomic_load(&connection_phase) == CONNECTION_RESTORING ? "SENDING" : "PREPARING";
    }
    if (!network_connected()) return "WIFI CONNECTING";
    if (!touch_input_ready()) return "TOUCH CAL";
    if (atomic_load(&playing) && !atomic_load(&capturing)) return "SPEAKING";
    if (atomic_load(&capture_error)) return "RECORD ERROR";
    if (atomic_load(&capturing)) return atomic_load(&voice_session) ? "LISTENING" : atomic_load(&clip_full) ? "FULL" : "RECORD";
    if (!atomic_load(&socket_up)) return "NO SERVER";
    if (atomic_load(&busy)) return "SENDING";
    return "";
}

void stream_log_button(void)
{
    touch_input_log();
    ESP_LOGI(TAG, "Touch: pressed=%d armed=%d recording=%d wifi=%d server=%d error=%d",
             button_stable, armed, active, network_connected(), atomic_load(&socket_up),
             atomic_load(&capture_error));
}
