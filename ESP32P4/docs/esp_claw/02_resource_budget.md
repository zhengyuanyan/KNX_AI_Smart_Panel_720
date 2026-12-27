# ESP-Claw 集成 — 资源预算表

对应 PDF §14 Phase 0 交付物「资源预算表」、§12 资源和任务管理。

**标注约定**：`实测` = 本次审计量到的数；`初值` = 先给一个可用起点，**PDF §12 明确要求「任务优先级、栈大小、队列长度必须通过实际内存和负载测试确定，禁止凭经验直接定为最终值」→ 下表标 `初值` 的项都在对应 Phase 内用实测数据校准并回填**。

---

## 1. 现状实测

### 1.1 Phase 0 审计时（picolibc + 4 MB OTA）

| 资源 | 实测 | 说明 |
|---|---|---|
| 内部 SRAM 空闲（开机、Wi-Fi/BT 启动后） | **146,459 B**，最大连续块 **106,496 B** | 开机日志 `heap after radios` |
| PSRAM 空闲 | **30,429,828 B**（32 MB 里约 30 MB） | 同上 |
| app 镜像 | **3.22 MB**（3297 KB） | `build/knx_smart_panel_720.bin` |
| OTA 分区余量 | **~0.78 MB / 4 MB** | `partitions.csv` |
| Flash | 32 MB，已用 16.1 MB，**尾部 16 MB 未分配** | |

### 1.2 B1+B3 之后（Newlib + ota 8 MB，2026-12-27 实测）

| 资源 | 实测 | 变化 |
|---|---|---|
| 内部 SRAM 空闲 | **169,131 B**，最大连续块 **129,024 B** | **+22.7 KB**（Newlib 比 picolibc 省内部 RAM，对 ESP-Claw 预算有利） |
| PSRAM 空闲 | 30,429,920 B | 持平 |
| app 镜像 | **3349 KB**（3.27 MB） | +52 KB（Newlib） |
| OTA 分区 | ota_0 8 MB + ota_1 8 MB（littlefs 8 MB 原位） | 余量 ~4.7 MB |
| 回归（开机 95 s 抓串口） | PPA 刷屏、ES8389、MP3、SD 8 MHz、KNX/DPT/device_model 自检、天气 HTTPS、屏保深色表盘 **全部正常**，无 panic/assert | ✅ |
| LVGL 任务栈 | 32 KB，**PSRAM**，优先级 5，core 1 | `ui_core.c` |
| MP3 解码（GMF 管线） | 12 KB，PSRAM，优先级 5，core 0 | `mp3_player.c` |
| MP3 播放任务 | 12 KB，PSRAM，优先级 4 | 同上 |
| 音频环形缓冲 | 64 KB，PSRAM | `audio_manager.c` |
| audio_feed | 3 KB，PSRAM，优先级 6 | 同上 |

### 1.3 Phase 1 之后（`managed_components/esp_claw` + `claw_adapter` + `CONFIG_SPIRAM_XIP_FROM_PSRAM=y`，2026-12-27 实测）

