/* SD card of the ESP32-P4 panel, see sd_card.h.
 *
 * SPI mode, not SDMMC: the P4 SDMMC host controller divides one clock for both
 * of its slots, and slot 1 carries the ESP-Hosted SDIO link to the
 * ESP32-PICO-D4 co-processor (Wi-Fi + Bluetooth). Re-clocking slot 0 for the
 * card (400 kHz during identification) breaks that link, so the card is driven
 * over SPI3 instead - on the same wires: SD CMD (DI) = MOSI, SD DAT0 (DO) =
 * MISO, SD CLK = SCLK, SD DAT3 = CS.
 *
 * The block device is driven by this file itself and registered with FatFs as a
 * custom disk (ff_diskio_register) instead of going through sdmmc_card_init():
 * that one insists on reading the SD status register (ACMD13) after the
 * identification and aborts the whole mount when a card does not answer it -
 * some cards do not, while every block read still works. Only the commands a
 * read-only card needs are implemented here (CMD0/8/41/58/59/9/16/17), and the
 * disk interface refuses writes, so the filesystem on the card cannot be
 * damaged by the firmware.
 *
 * Socket power: the load switch is low-active (CONFIG_SD_CARD_PWR_EN_LEVEL = 0)
 * and all card lines are held low while the supply is off (see pins_park()). */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "ff.h"
#include "diskio_impl.h"
#include "esp_vfs_fat.h"
#include "sd_card.h"

static const char *TAG = "sd_card";

/* A card that does not answer (no card in the socket while card detect says
 * "present", dirty contacts, ...) is retried at this interval, a limited number
 * of times. Endless power cycling of the socket is what upset the 3.3 V rail
 * (the ESP-Hosted SDIO link to the Wi-Fi co-processor died with it) and the
 * card itself: after SD_CARD_MAX_ATTEMPTS the socket stays unpowered until the
 * card is removed, and the next insertion starts a fresh try. */
#define SD_CARD_RETRY_MS      15000
#define SD_CARD_MAX_ATTEMPTS  3
#define SD_CARD_PWR_SETTLE_MS 250    /* supply on -> card ready for CMD0 */
#define SD_CARD_PWR_OFF_MS    120    /* supply off -> card fully discharged */
#define SD_CARD_INIT_CLOCK_HZ 400000 /* identification, SD spec limit */
#define SD_CARD_DATA_CLOCK_HZ (CONFIG_SD_CARD_MAX_FREQ_KHZ * 1000)
#define SD_CARD_SECTOR_SIZE   512
#define SD_CARD_DRIVE         "0:" /* FatFs drive of the card */
#define SD_CARD_PDRV          0    /* physical drive registered with FatFs */
#define SD_CARD_TOKEN_START   0xFE /* data block start token */
#define SD_CARD_TOKEN_BUSY    0xFF
#define STRINGIFY(x)          #x
#define XSTRINGIFY(x)         STRINGIFY(x)
#define SD_CARD_FORMAT_WORK   4096 /* FatFs work buffer while formatting */
#define SD_CARD_DATA_TIMEOUT_MS 250 /* card -> data token, generous for slow cards */

#if CONFIG_SD_CARD_SPI_BUS_2
#define SD_CARD_SPI_HOST SPI2_HOST
#else
#define SD_CARD_SPI_HOST SPI3_HOST
#endif

static bool s_inited;
static bool s_mounted;
static TickType_t s_next_try;
static uint32_t s_fail_count;
#if CONFIG_SD_CARD_PWR_EN_GPIO >= 0
static int s_pwr_level = CONFIG_SD_CARD_PWR_EN_LEVEL; /* level of "power on" */
#endif
static bool s_gave_up;   /* too many failed attempts for this insertion */
static FATFS *s_fs;      /* FatFs work area, owned by the VFS registration */

