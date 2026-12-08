#include "microphone_input.h"
#include "adc_oversampling.h"
#include "stream.h"
#include <string.h>

#include "esp_adc/adc_continuous.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

enum { SAMPLE_RATE = AUDIO_SAMPLE_RATE, ADC_POOL_SAMPLES = 4096,
       FRAME_BYTES = FRAME_SAMPLES * SOC_ADC_DIGI_RESULT_BYTES,
       ADC_RATE = SAMPLE_RATE * ADC_READINGS_PER_SAMPLE };

static const char *TAG = "microphone";
static adc_continuous_handle_t adc;
static adc_channel_t channel;

static bool adc_overflow(adc_continuous_handle_t handle,
                         const adc_continuous_evt_data_t *event, void *context)
{
    (void)handle; (void)event; (void)context;
    stream_audio_lost();
    return false;
}

size_t microphone_input_read(mic_sample_t *samples, bool *raw_clipped)
{
    static adc_average_t average;
    uint8_t frame[FRAME_BYTES];
    size_t count = 0;
    // Drain DMA at the ADC rate. Publish levels and PCM at the usual 512-sample cadence.
    size_t remaining = FRAME_BYTES * ADC_READINGS_PER_SAMPLE;
    while (remaining) {
        size_t request = remaining < sizeof(frame) ? remaining : sizeof(frame);
        uint32_t bytes_read = 0;
        const esp_err_t err = adc_continuous_read(adc, frame, request, &bytes_read, 1000);
        // An ADC fault should be visible in the serial log, not a frozen meter.
        ESP_ERROR_CHECK(err);
        remaining -= bytes_read;
        for (size_t offset = 0; offset + SOC_ADC_DIGI_RESULT_BYTES <= bytes_read;
             offset += SOC_ADC_DIGI_RESULT_BYTES) {
            adc_digi_output_data_t sample = {0};
            memcpy(&sample, frame + offset, SOC_ADC_DIGI_RESULT_BYTES);
            if (sample.type1.channel != channel) continue;
            uint16_t reading = sample.type1.data;
            *raw_clipped |= reading <= ADC_CLIP_LOW || reading >= ADC_CLIP_HIGH;
            if (adc_average_push(&average, reading, &samples[count])) ++count;
        }
    }
    return count;
}

void microphone_input_start(void)
{
    adc_unit_t unit;
    ESP_ERROR_CHECK(adc_continuous_io_to_channel(CONFIG_FRIDAY_MIC_GPIO, &unit, &channel));
    ESP_ERROR_CHECK(unit == ADC_UNIT_1 ? ESP_OK : ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK((CONFIG_FRIDAY_MIC_GPIO != CONFIG_FRIDAY_LCD_SCLK &&
                     CONFIG_FRIDAY_MIC_GPIO != CONFIG_FRIDAY_LCD_MOSI &&
                     CONFIG_FRIDAY_MIC_GPIO != CONFIG_FRIDAY_LCD_RESET &&
                     CONFIG_FRIDAY_MIC_GPIO != CONFIG_FRIDAY_LCD_DC) ? ESP_OK : ESP_ERR_INVALID_ARG);

    const adc_continuous_handle_cfg_t handle_config = {
        .max_store_buf_size = ADC_POOL_SAMPLES * SOC_ADC_DIGI_RESULT_BYTES,
        .conv_frame_size = FRAME_BYTES,
        .flags.flush_pool = false,
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&handle_config, &adc));
    adc_digi_pattern_config_t pattern = {
        .atten = ADC_ATTEN_DB_12,
        .channel = channel,
        .unit = unit,
        .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
    };
    const adc_continuous_config_t config = {
        .sample_freq_hz = ADC_RATE,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
        .format = ADC_DIGI_OUTPUT_FORMAT_TYPE1,
        .pattern_num = 1,
        .adc_pattern = &pattern,
    };
    ESP_ERROR_CHECK(adc_continuous_config(adc, &config));
    const adc_continuous_evt_cbs_t callbacks = {.on_pool_ovf = adc_overflow};
    ESP_ERROR_CHECK(adc_continuous_register_event_callbacks(adc, &callbacks, NULL));
    ESP_ERROR_CHECK(adc_continuous_start(adc));
    ESP_LOGI(TAG, "MAX9814 OUT -> GPIO%d (ADC1 channel %d), ADC %d Hz, audio %d Hz, %d samples/frame",
             CONFIG_FRIDAY_MIC_GPIO, channel, ADC_RATE, SAMPLE_RATE, FRAME_SAMPLES);
}

void microphone_input_stop(void)
{
    ESP_ERROR_CHECK(adc_continuous_stop(adc));
}
