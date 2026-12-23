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
 * "present", dirty contacts, ...) is retried at this interval, a limited number
 * of times. Endless power cycling of the socket is what upset the 3.3 V rail
 * (the ESP-Hosted SDIO link to the Wi-Fi co-processor died with it) and the
 * card itself: after SD_CARD_MAX_ATTEMPTS the socket stays unpowered until the
 * card is removed, and the next insertion starts a fresh try. */
#define SD_CARD_RETRY_MS 15000
#define SD_CARD_MAX_ATTEMPTS 3
#define SD_CARD_PWR_SETTLE_MS 250 /* supply on -> card ready for CMD0 */
#define SD_CARD_PWR_OFF_MS 120    /* supply off -> card fully discharged */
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
static uint32_t s_fail_count;
static int s_pwr_level = CONFIG_SD_CARD_PWR_EN_LEVEL; /* level of "power on" */
static bool s_bus_owned; /* this component initialized the SPI bus */
static bool s_gave_up;   /* too many failed attempts for this insertion */

static void power_set(bool on)
{
#if CONFIG_SD_CARD_PWR_EN_GPIO >= 0
    gpio_set_level((gpio_num_t)CONFIG_SD_CARD_PWR_EN_GPIO, on ? s_pwr_level : !s_pwr_level);
#else
    (void)on;
#endif
}

/* With the socket unpowered every card input that is driven high feeds the card
 * through its ESD diodes (the SPI clock, MOSI and chip select idle high). That
 * half-powered state is what leaves a card unreadable afterwards, so all card
 * lines are held low as long as the supply is off. `park == false` releases
 * them again for the SPI bus and the unused DAT1 / DAT2. */
static void pins_park(bool park)
{
    const int lines[] = {
        CONFIG_SD_CARD_MOSI_GPIO, CONFIG_SD_CARD_MISO_GPIO, CONFIG_SD_CARD_SCLK_GPIO, CONFIG_SD_CARD_CS_GPIO,
        CONFIG_SD_CARD_DAT1_GPIO, CONFIG_SD_CARD_DAT2_GPIO,
    };
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        if (lines[i] < 0) {
            continue;
        }
        gpio_reset_pin((gpio_num_t)lines[i]);
        if (park) {
            gpio_set_level((gpio_num_t)lines[i], 0);
            gpio_set_direction((gpio_num_t)lines[i], GPIO_MODE_OUTPUT);
        } else {
            gpio_set_direction((gpio_num_t)lines[i], GPIO_MODE_INPUT);
        }
    }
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
    pins_park(true); /* card lines low while the socket is unpowered */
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
        /* A previous attempt left the bus up: drop it so that the pins are
         * configured again (they were parked low while the card was unpowered). */
        spi_bus_free(host.slot);
        err = spi_bus_initialize(host.slot, &bus_cfg, SDSPI_DEFAULT_DMA);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return err;
    }
    s_bus_owned = true;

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

/* Switches the socket supply off in the safe order: bus released and its lines
 * low first, then the rail down. */
