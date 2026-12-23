#pragma once

/* SD card folder browser of the home page music card.
 *
 * A modal on the top layer that lists the folders and *.mp3 files of the SD
 * card: tapping a folder descends into it, tapping a file makes the MP3 files
 * of its folder the playlist and plays it. The «弹出 SD 卡» button of the music
 * card unmounts and depowers the card; the browser is only available while the
 * card is mounted. */

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opens the browser at `dir` (NULL = the card root). */
void ui_music_files_open(const char *dir);
void ui_music_files_close(void);
bool ui_music_files_is_open(void);

#ifdef __cplusplus
}
#endif
