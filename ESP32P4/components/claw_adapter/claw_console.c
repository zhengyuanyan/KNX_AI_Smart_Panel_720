/* Serial chat console for the ESP-Claw agent (Phase 2).
 *
 * Line based, UTF-8 transparent: whatever the user types on the USB serial
 * console is submitted to the agent verbatim ("你好" works), and the agent
 * events are rendered back here. Slash commands configure the LLM endpoint
 * (persisted in NVS through the official ESP-Claw settings schema) or drive the
 * session. No ESP-Claw API and no LVGL is touched from this file.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_crt_bundle.h"
#include "esp_tls.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "claw_adapter.h"
#include "claw_console.h"
#include "audio_manager.h"
#include "device_registry.h"
#include "knx_capability.h"
#include "knx_service.h"
#include "mp3_player.h"
#include "touch_sound.h"
#include "voice_capability.h"
#include "wifi_hosted.h"

static const char *TAG = "claw_console";

#define CLAW_CONSOLE_LINE_MAX 768 /* UTF-8 bytes, ~250 Chinese characters */
#define CLAW_CONSOLE_OUT_MAX  256 /* formatted output buffer (on the task stack) */
#define CLAW_CONSOLE_JSON_MAX 1024
/* claw_adapter_submit() runs the Rust session submit on the caller's stack
 * (measured: it needs several KB), so the console keeps a generous internal-RAM
 * stack - it must not be PSRAM because the LLM settings are written to NVS. */
#define CLAW_CONSOLE_STACK    10240
#define CLAW_CONSOLE_PRIO     2

static claw_adapter_t *s_adapter;
static SemaphoreHandle_t s_out_lock;
static TaskHandle_t s_task;
static volatile bool s_streaming; /* assistant text is being streamed */
static volatile bool s_turn_busy;

/* Short aliases for the official llm_settings field names (llm_settings.def). */
static const struct {
    const char *alias;
    const char *field;
} s_fields[] = {
    { "key", "llm_api_key" },
    { "model", "llm_model" },
    { "url", "llm_base_url" },
    { "backend", "llm_backend_type" },
    { "auth", "llm_auth_type" },
    { "timeout", "llm_timeout_ms" },
    { "max_tokens", "llm_max_tokens" },
    { "reasoning", "llm_reasoning_effort" },
};

static const struct {
    const char *name;
    const char *base_url;
    const char *model;
} s_presets[] = {
    { "deepseek", "https://api.deepseek.com/v1", "deepseek-chat" },
    { "dashscope", "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-plus" },
    { "openai", "https://api.openai.com/v1", "gpt-4o-mini" },
    { "moonshot", "https://api.moonshot.cn/v1", "moonshot-v1-8k" },
};

static const char *field_of(const char *name)
{
    for (size_t i = 0; i < sizeof(s_fields) / sizeof(s_fields[0]); i++) {
        if (strcmp(s_fields[i].alias, name) == 0) {
            return s_fields[i].field;
        }
    }
    return name; /* already an official field name */
}

/* --- console output (shared by the input task and the event callback) --- */
static void console_write(const char *text)
{
    if (text == NULL) {
        return;
    }
    if (s_out_lock != NULL) {
        xSemaphoreTake(s_out_lock, portMAX_DELAY);
    }
    fputs(text, stdout);
    fflush(stdout);
    if (s_out_lock != NULL) {
        xSemaphoreGive(s_out_lock);
    }
}

static void console_printf(const char *fmt, ...)
{
    char buf[CLAW_CONSOLE_OUT_MAX];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    console_write(buf);
}

