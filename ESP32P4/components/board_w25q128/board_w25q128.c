#include <inttypes.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_flash.h"
#include "esp_flash_spi_init.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "board_w25q128.h"

static const char *TAG = "board_w25q128";

#define W25Q128_SPI_HOST        SPI2_HOST
#define W25Q128_SPI_DMA_CHAN    SPI_DMA_CH_AUTO
#define W25Q128_MAX_TRANSFER_SZ 4096
#define W25Q128_JEDEC_ID        0xEF4018u /* Winbond W25Q128, 16 MB */
#define W25Q64_JEDEC_ID         0xEF4017u /* Winbond W25Q64, 8 MB (previous board revision) */
#define W25Q128_SIZE            (16u * 1024u * 1024u)
#define W25Q128_MFG_WINBOND     0xEFu
#define W25Q128_MFG_GIGADEVICE  0xC8u
#define W25Q128_MFG_MACRONIX    0xC2u /* MX25L128xxx / compatible clones */
#define W25Q128_TIMEOUT_RETRIES 3

static esp_flash_t *s_flash;
static uint32_t s_size;
static bool s_ready;
static int s_freq_mhz;

/* The chip is identified by its JEDEC ID; the W25Q64 of the previous board
 * revision keeps working with the same driver (the font volume then simply
 * has 8 MB instead of 16 MB). */
static const char *chip_name(uint32_t id)
{
    switch (id) {
    case W25Q128_JEDEC_ID:
        return "W25Q128";
    case W25Q64_JEDEC_ID:
        return "W25Q64";
    default:
        return "SPI flash";
    }
}

static void hold_wp_hold_high(void)
{
    const int pins[2] = {CONFIG_BOARD_W25Q128_WP_GPIO, CONFIG_BOARD_W25Q128_HOLD_GPIO};
    for (int i = 0; i < 2; i++) {
        if (pins[i] < 0) {
            continue;
        }
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << pins[i],
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t err = gpio_config(&io);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "configure GPIO%d failed: %s", pins[i], esp_err_to_name(err));
            continue;
        }
        gpio_set_level((gpio_num_t)pins[i], 1);
    }
}

static const spi_bus_config_t *bus_config(void)
{
    static const spi_bus_config_t cfg = {
        .mosi_io_num = CONFIG_BOARD_W25Q128_MOSI_GPIO,
        .miso_io_num = CONFIG_BOARD_W25Q128_MISO_GPIO,
        .sclk_io_num = CONFIG_BOARD_W25Q128_CLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = W25Q128_MAX_TRANSFER_SZ,
    };
    return &cfg;
}

static void release_chip(esp_flash_t *chip)
{
    if (chip != NULL) {
        spi_bus_remove_flash_device(chip);
    }
    spi_bus_free(W25Q128_SPI_HOST);
}

/* Tries to bring up the flash with a specific clock and read mode. Every failed
 * attempt cleanly releases the SPI bus so the next mode can be tried. */
static esp_err_t try_flash_mode(int freq_mhz, esp_flash_io_mode_t io_mode, const char *label)
{
    esp_err_t err = spi_bus_initialize(W25Q128_SPI_HOST, bus_config(), W25Q128_SPI_DMA_CHAN);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_flash_t *chip = NULL;
    const esp_flash_spi_device_config_t dev_cfg = {
        .host_id = W25Q128_SPI_HOST,
        .cs_io_num = CONFIG_BOARD_W25Q128_CS_GPIO,
        .io_mode = io_mode,
        .input_delay_ns = 0,
        .cs_id = 0,
        .freq_mhz = freq_mhz,
        .clock_source = SPI_CLK_SRC_DEFAULT,
    };
    err = spi_bus_add_flash_device(&chip, &dev_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_flash_device failed: %s", esp_err_to_name(err));
        spi_bus_free(W25Q128_SPI_HOST);
        return err;
    }

    for (int attempt = 1; attempt <= W25Q128_TIMEOUT_RETRIES; attempt++) {
        err = esp_flash_init(chip);
        if (err == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, "W25Q128 init (%s, %d MHz) attempt %d/%d failed: %s", label, freq_mhz, attempt,
                 W25Q128_TIMEOUT_RETRIES, esp_err_to_name(err));
        release_chip(chip);
        chip = NULL;
        if (attempt < W25Q128_TIMEOUT_RETRIES) {
            vTaskDelay(pdMS_TO_TICKS(5));
            if (spi_bus_initialize(W25Q128_SPI_HOST, bus_config(), W25Q128_SPI_DMA_CHAN) != ESP_OK) {
                return err;
            }
            if (spi_bus_add_flash_device(&chip, &dev_cfg) != ESP_OK) {
                spi_bus_free(W25Q128_SPI_HOST);
                return err;
            }
        }
    }
    if (err != ESP_OK) {
        return err;
    }

    uint32_t id = 0;
    if (esp_flash_read_id(chip, &id) != ESP_OK || id == 0 || id == 0xFFFFFFu) {
        ESP_LOGE(TAG, "W25Q128 JEDEC ID read failed at %d MHz (%s) id=0x%06" PRIX32, freq_mhz, label, (uint32_t)id);
        release_chip(chip);
        return ESP_ERR_FLASH_NO_RESPONSE;
    }
    uint32_t size = 0;
    if (esp_flash_get_size(chip, &size) != ESP_OK || size == 0) {
        ESP_LOGE(TAG, "failed to read W25Q128 size");
        release_chip(chip);
        return ESP_FAIL;
    }

    s_flash = chip;
    s_size = size;
    s_freq_mhz = freq_mhz;
    ESP_LOGI(TAG, "%s detected: JEDEC id=0x%06" PRIX32 " size=%" PRIu32 " KB (%s, %d MHz)", chip_name(id),
             (uint32_t)id, size / 1024, label, freq_mhz);
    return ESP_OK;
}

