# ESP-Claw 官方仓库核查记录（PDF §3 要求）

核查日期：2026-12-27　核查方式：`git clone` 到 `G:\Downloads\esp-claw` + 直接读官方源码/头文件。

## 1. 仓库与版本

| 项 | 值 |
|---|---|
| 官方仓库 | https://github.com/espressif/esp-claw （描述：*ESP-Claw, a "Chat Coding" AI agent framework for IoT devices*） |
| 默认分支 | `master` |
| 本次核查的 commit | **`1402b2f`**（`master` 2026-12-26「Merge branch 'feature/settings_back_button' into 'master'」） |
| 可用 tag | `v0.1.0`（`142bf3f`）、`v0.2.0`（`31965f9`） |
| 语言/组成 | C（ESP-IDF 组件）+ Rust（`agent-framework/`，Agent Runtime）+ Lua 5.5（`components/lua_modules/`，工具/Skill 面） |
| 许可证 | 仓库根 `LICENSE`（Espressif，Apache-2.0 风格） |

> 建议锁定的版本：**`master @ 1402b2f`**（或待确认后改用 `v0.2.0`）。锁定方式：官方子集放在 `ESP32P4/managed_components/esp_claw/`（第三方依赖、不进版本库），由 `tools/fetch_esp_claw.py` 按上述 commit 从 git 对象库里只取需要的那几个目录并在 `VENDORED.md` 里记下 SHA，详见 `04_vendored_subset.md`。

## 2. 目录结构（与 PDF §3 提到的概念一一对应）

```
esp-claw/
├── agent-framework/                     ← Rust Agent Framework
│   ├── crates/claw-cabi/include/claw_agent.h   ← claw-cabi C ABI（PDF「claw-cabi」）
│   ├── crates/claw-cabi/prebuilt/esp32p4/libclaw_cabi.a.zst  ← 官方 P4 预编译静态库
│   ├── crates/claw-sys/csrc/            ← ESP-IDF 适配 + 编译期 ABI 校验
│   ├── crates/claw-agent/ claw-api/ …   ← Rust crates
│   ├── CMakeLists.txt                   ← 作为 ESP-IDF 组件被引用（解压/链接 libclaw_cabi.a）
│   └── docs/…                           ← 官方文档（含 troubleshooting.md 的 ABI 说明）
├── components/
│   ├── runtime/agent_host/              ← Agent Host C API（PDF「Agent Host C API」「Event Polling」）
│   ├── runtime/app_registry/  runtime/claw_lua_runtime/
│   ├── foundation/{settings,claw_utils,…}
│   ├── lua_modules/lua_module_*         ← 对 Agent 暴露的能力（工具）面，共 50 个
│   ├── media/ network/ ui/ compat/
├── application/edge_agent/              ← 官方整机参考应用（含 boards/、partitions_*.csv、sdkconfig.defaults*）
└── docs/ pages/ tools/
```

## 3. 预编译静态库（PDF「官方 ESP32-P4 预编译静态库」）

```
agent-framework/crates/claw-cabi/prebuilt/
├── esp32c5/libclaw_cabi.a.zst    697 KB
├── esp32p4/libclaw_cabi.a.zst    697 KB   ← 本机目标
├── esp32s3/libclaw_cabi.a.zst    792 KB
└── esp32s31/libclaw_cabi.a.zst   697 KB
```

- 构建时 `agent-framework/CMakeLists.txt` 用 `CLAW_RUST_PREBUILT_DIR`（默认 `crates/claw-cabi/prebuilt`）找到 `<target>/libclaw_cabi.a.zst`，用 **`zstd` CLI** 解压到 build 目录再链接（`WHOLE_ARCHIVE`）。
- 没有 `zstd` 时 CMake 直接 `FATAL_ERROR`：「Prebuilt Rust archive not found… / zstd is required to unpack」。
- 另一条路（不用 zstd）：把 `CLAW_RUST_PREBUILT_DIR` 置空，让 CMake 走源码路径 `agent-framework/target/riscv32imafc-esp-espidf/release/libclaw_cabi.a`——本机**没有 cargo/rustc**，所以必须先把该 `.a` 预先生成好。

