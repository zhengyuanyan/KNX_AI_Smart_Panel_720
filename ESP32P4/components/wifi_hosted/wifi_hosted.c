/*
 * ESP32-PICO-D4 co-processor power control + Wi-Fi through ESP-Hosted (SDIO).
 *
 * The standard esp_wifi / esp_netif API is used here: esp_wifi_remote routes
 * it over the SDIO transport to the co-processor. The co-processor is only
 * powered (EN high, hosted link up) while Wi-Fi or Bluetooth is switched on.
 */
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_ip_addr.h"
#include "esp_wifi.h"
#include "esp_hosted.h"
#include "driver/gpio.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "ui_event.h"
#include "wifi_hosted.h"

#define TAG "wifi_hosted"

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_RETRY_PAUSE_MS 8000
#define WIFI_NVS_NAMESPACE "wifi_cfg"
#define WIFI_NVS_KEY_SSID "ssid"
#define WIFI_NVS_KEY_PASS "pass"
#define WIFI_NVS_KEY_ENABLED "enabled"

/* Co-processor bring-up: a power cycle through EN, then the ESP-Hosted probe.
 * If the chip does not answer, Wi-Fi and Bluetooth simply stay off (the panel
 * itself keeps working) instead of the panel restarting. */
#define CP_POWER_OFF_MS 300 /* EN low: the chip is held in reset and discharges */
#define CP_BOOT_MS      1500 /* EN high -> the co-processor runs its SDIO slave */

static uint32_t s_users; /* WIFI_HOSTED_USER_* claims keeping the co-processor on */
static bool s_cp_on;

static bool s_wifi_on;
static esp_netif_t *s_sta_netif;
static EventGroupHandle_t s_events;
static bool s_connected;
static bool s_handlers_registered;
static char s_ip[16];
static char s_ssid[WIFI_HOSTED_SSID_MAX];
static char s_pass[65];
static int s_retry;

static wifi_hosted_ap_t s_aps[WIFI_HOSTED_AP_MAX];
static uint16_t s_ap_count;
static bool s_scanning;

static wifi_hosted_cp_info_t s_cp_info;

/* The resolver the DHCP server handed out, kept so it stays in the DNS table as
 * the last resort after the public resolvers below (see dns_policy_apply()). */
static esp_ip4_addr_t s_dhcp_dns;

static void post_status(bool connected);

static bool s_link_dead; /* the SDIO link to the co-processor died */
static bool s_link_recovery_scheduled;

/* The link does not come back by itself once it failed (see the handler below),
 * and the panel keeps running without Wi-Fi and Bluetooth in the meantime. To
 * get the radios back without a manual power cycle the panel restarts itself
 * once the link has been dead for LINK_DEAD_RECOVERY_MS - but at most
 * LINK_DEAD_RECOVERY_REBOOTS times in a row, counted in RTC memory and cleared
 * whenever a station connects again, so that a board with bad SDIO wiring does
 * not end up in a reboot loop. */
#define LINK_DEAD_RECOVERY_MS      30000
#define LINK_DEAD_RECOVERY_REBOOTS 2
#define LINK_DEAD_RECOVERY_MAGIC   0xC0FFEE02u
RTC_NOINIT_ATTR static uint32_t s_recovery_magic;
RTC_NOINIT_ATTR static uint32_t s_recovery_boots;

static void link_dead_recovery_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(LINK_DEAD_RECOVERY_MS));
    if (!s_link_dead) {
        vTaskDelete(NULL);
        return;
    }
    if (s_recovery_magic != LINK_DEAD_RECOVERY_MAGIC) {
        s_recovery_magic = LINK_DEAD_RECOVERY_MAGIC;
        s_recovery_boots = 0;
    }
    if (s_recovery_boots < LINK_DEAD_RECOVERY_REBOOTS) {
        s_recovery_boots++;
        ESP_LOGW(TAG, "the SDIO link stayed dead for %u s: restarting the panel to bring the radios back "
                      "(%u of %u)", (unsigned)(LINK_DEAD_RECOVERY_MS / 1000), (unsigned)s_recovery_boots,
                 (unsigned)LINK_DEAD_RECOVERY_REBOOTS);
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    }
    ESP_LOGE(TAG, "the SDIO link is still dead after %u restarts in a row: Wi-Fi and Bluetooth stay off "
                  "until the panel is power cycled (check the SDIO wiring)",
             (unsigned)LINK_DEAD_RECOVERY_REBOOTS);
    vTaskDelete(NULL);
}

