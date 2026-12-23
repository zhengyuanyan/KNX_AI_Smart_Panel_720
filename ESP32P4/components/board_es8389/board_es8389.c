#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "board_es8389.h"

static const char *TAG = "board_es8389";

#define ES8389_I2C_CLOCK_HZ 100000
#define ES8389_I2S_PORT     I2S_NUM_0

static i2c_master_bus_handle_t s_i2c_bus;
static i2s_chan_handle_t s_i2s_tx;
static const audio_codec_ctrl_if_t *s_ctrl_if;
static const audio_codec_gpio_if_t *s_gpio_if;
static const audio_codec_if_t *s_codec_if;
static const audio_codec_data_if_t *s_data_if;
static esp_codec_dev_handle_t s_codec_dev;
static bool s_ready;
static bool s_opened;
static uint32_t s_sample_rate;
static uint8_t s_volume = 70;
static bool s_pa_on;

/* TC8002D /SHUTDOWN: low = amplifier on, high = shut down (Kconfig). */
void board_es8389_pa_set(bool on)
{
#if CONFIG_BOARD_ES8389_PA_SHUTDOWN_GPIO >= 0
    int level = (on == (CONFIG_BOARD_ES8389_PA_SHUTDOWN_LEVEL != 0)) ? 1 : 0;
    gpio_set_level((gpio_num_t)CONFIG_BOARD_ES8389_PA_SHUTDOWN_GPIO, level);
    s_pa_on = on;
#else
    (void)on;
#endif
}

bool board_es8389_pa_is_on(void)
{
    return s_pa_on;
}

static void pa_init(void)
{
#if CONFIG_BOARD_ES8389_PA_SHUTDOWN_GPIO >= 0
    gpio_config_t pa = {
        .pin_bit_mask = 1ULL << CONFIG_BOARD_ES8389_PA_SHUTDOWN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&pa);
    board_es8389_pa_set(false); /* amplifier off while nothing plays */
#endif
}