static void console_knx(void)
{
    console_printf("KNX 设备注册表：%d 台设备 / %d 个组对象，AI 工具 %d 个（knx_programmed=%d online=%d）\n",
                   device_registry_device_count(), device_registry_field_count(), knx_capability_tool_count(),
                   knx_service_configured() ? 1 : 0, knx_service_online() ? 1 : 0);
    for (int i = 0; i < device_registry_device_count(); i++) {
        const dr_device_t *dev = device_registry_device_get(i);
        if (dev == NULL) {
            continue;
        }
        console_printf("  #%u %s [%s] %s 可写:", (unsigned)dev->device_id, dev->name, dev->room,
                       device_registry_kind_name(dev->kind));
        for (unsigned type = 0; type < DM_FIELD_COUNT; type++) {
            if ((dev->writable_mask & (1u << type)) != 0) {
                console_printf(" %s", device_registry_field_name((uint8_t)type));
            }
        }
        console_write("\n");
    }
    for (int i = 0; i < device_registry_field_count(); i++) {
        const knx_device_info_t *info = device_registry_field_get(i);
        if (info == NULL) {
            continue;
        }
        console_printf("    KO %u DPT %u -> dev#%u %s%s\n", (unsigned)info->group_address, (unsigned)info->dpt_type,
                       (unsigned)info->device_id, info->name, info->writable ? " (可写)" : "");
    }
}

static void console_help(void)
{
    console_write("\n"
                  "直接输入中文再回车 = 发给 AI（例：你好，介绍一下你自己）\n"
                  "/llm                     显示当前模型配置（API Key 已脱敏）\n"
                  "/llm <backend> <url> <model>  一次性设置后端 / 地址 / 模型\n"
                  "/preset deepseek|dashscope|openai|moonshot  填入服务商的地址和模型\n"
                  "/key <api-key>           设置 API Key（存 NVS，日志只显示脱敏形式）\n"
                  "/llmets [apply]          查看 ETS 通用页「AI 大模型设置」下发的参数，apply 时写入 NVS\n"
                  "/auth <bearer|api-key|none>  认证方式（空 = 用后端默认）\n"
                  "/set <字段> <值>         设置任意 llm_settings 字段，如 /set timeout 60000\n"
                  "/new                     新建会话\n"
                  "/stop                    打断当前回答\n"
                  "/status                  会话 / 配置 / 网络状态\n"
                  "/net [host]              查 DNS / 解析(IPv4+双栈) / TCP 443 连通性\n"
                  "/netloop [host] [n]      连续解析 n 次（默认 5 次，每次间隔 1 s）统计 DNS 抖动\n"
                  "/dns [ip]                显示 DNS 服务器；带 ip 时改成该 DNS（只改主 DNS，重启失效）\n"
                  "/tls [host]              做一次完整的 TLS 握手（和 Agent 用同一个根证书）\n"
                  "/knx                     KNX 设备注册表 + AI 工具列表（Phase 3）\n"
                  "/knxcall <工具> [JSON]   直接调一个 KNX 工具（例 /knxcall knx.device.list {}）\n"
                  "/skills                  看 Agent 能看到的技能目录（knx_control 等）\n"
                  "/voice [on|off]          语音助手状态 / 开关（Phase 4，唤醒词「你好小智」）\n"
                  "/voice set <字段> <值>   改语音设置（asr_url/asr_model/tts_url/tts_model/tts_voice/key，存 NVS）\n"
                  "/voice say <文字>        试一次在线 TTS（播放出来）\n"
                  "/voice rec [毫秒]        录一段音：报麦克风电平并走一次在线 ASR\n"
                  "/voice cmd <文字>        试一次离线固定指令（例 /voice cmd 打开客厅灯）\n"
                  "/voice ask <文字>        走一次完整语音轮次：提问 + TTS 播报回答\n"
                  "/audio [click|play|stop]  音频通道状态；播一次触摸音 / 播 MP3 / 停止（codec 交接自检）\n"
                  "/help                    本帮助\n");
}

static void console_report_llm(const char *prefix)
{
    char summary[192];
    if (claw_adapter_llm_summary(s_adapter, summary, sizeof(summary)) == ESP_OK) {
        console_printf("%s%s\n", prefix, summary);
    }
    if (!claw_adapter_llm_ready(s_adapter)) {
        console_printf("还缺：%s（先 /preset deepseek 再 /key <api-key>）\n", claw_adapter_llm_missing(s_adapter));
    }
}

/* Applies the draft and reports the outcome; returns true when the endpoint is
 * complete and linked/saved. */
static bool console_apply(void)
{
    const char *message = NULL;
    esp_err_t err = claw_adapter_llm_apply(s_adapter, &message);
    if (err == ESP_OK) {
        console_report_llm("已保存并生效：");
        return true;
    }
    if (err == ESP_ERR_INVALID_ARG) {
        console_printf("配置还不完整（%s）\n", message != NULL ? message : "参数不合法");
    } else {
        console_printf("保存失败：%s\n", esp_err_to_name(err));
    }
    console_report_llm("当前：");
    return false;
}