| 资源 | 实测 | 说明 |
|---|---|---|
| 内部 SRAM 空闲（`heap: internal`，启动末尾） | **202,763 B**，最大连续块 **159,744 B** | 比 §1.2 少约 33 KB（XIP 相关的 PMP/MPU 结构、claw 队列/任务、`boot_stack_region_reserve()` 的 18 KB） |
| 内部 SRAM 空闲（`heap after radios`） | **99,679 B**，最大连续块 **60,416 B** | **Phase 2 之前最紧的一版**，后续每加缓冲都要重新量 |
| PSRAM 空闲 | **26.08 MB**（启动 26.27 MB） | XIP 把 `.text`+`.rodata`（3.2 MB + 0.9 MB）拷进 PSRAM，比 §1.2 少约 4 MB |
| app 镜像 | **~4.2 MB**（含 2.64 MB 的 `libclaw_cabi.a`、Lua 5.5、cJSON） | ota_0 = 8 MB，余量 ~3.8 MB |
| `claw_evt` 任务 | 6 KB，**PSRAM**，优先级 4 | `claw_event.c`，只做事件出队 + 回调 |
| 事件队列 | 16 项 × 512 B 文本，**PSRAM** | 满时丢最旧一条并计数（`claw_adapter_dropped_events()`） |
| `claw_selftest` 任务 | 6 KB，内部 RAM，优先级 3，只开机跑一次 | `main/app_main.c`（Phase 1 验收用，Phase 2 之后可去掉） |
| Agent Host 限额 | sessions 2 / streams 2 / pending 4 / output 8 KB / `emit_output_deltas=false` | `claw_adapter.c`，为 PDF §12 的内存上限保守取值 |
| 目录 | `/littlefs/claw/{agent,data,skills,results,tmp}` | 内部 8 MB littlefs 分区上，启动时 `mkdir -p` |
| XIP 的代价与坑 | `CONFIG_SPIRAM_XIP_FROM_PSRAM=y` **必须开** | ESP-Claw 的 Rust/Lua 线程栈在 PSRAM 里又要读写 littlefs/NVS，PSRAM 栈任务碰主 flash 就会 `assert(esp_task_stack_is_sane_cache_disabled())`（XIP=n 时实测在 `claw_adapter_start` 里直接断言）；**开 XIP 后内部堆会优先分 `0x4FFBAFC0..0x4FFBFBB0`（bootloader 栈区），所有开机 panic 的 `MTVAL` 都在这个区间**，因此 `app_main` 第一句 `boot_stack_region_reserve()` 把它占住（-18 KB 内部 RAM）：占住后 22/22 次开机 0 panic，不占时 9 次开机 3 次 panic |
| 回归（22 次开机 + 单次 75 s 抓串口） | `claw selftest PASSED`（每次）、PPA 刷屏、ES8389、MP3、SD 8 MHz、KNX/DPT/device_model 自检、天气 HTTPS、Wi-Fi 全部正常，无 panic/assert | ✅（屏是否闪蓝需肉眼确认，见 README 第 7 节） |

### 1.4 Phase 2 之后（在线 LLM + 串口对话控制台，2026-12-27 实测）

| 资源 | 实测 | 说明 |
|---|---|---|
| 内部 SRAM 空闲（`heap: internal`，启动末尾） | **203,323 B**，最大连续块 163,840 B | 持平（Phase 2 少在别处多） |
| 内部 SRAM 空闲（`heap after radios`） | **98,107 B**，最大连续块 **58,368 B** | 比 §1.3 的 99.7 KB 略低：控制台 10 KB 栈 + 恢复任务 3 KB + LLM 配置，同时把 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 从 16 KB 降到 4 KB 又省了约 12 KB |
| 内部 SRAM 余量：**一轮 Agent 对话进行中** | **83–119 KB**（`ALWAYSINTERNAL=4 KB` 时只有 15–23 KB，`/status` 实测过 `24479 B / 最大块 15872 B`） | 一轮对话约 65 KB 小块 `malloc`（Rust/Lua）。4 KB 阈值下这些块落在内部 RAM，剩 15–23 KB 时 esp_hosted 的 RX 复制 / lwIP pbuf / TLS 记录都抢不到，面板「发得出、收不到」（DNS 4 次重发无一应答）。`app_main()` 在驱动初始化完后 `heap_caps_malloc_extmem_enable(512)`，同一轮对话保持 83–119 KB，请求能到 DeepSeek（占位 Key 拿到 401）。详见 `05_phase2_agent_chat.md` §3.1 |
| 开机时保留 4 KB 阈值 | `heap: internal 203,315 B`（启动末尾，与原测持平） | 阈值一开机就设 512 B 会让 PPA/DMA2D 的 client/engine 结构体（`MALLOC_CAP_DEFAULT`）落进 PSRAM，完成中断里取自旋锁直接 Load access fault（实测 3 次开机全 panic）。所以放到运行时再降 |
| PSRAM 空闲 | 26.04 MB（启动 26.23 MB） | `MBEDTLS_EXTERNAL_MEM_ALLOC=y` 把两路 TLS 缓冲也放进 PSRAM |
| `claw_console` 任务 | 10 KB，内部 RAM，优先级 2 | `claw_console.c`（提交路径的 Rust 栈在调用者栈上，实测高水位 3.6 KB 剩余） |
| `claw_recover` 任务 | 3 KB，内部 RAM，优先级 3 | 断流后重建会话（会碰 littlefs，不能放 PSRAM 栈） |
| LLM 配置（`llm_settings_t`） | ~0.9 KB，PSRAM | NVS 命名空间 `claw_llm` / 记录 `cfg_llm`（官方 settings schema） |
| 事件队列 | 16 项 × 512 B，PSRAM | 开了 `emit_output_deltas`（流式片段也走这个队列；满了丢片段不影响 OUTPUT_END 的完整文本） |
| 6/6 次开机 | 0 panic，`claw selftest PASSED`；LVGL/PPA、ES8389、SD 8 MHz、MP3、KNX/device_model 自检、蓝牙 A2DP、天气（open-meteo 拿到数据）全部正常 | ✅ |

