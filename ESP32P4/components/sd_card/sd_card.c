/* SD card of the ESP32-P4 panel, see sd_card.h.
 *
 * SPI mode, not SDMMC: the P4 SDMMC host controller divides one clock for both
 * of its slots, and slot 1 carries the ESP-Hosted SDIO link to the
 * ESP32-PICO-D4 co-processor (Wi-Fi + Bluetooth). Re-clocking slot 0 for the
 * card (400 kHz during identification) breaks that link, so the card is driven
 * over SPI3 instead - on the same wires: SD CMD (DI) = MOSI, SD DAT0 (DO) =
 * MISO, SD CLK = SCLK, SD DAT3 = CS. */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_vfs_fat.h"
#include "esp_log.h"
#include "sd_card.h"

static const char *TAG = "sd_card";

/* A card that does not answer (no card in the socket while card detect says
 * "present", dirty contacts, ...) is retried at this interval. The SD driver
 * logs an error block per attempt, so those tags are muted while re-probing. */
#define SD_CARD_RETRY_MS 5000
#define SD_CARD_BUS_MAX_TRANSFER 4096

#if CONFIG_SD_CARD_SPI_BUS_2
#define SD_CARD_SPI_HOST SPI2_HOST
#else
#define SD_CARD_SPI_HOST SPI3_HOST
#endif

static bool s_inited;
static bool s_mounted;
static sdmmc_card_t *s_card;
static TickType_t s_next_try;
static bool s_quiet;
static uint32_t s_fail_count;
static int s_pwr_level = CONFIG_SD_CARD_PWR_EN_LEVEL; /* level of "power on" */
static bool s_bus_owned; /* this component initialized the SPI bus */
static bool s_pwr_flipped;

static void power_set(bool on)
{
#if CONFIG_SD_CARD_PWR_EN_GPIO >= 0
    gpio_set_level((gpio_num_t)CONFIG_SD_CARD_PWR_EN_GPIO, on ? s_pwr_level : !s_pwr_level);
#else
    (void)on;
#endif
}

static void driver_logs(bool quiet)
{
    static const char *tags[] = {"sdmmc_sd", "sdmmc_common", "sdmmc_io", "sdmmc_periph", "vfs_fat_sdmmc",
                                 "SD_HOST", "sdspi_host", "sdspi_transaction", "sdspi_crc"};
    if (quiet == s_quiet) {
        return;
    }
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
        esp_log_level_set(tags[i], quiet ? ESP_LOG_NONE : ESP_LOG_ERROR);
    }
    s_quiet = quiet;
}

esp_err_t sd_card_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
#if CONFIG_SD_CARD_PWR_EN_GPIO >= 0
    gpio_config_t pwr = {
        .pin_bit_mask = 1ULL << CONFIG_SD_CARD_PWR_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&pwr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "power enable GPIO%d failed: %s", CONFIG_SD_CARD_PWR_EN_GPIO, esp_err_to_name(err));
        return err;
    }
    power_set(false);
#endif
    /* DAT1 / DAT2 are not used in SPI mode; keep them pulled up as the SD
     * specification asks for the unused data lines. */
#if CONFIG_SD_CARD_DAT1_GPIO >= 0 || CONFIG_SD_CARD_DAT2_GPIO >= 0
    {
        gpio_config_t unused = {
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .mode = GPIO_MODE_INPUT,
            .intr_type = GPIO_INTR_DISABLE,
        };
#if CONFIG_SD_CARD_DAT1_GPIO >= 0
        unused.pin_bit_mask |= 1ULL << CONFIG_SD_CARD_DAT1_GPIO;
#endif
#if CONFIG_SD_CARD_DAT2_GPIO >= 0
        unused.pin_bit_mask |= 1ULL << CONFIG_SD_CARD_DAT2_GPIO;
#endif
        gpio_config(&unused);
    }
#endif
#if CONFIG_SD_CARD_CD_GPIO >= 0
    gpio_config_t cd = {
        .pin_bit_mask = 1ULL << CONFIG_SD_CARD_CD_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&cd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "card detect GPIO%d failed: %s", CONFIG_SD_CARD_CD_GPIO, esp_err_to_name(err));
        return err;
    }
#endif
    s_inited = true;
    return ESP_OK;
}

bool sd_card_is_present(void)
{
#if CONFIG_SD_CARD_CD_GPIO >= 0
    int level = gpio_get_level((gpio_num_t)CONFIG_SD_CARD_CD_GPIO);
#if CONFIG_SD_CARD_CD_ACTIVE_LOW
    return level == 0;
#else
    return level != 0;
#endif
#else
    return true;
#endif
}

bool sd_card_is_mounted(void)
{
    return s_mounted;
}

/* One mount attempt: brings the SPI bus up with our pins and asks the card to
 * identify itself. */
