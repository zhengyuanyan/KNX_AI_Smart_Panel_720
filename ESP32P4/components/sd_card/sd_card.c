/* SD card of the ESP32-P4 panel, see sd_card.h.
 *
 * The card is driven by the SDMMC host peripheral of the P4 (slot 0, 4 bit, the
 * native SDMMC pins of the chip: CLK GPIO43, CMD GPIO44, D0..D3 GPIO39..42)
 * with the standard IDF SD protocol driver (sdmmc_card_init()) and mounted as a
 * FAT filesystem at SD_CARD_MOUNT_POINT.
 *
 * Slot 0 shares the SDMMC host controller with slot 1, which carries the
 * ESP-Hosted SDIO link to the ESP32-PICO-D4 co-processor (Wi-Fi + Bluetooth).
 * The two slots have their own card clock divider, but the host divider, the
 * clock source and the data timeout belong to the controller
 * (sd_host_slot_get_clk_dividers() in components/esp_driver_sdmmc). 4 MHz on
 * slot 1 (CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ) is host_div 2 / card_div 10, so
 * the card also runs at 4 MHz - the same divider pair - and the divider is put
 * back right after the identification, which the driver does at 400 kHz
 * (host_div 10). Keep CONFIG_SD_CARD_MAX_FREQ_KHZ at or below 8 MHz: above
 * that the driver picks yet another divider for the card and re-clocks the
 * SDIO slot with it.
 *
 * Socket power: the SDMMC IO domain (VDD_IO_5, pin 85) is fed by the internal
 * LDO_VO4 and the card's own VDD comes from that rail through the MOSFET that
 * GPIO46 switches (low = powered). LDO_VO4 is acquired once at start-up and
 * stays on, GPIO46 switches the card. While the supply is off every card line
 * is driven low (pins_park()): otherwise the card is fed through its ESD
 * protection diodes and left half-powered, which is what made cards unreadable.
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "ff.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "esp_vfs_fat.h"
#include "sd_card.h"

static const char *TAG = "sd_card";

/* A card that does not answer (no card in the socket while card detect says
 * "present", dirty contacts, ...) is retried at this interval, a limited number
 * of times: endless power cycling of the socket upsets the 3.3 V rail (and with
 * it the SDIO link to the Wi-Fi co-processor) and the card itself. After
 * SD_CARD_MAX_ATTEMPTS the socket stays unpowered until the card is removed,
 * and the next insertion starts a fresh try. */
#define SD_CARD_RETRY_MS        15000
#define SD_CARD_MAX_ATTEMPTS    3
#define SD_CARD_PWR_SETTLE_MS   250 /* supply on -> card ready for CMD0 */
#define SD_CARD_PWR_OFF_MS      120 /* supply off -> card fully discharged */
#define SD_CARD_DATA_CLOCK_KHZ  CONFIG_SD_CARD_MAX_FREQ_KHZ
#define SD_CARD_SECTOR_SIZE     512
#define SD_CARD_DRIVE           "0:" /* FatFs drive of the card */
#define SD_CARD_PDRV            0    /* physical drive registered with FatFs */
#define SD_CARD_FORMAT_WORK     4096 /* FatFs work buffer while formatting */
#define STRINGIFY(x)            #x
#define XSTRINGIFY(x)           STRINGIFY(x)

static bool s_inited;
static bool s_mounted;
static TickType_t s_next_try;
static uint32_t s_fail_count;
static bool s_gave_up;   /* too many failed attempts for this insertion */
static FATFS *s_fs;      /* FatFs work area, owned by the VFS registration */
static sdmmc_card_t *s_card;
static bool s_slot_up;   /* SDMMC slot 0 added to the shared host controller */
#if CONFIG_SD_CARD_PWR_EN_GPIO >= 0
static const int s_pwr_level = CONFIG_SD_CARD_PWR_EN_LEVEL; /* level of "power on" */
#endif

/* ---------------- socket power ---------------- */

static esp_ldo_channel_handle_t s_ldo; /* LDO_VO4: VDD_IO_5 + card VDD rail */

