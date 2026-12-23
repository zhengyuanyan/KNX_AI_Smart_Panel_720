#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Font storage on the external W25Q128 SPI flash (16 MB, LittleFS volume).
 * The volume size follows the capacity reported by the chip, so the fonts of
 * the 8 MB W25Q64 of the previous board revision still fit in exactly the same
 * layout (the LittleFS superblock is formatted automatically when the chip
 * capacity changes, see font_storage_init()).
 *
 * All font files (ASCII / GB2312 / GBK / Unicode binary fonts) live in the
 * LittleFS filesystem on the W25Q128. Glyph bitmaps are read from flash on
 * demand through the small bounded caches owned by this module and LittleFS;
 * there is no in-RAM font or glyph cache.
 *
 * Provisioning: on first boot (or when a font file in the internal resource
 * image differs from the stored copy) every font found in the internal
 * "/littlefs/fonts" directory is copied to the W25Q128 volume. Each file is
 * written to a temporary name, checked against the source CRC32 by reading it
 * back, and only then atomically renamed into place, so a power loss or an
 * interrupted transfer never damages the previous font file. A manifest file
 * with per-file size, CRC32 and version enables boot-time verification and
 * automatic repair. */

#define FONT_STORAGE_MAX_FILES 4

/* LittleFS working buffers (all static, fixed sizes). The lookahead bitmap
 * covers 8 blocks per byte: 512 B = the 4096 blocks (16 MB / 4 KB) of the
 * W25Q128, so the block allocator scans the whole volume in one pass. */
#define FONT_STORAGE_LFS_CACHE_SIZE      512 /* read cache + program cache, each */
#define FONT_STORAGE_LFS_LOOKAHEAD_SIZE  512
#define FONT_STORAGE_FILE_CACHE_SIZE     2048 /* per open font file read-ahead */
#define FONT_STORAGE_COPY_CHUNK_SIZE     1024 /* provisioning / verification stream */
#define FONT_STORAGE_MANIFEST_VERSION    1

esp_err_t font_storage_init(void);
bool font_storage_is_ready(void);
uint32_t font_storage_total_bytes(void);
uint32_t font_storage_used_bytes(void);
uint32_t font_storage_free_bytes(void);

/* Re-verifies every font file against the manifest (size + CRC32) and
 * re-provisions missing or damaged files from the internal resource image.
 * Safe to call at runtime (for example from a future USB font-update command
 * handler) and after any interrupted transfer. */
esp_err_t font_storage_verify_and_repair(void);

typedef struct font_storage_file font_storage_file_t;

typedef enum {
    FONT_STORAGE_SEEK_SET = 0,
    FONT_STORAGE_SEEK_CUR = 1,
    FONT_STORAGE_SEEK_END = 2,
} font_storage_seek_origin_t;

/* All file access is serialised by an internal mutex, so fonts can be read
 * from different tasks. Up to FONT_STORAGE_MAX_FILES fonts may be open at once. */
font_storage_file_t *font_storage_open(const char *path);
size_t font_storage_read(font_storage_file_t *file, void *buf, size_t len);
bool font_storage_seek(font_storage_file_t *file, int32_t offset, font_storage_seek_origin_t origin);
size_t font_storage_tell(font_storage_file_t *file);
size_t font_storage_size(font_storage_file_t *file);
void font_storage_close(font_storage_file_t *file);

/* Writes (or replaces) a raw asset file on the W25Q128 volume, next to the
 * fonts (e.g. "/audio/tone.wav", the Bluetooth notification tone). The data is
 * written to a temporary file, verified by reading it back and then renamed
 * into place, so an interrupted transfer never leaves a partial file. */
esp_err_t font_storage_write_file(const char *path, const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
