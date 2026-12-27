# Phase 2：Agent 对话（在线 LLM + 中文串口对话）

对应 PDF §14 Phase 2「Agent 对话」、§11「网络和模型服务」、§13「API Key 脱敏」。

验收要求：**接入在线 LLM、中文输入、中文输出、Session 事件接收、中断和错误恢复；通过串口或 UI 可以完成一次完整中文对话。**

---

## 1. 做了什么

| 文件 | 内容 |
|---|---|
| `components/claw_adapter/claw_llm.{c,h}` | LLM 端点配置：官方 `llm_settings_t`（`agent_host/include/llm_settings.h`）+ 官方 settings schema（`settings_schema.h`，NVS 命名空间 `claw_llm`、记录键 `cfg_llm`）；字段校验、`SETTINGS_SECRET` 脱敏、`llm_settings_to_api_config()` 转 `claw_agent_api_config_t` |
| `components/claw_adapter/claw_console.{c,h}` | 串口对话控制台（USB Serial/JTAG，UTF-8 透传）：中文输入 → `claw_adapter_submit()`；把 `claw_event_t` 渲染成 `AI> …`（含流式增量）、`[工具]`、`[错误]` 等；`/llm`、`/preset`、`/key`、`/set`、`/auth`、`/new`、`/stop`、`/status`、`/net`、`/tls`、`/llmets`、`/help` |
| `components/claw_adapter/claw_llm_ets.{c,h}` | ETS 参数 → LLM 配置的映射（§3.2）：通用页「AI 大模型设置」的 4 个参数（服务商 / API Key / 模型 / 地址）→ `llm_settings_t` 字段，含 provider 表与开机自检 |
| `components/claw_adapter/claw_adapter.c` | `claw_adapter_start()` 在 `claw_agent_init()` 之后、`claw_agent_start()` 之前调官方 `claw_agent_link_api(&api, CLAW_AGENT_API_PURPOSE_ROOT_AGENT, true)`（和官方 `edge_agent/app_runtime.c` 顺序一致）；`claw_adapter_llm_set/apply/ready/summary/json/missing`；`host_cfg.emit_output_deltas = true`（OUTPUT_DELTA 流式）；会话读写加互斥锁；断流恢复任务（内部 RAM 栈，`claw_recover`）；`claw_adapter_session_restart()` |
| `components/claw_adapter/claw_event.c` | 新事件 `CLAW_EVENT_TEXT_DELTA`（OUTPUT_DELTA → `data.text_delta.text`）；`CLOSED` 除了上报 `CLAW_EVENT_DISCONNECTED` 还会唤醒恢复任务重建会话 |
| `main/app_main.c` | 事件回调转发给 `claw_console_on_event()`（`TEXT_DELTA` 只渲染不写日志）；启动 `claw_console_start()`；自检里「配置了 LLM 就不再 `submit("你好")` 探测」（避免每次开机烧 token） |

### 控制台命令

| 命令 | 作用 |
|---|---|
| 直接输入中文 + 回车 | 发给 AI（例：`你好，请用一句话介绍你自己`） |
| `/llm` | 显示当前配置 JSON（`llm_api_key` 是 schema 的 `********` 占位）+ 脱敏摘要 + 还缺哪些字段 |
| `/llm <backend> <url> <model>` | 一次性设置后端 / 地址 / 模型 |
| `/preset deepseek\|dashscope\|openai\|moonshot` | 填服务商的后端 / 地址 / 模型（不含 Key） |
| `/key <api-key>` | 存 NVS 并立刻 link（日志/回显只显示 `sk-***cdef` 这种脱敏形式） |
| `/llmets [apply]` | 看 ETS 通用页「AI 大模型设置」的参数（Key 脱敏）；带 `apply` 时立刻按 ETS 参数更新 NVS 并 link |
| `/auth <bearer\|api-key\|none>`、`/set <字段> <值>` | 其它 `llm_settings` 字段（`timeout`、`max_tokens`、`reasoning` …） |
| `/new` / `/stop` | 新建会话 / 打断当前回答（`agent_host_session_interrupt`） |
| `/status` | agent / session / LLM / Wi-Fi / 丢弃事件 / 控制台栈剩余 / 内部 RAM & PSRAM |
| `/net [host]` | 主/备/后备 DNS、`AF_INET` 与 `AF_UNSPEC`（esp-tls 的路径）各解析一次、TCP 443 连通性 |
| `/netloop [host] [n]` | 连续解析 n 次（默认 5 次、间隔 1 s）统计 DNS 抖动 |
| `/dns [ip]` | 打印 lwIP 的 DNS 服务器表；带 ip 时临时改主 DNS（重启失效，用于对照实验） |
| `/tls [host]` | 用 Agent 同一套根证书（`esp_crt_bundle`）做完整 TLS 握手 |

