# ESP-Claw 集成 — Phase 0 工程审计报告

审计日期：2026-12-27　审计方式：**只读检查**（未改动任何源码/配置）

对应 PDF：`ESP32-P4 KNX AI Smart Panel 720 ESP-Claw 集成方案.pdf` §14 Phase 0、§15 强制规则。

---

## 1. 环境与目标（实测）

| 项 | 实测值 | PDF 要求 | 结论 |
|---|---|---|---|
| ESP-IDF | `idf.py --version` → **ESP-IDF v6.1.1-dirty**（`E:\Espressif\esp-idf-v6.1.1`） | 固定 6.1.1 | ✅ |
| Target | `CONFIG_IDF_TARGET="esp32p4"` | ESP32-P4 | ✅ |
| C 库 | `CONFIG_LIBC_PICOLIBC=y` + `CONFIG_LIBC_PICOLIBC_NEWLIB_COMPATIBILITY=y`，**`CONFIG_LIBC_NEWLIB` 未设** | ESP-Claw 预编译 Rust 库用 Newlib ABI | ❌ **阻塞项 B1** |
| LVGL | 9.6.1（`managed_components/lvgl__lvgl`） | LVGL 9.6 | ✅ |
| 无线 | ESP-Hosted 3.1.0（协处理器 ESP32-PICO-D4，SDIO slot 1） | 沿用现有 ESP-Hosted | ✅ |
| 文件系统 | LittleFS（`littlefs` 分区 8 MB，`joltwallet__littlefs`），KNX EEPROM 在 `/littlefs/knx_eeprom.bin` | 沿用现有 LittleFS | ✅ |
| Flash | 32 MB，`CONFIG_ESPTOOLPY_FLASHSIZE_32MB=y` | — | ✅ |
| PSRAM | 32 MB，`CONFIG_SPIRAM_MODE_HEX` + `CONFIG_SPIRAM_SPEED_200M` | 启动检测 PSRAM | ✅（已有；Agent 侧还需按 PDF §12 做不可用时的降级） |
| 屏幕 | FL7702NI 720×720 MIPI-DSI（`board_fl7702ni`） | 720×720 | ✅ |
| 音频 Codec | ES8389 + TC8002D（`board_es8389`，I2S0 **仅 TX**） | ES8389 + 双麦克风 | ⚠️ **缺口 G1** |
| 语音前端 | **无 esp-sr / WakeNet / AFE / VAD / AEC**（`managed_components` 里没有 `espressif__esp-sr`） | 需 ESP-SR | ❌ **缺口 G2** |

## 2. 现有组件（保留，不移动、不重写）

本地组件（`ESP32P4/components/`，21 个）：
`audio_manager`、`board_es8389`、`board_fl7702ni`、`board_w25q128`、`bt_audio`、`device_model`、`font_storage`、`haptic`、`knx_app`、`knx_service`、`lottie_storage`、`mp3_player`、`ota_service`、`panel_log`、`resource_manager`、`sd_card`、`system_service`、`touch_sound`、`weather_service`、`wifi_hosted`

托管组件（`managed_components/`，22 个）：
`espp__base_component`、`espp__base_peripheral`、`espp__cli`、`espp__drv2605`、`espp__format`、`espp__logger`、`espressif__cmake_utilities`、`espressif__esp_asrc`、`espressif__esp_audio_codec`、`espressif__esp_audio_effects`、`espressif__esp_audio_simple_player`、`espressif__esp_codec_dev`、`espressif__esp_hosted`、`espressif__esp_muxer`、`espressif__gmf_audio`、`espressif__gmf_core`、`espressif__gmf_fft`、`espressif__gmf_io`、`espressif__usb`、`espressif__usb_host_uac`、`joltwallet__littlefs`、`lvgl__lvgl`

> 注：**没有** `espressif__esp-sr`（语音识别套件）。`espressif__esp_asrc` 是 ASRC 重采样，不是语音识别。

GUI 代码（`ESP32P4/gui/`，直接进 main 构建，不是独立组件）：
`ui_core`（LVGL 任务/显示/输入/主题/事件队列）、`ui_nav`（页面栈 + 页接口）、`ui_pages`（home/function/music/settings/screensaver/task_list/weather…）、`ui_widgets`（自绘控件库）。

## 3. 构建体系

