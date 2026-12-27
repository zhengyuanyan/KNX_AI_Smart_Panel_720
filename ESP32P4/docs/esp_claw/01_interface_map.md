# ESP-Claw 集成 — 接口映射表

对应 PDF §14 Phase 0 交付物「接口映射表」。左列是 PDF 里的要求，右列是**官方真实 API**（来自 `espressif/esp-claw` `master @ 1402b2f` 的头文件）与**现有工程落点**。

> 所有 ESP-Claw 函数名/结构体名均取自克隆下来的官方源码，未虚构：
> - `agent-framework/crates/claw-cabi/include/claw_agent.h`（claw-cabi C ABI）
> - `components/runtime/agent_host/include/agent_host.h`（Agent Host C API）

---

## 1. claw_adapter（PDF §5 的 9 个自定义接口 → 官方调用）

`claw_adapter_*` 是**项目自定义封装**（PDF 明确说明不是官方 API），内部映射如下：

| 自定义接口（PDF §5） | 官方真实 API | 说明 |
|---|---|---|
| `claw_adapter_create()` | `claw_agent_init(const claw_agent_config_t *)` + `agent_host_create(const agent_host_config_t *, agent_host_handle_t *)` | 官方注释：`agent_host_create()` 可在 `claw_agent_init()` 之前；Rust AgentSystem 的 init/start/stop/deinit 由应用管理 |
| `claw_adapter_start()` | `claw_agent_link_api(const claw_agent_api_config_t *, ...)` → `claw_agent_start()` | `claw_agent_start()` = *Activates the registered tool set and enables session operations* |
| `claw_adapter_session_create()` | `agent_host_session_create(handle, const claw_execution_context_t *ctx, ...)` → `claw_agent_session_create(persistence, ...)` | 两步：host 记录归属 + Rust 侧建 session |
| `claw_adapter_submit(text)` | `agent_host_session_open()` → `agent_host_session_submit(handle, ctx, text, ...)`（Rust 侧 `claw_agent_session_submit(session_id, text)`） | host 封装了 open/submit 的路由与回执 |
| `claw_adapter_interrupt()` | `agent_host_session_interrupt(handle, ctx, ...)`（另有 `agent_host_session_cancel()`） | 对应 Rust `claw_agent_session_interrupt/cancel` |
| `claw_adapter_register_callback()` | `agent_host_config_t.on_event`（主事件汇）或 `agent_host_add_observer()`（观察者，可拦截 claim） | 每 host 最多 `AGENT_HOST_MAX_OBSERVERS = 4` |
| `claw_adapter_stop()` | `agent_host_stop(handle, timeout_ms)` + `claw_agent_stop()` | |
| `claw_adapter_destroy()` | `agent_host_delete(handle)` + `claw_agent_deinit()` | |

### 事件映射（PDF §6）

| 官方事件 | 真实定义 | 映射到 `claw_event_type_t` |
|---|---|---|
| `AGENT_HOST_STREAM` | `agent_host_event_kind_t`，`event->event` 指向 `claw_agent_event_t` | 按 `claw_agent_event_t.kind` 细分（见下） |
| `AGENT_HOST_RESPONDED` | 待审批输入被回答，带 `request_id` / `approval_code` | `CLAW_EVENT_TOOL_RESULT`（或审批流） |
| `AGENT_HOST_DELETED` | session 被删除 | `CLAW_EVENT_TURN_END` + 释放会话状态 |
| `OUTPUT_END` | `agent_host_event_t.text` = 该轮完整聚合文本（`OUTPUT_DELTA` 需 `emit_output_deltas=true` 才发） | `CLAW_EVENT_TEXT` |
| `CLAW_AGENT_EVENT_KIND_TOOL_STARTED`(14) | 已授权的工具开始执行 | `CLAW_EVENT_TOOL_CALL` |
| `CLAW_AGENT_EVENT_KIND_TOOL_RESULT`(7) | 单个工具结果（`ok` + 有界 preview） | `CLAW_EVENT_TOOL_RESULT` |
| `CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END`(8) | 一批工具调用结束 | — |
| 内存释放 | `claw_agent_event_free(claw_agent_event_t *)`（Rust 侧 event 必须释放） | host 自己的 `agent_host_event_t` 是 **borrowed**（无需释放，但 `text` 在回调返回后失效 → 必须复制，符合 PDF §6） |

- `agent_host_event_t` 字段：`kind / session_id / turn_id / approval_code / request_id / event / route / text` → 覆盖 PDF §6 要求的 Session ID / Turn ID / Request ID / Tool Calling。
- 轮次结果：`agent_host_activity_t.last_result` = `AGENT_HOST_TURN_NONE/SUCCEEDED/FAILED/CANCELLED/INTERRUPTED` → 覆盖 PDF §6 的成功/失败/取消/中断。
- 约束（官方注释，正好对应 PDF §6）：**主事件汇回调里不得调用 `agent_host_stop()/agent_host_delete()`**；观察者回调里**不得调用 agent_host 服务**（PDF 原话：“不得从 Observer 回调中重新调用 Agent Host Service”）。
- 背压：主事件汇对 `OUTPUT_END` 返回 `ESP_ERR_NOT_FINISHED` 可让 host 稍后重试（PDF §6「使用独立事件队列」→ adapter 内部队列满时返回该码）。