static void ldo_init(void)
{
#if CONFIG_SD_CARD_PWR_LDO > 0
    if (s_ldo != NULL) {
        return;
    }
    esp_ldo_channel_config_t cfg = {
        .chan_id = CONFIG_SD_CARD_PWR_LDO,
        .voltage_mv = CONFIG_SD_CARD_PWR_LDO_MV,
        .voltage_stable_delay_us = 2000,
    };
    esp_err_t err = esp_ldo_acquire_channel(&cfg, &s_ldo);
    if (err != ESP_OK) {
        s_ldo = NULL;
        ESP_LOGE(TAG, "SD card VDD LDO_VO%d (%d mV) failed: %s", CONFIG_SD_CARD_PWR_LDO,
                 CONFIG_SD_CARD_PWR_LDO_MV, esp_err_to_name(err));
        return;
    }
#if CONFIG_SD_CARD_PWR_EN_GPIO >= 0
    ESP_LOGI(TAG, "SD card VDD: LDO_VO%d %d mV (VDD_IO_5 / pin 85), card switched by the MOSFET on "
                  "GPIO%d (level %d = on)", CONFIG_SD_CARD_PWR_LDO, CONFIG_SD_CARD_PWR_LDO_MV,
             CONFIG_SD_CARD_PWR_EN_GPIO, CONFIG_SD_CARD_PWR_EN_LEVEL);
#else
    ESP_LOGI(TAG, "SD card VDD: LDO_VO%d %d mV, no switch", CONFIG_SD_CARD_PWR_LDO, CONFIG_SD_CARD_PWR_LDO_MV);
#endif
#endif
}

static void power_set(bool on)
{
#if CONFIG_SD_CARD_PWR_EN_GPIO >= 0
    gpio_set_level((gpio_num_t)CONFIG_SD_CARD_PWR_EN_GPIO, on ? s_pwr_level : !s_pwr_level);
#else
    (void)on;
#endif
}

/* All card lines low while the socket is unpowered, see the file comment.
 * park == false releases them again for the SDMMC peripheral. */
static void pins_park(bool park)
{
    const int lines[] = {
        CONFIG_SD_CARD_CLK_GPIO, CONFIG_SD_CARD_CMD_GPIO, CONFIG_SD_CARD_D0_GPIO,
        CONFIG_SD_CARD_D1_GPIO,  CONFIG_SD_CARD_D2_GPIO,  CONFIG_SD_CARD_D3_GPIO,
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

/* Switches the socket supply off in the safe order: lines low first, then the
 * rail down. */
static void power_off_clean(void)
{
    pins_park(true);
    vTaskDelay(pdMS_TO_TICKS(5));
    power_set(false);
    vTaskDelay(pdMS_TO_TICKS(SD_CARD_PWR_OFF_MS)); /* card discharges before any retry */
}

/* ---------------- card ---------------- */

/* Adds slot 0 to the SDMMC host controller and initialises the card. The
 * controller itself may already be running slot 1 (the ESP-Hosted SDIO link):
 * sdmmc_host_init() is a singleton and is not undone here, and the slot is
 * removed again on close instead of de-initialising the whole host. */
static esp_err_t card_init(void)
{
    esp_err_t err = sdmmc_host_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SDMMC host controller: %s", esp_err_to_name(err));
        return err;
    }

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = (gpio_num_t)CONFIG_SD_CARD_CLK_GPIO;
    slot.cmd = (gpio_num_t)CONFIG_SD_CARD_CMD_GPIO;
    slot.d0 = (gpio_num_t)CONFIG_SD_CARD_D0_GPIO;
    slot.d1 = (gpio_num_t)CONFIG_SD_CARD_D1_GPIO;
    slot.d2 = (gpio_num_t)CONFIG_SD_CARD_D2_GPIO;
    slot.d3 = (gpio_num_t)CONFIG_SD_CARD_D3_GPIO;
    /* The width is 4: the higher data lines are not used, and their defaults
     * (GPIO45..48) are the card detect and the power MOSFET on this board. */
    slot.d4 = GPIO_NUM_NC;
    slot.d5 = GPIO_NUM_NC;
    slot.d6 = GPIO_NUM_NC;
    slot.d7 = GPIO_NUM_NC;
    slot.cd = SDMMC_SLOT_NO_CD;
    slot.wp = SDMMC_SLOT_NO_WP;
#if CONFIG_SD_CARD_INTERNAL_PULLUP
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
#endif

    err = sdmmc_host_init_slot(SDMMC_HOST_SLOT_0, &slot);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SDMMC slot 0: %s", esp_err_to_name(err));
        return err;
    }
    s_slot_up = true;

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SD_CARD_DATA_CLOCK_KHZ;

    s_card = calloc(1, sizeof(*s_card));
    if (s_card == NULL) {
        return ESP_ERR_NO_MEM;
    }
    err = sdmmc_card_init(&host, s_card);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD card init failed: %s", esp_err_to_name(err));
        free(s_card);
        s_card = NULL;
    }
    /* The identification runs at the 400 kHz of the driver, which is a
     * different host clock divider than the 4 MHz of the SDIO slot on the same
     * controller (see the file comment). Setting the data clock here puts the
     * shared divider back - needed even when the card init failed, otherwise
     * the co-processor's slot is left on the slow divider. */
    esp_err_t clk_err = sdmmc_host_set_card_clk(SDMMC_HOST_SLOT_0, SD_CARD_DATA_CLOCK_KHZ);
    if (clk_err != ESP_OK) {
        ESP_LOGW(TAG, "SDMMC slot 0 clock: %s", esp_err_to_name(clk_err));
    }
    return err;
}

