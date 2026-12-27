#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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
static i2s_chan_handle_t s_i2s_rx;
static const audio_codec_ctrl_if_t *s_ctrl_if;
static const audio_codec_gpio_if_t *s_gpio_if;
static const audio_codec_if_t *s_codec_if;
static const audio_codec_data_if_t *s_data_if;
static esp_codec_dev_handle_t s_codec_dev;    /* DAC (OUT) */
static esp_codec_dev_handle_t s_codec_dev_in; /* ADC (IN), voice capture */
static bool s_voice_in_open;                  /* ADC / I2S RX are running */
/* PGA gain of both microphones. 12 dB left "你好小智" at -59 dBFS (the ES8389
 * ADC is quiet: room noise -69 dBFS, speech -59 dBFS), which is also right at
 * the AFE VAD energy threshold (-60 dBFS) - the wake word was detected by
 * WakeNet but the VAD never saw speech. 24 dB puts speech around -47 dBFS.
 * The wake word gate is relative to the noise floor (voice_afe.c), so the
 * higher gain does not turn room noise into wake words. */
static float s_mic_gain_db = 24.0f;           /* PGA gain of both microphones */
/* Who owns the codec right now: the music stream, the touch sound session or
 * the voice capture (Phase 4). Only one of them can be active. */
typedef enum {
    OWNER_NONE = 0,
    OWNER_MUSIC,
    OWNER_TOUCH,
    OWNER_VOICE,
} dac_owner_t;

/* Settling time between the codec configuration and the amplifier enable: the
 * DAC output is at digital silence by then, which keeps the TC8002D from
 * amplifying the DC step of its own power-up (the audible "pop"). */
#define ES8389_PA_SETTLE_MS 15
/* Sample rate of the idle (touch) session: the rate of the touch WAV. */
#define ES8389_IDLE_RATE 44100

static bool s_ready;
static dac_owner_t s_owner = OWNER_NONE;
static uint32_t s_sample_rate;
static uint8_t s_volume = 70;       /* music / stream volume */
static uint8_t s_touch_volume = 60; /* touch sound volume, independent */
static bool s_pa_on;
/* Amplifier enable (the 静音 switch of the settings page): while it is on the
 * TC8002D stays enabled - no keying per touch or per track - and the DAC runs
 * at silence between the sounds so the amplifier input is always defined.
 * While it is off the SHUTDOWN pin stays high (hardware mute). */
static bool s_amp_enabled = true;

/* Volume curve: 0 = mute, 1..100 = -30 .. 0 dB linear in dB (0.3 dB per step).
 * See board_es8389.h. */
#define ES8389_VOLUME_RANGE_DB 30.0f

float board_es8389_volume_db(uint8_t percent)
{
    if (percent == 0) {
        return -96.0f; /* mute */
    }
    if (percent > 100) {
        percent = 100;
    }
    return -ES8389_VOLUME_RANGE_DB * (float)(100 - percent) / 100.0f;
}

float board_es8389_volume_gain(uint8_t percent)
{
    if (percent == 0) {
        return 0.0f;
    }
    return powf(10.0f, board_es8389_volume_db(percent) / 20.0f);
}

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

/* TC8002D /SHUTDOWN is initialised last (see board_es8389_init()) and without
 * a glitch: the output latch is loaded with the "amplifier off" level before
 * the output driver is enabled. The reset default of the latch is low, i.e.
 * "amplifier on", so configuring the pin first would switch the TC8002D on for
 * a moment while the codec is already powered - that is the pop at boot. */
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
    board_es8389_pa_set(false); /* latch the "off" level ... */
    gpio_config(&pa);           /* ... then enable the output driver */
    board_es8389_pa_set(false); /* amplifier off while nothing plays */
#endif
}