配置存在 NVS：命名空间 `claw_llm`，记录键 `cfg_llm`（JSON，字段名与 `llm_settings.def` 一致）。
API Key **不会**出现在源码、日志、`/llm` 输出里（只有 `sk-***cdef` 摘要）。

## 2. 为跑通 LLM 请求改的 sdkconfig（都不是随手改，各有证据）

| 选项 | 改动 | 原因 |
|---|---|---|
| `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` | `n` → **`y`** | 面板要同时跑两个 HTTPS（天气 + Agent 请求）。改之前实测 `mbedtls_ssl_setup returned -0x008D`（`PSA_ERROR_INSUFFICIENT_MEMORY`，内部 RAM 只剩 24 KB）。官方 `application/edge_agent` 同项。 |
| `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` | `16384` → **`4096`** | 实测一次 `submit` 会让内部 RAM 从 85.8 KB 掉到 9 KB（Rust/Lua 一轮对话 ~70 KB 的 `malloc`）。降到 4 KB 后 `heap after radios` 从 85.8 KB 回到 **98.1 KB**。**最终解**见 §3.1：开机阈值留在 4 KB（驱动结构体必须留在内部 RAM），驱动初始化完成后由 `app_main()` 用 `heap_caps_malloc_extmem_enable(512)` 运行时降到 512 B。 |
| `heap_caps_malloc_extmem_enable(512)`（`main/app_main.c`） | 新增（运行时） | 4 KB 阈值下一轮 Agent 对话仍会把内部 RAM 打到 15–23 KB，面板就此「收不到包」（见 §3.1）。运行时降到 512 B 后同一轮对话保持 83–119 KB 空闲，请求能到 DeepSeek。**不能再早**：阈值一开机就设 512 B 会让 PPA/DMA2D 的 client/engine（`MALLOC_CAP_DEFAULT`）落到 PSRAM，完成中断里的自旋锁随即 Load access fault（实测每 3 次开机必 panic 一次）。 |

没有改：分区表、DPI/PPA、音频、KNX、SD、LVGL 相关的任何配置。

## 3. 实测结果（2026-12-27，COM6）

| 项 | 结果 |
|---|---|
| 编译 | `idf.py build` 通过（app 约 4.4 MB，8 MB OTA 槽） |
| 6/6 次开机 | 0 panic / 0 assert，`claw selftest PASSED`，`heap after radios` 内部 RAM **98.1 KB**（最大块 58.4 KB）、PSRAM 26.04 MB |
| 回归 | LVGL/PPA 首帧、ES8389、SD 8 MHz 挂载、MP3 6 首曲目、KNX 自检 PASSED、device_model 自检 PASSED、蓝牙 A2DP、天气（open-meteo 成功拿到数据）全部正常 |
| `/llm`、`/preset`、`/key`、`/set`、`/status` | 正常；`/key` 后立刻 link，`/llm` 里 Key 显示 `"********"`，日志里是 `key=sk-***cdef` |
| 配置持久化 | 重启后 `claw_llm: LLM config loaded (configured)`，`claw_adapter: LLM endpoint linked (…)`，自检跳过 submit 探测 |
| 中文输入 | 「你好，请用一句话介绍你自己」经串口送入，Agent 正常建 `Agent agent-N (conversation)` 并发起 HTTP 请求（`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4 KB` 之前因内存耗尽在 DNS/TLS 阶段就失败） |
| 错误上报 | 请求失败时 `claw event type=5 … err=-1 text=Execution(Agent(Iteration(ChatInit(Api(TransientTransport(RequestFailed(…)))))))` → 控制台 `[错误] …` |
| 会话恢复 | `CLOSED` → `[claw] 会话断开，正在重建…` → `claw_adapter: session rebuilt -> ESP_OK` |
| `/net`、`/tls` | `/net api.deepseek.com`：DNS 192.168.1.1、解析 6 ms、TCP 443 ok；`/tls api.deepseek.com`：握手 **277 ms 成功**，`/tls open-meteo.com`：1377 ms 成功 |

### 3.1 「DNS 时好时坏」的根因（2026-12-27 排查结论）

用户报的现象：Agent 请求每次都在 `esp-tls: couldn't get hostname for :api.deepseek.com:
getaddrinfo() returns 202` 上失败，重试间隔 7 s；同一开机里 `/tls api.deepseek.com`
在 DNS 成功的那一刻 277 ms 就握手成功。一路查下来是**两个叠加的原因**，都不是 TLS。

**原因一：路由器 DNS 本身不可靠（面板之外）。** 同一个网络里用 PC 直接问路由器：

