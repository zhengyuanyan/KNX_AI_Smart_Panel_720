#include "esp_idf_platform.h"

#ifdef ESP_PLATFORM

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_efuse.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "sdkconfig.h"

#include "knx/bits.h"

static const char *TAG = "knx_platform";

namespace {

/* The KNX task stack lives in PSRAM. Reading or writing the ETS memory image on
 * the internal LittleFS partition disables the flash cache for the duration of
 * the operation, and PSRAM cannot be accessed while the cache is disabled (the
 * same is true for the KNX task's PSRAM stack). The file is therefore touched
 * by a short lived task whose stack stays in internal RAM; the data is
 * exchanged with the PSRAM image through an internal RAM chunk buffer. */
#define KNX_FILE_CHUNK 4096

struct KnxFileOp {
    bool save;
    uint8_t *buf; /* EEPROM emulation image in PSRAM */
    size_t len;
    size_t done;
    bool ok;
    SemaphoreHandle_t done_sem;
};

/* Static (internal RAM) so that the helper task never has to read its job
 * description out of PSRAM. Only the caller's chunk buffer data sits in PSRAM
 * and it is copied while the flash cache is enabled. */
static KnxFileOp s_op;

void knxFileTask(void *arg)
{
    KnxFileOp *op = (KnxFileOp *)arg;
    uint8_t *io = (uint8_t *)malloc(KNX_FILE_CHUNK); /* internal RAM */
    op->ok = false;
    if (io != nullptr) {
        if (op->save) {
            FILE *f = fopen(CONFIG_KNX_EEPROM_PATH, "wb");
            if (f != nullptr) {
                size_t off = 0;
                while (off < op->len) {
                    size_t n = op->len - off;
                    if (n > KNX_FILE_CHUNK) {
                        n = KNX_FILE_CHUNK;
                    }
                    memcpy(io, op->buf + off, n);
                    if (fwrite(io, 1, n, f) != n) {
                        break;
                    }
                    off += n;
                }
                fclose(f);
                op->done = off;
                op->ok = (off == op->len);
            }
        } else {
            FILE *f = fopen(CONFIG_KNX_EEPROM_PATH, "rb");
            if (f != nullptr) {
                size_t off = 0;
                while (off < op->len) {
                    size_t n = op->len - off;
                    if (n > KNX_FILE_CHUNK) {
                        n = KNX_FILE_CHUNK;
                    }
                    size_t r = fread(io, 1, n, f);
                    if (r == 0) {
                        break;
                    }
                    memcpy(op->buf + off, io, r);
                    off += r;
                }
                fclose(f);
                op->done = off;
                op->ok = true;
            }
        }
        free(io);
    }
    xSemaphoreGive(op->done_sem);
    vTaskDelete(NULL);
}

bool knxFileOp(bool save, uint8_t *buf, size_t len, size_t *done_out)
{
    KnxFileOp &op = s_op;
    memset(&op, 0, sizeof(op));
    op.save = save;
    op.buf = buf;
    op.len = len;
    op.done_sem = xSemaphoreCreateBinary();
    if (op.done_sem == nullptr) {
        return false;
    }
    if (xTaskCreate(knxFileTask, "knx_flash", 4096, &op, 5, nullptr) != pdPASS) {
        vSemaphoreDelete(op.done_sem);
        return false;
    }
    xSemaphoreTake(op.done_sem, portMAX_DELAY);
    vSemaphoreDelete(op.done_sem);
    if (done_out != nullptr) {
        *done_out = op.done;
    }
    return op.ok;
}

} // namespace

EspIdfPlatform::EspIdfPlatform()
{
    _memoryType = Eeprom;
}

EspIdfPlatform::~EspIdfPlatform()
{
    if (_eeprom != nullptr) {
        free(_eeprom);
        _eeprom = nullptr;
    }
}

void EspIdfPlatform::restart()
{
    ESP_LOGW(TAG, "KNX stack requested restart");
    esp_restart();
}

void EspIdfPlatform::fatalError()
{
    ESP_LOGE(TAG, "KNX stack fatal error, restarting");
    esp_restart();
}

uint32_t EspIdfPlatform::uniqueSerialNumber()
{
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    return ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) | ((uint32_t)mac[4] << 8) | (uint32_t)mac[5];
}

void EspIdfPlatform::macAddress(uint8_t *data)
{
    if (data != nullptr) {
        esp_efuse_mac_get_default(data);
    }
}

uint8_t *EspIdfPlatform::getEepromBuffer(uint32_t size)
{
    if (_eeprom != nullptr) {
        return _eeprom;
    }
    uint32_t alloc = size > (uint32_t)KNX_FLASH_SIZE ? size : (uint32_t)KNX_FLASH_SIZE;
    _eeprom = (uint8_t *)heap_caps_malloc(alloc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (_eeprom == nullptr) {
        _eeprom = (uint8_t *)malloc(alloc);
    }
    if (_eeprom == nullptr) {
        ESP_LOGE(TAG, "no memory for KNX EEPROM image (%u bytes)", (unsigned)alloc);
        return nullptr;
    }
    _eepromSize = alloc;
    memset(_eeprom, 0xFF, alloc);

    size_t n = 0;
    if (knxFileOp(false, _eeprom, alloc, &n)) {
        ESP_LOGI(TAG, "KNX EEPROM image %s loaded (%u bytes)", CONFIG_KNX_EEPROM_PATH, (unsigned)n);
    } else {
        ESP_LOGI(TAG, "no KNX EEPROM image at %s, starting with blank memory", CONFIG_KNX_EEPROM_PATH);
    }
    return _eeprom;
}

void EspIdfPlatform::commitToEeprom()
{
    if (_eeprom == nullptr) {
        return;
    }
    size_t n = 0;
    if (!knxFileOp(true, _eeprom, _eepromSize, &n)) {
        ESP_LOGE(TAG, "cannot write KNX EEPROM image %s (%u/%u bytes written)", CONFIG_KNX_EEPROM_PATH,
                 (unsigned)n, (unsigned)_eepromSize);
        return;
    }
    ESP_LOGD(TAG, "KNX EEPROM image saved (%u/%u bytes)", (unsigned)n, (unsigned)_eepromSize);
}

#endif /* ESP_PLATFORM */
