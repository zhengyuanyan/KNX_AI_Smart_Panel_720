# Phase 3：KNX Capability（Agent 控制真实 KNX 设备）

对应 PDF §7「KNX Capability」、§8「设备注册表」、§13「安全机制」、§14 Phase 3。

验收要求：**注册 KNX 工具、接入设备注册表、实现灯光/空调/窗帘/场景操作、返回真实 KNX 执行结果；
用户输入「打开客厅灯」，Agent 能调用工具并完成真实 KNX 控制。**

---

## 1. 官方工具面（先查证，再落地）

`claw_agent.h` 里**没有**「注册一个 C 工具（名字 + JSON Schema + 回调）」的函数。官方
`agent-framework` 文档（`docs/.../develop/architecture/agent-and-memory.mdx`）写明：

> 固定固件工具集：C ABI 向模型固定注册 3 个 Lua 工具（`lua_exec`、`lua_run`、`lua_jobs`）以及 Rust
> 框架自带的 Skill、对话与子 Agent 工具。具体硬件与业务 API 全部留在 Lua 模块内按需发现和组合。

所以 Phase 3 的“工具” = **Lua 模块 `knx`**（`claw_lua_runtime_register_module()`，官方 C API，必须在
`claw_lua_runtime_start()` 之前注册）+ **Skill 包 `knx_control`**（`SKILL.md`，模型激活后读它才知道怎么调）。
`lua_exec` 的工具说明也要求「先激活 builtin_lua_modules 或匹配的 skill，再猜模块 API」。

## 2. 新增的两个组件（PDF §4 的目录）

```
components/device_registry/        device_registry.c  include/device_registry.h  CMakeLists.txt
components/knx_capability/         knx_tool_registry.c   knx_device_tools.c   knx_light_tools.c
                                   knx_climate_tools.c   knx_curtain_tools.c  knx_scene_tools.c
                                   knx_tools_internal.h  knx_skill_doc.h      include/knx_capability.h
                                   CMakeLists.txt
```

### 2.1 `device_registry`（PDF §8）

| 项 | 说明 |
|---|---|
| `knx_device_info_t` | PDF §8 的结构体原样：`device_id / name[64] / room[32] / group_address / dpt_type / readable / writable`；一条 = 一个组对象（设备字段），权限由字段类型推导（命令对象可写，`lock`/传感器只读） |
| `dr_device_t` | 设备级视图：`device_id / kind / name / room / writable_mask / readable_mask`，工具先过它再动组对象 |
| 数据来源 | `device_model`（ETS XML 默认参数或 ETS 下载的 `ETS parameters`，看 `dm_ui_uses_ets()`）——**没有任何硬编码设备** |
| 组地址 | 面板侧唯一知道的是组对象号 KO（组地址在 ETS 下载时由 KNX 栈绑定），所以 `group_address` 存 KO，`dpt_type` 是 DPT 主号 |
| 名字解析 | `device_registry_resolve()`：去掉空格/连字符、ASCII 小写后先精确匹配设备名或「房间+设备名」，再子串匹配；多台命中返回 `DR_MATCH_AMBIGUOUS`（让模型用完整名字） |
| 内存 | 表在 **PSRAM**（`heap_caps_calloc(..., MALLOC_CAP_SPIRAM)`）：48 台设备 + 160 个组对象在内部 RAM 要 23 KB，实测搬 PSRAM 后 `allocation threshold` 那一行回到 224,699 B（Phase 2 是 225,851 B，只差工具表 + 重放缓存 1.1 KB） |

### 2.2 `knx_capability`（PDF §7）

**17 个工具**（PDF §7 列表一个不落），每个都有 JSON Schema、类型/范围校验、权限检查、超时、错误码和操作日志：

| PDF 工具 | 参数（JSON Schema） | 落到的现有 API（不重写驱动） |
|---|---|---|
| `knx.device.list` | `{room?}` `{kind?}` | `device_registry_device_*` |
| `knx.device.status` | `{device}` | 同上 + `dm_field_get_value()` |
| `knx.device.search` | `{query}` | 注册表遍历（名称/房间/类型） |
| `knx.light.on` / `off` | `{device}` | `dm_set_power()` → `knx_go_write(KO)` |
| `knx.light.set_brightness` | `{device, level 0..100}` | `dm_set_level()`（>0 时同时接通开关对象） |
| `knx.light.get_status` | `{device}` | `dm_field_get_value()` |
| `knx.climate.set_temperature` | `{device, temperature 5..35}` | `dm_set_target_temp()` |
| `knx.climate.set_mode` | `{device, mode}` | `dm_set_mode()`；名字按字段 DPT 20.102（auto/comfort/standby/economy/protection）或 20.105（heat/cool/fan_only…）解释 |
| `knx.climate.set_fan_speed` | `{device, speed 0..100}` | `dm_set_fan()` |
| `knx.climate.get_status` | `{device}` | `dm_field_get_value()`（模式名在 `mode_name`） |
| `knx.curtain.open` / `close` | `{device}` | `dm_set_position(100 / 0)`（和界面一致：0 = 关，100 = 开） |
| `knx.curtain.set_position` | `{device, position 0..100}` | `dm_set_position()` |
| `knx.curtain.get_status` | `{device}` | `dm_field_get_value()` |
| `knx.scene.list` | `{}` | 注册表里带 `scene` 字段的设备 |
| `knx.scene.activate` | `{device, scene 1..64, confirm}` | `dm_activate_scene()`；**必须 `confirm=true`** |