```
nslookup www.qq.com 192.168.1.1     → 0/16 成功（每次 10 s 超时）
nslookup www.qq.com 223.5.5.5       → 8/8 成功（约 100 ms）
```

`esp_netif_get_dns_info` 显示面板从 DHCP 只拿到 **一个** DNS（`主 192.168.1.1，备 0.0.0.0`），
而 lwIP 对单服务器的重试预算只有 4 次发送 / 约 6.2 s（`DNS_MAX_RETRIES=4`，`tmr=1,1,2,3`），
超时就 `EAI_FAIL`。也就是说路由器 DNS 一卡，面板这次解析就直接失败。

**原因二：一轮 Agent 对话把内部 RAM 打到 15–23 KB，面板「发得出、收不到」。**
打开 `CONFIG_LWIP_DEBUG` + `CONFIG_LWIP_DNS_DEBUG` 抓到（`dns.c` 的调试日志）：

```
19.3 dns_send: dns_servers[0] "api.deepseek.com": request      # 发出去了
19.9 / 20.9 / 22.9 重发（tmr 1,1,2,3）
26.0 dns_check_entry: "api.deepseek.com": timeout              # 4 次都没有回包
34.0 esp-tls: [sock=54] select() timeout                       # TCP 连接也超时
34.0 weather: request failed: ESP_ERR_HTTP_CONNECT
94.8 dns_send returned error: Out of memory error.             # 连 DNS 的 pbuf 都分不出来
```

同一时刻 `/status`：`内部 RAM 24479 B（最大块 15872 B）`。这时连 `223.5.5.5` 也问不到答案，
一停掉对话（内存回到 95 KB）就立刻恢复 —— 所以不是任一台 DNS 的问题，而是面板侧收不了包：
esp_hosted 的 RX 复制（每帧一次 `malloc`）、lwIP 的 pbuf、TLS 记录全都在抢内部 RAM，抢不到就丢包。
用 `CONFIG_HEAP_TRACING_STANDALONE` + `CONFIG_ESP_SYSTEM_USE_FRAME_POINTER` 抓分配的调用者，
确认这 60 多 KB 是 Agent 一轮对话里的**小块 `malloc`**（阈值 4 KB 时全落在内部 RAM）。

**修法（两处，都已实现并实测）**

1. `components/wifi_hosted`：DNS 策略。GOT_IP 后把 lwIP 的服务器表设成
   `CONFIG_WIFI_HOSTED_DNS_PRIMARY`（默认 223.5.5.5）/ `CONFIG_WIFI_HOSTED_DNS_BACKUP`（默认
   114.114.114.114）/ `CONFIG_WIFI_HOSTED_DNS_FALLBACK` = **DHCP 给的那个**（lwIP 的 2 号槽，DHCP
   不会覆盖它）。这样既能用稳定快速的公共 DNS，又保留了局域网/split-horizon 名字的解析能力；
   把 `CONFIG_WIFI_HOSTED_DNS_PRIMARY` 置空即恢复「完全听 DHCP」的行为。顺便在连上时记一行
   `link: RSSI -47 dBm, channel 12`，以后判断是不是信号问题不用再猜。
2. `main/app_main.c`：驱动都初始化完之后 `heap_caps_malloc_extmem_enable(512)`，让 Agent 对话的
   小块分配走 PSRAM。实测内部 RAM 从 15–23 KB 变成 83–119 KB，请求能走完整条链路。

**修完的结果**：`/netloop` 连续解析 0 失败；`你好` 发出后 16 s 内走完 解析 → TCP → TLS →
DeepSeek 应答，日志是 `HTTP_CLIENT: This request requires authentication`（服务端 401：
NVS 里还是占位 Key `sk-test-…`），`weather updated … (ok)` 同时正常，内部 RAM 全程 95 KB 以上。

**顺带发现的既有问题（不是这次改出来的，未修）**：约 1/6 次开机会在 `ui_core` 初始化后
（12.2 s）panic 在 ISR 里 —— `shared_intr_isr` 读 `0x4ff78a38` 或 `_dma2d_default_tx_isr` 读
`0x4ff78918`（都是内部 RAM 堆地址，MCAUSE 5 Load access fault）。用「不带本次任何改动」的
`heap_caps_malloc_extmem_enable` 关闭版固件对照，同样 2/6 次 panic，所以与本次 DNS 修改无关；
现象和 Phase 1 修过的 `ppa_transaction_done_cb` panic 是同一族。下一步单独查。

### 3.2 ETS 通用页「AI 大模型设置」（2026-12-28）

