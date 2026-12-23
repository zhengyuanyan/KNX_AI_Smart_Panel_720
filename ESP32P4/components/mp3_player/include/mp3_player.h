/*
 * Local MP3 player: plays the *.mp3 files of the SD card through the
 * audio_manager sink (panel speaker or Bluetooth A2DP speaker).
 *
 *   mp3_player_start()  -> mounts the card, scans it, starts the player task
 *   mp3_player_toggle() -> play / pause, next/prev, seek, volume
 *   mp3_player_get_track() / position / duration / state -> UI polling
 *
 * Decoding uses espressif/esp_audio_codec (MP3 simple decoder). All buffers,
 * the track list and the task stack live in PSRAM. State changes are announced
 * with a UI_EVENT_MUSIC event. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MP3_MAX_TRACKS 64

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

esp_err_t mp3_player_start(void);
void mp3_player_refresh(void); /* rescan the card */

void mp3_player_toggle(void);
void mp3_player_play(void);
void mp3_player_pause(void);
void mp3_player_stop(void);
void mp3_player_next(void);
void mp3_player_prev(void);
void mp3_player_seek(uint32_t position_s);

void mp3_player_set_volume(uint8_t percent);
uint8_t mp3_player_volume(void);

void mp3_player_get_track(mp3_track_info_t *out);
uint32_t mp3_player_position_s(void);
uint32_t mp3_player_duration_s(void);
mp3_player_state_t mp3_player_state(void);
int mp3_player_track_count(void);
int mp3_player_track_index(void);
bool mp3_player_sd_ready(void);

#ifdef __cplusplus
}
#endif