- 根 `CMakeLists.txt` + `main/CMakeLists.txt`；组件经 `EXTRA_COMPONENT_DIRS` 加入 `components/*`、`gui/*`。
- `sdkconfig` 与 `sdkconfig.defaults` 都在版本库里；`CONFIG_PARTITION_TABLE_CUSTOM=y`，表文件 `partitions.csv`。
- `CONFIG_FREERTOS_HZ=1000`、`CONFIG_ESP_MAIN_TASK_STACK_SIZE=3584`。

### 分区表（现状）

| Name | Type | Offset | Size |
|---|---|---|---|
| nvs | data/nvs | 0x9000 | 24 KB |
| phy_init | data/phy | 0xF000 | 4 KB |
| otadata | data/ota | 0x10000 | 8 KB |
| ota_0 | app/ota_0 | 0x20000 | **4 MB** |
| ota_1 | app/ota_1 | 0x420000 | **4 MB** |
| littlefs | data/littlefs | 0x820000 | 8 MB |

- 已用 0x0 – 0x1020000（16.1 MB / 32 MB）→ **尾部 16 MB 空闲**。
- 当前 `knx_smart_panel_720.bin` = **3297 KB**（3.22 MB）→ 4 MB OTA 分区余量只有 **~0.78 MB**。

## 4. 关键接口盘点（集成落点）

### 4.1 KNX（`components/knx_service`，栈 = OpenKNX/knx V2.4.0 + OpenKNX/tpuart 1.1.0）

- 生命周期/状态：`knx_service_init()/start()/stop()`、`knx_service_configured()/online()/get_status()`、`knx_service_prog_mode()/set_prog_mode()`
- 组对象：`knx_go_bind(ko, dpt, cb, user_data)`、`knx_go_write(ko, value)`、`knx_go_read(ko, &value)`、`knx_go_request_read(ko)`、`knx_go_binding_count()`
- ETS 参数内存：`knx_param_read()/knx_param_data()`（`KNX_PARAM_MEMORY_MAX = 14336`）
- 未编程（`knx_service_configured()==false`）时所有 `knx_go_*` 返回 `ESP_ERR_INVALID_STATE` → **AI 工具必须显式处理该状态**
- 常量：`KNX_KO_MAX = 2048`、`KNX_KO_BINDINGS_MAX = 96`

### 4.2 设备模型 / 设备注册表来源（`components/device_model`）

数据来自 ETS 应用定义 `KNX_Smart_Panel_720.xml`（`tools/gen_device_model.py` 生成 `device_model_xml.c`）；ETS 已编程时改用 ETS 参数内存里的实际配置（`device_model_load_xml()`）。**无需硬编码任何设备**。

- 房间/设备/字段：`dm_room_count()/dm_room_get()`、`dm_device_count()/dm_device_get()/dm_device_find()`、`dm_field_count()/dm_field_get()/dm_field_find(device_id, type)`
- 绑定信息：`dm_field_t.ko` / `ko_fb` / `dpt` / `bound` / `valid` / `value` / `last_update_ms`
- 设备种类：`DM_KIND_LIGHT/DIMMER/AIR_CONDITIONER/CURTAIN/SCENE_PANEL/SENSOR/FLOOR_HEATING/SOCKET`
- 字段类型：`DM_FIELD_POWER/LEVEL/POSITION/TARGET_TEMP/CURRENT_TEMP/MODE/FAN/HUMIDITY/PM25/CO2/SCENE/COLOR/ACTIVE/LOCK`
- 控制：`dm_set_power()/dm_set_level()/dm_set_position()/dm_set_target_temp()/dm_set_mode()/dm_set_fan()/dm_activate_scene()/dm_set_color()`、`dm_field_write()`、`dm_field_request_read()`
- 状态：`dm_field_get_value()/dm_get_bool()/dm_get_int()/dm_get_float()/dm_field_is_valid()`
- 面板对象：`dm_system_count()/dm_system_get()/dm_system_value()/dm_system_write()`
- 规模上限：`DM_ROOM_MAX 16`、`DM_DEVICE_MAX 48`、`DM_FIELD_MAX 160`

### 4.3 音频（`components/audio_manager` + `components/board_es8389`）

- `audio_manager_init()/open(rate,ch)/write(pcm,len)/close()/flush()/set_volume()/set_muted()/set_output()/output()`
- 本机输出：64 KB PSRAM 环形缓冲 + `audio_feed` 任务（优先级 6，PSRAM 栈）→ `board_es8389_write()` → I2S0 TX
- 蓝牙输出：同一环形缓冲，`bt_audio_set_pcm_source()` 拉取
- **`board_es8389.c`：`i2s_new_channel(&chan_cfg, &s_i2s_tx, NULL)`（无 RX 通道），`.din = GPIO_NUM_NC /* ASDOUT (ADC) is not used by the player */`** → 采集通路完全没有
- 音频所有权：`audio_manager` 是唯一所有者（PDF §12）；语音侧必须在 board_es8389/audio_manager 内加 RX，**不得另起第二套 I2S 驱动**

