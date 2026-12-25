/*
 * Vibration feedback (振动) of the ESP32-P4 panel: a DRV2605 haptic driver
 * (espp/drv2605) on the codec control bus.
 *
 * Wiring (Kconfig, components/haptic/Kconfig.projbuild):
 *   I2C:  SDA = GPIO19, SCL = GPIO18 (shared with the ES8389, address 0x5A)
 *   EN:   GPIO12, high = driver enabled
 *
 * The settings sheet (触控感知 card) owns what this driver does: the 振动
 * switch, the 振动强度 slider (0..100 %, mapped onto the DRV2605 RATEDV /
 * CLAMPV registers) and the 振动效果 / 振动电机 (ECM or LRA) dialogs. All of it
 * is kept in NVS (namespace "panel", keys haptic_on / haptic_int / haptic_eff
 * / haptic_motor) by a small internal RAM task, because the LVGL task that
 * calls the setters runs from a PSRAM stack and must never touch the flash.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HAPTIC_MOTOR_ECM = 0, /* eccentric rotating mass (ERM in the datasheet) */
    HAPTIC_MOTOR_LRA = 1, /* linear resonant actuator */
} haptic_motor_t;

/* Brings up the enable pin, the DRV2605 and the NVS writer. Idempotent. */
esp_err_t haptic_init(void);
/* True while a DRV2605 answers on the bus (an absent motor is not an error:
 * the panel simply never vibrates). */
bool haptic_is_ready(void);

/* 振动 switch. Off powers the driver down (EN low) and ignores haptic_play(). */
void haptic_set_enabled(bool on);
bool haptic_enabled(void);

/* 振动强度 0..100 % (0 = no vibration). */
void haptic_set_intensity(uint8_t percent);
uint8_t haptic_intensity(void);

/* 振动电机: ECM (default) or LRA; changing it reconfigures the DRV2605. */
void haptic_set_motor(haptic_motor_t motor);
haptic_motor_t haptic_motor(void);
const char *haptic_motor_name(haptic_motor_t motor);

/* 振动效果: one of the preset waveforms of the DRV2605 ROM library. */
int haptic_effect_count(void);
const char *haptic_effect_name(int index);
int haptic_effect_index(void);
void haptic_set_effect(int index);

/* Plays the selected effect once. Never blocks and never stacks: a call while
 * a waveform is still running is dropped. */
void haptic_play(void);

#ifdef __cplusplus
}
#endif
