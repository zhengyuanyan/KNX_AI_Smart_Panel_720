# ESP-Claw 官方代码放在哪、怎么恢复

对应 PDF §14 Phase 1「接入官方 ESP-Claw」、§15「不重写、不虚构 API」。

## 1. 位置与理由

官方 `espressif/esp-claw` 是**第三方依赖**，所以和 `espressif/esp_hosted`、`lvgl/lvgl` 一样放在
`ESP32P4/managed_components/` 下：

```
ESP32P4/managed_components/esp_claw/
├── VENDORED.md                     # 本目录由脚本生成（含 commit，见下）
├── agent-framework/                # Rust agent runtime：crates/claw-cabi（C ABI 头 + prebuilt/esp32p4/*.a.zst）、crates/claw-sys（IDF 适配 + ABI guard）
└── components/
    ├── runtime/agent_host/         # Agent Host C API（事件轮询 / 会话管理）
    ├── runtime/claw_lua_runtime/   # Lua 5.5 运行时（claw_agent 必填）
    ├── foundation/claw_utils/      # claw_paths / claw_event / claw_task …
    ├── foundation/settings/        # 设置存储（NVS）
    └── foundation/claw_hw_registry/# 硬件资源注册表（lua runtime 依赖）
```

`managed_components/` 在 `.gitignore` 里（组件管理器自己维护），所以这棵目录**不进版本库**：
仓库里只留本文件 + 恢复脚本，第三方代码不再占 8.5 MB / 627 个文件。

## 2. 恢复方式（新克隆 / `idf.py fullclean` 之后）

```powershell
cd ESP32P4
.\idf_env.ps1                                       # 先激活 IDF 环境（里面设了 zstd / 环境变量）
python tools\fetch_esp_claw.py                      # 从 GitHub 拉锁定 commit
python tools\fetch_esp_claw.py --source D:\esp-claw  # 离线：用已有的 esp-claw 克隆
```

脚本用 `git ls-tree` + `git cat-file --batch` 直接从 git 对象库里读这几个目录（保持上游相对布局，各组件
`idf_component.yml` 里的 `path: ../../../…` 才能解析），并生成 `managed_components/esp_claw/VENDORED.md`：

- `agent-framework`
- `components/runtime/agent_host`
- `components/runtime/claw_lua_runtime`
- `components/foundation/claw_utils`
- `components/foundation/settings`
- `components/foundation/claw_hw_registry`

> 为什么不 `git archive` / `git checkout`：上游 `components/lua_modules/.../aux.electra.md` 是 Windows 保留
> 设备名，`checkout`（含 sparse-checkout）会整棵树报 `invalid path` 失败；只读对象库就绕开了它。

已经就绪时脚本直接退出（`--force` 可强制重铺）；`--source` 用本地克隆时也只要求该 commit 在对象库里，
不要求它已经 checkout。

## 3. 锁定版本

| 项 | 值 |
|---|---|
| 上游 | <https://github.com/espressif/esp-claw> |
| 锁定 commit | `1402b2f8a754453e467dc8fa37ae2b5822856bb0`（`master`，2026-12-26） |
| 脚本里的常量 | `tools/fetch_esp_claw.py` 的 `COMMIT` |

升级上游 = 改 `COMMIT`（必要时补 `SUBSET` 里的目录）→ `python tools/fetch_esp_claw.py --force` →
重编 + 按 Phase 验收项回归 → 更新本表。

## 4. 接入方式

`main/idf_component.yml`：

```yaml
  agent_host:
    path: ../managed_components/esp_claw/components/runtime/agent_host
```

组件管理器顺着 `agent_host/idf_component.yml` 的 `path:` 依赖把 `agent-framework` / `claw_utils` /
`settings` 拉进来，再顺着 `claw_lua_runtime` 拉 `claw_hw_registry`；同时从组件仓库下载
`espressif/lua ^5.5.1`、`espressif/cjson ^1.7.19`。

`managed_components/esp_claw` 不是组件管理器装的，它会报一条「unexpected files and directories were
found in the managed_components directory」警告——**只是警告，不会被删**（管理器只删带
`.component_hash` 且校验通过的组件）。`idf_env.ps1` 里设了
`IDF_COMPONENT_SUPPRESS_UNKNOWN_FILE_WARNINGS=1` 把它关掉；不用 `idf_env.ps1` 的话手动设一次。

## 5. 不要做的事

- 不要改 `agent-framework/crates/claw-sys/csrc/claw_rs_idf_compat.c`（ABI guard：IDF ≥ 6.1、
  `CONFIG_LIBC_NEWLIB=y`、`O_*` / `errno` 取值，PDF §15 禁止关闭检查）。
- 不要绕过 `CONFIG_LIBC_NEWLIB=y`（见 `03_espclaw_official_check.md`）。
- 不要把目录搬到 `components/`：第三方代码留在 `managed_components/`，仓库里只留脚本与本文件。
- 不要手改 `managed_components/esp_claw/` 里的文件——重跑脚本会覆盖。

## 6. 构建前置

除了 IDF v6.1.1，`agent-framework/CMakeLists.txt` 会用 `zstd` 解压
`prebuilt/esp32p4/libclaw_cabi.a.zst`，所以构建机要有 `zstd`（本机装在
`%USERPROFILE%\.local\bin\zstd.exe`，见 `03_espclaw_official_check.md`）。