### 4.4 网络（`components/wifi_hosted`）

- 协处理器电源/链路：`wifi_hosted_init()`、`wifi_hosted_cp_acquire/release(user_bit)`、`wifi_hosted_cp_is_on()`
- Wi-Fi 状态：`ui_event` 的 `UI_EVENT_WIFI_STATUS`（bit0=on，bit1=connected）、`ui_nav_set_wifi()/set_wifi_on()`
- 现有出网范例：`components/weather_service`（HTTPS + JSON，Open-Meteo）→ LLM/ASR/TTS 的 HTTPS 可复用同一套（`esp_http_client`/`esp-tls`/mbedtls 已链接）

### 4.5 LVGL 任务架构（`gui/ui_core`、`gui/ui_nav`）

- LVGL 任务：栈 **32 KB 在 PSRAM**，**优先级 5，钉在 core 1**；LVGL 堆 / draw buffer / PPA 刷屏都在 PSRAM
- 锁：`ui_core_lock()/ui_core_unlock()`（递归互斥量）——**任何非 LVGL 任务改 UI 必须持锁**
- 页面：`ui_page_desc_t{id,title,icon,show_in_nav,hide_nav_bar,create,destroy,on_show,on_hide,on_event}` + `ui_nav_register_page()` / `ui_nav_goto()` / `ui_nav_push()` / `ui_nav_back()`，上限 `UI_NAV_MAX_PAGES 16`
- 跨任务事件：`ui_event_post(&evt)`（固定大小 `ui_event_t`，自定义类型从 `UI_EVENT_CUSTOM = 0x100` 起）→ UI 任务 `ui_event_dispatch()` 派发
- 中文显示/输入已具备：`font_storage` + 外部字库分区、`ui_ime_pinyin_dict` 拼音输入法
- 结论：AI 对话页应作为**一个 `ui_page_desc_t` 页面**注册进 `ui_nav`，事件走 `ui_event_post()`；符合 PDF §10「Agent Task 不得直接调用 LVGL API」。

## 5. ESP-Claw 官方核查（细节见 `03_espclaw_official_check.md`）

- 仓库 `espressif/esp-claw` 存在，`master @ 1402b2f`（2026-12-26），tag `v0.1.0` / `v0.2.0`
- 结构：`agent-framework/`（Rust workspace：`claw-cabi` = C ABI、`claw-sys` = ESP-IDF 适配）+ `components/runtime/{agent_host,app_registry,claw_lua_runtime}` + `components/{foundation,media,network,ui,compat,lua_modules}`
- **预编译 Rust 静态库在位**：`agent-framework/crates/claw-cabi/prebuilt/esp32p4/libclaw_cabi.a.zst`（697 KB；另有 c5/s3/s31）
- **ABI 校验**：`agent-framework/crates/claw-sys/csrc/claw_rs_idf_compat.c` 编译期 `#error`/`_Static_assert`：`ESP_IDF_VERSION >= 6.1.0` ✅、**`CONFIG_LIBC_NEWLIB` 必须为 y** ❌、`O_APPEND/O_CREAT/O_TRUNC`、`EAGAIN/EINPROGRESS`、HTTP 事件枚举、`claw_rs_http_config_t` 偏移；官方 `docs/troubleshooting.md`：**不要禁用 guard**
- 解压预编译库要 `zstd` CLI（`agent-framework/CMakeLists.txt` 里 `find_program(zstd)`）→ **本机没装（阻塞项 B2）**
- 官方 `application/edge_agent/partitions_32MB.csv`：**ota_0/ota_1 各 8 MB** → 本机 4 MB OTA 分区装不下（阻塞项 B3）
- 官方 `application/edge_agent/sdkconfig.defaults` 同款 `CONFIG_LIBC_NEWLIB=y`（注释：*The pinned Rust std/prebuilt archives use the Newlib ABI, not Picolibc*）
- **工具/能力注册方式**：`claw_agent.h`（claw-cabi）里**没有**「C 工具 + JSON Schema 注册」函数；`claw_agent_init()` 注释为 *registers capability tools*，面向 Agent 的能力面是 **Lua 模块**（`components/lua_modules/lua_module_*`）+ Skill。按 PDF §7「不得擅自假设官方支持某种工具注册函数」，KNX 工具在 Phase 3 按官方 `lua_module_*` 范例实现，内部再调 `device_model`/`knx_service` 的 C API。