static esp_err_t i2s_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(ES8389_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true; /* write zeros on underrun instead of repeating the last sample */
    esp_err_t err = i2s_new_channel(&chan_cfg, &s_i2s_tx, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(44100),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = (gpio_num_t)CONFIG_BOARD_ES8389_MCLK_GPIO,
            .bclk = (gpio_num_t)CONFIG_BOARD_ES8389_SCLK_GPIO,
            .ws = (gpio_num_t)CONFIG_BOARD_ES8389_LRCK_GPIO,
            .dout = (gpio_num_t)CONFIG_BOARD_ES8389_DSDIN_GPIO,
            .din = GPIO_NUM_NC, /* ASDOUT (ADC) is not used by the player */
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    err = i2s_channel_init_std_mode(s_i2s_tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
        return err;
    }
    /* Enable now so BCLK/WS/MCLK are already running when the codec PLL starts. */
    err = i2s_channel_enable(s_i2s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
        return err;
    }
    return ESP_OK;
}

esp_err_t board_es8389_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    i2c_master_bus_config_t i2c_bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = (i2c_port_num_t)CONFIG_BOARD_ES8389_I2C_PORT,
        .sda_io_num = (gpio_num_t)CONFIG_BOARD_ES8389_I2C_SDA_GPIO,
        .scl_io_num = (gpio_num_t)CONFIG_BOARD_ES8389_I2C_SCL_GPIO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&i2c_bus_cfg, &s_i2c_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus (SDA=%d SCL=%d) failed: %s", CONFIG_BOARD_ES8389_I2C_SDA_GPIO,
                 CONFIG_BOARD_ES8389_I2C_SCL_GPIO, esp_err_to_name(err));
        return err;
    }

    if (i2s_init() != ESP_OK) {
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
        return ESP_FAIL;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = CONFIG_BOARD_ES8389_I2C_PORT,
        .addr = ES8389_CODEC_DEFAULT_ADDR,
        .bus_handle = s_i2c_bus,
        .clock_speed_hz = ES8389_I2C_CLOCK_HZ,
    };
    s_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    s_gpio_if = audio_codec_new_gpio();
    if (s_ctrl_if == NULL || s_gpio_if == NULL) {
        ESP_LOGE(TAG, "codec control interface creation failed");
        goto fail;
    }

    es8389_codec_cfg_t codec_cfg = {
        .ctrl_if = s_ctrl_if,
        .gpio_if = s_gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        /* The amplifier pin is driven by this file (board_es8389_pa_set()), the
         * codec driver leaves it alone. */
        .pa_pin = -1,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = false, /* ES8389 runs from its own PLL fed by SCLK */
        .digital_mic = false,
        .invert_mclk = false,
        .invert_sclk = false,
        .hw_gain = {
            .pa_voltage = 5.0,
            .codec_dac_voltage = 3.3,
        },
        .no_dac_ref = false,
        .mclk_div = 256,
    };
    s_codec_if = es8389_codec_new(&codec_cfg);
    if (s_codec_if == NULL) {
        ESP_LOGE(TAG, "ES8389 codec creation failed");
        goto fail;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = ES8389_I2S_PORT,
        .tx_handle = s_i2s_tx,
    };
    s_data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (s_data_if == NULL) {
        ESP_LOGE(TAG, "I2S data interface creation failed");
        goto fail;
    }

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = s_codec_if,
        .data_if = s_data_if,
    };
    s_codec_dev = esp_codec_dev_new(&dev_cfg);
    if (s_codec_dev == NULL) {
        ESP_LOGE(TAG, "codec device creation failed");
        goto fail;
    }

    pa_init();
    s_ready = true;
    ESP_LOGI(TAG, "ES8389 ready: I2C%d SDA=%d SCL=%d, I2S MCLK=%d SCLK=%d LRCK=%d DSDIN=%d, PA=GPIO%d (%s, off)",
             CONFIG_BOARD_ES8389_I2C_PORT, CONFIG_BOARD_ES8389_I2C_SDA_GPIO, CONFIG_BOARD_ES8389_I2C_SCL_GPIO,
             CONFIG_BOARD_ES8389_MCLK_GPIO, CONFIG_BOARD_ES8389_SCLK_GPIO, CONFIG_BOARD_ES8389_LRCK_GPIO,
             CONFIG_BOARD_ES8389_DSDIN_GPIO, CONFIG_BOARD_ES8389_PA_SHUTDOWN_GPIO,
             CONFIG_BOARD_ES8389_PA_SHUTDOWN_LEVEL ? "high = on" : "low = on");
    return ESP_OK;

fail:
    if (s_data_if != NULL) {
        audio_codec_delete_data_if(s_data_if);
        s_data_if = NULL;
    }
    if (s_codec_if != NULL) {
        audio_codec_delete_codec_if(s_codec_if);
        s_codec_if = NULL;
    }
    if (s_ctrl_if != NULL) {
        audio_codec_delete_ctrl_if(s_ctrl_if);
        s_ctrl_if = NULL;
    }
    if (s_gpio_if != NULL) {
        audio_codec_delete_gpio_if(s_gpio_if);
        s_gpio_if = NULL;
    }
    if (s_i2s_tx != NULL) {
        i2s_channel_disable(s_i2s_tx);
        i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
    }
    i2c_del_master_bus(s_i2c_bus);
    s_i2c_bus = NULL;
    return ESP_FAIL;
}

bool board_es8389_is_ready(void)
{
    return s_ready;
}

esp_err_t board_es8389_open(uint32_t sample_rate)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_opened) {
        if (s_sample_rate == sample_rate) {
            return ESP_OK;
        }
        board_es8389_close();
    }

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,
        .channel_mask = 0x03,
        .sample_rate = sample_rate,
        .mclk_multiple = 256,
    };
    int ret = esp_codec_dev_open(s_codec_dev, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_open(%u Hz) failed: %d", (unsigned)sample_rate, ret);
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_vol(s_codec_dev, s_volume);
    board_es8389_pa_set(true); /* amplifier on while the DAC plays */
    s_opened = true;
    s_sample_rate = sample_rate;
    ESP_LOGI(TAG, "DAC opened: %u Hz, 16 bit stereo, volume %u%%, TC8002D on", (unsigned)sample_rate,
             (unsigned)s_volume);
    return ESP_OK;
}

