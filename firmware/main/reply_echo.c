#include "reply_echo.h"
#include "echo_filter.h"
#include "microphone_input.h"

#include <stdatomic.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

enum { TX_HISTORY = 6, TX_QUEUE = 4, TX_BLOCK_US = REPLY_ECHO_TX_FRAMES * 1000000 / REPLY_ECHO_RATE };
typedef struct {
    uint32_t end_us;
    int16_t pcm[REPLY_ECHO_TX_FRAMES];
} reference_t;

static QueueHandle_t tx_blocks;
static atomic_bool output_active;
static atomic_uint output_generation;

static reference_t reference[TX_HISTORY];
static unsigned next_ref, available;
static unsigned filter_generation;
static echo_filter_t filter;
static int16_t microphone[FRAME_SAMPLES], aligned[FRAME_SAMPLES];
static uint32_t microphone_end;
static bool microphone_valid;

void reply_echo_init(void)
{
    tx_blocks = xQueueCreate(TX_QUEUE, sizeof(reference_t));
    ESP_ERROR_CHECK(tx_blocks ? ESP_OK : ESP_ERR_NO_MEM);
}

void reply_echo_output(bool active)
{
    if (active) atomic_fetch_add(&output_generation, 1);
    atomic_store(&output_active, active);
}

bool IRAM_ATTR reply_echo_tx_isr(const int16_t *stereo, uint32_t end_us)
{
    reference_t block;
    block.end_us = end_us;
    for (unsigned i = 0; i < REPLY_ECHO_TX_FRAMES; ++i) block.pcm[i] = stereo[i * 2];
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(tx_blocks, &block, &woken);
    return woken == pdTRUE;
}

static bool reference_sample(uint32_t time_us, int16_t *sample)
{
    for (unsigned i = 0; i < available; ++i) {
        const unsigned index = (next_ref + TX_HISTORY - 1 - i) % TX_HISTORY;
        const reference_t *block = &reference[index];
        const int32_t before_end = (int32_t)(block->end_us - time_us);
        if (before_end < 0 || before_end >= TX_BLOCK_US) continue;
        // The last sample is one sample period before the end of the DMA block.
        if (before_end > (REPLY_ECHO_TX_FRAMES - 1) * 1000 / 12) {
            *sample = block->pcm[0];
            return true;
        }
        const unsigned position = (REPLY_ECHO_TX_FRAMES - 1) * 1000 - before_end * 12;
        const unsigned frame = position / 1000;
        const unsigned fraction = position % 1000;
        const int first = block->pcm[frame];
        int second = first;
        if (frame + 1 < REPLY_ECHO_TX_FRAMES) second = block->pcm[frame + 1];
        *sample = first + (second - first) * (int)fraction / 1000;
        return true;
    }
    *sample = 0;
    return false;
}

bool reply_echo_process(int16_t *pcm, size_t count, uint32_t end_us, bool lost)
{
    if (count != FRAME_SAMPLES) return false;
    const unsigned generation = atomic_load(&output_generation);
    if (filter_generation != generation) {
        filter_generation = generation;
        memset(&filter, 0, sizeof(filter));
    }
    while (xQueueReceive(tx_blocks, &reference[next_ref], 0) == pdTRUE) {
        next_ref = (next_ref + 1) % TX_HISTORY;
        if (available < TX_HISTORY) ++available;
    }

    for (unsigned i = 0; i < count; ++i) {
        const int16_t current = pcm[i];
        pcm[i] = microphone[i];
        microphone[i] = current;
    }
    const uint32_t previous_end = microphone_end;
    microphone_end = end_us;
    const uint32_t elapsed_us = end_us - previous_end;
    const bool ready = microphone_valid && !lost && elapsed_us >= 31000 && elapsed_us <= 33000;
    microphone_valid = !lost;
    if (!ready) return false;

    const bool active = atomic_load(&output_active);
    if (!available || (int32_t)(previous_end - reference[(next_ref + TX_HISTORY - 1) % TX_HISTORY].end_us) > 70000) {
        return !active;
    }
    unsigned covered = 0;
    for (unsigned i = 0; i < count; ++i) {
        // Allow a small lead for relative DMA and converter delays.
        const uint32_t time_us = previous_end - (count - i) * 125 / 2 + 500;
        covered += reference_sample(time_us, &aligned[i]);
    }
    echo_filter_process(&filter, aligned, pcm, count);
    return !active || covered >= count - 16;
}