/* ESP-Hosted reports a broken SDIO link (no answer, data CRC error, or an
 * unrecoverable aggregate write) as EH_HOST_EVENT_TRANSPORT_FAILURE. With
 * CONFIG_ESP_HOSTED_HOST_TRANSPORT_RESTART_ON_FAILURE disabled it no longer
 * calls abort() itself, but the link does not come back either: the SDIO slot
 * is left in a state where every command times out, and neither
 * esp_hosted_deinit() nor any radio API returns once the transport is dead
 * (they wait for the SDIO threads). That is why nothing is torn down here: the
 * panel keeps running (UI, KNX, audio) and the recovery task above restarts it
 * later when needed. */
static void transport_failure_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base != ESP_HOSTED_EVENT || id != ESP_HOSTED_EVENT_TRANSPORT_FAILURE || s_link_dead) {
        return;
    }
    s_link_dead = true;
    s_connected = false;
    s_ip[0] = '\0';
    post_status(false);
    ESP_LOGE(TAG, "SDIO link to the ESP32-PICO-D4 failed: Wi-Fi and Bluetooth are unavailable (the rest of "
                  "the panel keeps running, the radios are retried in %u s)",
             (unsigned)(LINK_DEAD_RECOVERY_MS / 1000));
    if (!s_link_recovery_scheduled) {
        s_link_recovery_scheduled = true;
        if (xTaskCreateWithCaps(link_dead_recovery_task, "link_recovery", 3072, NULL, 3, NULL,
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            s_link_recovery_scheduled = false;
        }
    }
}