## 6. 与 PDF 的差距清单（Gap list）

| 编号 | 差距 | 影响 Phase | 处理方式 |
|---|---|---|---|
| B1 | libc 是 picolibc，ABI guard 要求 Newlib | 1 | 改 `CONFIG_LIBC_NEWLIB=y`（官方 edge_agent 同款），**需确认** |
| B2 | 本机无 `zstd`，CMake 解压预编译 Rust 库要用 | 1 | 装 zstd；或用 `python-zstandard` 预先解压到 `agent-framework/target/riscv32imafc-esp-espidf/release/libclaw_cabi.a` |
| B3 | OTA 分区 4 MB（现 app 3.22 MB），官方参考 8 MB | 1 | 扩 `partitions.csv`（32 MB flash 尾部 16 MB 空闲），**需确认** |
| B4 | 无 `espressif/esp-sr`（WakeNet/AFE/VAD/AEC/NS） | 4 | 从组件仓库加 esp-sr + 中文唤醒词模型 |
| G1 | `board_es8389` 只有 I2S TX（`din = GPIO_NUM_NC`），无麦克风采集 | 4 | 在 board_es8389/audio_manager 内加 I2S RX + ES8389 ADC |
| G2 | 没有 ASR / TTS 的 HTTPS 客户端 | 2/4 | 新建（与 LLM Provider 共用 HTTP/JSON 基建） |
| G3 | 没有 API Key 安全存储/脱敏封装 | 2 | NVS 存 Key + 日志脱敏 |
| G4 | 没有 AI 页面/对话控件 | 5 | `ui_ai` 组件 + 注册 `ui_page_desc_t` |
| G5 | 内部 RAM 余量小（开机后 146 KB 空闲 / 最大块 106 KB） | 1–4 | 见 `02_resource_budget.md`：Agent/AFE 大缓冲放 PSRAM |

## 7. Phase 0 结论

1. 现有工程结构清晰：KNX（`knx_service` + `device_model`）、音频（`audio_manager`）、网络（`wifi_hosted`）、LVGL（`ui_core`/`ui_nav`）都有现成且足够的 C API；PDF 要求的 5 个新组件（`claw_adapter`、`knx_capability`、`voice_capability`、`device_registry`、`ui_ai`）可以只做「薄封装」，**不需要改动任何现有驱动**。
2. 进入 Phase 1 之前必须先解决 **B1（libc）/B2（zstd）/B3（分区）** 三个阻塞项；B1、B3 要改现有 `sdkconfig`/`partitions.csv`，按 PDF §15「不得随意修改 sdkconfig」，本报告提交后等确认再改。
3. Phase 4 语音缺口最大：ESP-SR 组件、麦克风采集通路、ASR/TTS 客户端都不存在，按 Phase 4 单独立项。

## 8. 前置改动执行记录（用户 2026-12-27 确认后）

| 项 | 结论 | 结果 |
|---|---|---|
| B1 libc | 用户确认执行 | `sdkconfig`/`sdkconfig.defaults` 改 `CONFIG_LIBC_NEWLIB=y`（picolibc 关闭）；全量重编通过；**内部 RAM 空闲 146,459 → 169,131 B（+22.7 KB）**，app +52 KB |
| B3 分区 | 用户确认执行 | `partitions.csv`：ota_0 0x20000/8M、littlefs 0x820000/8M（**原位不动**，KNX EEPROM 不丢）、ota_1 0x1020000/8M；已整片烧录验证 |
| B2 zstd | 用户确认**由用户侧安装** | Phase 1 构建前用 `zstd --version` 复核 |
| 版本锁定 | 用户确认 | ESP-Claw `master @ 1402b2f`（`1402b2f8a754453e467dc8fa37ae2b5822856bb0`） |
| 回归测试（B1+B3 烧录后 95 s 串口） | 通过 | PPA/LVGL 刷屏、屏保深色表盘、ES8389、MP3 播放器、SD 8 MHz 挂载、KNX/DPT/device_model 自检、天气 HTTPS、Wi-Fi 全部正常，无 panic/assert（详见 `02_resource_budget.md` §1.2） |

> 注意：分区表变了，旧 4 MB 布局的设备**必须整片烧一次**（`idf.py flash`，含分区表和 `ota_data_initial.bin`），之后 A/B OTA 才按 8 MB 槽工作。