static void power_off_clean(void)
{
    pins_park(true);
    vTaskDelay(pdMS_TO_TICKS(5));
    power_set(false);
    vTaskDelay(pdMS_TO_TICKS(SD_CARD_PWR_OFF_MS)); /* card discharges before any retry */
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
        /* Nothing in the slot: forget the previous failures, the next insertion
         * starts fresh. */
        s_fail_count = 0;
        s_gave_up = false;
        return ESP_ERR_NOT_FOUND;
    }
    if (s_gave_up) {
        return ESP_ERR_NOT_FOUND; /* used up its attempts: wait for a re-insertion */
    }
    TickType_t now = xTaskGetTickCount();
    if (s_fail_count > 0 && now < s_next_try) {
        return ESP_ERR_TIMEOUT; /* still waiting for the next probe */
    }

    /* The socket switch is low-active on this board (measured: GPIO46 low = card
     * powered), hence CONFIG_SD_CARD_PWR_EN_LEVEL = 0. No polarity probing: every
     * probe is a power cycle of the card, and a card that is cut off mid-way is
     * what became unreadable. */
    pins_park(false);
    power_set(true);
    vTaskDelay(pdMS_TO_TICKS(SD_CARD_PWR_SETTLE_MS)); /* supply + card power-on reset */

    esp_err_t err = mount_once();
    if (err == ESP_OK) {
        s_fail_count = 0;
        s_gave_up = false;
        s_mounted = true;
        ESP_LOGI(TAG, "SD card mounted at %s: %s %u MB (%u MB free), SPI%d CS=GPIO%d MOSI=GPIO%d MISO=GPIO%d "
                      "SCLK=GPIO%d, %d kHz",
                 SD_CARD_MOUNT_POINT, s_card->cid.name, (unsigned)(s_card->csd.capacity / (1024 * 1024 / 512)),
                 (SD_CARD_SPI_HOST == SPI2_HOST ? 2 : 3), CONFIG_SD_CARD_CS_GPIO, CONFIG_SD_CARD_MOSI_GPIO,
                 CONFIG_SD_CARD_MISO_GPIO, CONFIG_SD_CARD_SCLK_GPIO, CONFIG_SD_CARD_MAX_FREQ_KHZ);
        return ESP_OK;
    }
    power_off_clean();

    s_fail_count++;
    if (s_fail_count >= SD_CARD_MAX_ATTEMPTS) {
        s_gave_up = true;
        if (err == ESP_FAIL) {
            /* The card answered all SD commands (OCR, CID, CSD, block reads), so
             * the failure is the filesystem, not the hardware. */
            ESP_LOGW(TAG, "SD card readable at the SD level but no FAT filesystem on it (mount failed %u times): "
                          "format the card as FAT32 on a PC and insert it again (exFAT is not supported)",
                     (unsigned)s_fail_count);
        } else {
            ESP_LOGW(TAG, "SD card not responding (%s) after %u attempts: socket stays off until the card is "
                          "removed and inserted again (or 弹出SD卡 / 文件夹 is used)",
                     esp_err_to_name(err), (unsigned)s_fail_count);
            ESP_LOGW(TAG, "if the driver log above ends in 'sdmmc_init_sd_ssr ... 0x107' the card identifies "
                          "itself (OCR/CID/CSD) but cannot return its status register: the card is damaged, "
                          "try another one");
            ESP_LOGW(TAG, "otherwise check the wiring: SD CMD -> GPIO%d (MOSI), SD DAT0 -> GPIO%d (MISO), "
                          "SD CLK -> GPIO%d, SD DAT3 -> GPIO%d (CS), CD -> GPIO%d, power enable -> GPIO%d",
                     CONFIG_SD_CARD_MOSI_GPIO, CONFIG_SD_CARD_MISO_GPIO, CONFIG_SD_CARD_SCLK_GPIO,
                     CONFIG_SD_CARD_CS_GPIO, CONFIG_SD_CARD_CD_GPIO, CONFIG_SD_CARD_PWR_EN_GPIO);
        }
    } else {
        s_next_try = xTaskGetTickCount() + pdMS_TO_TICKS(SD_CARD_RETRY_MS);
        ESP_LOGW(TAG, "SD card not responding (%s), card detect present; trying again in %d s (attempt %u of %u)",
                 esp_err_to_name(err), SD_CARD_RETRY_MS / 1000, (unsigned)s_fail_count,
                 (unsigned)SD_CARD_MAX_ATTEMPTS);
    }
    return err;
}

void sd_card_retry_reset(void)
{
    s_fail_count = 0;
    s_gave_up = false;
    s_next_try = 0;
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
    power_off_clean(); /* lines low, then the supply off: no half-powered card */
    sd_card_retry_reset();
    ESP_LOGI(TAG, "SD card unmounted (socket power off)");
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