## 2. KNX Capability（PDF §7）

> **Phase 3 已落地**（2026-12-27）：下面的落点就是当前实现，文件在 `components/knx_capability/`（工具 + Lua
> 模块 + Skill）与 `components/device_registry/`（§3 的注册表），实测记录见
> [`06_phase3_knx_capability.md`](06_phase3_knx_capability.md)。

ESP-Claw 的工具面是 **Lua 模块 + Skill**（`components/lua_modules/lua_module_*`，`claw_agent_init()` 会 *registers capability tools*）。`claw_agent.h` 中**不存在**「C 工具 + JSON Schema」注册函数，因此工具按官方 Lua 模块方式注册，内部调下表里的 C API。参数校验/权限/超时/日志都在 C 侧完成后再返回给 Lua。

| PDF 要求的工具 | 现有 C API（落点） | 参数校验点 |
|---|---|---|
| `knx.device.list` | `dm_room_count()/dm_room_get()`、`dm_device_count()/dm_device_get()` | 分页上限 |
| `knx.device.status` | `dm_field_count()/dm_field_get()`、`dm_field_get_value()` / `dm_field_is_valid()` | `device_id` 存在且 `field.bound` |
| `knx.device.search` | `dm_device_get()` 遍历 + `strstr`（name/room/icon） | 关键字长度 |
| `knx.light.on` / `knx.light.off` | `dm_set_power(device_id, on)`（或 `dm_field_write(DM_FIELD_POWER)`） | kind ∈ {LIGHT, DIMMER, SOCKET}；`field_mask` 含 POWER |
| `knx.light.set_brightness` | `dm_set_level(device_id, 0..100)`（`DM_FIELD_LEVEL`） | 0–100 范围；kind=DIMMER |
| `knx.light.get_status` | `dm_get_bool(DM_FIELD_POWER)` + `dm_get_int(DM_FIELD_LEVEL)` | 设备存在 |
| `knx.climate.set_temperature` | `dm_set_target_temp(device_id, celsius)` | 量程（如 5–35 ℃） |
| `knx.climate.set_mode` | `dm_set_mode(device_id, mode)`（DPT 20.102） | 枚举合法性 |
| `knx.climate.set_fan_speed` | `dm_set_fan(device_id, 0..100)` | 0–100 |
| `knx.climate.get_status` | `dm_get_float(DM_FIELD_CURRENT_TEMP)` / `dm_get_int(DM_FIELD_MODE)` / `dm_get_int(DM_FIELD_FAN)` | |
| `knx.curtain.open` / `close` | `dm_set_position(device_id, 0|100)`（`DM_FIELD_POSITION`） | kind=CURTAIN |
| `knx.curtain.set_position` | `dm_set_position(device_id, 0..100)` | 0–100 |
| `knx.curtain.get_status` | `dm_get_int(DM_FIELD_POSITION)` | |
| `knx.scene.list` | `dm_device_count()` 过滤 `DM_KIND_SCENE_PANEL`，`dm_field_get(DM_FIELD_SCENE)` | |
| `knx.scene.activate` | `dm_activate_scene(device_id, scene_number)` | 场景号 1–64；**需二次确认**（PDF §13） |
| 底层总线读写 | `knx_go_write(ko, &value)`、`knx_go_read(ko, &value)`、`knx_go_request_read(ko)`（需要时） | `knx_service_configured()` 必须先为 true，否则 `ESP_ERR_INVALID_STATE`（PDF §6「错误码和错误信息」） |

- **Group Address / DPT 检查**：`dm_field_t.ko`（以及 `ko_fb`）与 `dm_field_t.dpt` 就是注册表里的真实 GA/DPT；**不解析、不编解码 DPT**（PDF §7 要求直接走现有 KNX Manager）。
- **读写权限**：`knx_device_info_t.readable/writable` 由 `dm_field_t.bound` + `dpt` + 设备 kind 推导（命令字段可写、状态字段只读），见 `knx_capability` 的 registry 实现。
- **超时**：`dm_field_request_read()` 之后若 `dm_field_is_valid()==false` 且 `knx_service_online()==false`，返回“总线不在线”错误码；工具整体超时由 adapter 的 turn 超时 + `agent_host_session_interrupt()` 兜底。

## 3. 设备注册表（PDF §8）

