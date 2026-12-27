#!/usr/bin/env python3
"""Restore the ESP-Claw subset that main/idf_component.yml links against.

ESP-Claw is third-party code, so it lives in `managed_components/esp_claw/`
next to the other components the project depends on - and that directory is not
versioned. Run this script after a fresh clone (or after `idf.py fullclean` wiped
managed_components) to put the pinned subset back:

    python tools/fetch_esp_claw.py                        # clone from GitHub
    python tools/fetch_esp_claw.py --source D:\\esp-claw   # use an existing clone

The subset keeps the upstream directory layout, so the relative `path:`
dependencies of the ESP-Claw components keep resolving.
"""

import argparse
import datetime
import os
import shutil
import subprocess
import sys
import tempfile

UPSTREAM = 'https://github.com/espressif/esp-claw.git'
COMMIT = '1402b2f8a754453e467dc8fa37ae2b5822856bb0'

# Everything ESP-Claw needs on the panel today; later Phases add more
# (lua_modules, skills, ...) and extend this list. The paths are relative to the
# upstream repository root and are copied verbatim.
SUBSET = [
    'agent-framework',
    'components/runtime/agent_host',
    'components/runtime/claw_lua_runtime',
    'components/foundation/claw_utils',
    'components/foundation/settings',
    'components/foundation/claw_hw_registry',
]

IGNORE_DIRS = {'.git', '__pycache__', 'build', '.pytest_cache', '.venv'}
IGNORE_SUFFIX = ('.pyc', '.pyo', '.log')

VENDORED_MD = """# ESP-Claw 本地引入（vendored）

由 `tools/fetch_esp_claw.py` 生成，不要手工改这个目录。

| 项 | 值 |
|---|---|
| 上游仓库 | {upstream} |
| 锁定版本 | `master @ {commit}` |
| 生成日期 | {date} |

## 拷了哪些目录（原样，未改一行）

保留上游相对布局，所以各组件 `idf_component.yml` 里的 `path: ../../../…` 仍能解析：

- `agent-framework/`：Rust agent runtime（`crates/claw-cabi` 的 C ABI 头 + `prebuilt/esp32p4/*.a.zst`、`crates/claw-sys` 的 ESP-IDF 适配与 ABI guard）
- `components/runtime/agent_host/`：Agent Host C API（事件轮询 / 会话管理）
- `components/runtime/claw_lua_runtime/`：Lua 5.5 运行时（`claw_agent` 必填）
- `components/foundation/claw_utils/`：公共工具（`claw_paths` / `claw_event` / `claw_task` …）
- `components/foundation/settings/`：设置存储（NVS）
- `components/foundation/claw_hw_registry/`：硬件资源注册表（lua runtime 依赖）

## 需要的托管组件（组件管理器自动下载）

- `espressif/lua` `^5.5.1`（`claw_lua_runtime` 依赖）
- `espressif/cjson` `^1.7.19`（`claw_utils` / `settings` / `claw_lua_runtime` 依赖）

## 接入方式

`main/idf_component.yml` 用本地路径依赖引入入口组件：

```yaml
  agent_host:
    path: ../managed_components/esp_claw/components/runtime/agent_host
```

组件管理器会顺着 `agent_host/idf_component.yml` 里的 `path:` 依赖把
`agent-framework` / `claw_utils` / `settings`，再顺着 `claw_lua_runtime` 把
`claw_hw_registry` 一起拉进来。`managed_components` 里的未知目录只会触发一条警告
（`idf_env.ps1` 设了 `IDF_COMPONENT_SUPPRESS_UNKNOWN_FILE_WARNINGS=1` 关掉），不会被删。

## 不要做的事

- 不要改 `agent-framework/crates/claw-sys/csrc/claw_rs_idf_compat.c`（ABI guard，PDF §15 禁止关闭检查）。
- 不要绕过 `CONFIG_LIBC_NEWLIB=y`。
- 升级上游时整体重跑本脚本并更新 `COMMIT` 与 `docs/esp_claw/04_vendored_subset.md`。
"""


