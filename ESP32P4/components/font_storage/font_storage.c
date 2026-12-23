#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lfs.h"
#include "board_w25q128.h"
#include "font_storage.h"
#include "sys_storage.h"

static const char *TAG = "font_storage";

#define FS_BLOCK_SIZE     4096 /* W25Q128 4 KB sector erase */
#define FS_READ_SIZE      256
#define FS_PROG_SIZE      256
#define FS_BLOCK_CYCLES   500
#define FS_IO_RETRIES     2

/* Asset sets mirrored from the internal resource image to the W25Q128 volume:
 * the font files (glyph data) and the weather Lottie animations of the home
 * page card. Every set keeps a manifest with the size and CRC32 of its files
 * next to them, in its own directory. */
typedef struct {
    const char *src_dir;  /* directory in the internal resource image */
    const char *dst_dir;  /* directory on the W25Q128 volume */
    const char *suffix;   /* only files with this suffix are mirrored */
    int entries;          /* manifest entries after the last verification */
} asset_set_t;

static asset_set_t s_asset_sets[] = {
    {.src_dir = SYS_STORAGE_BASE_PATH "/fonts", .dst_dir = "/fonts", .suffix = ".bin", .entries = 0},
    {.src_dir = SYS_STORAGE_BASE_PATH "/weather", .dst_dir = "/weather", .suffix = ".json", .entries = 0},
};
#define ASSET_SET_COUNT ((int)(sizeof(s_asset_sets) / sizeof(s_asset_sets[0])))

#define MANIFEST_NAME       "manifest.txt"
#define MANIFEST_TMP_NAME   "manifest.tmp"
#define MANIFEST_MAGIC      "FMAN"

#define FONT_NAME_MAX       32
#define FONT_PATH_MAX       288 /* dst_dir + '/' + LFS_NAME_MAX (255) + NUL */
#define FONT_MAX_ENTRIES    12
#define MANIFEST_BUF_SIZE   1024
#define FS_SPACE_MARGIN_BLOCKS 3

typedef struct {
    char name[FONT_NAME_MAX];
    uint32_t size;
    uint32_t crc32;
} font_entry_t;

struct font_storage_file {
    lfs_file_t lfs_file;
    struct lfs_file_config cfg;
    char path[FONT_PATH_MAX];
    uint8_t cache[FONT_STORAGE_FILE_CACHE_SIZE] __attribute__((aligned(4)));
    bool used;
};

static esp_flash_t *s_flash;
static lfs_t s_lfs;
static struct lfs_config s_cfg;
static SemaphoreHandle_t s_lock;
static bool s_ready;

/* Fixed LittleFS working buffers: 2 x 512 B + 512 B lookahead. */
static uint8_t s_lfs_read_cache[FONT_STORAGE_LFS_CACHE_SIZE] __attribute__((aligned(4)));
static uint8_t s_lfs_prog_cache[FONT_STORAGE_LFS_CACHE_SIZE] __attribute__((aligned(4)));
static uint8_t s_lfs_lookahead[FONT_STORAGE_LFS_LOOKAHEAD_SIZE] __attribute__((aligned(4)));

/* Stream buffer used for provisioning, verification and manifest handling. */
static uint8_t s_stream_buf[FONT_STORAGE_COPY_CHUNK_SIZE] __attribute__((aligned(4)));
static uint8_t s_meta_cache[FONT_STORAGE_LFS_CACHE_SIZE] __attribute__((aligned(4)));
static char s_manifest_buf[MANIFEST_BUF_SIZE];

static struct font_storage_file s_files[FONT_STORAGE_MAX_FILES];
static font_entry_t s_entries[FONT_MAX_ENTRIES];
static int s_entry_count;

/* Provisioning, CRC passes and LVGL's font loading move megabytes through this
 * task. Yield to the scheduler once per 64 KB written and per 256 KB read so
 * the idle tasks keep feeding the task watchdog (a flash erase burst or a glyph
 * index scan can otherwise exceed its 5 s timeout). */
#define FS_YIELD_EVERY_CHUNKS 64
#define FS_YIELD_AFTER_BYTES  (256u * 1024u)

static uint32_t s_read_bytes_pending;

static inline void yield_between_chunks(uint32_t chunks_done)
{
    if (chunks_done != 0 && (chunks_done % FS_YIELD_EVERY_CHUNKS) == 0) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

static void yield_after_read(uint32_t bytes)
{
    s_read_bytes_pending += bytes;
    if (s_read_bytes_pending >= FS_YIELD_AFTER_BYTES) {
        s_read_bytes_pending = 0;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

static void lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    }
}

static void unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGiveRecursive(s_lock);
    }
}