/* Reads the idle levels of the flash pins as inputs with pull-ups. With /CS
 * high the flash must keep MISO high-impedance, so every line should read 1;
 * a line that reads 0 is shorted or clamped (for example by an unpowered chip). */
static void log_pin_levels(void)
{
    const int pins[4] = {CONFIG_BOARD_W25Q128_CS_GPIO, CONFIG_BOARD_W25Q128_CLK_GPIO, CONFIG_BOARD_W25Q128_MOSI_GPIO,
                         CONFIG_BOARD_W25Q128_MISO_GPIO};
    int levels[4] = {-1, -1, -1, -1};
    for (int i = 0; i < 4; i++) {
        if (pins[i] < 0) {
            continue;
        }
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << pins[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        if (gpio_config(&io) == ESP_OK) {
            levels[i] = gpio_get_level((gpio_num_t)pins[i]);
        }
    }
    ESP_LOGE(TAG, "pin levels (input + pull-up): /CS=%d CLK=%d MOSI=%d MISO=%d", levels[0], levels[1], levels[2],
             levels[3]);
    for (int i = 0; i < 4; i++) {
        if (pins[i] >= 0) {
            gpio_reset_pin((gpio_num_t)pins[i]);
        }
    }
}

/* Raw single-SPI probe used only for diagnostics when esp_flash could not talk
 * to the chip: reads the JEDEC ID (0x9F) and the status register (0x05). A
 * pull-up on MISO tells a floating line (0xFF) from a line stuck low (0x00). */
static void log_raw_jedec_probe(void)
{
    log_pin_levels();

    if (CONFIG_BOARD_W25Q128_CLK_GPIO < 0 || CONFIG_BOARD_W25Q128_MOSI_GPIO < 0 ||
        CONFIG_BOARD_W25Q128_MISO_GPIO < 0 || CONFIG_BOARD_W25Q128_CS_GPIO < 0) {
        return;
    }
    if (spi_bus_initialize(W25Q128_SPI_HOST, bus_config(), W25Q128_SPI_DMA_CHAN) != ESP_OK) {
        return;
    }
    gpio_set_pull_mode((gpio_num_t)CONFIG_BOARD_W25Q128_MISO_GPIO, GPIO_PULLUP_ONLY);

    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = 1000000,
        .mode = 0,
        .spics_io_num = CONFIG_BOARD_W25Q128_CS_GPIO,
        .queue_size = 1,
    };
    spi_device_handle_t dev = NULL;
    if (spi_bus_add_device(W25Q128_SPI_HOST, &dev_cfg, &dev) == ESP_OK) {
        uint8_t tx_id[4] = {0x9F, 0xFF, 0xFF, 0xFF};
        uint8_t rx_id[4] = {0, 0, 0, 0};
        spi_transaction_t t_id = {.length = 32, .tx_buffer = tx_id, .rx_buffer = rx_id};
        spi_device_transmit(dev, &t_id);

        uint8_t tx_rdsr[2] = {0x05, 0xFF};
        uint8_t rx_rdsr[2] = {0, 0};
        spi_transaction_t t_rdsr = {.length = 16, .tx_buffer = tx_rdsr, .rx_buffer = rx_rdsr};
        spi_device_transmit(dev, &t_rdsr);

        ESP_LOGE(TAG,
                 "raw SPI probe @1 MHz: JEDEC ID %02X %02X %02X, status %02X (%s) - check W25Q128 VCC/GND and the "
                 "/CS=GPIO%d CLK=GPIO%d MOSI=GPIO%d MISO=GPIO%d /WP=GPIO%d /HOLD=GPIO%d wiring",
                 rx_id[1], rx_id[2], rx_id[3], rx_rdsr[1],
                 (rx_id[1] == 0xFF && rx_id[2] == 0xFF && rx_id[3] == 0xFF) ? "MISO floating high, chip not driving the bus"
                                                                              : "no valid JEDEC ID",
                 CONFIG_BOARD_W25Q128_CS_GPIO, CONFIG_BOARD_W25Q128_CLK_GPIO, CONFIG_BOARD_W25Q128_MOSI_GPIO,
                 CONFIG_BOARD_W25Q128_MISO_GPIO, CONFIG_BOARD_W25Q128_WP_GPIO, CONFIG_BOARD_W25Q128_HOLD_GPIO);
        spi_bus_remove_device(dev);
    }
    spi_bus_free(W25Q128_SPI_HOST);
}