Lua 侧（模型在 `lua_exec` 里写的代码）：

```lua
local knx = require("knx")
local r, err = knx.light.on({ device = "客厅灯" })
-- r.ok == true；写操作在 r.written.power = {ko=445, dpt=1, value=true, sent=false}
-- 失败：nil, {code="device_not_found", message="找不到设备 …"}
knx.tools()          -- 列出全部工具名 + 是否只读
```

### 2.3 安全机制（PDF §13）

| 要求 | 实现 |
|---|---|
| AI 工具白名单 | `s_tools[]` 只有这 17 个；`knx_capability_call()` 先查表，未命中 → `unknown_tool` 并打 `rejected … not whitelisted` |
| JSON Schema 参数校验 | `schema_validate()`：`required` / `additionalProperties:false` / `type` / `minimum` / `maximum` / `minLength` / `maxLength` / `enum`；不合规 → `invalid_argument`，消息指出哪个参数 |
| 只读 / 可写工具分离 | `knx_tool_t.read_only`；写操作的 `writable` 权限来自注册表，`lock`、传感器值永远不可写（`permission_denied`） |
| Agent 不得写任意组地址 | 工具的 `device` 只接受**设备名**，经注册表解析成 KO；没有任何「传组地址」的参数 |
| 设备类型检查 | `knx_tool_resolve_device(args, KNX_KIND_LIGHT/CLIMATE/CURTAIN/SCENE)`，类型不符 → `wrong_device_kind` |
| 关键场景执行确认 | `knx.scene.activate` 不带 `confirm=true` → `confirmation_required`，并告诉模型先向用户确认 |
| 重复命令防护 | 非只读工具：同样的工具 + 同样的参数在 1.5 s 内重复 → 直接回上次结果并带 `duplicate:true`，不再写一次总线 |
| 超时 | 每个工具有 `timeout_ms`（写 2000 / 读 1000），超时 → `timeout`；Agent 轮次超时/打断走 Phase 2 的 `session_interrupt` |
| 网络断开降级 | 工具不依赖网络：Wi-Fi 断了照样能执行（LLM 不可用时串口 `/knxcall` 也能控）；KNX 未编程时值只落本地并在 `note` 里说明 |
| 操作日志 | 每次调用一行 `knx_capability: <tool> <args> -> ok/fail (耗时): <结果摘要>`，走 `ESP_LOG`（串口 + 可选 SD 本地日志） |
| API Key 脱敏 | Phase 2 的 `claw_llm`（本 Phase 没动） |

### 2.4 Skill 包

`knx_capability_register_lua()` 除了注册 Lua 模块，还把 `knx_skill_doc.h` 里的 `SKILL.md`（5,643 字节，
frontmatter `name=knx_control`，正文是中文 API 参考 + 例子 + 错误码表）写到
`/littlefs/claw/system/skills/knx_control/SKILL.md`（内容没变就不重写，避免每次开机写 flash）。
Agent 的技能目录里能看到它：

```
you> /skills
{"skills":[{"id":"knx_control","file":"knx_control/SKILL.md","summary":"用 knx Lua 模块查询和控制 KNX 设备：…"}]}
```

### 2.5 控制台（验收用）

| 命令 | 作用 |
|---|---|
| `/knx` | 打印设备注册表（每台设备的房间/类型/可写字段）+ 组对象表 + 工具数 |
| `/knxcall <工具> [JSON]` | 不经过 LLM 直接调一个工具，打印结果 JSON（同一套校验/权限） |
| `/skills` | 看 Agent 能看到的技能目录 |

`claw_adapter` 新增了三个小接口给 Phase 3 用：`claw_adapter_lua_runtime()`、
`claw_adapter_system_skills_dir()`、`claw_adapter_skills_catalog()`。

## 3. 实测（2026-12-27，COM6）

```
I (8633)  device_registry: registry ready: 2 device(s), 4 group object(s) from XML default parameters
I (13542) knx_capability: tool table ready: 17 tool(s)
I (13545) knx_capability: Lua module "knx" registered (17 tools)
I (13653) knx_capability: Skill knx_control ready: /littlefs/claw/system/skills/knx_control/SKILL.md (5643 bytes)
I (13653) app_main: KNX capability ready: 17 tool(s), skill knx_control
I (13662) knx_capability: tool self-test PASSED (17 tools, 2 device(s), 4 group object(s))
I (13662) app_main: KNX capability self-test PASSED
I (13629) app_main: allocation threshold lowered to 512 B: internal 224699 B free
I (21305) app_main: heap after radios: internal 113031 B free (largest 73728 B), PSRAM 25924920 B free
```