/* SPI bus / device and card state of the block driver. */
static spi_device_handle_t s_dev;
static bool s_bus_owned;
static bool s_card_ready; /* identification done, block reads possible */
static bool s_write_allowed; /* true only while sd_card_format() runs */
static bool s_sdhc;       /* SDHC/SDXC: block addressing, 512 byte blocks */
static uint32_t s_sectors; /* capacity in 512 byte sectors */
static uint8_t s_ff[SD_CARD_SECTOR_SIZE + 32]; /* MOSI idle pattern, all 0xFF */

/* ---------------- socket power ---------------- */

static esp_ldo_channel_handle_t s_ldo; /* VDD rail of the socket (feeds the MOSFET) */

/* The socket VDD comes from an internal LDO of the ESP32-P4 (LDO_VO4, 3.3 V)
 * through a MOSFET that GPIO46 switches: the LDO is acquired once at start-up
 * and stays on, GPIO46 switches the card itself on and off. */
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
    ESP_LOGI(TAG, "SD card VDD: LDO_VO%d %d mV, switched by the MOSFET on GPIO%d", CONFIG_SD_CARD_PWR_LDO,
             CONFIG_SD_CARD_PWR_LDO_MV, CONFIG_SD_CARD_PWR_EN_GPIO);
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

/* Switches the socket supply off in the safe order: bus released and its lines
 * low first, then the rail down. */
static void power_off_clean(void)
{
    pins_park(true);
    vTaskDelay(pdMS_TO_TICKS(5));
    power_set(false);
    vTaskDelay(pdMS_TO_TICKS(SD_CARD_PWR_OFF_MS)); /* card discharges before any retry */
}

/* ---------------- SPI transport ---------------- */

static void cs_set(bool low)
{
    gpio_set_level((gpio_num_t)CONFIG_SD_CARD_CS_GPIO, low ? 0 : 1);
}

static void spi_write(const uint8_t *src, size_t len)
{
    if (len == 0) {
        return;
    }
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = src,
        .rx_buffer = NULL,
    };
    spi_device_polling_transmit(s_dev, &t);
}

static void spi_read(uint8_t *dst, size_t len)
{
    if (len == 0) {
        return;
    }
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = s_ff, /* the card needs 0xFF on MOSI while it sends */
        .rx_buffer = dst,
    };
    spi_device_polling_transmit(s_dev, &t);
}

/* 0xFF clocks, used to let the card finish whatever it was doing. */
static void spi_idle(size_t bytes)
{
    while (bytes > 0) {
        size_t n = bytes > sizeof(s_ff) ? sizeof(s_ff) : bytes;
        spi_write(s_ff, n);
        bytes -= n;
    }
}

static uint8_t spi_byte(void)
{
    uint8_t rx = 0xFF;
    spi_read(&rx, 1);
    return rx;
}