esp_err_t board_w25q128_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }
    if (CONFIG_BOARD_W25Q128_CS_GPIO < 0 || CONFIG_BOARD_W25Q128_CLK_GPIO < 0 ||
        CONFIG_BOARD_W25Q128_MOSI_GPIO < 0 || CONFIG_BOARD_W25Q128_MISO_GPIO < 0) {
        ESP_LOGE(TAG, "W25Q128 pins are not configured");
        return ESP_ERR_INVALID_STATE;
    }

    hold_wp_hold_high();

    /* 1) nominal configuration from Kconfig */
    esp_err_t err = try_flash_mode(CONFIG_BOARD_W25Q128_SPI_FREQ_MHZ,
                                   CONFIG_BOARD_W25Q128_FAST_READ ? SPI_FLASH_FASTRD : SPI_FLASH_SLOWRD,
                                   CONFIG_BOARD_W25Q128_FAST_READ ? "fast read" : "slow read");
    /* 2) slower single-line fallback for noisy wiring (keep >= 5 MHz: slower
     * clocks need dividers the GPSPI flash host does not support) */
    if (err != ESP_OK && CONFIG_BOARD_W25Q128_SPI_FREQ_MHZ > 5) {
        ESP_LOGW(TAG, "retrying W25Q128 at 5 MHz slow read");
        err = try_flash_mode(5, SPI_FLASH_SLOWRD, "fallback slow read");
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "W25Q128 initialization failed: %s", esp_err_to_name(err));
        log_raw_jedec_probe();
        return err;
    }

    uint32_t id = 0;
    esp_flash_read_id(s_flash, &id);
    uint32_t mfg = (id >> 16) & 0xFFu;
    if (mfg != W25Q128_MFG_WINBOND && mfg != W25Q128_MFG_GIGADEVICE && mfg != W25Q128_MFG_MACRONIX) {
        ESP_LOGW(TAG, "unexpected flash manufacturer 0x%02" PRIX32 " (JEDEC id 0x%06" PRIX32 ")", mfg, id);
    }
    if (s_size < W25Q128_SIZE) {
        ESP_LOGW(TAG, "flash size %" PRIu32 " KB is smaller than the 16 MB of a W25Q128 (%s, JEDEC id 0x%06" PRIX32 ")",
                 s_size / 1024, chip_name(id), (uint32_t)id);
    }

    bool write_protected = false;
    if (esp_flash_get_chip_write_protect(s_flash, &write_protected) == ESP_OK && write_protected) {
        ESP_LOGW(TAG, "W25Q128 is write protected, clearing protection");
        esp_flash_set_chip_write_protect(s_flash, false);
    }

    s_ready = true;
    ESP_LOGI(TAG,
             "%s ready: id=0x%06" PRIX32 " size=%" PRIu32 " KB, SPI2 %d MHz (CS=%d CLK=%d MOSI=%d MISO=%d WP=%d "
             "HOLD=%d held high)",
             chip_name(id), (uint32_t)id, s_size / 1024, s_freq_mhz, CONFIG_BOARD_W25Q128_CS_GPIO,
             CONFIG_BOARD_W25Q128_CLK_GPIO, CONFIG_BOARD_W25Q128_MOSI_GPIO, CONFIG_BOARD_W25Q128_MISO_GPIO,
             CONFIG_BOARD_W25Q128_WP_GPIO, CONFIG_BOARD_W25Q128_HOLD_GPIO);
    return ESP_OK;
}

bool board_w25q128_is_ready(void)
{
    return s_ready && s_flash != NULL;
}

esp_flash_t *board_w25q128_flash(void)
{
    return s_flash;
}

uint32_t board_w25q128_size(void)
{
    return s_size;
}