static void copy_bounded(char *dst, size_t dst_size, const char *src)
{
    size_t n = strlen(src);
    if (n >= dst_size) {
        n = dst_size - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* UI_EVENT_WIFI_STATUS: bit0 = Wi-Fi switched on, bit1 = station connected.
 * The status bar shows its Wi-Fi icon while bit0 is set. */
static void post_status(bool connected)
{
    ui_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_WIFI_STATUS;
    evt.value = (s_wifi_on ? 1 : 0) | (connected ? 2 : 0);
    snprintf(evt.text, sizeof(evt.text), "%s", s_ssid[0] != '\0' ? s_ssid : "");
    ui_event_post(&evt);
}

/* ---------------- co-processor power ---------------- */

/* EN (CONFIG_ESP_HOSTED_HOST_RESET_GPIO) is an open-drain output: the enable
 * line of the co-processor module is pulled up on the module, so driving it
 * high push-pull would fight that pull-up (and anything else on the same net).
 * Low = the chip is held in reset, released (OD high + pull-up) = it runs. */
static void cp_en_set(bool on)
{
    const gpio_num_t rst = (gpio_num_t)CONFIG_ESP_HOSTED_HOST_RESET_GPIO;
    if (rst < 0) {
        return;
    }
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << rst,
        .mode = GPIO_MODE_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(rst, on ? 1 : 0);
}

/* The SDIO lines back to plain inputs, so neither side is driven while the
 * co-processor is off (or while it is being reflashed). */
static void cp_pins_park(void)
{
    static const int pins[] = {
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CLK,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CMD,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D0,
#if CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D1,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D2,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D3,
#endif
    };
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        if (pins[i] >= 0) {
            gpio_reset_pin((gpio_num_t)pins[i]);
        }
    }
}

static void cp_pin_off(void)
{
    cp_pins_park();
    cp_en_set(false); /* EN low: co-processor held off */
}

/* A co-processor that did not answer is NOT put back into reset: the ESP32
 * only enters its serial download mode with GPIO2 low at the reset edge, and
 * GPIO2 is the SDIO D0 line (P4 GPIO29, which has a pull-up on the board). Holding
 * the chip powered with D0 driven low therefore leaves it ready for a manual
 * reflash through its own USB-UART: press BOOT, tap RESET, then write
 * merged-binary.bin at 0x0 (see ESP32-PICO-D4/ESP-Hosted/README.md). Holding
 * EN low instead would keep the chip in reset and make flashing impossible. */
static void cp_hold_for_flashing(void)
{
    cp_pins_park();
    cp_en_set(true); /* keep the chip powered, EN released */
    const gpio_num_t d0 = (gpio_num_t)CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D0;
    if (d0 >= 0) {
        gpio_set_direction(d0, GPIO_MODE_OUTPUT);
        gpio_set_level(d0, 0); /* GPIO2 low = download-mode strapping */
    }
    ESP_LOGW(TAG, "co-processor left powered with its GPIO2 (SDIO D0, P4 GPIO%d) held low: press BOOT and tap "
                  "RESET on the PICO board, then flash merged-binary.bin at 0x0 on its USB-UART",
             CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D0);
}

#define CP_NVS_NAMESPACE "cp_info"

/* The co-processor answers the ESP-Hosted system RPCs while the link is up;
 * the answer is cached in NVS so the settings page still shows the chip and
 * firmware version after the chip was powered off again. */
static void cp_info_query(void)
{
    wifi_hosted_cp_info_t info;
    memset(&info, 0, sizeof(info));

    uint32_t chip_id = 0;
    char target[16] = {0};
    if (esp_hosted_get_cp_info(&chip_id, target, sizeof(target)) != 0) {
        ESP_LOGW(TAG, "co-processor did not report its chip info");
        return;
    }
    info.chip_id = chip_id;
    /* idf_target is lower case ("esp32"); show it upper case like a chip name. */
    for (size_t i = 0; i < sizeof(info.chip) - 1 && target[i] != '\0'; i++) {
        info.chip[i] = (char)toupper((unsigned char)target[i]);
    }

    esp_hosted_coprocessor_fwver_t fw;
    memset(&fw, 0, sizeof(fw));
    if (esp_hosted_get_coprocessor_fwversion(&fw) == 0) {
        snprintf(info.hosted, sizeof(info.hosted), "%u.%u.%u", (unsigned)fw.major1, (unsigned)fw.minor1,
                 (unsigned)fw.patch1);
    }

    info.valid = true;
    s_cp_info = info;

    nvs_handle_t h;
    if (nvs_open(CP_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "chip_id", info.chip_id);
        nvs_set_str(h, "chip", info.chip);
        nvs_set_str(h, "hosted", info.hosted);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "co-processor: %s (chip id 0x%04x), ESP-Hosted %s", info.chip, (unsigned)info.chip_id,
             info.hosted);
}

static void cp_info_load(void)
{
    nvs_handle_t h;
    if (nvs_open(CP_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    wifi_hosted_cp_info_t info;
    memset(&info, 0, sizeof(info));
    size_t len = sizeof(info.chip);
    bool ok = nvs_get_str(h, "chip", info.chip, &len) == ESP_OK;
    if (ok) {
        len = sizeof(info.hosted);
        if (nvs_get_str(h, "hosted", info.hosted, &len) != ESP_OK) {
            info.hosted[0] = '\0';
        }
        nvs_get_u32(h, "chip_id", &info.chip_id);
        info.valid = true;
        s_cp_info = info;
    }
    nvs_close(h);
}

bool wifi_hosted_cp_info(wifi_hosted_cp_info_t *out)
{
    if (out == NULL) {
        return false;
    }
    *out = s_cp_info;
    return s_cp_info.valid;
}

/* The SDIO wires to the co-processor are breakout wires, and the data CRC errors
 * that end up killing the link happen while Wi-Fi traffic is flowing: give the
 * bus pins the strongest drive the pad has. Esp-Hosted configures the pins when
 * the transport is initialised, so this runs after esp_hosted_init() and before
 * the first command. */
static void cp_pins_drive_strength(void)
{
    const int pins[] = {
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CLK,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CMD,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D0,
#if CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D1,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D2,
        CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D3,
#endif
    };
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        if (pins[i] >= 0) {
            gpio_set_drive_capability((gpio_num_t)pins[i], GPIO_DRIVE_CAP_3);
            gpio_pullup_en((gpio_num_t)pins[i]);
        }
    }
}

/* ESP-Hosted can only be initialised once per boot, and after a failed bring-up
 * its state machine stays in BRINGUP_FAILED for good (also esp_hosted_deinit()
 * does not come back once the transport is dead). A co-processor that does not
 * answer therefore cannot be retried from here - and the panel is not restarted
 * for it either: Wi-Fi and Bluetooth stay off and the panel keeps working. */
static esp_err_t cp_power_up(void)
{
    if (s_cp_on) {
        return ESP_OK;
    }
    if (s_link_dead) {
        return ESP_FAIL; /* the transport is wedged: do not touch it again */
    }
    cp_en_set(false); /* EN low: the chip is held in reset */
    ESP_LOGI(TAG, "powering up the ESP32-PICO-D4 co-processor (EN=GPIO%d, open-drain)",
             CONFIG_ESP_HOSTED_HOST_RESET_GPIO);
    /* A real power-on reset (EN low for a while, then EN high and time for the
     * co-processor to bring its SDIO slave up) works much more reliably than
     * the 10 ms EN pulse of ESP-Hosted, which is why
     * CONFIG_ESP_HOSTED_HOST_CP_RESET_STRATEGY_ONLY_IF_NECESSARY lets the
     * ESP-Hosted bring-up probe the running chip first and only pulse EN itself
     * when that probe fails. */
    vTaskDelay(pdMS_TO_TICKS(CP_POWER_OFF_MS));
    cp_en_set(true);
    vTaskDelay(pdMS_TO_TICKS(CP_BOOT_MS));

    int rc = esp_hosted_init();
    if (rc == 0) {
        /* esp_hosted_init() configures the EN pin for its own reset pulse:
         * put it back to open-drain with the chip released. */
        cp_en_set(true);
        cp_pins_drive_strength();
        rc = esp_hosted_connect_to_slave();
    }
    if (rc == 0) {
        s_cp_on = true;
        ESP_LOGI(TAG, "co-processor link up");
        cp_info_query();
        return ESP_OK;
    }

    ESP_LOGE(TAG, "ESP32-PICO-D4 co-processor did not answer (error %d): Wi-Fi and Bluetooth stay "
                  "unavailable (check the SDIO wiring, then power cycle the panel)", rc);
    cp_hold_for_flashing();
    return ESP_FAIL;
}

static void cp_power_down(void)
{
    if (!s_cp_on) {
        return;
    }
    s_cp_on = false;
    if (!s_link_dead) {
        esp_hosted_deinit(); /* never returns once the transport is dead */
    }
    cp_pin_off();
    ESP_LOGI(TAG, "co-processor powered off (EN=GPIO%d low)", CONFIG_ESP_HOSTED_HOST_RESET_GPIO);
}

bool wifi_hosted_cp_is_on(void)
{
    return s_cp_on;
}

esp_err_t wifi_hosted_cp_acquire(uint32_t user_bit)
{
    s_users |= user_bit;
    return cp_power_up();
}

void wifi_hosted_cp_release(uint32_t user_bit)
{
    s_users &= ~user_bit;
    if (s_users == 0) {
        cp_power_down();
    }
}

/* ---------------- Wi-Fi credentials (NVS) ---------------- */

static void credentials_load(void)
{
    s_ssid[0] = '\0';
    s_pass[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(WIFI_NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_ssid);
        if (nvs_get_str(h, WIFI_NVS_KEY_SSID, s_ssid, &len) != ESP_OK) {
            s_ssid[0] = '\0';
        }
        len = sizeof(s_pass);
        if (nvs_get_str(h, WIFI_NVS_KEY_PASS, s_pass, &len) != ESP_OK) {
            s_pass[0] = '\0';
        }
        nvs_close(h);
    }
    if (s_ssid[0] == '\0' && strlen(CONFIG_WIFI_HOSTED_SSID) > 0) {
        snprintf(s_ssid, sizeof(s_ssid), "%s", CONFIG_WIFI_HOSTED_SSID);
        snprintf(s_pass, sizeof(s_pass), "%s", CONFIG_WIFI_HOSTED_PASSWORD);
    }
}

static esp_err_t credentials_save(const char *ssid, const char *password)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, WIFI_NVS_KEY_SSID, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(h, WIFI_NVS_KEY_PASS, password);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* The Wi-Fi switch is remembered so the panel comes back with Wi-Fi on (and
 * reconnects to the stored access point) after a reboot or power cycle. */
static void wifi_enabled_save(bool on)
{
    nvs_handle_t h;
    if (nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u8(h, WIFI_NVS_KEY_ENABLED, on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

bool wifi_hosted_wifi_saved_enabled(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(WIFI_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    nvs_get_u8(h, WIFI_NVS_KEY_ENABLED, &v);
    nvs_close(h);
    return v != 0;
}

/* ---------------- Wi-Fi ---------------- */

static bool dns_is_our_public(const esp_ip4_addr_t *addr)
{
    esp_ip4_addr_t a = { 0 }, b = { 0 };
    if (CONFIG_WIFI_HOSTED_DNS_PRIMARY[0] != '\0' && esp_netif_str_to_ip4(CONFIG_WIFI_HOSTED_DNS_PRIMARY, &a) == ESP_OK &&
        a.addr == addr->addr) {
        return true;
    }
    if (CONFIG_WIFI_HOSTED_DNS_BACKUP[0] != '\0' && esp_netif_str_to_ip4(CONFIG_WIFI_HOSTED_DNS_BACKUP, &b) == ESP_OK &&
        b.addr == addr->addr) {
        return true;
    }
    return false;
}

/* DNS policy. A home router's DNS forwarder is the weakest link in the chain:
 * measured on this panel's network, queries to 192.168.1.1 time out for tens of
 * seconds at a time (from the PC as well, `nslookup` 0/16) while 223.5.5.5
 * answers in ~100 ms. lwIP only receives the single DHCP server and gives up
 * after four sends (~6 s), so every cold lookup turned into
 * "getaddrinfo() returns 202" and the agent could not reach the LLM at all.
 * Use the configured public resolvers first and keep the DHCP one as the last
 * entry of the table (index 2, the fallback slot lwIP never overwrites from
 * DHCP), so local/split-horizon names still resolve when the public ones are
 * blocked. Set CONFIG_WIFI_HOSTED_DNS_PRIMARY to "" to leave DHCP in charge. */
static void dns_policy_apply(void)
{
    if (s_sta_netif == NULL || CONFIG_WIFI_HOSTED_DNS_PRIMARY[0] == '\0') {
        return;
    }
    esp_netif_dns_info_t current = { 0 };
    if (esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &current) == ESP_OK &&
        !dns_is_our_public(&current.ip.u_addr.ip4)) {
        s_dhcp_dns = current.ip.u_addr.ip4;
    }

    esp_netif_dns_info_t dns = { 0 };
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    if (esp_netif_str_to_ip4(CONFIG_WIFI_HOSTED_DNS_PRIMARY, &dns.ip.u_addr.ip4) == ESP_OK) {
        esp_err_t err = esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "primary DNS not set: %s", esp_err_to_name(err));
        }
    }
    if (CONFIG_WIFI_HOSTED_DNS_BACKUP[0] != '\0' &&
        esp_netif_str_to_ip4(CONFIG_WIFI_HOSTED_DNS_BACKUP, &dns.ip.u_addr.ip4) == ESP_OK) {
        esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_BACKUP, &dns);
    }
    if (s_dhcp_dns.addr != 0) {
        esp_netif_dns_info_t fallback = { 0 };
        fallback.ip.type = ESP_IPADDR_TYPE_V4;
        fallback.ip.u_addr.ip4 = s_dhcp_dns;
        if (esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_FALLBACK, &fallback) != ESP_OK) {
            ESP_LOGW(TAG, "DHCP DNS not kept as fallback");
        }
    }

    esp_netif_dns_info_t table[3];
    memset(table, 0, sizeof(table));
    esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &table[0]);
    esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_BACKUP, &table[1]);
    esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_FALLBACK, &table[2]);
    char text[4][16];
    ESP_LOGI(TAG, "DNS: main %s, backup %s, fallback %s (DHCP handed out %s)",
             esp_ip4addr_ntoa(&table[0].ip.u_addr.ip4, text[0], sizeof(text[0])),
             esp_ip4addr_ntoa(&table[1].ip.u_addr.ip4, text[1], sizeof(text[1])),
             esp_ip4addr_ntoa(&table[2].ip.u_addr.ip4, text[2], sizeof(text[2])),
             esp_ip4addr_ntoa(&s_dhcp_dns, text[3], sizeof(text[3])));
}