开机自检（不写任何组对象）覆盖：未在白名单的工具、未知参数、越界亮度、找不到设备、
`device.list` / `device.status` / `device.search` 对每台真实设备、传感器被灯光工具拒绝（`wrong_device_kind`）。

串口直调（`/knxcall`）：

```
you> /knxcall knx.light.on {"device":"KNX 通道 1-开关"}
{"device":"KNX 通道 1-开关","room":"页面 1","kind":"light","knx_programmed":false,
 "note":"设备还没有被 ETS 编程（无物理地址/组对象表），这次写只保存在面板本地；ETS 下载参数后同样的调用会真实发到 KNX 总线",
 "written":{"power":{"ko":445,"dpt":1,"value":true,"sent":false}},"ok":true}

you> /knxcall knx.light.on {"device":"KNX 通道 1-开关"}     （1.5 s 内重复）
W knx_capability: knx.light.on → duplicate within 1500 ms, not executed again
{"…same result…","duplicate":true}

you> /knxcall knx.light.set_brightness {"device":"KNX 通道 1-开关","level":60}
{"ok":false,"error":{"code":"field_not_available","message":"设备 \"KNX 通道 1-开关\" 没有配置 level 组对象"}}

you> /knxcall knx.curtain.open {"device":"KNX 通道 1-开关"}
{"ok":false,"error":{"code":"wrong_device_kind","message":"\"KNX 通道 1-开关\" 是 light，不是本工具支持的设备类型"}}
```

Agent 对话（DeepSeek，串口，「把灯打开」）：

```
[工具] skill_activate   → <skill_content name="knx_control"> …
[工具] lua_exec         → knx_capability: knx.device.list {"kind":"light"} -> ok
[工具] lua_exec         → knx_capability: knx.light.on {"device":"KNX 通道 1-开关"} -> ok (Ko 445 written)
AI> 已发出开灯指令：「KNX 通道 1-开关」（页面 1）已置为开。
    不过要提醒一下：这个设备还没被 ETS 编程，这次操作只在面板本地生效，并没有真的发到 KNX 总线上。
```

「把灯打开，亮度调到 60%」（PDF §16 的例子，本机这台只是普通开关）：

```
[工具] lua_exec → knx.device.list {"kind":"dimmer"} -> count 0
[工具] lua_exec → knx.device.list {}            -> 2 devices
[工具] lua_exec → knx.light.on …                -> ok
[工具] lua_exec → knx.light.set_brightness …    -> field_not_available（没有 level 对象）
AI> 灯已打开（KNX 通道 1-开关，页面 1），但它的亮度受控于一个前提：这台设备只是普通开关，
    没有配置亮度（level）组对象，所以无法调到 60%。
```

### 3.1 关于「真实 KNX 控制」的现状（要说清楚）

* 面板**还没有被 ETS 编程**：`knx_service: PA=15.15.255 configured=0 online=0 KOs=0`。
  `dm_field_write()` 在 `knx_service_configured() == false` 时不调 `knx_go_write()`（KNX 栈没有组对象表，
  写不了总线），工具结果里如实给出 `sent:false` + `knx_programmed:false` + `note`，不会假装成功。
* ETS 给这台面板下载参数（PA + 组对象表 + 通道描述）之后，同一条链路会走
  `dm_field_write() → knx_go_write(KO) → 栈发 GroupValueWrite`（代码路径就是上面这条，
  变的只有 `knx_service_configured()`），结果里的 `sent` 会是 `true`。
* 验收句里的「客厅灯」是安装商在 ETS 里给通道起的名字（`Function description (max 18char.)`）。
  名字解析与设备名无关（`device_registry_resolve()`），本机用两个真实名字
  （`KNX 通道 1-开关` / `内部传感器`）验证过：精确、房间+名字、子串、找不到、多台歧义。
  ETS 里把通道描述写成「客厅灯」，`knx.light.on{device="客厅灯"}` 就是当前这条已验证的链路。
* 本机默认模型（XML 默认参数 / 未编程）只有 1 个开关灯通道 + 1 个内部传感器，
  所以**空调 / 窗帘 / 场景**工具这次只能验证到「设备不存在 / 类型不符 / 无此组对象」的错误路径；
  它们的写路径与灯完全相同（`dm_set_*` → `knx_go_write`），在 ETS 里配置对应通道后无需改代码。

## 4. 没做 / 下一步

* Phase 4 语音（ESP-SR 未安装，B4）；Phase 5 的 `ui_ai` 页面可直接复用 `CLAW_EVENT_TOOL_CALL/RESULT`
  （控制台已经把它们渲染成 `[工具] …`）。
* 设备名解析目前是「去空格 + 小写 + 精确/子串」；方言说法（「客厅那个灯」）由 LLM 先 `knx.device.search`
  收敛到具体设备名（模型就是这么做的）。
* 危险操作的二次确认目前只落在 `knx.scene.activate`（`confirm=true`）；等 Phase 5 有界面后，
  可以把 `claw_lua_runtime_require_approval()` 接到弹窗上（adapter 的 `approval_policy` 现在是 `DENY`）。
