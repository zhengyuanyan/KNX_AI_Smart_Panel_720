#pragma once
/* Minimal Arduino API compatibility layer for ESP-IDF.
 * Allows the vendored OpenKNX/knx and OpenKNX/tpuart libraries to be compiled
 * outside the Arduino framework. Only the small subset used by those
 * libraries is declared here; the implementations live in src/arduino_shim.cpp.
 * Note: C++ linkage on purpose, to match the declarations in knx/bits.h. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------- timing ---------------- */
uint32_t millis(void);
uint32_t micros(void);
void delay(uint32_t ms);
void delayMicroseconds(unsigned int us);

/* ---------------- digital IO ---------------- */
void pinMode(uint32_t pin, uint32_t mode);
void digitalWrite(uint32_t pin, uint32_t val);
uint32_t digitalRead(uint32_t pin);

typedef void (*voidFuncPtr)(void);
void attachInterrupt(uint32_t pin, voidFuncPtr callback, uint32_t mode);
