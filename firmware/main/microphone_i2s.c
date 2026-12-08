#include "microphone_input.h"
#include "inmp441.h"
#include "stream.h"

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"
#include "sdkconfig.h"

enum { MIC_BCLK = 32, MIC_WS = 33, DMA_FRAMES = 128 };
_Static_assert(FRAME_SAMPLES % DMA_FRAMES == 0, "Audio frames must contain whole DMA blocks");
#define MIC_CLOCK_FREE(pin) ((pin) != MIC_BCLK && (pin) != MIC_WS)
_Static_assert(MIC_CLOCK_FREE(CONFIG_FRIDAY_LCD_SCLK) && MIC_CLOCK_FREE(CONFIG_FRIDAY_LCD_MOSI) &&
               MIC_CLOCK_FREE(CONFIG_FRIDAY_LCD_RESET) && MIC_CLOCK_FREE(CONFIG_FRIDAY_LCD_DC) &&
               MIC_CLOCK_FREE(CONFIG_FRIDAY_MIC_GPIO), "Microphone clocks overlap another signal");

static i2s_chan_handle_t rx;

static bool rx_overflow(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    (void)channel;
    (void)event;
    (void)context;
    stream_audio_lost();
    return false;
}

void microphone_input_start(void)
{
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = 8;
    channel.dma_frame_num = DMA_FRAMES;
    ESP_ERROR_CHECK(i2s_new_channel(&channel, NULL, &rx));
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED, .bclk = MIC_BCLK, .ws = MIC_WS,
            .dout = I2S_GPIO_UNUSED, .din = CONFIG_FRIDAY_MIC_GPIO,
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx, &config));
    const i2s_event_callbacks_t callbacks = {.on_recv_q_ovf = rx_overflow};
    ESP_ERROR_CHECK(i2s_channel_register_event_callback(rx, &callbacks, NULL));
    ESP_ERROR_CHECK(i2s_channel_enable(rx));
    ESP_LOGI("microphone", "INMP441 I2S0 RX: SCK=%d WS=%d SD=%d, left slot, %d Hz",
             MIC_BCLK, MIC_WS, CONFIG_FRIDAY_MIC_GPIO, AUDIO_SAMPLE_RATE);
}

size_t microphone_input_read(mic_sample_t *samples, bool *raw_clipped)
{
    // Digital clipping is measured directly in the signed PCM samples.
    *raw_clipped = false;
    int32_t stereo[2 * DMA_FRAMES];
    for (size_t i = 0; i < FRAME_SAMPLES; i += DMA_FRAMES) {
        size_t bytes = 0;
        ESP_ERROR_CHECK(i2s_channel_read(rx, stereo, sizeof(stereo), &bytes, 1000));
        ESP_ERROR_CHECK(bytes == sizeof(stereo) ? ESP_OK : ESP_ERR_INVALID_SIZE);
        inmp441_unpack_left(stereo, &samples[i], DMA_FRAMES);
    }
    return FRAME_SAMPLES;
}

void microphone_input_stop(void)
{
    ESP_ERROR_CHECK(i2s_channel_disable(rx));
}
