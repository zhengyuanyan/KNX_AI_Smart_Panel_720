/* Arduino API shim for the vendored OpenKNX libraries (non-Arduino build).
 * Provides millis()/micros()/delay()/GPIO helpers and the line oriented
 * print()/println() logging used by the KNX stack. */

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

#include "knx/bits.h"

static const char *TAG = "knx_stack";

uint32_t millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

uint32_t micros(void)
{
    return (uint32_t)esp_timer_get_time();
}

void delay(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

void delayMicroseconds(unsigned int us)
{
    esp_rom_delay_us(us);
}

static bool gpio_is_valid(uint32_t pin)
{
    return pin < (uint32_t)GPIO_NUM_MAX;
}

void pinMode(uint32_t pin, uint32_t mode)
{
    if (!gpio_is_valid(pin)) {
        return;
    }
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.intr_type = GPIO_INTR_DISABLE;
    switch (mode) {
    case OUTPUT:
        cfg.mode = GPIO_MODE_OUTPUT;
        break;
    case INPUT_PULLUP:
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_up_en = GPIO_PULLUP_ENABLE;
        break;
    case INPUT_PULLDOWN:
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
        break;
    default:
        cfg.mode = GPIO_MODE_INPUT;
        break;
    }
    gpio_config(&cfg);
}

void digitalWrite(uint32_t pin, uint32_t val)
{
    if (!gpio_is_valid(pin)) {
        return;
    }
    gpio_set_level((gpio_num_t)pin, val ? 1 : 0);
}

uint32_t digitalRead(uint32_t pin)
{
    if (!gpio_is_valid(pin)) {
        return 0;
    }
    return (uint32_t)gpio_get_level((gpio_num_t)pin);
}

static voidFuncPtr s_isr_handlers[GPIO_NUM_MAX];
static bool s_isr_service_installed;

static void gpio_isr_trampoline(void *arg)
{
    uint32_t pin = (uint32_t)(uintptr_t)arg;
    if (pin < (uint32_t)GPIO_NUM_MAX && s_isr_handlers[pin] != nullptr) {
        s_isr_handlers[pin]();
    }
}

void attachInterrupt(uint32_t pin, voidFuncPtr callback, uint32_t mode)
{
    if (!gpio_is_valid(pin) || callback == nullptr) {
        return;
    }
    if (!s_isr_service_installed) {
        gpio_install_isr_service(0);
        s_isr_service_installed = true;
    }
    s_isr_handlers[pin] = callback;
    gpio_set_intr_type((gpio_num_t)pin, mode == FALLING ? GPIO_INTR_NEGEDGE
                                             : mode == RISING ? GPIO_INTR_POSEDGE
                                                              : GPIO_INTR_ANYEDGE);
    gpio_isr_handler_add((gpio_num_t)pin, gpio_isr_trampoline, (void *)(uintptr_t)pin);
}

/* ---------------- print / println (declared in knx/bits.h) ---------------- */

static char s_line[256];
static size_t s_line_len;

static void knx_log_flush(void)
{
    if (s_line_len == 0) {
        return;
    }
    s_line[s_line_len] = '\0';
    ESP_LOGI(TAG, "%s", s_line);
    s_line_len = 0;
}

static void knx_log_append(const char *text)
{
    if (text == nullptr) {
        return;
    }
    while (*text != '\0') {
        if (s_line_len >= sizeof(s_line) - 1) {
            knx_log_flush();
        }
        s_line[s_line_len++] = *text++;
    }
}

static void knx_log_append_num(unsigned long long value, int base, bool negative)
{
    char buf[24];
    int pos = (int)sizeof(buf) - 1;
    buf[pos] = '\0';
    unsigned long long v = value;
    if (base < 2) {
        base = 10;
    }
    do {
        int digit = (int)(v % (unsigned long long)base);
        v /= (unsigned long long)base;
        buf[--pos] = (char)(digit < 10 ? '0' + digit : 'A' + digit - 10);
    } while (v != 0);
    if (negative) {
        buf[--pos] = '-';
    }
    knx_log_append(&buf[pos]);
}

void print(const char *s)
{
    knx_log_append(s);
}

void print(char c)
{
    char buf[2] = {c, '\0'};
    knx_log_append(buf);
}

void print(unsigned char num, int base)
{
    knx_log_append_num(num, base, false);
}

void print(int num, int base)
{
    knx_log_append_num(num < 0 ? (unsigned long long)(-(long long)num) : (unsigned long long)num, base, num < 0);
}

void print(unsigned int num, int base)
{
    knx_log_append_num(num, base, false);
}

void print(long num, int base)
{
    knx_log_append_num(num < 0 ? (unsigned long long)(-(long long)num) : (unsigned long long)num, base, num < 0);
}

void print(unsigned long num, int base)
{
    knx_log_append_num(num, base, false);
}

void print(long long num, int base)
{
    knx_log_append_num(num < 0 ? (unsigned long long)(-num) : (unsigned long long)num, base, num < 0);
}

void print(unsigned long long num, int base)
{
    knx_log_append_num(num, base, false);
}

void print(double num)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2f", num);
    knx_log_append(buf);
}

void println(const char *s)
{
    knx_log_append(s);
    knx_log_flush();
}

void println(char c)
{
    print(c);
    knx_log_flush();
}

void println(unsigned char num, int base)
{
    print(num, base);
    knx_log_flush();
}

void println(int num, int base)
{
    print(num, base);
    knx_log_flush();
}

void println(unsigned int num, int base)
{
    print(num, base);
    knx_log_flush();
}

void println(long num, int base)
{
    print(num, base);
    knx_log_flush();
}

void println(unsigned long num, int base)
{
    print(num, base);
    knx_log_flush();
}

void println(long long num, int base)
{
    print(num, base);
    knx_log_flush();
}

void println(unsigned long long num, int base)
{
    print(num, base);
    knx_log_flush();
}

void println(double num)
{
    print(num);
    knx_log_flush();
}

void println(void)
{
    knx_log_flush();
}