### 1.5 Phase 3 之后（KNX Capability，2026-12-27 实测）

| 资源 | 实测 | 说明 |
|---|---|---|
| 内部 SRAM 空闲（`allocation threshold` 那行，确定值） | **224,699 B** | Phase 2 同一行 225,851 B → 只少 **1,152 B**：工具表 `s_tools[24]` 576 B + 重复命令缓存 `s_last` 552 B（静态） |
| 内部 SRAM 空闲（`heap after radios`） | **113,031 B**，最大连续块 73,728 B | 回到 Phase 2 的量级（同一行有 ±20 KB 的 Wi-Fi/hosted 波动） |
| PSRAM 空闲 | 25.92 MB | 设备注册表 23 KB（见下）、Lua 模块表 |
| 设备注册表（`device_registry.c`） | **~23 KB，PSRAM** | `dr_device_t[48]` 5,376 B + `knx_device_info_t[160]` 17,280 B + 字段类型表 160 B。**第一版放静态 .bss，实测把内部 RAM 打掉 22.8 KB（224,699→201,871 B），已改 `heap_caps_calloc(..., MALLOC_CAP_SPIRAM)`**；初始化后只读，控制台任务和 Lua job 任务并发读没问题 |
| `knx_control` Skill 文档 | 5,644 B，flash `.rodata` | 写到 `/littlefs/claw/system/skills/knx_control/SKILL.md`，内容没变不重写（每次开机不额外写 flash） |
| Python/Lua 侧 | 无新增任务、无常驻缓冲 | 工具调用在调用者任务里跑（console 或 Lua job），cJSON 结果用完即释放；`knx.device.list` 之类的结果约 0.4–1 KB |
| 一次 `lua_exec` 调工具 | 无额外内部 RAM 峰值 | 工具表/注册表都是只读，cJSON 走 `malloc`（阈值 512 B → PSRAM） |
| 回归（开机 + 对话 + `/knxcall`） | 0 panic；`KNX capability self-test PASSED`、`device model self-test PASSED`、`claw selftest PASSED`；DeepSeek 两轮工具调用正常 | ✅ |

### 1.6 Phase 4 之后（语音：ESP-SR + 在线 ASR/TTS，实测）

内部 SRAM 才是瓶颈（PSRAM 一直很宽松）。`voice_afe.c` 每个阶段都打 `voice_heap_log()`：

