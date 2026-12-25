/*
 * ESP32-PICO-D4 co-processor firmware for the ESP32-P4 smart panel.
 *
 *   * Wi-Fi for the ESP32-P4 through ESP-Hosted over SDIO (fixed ESP32 SDIO
 *     slave pins: CLK=14, CMD=15, D0=2, D1=4, D2=12, D3=13).
 *   * Bluetooth controller (Classic + BLE) for the ESP32-P4 through ESP-Hosted
 *     (HCI over VHCI). The Bluetooth host stack - Bluedroid, A2DP source - runs
 *     on the ESP32-P4, not here.
 *
 * The ESP32-P4 owns this chip's EN pin (GPIO27): it keeps EN low (chip held
 * off) while Wi-Fi and Bluetooth are both switched off and resets/powers the
 * chip up when one of them is switched on, so this firmware just boots, waits
 * for the host and serves it. `poweroff` on the serial console drops the chip
 * into deep sleep (~10 uA) until the host pulses EN again.
 *
 * The ESP-Hosted co-processor side is started automatically before app_main()
 * (CONFIG_ESP_HOSTED_AUTO_CALL_INIT_BEFORE_APP_MAIN), so this file only
 * initialises NVS and the console task.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "sdkconfig.h"


static const char *TAG = "cp_main";

/* Reported at every boot: tells a normal start (power-on/reset from the host
 * EN line) apart from a brownout or watchdog restart. */
static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:
        return "power-on (host EN pulse)";
    case ESP_RST_EXT:
        return "external pin";
    case ESP_RST_SW:
        return "software restart";
    case ESP_RST_PANIC:
        return "exception/panic";
    case ESP_RST_INT_WDT:
        return "interrupt watchdog";
    case ESP_RST_TASK_WDT:
        return "task watchdog";
    case ESP_RST_WDT:
        return "other watchdog";
    case ESP_RST_DEEPSLEEP:
        return "deep sleep wake";
    case ESP_RST_BROWNOUT:
        return "brownout (power supply too weak)";
    case ESP_RST_SDIO:
        return "SDIO";
    default:
        return "unknown";
    }
}

static void power_down(const char *why)
{
    printf("powering down (%s): deep sleep, wake = host EN reset\n", why);
    fflush(stdout);
    ESP_LOGI(TAG, "entering deep sleep (%s), wake-up = EN reset from the ESP32-P4", why);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_deep_sleep_start();
}

static void print_help(void)
{
    printf("\n"
           "commands:\n"
           "  status    free heap\n"
           "  poweroff  enter deep sleep (~10 uA); the host wakes this chip by\n"
           "            pulsing its EN pin (ESP32-P4 GPIO27)\n"
           "  help      this help\n");
    fflush(stdout);
}

static void handle_command(char *line)
{
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    if (*line == '\0') {
        return;
    }

    if (strcmp(line, "help") == 0 || strcmp(line, "?") == 0) {
        print_help();
    } else if (strcmp(line, "status") == 0) {
        printf("free heap  : %u bytes\n", (unsigned)esp_get_free_heap_size());
        fflush(stdout);
    } else if (strcmp(line, "poweroff") == 0 || strcmp(line, "sleep") == 0) {
        power_down("console command");
    } else {
        printf("unknown command, type 'help'\n");
        fflush(stdout);
    }
}

/* Reads one byte at a time from the UART console: serial monitors end a line
 * with CR, LF or CR+LF depending on the terminal, so both CR and LF terminate
 * the command and the LF of a CR+LF pair is ignored. Characters are echoed
 * back, and the task never exits on EOF (a console that is not attached yet
 * must not kill the command shell). */
static void console_task(void *arg)
{
    (void)arg;
    char line[96];
    size_t len = 0;

    print_help();
    printf("cp> ");
    fflush(stdout);

    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (len == 0) {
                continue; /* blank Enter or the LF half of a CR+LF pair */
            }
            line[len] = '\0';
            len = 0;
            printf("\n");
            handle_command(line);
            printf("cp> ");
            fflush(stdout);
            continue;
        }
        if (c == 0x08 || c == 0x7F) { /* backspace / delete */
            if (len > 0) {
                len--;
                printf("\b \b");
                fflush(stdout);
            }
            continue;
        }
        if (c < 0x20 || c > 0x7E) { /* ignore control and 8-bit characters */
            continue;
        }
        if (len + 1 < sizeof(line)) {
            line[len++] = (char)c;
            fputc(c, stdout); /* echo what was typed */
            fflush(stdout);
        }
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "reset reason: %s", reset_reason_name(esp_reset_reason()));

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI(TAG, "ESP32-PICO-D4 co-processor starting: Wi-Fi + Bluetooth controller for the ESP32-P4 (ESP-Hosted, SDIO)");

    /* A/B OTA (partitions.csv: ota_0 / ota_1 + otadata). An image written over
     * the ESP-Hosted CP OTA RPC boots in "pending verify": confirm it as soon
     * as this firmware is up, otherwise the next reset rolls back to the
     * previous slot (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE). On a normal boot
     * this is a no-op. */
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running != NULL) {
        ESP_LOGI(TAG, "running partition: %s (offset 0x%x)", running->label, (unsigned)running->address);
    }
    ESP_LOGI(TAG, "OTA image confirmed: %s", esp_err_to_name(esp_ota_mark_app_valid_cancel_rollback()));

    if (xTaskCreate(console_task, "console", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "console task not created (heap %u bytes)", (unsigned)esp_get_free_heap_size());
    }

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