bool board_es8389_is_open(void)
{
    return s_opened;
}

esp_err_t board_es8389_close(void)
{
    if (!s_ready || !s_opened) {
        return ESP_OK;
    }
    esp_codec_dev_close(s_codec_dev);
    board_es8389_pa_set(false); /* amplifier off again */
    s_opened = false;
    return ESP_OK;
}

esp_err_t board_es8389_write(const void *pcm, size_t len)
{
    if (!s_ready || !s_opened || pcm == NULL || len == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    int ret = esp_codec_dev_write(s_codec_dev, (void *)pcm, (int)len);
    if (ret != ESP_CODEC_DEV_OK) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t board_es8389_set_volume(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    s_volume = percent;
    if (s_ready) {
        esp_codec_dev_set_out_vol(s_codec_dev, s_volume);
    }
    return ESP_OK;
}

uint8_t board_es8389_volume(void)
{
    return s_volume;
}

esp_err_t board_es8389_set_mute(bool mute)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_codec_dev_set_out_mute(s_codec_dev, mute) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

/* ---------------- touch click ---------------- */

#define CLICK_RATE 44100
#define CLICK_MS   35
#define CLICK_HZ   2200.0f
#define CLICK_FRAMES ((CLICK_RATE / 1000) * CLICK_MS)
#define CLICK_DECAY 0.0025f /* exponential decay per sample */

esp_err_t board_es8389_play_click(uint8_t volume_percent)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_opened) {
        return ESP_ERR_INVALID_STATE; /* the MP3 player owns the DAC: no click */
    }
    if (volume_percent == 0) {
        return ESP_OK;
    }
    /* Synthesized once: a short 2.2 kHz sine with an exponential decay (a
     * soft "tick"), interleaved stereo. Kept in PSRAM, written in two halves
     * so the I2S DMA never runs dry in the middle. */
    static int16_t *click;
    if (click == NULL) {
        click = heap_caps_malloc(CLICK_FRAMES * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (click == NULL) {
            return ESP_ERR_NO_MEM;
        }
        float env = 1.0f;
        for (int i = 0; i < CLICK_FRAMES; i++) {
            float v = sinf(2.0f * (float)M_PI * CLICK_HZ * (float)i / (float)CLICK_RATE) * env;
            int16_t s = (int16_t)(v * 26000.0f);
            click[i * 2] = s;
            click[i * 2 + 1] = s;
            env *= (1.0f - CLICK_DECAY);
        }
    }

    uint8_t saved_volume = s_volume;
    s_volume = volume_percent;
    esp_err_t err = board_es8389_open(CLICK_RATE); /* also switches the PA on */
    if (err != ESP_OK) {
        s_volume = saved_volume;
        return err;
    }
    board_es8389_write(click, CLICK_FRAMES * 2 * sizeof(int16_t));
    board_es8389_close(); /* PA off again */
    s_volume = saved_volume;
    return ESP_OK;
}

/* Plays one short buffer of 16-bit stereo PCM at `sample_rate` with its own
 * volume, switching the DAC and the amplifier on just for it and off again
 * afterwards (used for the WAV touch sound). The volume of the music stream
 * (s_volume) is restored, so the two volumes stay independent. */
esp_err_t board_es8389_play_pcm(const void *pcm, size_t len, uint32_t sample_rate, uint8_t volume_percent)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_opened) {
        return ESP_ERR_INVALID_STATE; /* the MP3 player owns the DAC: no touch sound */
    }
    if (pcm == NULL || len == 0 || volume_percent == 0) {
        return ESP_OK;
    }
    uint8_t saved_volume = s_volume;
    s_volume = volume_percent;
    esp_err_t err = board_es8389_open(sample_rate); /* also switches the PA on */
    if (err != ESP_OK) {
        s_volume = saved_volume;
        return err;
    }
    err = board_es8389_write(pcm, len);
    board_es8389_close(); /* PA off again */
    s_volume = saved_volume;
    return err;
}