static esp_err_t i2s_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(ES8389_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true; /* write zeros on underrun instead of repeating the last sample */
    /* TX (DAC) and RX (ADC) of the one I2S port: the ES8389 shares MCLK/BCLK/
     * LRCK between both directions, so capture (Phase 4 voice) runs full duplex
     * at the same sample rate as playback. */
    esp_err_t err = i2s_new_channel(&chan_cfg, &s_i2s_tx, &s_i2s_rx);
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
            .din = (gpio_num_t)CONFIG_BOARD_ES8389_ASDOUT_GPIO, /* ADC data (dual microphone) */
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    err = i2s_channel_init_std_mode(s_i2s_tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode(TX) failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
        return err;
    }
    err = i2s_channel_init_std_mode(s_i2s_rx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode(RX) failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_i2s_rx);
        s_i2s_rx = NULL;
        i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
        return err;
    }
    /* Enable now so BCLK/WS/MCLK are already running when the codec PLL starts. */
    err = i2s_channel_enable(s_i2s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_i2s_rx);
        s_i2s_rx = NULL;
        i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
        return err;
    }
    /* RX stays disabled until board_es8389_voice_open(): since and the codec
     * has both directions on one clock, capture only starts on demand. */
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
        /* ES8389 runs from its own PLL fed by SCLK: I2S slave, no external MCLK. */
        .sys_cfg = {
            .is_master = false,
            .no_mclk = true,
        },
        .adc_cfg = {
            .digital_mic = false,
            .label = NULL,
        },
        .dac_cfg = {
            .ref_enable = true, /* internal DAC reference signal */
            .ref_dac_ch = -1,
            .real_adc_data_ch = -1,
            .headphone = AUDIO_HW_HEADPHONE_AUTO,
        },
        /* The amplifier pin is driven by this file (board_es8389_pa_set()), the
         * codec driver leaves it alone. */
        .pa_cfg = {
            .pa_pin = -1,
            .pa_active_low = false,
            .hw_gain = {
                .pa_voltage = 5.0,
                .codec_dac_voltage = 3.3,
            },
        },
    };
    s_codec_if = es8389_codec_new(&codec_cfg);
    if (s_codec_if == NULL) {
        ESP_LOGE(TAG, "ES8389 codec creation failed");
        goto fail;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = ES8389_I2S_PORT,
        .tx_handle = s_i2s_tx,
        .rx_handle = s_i2s_rx,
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
    esp_codec_dev_cfg_t dev_in_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = s_codec_if,
        .data_if = s_data_if,
    };
    s_codec_dev_in = esp_codec_dev_new(&dev_in_cfg);
    if (s_codec_dev_in == NULL) {
        ESP_LOGE(TAG, "codec input device creation failed");
        goto fail;
    }

    /* Volume curve 0 = mute, 1..100 = -30 .. 0 dB (see board_es8389_volume_db()):
     * the codec register then follows the same curve as the Bluetooth software
     * gain, instead of the 50 dB default that silences the lower slider half. */
    static esp_codec_dev_vol_map_t vol_map[2] = {
        {.vol = 0, .db_value = -ES8389_VOLUME_RANGE_DB},
        {.vol = 100, .db_value = 0.0f},
    };
    esp_codec_dev_vol_curve_t curve = {.vol_map = vol_map, .count = 2};
    esp_codec_dev_set_vol_curve(s_codec_dev, &curve);

    /* The amplifier pin is set up last, once the codec (I2C, I2S, codec
     * power-up, volume curve) is quiet: the TC8002D stays shut down through
     * the whole bring-up, so nothing is amplified before the first sound. */
    pa_init();
    s_ready = true;
    ESP_LOGI(TAG, "ES8389 ready: I2C%d SDA=%d SCL=%d, I2S MCLK=%d SCLK=%d LRCK=%d DSDIN=%d, PA=GPIO%d (%s, off)",
             CONFIG_BOARD_ES8389_I2C_PORT, CONFIG_BOARD_ES8389_I2C_SDA_GPIO, CONFIG_BOARD_ES8389_I2C_SCL_GPIO,
             CONFIG_BOARD_ES8389_MCLK_GPIO, CONFIG_BOARD_ES8389_SCLK_GPIO, CONFIG_BOARD_ES8389_LRCK_GPIO,
             CONFIG_BOARD_ES8389_DSDIN_GPIO, CONFIG_BOARD_ES8389_PA_SHUTDOWN_GPIO,
             CONFIG_BOARD_ES8389_PA_SHUTDOWN_LEVEL ? "high = on" : "low = on");
    return ESP_OK;