| 阶段 | 内部 SRAM 空闲 | 增量 |
| --- | --- | --- |
| 开机 `heap: internal ...`（radios 之前） | 161,195 B | — |
| 模型镜像读进 PSRAM 并解析（`srmodel_load`） | 153,679 B | −7.5 KB |
| AFE 创建（NS + VAD + WakeNet10，Type FD / Low-Cost，`AFE_MEMORY_ALLOC_MORE_PSRAM`） | 135,355 B | −18.3 KB |
| MultiNet7 `create(mn7_cn, 3000)` | 117,995 B | −17.4 KB |
| 采集任务起来（`voice running`） | 117,631 B | −0.4 KB |

| 资源 | 实测 | 说明 |
|---|---|---|
| 语音整体（内部 SRAM） | **~44 KB** | 上面三段之和；栈/队列/缓冲全部 PSRAM |
| `heap after radios`（voice 关闭） | **100,771 B** | 对比 Phase 3 的 113,031 B：esp-sr 静态库（esp-dl/dl_lib/aecnet .bss）吃掉约 42 KB，`ESP_HOSTED_DFLT_TASK_FROM_SPIRAM=y` 又回收约 21 KB |
| `heap after radios`（voice 打开） | **60,047 ~ 63,819 B** | 低于 ~40 KB 时 ESP-Hosted 拿不到缓冲：Wi-Fi 只有 `station started` 拿不到 IP、`BT_HCI: command_timed_out`、之后所有 TLS 报 `getaddrinfo() returns 202` —— 所以必须开 `CONFIG_ESP_HOSTED_DFLT_TASK_FROM_SPIRAM=y` |
| PSRAM（voice 打开，radios 之后） | 14.6 MB 空闲 | 模型镜像 4 MB + AFE 1.2 MB + MultiNet 3.0 MB + 语音缓冲 |
| flash / 分区 | app **0x6916C0 / 槽 0x7F0000（7.75 MB，17% 余 = 1.44 MB）**；`model` 分区 0x1820000 / 4 MB（镜像 3,526,718 B） | **两个 OTA 槽都在 16 MB 以下**（ota_0 0x20000 / ota_1 0x810000，结束于 0x1000000），**littlefs 整块在 16 MB 以上**（0x1000000 / 8 MB）；`model` 也在 16 MB 以上，`esp_srmodel_init()` 的 mmap 失败 → 读进 PSRAM 再用 `srmodel_load()`。理由见 `07_phase4_voice.md` §2.1 |
| 任务 | `voice_afe` 10 KB PSRAM 栈，优先度 **2**；`voice` worker 10 KB PSRAM 栈，优先度 3；`voice_start` 6 KB PSRAM 栈（一次性） | 优先度 4 且不让出时「Agent 轮次 + AFE」把 IDLE1 饿死 → `task_wdt: - IDLE1 (CPU 1)`；现每轮 `vTaskDelay(1)` |
| 回归（开机 45~110 s，含 `/voice cmd`、`/voice rec`、`/voice ask`） | 0 panic、0 WDT；`local commands registered: 12 of 12`、`knx.light.on ... ok`、Agent 中文回复「→ TTS（404 DeepSeek）」 | ✅（在线 ASR/TTS 待服务商，见 `07_phase4_voice.md` §5.1） |
| 分区调整 + L2 128 B 行之后（2026-12-27 实测） | 5/5 次复位开机 0 panic / 0 WDT / 0 条 DBUS 超时；`boot: ota_0 00020000 007f0000` / `ota_1 00810000 007f0000` / `littlefs 01000000 00800000`；voice 正常起（`voice running`），Wi-Fi 拿到 IP，`heap after radios` 60,043 ~ 63,863 B | ✅ 128 B 行在仲裁修复（`l1_dcache_undef_op=0`）之后不再引发开机 panic |

## 2. 新增资源预算（初值 → 待实测校准）

### 2.1 内部 SRAM