| PDF 字段（`knx_device_info_t`） | 现有数据源 | 备注 |
|---|---|---|
| `device_id` | `dm_device_t.id`（运行时 id，0..`DM_DEVICE_MAX`） | **不是** XML 通道号；通道号在 `dm_device_t.channel` |
| `name[64]` | `dm_device_t.name[24]`（+ 房间名拼接可更可读） | 来自 ETS XML / ETS 参数，**非硬编码** |
| `room[32]` | `dm_room_get(device.room_id)->name[24]` | |
| `group_address` | `dm_field_t.ko`（主命令 KO），状态 KO 在 `ko_fb` | KO 号 → 显示时按「主/中/子」拆分 |
| `dpt_type` | `dm_field_t.dpt`（`knx_dpt_t`） | |
| `readable` | `ko_fb != 0` 或字段本身为状态类型（`CURRENT_TEMP/HUMIDITY/PM25/CO2/POSITION`…） | |
| `writable` | 字段为命令类型（`POWER/LEVEL/POSITION/TARGET_TEMP/MODE/FAN/SCENE`）且 `knx_service_configured()` | |

- 实时状态一律再走 `dm_field_get_value()` / `knx_go_read()`（PDF §8 最后一句）。
- 面板自身对象（时间、屏幕、场景触发…）在 `dm_system_*()`，不进设备注册表。

## 4. 语音 Capability（PDF §9）

| PDF 接口 | 落点 | 现状 |
|---|---|---|
| `voice_capability_init()` | 初始化 ESP-SR AFE + 麦克风通路 + ASR/TTS 客户端 | ❌ ESP-SR 未装（B4），I2S RX 未接（G1） |
| `voice_capability_start()` | 起 AFE feed/fetch 任务、WakeNet 检测 | ❌ |
| `voice_capability_submit_text()` | → `claw_adapter_submit()` | 依赖 Phase 2 |
| `voice_capability_speak()` | → TTS HTTPS → `audio_manager_open()/write()` | 依赖 audio_manager（✅ 有 `write`） |
| `voice_capability_stop()` | 停 AFE/播放 | |
| 麦克风采集 | **必须扩 `board_es8389`（I2S RX）+ `audio_manager`（录音 API）**，不得另起 I2S | ⚠️ G1 |
| 播放 | `audio_manager_write()`（16 bit / 44.1 kHz，环形缓冲） | ✅ |

流程（PDF §9 图）中“本地唤醒和固定命令不依赖云端” → WakeNet 唤醒词 + 本地固定命令表（Phase 4 实现）。

## 5. LVGL AI 界面（PDF §10）

| PDF 接口 | 落点 |
|---|---|
| `ui_ai_init()` | 注册 `ui_page_desc_t`（`ui_nav_register_page()`），订阅 `ui_event` |
| `ui_ai_post_event(const claw_event_t *)` | 把事件转成 `ui_event_t{type = UI_EVENT_CUSTOM + n}` 后 `ui_event_post()`（线程安全，固定大小 payload）→ UI 任务里 `ui_event_dispatch()` 更新控件 |
| `ui_ai_show()` / `ui_ai_hide()` | `ui_nav_goto("ai", NULL)` / `ui_nav_back()`（在 UI 任务/持 `ui_core_lock()` 时调用） |
| `ui_ai_add_message(is_user, text)` | 内部走同一条事件队列（长文本不能塞 `ui_event_t.text[48]` → 走 PSRAM 消息队列 + 在 UI 任务里取出，符合 PDF §6「不得把短生命周期指针直接传给 LVGL」） |

- 中文渲染：现有 `font_storage` 字库 + `ui_widgets` 文本控件；
- 消息/状态控件：新增 `ui_ai_chat.c` / `ui_ai_status.c`，复用 `ui_card`/`ui_button`/`ui_popup`。

## 6. 网络与模型服务（PDF §11）

| PDF 要求 | 落点 |
|---|---|
| 网络状态检测 | `UI_EVENT_WIFI_STATUS` / `ui_nav_set_wifi()` |
| LLM Provider / Endpoint / API Key / 模型名 | ESP-Claw 官方 LLM 设置：`components/runtime/agent_host/include/llm_settings.h`（+ `llm_settings.def`）+ `components/foundation/settings` |
| HTTP 超时/重试 | claw-sys 的 `claw_rs_http_init.c` / `claw_rs_http_poll.c`（Rust 侧 `esp_http_client` 封装）+ 现有 `weather_service` 的用法参考 |
| API Key 不入日志 | NVS 存 Key；`panel_log` 侧加脱敏（PDF §11/§13） |
| 断线恢复 / Session 错误恢复 | `agent_host_activity_t` + `agent_host_session_interrupt/close` + `claw_agent_session_*` 重试（Phase 6） |

## 7. 现有 vs 新增（资源所有权，PDF §12）

| 资源 | 唯一所有者 | ESP-Claw 侧如何用 |
|---|---|---|
| 音频 | `audio_manager`（+ `board_es8389`） | 通过 `audio_manager_*` / 新增录音 API，不直接碰 I2S |
| ESP-SR AFE | `voice_capability`（新增） | 同上 |
| KNX TP | `knx_service` | 只经 `knx_go_*` / `device_model` |
| Agent Session | `agent_host` | 只经 `claw_adapter_*` |
| LVGL | LVGL 任务（`ui_core`） | 只经 `ui_event_post()` / `ui_ai_*` |
| 设备信息 | `device_registry`（新增，数据来自 `device_model`/ETS） | 只读，不存第二份真相 |
