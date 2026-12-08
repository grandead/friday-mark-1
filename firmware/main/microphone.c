#include "microphone.h"
#include "microphone_input.h"
#include "stream.h"
#include "voice_capture.h"
#include "wakeword_monitor.h"

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "microphone";
static QueueHandle_t latest_level;

static void microphone_task(void *argument)
{
    (void)argument;
    mic_sample_t samples[FRAME_SAMPLES];
    unsigned clip_hold_samples = 0;
    unsigned log_samples = 0;
    audio_calibration_t calibration;
#if FRIDAY_INMP441
    voice_band_t speech_band = {0};
#endif
    audio_calibration_reset(&calibration);

    while (true) {
        bool raw_clipped = false;
        size_t count = microphone_input_read(samples, &raw_clipped);
        if (count == 0) {
            vTaskDelay(1);
            continue;
        }

        audio_level_t level = audio_level_measure(samples, count);
#if FRIDAY_INMP441
        level.rms = voice_band_rms(&speech_band, samples, count);
#endif
        level.clipped |= raw_clipped;
        const bool was_calibrating = !calibration.ready;
        audio_calibration_apply(&calibration, &level, count);
        float speech_threshold = voice_activity_threshold(&calibration);
        stream_audio(samples, count, calibration.ready && level.bias_ok,
                     level.rms > speech_threshold);
        if (was_calibrating && calibration.ready) {
            ESP_LOGI(TAG, "Background calibrated: RMS=%.1f, speech threshold=%.1f",
                     calibration.noise_rms, speech_threshold);
        }
        if (level.clipped) {
            clip_hold_samples = AUDIO_SAMPLE_RATE / 2;
        } else {
            clip_hold_samples = clip_hold_samples > count ? clip_hold_samples - count : 0;
        }
        level.clipped = clip_hold_samples > 0;
        xQueueOverwrite(latest_level, &level);

        log_samples += count;
        if (log_samples >= AUDIO_SAMPLE_RATE) {
            stream_log_button();
            ESP_LOGI(TAG, "GPIO%d: DC=%.0f RMS=%.1f noise=%.1f cal=%d clip=%d bias_ok=%d",
                     CONFIG_FRIDAY_MIC_GPIO, level.dc, level.rms,
                     level.noise_rms, level.calibrating, level.clipped, level.bias_ok);
            log_samples = 0;
        }
        // Yield even if the DMA pool is catching up after a scheduling delay.
        vTaskDelay(1);
    }
}

void microphone_start(bool trial_boot)
{
    latest_level = xQueueCreate(1, sizeof(audio_level_t));
    ESP_ERROR_CHECK(latest_level ? ESP_OK : ESP_ERR_NO_MEM);
    microphone_input_start();
    if (!FRIDAY_RAM_CAPTURE_TEST && (!trial_boot || FRIDAY_REQUIRE_WAKEWORD)) wakeword_monitor_start();
    if (trial_boot) {
        // Quiesce microphone DMA before the trial writes otadata with the flash cache disabled.
        microphone_input_stop();
        return;
    }
    ESP_ERROR_CHECK(xTaskCreate(microphone_task, "microphone", 8192, NULL, 5, NULL)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

bool microphone_latest(audio_level_t *level)
{
    return xQueuePeek(latest_level, level, 0) == pdTRUE;
}