## 4. ABI 校验（PDF「不得绕过 ABI 检查」）

校验代码：`agent-framework/crates/claw-sys/csrc/claw_rs_idf_compat.c`（**编译期** `#error` / `_Static_assert`，官方注释要求「Keep this translation unit in every firmware/test component that links claw-sys」）：

| 校验项 | 内容 | 本机现状 |
|---|---|---|
| IDF 版本 | `ESP_IDF_VERSION >= 6.1.0` | ✅ 6.1.1 |
| libc | `#if !CONFIG_LIBC_NEWLIB #error "claw-sys archives use the Newlib ABI; set CONFIG_LIBC_NEWLIB=y"` | ❌ 现为 picolibc → **B1** |
| 文件标志 | `O_APPEND==8 && O_CREAT==512 && O_TRUNC==1024` | 切 newlib 后由编译期断言确认 |
| errno | `EAGAIN==11 && EINPROGRESS==119` | 同上 |
| 指针宽度 | `sizeof(void*)==4` | ✅ |
| HTTP 事件枚举 | `HTTP_EVENT_ON_CONNECTED==1` … `HTTP_EVENT_ON_FINISH==7`、`ESP_ERR_HTTP_WRITE_DATA==0x7003` | 由编译期断言确认 |
| HTTP 配置 ABI | `claw_rs_http_config_t` 的 `url(0)/client_key_password(56)/event_handler(92)/transport_type(96)` 偏移 | 同上 |

官方 `agent-framework/docs/troubleshooting.md` 原文：「Framework 只支持 ESP-IDF v6.1.x，并校验 `esp_http_client_config_t` layout。**不要禁用 guard**。」——PDF 的「不允许关闭 ESP-Claw ABI fingerprint 检查」正对应这条，本集成**不会**改这个文件。

> 注：官方没有单独的 “abi fingerprint” 符号/函数；PDF 说的 ABI fingerprint 检查 = 上面这组编译期 guard。已如实记录，不自造 API。

## 5. 官方参考应用的配置（作为本机配置依据）

`application/edge_agent/sdkconfig.defaults` 关键项：

```
# The pinned Rust std/prebuilt archives use the Newlib ABI, not Picolibc.
CONFIG_LIBC_NEWLIB=y
CONFIG_FREERTOS_HZ=1000
CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0
CONFIG_SPIRAM_XIP_FROM_PSRAM=y
CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y
CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y
CONFIG_SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY=y
CONFIG_SPIRAM_MEMTEST=n
CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192
CONFIG_FREERTOS_IDLE_TASK_STACKSIZE=2048
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_OFFSET=0x9000
```

`application/edge_agent/partitions_32MB.csv`：`nvs 24K / otadata 8K / phy_init 4K / **ota_0 8M / ota_1 8M** / system 2964K / storage 12628K`。