| 项 | 预算 | 依据 | 状态 |
|---|---|---|---|
| claw-cabi Rust 运行时（Rust std heap、agent 状态机） | 需实测；**预算 64 KB** | 官方 `SPIRAM_XIP_FROM_PSRAM=y` / `SPIRAM_MALLOC_ALWAYSINTERNAL=0` 说明官方把大块都放 PSRAM | 待 Phase 1 实测 |
| `agent_host` 服务（记录/流/队列） | 由 `agent_host_config_t` 决定：`max_sessions=128 / max_streams=32 / max_pending_inputs=32 / max_output_bytes=32 KB` → 官方默认全开在内部 RAM 不可行 | 收紧到 `max_sessions=2 / max_streams=1 / max_pending_inputs=4 / max_output_bytes=8 KB` 再实测 | 待 Phase 1 实测 |
| `claw_adapter` 事件队列 + 文本复制缓冲 | 事件队列在 PSRAM；仅句柄在内部 | PDF §6「独立事件队列」 | 待实现 |
| `claw_adapter` 任务 | 栈 6 KB（PSRAM）+ TCB 内部 ~100 B | 只在事件回调里做拷贝/入队 | 初值 |
| ESP-SR AFE（WakeNet/AEC/NS） | **最大的不确定项**；官方建议 AFE 用 PSRAM、`AFE_CONFIG_...` 大缓冲走 PSRAM，内部 RAM 常见 20–40 KB | 需 Phase 4 实测 | 初值 |
| I2S RX DMA（麦克风，双麦） | 2 通道 ×（4 desc × 240 帧 × 4 B）≈ **8 KB 内部 DMA RAM** | 与现有 TX 同级（TX 现在 6×240×4 = 5.8 KB） | 初值 |
| `voice_capability` 任务（AFE feed/fetch） | 栈 4 KB × 2（PSRAM）+ TCB 内部 | | 初值 |
| `ui_ai` 页面（LVGL 对象/文本） | LVGL 堆在 PSRAM → 内部 RAM **≈0** | | ✅ |
| **合计（内部 RAM，不含 ESP-SR 大缓冲）** | **≈ 80 KB + ESP-SR** | 现有 146 KB 空闲 → **余量约 60 KB，偏紧** | 需 Phase 1/4 实测后决定是否回收 |

> 风险与预案：若 Phase 1 实测 Rust 运行时 + agent_host 超过 80 KB，优先回收现有常量内存（`DM_*_MAX` 表已在 PSRAM；可继续把 MP3/GMF 的固定缓冲降级或延迟创建），**不得**为了腾内存关掉 KNX/LVGL 功能。

### 2.2 PSRAM（30.4 MB 空闲，压力最小）

| 项 | 预算 | 说明 |
|---|---|---|
| Agent Context / 会话历史 / 输出聚合 | 1–2 MB | `max_output_bytes` 上限 256 KB/流 × 少量流 |
| 对话消息历史（UI 侧） | 256 KB | |
| JSON / HTTP 收发缓冲 | 128 KB | |
| 事件队列 + 文本复制 | 64 KB | |
| AFE / WakeNet 模型与工作缓冲 | 1–3 MB（含中文唤醒词） | 需 Phase 4 实测 |
| `claw_adapter` / `voice_capability` 任务栈 | 6 KB + 4 KB×2 | |

### 2.3 Flash / 分区（**需要改分区表 → 阻塞项 B3**）

| 项 | 现状 | 需要 | 依据 |
|---|---|---|---|
| ota_0 / ota_1 | 4 MB / 4 MB（app 已 3.22 MB） | 建议 **8 MB / 8 MB** | 官方 `application/edge_agent/partitions_32MB.csv` 就是 8 MB；ESP-Claw 固件（Rust 静态库 + Lua 运行时 + LVGL）远超 4 MB |
| littlefs | 8 MB | 保持 8 MB（设备配置 / Skill / Agent 配置，PDF §12） | |
| nvs | 24 KB | 保持（API Key、开关量） | |
| 空闲 | 16 MB 未分配 | 改表后可重新分配：`ota_0 8M + ota_1 8M + littlefs 12M` 或 `ota 8M×2 + littlefs 8M + 8M 备用` | 32 MB flash |