static void console_set_fields(const char *names[3], const char *values[3])
{
    for (int i = 0; i < 3; i++) {
        const char *field = field_of(names[i]);
        esp_err_t err = claw_adapter_llm_set(s_adapter, field, values[i]);
        if (err != ESP_OK) {
            console_printf("设置 %s 失败：%s\n", field, esp_err_to_name(err));
            return;
        }
    }
    console_apply();
}

/* One getaddrinfo() attempt; reports rc / duration / address on the console.
 * family is AF_INET or AF_UNSPEC (the latter is what esp-tls uses, so the
 * agent's resolution path is covered too). Returns the EAI_* code. */
static int console_resolve(const char *host, int family, const char *label,
                           char *ip_out, size_t ip_len, struct sockaddr_in *addr_out)
{
    struct addrinfo hints = { .ai_family = family, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    int64_t t0 = esp_timer_get_time();
    int rc = getaddrinfo(host, "443", &hints, &res);
    int64_t ms = (esp_timer_get_time() - t0) / 1000;
    if (ip_out != NULL && ip_len > 0) {
        ip_out[0] = '\0';
    }
    if (rc == 0 && res != NULL) {
        if (ip_out != NULL && res->ai_addr != NULL && ip_len > 0) {
            if (res->ai_family == AF_INET) {
                snprintf(ip_out, ip_len, "%s", inet_ntoa(((struct sockaddr_in *)res->ai_addr)->sin_addr));
            } else {
                /* AF_UNSPEC may legitimately hand back an IPv6 address */
                snprintf(ip_out, ip_len, "(family %d)", res->ai_family);
            }
        }
        if (addr_out != NULL && res->ai_addr != NULL && res->ai_family == AF_INET) {
            memcpy(addr_out, res->ai_addr, sizeof(*addr_out));
        }
        console_printf("解析 %s %s: ok (%lld ms) %s\n", label, host, (long long)ms, ip_out != NULL ? ip_out : "");
    } else {
        console_printf("解析 %s %s: 失败 (%lld ms) rc=%d\n", label, host, (long long)ms, rc);
    }
    if (res != NULL) {
        freeaddrinfo(res);
    }
    return rc;
}

/* DNS server table as the resolver sees it (/dns [ip] switches the main server). */
static void console_dns(const char *ip)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == NULL) {
        console_write("没有 WIFI_STA_DEF（Wi-Fi 还没起来）\n");
        return;
    }
    if (ip != NULL) {
        esp_netif_dns_info_t dns = { 0 };
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        if (inet_aton(ip, &dns.ip.u_addr.ip4) == 0) {
            console_printf("地址不合法：%s\n", ip);
            return;
        }
        esp_err_t err = esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
        console_printf("主 DNS 改成了 %s：%s\n", ip, esp_err_to_name(err));
    }
    static const char *const names[] = { "主", "备", "后备" };
    static const esp_netif_dns_type_t types[] = { ESP_NETIF_DNS_MAIN, ESP_NETIF_DNS_BACKUP, ESP_NETIF_DNS_FALLBACK };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        esp_netif_dns_info_t dns = { 0 };
        if (esp_netif_get_dns_info(netif, types[i], &dns) != ESP_OK) {
            console_printf("%s DNS: 拿不到\n", names[i]);
            continue;
        }
        console_printf("%s DNS: %s\n", names[i], inet_ntoa(dns.ip.u_addr.ip4.addr));
    }
#if CONFIG_LWIP_IPV6
    console_write("lwIP: IPv6 已启用（本网络只有 IPv4）\n");
#else
    console_write("lwIP: IPv6 未启用\n");
#endif
}

/* Network diagnostic (PDF section 11): shows the DNS server handed out by DHCP,
 * resolves a host and probes TCP/443. Separates "DNS broken" from "TLS broken"
 * without guessing. */