/* Link quality at connect time: a weak signal shows up as lost DNS queries and
 * TLS handshakes further up, so it is worth having in the log. */
static void log_link_quality(void)
{
    wifi_ap_record_t ap;
    memset(&ap, 0, sizeof(ap));
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        ESP_LOGI(TAG, "link: RSSI %d dBm, channel %u", ap.rssi, (unsigned)ap.primary);
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_ssid[0] != '\0') {
            s_retry = 0;
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_connected) {
            ESP_LOGW(TAG, "disconnected from \"%s\"", s_ssid);
            s_connected = false;
            s_ip[0] = '\0';
            post_status(false);
        }
        if (s_ssid[0] == '\0') {
            return;
        }
        if (s_retry < CONFIG_WIFI_HOSTED_MAX_RETRY) {
            s_retry++;
            ESP_LOGI(TAG, "retry to connect (%d/%d)", s_retry, CONFIG_WIFI_HOSTED_MAX_RETRY);
            esp_wifi_connect();
        } else {
            s_retry = 0;
            ESP_LOGW(TAG, "giving up on \"%s\" for now", s_ssid);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        if (ev != NULL) {
            snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        }
        s_connected = true;
        s_retry = 0;
        s_recovery_boots = 0; /* the link works: allow the recovery restart again */
        ESP_LOGI(TAG, "connected to \"%s\", got IP %s", s_ssid, s_ip);
        dns_policy_apply();
        log_link_quality();
        post_status(true);
        if (s_events != NULL) {
            xEventGroupSetBits(s_events, WIFI_CONNECTED_BIT);
        }
    }
}