def git(args, cwd=None):
    return subprocess.run(['git'] + args, cwd=cwd, check=True, stdout=subprocess.PIPE).stdout


def extract(repo, rev, dest):
    """Write SUBSET of `rev` from the git object database of `repo` into `dest`.

    The blobs are read straight from the object database instead of checking the
    commit out: upstream has names Windows cannot create (aux.electra.md under
    components/lua_modules, a reserved device name), and checkout refuses the
    whole tree because of them, sparse checkout included.
    """
    listing = git(['-C', repo, 'ls-tree', '-r', '-z', rev] + SUBSET)
    wanted = []
    for entry in listing.split(b'\0'):
        if not entry:
            continue
        meta, path = entry.split(b'\t', 1)
        _mode, kind, sha = meta.split(b' ')
        if kind != b'blob':
            continue
        rel = path.decode()
        parts = rel.split('/')
        if any(part in IGNORE_DIRS for part in parts) or rel.endswith(IGNORE_SUFFIX):
            continue
        wanted.append((sha, rel))
    if not wanted:
        sys.exit('nothing found under %s in %s' % (SUBSET, rev))

    proc = subprocess.Popen(['git', '-C', repo, 'cat-file', '--batch'],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        for sha, rel in wanted:
            proc.stdin.write(sha + b'\n')
            proc.stdin.flush()
            header = proc.stdout.readline().split()
            if len(header) < 3:  # "<obj> missing"
                sys.exit('cannot read %s (%s)' % (rel, b' '.join(header).decode()))
            size = int(header[2])
            data = proc.stdout.read(size)
            proc.stdout.read(1)  # trailing newline
            out = os.path.join(dest, *rel.split('/'))
            os.makedirs(os.path.dirname(out), exist_ok=True)
            with open(out, 'wb') as f:
                f.write(data)
    finally:
        proc.stdin.close()
        proc.wait()
    return len(wanted)


def from_source(source, commit, dest):
    if subprocess.run(['git', '-C', source, 'cat-file', '-e', commit + '^{commit}']).returncode != 0:
        sys.exit('%s does not contain commit %s' % (source, commit[:12]))
    return extract(source, commit, dest)


def from_github(commit, dest):
    tmp = tempfile.mkdtemp(prefix='esp-claw-')
    try:
        git(['init', '--quiet', tmp])
        git(['-C', tmp, 'remote', 'add', 'origin', UPSTREAM])
        print('fetching %s @ %s' % (UPSTREAM, commit[:12]))
        sys.stdout.flush()
        git(['-C', tmp, 'fetch', '--quiet', '--depth', '1', 'origin', commit])
        return extract(tmp, 'FETCH_HEAD', dest)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    project = os.path.dirname(here)  # ESP32P4/

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--source', default=None,
                        help='已有的 esp-claw 克隆（离线时用；HEAD 必须在锁定 commit 上）')
    parser.add_argument('--dest', default=os.path.join(project, 'managed_components', 'esp_claw'),
                        help='目标目录（默认 managed_components/esp_claw）')
    parser.add_argument('--commit', default=COMMIT, help='上游 commit（默认锁定值）')
    parser.add_argument('--force', action='store_true', help='已就绪也重新铺一遍')
    args = parser.parse_args()

    dest = os.path.abspath(args.dest)
    marker = os.path.join(dest, 'VENDORED.md')
    if not args.force and os.path.isfile(marker):
        with open(marker, encoding='utf-8') as f:
            if args.commit in f.read():
                print('ESP-Claw subset already at %s: %s' % (args.commit[:12], dest))
                return

    if os.path.isdir(dest):
        shutil.rmtree(dest)
    os.makedirs(dest)

    if args.source:
        count = from_source(os.path.abspath(args.source), args.commit, dest)
    else:
        count = from_github(args.commit, dest)

    with open(marker, 'w', encoding='utf-8', newline='\n') as f:
        f.write(VENDORED_MD.format(upstream=UPSTREAM, commit=args.commit,
                                   date=datetime.date.today().isoformat()))

    print('ESP-Claw subset ready: %s (%d files)' % (dest, count))


if __name__ == '__main__':
    main()