static esp_err_t mount_once(void)
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SD_CARD_SPI_HOST;
    host.max_freq_khz = CONFIG_SD_CARD_MAX_FREQ_KHZ;

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = CONFIG_SD_CARD_MOSI_GPIO,
        .miso_io_num = CONFIG_SD_CARD_MISO_GPIO,
        .sclk_io_num = CONFIG_SD_CARD_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SD_CARD_BUS_MAX_TRANSFER,
    };
    esp_err_t err = spi_bus_initialize(host.slot, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (err == ESP_ERR_INVALID_STATE) {
        s_bus_owned = false; /* bus already up: only one SPI host here */
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return err;
    } else {
        s_bus_owned = true;
    }

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.host_id = (spi_host_device_t)host.slot;
    slot_config.gpio_cs = (gpio_num_t)CONFIG_SD_CARD_CS_GPIO;
    slot_config.gpio_cd = GPIO_NUM_NC; /* card detect is handled by sd_card_is_present() */
    slot_config.gpio_wp = GPIO_NUM_NC;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };
    err = esp_vfs_fat_sdspi_mount(SD_CARD_MOUNT_POINT, &host, &slot_config, &mount_cfg, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        if (s_bus_owned) {
            spi_bus_free(host.slot);
        }
    }
    return err;
}

esp_err_t sd_card_mount(void)
{
    if (s_mounted) {
        return ESP_OK;
    }
    if (sd_card_init() != ESP_OK) {
        return ESP_FAIL;
    }
    if (!sd_card_is_present()) {
        return ESP_ERR_NOT_FOUND;
    }
    TickType_t now = xTaskGetTickCount();
    if (s_fail_count > 0 && now < s_next_try) {
        return ESP_ERR_TIMEOUT; /* still waiting for the next probe */
    }

    /* The power switch of the socket may be high- or low-active: probe with the
     * configured polarity and, when the card stays silent, with the inverted
     * one; the polarity that works is kept for the following mounts. */
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        int level = s_pwr_level;
        power_set(true);
        vTaskDelay(pdMS_TO_TICKS(50)); /* power rail + card settle */

        err = mount_once();
        if (err == ESP_OK) {
            if (level != CONFIG_SD_CARD_PWR_EN_LEVEL) {
                ESP_LOGW(TAG, "power enable GPIO%d works with %s = on (see CONFIG_SD_CARD_PWR_EN_LEVEL)",
                         CONFIG_SD_CARD_PWR_EN_GPIO, level ? "high" : "low");
            }
            s_fail_count = 0;
            driver_logs(false);
            s_mounted = true;
            ESP_LOGI(TAG, "SD card mounted at %s: %s %u MB (%u MB free), SPI%d CS=GPIO%d MOSI=GPIO%d MISO=GPIO%d "
                          "SCLK=GPIO%d, %d kHz",
                     SD_CARD_MOUNT_POINT, s_card->cid.name, (unsigned)(s_card->csd.capacity / (1024 * 1024 / 512)),
                     (SD_CARD_SPI_HOST == SPI2_HOST ? 2 : 3), CONFIG_SD_CARD_CS_GPIO, CONFIG_SD_CARD_MOSI_GPIO,
                     CONFIG_SD_CARD_MISO_GPIO, CONFIG_SD_CARD_SCLK_GPIO, CONFIG_SD_CARD_MAX_FREQ_KHZ);
            return ESP_OK;
        }
        power_set(false);
        if (!s_pwr_flipped) {
            s_pwr_flipped = true;
            s_pwr_level = !CONFIG_SD_CARD_PWR_EN_LEVEL;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }

    s_fail_count++;
    s_next_try = xTaskGetTickCount() + pdMS_TO_TICKS(SD_CARD_RETRY_MS);
    driver_logs(true);
    if (s_fail_count == 1 || s_fail_count == 3) {
        ESP_LOGW(TAG, "SD card not responding (%s), card detect %s; probing again every %d s", esp_err_to_name(err),
                 sd_card_is_present() ? "present" : "absent", SD_CARD_RETRY_MS / 1000);
    }
    if (s_fail_count == 3) {
        ESP_LOGW(TAG, "check the wiring: SD CMD -> GPIO%d (MOSI), SD DAT0 -> GPIO%d (MISO), SD CLK -> GPIO%d, "
                      "SD DAT3 -> GPIO%d (CS), CD -> GPIO%d, power enable -> GPIO%d",
                 CONFIG_SD_CARD_MOSI_GPIO, CONFIG_SD_CARD_MISO_GPIO, CONFIG_SD_CARD_SCLK_GPIO,
                 CONFIG_SD_CARD_CS_GPIO, CONFIG_SD_CARD_CD_GPIO, CONFIG_SD_CARD_PWR_EN_GPIO);
    }
    return err;
}

void sd_card_unmount(void)
{
    if (!s_mounted) {
        return;
    }
    esp_vfs_fat_sdcard_unmount(SD_CARD_MOUNT_POINT, s_card);
    s_card = NULL;
    s_mounted = false;
    if (s_bus_owned) {
        spi_bus_free(SD_CARD_SPI_HOST);
    }
    power_set(false);
    ESP_LOGI(TAG, "SD card unmounted");
}

uint32_t sd_card_size_mb(void)
{
    if (!s_mounted || s_card == NULL) {
        return 0;
    }
    return (uint32_t)((uint64_t)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024));
}

uint32_t sd_card_free_mb(void)
{
    if (!s_mounted) {
        return 0;
    }
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    if (esp_vfs_fat_info(SD_CARD_MOUNT_POINT, &total, &free_bytes) != ESP_OK) {
        return 0;
    }
    return (uint32_t)(free_bytes / (1024 * 1024));
}