static void wifi_scan_task(void *arg)
{
    (void)arg;
    wifi_scan_config_t scan_cfg;
    memset(&scan_cfg, 0, sizeof(scan_cfg));

    s_ap_count = 0;
    esp_err_t ret = esp_wifi_scan_start(&scan_cfg, true);
    if (ret == ESP_OK) {
        uint16_t count = 0;
        esp_wifi_scan_get_ap_num(&count);
        if (count > WIFI_HOSTED_AP_MAX) {
            count = WIFI_HOSTED_AP_MAX;
        }
        wifi_ap_record_t *records = calloc(count > 0 ? count : 1, sizeof(*records));
        if (records != NULL) {
            if (esp_wifi_scan_get_ap_records(&count, records) == ESP_OK) {
                for (uint16_t i = 0; i < count; i++) {
                    snprintf(s_aps[i].ssid, sizeof(s_aps[i].ssid), "%s", (const char *)records[i].ssid);
                    s_aps[i].rssi = records[i].rssi;
                    s_aps[i].authmode = (uint8_t)records[i].authmode;
                }
                s_ap_count = count;
            }
            free(records);
        }
        ESP_LOGI(TAG, "scan finished: %u access point(s)", (unsigned)s_ap_count);
    } else {
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(ret));
    }
    s_scanning = false;

    ui_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_WIFI_SCAN_DONE;
    evt.value = s_ap_count;
    ui_event_post(&evt);
    vTaskDelete(NULL);
}