static void card_free(void)
{
    if (s_card != NULL) {
        sdmmc_card_deinit(s_card);
        free(s_card);
        s_card = NULL;
    }
    if (s_slot_up) {
        sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
        s_slot_up = false;
    }
}

/* Switches the socket on and initialises the card (no filesystem). */
static esp_err_t card_open(void)
{
    /* The socket switch is low-active on this board (GPIO46 low = card
     * powered). No polarity probing: every probe is a power cycle of the card,
     * and a card that is cut off mid-way is what became unreadable. */
    pins_park(false);
    power_set(true);
    vTaskDelay(pdMS_TO_TICKS(SD_CARD_PWR_SETTLE_MS)); /* supply + card power-on reset */

    esp_err_t err = card_init();
    if (err != ESP_OK) {
        card_free();
        power_off_clean();
    }
    return err;
}

static void card_close(void)
{
    card_free();
    power_off_clean();
}

/* ---------------- filesystem ---------------- */

/* Prints what the first sector (and, for partitioned cards, the boot sector of
 * the first partition) says about the filesystem: a dead card and a card that
 * is simply formatted as exFAT need different answers. */
static void log_volume_type(void)
{
    if (s_card == NULL) {
        return;
    }
    uint8_t *sec = heap_caps_malloc(SD_CARD_SECTOR_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (sec == NULL) {
        return;
    }
    if (sdmmc_read_sectors(s_card, sec, 0, 1) != ESP_OK) {
        free(sec);
        return;
    }
    uint32_t lba = 0;
    const uint8_t *vbr = sec;
    const bool mbr = sec[510] == 0x55 && sec[511] == 0xAA && sec[446 + 4] != 0;
    if (mbr) {
        lba = (uint32_t)sec[446 + 8] | ((uint32_t)sec[446 + 9] << 8) | ((uint32_t)sec[446 + 10] << 16) |
              ((uint32_t)sec[446 + 11] << 24);
        if (lba != 0 && sdmmc_read_sectors(s_card, sec, lba, 1) == ESP_OK) {
            vbr = sec;
        }
    }
    if (memcmp(vbr + 3, "EXFAT   ", 8) == 0) {
        ESP_LOGW(TAG, "the card is formatted as exFAT (volume at block %u): FatFs cannot mount it, tap 格式化 "
                      "on the music card (or format it as FAT32 on a PC)", (unsigned)lba);
    } else if (memcmp(vbr + 54, "FAT12", 5) == 0 || memcmp(vbr + 54, "FAT16", 5) == 0 ||
               memcmp(vbr + 82, "FAT32", 5) == 0) {
        ESP_LOGW(TAG, "the card has a FAT volume at block %u that FatFs refused: the filesystem is damaged, "
                      "tap 格式化 on the music card (or format it as FAT32 on a PC)", (unsigned)lba);
    } else if (memcmp(vbr + 3, "NTFS", 4) == 0) {
        ESP_LOGW(TAG, "the card is formatted as NTFS: tap 格式化 on the music card (or format it as FAT32 on a PC)");
    } else {
        ESP_LOGW(TAG, "no FAT filesystem found (sector 0 starts with %02x %02x %02x %02x): tap 格式化 on the "
                      "music card (or format it as FAT32 on a PC)", sec[0], sec[1], sec[2], sec[3]);
    }
    free(sec);
}

static esp_err_t filesystem_mount(void)
{
    ff_diskio_register_sdmmc(SD_CARD_PDRV, s_card);

    esp_vfs_fat_conf_t conf = {
        .base_path = SD_CARD_MOUNT_POINT,
        .fat_drive = SD_CARD_DRIVE,
        .max_files = 4,
    };
    esp_err_t err = esp_vfs_fat_register(&conf, &s_fs);
    if (err == ESP_ERR_INVALID_STATE && s_fs != NULL) {
        err = ESP_OK; /* still registered from a previous mount attempt */
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FATFS/VFS registration failed: %s", esp_err_to_name(err));
        ff_diskio_unregister(SD_CARD_PDRV);
        return err;
    }

    FRESULT fr = f_mount(s_fs, SD_CARD_DRIVE, 1);
    if (fr != FR_OK) {
        ESP_LOGE(TAG, "f_mount failed: %d", (int)fr);
        log_volume_type();
        f_mount(NULL, SD_CARD_DRIVE, 0);
        esp_vfs_fat_unregister_path(SD_CARD_MOUNT_POINT);
        s_fs = NULL;
        ff_diskio_unregister(SD_CARD_PDRV);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void filesystem_unmount(void)
{
    if (s_fs != NULL) {
        f_mount(NULL, SD_CARD_DRIVE, 0);
        esp_vfs_fat_unregister_path(SD_CARD_MOUNT_POINT);
        s_fs = NULL;
    }
    ff_diskio_unregister(SD_CARD_PDRV);
}

/* ---------------- public API ---------------- */

esp_err_t sd_card_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
    ldo_init(); /* VDD_IO_5 domain + card VDD rail, stays on */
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
    power_set(false); /* the MOSFET keeps the card off until it has to be mounted */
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

    esp_err_t err = card_open();
    if (err == ESP_OK) {
        err = filesystem_mount();
    }
    if (err == ESP_OK) {
        s_fail_count = 0;
        s_gave_up = false;
        s_mounted = true;
        ESP_LOGI(TAG, "SD card mounted at %s: \"%.8s\" %u MB (%u MB free), SDMMC slot 0, 4-bit "
                      "CLK=GPIO%d CMD=GPIO%d D0..D3=GPIO%d..%d, %d kHz",
                 SD_CARD_MOUNT_POINT, s_card->cid.name, (unsigned)sd_card_size_mb(),
                 (unsigned)sd_card_free_mb(), CONFIG_SD_CARD_CLK_GPIO, CONFIG_SD_CARD_CMD_GPIO,
                 CONFIG_SD_CARD_D0_GPIO, CONFIG_SD_CARD_D3_GPIO, SD_CARD_DATA_CLOCK_KHZ);
        return ESP_OK;
    }

    filesystem_unmount();
    card_close();

    s_fail_count++;
    if (s_fail_count >= SD_CARD_MAX_ATTEMPTS) {
        s_gave_up = true;
        if (err == ESP_FAIL) {
            ESP_LOGW(TAG, "SD card is readable at the SD level but has no FAT filesystem the panel can use: "
                          "tap 格式化 on the music card (or format it as FAT32 on a PC)");
        } else {
            ESP_LOGW(TAG, "SD card not responding (%s) after %u attempts: socket stays off until the card is "
                          "removed and inserted again (or 弹出SD卡 / 文件夹 is used)",
                     esp_err_to_name(err), (unsigned)s_fail_count);
            ESP_LOGW(TAG, "check the wiring: SDMMC slot 0 CLK=GPIO%d CMD=GPIO%d D0..D3=GPIO%d..%d, CD=GPIO%d, "
                          "VDD -> %s", CONFIG_SD_CARD_CLK_GPIO, CONFIG_SD_CARD_CMD_GPIO, CONFIG_SD_CARD_D0_GPIO,
                     CONFIG_SD_CARD_D3_GPIO, CONFIG_SD_CARD_CD_GPIO,
#if CONFIG_SD_CARD_PWR_LDO > 0 && CONFIG_SD_CARD_PWR_EN_GPIO >= 0
                     "LDO_VO" XSTRINGIFY(CONFIG_SD_CARD_PWR_LDO) " through the GPIO" XSTRINGIFY(
                         CONFIG_SD_CARD_PWR_EN_GPIO) " MOSFET"
#elif CONFIG_SD_CARD_PWR_EN_GPIO >= 0
                     "GPIO" XSTRINGIFY(CONFIG_SD_CARD_PWR_EN_GPIO) " MOSFET switch"
#else
                     "board rail (no switch)"
#endif
            );
        }
    } else {
        s_next_try = xTaskGetTickCount() + pdMS_TO_TICKS(SD_CARD_RETRY_MS);
        ESP_LOGW(TAG, "SD card not ready (%s), card detect present; trying again in %d s (attempt %u of %u)",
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

/* Writes a fresh FAT32 filesystem to the card (partition table + one volume,
 * two FATs) and mounts it. Blocks the calling task for the whole write; the
 * panel runs it from the MP3 player task, not from the UI task. */
esp_err_t sd_card_format(void)
{
    if (sd_card_init() != ESP_OK) {
        return ESP_FAIL;
    }
    if (!sd_card_is_present()) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = s_card != NULL ? ESP_OK : card_open();
    if (err != ESP_OK) {
        return err;
    }
    if (s_mounted) {
        filesystem_unmount();
        s_mounted = false;
    }

    uint8_t *work = heap_caps_malloc(SD_CARD_FORMAT_WORK, MALLOC_CAP_8BIT);
    if (work == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "formatting the card as FAT32 (%u MB), this takes a while ...",
             (unsigned)((uint64_t)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024)));
    ff_diskio_register_sdmmc(SD_CARD_PDRV, s_card);
    MKFS_PARM opt = {.fmt = FM_FAT32, .n_fat = 2, .align = 0, .n_root = 0, .au_size = 0};
    FRESULT fr = f_mkfs(SD_CARD_DRIVE, &opt, work, SD_CARD_FORMAT_WORK);
    if (fr != FR_OK) {
        /* Cards below ~33 MB cannot hold FAT32. */
        opt.fmt = FM_ANY;
        fr = f_mkfs(SD_CARD_DRIVE, &opt, work, SD_CARD_FORMAT_WORK);
    }
    free(work);
    ff_diskio_unregister(SD_CARD_PDRV);
    if (fr != FR_OK) {
        ESP_LOGE(TAG, "f_mkfs failed: %d", (int)fr);
        card_close();
        return ESP_FAIL;
    }

    /* The card was re-partitioned: power it up again and mount the result. */
    card_close();
    err = card_open();
    if (err == ESP_OK) {
        err = filesystem_mount();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the formatted card cannot be mounted: %s", esp_err_to_name(err));
        filesystem_unmount();
        card_close();
        return err;
    }
    s_mounted = true;
    s_fail_count = 0;
    s_gave_up = false;
    ESP_LOGI(TAG, "SD card formatted and mounted at %s: %u MB free", SD_CARD_MOUNT_POINT,
             (unsigned)sd_card_free_mb());
    return ESP_OK;
}

void sd_card_unmount(void)
{
    if (!s_mounted) {
        return;
    }
    filesystem_unmount();
    card_close(); /* lines low, slot released, then the supply off: no half-powered card */
    sd_card_retry_reset();
    s_mounted = false;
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