fail:
    if (s_codec_dev_in != NULL) {
        esp_codec_dev_delete(s_codec_dev_in);
        s_codec_dev_in = NULL;
    }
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
    if (s_i2s_rx != NULL) {
        i2s_channel_disable(s_i2s_rx);
        i2s_del_channel(s_i2s_rx);
        s_i2s_rx = NULL;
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

i2c_master_bus_handle_t board_es8389_i2c_bus(void)
{
    return s_i2c_bus;
}

static void hw_close(void)
{
    if (s_voice_in_open) {
        esp_codec_dev_close(s_codec_dev_in);
        s_voice_in_open = false;
    }
    esp_codec_dev_close(s_codec_dev);
    board_es8389_pa_set(false); /* amplifier off again */
    s_owner = OWNER_NONE;
}

/* Configures the codec for 16-bit stereo at `sample_rate` and enables the
 * amplifier if it is not muted. No owner bookkeeping: the callers (the music
 * stream and the idle / touch session) do that. */
static esp_err_t hw_open(uint32_t sample_rate, uint8_t volume)
{
    if (s_owner != OWNER_NONE) {
        hw_close();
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
    esp_codec_dev_set_out_vol(s_codec_dev, volume);
    s_sample_rate = sample_rate;
    /* The I2S channel keeps feeding zeros (auto_clear), so the DAC output rests
     * at silence while the amplifier wakes up. */
    vTaskDelay(pdMS_TO_TICKS(ES8389_PA_SETTLE_MS));
    if (s_amp_enabled) {
        board_es8389_pa_set(true); /* amplifier enabled while the DAC plays */
    }
    ESP_LOGI(TAG, "DAC opened: %u Hz, 16 bit stereo, volume %u%%, TC8002D %s", (unsigned)sample_rate,
             (unsigned)volume, s_amp_enabled ? "on" : "muted");
    return ESP_OK;
}

esp_err_t board_es8389_open(uint32_t sample_rate)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_voice_in_open || s_owner == OWNER_VOICE) {
        return ESP_ERR_INVALID_STATE; /* voice capture / reply owns the codec (16 kHz) */
    }
    if (s_owner == OWNER_MUSIC && s_sample_rate == sample_rate) {
        esp_codec_dev_set_out_vol(s_codec_dev, s_volume);
        return ESP_OK;
    }
    /* A pending touch sound session gives the DAC back to the stream. */
    esp_err_t err = hw_open(sample_rate, s_volume);
    if (err != ESP_OK) {
        s_owner = OWNER_NONE;
        return err;
    }
    s_owner = OWNER_MUSIC;
    return ESP_OK;
}

bool board_es8389_is_open(void)
{
    return s_owner != OWNER_NONE;
}

esp_err_t board_es8389_close(void)
{
    if (!s_ready || s_owner != OWNER_MUSIC) {
        return ESP_OK;
    }
    hw_close();
    if (s_amp_enabled) {
        /* Keep the DAC running at silence so the amplifier keeps a defined
         * input instead of floating. */
        (void)board_es8389_touch_open(ES8389_IDLE_RATE, s_touch_volume);
    }
    return ESP_OK;
}