> 扩 OTA 分区会让现有 `otadata`/A-B 升级从“已经是 4 MB 布局”切到新布局：**已有设备升级需要整片烧一次（新分区表 + 新 app）**，之后 OTA 才按新表工作。这点在 Phase 1 开工前要确认。

### 2.4 任务与优先级（初值，全部待实测校准）

| 任务 | 归属 | 栈 | 优先级 | Core | 说明 |
|---|---|---|---|---|---|
| AGENT_HOST 事件轮询 worker | 官方 `agent_host_create()` 内部创建 | 由官方定 | 由官方定 | 官方定 | **不要改优先级/栈**，按官方建 |
| `claw_adapter` 事件消费 | 新增 `claw_adapter.c` | 6 KB PSRAM | 4（低于 LVGL 5 / core 1） | core 0 | 只做复制 + 入队 + 调 `ui_ai_post_event()` |
| `ui_ai`（无独立任务） | 在 LVGL 任务里更新 | — | — | core 1 | PDF §10「Agent Task 不得直接调用 LVGL API」 |
| AFE feed（麦克风 → ESP-SR） | `voice_capability` | 4 KB PSRAM | 5 | core 0 | 实时性最高，Phase 4 实测调 |
| AFE fetch（识别结果 → 桥接） | `voice_capability` | 4 KB PSRAM | 4 | core 0 | |
| 现有 `audio_feed`（6）/ MP3 解码（5）/ LVGL（5, core1）/ KNX 栈 / touch | 保持不动 | | | | 不因集成改动 |

### 2.5 事件队列/缓冲长度（初值，待负载测试）

| 队列 | 长度 | 为什么这个初值 | 校准方法 |
|---|---|---|---|
| `agent_host`: `max_sessions` | 2 | 单屏单对话场景，最多 1 活跃 + 1 历史 | 实测 PSRAM/内部 RAM 占用与切会话行为 |
| `agent_host`: `max_streams` | 1 | 同一时刻只允许 1 个活跃会话流 | 官方上限 `max_streams <= max_sessions` |
| `agent_host`: `max_pending_inputs` | 4 | 审批流（PDF §13 二次确认）不并发 | |
| `agent_host`: `max_output_bytes` | 8 KB | 中文回复乐观 2–3 KB；超长由 UI 侧截断提示 | 实测最长回复 |
| `ui_ai` 消息队列（PSRAM） | 16 条 | 与 `UI_EVENT_QUEUE_LENGTH` 同级 | 压力测试 |

## 3. 资源降级要求（PDF §12）

1. 启动时 `esp_psram_get_size()` 检查 PSRAM 容量是否正常（现有 `app_main.c` 已调用 `esp_psram` 初始化；集成时补一次容量校验）。
2. PSRAM 不可用/不足时：**不初始化 Agent**（`claw_adapter_create()` 返回 `ESP_ERR_NO_MEM`），KNX、LVGL 基础 UI、音频、MP3 照常工作；UI 显示“AI 不可用（PSRAM 不足）”。
3. Agent 任何故障（LLM 超时、Session 异常、崩溃恢复）**不得**传播为 KNX 驱动故障（PDF §15 最后一条）。

## 4. 待补测项清单（每个 Phase 结束回填本表）

- [ ] Phase 1：内部 RAM 前后差值、PSRAM 前后差值、`idf.py size`/`size-components` 的 app 分项、`agent_host_create` 后最大连续块
- [ ] Phase 2：一次中文对话的峰值内存、turn 耗时、事件队列水位
- [ ] Phase 3：每个 KNX 工具的执行耗时（`knx_go_write` 之后到 `rx_frames` 变化）
- [ ] Phase 4：AFE/WakeNet 内存与 CPU 占用、唤醒率/误唤醒、录音通路延迟
- [ ] Phase 5：AI 页面首帧时间、720×720 下刷新（与现首页对比）
- [ ] Phase 7：24h 连续运行的内存曲线（无泄漏）、看门狗测试