static void console_net(const char *host)
{
    if (host == NULL) {
        host = "api.deepseek.com";
    }
    console_dns(NULL);

    char ip[48];
    struct sockaddr_in addr = { 0 };
    if (console_resolve(host, AF_INET, "[IPv4]", ip, sizeof(ip), &addr) != 0) {
        /* still report what esp-tls would see (AF_UNSPEC), then stop */
        console_resolve(host, AF_UNSPEC, "[双栈]", NULL, 0, NULL);
        return;
    }
    console_resolve(host, AF_UNSPEC, "[双栈]", NULL, 0, NULL);

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        console_write("  socket() 失败\n");
        return;
    }
    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    int cr = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (cr != 0) {
        fd_set wfds;
        struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);
        int sr = select(sock + 1, NULL, &wfds, NULL, &tv);
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (sr > 0) {
            getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &slen);
        } else {
            so_err = (sr == 0) ? ETIMEDOUT : errno;
        }
        if (so_err != 0) {
            console_printf("  TCP 443: 失败（errno %d）\n", so_err);
            close(sock);
            return;
        }
    }
    console_write("  TCP 443: ok\n");
    close(sock);
}

static void console_netloop(const char *host, const char *count_arg)
{
    if (host == NULL) {
        host = "api.deepseek.com";
    }
    int count = count_arg != NULL ? atoi(count_arg) : 5;
    if (count < 1) {
        count = 1;
    }
    if (count > 20) {
        count = 20;
    }
    console_dns(NULL);
    int ok = 0;
    for (int i = 0; i < count; i++) {
        char label[16];
        snprintf(label, sizeof(label), "#%d", i + 1);
        if (console_resolve(host, AF_INET, label, NULL, 0, NULL) == 0) {
            ok++;
        }
        if (i + 1 < count) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    console_printf("共 %d 次：成功 %d，失败 %d\n", count, ok, count - ok);
}

/* TLS probe: does a full handshake to host:443 with the same trust store the
 * agent uses (esp_crt_bundle)? Separates "TCP works, TLS stalls" from "the
 * endpoint answered". */
static void console_tls(const char *host)
{
    if (host == NULL) {
        host = "api.deepseek.com";
    }
    esp_tls_cfg_t cfg = {
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
    };
    esp_tls_t *tls = esp_tls_init();
    if (tls == NULL) {
        console_write("TLS: esp_tls_init 失败\n");
        return;
    }
    int64_t t0 = esp_timer_get_time();
    int rc = esp_tls_conn_new_sync(host, (int)strlen(host), 443, &cfg, tls);
    int64_t ms = (esp_timer_get_time() - t0) / 1000;
    if (rc == 1) {
        console_printf("TLS %s: ok (%lld ms)\n", host, (long long)ms);
    } else {
        console_printf("TLS %s: 失败 (%lld ms)，看上面的 esp-tls 日志\n", host, (long long)ms);
    }
    esp_tls_conn_destroy(tls);
}

/* The rest of the command line after the token just consumed. */
static const char *console_rest(char **save)
{
    return (save != NULL && *save != NULL) ? *save : "";
}

static void console_voice(char **save)
{
    char *arg = strtok_r(NULL, " ", save);
    if (arg == NULL) {
        char status[256];
        voice_capability_status(status, sizeof(status));
        console_printf("语音助手：%s\n", status);
        console_write("用法：/voice on|off，/voice set <字段> <值>（asr_url/asr_model/tts_url/tts_model/tts_voice/key），"
                      "/voice say <文字>（TTS 测试），/voice rec [毫秒]（录音电平 + ASR 测试），/voice cmd <文字>（本地固定指令测试）\n");
        return;
    }
    if (strcmp(arg, "on") == 0 || strcmp(arg, "off") == 0) {
        bool on = strcmp(arg, "on") == 0;
        voice_capability_set_enabled(on);
        voice_capability_save_settings();
        if (on) {
            esp_err_t err = voice_capability_start();
            console_printf("语音助手开启：%s\n", err == ESP_OK ? "启动中" : esp_err_to_name(err));
        } else {
            voice_capability_stop();
            console_write("语音助手已关闭\n");
        }
        return;
    }
    if (strcmp(arg, "set") == 0) {
        char *field = strtok_r(NULL, " ", save);
        const char *value = console_rest(save);
        if (field == NULL) {
            console_write("用法：/voice set <asr_url|asr_model|tts_url|tts_model|tts_voice|key> <值>\n");
            return;
        }
        esp_err_t err = voice_capability_set_setting(field, value);
        console_printf("语音设置 %s -> %s\n", field, err == ESP_OK ? "已保存" : esp_err_to_name(err));
        return;
    }
    if (strcmp(arg, "say") == 0) {
        const char *text = console_rest(save);
        if (text[0] == '\0') {
            console_write("用法：/voice say <文字>\n");
            return;
        }
        console_printf("TTS：%s\n", text);
        esp_err_t err = voice_capability_speak(text);
        console_printf("TTS 结果：%s\n", err == ESP_OK ? "ok" : esp_err_to_name(err));
        return;
    }
    if (strcmp(arg, "rec") == 0) {
        char *ms_arg = strtok_r(NULL, " ", save);
        uint32_t ms = 3000;
        if (ms_arg != NULL) {
            int v = atoi(ms_arg);
            if (v >= 500 && v <= 10000) {
                ms = (uint32_t)v;
            }
        }
        int32_t rms = 0;
        esp_err_t err = voice_capability_test_capture(ms, &rms);
        console_printf("录音 %u ms：%s，左麦电平 RMS=%d\n", (unsigned)ms, err == ESP_OK ? "ok" : esp_err_to_name(err),
                       (int)rms);
        if (err != ESP_OK) {
            console_write("（语音助手没在运行：先 /voice on）\n");
            return;
        }
        char text[256];
        console_write("开始识别（说一句话）…\n");
        err = voice_capability_test_asr(text, sizeof(text));
        console_printf("ASR：%s %s\n", err == ESP_OK ? "ok" : esp_err_to_name(err), err == ESP_OK ? text : "");
        return;
    }
    if (strcmp(arg, "cmd") == 0) {
        const char *text = console_rest(save);
        if (text[0] == '\0') {
            console_write("用法：/voice cmd <文字>（例 /voice cmd 打开客厅灯）\n");
            return;
        }
        voice_capability_local_command(text);
        console_write("已交给本地固定指令处理（看日志里的 local command / 工具结果）\n");
        return;
    }
    if (strcmp(arg, "ask") == 0) {
        const char *text = console_rest(save);
        if (text[0] == '\0') {
            console_write("用法：/voice ask <文字>（走一次完整语音轮次：提问 + 播报回答）\n");
            return;
        }
        esp_err_t err = voice_capability_test_turn(text);
        console_printf("语音轮次：%s\n", err == ESP_OK ? "已提交给 Agent（回答会尝试用 TTS 播报）" : esp_err_to_name(err));
        return;
    }
    console_write("未知的 /voice 子命令，直接 /voice 看状态和用法\n");
}

/* Audio diagnostics: the panel codec is shared by the music stream, the touch
 * click and the voice assistant (ES8389 has one clock for ADC and DAC), so this
 * shows who owns it and lets the hand-over be exercised without the UI. */
static void console_audio(char **save)
{
    static const char *const s_states[] = { "stopped", "playing", "paused" };
    char *arg = strtok_r(NULL, " ", save);
    if (arg == NULL) {
        int st = (int)mp3_player_state();
        console_printf("音频：stream=%d(%s) voice=%d codec_busy=%d output=%s volume=%u%% muted=%d\n",
                       audio_manager_is_open() ? 1 : 0, (st >= 0 && st < 3) ? s_states[st] : "?",
                       audio_manager_voice_active() ? 1 : 0, audio_manager_codec_busy() ? 1 : 0,
                       audio_manager_output_name(audio_manager_output()), (unsigned)audio_manager_volume(),
                       audio_manager_muted() ? 1 : 0);
        console_printf("      触摸音 %u%%  sd=%d 曲目 %d/%d\n", (unsigned)touch_sound_volume(),
                       mp3_player_sd_ready() ? 1 : 0, mp3_player_track_index() + 1, mp3_player_track_count());
        console_write("用法：/audio click（播一次触摸音）/audio play（播 MP3）/audio stop\n");
        return;
    }
    if (strcmp(arg, "click") == 0) {
        touch_sound_play();
        console_write("已请求播放触摸音（看日志 touch sound / audio_manager）\n");
        return;
    }
    if (strcmp(arg, "play") == 0) {
        mp3_player_play();
        console_write("已请求播放 MP3（看日志 mp3_player / audio_manager）\n");
        return;
    }
    if (strcmp(arg, "stop") == 0) {
        mp3_player_stop();
        console_write("MP3 已停止\n");
        return;
    }
    console_write("未知的 /audio 子命令，直接 /audio 看状态\n");
}

static void console_command(char *line)
{
    char *save = NULL;
    char *cmd = strtok_r(line, " ", &save);
    if (cmd == NULL) {
        return;
    }
    /* tolerate a leading '/' style command word with args */
    if (strcmp(cmd, "help") == 0) {
        console_help();
        return;
    }
    if (strcmp(cmd, "llm") == 0) {
        char *a1 = strtok_r(NULL, " ", &save);
        char *a2 = a1 != NULL ? strtok_r(NULL, " ", &save) : NULL;
        char *a3 = a2 != NULL ? strtok_r(NULL, " ", &save) : NULL;
        if (a1 == NULL) {
            char *json = heap_caps_malloc(CLAW_CONSOLE_JSON_MAX, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (json != NULL && claw_adapter_llm_json(s_adapter, false, json, CLAW_CONSOLE_JSON_MAX) == ESP_OK) {
                console_write("\n");
                console_write(json);
                console_write("\n");
            }
            heap_caps_free(json);
            console_report_llm("摘要：");
            return;
        }
        if (a2 == NULL || a3 == NULL) {
            console_write("用法：/llm <backend> <url> <model>（backend 例 openai_compatible）\n");
            return;
        }
        const char *names[3] = { "backend", "url", "model" };
        const char *values[3] = { a1, a2, a3 };
        console_set_fields(names, values);
        return;
    }
    if (strcmp(cmd, "llmets") == 0) {
        if (!claw_adapter_ets_present()) {
            console_write("设备还没有 ETS 下载的参数，现在用 NVS 里的 LLM 配置（/llm 查看）\n");
            return;
        }
        char *arg = strtok_r(NULL, " ", &save);
        char summary[192];
        claw_adapter_llm_ets_summary(summary, sizeof(summary));
        console_printf("ETS 通用页「AI 大模型设置」：%s\n", summary);
        if (arg != NULL && strcmp(arg, "apply") == 0) {
            if (claw_adapter_llm_apply_ets(s_adapter) == ESP_OK) {
                console_report_llm("已按 ETS 参数更新：");
            } else {
                console_write("按 ETS 参数更新失败（参数不完整）\n");
                console_report_llm("当前：");
            }
        } else {
            console_write("（/llmets apply 把 ETS 参数写进 NVS 并接到 agent）\n");
        }
        return;
    }
    if (strcmp(cmd, "knx") == 0) {
        console_knx();
        return;
    }
    if (strcmp(cmd, "knxcall") == 0) {
        char *tool = strtok_r(NULL, " ", &save);
        if (tool == NULL) {
            console_write("用法：/knxcall <工具名> [JSON 参数]，例 /knxcall knx.light.on {\"device\":\"客厅灯\"}\n");
            return;
        }
        const char *args = (save != NULL && *save != '\0') ? save : "{}";
        cJSON *result = knx_capability_call(tool, args);
        char *text = (result != NULL) ? cJSON_PrintUnformatted(result) : NULL;
        console_write(text != NULL ? text : "(无结果)");
        console_write("\n");
        if (text != NULL) {
            cJSON_free(text);
        }
        cJSON_Delete(result);
        return;
    }
    if (strcmp(cmd, "voice") == 0) {
        console_voice(&save);
        return;
    }
    if (strcmp(cmd, "audio") == 0) {
        console_audio(&save);
        return;
    }
    if (strcmp(cmd, "skills") == 0) {
        char *buf = heap_caps_malloc(2048, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (buf != NULL && claw_adapter_skills_catalog(buf, 2048) == ESP_OK) {
            console_write(buf);
            console_write("\n");
        } else {
            console_write("Agent 还没启动，技能目录暂不可用\n");
        }
        heap_caps_free(buf);
        return;
    }
    if (strcmp(cmd, "preset") == 0) {
        char *name = strtok_r(NULL, " ", &save);
        if (name == NULL) {
            console_write("用法：/preset deepseek|dashscope|openai|moonshot\n");
            return;
        }
        for (size_t i = 0; i < sizeof(s_presets) / sizeof(s_presets[0]); i++) {
            if (strcmp(s_presets[i].name, name) != 0) {
                continue;
            }
            const char *names[3] = { "backend", "url", "model" };
            const char *values[3] = { "openai_compatible", s_presets[i].base_url, s_presets[i].model };
            console_set_fields(names, values);
            return;
        }
        console_printf("未知的服务商：%s\n", name);
        return;
    }
    if (strcmp(cmd, "key") == 0) {
        char *value = strtok_r(NULL, " ", &save);
        if (value == NULL) {
            console_write("用法：/key <api-key>\n");
            return;
        }
        esp_err_t err = claw_adapter_llm_set(s_adapter, "llm_api_key", value);
        if (err != ESP_OK) {
            console_printf("API Key 被拒绝：%s\n", esp_err_to_name(err));
            return;
        }
        console_apply(); /* prints the masked summary, never the key */
        return;
    }
    if (strcmp(cmd, "auth") == 0) {
        char *value = strtok_r(NULL, " ", &save);
        if (value == NULL) {
            console_write("用法：/auth bearer|api-key|none\n");
            return;
        }
        if (claw_adapter_llm_set(s_adapter, "llm_auth_type", value) != ESP_OK) {
            console_write("取值只能是 bearer / api-key / none\n");
            return;
        }
        console_apply();
        return;
    }
    if (strcmp(cmd, "set") == 0) {
        char *name = strtok_r(NULL, " ", &save);
        char *value = strtok_r(NULL, " ", &save);
        if (name == NULL || value == NULL) {
            console_write("用法：/set <字段> <值>（字段例 timeout / max_tokens / model）\n");
            return;
        }
        const char *field = field_of(name);
        esp_err_t err = claw_adapter_llm_set(s_adapter, field, value);
        if (err != ESP_OK) {
            console_printf("设置 %s 失败：%s\n", field, esp_err_to_name(err));
            return;
        }
        console_apply();
        return;
    }
    if (strcmp(cmd, "new") == 0) {
        esp_err_t err = claw_adapter_session_restart(s_adapter);
        console_printf("新会话：%s（session %u）\n", esp_err_to_name(err),
                       (unsigned)claw_adapter_session_id(s_adapter));
        return;
    }
    if (strcmp(cmd, "stop") == 0) {
        esp_err_t err = claw_adapter_interrupt(s_adapter);
        console_printf("打断：%s\n", esp_err_to_name(err));
        return;
    }
    if (strcmp(cmd, "net") == 0) {
        console_net(strtok_r(NULL, " ", &save));
        return;
    }
    if (strcmp(cmd, "netloop") == 0) {
        char *host = strtok_r(NULL, " ", &save);
        char *count = host != NULL ? strtok_r(NULL, " ", &save) : NULL;
        console_netloop(host, count);
        return;
    }
    if (strcmp(cmd, "dns") == 0) {
        console_dns(strtok_r(NULL, " ", &save));
        return;
    }
    if (strcmp(cmd, "tls") == 0) {
        console_tls(strtok_r(NULL, " ", &save));
        return;
    }
    if (strcmp(cmd, "status") == 0) {
        console_printf("\nagent=%s session=%u llm=%s wifi=%s ip=%s 丢弃事件=%u 控制台栈剩余=%u B\n"
                       "内部 RAM %u B（最大块 %u B），PSRAM %u B\n",
                       claw_adapter_is_started(s_adapter) ? "started" : "stopped",
                       (unsigned)claw_adapter_session_id(s_adapter),
                       claw_adapter_llm_ready(s_adapter) ? "ready" : "not configured",
                       wifi_hosted_is_connected() ? "connected" : "disconnected", wifi_hosted_ip(),
                       (unsigned)claw_adapter_dropped_events(s_adapter),
                       (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        console_report_llm("LLM：");
        return;
    }
    console_printf("未知命令 /%s，/help 看全部命令\n", cmd);
}

static void console_send(const char *text)
{
    if (!claw_adapter_is_started(s_adapter)) {
        console_write("Agent 还没就绪（看日志 claw selftest）\n");
        return;
    }
    if (!claw_adapter_llm_ready(s_adapter)) {
        console_write("还没配置在线模型：/preset deepseek 然后 /key <api-key>\n");
        return;
    }
    if (!wifi_hosted_is_connected()) {
        console_write("网络未连接，等 Wi-Fi 连上再发（/status 可看状态）\n");
        return;
    }
    if (s_turn_busy) {
        console_write("（上一轮还在回答，这条会排队）\n");
    }
    esp_err_t err = claw_adapter_submit(s_adapter, text);
    if (err != ESP_OK) {
        console_printf("发送失败：%s\n", esp_err_to_name(err));
        return;
    }
    s_turn_busy = true;
    s_streaming = false;
}

static void console_task(void *arg)
{
    (void)arg;
    char line[CLAW_CONSOLE_LINE_MAX];
    size_t len = 0;

    console_write("\n[claw] 串口对话已就绪：直接输入中文回车发送，/help 看命令\n");
    if (!claw_adapter_llm_ready(s_adapter)) {
        console_report_llm("LLM：");
    }
    console_write("you> ");
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (c == 0x0D || c == 0x0A) {
            if (len == 0) {
                continue;
            }
            line[len] = '\0';
            console_write("\n");
            if (line[0] == '/') {
                console_command(line + 1);
            } else {
                console_send(line);
            }
            len = 0;
            console_write("you> ");
            continue;
        }
        if (c == 0x08 || c == 0x7F) {
            /* drop one whole UTF-8 character */
            while (len > 0 && ((unsigned char)line[len - 1] & 0xC0) == 0x80) {
                len--;
            }
            if (len > 0) {
                len--;
            }
            continue;
        }
        if (c < 0x20) {
            continue;
        }
        if (len + 1 < sizeof(line)) {
            line[len++] = (char)c;
        }
    }
}

esp_err_t claw_console_start(claw_adapter_t *adapter)
{
    if (adapter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_task != NULL) {
        return ESP_OK;
    }
    s_adapter = adapter;
    if (s_out_lock == NULL) {
        s_out_lock = xSemaphoreCreateMutex();
        if (s_out_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (xTaskCreateWithCaps(console_task, "claw_console", CLAW_CONSOLE_STACK, NULL, CLAW_CONSOLE_PRIO, &s_task,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        s_task = NULL;
        ESP_LOGE(TAG, "console task not started");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void claw_console_on_event(const claw_event_t *event)
{
    if (event == NULL) {
        return;
    }
    switch (event->type) {
    case CLAW_EVENT_READY:
        console_printf("\n[claw] %s (session %u)\n", event->text != NULL ? event->text : "ready",
                       (unsigned)event->session_id);
        break;
    case CLAW_EVENT_TEXT_DELTA:
        if (event->text == NULL) {
            break;
        }
        if (!s_streaming) {
            console_write("\nAI> ");
            s_streaming = true;
        }
        console_write(event->text);
        break;
    case CLAW_EVENT_TEXT:
        if (s_streaming) {
            console_write("\n");
            s_streaming = false;
        } else if (event->text != NULL) {
            console_printf("\nAI> %s\n", event->text);
        }
        break;
    case CLAW_EVENT_TOOL_CALL:
        console_printf("\n[工具] %s\n", event->text != NULL ? event->text : "-");
        break;
    case CLAW_EVENT_TOOL_RESULT:
        console_printf("\n[工具结果] %s (%s)\n", event->text != NULL ? event->text : "-",
                       event->error_code == 0 ? "ok" : "failed");
        break;
    case CLAW_EVENT_ERROR:
        if (s_streaming) {
            console_write("\n");
            s_streaming = false;
        }
        console_printf("\n[错误] %s\n", event->text != NULL ? event->text : "agent error");
        s_turn_busy = false;
        break;
    case CLAW_EVENT_DISCONNECTED:
        if (s_streaming) {
            console_write("\n");
            s_streaming = false;
        }
        console_write("\n[claw] 会话断开，正在重建…\n");
        s_turn_busy = false;
        break;
    case CLAW_EVENT_TURN_END:
        if (s_streaming) {
            console_write("\n");
            s_streaming = false;
        } else {
            console_write("\n");
        }
        s_turn_busy = false;
        break;
    default:
        break;
    }
}