esp_err_t board_es8389_write(const void *pcm, size_t len)
{
    if (!s_ready || s_owner == OWNER_NONE || pcm == NULL || len == 0) {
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
    /* While the touch session holds the DAC the register carries the touch
     * volume: the music volume is applied again on the next board_es8389_open(). */
    if (s_ready && s_owner == OWNER_MUSIC) {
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



/* ---------------- amplifier enable (静音) ---------------- */

bool board_es8389_amp_enabled(void)
{
    return s_amp_enabled;
}

void board_es8389_set_amp_enabled(bool enabled)
{
    if (s_amp_enabled == enabled) {
        return;
    }
    s_amp_enabled = enabled;
    if (!s_ready) {
        return;
    }
    if (!enabled) {
        board_es8389_pa_set(false); /* SHUTDOWN high: hardware mute */
        if (s_owner == OWNER_TOUCH) {
            hw_close(); /* nothing to keep running for the idle session */
        }
        return;
    }
    if (s_owner == OWNER_NONE) {
        /* Keep the DAC running at silence so the amplifier has a defined input. */
        (void)board_es8389_touch_open(ES8389_IDLE_RATE, s_touch_volume);
    } else {
        vTaskDelay(pdMS_TO_TICKS(ES8389_PA_SETTLE_MS));
        board_es8389_pa_set(true);
    }
}

/* ---------------- idle / touch sound session ---------------- */

esp_err_t board_es8389_touch_open(uint32_t sample_rate, uint8_t volume_percent)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (volume_percent > 100) {
        volume_percent = 100;
    }
    s_touch_volume = volume_percent;
    if (s_owner == OWNER_MUSIC || s_owner == OWNER_VOICE || s_voice_in_open) {
        return ESP_ERR_INVALID_STATE; /* the stream / voice owns the codec: no touch sound */
    }
    if (s_owner == OWNER_TOUCH && s_sample_rate == sample_rate) {
        esp_codec_dev_set_out_vol(s_codec_dev, s_touch_volume);
        return ESP_OK;
    }
    esp_err_t err = hw_open(sample_rate, s_touch_volume);
    if (err != ESP_OK) {
        return err;
    }
    s_owner = OWNER_TOUCH;
    return ESP_OK;
}

esp_err_t board_es8389_touch_write(const void *pcm, size_t len)
{
    if (s_owner != OWNER_TOUCH) {
        return ESP_ERR_INVALID_STATE;
    }
    return board_es8389_write(pcm, len);
}

void board_es8389_touch_close(void)
{
    if (s_ready && s_owner == OWNER_TOUCH) {
        hw_close(); /* codec and amplifier off */
    }
}

bool board_es8389_touch_is_open(void)
{
    return s_owner == OWNER_TOUCH;
}

/* ---------------- microphone (ADC) path, Phase 4 voice ---------------- */

float board_es8389_mic_gain(void)
{
    return s_mic_gain_db;
}

esp_err_t board_es8389_set_mic_gain(float db)
{
    if (db < 0.0f) {
        db = 0.0f;
    }
    if (db > 36.0f) {
        db = 36.0f;
    }
    s_mic_gain_db = db;
    if (s_voice_in_open && s_codec_dev_in != NULL) {
        esp_codec_dev_set_in_gain(s_codec_dev_in, db);
    }
    return ESP_OK;
}

/* ADC + I2S RX at `sample_rate` (16 kHz for ESP-SR). The DAC is left closed:
 * the voice pipeline listens, then plays the reply through board_es8389_play_open(). */
esp_err_t board_es8389_voice_open(uint32_t sample_rate)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_owner != OWNER_NONE || s_voice_in_open) {
        hw_close();
    }
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,          /* L = mic 1, R = mic 2 */
        .channel_mask = 0x03,
        .sample_rate = sample_rate,
        .mclk_multiple = 256,
    };
    int ret = esp_codec_dev_open(s_codec_dev_in, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_open(IN, %u Hz) failed: %d", (unsigned)sample_rate, ret);
        return ESP_FAIL;
    }
    esp_codec_dev_set_in_gain(s_codec_dev_in, s_mic_gain_db);
    s_voice_in_open = true;
    s_sample_rate = sample_rate;
    /* Keep the DAC path quiet but powered so the amplifier input is defined. */
    if (s_amp_enabled) {
        vTaskDelay(pdMS_TO_TICKS(ES8389_PA_SETTLE_MS));
        board_es8389_pa_set(true);
    }
    ESP_LOGI(TAG, "ADC opened: %u Hz, 16 bit stereo (L/R microphones), PGA %d dB", (unsigned)sample_rate,
             (int)s_mic_gain_db);
    return ESP_OK;
}

esp_err_t board_es8389_voice_read(void *pcm, size_t len, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (!s_voice_in_open || s_codec_dev_in == NULL || pcm == NULL || len == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    int ret = esp_codec_dev_read(s_codec_dev_in, pcm, (int)len);
    if (ret == ESP_CODEC_DEV_OK) {
        if (out_len != NULL) {
            *out_len = len;
        }
        return ESP_OK;
    }
    return (ret == ESP_CODEC_DEV_TIMEOUT) ? ESP_ERR_TIMEOUT : ESP_FAIL;
}

void board_es8389_voice_close(void)
{
    if (s_voice_in_open) {
        esp_codec_dev_close(s_codec_dev_in);
        s_voice_in_open = false;
    }
    if (s_owner == OWNER_VOICE) {
        hw_close(); /* DAC off, amplifier off */
    }
}

bool board_es8389_voice_is_open(void)
{
    return s_voice_in_open;
}

/* DAC for the Voice reply (TTS): 16 kHz mono/stereo PCM from audio_manager. */
esp_err_t board_es8389_play_open(uint32_t sample_rate)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_voice_in_open) {
        esp_codec_dev_close(s_codec_dev_in);
        s_voice_in_open = false;
    }
    if (s_owner == OWNER_VOICE && s_sample_rate == sample_rate) {
        return ESP_OK;
    }
    esp_err_t err = hw_open(sample_rate, s_volume);
    if (err != ESP_OK) {
        s_owner = OWNER_NONE;
        return err;
    }
    s_owner = OWNER_VOICE;
    return ESP_OK;
}