static esp_err_t spi_bus_start(uint32_t clock_hz)
{
    spi_bus_config_t bus_cfg = {
        .mosi_io_num = CONFIG_SD_CARD_MOSI_GPIO,
        .miso_io_num = CONFIG_SD_CARD_MISO_GPIO,
        .sclk_io_num = CONFIG_SD_CARD_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SD_CARD_SECTOR_SIZE + 64,
    };
    esp_err_t err = spi_bus_initialize(SD_CARD_SPI_HOST, &bus_cfg, SPI_DMA_DISABLED);
    if (err == ESP_OK) {
        s_bus_owned = true;
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return err;
    }
    /* The card releases MISO between its answers, so "ready" has to read as
     * 0xFF: the card has its own pull-up on DAT0, this one is the belt. */
    gpio_set_pull_mode((gpio_num_t)CONFIG_SD_CARD_MISO_GPIO, GPIO_PULLUP_ONLY);
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = (int)clock_hz,
        .mode = 0,          /* SD SPI mode: CPOL = 0, CPHA = 0 */
        .spics_io_num = -1, /* chip select by hand: it has to stay low over
                             * command + response + data block */
        .queue_size = 1,
    };
    err = spi_bus_add_device(SD_CARD_SPI_HOST, &devcfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void spi_bus_stop(void)
{
    if (s_dev != NULL) {
        spi_bus_remove_device(s_dev);
        s_dev = NULL;
    }
    if (s_bus_owned) {
        spi_bus_free(SD_CARD_SPI_HOST);
        s_bus_owned = false;
    }
}

/* Changes the clock without touching the bus (and its pin configuration): the
 * card must not see any glitch on clock or data lines while it is selected. */
static esp_err_t spi_device_reclock(uint32_t clock_hz)
{
    if (s_dev != NULL) {
        spi_bus_remove_device(s_dev);
        s_dev = NULL;
    }
    return spi_bus_start(clock_hz);
}

/* ---------------- SD SPI commands ---------------- */

/* The card signals "busy" by holding MISO low (while it finishes a data block
 * or an internal operation). A command sent during that time is either ignored
 * or answered with 0x04, and a block read started too early returns garbage -
 * so every command transaction ends by waiting for the line to go high. */
static bool sd_wait_ready(uint32_t timeout_ms)
{
    TickType_t start = xTaskGetTickCount();
    uint8_t chunk[8];
    while ((xTaskGetTickCount() - start) < pdMS_TO_TICKS(timeout_ms)) {
        spi_read(chunk, sizeof(chunk));
        bool all_high = true;
        for (size_t i = 0; i < sizeof(chunk); i++) {
            if (chunk[i] != 0xFF) {
                all_high = false;
                break;
            }
        }
        if (all_high) {
            return true;
        }
    }
    return false;
}

/* Sends one command (chip select must be low already) and returns the R1
 * response byte, 0xFF when the card stayed silent. */
static uint8_t sd_cmd(uint8_t cmd, uint32_t arg, uint8_t crc)
{
    uint8_t frame[6];
    frame[0] = (uint8_t)(0x40 | cmd);
    frame[1] = (uint8_t)(arg >> 24);
    frame[2] = (uint8_t)(arg >> 16);
    frame[3] = (uint8_t)(arg >> 8);
    frame[4] = (uint8_t)arg;
    frame[5] = (uint8_t)((crc & 0xFE) | 0x01); /* stop bit */
    spi_write(frame, sizeof(frame));

    for (int i = 0; i < 10; i++) { /* Ncr: at most 8 bytes before the answer */
        uint8_t r = spi_byte();
        if ((r & 0x80) == 0) {
            return r;
        }
    }
    return 0xFF;
}

/* Ends a command transaction: chip select high plus eight more clocks so the
 * card releases MISO, then waits until the card is ready again. */
static void sd_cmd_end(void)
{
    cs_set(false);
    spi_byte();
    sd_wait_ready(SD_CARD_DATA_TIMEOUT_MS);
}

/* Reads `len` data bytes after a successful command: waits for the start token,
 * then takes the payload and the two CRC bytes. Slow cards may take tens of
 * milliseconds before they send the block, hence the time based wait. */
static bool sd_read_block_data(uint8_t *dst, size_t len)
{
    uint8_t chunk[8];
    bool found = false;
    size_t got = 0;
    TickType_t start = xTaskGetTickCount();
    while (!found && (xTaskGetTickCount() - start) < pdMS_TO_TICKS(SD_CARD_DATA_TIMEOUT_MS)) {
        spi_read(chunk, sizeof(chunk));
        for (size_t i = 0; i < sizeof(chunk); i++) {
            if (chunk[i] == SD_CARD_TOKEN_START) {
                got = sizeof(chunk) - i - 1;
                if (got > len) {
                    got = len;
                }
                memcpy(dst, chunk + i + 1, got);
                found = true;
                break;
            }
            if (chunk[i] != SD_CARD_TOKEN_BUSY) {
                return false; /* data error token */
            }
        }
    }
    if (!found) {
        return false; /* no data block: timeout */
    }
    if (got < len) {
        spi_read(dst + got, len - got);
    }
    uint8_t crc[2];
    spi_read(crc, sizeof(crc)); /* CRC is not checked, cards may send none */
    return true;
}

/* CMD17: reads one block of the card (lba in 512 byte units). */
static bool sd_read_block(uint32_t lba, uint8_t *dst)
{
    if (!s_card_ready) {
        return false;
    }
    uint8_t last_r1 = 0xFF;
    for (int attempt = 0; attempt < 2; attempt++) {
        uint32_t arg = s_sdhc ? lba : lba * SD_CARD_SECTOR_SIZE;
        cs_set(true);
        spi_idle(1);
        uint8_t r1 = sd_cmd(17, arg, 0xFF);
        last_r1 = r1;
        bool ok = (r1 == 0x00) && sd_read_block_data(dst, SD_CARD_SECTOR_SIZE);
        sd_cmd_end();
        if (ok) {
            return true;
        }
    }
    ESP_LOGE(TAG, "read of block %u failed (R1 = 0x%02x)", (unsigned)lba, last_r1);
    return false;
}

/* CMD24: writes one block of the card. Only used by sd_card_format(); normal
 * operation is read-only (see sd_disk_write()). */
static bool sd_write_block(uint32_t lba, const uint8_t *src)
{
    if (!s_card_ready) {
        return false;
    }
    uint32_t arg = s_sdhc ? lba : lba * SD_CARD_SECTOR_SIZE;
    cs_set(true);
    spi_idle(1);
    uint8_t r1 = sd_cmd(24, arg, 0xFF);
    if (r1 != 0x00) {
        sd_cmd_end();
        ESP_LOGE(TAG, "CMD24 (%u) refused: R1 = 0x%02x", (unsigned)lba, r1);
        return false;
    }
    const uint8_t token = SD_CARD_TOKEN_START;
    const uint8_t crc[2] = {0xFF, 0xFF}; /* CRC is off (CMD59) */
    spi_write(&token, 1);
    spi_write(src, SD_CARD_SECTOR_SIZE);
    spi_write(crc, sizeof(crc));

    /* Data response: xxx0SSS1, SSS = 010 means accepted. Idle bytes are 0xFF,
     * the card may hold MISO low (0x00) before the token is shifted out. */
    uint8_t resp = 0xFF;
    for (int i = 0; i < 16; i++) {
        resp = spi_byte();
        if (resp != 0xFF && (resp & 0x01) != 0) {
            break;
        }
    }
    bool ok = (resp & 0x1F) == 0x05;
    if (ok) {
        /* The card holds MISO low while it programs the block. */
        TickType_t start = xTaskGetTickCount();
        uint8_t busy[8];
        while ((xTaskGetTickCount() - start) < pdMS_TO_TICKS(1000)) {
            spi_read(busy, sizeof(busy));
            bool still_busy = true;
            for (size_t i = 0; i < sizeof(busy); i++) {
                if (busy[i] != 0x00) {
                    still_busy = false;
                    break;
                }
            }
            if (!still_busy) {
                break;
            }
        }
    }
    sd_cmd_end();
    if (!ok) {
        ESP_LOGE(TAG, "write of block %u rejected (0x%02x)", (unsigned)lba, resp);
    }
    return ok;
}

/* ---------------- card identification ---------------- */

static bool sd_read_csd(uint8_t csd[16])
{
    cs_set(true);
    spi_idle(1);
    uint8_t r1 = sd_cmd(9, 0, 0xFF);
    bool ok = (r1 == 0x00) && sd_read_block_data(csd, sizeof(uint8_t) * 16);
    sd_cmd_end();
    return ok;
}

static uint32_t csd_capacity_sectors(const uint8_t csd[16])
{
    if ((csd[0] >> 6) == 1) { /* SDHC / SDXC: C_SIZE in 512 KB units */
        uint32_t c_size = ((uint32_t)(csd[7] & 0x3F) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
        return (c_size + 1) * 1024;
    }
    /* Standard capacity: C_SIZE, C_SIZE_MULT and READ_BL_LEN */
    uint32_t c_size = ((uint32_t)(csd[6] & 0x03) << 10) | ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
    uint32_t c_size_mult = ((uint32_t)(csd[9] & 0x03) << 1) | (csd[10] >> 7);
    uint32_t read_bl_len = csd[5] & 0x0F;
    uint64_t bytes = (uint64_t)(c_size + 1) << (c_size_mult + 2) << read_bl_len;
    return (uint32_t)(bytes / SD_CARD_SECTOR_SIZE);
}

/* Puts the card into SPI mode, reads its capacity and switches to the data
 * clock: CMD0/8/41/58/59/9/16, no ACMD13 (see the file header). */
static esp_err_t sd_card_identify(void)
{
    s_card_ready = false;
    s_sectors = 0;

    cs_set(false);
    spi_idle(12); /* 80+ clocks with CS high after power-on */

    /* CMD0: reset into SPI mode. CRC 0x95 is the one value that is checked. */
    uint8_t r1 = 0xFF;
    for (int i = 0; i < 10 && r1 != 0x01; i++) {
        cs_set(true);
        r1 = sd_cmd(0, 0, 0x95);
        sd_cmd_end();
        if (r1 != 0x01) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    if (r1 != 0x01) {
        ESP_LOGE(TAG, "CMD0: no answer from the card (R1 = 0x%02x)", r1);
        return ESP_ERR_TIMEOUT;
    }

    /* CMD8: interface conditions, tells v1 cards from v2 ones. */
    bool v2 = false;
    cs_set(true);
    r1 = sd_cmd(8, 0x1AA, 0x87);
    if (r1 == 0x01) {
        uint8_t r7[4];
        spi_read(r7, sizeof(r7));
        v2 = (r7[2] == 0x01 && r7[3] == 0xAA);
    }
    sd_cmd_end();

    /* ACMD41 until the card leaves the idle state. */
    bool ready = false;
    for (int i = 0; i < 200 && !ready; i++) {
        cs_set(true);
        uint8_t r55 = sd_cmd(55, 0, 0xFF);
        sd_cmd_end();
        if (r55 > 0x01) {
            break; /* illegal command or busy */
        }
        cs_set(true);
        r1 = sd_cmd(41, v2 ? 0x40FF8000u : 0x00FF8000u, 0xFF); /* HCS for v2 cards */
        sd_cmd_end();
        if (r1 == 0x00) {
            ready = true;
        } else if (r1 != 0x01) {
            break;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (!ready) {
        ESP_LOGE(TAG, "ACMD41: card never left the idle state (R1 = 0x%02x)", r1);
        return ESP_ERR_TIMEOUT;
    }

    /* CMD58: OCR, bit 30 tells SDHC/SDXC (block addressing). */
    cs_set(true);
    r1 = sd_cmd(58, 0, 0xFF);
    uint8_t ocr[4] = {0};
    if (r1 == 0x00) {
        spi_read(ocr, sizeof(ocr));
    }
    sd_cmd_end();
    if (r1 != 0x00) {
        ESP_LOGE(TAG, "CMD58: OCR read failed (R1 = 0x%02x)", r1);
        return ESP_ERR_TIMEOUT;
    }
    s_sdhc = (ocr[0] & 0x40) != 0;

    /* CMD59: CRC checking off (the default in SPI mode, set explicitly). */
    cs_set(true);
    sd_cmd(59, 0, 0xFF);
    sd_cmd_end();

    if (!s_sdhc) {
        /* Standard capacity cards need the block length set to 512 bytes. */
        cs_set(true);
        r1 = sd_cmd(16, SD_CARD_SECTOR_SIZE, 0xFF);
        sd_cmd_end();
        if (r1 != 0x00) {
            ESP_LOGE(TAG, "CMD16: cannot set the block length (R1 = 0x%02x)", r1);
            return ESP_FAIL;
        }
    }

    uint8_t csd[16];
    if (!sd_read_csd(csd)) {
        ESP_LOGE(TAG, "CMD9: cannot read the CSD register");
        return ESP_ERR_TIMEOUT;
    }
    s_sectors = csd_capacity_sectors(csd);
    if (s_sectors < 64) {
        ESP_LOGE(TAG, "CSD reports only %u sectors", (unsigned)s_sectors);
        return ESP_FAIL;
    }

    /* Identification is done (400 kHz); data transfers run faster. */
    esp_err_t err = ESP_OK;
    if (SD_CARD_DATA_CLOCK_HZ != SD_CARD_INIT_CLOCK_HZ) {
        err = spi_device_reclock(SD_CARD_DATA_CLOCK_HZ);
        if (err != ESP_OK) {
            return err;
        }
    }

    s_card_ready = true;
    ESP_LOGI(TAG, "card identified: %s, %u MB, %s addressing, %d kHz", s_sdhc ? "SDHC/SDXC" : "SDSC",
             (unsigned)(s_sectors / 2048), s_sdhc ? "block" : "byte", CONFIG_SD_CARD_MAX_FREQ_KHZ);
    return ESP_OK;
}

/* ---------------- FatFs disk interface (read only) ---------------- */

static DSTATUS sd_disk_init(BYTE pdrv)
{
    (void)pdrv;
    return s_card_ready ? 0 : STA_NOINIT;
}

static DSTATUS sd_disk_status(BYTE pdrv)
{
    (void)pdrv;
    return s_card_ready ? 0 : STA_NOINIT;
}

static DRESULT sd_disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv;
    for (UINT i = 0; i < count; i++) {
        if (!sd_read_block((uint32_t)(sector + i), buff + (size_t)i * SD_CARD_SECTOR_SIZE)) {
            return RES_ERROR;
        }
    }
    return RES_OK;
}

/* The panel only reads from the card: writes are refused unless sd_card_format()
 * is running, which guarantees that the filesystem on the card cannot be damaged
 * by normal operation. */
static DRESULT sd_disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv;
    if (!s_write_allowed) {
        return RES_WRPRT;
    }
    for (UINT i = 0; i < count; i++) {
        if (!sd_write_block((uint32_t)(sector + i), buff + (size_t)i * SD_CARD_SECTOR_SIZE)) {
            return RES_ERROR;
        }
    }
    return RES_OK;
}

static DRESULT sd_disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    (void)pdrv;
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK;
    case GET_SECTOR_COUNT:
        *(DWORD *)buff = s_sectors;
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = SD_CARD_SECTOR_SIZE;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;
        return RES_OK;
    default:
        return RES_ERROR;
    }
}

static const ff_diskio_impl_t s_disk_impl = {
    .init = &sd_disk_init,
    .status = &sd_disk_status,
    .read = &sd_disk_read,
    .write = &sd_disk_write,
    .ioctl = &sd_disk_ioctl,
};

/* ---------------- filesystem ---------------- */

/* Prints what the first sector (and, for partitioned cards, the boot sector of
 * the first partition) says about the filesystem: a dead card and a card that
 * is simply formatted as exFAT need different answers. */
static void log_volume_type(void)
{
    uint8_t *sec = malloc(SD_CARD_SECTOR_SIZE);
    if (sec == NULL) {
        return;
    }
    if (!sd_read_block(0, sec)) {
        free(sec);
        return;
    }
    uint32_t lba = 0;
    const uint8_t *vbr = sec;
    const bool mbr = sec[510] == 0x55 && sec[511] == 0xAA && sec[446 + 4] != 0;
    if (mbr) {
        lba = (uint32_t)sec[446 + 8] | ((uint32_t)sec[446 + 9] << 8) | ((uint32_t)sec[446 + 10] << 16) |
              ((uint32_t)sec[446 + 11] << 24);
        if (lba != 0 && sd_read_block(lba, sec)) {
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
    ff_diskio_register(SD_CARD_PDRV, &s_disk_impl);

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

/* Switches the socket on and identifies the card (no filesystem). */
static esp_err_t card_open(void)
{
    /* The socket switch is low-active on this board (measured: GPIO46 low = card
     * powered), hence CONFIG_SD_CARD_PWR_EN_LEVEL = 0. No polarity probing: every
     * probe is a power cycle of the card, and a card that is cut off mid-way is
     * what became unreadable. */
    pins_park(false);
    gpio_set_direction((gpio_num_t)CONFIG_SD_CARD_CS_GPIO, GPIO_MODE_OUTPUT);
    cs_set(false);
    power_set(true);
    vTaskDelay(pdMS_TO_TICKS(SD_CARD_PWR_SETTLE_MS)); /* supply + card power-on reset */

    esp_err_t err = spi_bus_start(SD_CARD_INIT_CLOCK_HZ);
    if (err == ESP_OK) {
        err = sd_card_identify();
    }
    if (err != ESP_OK) {
        s_card_ready = false;
        spi_bus_stop();
        power_off_clean();
    }
    return err;
}

static void card_close(void)
{
    s_card_ready = false;
    spi_bus_stop();
    power_off_clean();
}

/* ---------------- public API ---------------- */

esp_err_t sd_card_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    memset(s_ff, 0xFF, sizeof(s_ff));
    esp_err_t err = ESP_OK;
    ldo_init(); /* VDD rail of the socket, stays on */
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
        ESP_LOGI(TAG, "SD card mounted at %s: %u MB (%u MB free), SPI%d CS=GPIO%d MOSI=GPIO%d MISO=GPIO%d "
                      "SCLK=GPIO%d, %d kHz",
                 SD_CARD_MOUNT_POINT, (unsigned)sd_card_size_mb(), (unsigned)sd_card_free_mb(),
                 (SD_CARD_SPI_HOST == SPI2_HOST ? 2 : 3), CONFIG_SD_CARD_CS_GPIO, CONFIG_SD_CARD_MOSI_GPIO,
                 CONFIG_SD_CARD_MISO_GPIO, CONFIG_SD_CARD_SCLK_GPIO, CONFIG_SD_CARD_MAX_FREQ_KHZ);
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
            ESP_LOGW(TAG, "check the wiring: SD CMD -> GPIO%d (MOSI), SD DAT0 -> GPIO%d (MISO), SD CLK -> "
                          "GPIO%d, SD DAT3 -> GPIO%d (CS), CD -> GPIO%d, VDD -> %s",
                     CONFIG_SD_CARD_MOSI_GPIO, CONFIG_SD_CARD_MISO_GPIO, CONFIG_SD_CARD_SCLK_GPIO,
                     CONFIG_SD_CARD_CS_GPIO, CONFIG_SD_CARD_CD_GPIO,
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
    esp_err_t err = s_card_ready ? ESP_OK : card_open();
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
             (unsigned)(s_sectors * SD_CARD_SECTOR_SIZE / (1024 * 1024)));
    ff_diskio_register(SD_CARD_PDRV, &s_disk_impl);
    MKFS_PARM opt = {.fmt = FM_FAT32, .n_fat = 2, .align = 0, .n_root = 0, .au_size = 0};
    s_write_allowed = true;
    FRESULT fr = f_mkfs(SD_CARD_DRIVE, &opt, work, SD_CARD_FORMAT_WORK);
    if (fr != FR_OK) {
        /* Cards below ~33 MB cannot hold FAT32. */
        opt.fmt = FM_ANY;
        fr = f_mkfs(SD_CARD_DRIVE, &opt, work, SD_CARD_FORMAT_WORK);
    }
    s_write_allowed = false;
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
    s_card_ready = false;
    spi_bus_stop();
    power_off_clean(); /* lines low, then the supply off: no half-powered card */
    sd_card_retry_reset();
    s_mounted = false;
    ESP_LOGI(TAG, "SD card unmounted (socket power off)");
}

uint32_t sd_card_size_mb(void)
{
    if (!s_mounted) {
        return 0;
    }
    return (uint32_t)((uint64_t)s_sectors * SD_CARD_SECTOR_SIZE / (1024 * 1024));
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