/* ---------- CRC32 (standard IEEE 802.3, reflected) ---------- */

static const uint32_t s_crc32_table[16] = {
    0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
    0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
};

static uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len-- > 0) {
        crc = (crc >> 4) ^ s_crc32_table[(crc ^ (*p >> 0)) & 0x0F];
        crc = (crc >> 4) ^ s_crc32_table[(crc ^ (*p >> 4)) & 0x0F];
        p++;
    }
    return crc;
}

/* ---------- LittleFS block device callbacks over the W25Q128 ---------- */

static int fs_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buffer, lfs_size_t size)
{
    (void)c;
    uint32_t addr = (uint32_t)block * FS_BLOCK_SIZE + (uint32_t)off;
    for (int attempt = 0; attempt <= FS_IO_RETRIES; attempt++) {
        if (esp_flash_read(s_flash, buffer, addr, (uint32_t)size) == ESP_OK) {
            yield_after_read((uint32_t)size);
            return 0;
        }
    }
    ESP_LOGE(TAG, "flash read 0x%06" PRIX32 "+%u failed", addr, (unsigned)size);
    return LFS_ERR_IO;
}

static int fs_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buffer, lfs_size_t size)
{
    (void)c;
    uint32_t addr = (uint32_t)block * FS_BLOCK_SIZE + (uint32_t)off;
    for (int attempt = 0; attempt <= FS_IO_RETRIES; attempt++) {
        esp_err_t err = esp_flash_write(s_flash, buffer, addr, (uint32_t)size);
        if (err == ESP_OK) {
            return 0;
        }
        ESP_LOGW(TAG, "flash write 0x%06" PRIX32 "+%u failed (%s), retry %d/%d", addr, (unsigned)size,
                 esp_err_to_name(err), attempt + 1, FS_IO_RETRIES);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGE(TAG, "flash write 0x%06" PRIX32 "+%u failed", addr, (unsigned)size);
    return LFS_ERR_IO;
}

static int fs_erase(const struct lfs_config *c, lfs_block_t block)
{
    (void)c;
    uint32_t addr = (uint32_t)block * FS_BLOCK_SIZE;
    for (int attempt = 0; attempt <= FS_IO_RETRIES; attempt++) {
        esp_err_t err = esp_flash_erase_region(s_flash, addr, FS_BLOCK_SIZE);
        if (err == ESP_OK) {
            return 0;
        }
        ESP_LOGW(TAG, "flash erase 0x%06" PRIX32 " failed (%s), retry %d/%d", addr, esp_err_to_name(err),
                 attempt + 1, FS_IO_RETRIES);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGE(TAG, "flash erase 0x%06" PRIX32 " failed", addr);
    return LFS_ERR_IO;
}

static int fs_sync(const struct lfs_config *c)
{
    (void)c;
    return 0;
}

/* ---------- helpers (call with the storage lock held) ---------- */

static bool is_asset_name(const char *name, const char *suffix)
{
    if (name == NULL || name[0] == '.') {
        return false;
    }
    size_t n = strlen(name);
    size_t slen = strlen(suffix);
    return n > slen && n < FONT_NAME_MAX && strcmp(name + n - slen, suffix) == 0;
}

static uint32_t fs_free_bytes_unlocked(void)
{
    lfs_ssize_t used = lfs_fs_size(&s_lfs);
    if (used < 0 || (uint32_t)used >= s_cfg.block_count) {
        return 0;
    }
    return (s_cfg.block_count - (uint32_t)used) * FS_BLOCK_SIZE;
}

/* Reads a whole file from the W25Q128 volume and returns its CRC32. */
static bool volume_file_crc32(const char *path, uint32_t expected_size, uint32_t *out_crc)
{
    struct lfs_info info;
    if (lfs_stat(&s_lfs, path, &info) != 0 || info.type != LFS_TYPE_REG) {
        return false;
    }
    if (expected_size != 0 && info.size != expected_size) {
        return false;
    }
    lfs_file_t f;
    struct lfs_file_config cfg = {
        .buffer = s_meta_cache,
    };
    if (lfs_file_opencfg(&s_lfs, &f, path, LFS_O_RDONLY, &cfg) != 0) {
        return false;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (;;) {
        lfs_ssize_t n = lfs_file_read(&s_lfs, &f, s_stream_buf, sizeof(s_stream_buf));
        if (n < 0) {
            lfs_file_close(&s_lfs, &f);
            return false;
        }
        if (n == 0) {
            break;
        }
        crc = crc32_update(crc, s_stream_buf, (size_t)n);
    }
    lfs_file_close(&s_lfs, &f);
    if (out_crc != NULL) {
        *out_crc = crc ^ 0xFFFFFFFFu;
    }
    return true;
}

static bool source_fingerprint(const char *src_path, uint32_t *out_size, uint32_t *out_crc)
{
    FILE *f = fopen(src_path, "rb");
    if (f == NULL) {
        return false;
    }
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t total = 0;
    for (;;) {
        size_t n = fread(s_stream_buf, 1, sizeof(s_stream_buf), f);
        if (n == 0) {
            break;
        }
        crc = crc32_update(crc, s_stream_buf, n);
        total += (uint32_t)n;
        yield_after_read((uint32_t)n);
    }
    bool ok = (ferror(f) == 0) && total > 0;
    fclose(f);
    if (!ok) {
        return false;
    }
    *out_size = total;
    *out_crc = crc ^ 0xFFFFFFFFu;
    return true;
}

static bool verify_volume_file(const char *path, uint32_t expected_size, uint32_t expected_crc)
{
    struct lfs_info info;
    if (lfs_stat(&s_lfs, path, &info) != 0 || info.type != LFS_TYPE_REG) {
        return false;
    }
    if (info.size != expected_size) {
        return false;
    }
#if CONFIG_FONT_STORAGE_VERIFY_ON_BOOT
    uint32_t crc = 0;
    if (!volume_file_crc32(path, expected_size, &crc)) {
        return false;
    }
    return crc == expected_crc;
#else
    (void)expected_crc;
    return true;
#endif
}

/* ---------- manifest ---------- */

static void manifest_clear(void)
{
    s_entry_count = 0;
}

static int manifest_find(const char *name)
{
    for (int i = 0; i < s_entry_count; i++) {
        if (strcmp(s_entries[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static void manifest_set(const char *name, uint32_t size, uint32_t crc)
{
    int idx = manifest_find(name);
    if (idx < 0) {
        if (s_entry_count >= FONT_MAX_ENTRIES) {
            ESP_LOGW(TAG, "manifest full, ignoring %s", name);
            return;
        }
        idx = s_entry_count++;
        snprintf(s_entries[idx].name, sizeof(s_entries[idx].name), "%s", name);
    }
    s_entries[idx].size = size;
    s_entries[idx].crc32 = crc;
}

static bool manifest_load(const asset_set_t *set)
{
    manifest_clear();
    char manifest_path[FONT_PATH_MAX];
    snprintf(manifest_path, sizeof(manifest_path), "%s/" MANIFEST_NAME, set->dst_dir);
    lfs_file_t f;
    struct lfs_file_config cfg = {
        .buffer = s_meta_cache,
    };
    if (lfs_file_opencfg(&s_lfs, &f, manifest_path, LFS_O_RDONLY, &cfg) != 0) {
        return false;
    }
    lfs_ssize_t n = lfs_file_read(&s_lfs, &f, s_manifest_buf, sizeof(s_manifest_buf) - 1);
    lfs_file_close(&s_lfs, &f);
    if (n <= 0) {
        return false;
    }
    s_manifest_buf[n] = '\0';

    const size_t magic_len = strlen(MANIFEST_MAGIC);
    if (strncmp(s_manifest_buf, MANIFEST_MAGIC " ", magic_len + 1) != 0) {
        ESP_LOGW(TAG, "manifest has unknown format");
        return false;
    }
    char *nl = strchr(s_manifest_buf, '\n');
    if (nl == NULL) {
        return false;
    }
    int version = atoi(s_manifest_buf + magic_len + 1);
    if (version != FONT_STORAGE_MANIFEST_VERSION) {
        ESP_LOGW(TAG, "manifest version %d != %d", version, FONT_STORAGE_MANIFEST_VERSION);
        return false;
    }

    char *line = nl + 1;
    while (*line != '\0') {
        char *eol = strchr(line, '\n');
        if (eol != NULL) {
            *eol = '\0';
        }
        char name[FONT_NAME_MAX];
        unsigned size = 0;
        unsigned crc = 0;
        if (sscanf(line, "%31s %u %x", name, &size, &crc) == 3) {
            manifest_set(name, (uint32_t)size, (uint32_t)crc);
        }
        if (eol == NULL) {
            break;
        }
        line = eol + 1;
    }
    return s_entry_count > 0;
}

/* Writes the manifest through a temporary file and an atomic rename, so a power
 * loss leaves either the previous or the new manifest, never a mix. */
static esp_err_t manifest_save(const asset_set_t *set)
{
    char manifest_path[FONT_PATH_MAX];
    char manifest_tmp_path[FONT_PATH_MAX];
    snprintf(manifest_path, sizeof(manifest_path), "%s/" MANIFEST_NAME, set->dst_dir);
    snprintf(manifest_tmp_path, sizeof(manifest_tmp_path), "%s/" MANIFEST_TMP_NAME, set->dst_dir);

    size_t used = 0;
    int n = snprintf(s_manifest_buf, sizeof(s_manifest_buf), "%s %d\n", MANIFEST_MAGIC, FONT_STORAGE_MANIFEST_VERSION);
    if (n <= 0 || (size_t)n >= sizeof(s_manifest_buf)) {
        return ESP_FAIL;
    }
    used = (size_t)n;
    for (int i = 0; i < s_entry_count; i++) {
        n = snprintf(s_manifest_buf + used, sizeof(s_manifest_buf) - used, "%s %u %08" PRIX32 "\n", s_entries[i].name,
                     (unsigned)s_entries[i].size, s_entries[i].crc32);
        if (n <= 0 || used + (size_t)n >= sizeof(s_manifest_buf)) {
            ESP_LOGE(TAG, "manifest buffer overflow");
            return ESP_FAIL;
        }
        used += (size_t)n;
    }

    lfs_file_t f;
    struct lfs_file_config cfg = {
        .buffer = s_meta_cache,
    };
    if (lfs_file_opencfg(&s_lfs, &f, manifest_tmp_path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &cfg) != 0) {
        ESP_LOGE(TAG, "create %s failed", manifest_tmp_path);
        return ESP_FAIL;
    }
    lfs_ssize_t w = lfs_file_write(&s_lfs, &f, s_manifest_buf, (lfs_size_t)used);
    lfs_file_close(&s_lfs, &f);
    if (w != (lfs_ssize_t)used) {
        ESP_LOGE(TAG, "write %s failed (%d/%u)", manifest_tmp_path, (int)w, (unsigned)used);
        lfs_remove(&s_lfs, manifest_tmp_path);
        return ESP_FAIL;
    }
    if (lfs_rename(&s_lfs, manifest_tmp_path, manifest_path) != 0) {
        ESP_LOGE(TAG, "rename %s failed", manifest_path);
        lfs_remove(&s_lfs, manifest_tmp_path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* Removes temporary files left behind by a power loss during an update. */
static void cleanup_temp_files(const asset_set_t *set)
{
    lfs_dir_t dir;
    if (lfs_dir_open(&s_lfs, &dir, set->dst_dir) != 0) {
        return;
    }
    struct lfs_info info;
    while (lfs_dir_read(&s_lfs, &dir, &info) > 0) {
        size_t n = strlen(info.name);
        if (info.type == LFS_TYPE_REG && n > 4 && strcmp(info.name + n - 4, ".tmp") == 0) {
            char path[FONT_PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", set->dst_dir, info.name);
            if (lfs_remove(&s_lfs, path) == 0) {
                ESP_LOGW(TAG, "removed temporary file %s left by an interrupted update", info.name);
            }
        }
    }
    lfs_dir_close(&s_lfs, &dir);
}

/* ---------- provisioning ---------- */

/* Copies one asset file to the W25Q128 through a temporary name. The new content
 * is CRC-verified by reading it back and only then atomically renamed over the
 * destination file. Any failure (space, transfer, flash write, power loss)
 * leaves the previous file untouched. */
static esp_err_t provision_file(const asset_set_t *set, const char *name, const char *src_path,
                                uint32_t expected_size, uint32_t expected_crc)
{
    char tmp_path[FONT_PATH_MAX];
    char dst_path[FONT_PATH_MAX];
    snprintf(tmp_path, sizeof(tmp_path), "%s/%s.tmp", set->dst_dir, name);
    snprintf(dst_path, sizeof(dst_path), "%s/%s", set->dst_dir, name);

    uint32_t free_bytes = fs_free_bytes_unlocked();
    uint32_t need = expected_size + FS_SPACE_MARGIN_BLOCKS * FS_BLOCK_SIZE;
    if (free_bytes < need) {
        /* Not enough room for a second copy next to an already provisioned file
         * (the full Unicode font set takes 8 MB, i.e. almost all of the 8 MB
         * W25Q64 volume of the previous board revision; the 16 MB W25Q128 has
         * ample space). Replace the stored copy in place instead: if power is
         * lost between the remove and the rename, the next boot sees that the
         * flash no longer holds the manifest CRC and re-provisions the file from
         * the source. */
        struct lfs_info info;
        if (lfs_stat(&s_lfs, dst_path, &info) == 0 && info.type == LFS_TYPE_REG) {
            ESP_LOGW(TAG, "free %u bytes < %u bytes needed for %s, replacing the stored copy in place",
                     (unsigned)free_bytes, (unsigned)need, name);
            if (lfs_remove(&s_lfs, dst_path) != 0) {
                ESP_LOGE(TAG, "cannot remove the stored copy of %s", name);
                return ESP_ERR_NO_MEM;
            }
            free_bytes = fs_free_bytes_unlocked();
        }
        if (free_bytes < need) {
            ESP_LOGE(TAG, "not enough space on W25Q128 for %s: need %u bytes, free %u bytes", name, (unsigned)need,
                     (unsigned)free_bytes);
            return ESP_ERR_NO_MEM;
        }
    }

    FILE *in = fopen(src_path, "rb");
    if (in == NULL) {
        ESP_LOGE(TAG, "open asset source %s failed", src_path);
        return ESP_FAIL;
    }
    lfs_file_t out;
    struct lfs_file_config cfg = {
        .buffer = s_meta_cache,
    };
    if (lfs_file_opencfg(&s_lfs, &out, tmp_path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &cfg) != 0) {
        ESP_LOGE(TAG, "create %s failed", tmp_path);
        fclose(in);
        return ESP_FAIL;
    }

    uint32_t crc = 0xFFFFFFFFu;
    uint32_t total = 0;
    uint32_t chunks = 0;
    esp_err_t err = ESP_OK;
    for (;;) {
        size_t n = fread(s_stream_buf, 1, sizeof(s_stream_buf), in);
        if (n == 0) {
            break;
        }
        crc = crc32_update(crc, s_stream_buf, n);
        lfs_ssize_t w = lfs_file_write(&s_lfs, &out, s_stream_buf, (lfs_size_t)n);
        if (w != (lfs_ssize_t)n) {
            ESP_LOGE(TAG, "write %s failed (%d of %u bytes)", tmp_path, (int)w, (unsigned)n);
            err = ESP_FAIL;
            break;
        }
        total += (uint32_t)n;
        yield_between_chunks(++chunks);
    }
    if (err == ESP_OK && ferror(in) != 0) {
        ESP_LOGE(TAG, "read error on %s", src_path);
        err = ESP_FAIL;
    }
    fclose(in);
    lfs_file_close(&s_lfs, &out);
    crc ^= 0xFFFFFFFFu;

    if (err == ESP_OK && (total != expected_size || crc != expected_crc)) {
        ESP_LOGE(TAG, "%s changed while copying (size %u vs %u, crc %08" PRIX32 " vs %08" PRIX32 ")", name,
                 (unsigned)total, (unsigned)expected_size, crc, expected_crc);
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        /* Read back what actually landed in the W25Q128 to catch program errors. */
        uint32_t readback_crc = 0;
        if (!volume_file_crc32(tmp_path, total, &readback_crc) || readback_crc != expected_crc) {
            ESP_LOGE(TAG, "read-back CRC mismatch for %s on W25Q128 (%08" PRIX32 ", expected %08" PRIX32 ")", name,
                     readback_crc, expected_crc);
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK) {
        /* Atomically replace the previous font file. */
        if (lfs_rename(&s_lfs, tmp_path, dst_path) != 0) {
            ESP_LOGE(TAG, "rename %s -> %s failed", tmp_path, dst_path);
            err = ESP_FAIL;
        }
    }
    if (err != ESP_OK) {
        lfs_remove(&s_lfs, tmp_path);
    } else {
        ESP_LOGI(TAG, "asset %s provisioned: %u bytes, crc 0x%08" PRIX32, name, (unsigned)total, expected_crc);
    }
    return err;
}

/* Verifies every file of one asset set in the internal resource image against
 * the manifest of that set (size + CRC32) and provisions anything missing,
 * outdated or damaged. */
static esp_err_t verify_set_unlocked(asset_set_t *set)
{
    int64_t t0 = esp_timer_get_time();

    int mkdir_err = lfs_mkdir(&s_lfs, set->dst_dir);
    if (mkdir_err != 0 && mkdir_err != LFS_ERR_EXIST) {
        ESP_LOGE(TAG, "cannot create %s (%d)", set->dst_dir, mkdir_err);
    }

    cleanup_temp_files(set);

    bool manifest_ok = manifest_load(set);
    bool manifest_changed = !manifest_ok;
    if (!manifest_ok) {
        ESP_LOGW(TAG, "%s manifest missing or invalid, rebuilding it", set->dst_dir);
    }

    int checked = 0;
    int copied = 0;
    int failed = 0;

    DIR *dir = opendir(set->src_dir);
    if (dir != NULL) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (!is_asset_name(ent->d_name, set->suffix)) {
                continue;
            }
            checked++;
            char src[128];
            char dst[FONT_PATH_MAX];
            snprintf(src, sizeof(src), "%s/%s", set->src_dir, ent->d_name);
            snprintf(dst, sizeof(dst), "%s/%s", set->dst_dir, ent->d_name);

            uint32_t src_size = 0;
            uint32_t src_crc = 0;
            if (!source_fingerprint(src, &src_size, &src_crc)) {
                ESP_LOGE(TAG, "cannot read asset source %s", src);
                failed++;
                continue;
            }

            int idx = manifest_find(ent->d_name);
            if (manifest_ok && idx >= 0 && s_entries[idx].size == src_size && s_entries[idx].crc32 == src_crc) {
                if (verify_volume_file(dst, src_size, src_crc)) {
                    continue;
                }
                ESP_LOGW(TAG, "%s on W25Q128 failed verification, repairing", ent->d_name);
            } else if (manifest_ok) {
                ESP_LOGI(TAG, "%s differs from the stored copy, updating", ent->d_name);
            }

            if (provision_file(set, ent->d_name, src, src_size, src_crc) == ESP_OK) {
                manifest_set(ent->d_name, src_size, src_crc);
                manifest_changed = true;
                copied++;
            } else {
                ESP_LOGE(TAG, "provisioning %s failed", ent->d_name);
                failed++;
            }
        }
        closedir(dir);
    } else {
        ESP_LOGW(TAG, "no provisioning source at %s", set->src_dir);
    }

    if (manifest_changed && s_entry_count > 0) {
        if (manifest_save(set) == ESP_OK) {
            manifest_ok = true;
        } else {
            ESP_LOGE(TAG, "saving the %s manifest failed", set->dst_dir);
        }
    }
    set->entries = s_entry_count;

    ESP_LOGI(TAG, "%s check: %d source file(s), %d provisioned, %d failed, manifest=%s (%lld ms)", set->dst_dir,
             checked, copied, failed, manifest_ok ? "ok" : "invalid",
             (long long)((esp_timer_get_time() - t0) / 1000));
    return (failed == 0) ? ESP_OK : ESP_FAIL;
}

static esp_err_t verify_and_repair_unlocked(void)
{
    esp_err_t result = ESP_OK;
    for (int i = 0; i < ASSET_SET_COUNT; i++) {
        if (verify_set_unlocked(&s_asset_sets[i]) != ESP_OK) {
            result = ESP_FAIL;
        }
    }
    return result;
}

/* ---------- public API ---------- */

esp_err_t font_storage_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    esp_err_t err = board_w25q128_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "W25Q128 init failed: %s", esp_err_to_name(err));
        return err;
    }
    s_flash = board_w25q128_flash();
    uint32_t flash_size = board_w25q128_size();
    if (s_flash == NULL || flash_size < FS_BLOCK_SIZE) {
        return ESP_ERR_NOT_FOUND;
    }

    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.read = fs_read;
    s_cfg.prog = fs_prog;
    s_cfg.erase = fs_erase;
    s_cfg.sync = fs_sync;
    s_cfg.read_size = FS_READ_SIZE;
    s_cfg.prog_size = FS_PROG_SIZE;
    s_cfg.block_size = FS_BLOCK_SIZE;
    s_cfg.block_count = flash_size / FS_BLOCK_SIZE;
    s_cfg.block_cycles = FS_BLOCK_CYCLES;
    s_cfg.cache_size = FONT_STORAGE_LFS_CACHE_SIZE;
    s_cfg.lookahead_size = FONT_STORAGE_LFS_LOOKAHEAD_SIZE;
    s_cfg.read_buffer = s_lfs_read_cache;
    s_cfg.prog_buffer = s_lfs_prog_cache;
    s_cfg.lookahead_buffer = s_lfs_lookahead;

    /* Mount; retry once, then recover by formatting the volume. The fonts are
     * restored afterwards from the internal resource image by the provisioning
     * step below, so a corrupted filesystem is never fatal. */
    int lerr = lfs_mount(&s_lfs, &s_cfg);
    if (lerr != 0) {
        ESP_LOGW(TAG, "LittleFS mount failed (%d), retrying", lerr);
        vTaskDelay(pdMS_TO_TICKS(10));
        lerr = lfs_mount(&s_lfs, &s_cfg);
    }
    if (lerr != 0) {
        /* Also the normal path after the W25Q64 -> W25Q128 change: a volume
         * formatted for another chip capacity is rejected by lfs_mount(), the
         * new volume is formatted for the full chip size and all files are
         * provisioned again from the internal resource image below. */
        ESP_LOGW(TAG, "LittleFS mount failed (%d), formatting the W25Q128 volume (%" PRIu32
                 " KB) to recover", lerr, (uint32_t)(s_cfg.block_count * FS_BLOCK_SIZE / 1024));
        lerr = lfs_format(&s_lfs, &s_cfg);
        if (lerr == 0) {
            lerr = lfs_mount(&s_lfs, &s_cfg);
        }
    }
    if (lerr != 0) {
        ESP_LOGE(TAG, "LittleFS unavailable on W25Q128 (%d)", lerr);
        return ESP_FAIL;
    }

    s_lock = xSemaphoreCreateRecursiveMutex();
    s_ready = true;

    lock();
    esp_err_t verr = verify_and_repair_unlocked();
    lfs_ssize_t used_blocks = lfs_fs_size(&s_lfs);
    unlock();

    uint32_t total_bytes = s_cfg.block_count * FS_BLOCK_SIZE;
    uint32_t used_bytes = (used_blocks > 0) ? (uint32_t)used_blocks * FS_BLOCK_SIZE : 0;
    uint32_t free_bytes = (total_bytes > used_bytes) ? total_bytes - used_bytes : 0;
    if (verr != ESP_OK) {
        ESP_LOGW(TAG, "font verification reported errors; some glyphs may be unavailable");
    }
    ESP_LOGI(TAG,
             "font storage ready: W25Q128 LittleFS %" PRIu32 " KB (%u blocks x %u B), used %" PRIu32 " KB, free %" PRIu32
             " KB, manifest v%d (%d font files, %d weather animations); buffers: lfs %uB x2 + %uB lookahead, file %uB x%d "
             "(no font cache in RAM)",
             total_bytes / 1024, (unsigned)(flash_size / FS_BLOCK_SIZE), (unsigned)FS_BLOCK_SIZE, used_bytes / 1024,
             free_bytes / 1024, FONT_STORAGE_MANIFEST_VERSION, s_asset_sets[0].entries,
             (ASSET_SET_COUNT > 1) ? s_asset_sets[1].entries : 0, (unsigned)FONT_STORAGE_LFS_CACHE_SIZE,
             (unsigned)FONT_STORAGE_LFS_LOOKAHEAD_SIZE, (unsigned)FONT_STORAGE_FILE_CACHE_SIZE, FONT_STORAGE_MAX_FILES);
    return ESP_OK;
}

bool font_storage_is_ready(void)
{
    return s_ready;
}

uint32_t font_storage_total_bytes(void)
{
    return s_ready ? (uint32_t)(s_cfg.block_count * FS_BLOCK_SIZE) : 0;
}

uint32_t font_storage_used_bytes(void)
{
    if (!s_ready) {
        return 0;
    }
    lock();
    lfs_ssize_t blocks = lfs_fs_size(&s_lfs);
    unlock();
    return (blocks > 0) ? (uint32_t)blocks * FS_BLOCK_SIZE : 0;
}

uint32_t font_storage_free_bytes(void)
{
    if (!s_ready) {
        return 0;
    }
    lock();
    uint32_t free_bytes = fs_free_bytes_unlocked();
    unlock();
    return free_bytes;
}

esp_err_t font_storage_verify_and_repair(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    esp_err_t err = verify_and_repair_unlocked();
    unlock();
    return err;
}

/* Writes (or replaces) a raw asset file on the W25Q128 volume, for assets that
 * are kept on the external flash next to the fonts (e.g. the Bluetooth
 * notification tone in /audio). The data goes to a temporary file first, is
 * read back to catch flash program errors and is then renamed into place, so
 * an interrupted transfer never leaves a half written file behind. */
esp_err_t font_storage_write_file(const char *path, const uint8_t *data, size_t len)
{
    if (!s_ready || path == NULL || path[0] == '\0' || (data == NULL && len > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(path) + 5 >= FONT_PATH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    lock();
    esp_err_t err = ESP_FAIL;
    char tmp_path[FONT_PATH_MAX];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

    /* Make sure the parent directory exists (e.g. /audio). */
    char dir[FONT_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash != NULL && slash != dir) {
        *slash = '\0';
        lfs_mkdir(&s_lfs, dir);
    }

    struct lfs_info info;
    if (lfs_stat(&s_lfs, path, &info) == 0 && info.type == LFS_TYPE_REG) {
        if (lfs_remove(&s_lfs, path) != 0) {
            ESP_LOGE(TAG, "cannot remove %s", path);
            goto out;
        }
    }
    if (lfs_remove(&s_lfs, tmp_path) == 0) {
        ESP_LOGD(TAG, "removed a stale %s", tmp_path);
    }

    lfs_file_t out;
    struct lfs_file_config cfg = {
        .buffer = s_meta_cache,
    };
    if (lfs_file_opencfg(&s_lfs, &out, tmp_path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &cfg) != 0) {
        ESP_LOGE(TAG, "create %s failed", tmp_path);
        goto out;
    }

    size_t done = 0;
    err = ESP_OK;
    while (done < len) {
        lfs_ssize_t w = lfs_file_write(&s_lfs, &out, data + done, (lfs_size_t)(len - done));
        if (w <= 0) {
            ESP_LOGE(TAG, "write %s failed (%d at %u of %u bytes)", tmp_path, (int)w, (unsigned)done,
                     (unsigned)len);
            err = ESP_FAIL;
            break;
        }
        done += (size_t)w;
    }
    lfs_file_close(&s_lfs, &out);

    /* Read the file back: catches flash program errors before the rename. */
    if (err == ESP_OK) {
        uint32_t readback_crc = 0;
        uint32_t want_crc = crc32_update(0xFFFFFFFFu, data, len) ^ 0xFFFFFFFFu;
        if (!volume_file_crc32(tmp_path, (uint32_t)len, &readback_crc) || readback_crc != want_crc) {
            ESP_LOGE(TAG, "read-back CRC mismatch for %s (%08" PRIX32 ", expected %08" PRIX32 ")", path, readback_crc,
                     want_crc);
            err = ESP_FAIL;
        }
    }

    if (err == ESP_OK) {
        if (lfs_rename(&s_lfs, tmp_path, path) != 0) {
            ESP_LOGE(TAG, "rename %s -> %s failed", tmp_path, path);
            err = ESP_FAIL;
        }
    }
    if (err != ESP_OK) {
        lfs_remove(&s_lfs, tmp_path);
    } else {
        ESP_LOGI(TAG, "asset %s written to the W25Q128: %u bytes", path, (unsigned)len);
    }
out:
    unlock();
    return err;
}

font_storage_file_t *font_storage_open(const char *path)
{
    if (!s_ready || path == NULL || path[0] == '\0') {
        return NULL;
    }
    lock();
    for (int i = 0; i < FONT_STORAGE_MAX_FILES; i++) {
        struct font_storage_file *slot = &s_files[i];
        if (slot->used) {
            continue;
        }
        memset(&slot->cfg, 0, sizeof(slot->cfg));
        slot->cfg.buffer = slot->cache;
        int lerr = lfs_file_opencfg(&s_lfs, &slot->lfs_file, path, LFS_O_RDONLY, &slot->cfg);
        if (lerr != 0) {
            ESP_LOGW(TAG, "open %s on W25Q128 failed: %d", path, lerr);
            unlock();
            return NULL;
        }
        snprintf(slot->path, sizeof(slot->path), "%s", path);
        slot->used = true;
        unlock();
        return slot;
    }
    unlock();
    ESP_LOGE(TAG, "no free font file handles (max %d)", FONT_STORAGE_MAX_FILES);
    return NULL;
}

size_t font_storage_read(font_storage_file_t *file, void *buf, size_t len)
{
    if (file == NULL || !file->used || buf == NULL || len == 0) {
        return 0;
    }
    lock();
    lfs_ssize_t r = lfs_file_read(&s_lfs, &file->lfs_file, buf, (lfs_size_t)len);
    unlock();
    if (r < 0) {
        ESP_LOGE(TAG, "read %s failed: %d", file->path, (int)r);
        return 0;
    }
    return (size_t)r;
}

bool font_storage_seek(font_storage_file_t *file, int32_t offset, font_storage_seek_origin_t origin)
{
    if (file == NULL || !file->used) {
        return false;
    }
    int whence = LFS_SEEK_SET;
    if (origin == FONT_STORAGE_SEEK_CUR) {
        whence = LFS_SEEK_CUR;
    } else if (origin == FONT_STORAGE_SEEK_END) {
        whence = LFS_SEEK_END;
    }
    lock();
    lfs_soff_t pos = lfs_file_seek(&s_lfs, &file->lfs_file, (lfs_soff_t)offset, whence);
    unlock();
    return pos >= 0;
}

size_t font_storage_tell(font_storage_file_t *file)
{
    if (file == NULL || !file->used) {
        return 0;
    }
    lock();
    lfs_soff_t pos = lfs_file_tell(&s_lfs, &file->lfs_file);
    unlock();
    return (pos > 0) ? (size_t)pos : 0;
}

size_t font_storage_size(font_storage_file_t *file)
{
    if (file == NULL || !file->used) {
        return 0;
    }
    lock();
    lfs_soff_t size = lfs_file_size(&s_lfs, &file->lfs_file);
    unlock();
    return (size > 0) ? (size_t)size : 0;
}

void font_storage_close(font_storage_file_t *file)
{
    if (file == NULL || !file->used) {
        return;
    }
    lock();
    lfs_file_close(&s_lfs, &file->lfs_file);
    file->used = false;
    unlock();
}