esp_err_t wifi_hosted_init(void)
{
    credentials_load();
    cp_info_load();
    cp_pin_off(); /* co-processor stays powered off until Wi-Fi/BT is used */
    ESP_LOGI(TAG, "co-processor parked (EN=GPIO%d low); Wi-Fi and Bluetooth off until enabled",
             CONFIG_ESP_HOSTED_HOST_RESET_GPIO);
    return ESP_OK;
}

esp_err_t wifi_hosted_wifi_start(void)
{
    esp_err_t ret;

    if (s_wifi_on) {
        return ESP_OK;
    }
    ret = wifi_hosted_cp_acquire(WIFI_HOSTED_USER_WIFI);
    if (ret != ESP_OK) {
        return ret;
    }

    ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init: %s", esp_err_to_name(ret));
        goto fail;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop: %s", esp_err_to_name(ret));
        goto fail;
    }
    if (s_events == NULL) {
        s_events = xEventGroupCreate();
    }
    if (s_sta_netif == NULL) {
        s_sta_netif = esp_netif_create_default_wifi_sta();
        if (s_sta_netif == NULL) {
            ESP_LOGE(TAG, "cannot create the default Wi-Fi station netif");
            ret = ESP_FAIL;
            goto fail;
        }
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(ret));
        goto fail;
    }

    if (!s_handlers_registered) {
        esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL);
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL);
        esp_event_handler_instance_register(ESP_HOSTED_EVENT, ESP_HOSTED_EVENT_TRANSPORT_FAILURE,
                                           transport_failure_handler, NULL, NULL);
        s_handlers_registered = true;
    }

    wifi_config_t wcfg;
    memset(&wcfg, 0, sizeof(wcfg));
    bool has_ssid = s_ssid[0] != '\0';
    if (has_ssid) {
        copy_bounded((char *)wcfg.sta.ssid, sizeof(wcfg.sta.ssid), s_ssid);
        copy_bounded((char *)wcfg.sta.password, sizeof(wcfg.sta.password), s_pass);
        wcfg.sta.threshold.authmode = s_pass[0] != '\0' ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    }

    ret = esp_wifi_set_mode(WIFI_MODE_STA);
    if (ret == ESP_OK) {
        ret = esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    }
    if (ret == ESP_OK) {
        ret = esp_wifi_start();
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(ret));
        goto fail;
    }

    /* Lower transmit power than the 20 dBm default: the current spikes of the
     * co-processor are what makes the shared 3.3 V rail sag, and the SDIO link
     * to the co-processor loses its framing when that happens. */
    esp_err_t tx_err = esp_wifi_set_max_tx_power(CONFIG_WIFI_HOSTED_TX_POWER_QDBM);
    if (tx_err != ESP_OK) {
        ESP_LOGW(TAG, "max TX power not set: %s", esp_err_to_name(tx_err));
    } else {
        ESP_LOGI(TAG, "Wi-Fi TX power limited to %d dBm", CONFIG_WIFI_HOSTED_TX_POWER_QDBM / 4);
    }
    /* The panel is mains powered, so the station never sleeps: with modem sleep
     * the co-processor's Wi-Fi goes through a sleep/wake cycle around the first
     * data transfer, and that is where the SDIO link to it broke every time. */
    tx_err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (tx_err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi power save not disabled: %s", esp_err_to_name(tx_err));
    }

    s_wifi_on = true;
    s_connected = false;
    s_ip[0] = '\0';
    s_retry = 0;
    wifi_enabled_save(true);
    post_status(false);
    ESP_LOGI(TAG, "Wi-Fi station started%s%s", has_ssid ? ", connecting to \"" : "", has_ssid ? s_ssid : "");
    return ESP_OK;

