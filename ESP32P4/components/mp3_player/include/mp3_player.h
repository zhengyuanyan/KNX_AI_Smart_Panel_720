/*
 * Local MP3 player: plays the *.mp3 files of the SD card through the
 * audio_manager sink (panel speaker or Bluetooth A2DP speaker).
 *
 *   mp3_player_start()   -> mounts the card, scans it, starts the player task
 *   mp3_player_toggle()  -> play / pause, next/prev, seek, volume
 *   mp3_player_list_dir() / mp3_player_open_dir() / mp3_player_play_path()
 *   -> folder browser of the music card: pick a folder or a file on the card
 *   mp3_player_eject()   -> stop, unmount and cut the card's power; the card is
 *   powered and mounted again only when it is inserted again (or
 *   mp3_player_refresh() is called)
 *   mp3_player_get_track() / position / duration / state -> UI polling
 *
 * Playback is done by the official ESP-GMF player of Espressif
 * (espressif/esp_audio_simple_player, the playback engine of ESP-ADF v3): file
 * IO + MP3 decoder + resampling to 44.1 kHz stereo 16 bit, its PCM callback
 * feeds audio_manager. All buffers, the track list and the task stacks live in
 * PSRAM. State changes are announced with a UI_EVENT_MUSIC event. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MP3_MAX_TRACKS 64
#define MP3_ROOT_DIR   "/sdcard"

typedef enum {
    MP3_STATE_STOPPED = 0, /* nothing loaded / playback finished */
    MP3_STATE_PLAYING,
    MP3_STATE_PAUSED,
} mp3_player_state_t;

typedef struct {
    char title[80];  /* UTF-8, ID3 title or file name */
    char artist[48]; /* UTF-8, ID3 artist (may be empty) */
    char path[128];  /* full path on the SD card */
    uint32_t duration_s;
} mp3_track_info_t;

/* One entry of a directory listing on the card (folder or MP3 file). */
typedef struct {
    char name[64]; /* file / folder name, UTF-8 */
    char path[128];
    bool is_dir;
} mp3_entry_t;

esp_err_t mp3_player_start(void);
void mp3_player_refresh(void); /* remount the card (also clears a pending eject) */

void mp3_player_toggle(void);
void mp3_player_play(void);
void mp3_player_pause(void);
void mp3_player_stop(void);
void mp3_player_next(void);
void mp3_player_prev(void);
void mp3_player_seek(uint32_t position_s);

/* Folder browser support: lists the sub folders and *.mp3 files of `dir`
 * (folders first, both sorted by name). Runs on the caller's task, so it must
 * only be used while the card is mounted. */
int mp3_player_list_dir(const char *dir, mp3_entry_t *out, int max);

/* Makes the MP3 files of `dir` the playlist and starts playing from the first
 * one. The command is queued to the player task. */
void mp3_player_open_dir(const char *dir);
/* Makes the MP3 files of the file's folder the playlist and plays that file. */
void mp3_player_play_path(const char *path);

/* Ejects the card: stops playback, unmounts the filesystem and switches the
 * card's power rail off. The card is only powered again when it is inserted
 * again (or mp3_player_refresh() is called). */
void mp3_player_eject(void);

/* Directory the current playlist was scanned from ("/sdcard", "/sdcard/mp3" ...). */
const char *mp3_player_current_dir(void);

/* Volume lives in audio_manager (0..100, persisted in NVS), so the level set in
 * the music card is restored after a reboot. */
void mp3_player_set_volume(uint8_t percent);
uint8_t mp3_player_volume(void);

void mp3_player_get_track(mp3_track_info_t *out);
uint32_t mp3_player_position_s(void);
uint32_t mp3_player_duration_s(void);
mp3_player_state_t mp3_player_state(void);
int mp3_player_track_count(void);
int mp3_player_track_index(void);
bool mp3_player_sd_ready(void);
/* True while a card is in the slot (card detect pin), mounted or not. */
bool mp3_player_sd_present(void);
/* True after 弹出SD卡 until the card is re-inserted or 文件夹 remounts it. */
bool mp3_player_sd_ejected(void);

/* Formats the card (FAT32, everything on it is erased). Queued to the player
 * task: it blocks there for as long as the format takes, the UI polls
 * mp3_player_format_state() and shows the result. */
typedef enum {
    MP3_FORMAT_IDLE = 0,
    MP3_FORMAT_BUSY,
    MP3_FORMAT_DONE,
    MP3_FORMAT_FAILED,
} mp3_format_state_t;

void mp3_player_format(void);
mp3_format_state_t mp3_player_format_state(void);
/* Forgets the DONE / FAILED result once the UI has shown it. */
void mp3_player_format_clear(void);

#ifdef __cplusplus
}
#endif