安装商不连串口也能配 LLM：`KNX_Smart_Panel_720.xml` 的「通用（General）」页最后一个参数块
`AI model setting` / **AI 大模型设置**，跟着 ETS 下载写进设备的参数段。

| ETS 参数（`knxprod.h` 宏名） | 地址 | 长度 | 说明 |
|---|---|---|---|
| `LLM_service_provider` | 13408 | 1 B | 枚举 `G_LLMService`：0 DeepSeek、1 通义千问 (DashScope)、2 月之暗面 Kimi、3 智谱 GLM、4 硅基流动 SiliconFlow、5 百度文心 (千帆)、6 讯飞星火、7 腾讯混元、8 自定义 |
| `LLM_api_key` | 13416 | 128 B | API Key（默认空 = 保留设备里已存的 Key） |
| `LLM_model_name` | 13544 | 64 B | 模型名（空 = 该服务商的默认模型） |
| `LLM_base_url` | 13608 | 128 B | 接口地址（空 = 该服务商的默认地址） |

- 四个参数放在 14336 B 参数段的尾部空区（13406 之后），**已有参数的地址一个都没动**，老工程重新
  导入后原有参数值不受影响；XML 版本 6 → 7（`AD04-07-0000`，`ReplacesVersions` 带上 6）。
- 参数文本有 zh-CN 翻译（ETS 里显示中文），英文是默认语言。

固件侧 `components/claw_adapter/claw_llm_ets.c`：

- 读参数走 `knxprod.h` 的 `knx.paramByte()/knx.paramString()`（未编程时读 XML 默认镜像）。
- 服务商 → `llm_backend_type=openai_compatible`、`llm_auth_type=bearer`、`llm_base_url`、`llm_model`
  的默认值；文本参数非空时覆盖默认值；**API Key 非空时才写 `llm_api_key`**（空 Key 不会把设备里
  已存的 Key 抹掉）。写进官方 `llm_settings_t` 记录 → `claw_llm_save()` → NVS `claw_llm/cfg_llm`，
  日志只有 `key=sk-***32ce` 这种脱敏摘要；值没变时既不写 NVS 也不 link。
- `app_main()` 在 `claw_adapter_create()` 之后调 `claw_adapter_llm_apply_ets()`；设备没被 ETS 编程
  （`knx_app_param_is_ets() == false`）时直接跳过，继续用 NVS 里存的配置。
- 开机自检 `claw_llm_ets_selftest()` 用 `knx_param_set_override()` 造一份假 ETS 参数镜像（服务商 1
  + Key + `qwen-max`；再服务商 8 + 自定义地址 + 空 Key 保留旧 Key），校验映射结果后恢复，不写 NVS。

实测（COM6，2026-12-28，当前设备未编程所以走跳过分支）：

```
I (13630) claw_llm: LLM config loaded (configured)
I (13630) claw_llm_ets: no ETS parameters (device not programmed), LLM endpoint keeps the stored value
I (13633) claw_llm_ets: ETS LLM parameter self-test PASSED (providers=9)
I (13633) app_main: claw ETS LLM parameter self-test PASSED
you> /llmets
设备还没有 ETS 下载的参数，现在用 NVS 里的 LLM 配置（/llm 查看）
```

> API Key 在 ETS 工程文件和 KNX 参数段里是明文（KNX 没有密码型参数），面板侧只在日志里脱敏；
> 公共工程里不要填真实 Key。

### 3.3 真实中文对话（DeepSeek）

```
/preset deepseek
/key sk-***                ← 用户提供的 DeepSeek Key，只写进设备 NVS，不进仓库
/auth bearer
你好，请用一句话介绍你自己
```

串口结果（`AI>` 是 `CLAW_EVENT_TEXT`，同一段文本也进了 `claw event type=1 …` 日志）：

```
you> I (19409) claw_core::agent::manager::create: Agent agent-25 (conversation) created
AI> 你好！我是 ESP-Claw，一个运行在你的 ESP32 设备上的智能助手，可以帮你解答问题、操作设备和完成各种任务。
```

PDF §14 Phase 2 的验收项「通过串口或 UI 可以完成一次完整中文对话」达成。

## 4. 遗留 / 下一步

- Phase 5 的 `ui_ai` 页面直接复用同一个 `claw_adapter` 事件流（`CLAW_EVENT_TEXT_DELTA` 已经带流式片段），控制台只是 Phase 2 的「串口 UI」。
- `claw_console` 只做调试/验收用，Phase 5 界面出来后可以按需保留（占 10 KB 内部 RAM 栈 + 1 个任务）。
- 内部 RAM 依然是最紧的资源：`heap after radios` 98 KB，其中控制台任务栈 10 KB 是可回收的；每加一个 claw 任务/缓冲都要重量一次。