fail:
    wifi_hosted_cp_release(WIFI_HOSTED_USER_WIFI);
    return ret;
}

esp_err_t wifi_hosted_wifi_stop(void)
{
    if (!s_wifi_on) {
        return ESP_OK;
    }
    s_wifi_on = false;
    s_connected = false;
    s_ip[0] = '\0';
    wifi_enabled_save(false);
    if (!s_link_dead) {
        /* Both talk to the co-processor and block for seconds (the RPC
         * timeout) once the SDIO link is gone - skip them then, so the caller
         * (usually the UI task) does not hang. */
        esp_wifi_stop();
        esp_wifi_deinit();
    }
    if (s_sta_netif != NULL) {
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    post_status(false);
    ESP_LOGI(TAG, "Wi-Fi station stopped");
    wifi_hosted_cp_release(WIFI_HOSTED_USER_WIFI);
    return ESP_OK;
}

bool wifi_hosted_wifi_is_on(void)
{
    return s_wifi_on;
}

esp_err_t wifi_hosted_wifi_scan(void)
{
    if (!s_wifi_on) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_scanning) {
        return ESP_OK;
    }
    s_scanning = true;
    if (xTaskCreateWithCaps(wifi_scan_task, "wifi_scan", 4096, NULL, 4, NULL,
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_scanning = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

uint16_t wifi_hosted_ap_count(void)
{
    return s_ap_count;
}

const wifi_hosted_ap_t *wifi_hosted_ap(uint16_t index)
{
    if (index >= s_ap_count) {
        return NULL;
    }
    return &s_aps[index];
}

esp_err_t wifi_hosted_wifi_connect(const char *ssid, const char *password)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (password == NULL) {
        password = "";
    }
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
    snprintf(s_pass, sizeof(s_pass), "%s", password);
    esp_err_t err = credentials_save(s_ssid, s_pass);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "could not store Wi-Fi credentials: %s", esp_err_to_name(err));
    }
    if (!s_wifi_on) {
        return wifi_hosted_wifi_start();
    }

    wifi_config_t wcfg;
    memset(&wcfg, 0, sizeof(wcfg));
    copy_bounded((char *)wcfg.sta.ssid, sizeof(wcfg.sta.ssid), s_ssid);
    copy_bounded((char *)wcfg.sta.password, sizeof(wcfg.sta.password), s_pass);
    wcfg.sta.threshold.authmode = s_pass[0] != '\0' ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    esp_wifi_disconnect();
    err = esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_config: %s", esp_err_to_name(err));
        return err;
    }
    s_retry = 0;
    ESP_LOGI(TAG, "connecting to \"%s\"", s_ssid);
    return esp_wifi_connect();
}

bool wifi_hosted_is_connected(void)
{
    return s_connected;
}

const char *wifi_hosted_ip(void)
{
    return s_ip;
}

const char *wifi_hosted_ssid(void)
{
    return s_ssid;
}