> 与本机的差异（`SPIRAM_MALLOC_ALWAYSINTERNAL`、OTA 4 MB、picolibc、main 栈 3584）都需要逐项评估；**不能整份照抄**（本机有 PPA/LVGL/LVGL 堆/音频等自己的内存约束，见 `02_resource_budget.md`）。
> **现状（Phase 2 后）**：`CONFIG_LIBC_NEWLIB=y`、`CONFIG_SPIRAM_XIP_FROM_PSRAM=y`（Phase 1）、`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` 已按官方设置；`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 从 16 KB 降到 **4 KB**（官方是 0，本机不能到 0：2 KB/4 KB 的 flash 小任务栈靠这个阈值留在内部 RAM，> 4 KB 且碰 flash 的任务已显式 `xTaskCreateWithCaps(..., MALLOC_CAP_INTERNAL)`）；`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`、`CONFIG_MBEDTLS_HARDWARE_AES=n`、`CONFIG_MBEDTLS_TLS_CLIENT_ONLY` 暂未跟，前者会强制 Wi-Fi TX 缓冲进内部 RAM（更费），后两者等真实 LLM 请求跑通后再评估。

## 6. 工具/能力注册的真实机制（PDF §7 的“不得擅自假设”）

- `claw_agent.h` 里**没有**「注册一个 C 工具（名字 + JSON Schema + 回调）」的函数；只有：
  - `claw_agent_init/start/stop/deinit`（注释：`creates and retains AgentSystem … registers capability tools`）
  - session 相关：`claw_agent_session_open/read_history/submit/input_*/respond/interrupt/cancel/create/list/close/delete/receive`
  - event：`claw_agent_event_free()`（事件内存归 Rust 所有，必须用官方函数释放）
  - skills：`claw_agent_skills_reload/list/catalog/document/publish/remove`
  - input mode / 审批：`claw_agent_session_input_begin/poll/cancel`、`claw_agent_session_respond`
  - 异步工具路由：`claw_agent_link_api()` 里注入 `resolve_tool_route` 回调
- 对 Agent 暴露的“能力/工具”在官方实现里是 **Lua 模块**（`components/lua_modules/lua_module_audio|gpio|wifi|…`）+ **Skill**。
- 因此本项目的 KNX 能力工具：**在 `components/knx_capability/` 里实现 C 逻辑，并按官方 `lua_module_*` 的注册方式做成一个 Lua 模块**（Phase 3 依据官方范例落地，不假设任何不存在的 C 注册接口）。PDF §7 要求的 JSON Schema 参数定义/类型校验/权限/超时/日志，由该模块 C 侧与 Skill 描述一起提供。

## 7. 本机前置条件核查

| 前置条件 | 本机状态 |
|---|---|
| ESP-IDF v6.1.1 | ✅ |
| `zstd` | ✅ 已装 **v1.6.0**（`C:\Users\65444\.local\bin\zstd.exe`，在用户 PATH 里，IDF 环境下 `Get-Command zstd` 能解析；实测解压官方 `prebuilt/esp32p4/libclaw_cabi.a.zst` → 2.64 MB `libclaw_cabi.a` 成功） |
| `cargo`/`rustc` | ❌ 未安装（不影响预编译库路线；仅当需要从源码构建 Rust 时才要） |
| `espressif/esp-sr` | ❌ 未安装（Phase 4 前置，B4） |
| 32 MB flash | ✅ |
| 可写入的 ESP-Claw 组件来源 | ✅ 已克隆 `G:\Downloads\esp-claw`（`master @ 1402b2f`） |

## 8. 锁定与决策记录（2026-12-27 用户确认）

| 决策 | 结论 |
|---|---|
| ESP-Claw 锁定版本 | **`master @ 1402b2f`**（2026-12-26，`git -C esp-claw rev-parse HEAD` = `1402b2f8a754453e467dc8fa37ae2b5822856bb0`） |
| B1 libc | 执行：`picolibc` → **Newlib**（`CONFIG_LIBC_NEWLIB=y`，已改 `sdkconfig` + `sdkconfig.defaults`） |
| B3 分区 | 执行：`partitions.csv` 改为 ota_0 8 MB + littlefs 8 MB（原位不动）+ ota_1 8 MB（移到 littlefs 之后）；需整片烧一次（含分区表 + `ota_data_initial.bin`），之后 A/B OTA 按新表工作 |
| B2 zstd | 已装：**zstd v1.6.0**（`C:\Users\65444\.local\bin\zstd.exe`，PATH 已生效，IDF 环境可见）。CMake 的 `find_program(zstd)` 能找到；实测解压官方 P4 预编译包正常 |
| ABI guard | 不修改、不绕开 `claw_rs_idf_compat.c`；切 Newlib 后的 `_Static_assert` 由编译器逐条验证 |

