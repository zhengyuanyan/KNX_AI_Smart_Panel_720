# ESP-Claw 本地引入（vendored）

| 项 | 值 |
|---|---|
| 上游仓库 | https://github.com/espressif/esp-claw |
| 锁定版本 | `master @ 1402b2f8a754453e467dc8fa37ae2b5822856bb0`（2026-12-26） |
| 引入日期 | 2026-12-27 |
| 许可证 | 见上游 `LICENSE`（Apache-2.0 风格，Espressif） |

## 拷贝了哪些目录（原样，未改一行）

`ESP32P4/components/esp_claw/` 保留上游相对布局，所以各组件 `idf_component.yml` 里的
`path: ../../../…` 仍然能解析：

```
esp_claw/
├── agent-framework/                        # Rust agent runtime:
│   ├── CMakeLists.txt / cmake/ / crates/   #   claw-cabi(C ABI 头文件 + prebuilt/esp32p4/*.a.zst)
│   └── idf_component.yml                   #   claw-sys 的 ESP-IDF 适配与 ABI guard
└── components/
    ├── runtime/agent_host/                 # Agent Host C API（事件轮询 / 会话管理）
    ├── runtime/claw_lua_runtime/           # Lua 5.5 运行时（claw_agent 必填）
    ├── foundation/claw_utils/              # 公共工具（claw_paths / claw_event / claw_task ...）
    ├── foundation/settings/                # 设置存储（NVS）
    └── foundation/claw_hw_registry/        # 硬件资源注册表（lua runtime 依赖）
```

Phase 1 只需要这条依赖闭包；后续 Phase 增加能力时再按需再引入（如 `components/ui/*`、
`components/media/*`、`components/lua_modules/*`）。

## 需要的托管组件（组件管理器自动下载）

- `espressif/lua` `^5.5.1`（`claw_lua_runtime` 依赖）
- `espressif/cjson` `^1.7.19`（`claw_utils` / `settings` / `claw_lua_runtime` 依赖）

## 接入方式

`ESP32P4/main/idf_component.yml` 里用本地路径依赖引入入口组件：

```yaml
  agent_host:
    path: ../components/esp_claw/components/runtime/agent_host
```

组件管理器会顺着 `agent_host/idf_component.yml` 里的 `path:` 依赖把
`agent-framework` / `claw_utils` / `settings`，再顺着 `claw_lua_runtime` 把
`claw_hw_registry` 一起拉进来。

## 不要做的事

- 不要改 `agent-framework/crates/claw-sys/csrc/claw_rs_idf_compat.c`（ABI guard，PDF §15 禁止关闭检查）。
- 不要绕过 `CONFIG_LIBC_NEWLIB=y`。
- 升级上游时整体替换本目录并更新上表的 commit。
