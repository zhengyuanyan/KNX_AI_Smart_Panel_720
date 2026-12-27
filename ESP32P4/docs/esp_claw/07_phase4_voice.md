# Phase 4 —— 语音集成（ESP-SR + 在线 ASR/TTS）

PDF §14 的 Phase 4：

> 语音集成：连接 ESP-SR。本地唤醒。AFE 处理。在线 ASR。Agent 对话。在线 TTS。播放控制。
> 验收：用户唤醒设备后，可以通过中文语音控制 KNX。

PDF §9（语音）与 §12（音频资源）的硬性要求：

* 音频资源必须由 Audio Manager 统一管理，禁止 ESP-Claw 或其他组件直接初始化第二套 I2S 驱动。
* 网络断开时仍允许本地固定命令执行（本地唤醒 + 固定命令不依赖云端）。
* 在线 ASR / TTS 走 HTTP，要有超时和错误处理（§11）。

---

## 1. 数据通路

```
ES8389 ADC（双麦克风, GPIO13 ASDOUT）
  → board_es8389 (esp_codec_dev IN + I2S0 RX, 16 kHz 立体声)
  → audio_manager_capture_read()                     ← audio_manager 仍是唯一持有 codec 的组件
  → voice_capability / voice_afe.c
        ├─ AFE（WebRTC NS + VAD + WakeNet10「你好小智」，Type FD / Low-Cost，缓冲放 PSRAM）
        │     唤醒 → VAD 判停（静音 800 ms 或 9 s 超时）→ 缓存 12 s 语音
        ├─ MultiNet7 中文（mn7_cn，pinyin 命令词）→ 本地固定命令（断网可用）
        │     → knx_capability_call() → KNX 组对象
        └─ 说完一句 → voice_on_utterance() → voice worker 任务
              → 在线 ASR（OpenAI 兼容 POST /audio/transcriptions，multipart wav 16 kHz mono）
              → 文本 → claw_adapter_submit() → ESP-Claw Agent（Phase 2/3 的 LLM + KNX 工具）
              → Agent 回复文本 → 在线 TTS（POST /audio/speech, response_format=pcm, 24 kHz mono）
              → 24 kHz → 16 kHz 线性重采样 → audio_manager_voice_play_*() → ES8389 DAC
```

组件职责：

| 文件 | 内容 |
| --- | --- |
| `components/board_es8389` | 新增 I2S **RX（全双工）**、codec **IN** 设备（`ESP_CODEC_DEV_TYPE_IN`）、`board_es8389_voice_open/read/close/play_open/set_mic_gain`；语音会话期间 `board_es8389_open()` 拒绝音乐（`OWNER_VOICE`） |
| `components/audio_manager` | `audio_manager_voice_open/close/active/capture_read/voice_play_open/write/close`；**codec 让出机制** `audio_manager_set_codec_yield_cb()`：音乐要播时先让语音侧交出 codec，音乐关掉后语音自己重新打开（ES8389 只有一套时钟，16 kHz 语音和 44.1 kHz 音乐不能同时用） |
| `components/voice_capability` | `voice_capability.h`（PDF §9 的 `init/start/submit_text/speak` + 项目扩展）、`voice_settings.c`（ETS + NVS）、`voice_afe.c`（ESP-SR 管线 + 采集任务）、`voice_net.c`（ASR/TTS 客户端）、`voice_capability.c`（一次语音轮次的状态机、离线固定命令、worker 任务） |
| `components/claw_adapter` | 控制台 `/voice ...`；`claw_adapter_llm_field()` 给语音用 LLM 地址/Key 做兜底 |
| `main/app_main.c` | `voice_capability_init()` + `set_adapter()`（在 `claw_adapter_create()` 之后）、事件回调里 `voice_capability_on_agent_event()`、`claw_selftest_task` 末尾按 ETS 开关 `voice_capability_start()` |
| `partitions.csv` | 新增 `model, data, 0x82, 0x1820000, 0x400000`（3.5 MB 模型镜像，`idf.py flash` 会烧 `build/srmodels/srmodels.bin`）；**两个 OTA 槽同时在 16 MB 以下**（ota_0 0x20000 / ota_1 0x810000，各 0x7F0000 = 7.75 MB），**littlefs 整块在 16 MB 以上**（0x1000000 / 8 MB，不再跨 16 MB 边界）—— 见 §2.1 |

---

## 2. ESP-SR 模型的加载方式（重要）

`partitions.csv` 里 `model` 分区在 **0x1820000（24 MB）**，超出 ESP32-P4 的 24-bit flash mmap 窗口（16 MB）：

```
E (16826) flash_mmap: Address 0x01820000 is out of range for 24bit flash mapping, see
CONFIG_BOOTLOADER_CACHE_32BIT_ADDR_QUAD_FLASH ...
ESP_ERROR_CHECK failed: esp_err_t 0x102 (ESP_ERR_INVALID_ARG) at model_path.c:328
func: srmodel_mmap_init  ->  abort()  ->  开机就重启
```

打开 `CONFIG_BOOTLOADER_CACHE_32BIT_ADDR_QUAD_FLASH` 是实验选项且要求 4 线 flash（本板 `CONFIG_ESPTOOLPY_FLASHMODE_DIO`），
所以改用 esp-sr 自己的「模型数据在 RAM 里」路径：

1. `esp_partition_read(model, 0, buf, size)` 把 4 MB 分区读进 **PSRAM**（实测 515~563 ms，一次性）；
2. `srmodel_load(buf)`（`model_path.h` 导出，官方 host 路径同一个函数）在缓冲区上解析模型表。

日志：

```
I (16482) voice_afe: srmodels: 3 model(s) read from the "model" partition into PSRAM in 520 ms
I (16482) voice_afe:   model[0] = fst
I (16482) voice_afe:   model[1] = mn7_cn
I (16482) voice_afe:   model[2] = wn10_nihaoxiaozhi
```

模型：`wn10_nihaoxiaozhi`（WakeNet10「你好小智」）+ `mn7_cn`（MultiNet7 中文量化）+ `fst`。
`sdkconfig(.defaults)` 里对应 `CONFIG_SR_WN_WN10_NIHAOXIAOZHI=y`、`CONFIG_SR_MN_CN_MULTINET7_QUANT=y`。

> **不要开 `CONFIG_ESPDL_COMPILE_STRIP`**：esp-sr 自带的 `tool/esp-sr-req.yml` 只覆盖 WakeNet，strip 之后
> MultiNet 每帧刷 `Mul: no Mul kernel for packed key 0x11`（实测 2926 条），推理结果是垃圾
> （唤醒词在静音里每几秒误触发一次）。虽然能省 1.7 MB flash / 8 KB 内部 RAM，但功能不正确。

### 2.1 分区布局：16 MB 是一道硬墙

ESP32-P4 的 24-bit flash mmap 窗口只到 **16 MB（0x1000000）**，应用镜像本身也是靠这个窗口做 XIP 的
（`esp_partition_mmap`）。所以布局受两条约束：

* **app 分区必须整个在 16 MB 以下** —— 否则 `esp_image`/`esp_partition_mmap` 直接报
  `out of range for 24bit flash mapping`，A/B 的第二个槽位跑到 16 MB 以上就等于 OTA 不可用；
* **数据分区不要跨 16 MB 边界** —— 跨界的分区有一半块在窗口外，mmap/加密读写行为不一致。

现在的 `partitions.csv`：

| 分区 | 偏移 | 大小 | 说明 |
| --- | --- | --- | --- |
| `ota_0` | 0x20000 | 0x7F0000 (7.75 MB) | 结束于 0x810000，在 16 MB 以下 |
| `ota_1` | 0x810000 | 0x7F0000 (7.75 MB) | 结束于 **0x1000000 = 16 MB**，正好贴着边界 |
| `littlefs` | 0x1000000 | 0x800000 (8 MB) | 整块在 16 MB 以上，结束于 0x1800000 |
| `model` | 0x1820000 | 0x400000 (4 MB) | ESP-SR 模型，读进 PSRAM 再用 `srmodel_load()` |

两个 OTA 槽各 7.75 MB 是「两个槽等大、且都在 16 MB 以下」能取到的最大值（16 MB − 0x20000 再一半）。
当前镜像 0x6916C0（6.88 MB），每槽剩 **0x15E940 = 1.44 MB（17 %）**，和原来 2 × 8 MB 的余量相同
（`knx_smart_panel_720.bin binary size 0x6916c0 ... Smallest app partition is 0x7f0000, 17% free`）。
旧布局（littlefs 0x820000、ota_1 0x1020000，且 littlefs 跨过 16 MB）的设备要**整片烧一次**：
分区表 + `ota_data_initial.bin` + app + `0x1000000` 的 littlefs + `0x1820000` 的 srmodels。

---

## 3. 离线固定命令（MultiNet7 中文）

中文 MultiNet 的识别单元是**拼音**（esp-sr「命令词」文档：`打开空调` 要写成 `da kai kong tiao`），
汉字短语会被 `check_speech_command()` 判为非法（实测 12 条全部 `ESP_ERR_INVALID_STATE`）。所以
`voice_afe.c` 的命令表是「pinyin → 中文」两列：

| id | 拼音（送 MultiNet） | 中文（送 KNX 处理） |
| --- | --- | --- |
| 1 | `da kai deng` | 打开灯 |
| 2 | `guan bi deng` | 关闭灯 |
| 3 | `kai deng` | 开灯 |
| 4 | `guan deng` | 关灯 |
| 5 | `ba deng da kai` | 把灯打开 |
| 6 | `ba deng guan diao` | 把灯关掉 |
| 7 | `da kai chuang lian` | 打开窗帘 |
| 8 | `guan bi chuang lian` | 关闭窗帘 |
| 9 | `da kai kong tiao` | 打开空调 |
| 10 | `guan bi kong tiao` | 关闭空调 |
| 11 | `da kai di nuan` | 打开地暖 |
| 12 | `guan bi di nuan` | 关闭地暖 |

命中 `command_id` 后走 `voice_on_local_command()`：先在 `device_registry` 里按名字解析，否则取该类型的
第一台设备，再调 `knx_capability_call()`（灯/插座 → `knx.light.on|off`，窗帘 → `knx.curtain.open|close`，
空调/地暖 → `knx.climate.set_mode`（on = `auto`，off = `off`(DPT 20.105) / `protection`(DPT 20.102)））。
**整条链路不联网**，符合 PDF §9。

设备名相关的短语（“打开客厅灯”）需要汉字转拼音，esp-sr 没有运行期 g2p，暂不支持 —— 报设备名的说法请走在线语音。

---

## 4. 唤醒与防误触发

* 采集任务：`voice_afe` 任务优先度 **2**（低于 Agent / LVGL / ESP-Hosted 21-22 / 音频 feeder），
  每轮结束 `vTaskDelay(1)`。曾经用优先度 4 且不让出，Agent 轮次 + AFE 同时跑把 IDLE1 饿死，
  实测触发 `task_wdt: - IDLE1 (CPU 1)` 刷屏。
* `fetch_with_delay(afe, 300 ms)`，每次 feed 取 `feed_chunk/fetch_chunk = 2` 帧；用 `fetch(0)` 轮询会刷
  `AFE: Ringbuffer of AFE is empty, Please use feed() to write data`。
* WakeNet 用 **`DET_MODE_95`**（aggressive，模型在 PSRAM 里）。`DET_MODE_90` 在静音里每 2~3 秒
  误触发（`prob_max≈1.9`），`DET_MODE_95` + 下面的能量门之后基本没有误触发。
* **唤醒能量门是相对的**（`voice_afe.c` 的 `mic_level_track()` / `wake_level_ok()`）：
  每 64 ms 的采集块算左麦**均方值**，维护一个「衰减峰值」（每块 ×7/8，约 0.9 s 掉 20 dB）和一个
  「缓慢上升的底噪」；唤醒帧只有在
  `peak >= 4 × noise`（比底噪高 6 dB）且 `peak >= 120`（rms ≈ 11 counts）时才被接受，否则打
  `wake word ignored: no speech (mic peak … dBFS, noise … dBFS, afe … dBFS)`。
  **第一版用的是绝对门限 `AFE data_volume < -45 dBFS 丢弃`，把真实的「你好小智」也丢掉了**
  （实测 ES8389 ADC 很安静：12 dB PGA 下底噪 −69 dBFS、说话 −59 dBFS，日志里两次唤醒都被丢：
  `wake word ignored: too quiet (-69.2 dBFS < -45.0 dBFS)` / `(-58.9 dBFS < -45.0 dBFS)`）——
  现在改成相对底噪判定，并且底噪跟着增益一起换算，换增益不用再调阈值。
* 麦克风 PGA 增益 **24 dB**（`board_es8389.c` 的 `s_mic_gain_db`，`board_es8389_set_mic_gain()` 可调）。
  曾经降到 12 dB「减少底噪」，结果把语音也压到了 −59 dBFS —— 正好贴着 AFE 的 VAD 能量门限
  （`vad_energy_threshold` 默认 −60 dBFS），于是 WakeNet 检测到了但 VAD 不认为在说话。回到 24 dB 后
  语音约 −47 dBFS，`/voice rec` 报告的静音 RMS ≈ 21 counts（−64 dBFS）。
  `/voice rec` 的「左麦电平 RMS」现在是**真 RMS**（counts，满量程 32768），之前打的是均方值。
* 结束判定：VAD 静音 800 ms 或唤醒后 9 s 超时；短于 300 ms 的片段丢弃。

---

## 5. 在线 ASR / TTS（OpenAI 兼容接口）

| 项 | 值 |
| --- | --- |
| ASR | `POST <url>`，`multipart/form-data`：`model` + `file`（自建 44 字节 RIFF/WAVE 头 + 16 kHz mono pcm16），回包取 `{"text":"..."}` |
| TTS | `POST <url>`，`application/json`：`{"model":..,"input":..,"voice":..,"response_format":"pcm"}`，回包按 **24 kHz mono pcm16** 处理，再重采样到 16 kHz 播 |
| 超时 | 30 s（`VOICE_HTTP_TIMEOUT_MS`），TLS 用 `esp_crt_bundle_attach`，Key 用 `Bearer` 头 |
| 缓冲 | 请求体/回包都在 PSRAM（ASR 回包 1 KB、TTS 最多 30 s = 1.44 MB） |
| 报错 | `ESP_ERR_NOT_SUPPORTED`（HTTP 404，说明服务商没有音频接口）、`ESP_ERR_NOT_FOUND`（没配地址）、`ESP_FAIL`（其它） |

地址/模型/发音人/Key 的解析顺序（`voice_settings_asr_endpoint()` / `voice_settings_tts_endpoint()`）：

1. 语音设置里的 `Voice_asr_url` / `Voice_tts_url`（ETS 页面或 `/voice set`）；
2. 留空 → 用 AI 大模型的 `llm_base_url` + `/audio/transcriptions` / `/audio/speech`；
3. Key：`Voice_api_key` → 留空用 `llm_api_key`。

默认模型 `whisper-1` / `tts-1` / 发音人 `alloy`（可在 ETS 或 `/voice set` 里改）。

### 5.1 验收现状（DeepSeek 没有音频接口）

用户指定用 DeepSeek 的 Key，实测 DeepSeek **没有** ASR/TTS 接口：

```
W (55016) voice_net: TTS endpoint https://api.deepseek.com/v1/audio/speech answered HTTP 404:
  {"error":{"message":"Not Found ...","type":"not_found_error","code":"not_found_error"}}
W (55018) voice: TTS unavailable (ESP_ERR_NOT_SUPPORTED): the reply is shown in the log/console only
```

ASR 同样落到 `https://api.deepseek.com/v1/audio/transcriptions`，被服务端在写 multipart 时直接
`Connection reset by peer`。所以**在线 ASR/TTS 无法用 DeepSeek 验收**，需要另配一个支持音频的服务商：

* 阿里云 DashScope / 硅基流动 SiliconFlow / OpenAI 等任一 OpenAI 兼容网关；
* 在 ETS「通用」页 **语音设置** 里填 `语音 ASR 接口地址` / `语音 TTS 接口地址`（以及模型、发音人、Key），
  或者串口 `/voice set asr_url <url>`、`/voice set tts_url <url>`，然后 `/voice say 你好` 试播。

已实际验证的部分：

```
I (26047) voice: local command: 打开灯
I (26048) device_model: write dev#0 field 0 (KO 445) = 1
I (26048) knx_capability: knx.light.on {"device":"KNX 通道 1-开关"} -> ok (0 ms): {... "knx_programmed":false ...}
I (26049) voice: local command executed: knx.light.on ...

/HOST/ /voice ask 你好，你是谁
I (26551) voice: submitted to the agent (voice): 你好，你是谁
AI> 你好！我是 ESP-Claw，一个跑在这台设备上的智能助手。我可以帮你用语音或文字控制设备、查询状态、执行一些自动化任务。有什么需要我帮忙的吗？
I (54631) app_main: claw event type=1 session=162 turn=1 ... text=你好！我是 ESP-Claw ...
I (54632) voice: agent reply for the voice turn (198 chars) -> TTS
W (55016) voice_net: TTS endpoint https://api.deepseek.com/v1/audio/speech answered HTTP 404 ...
```

即：唤醒词/AFE/VAD/麦克风采集/离线固定命令/KNX 工具/Agent 中文对话/「回复 → TTS」这条链路
全部跑通，只差真实的 ASR/TTS 服务商和真人对着面板说「你好
### 5.2 codec 交接：语音监听 ↔ 音乐 ↔ 触摸音（一个 codec 的仲裁）

ES8389 的 ADC 和 DAC 共用 MCLK/BCLK/LRCK，所以**同一时刻只能有一个采样率**：语音监听占着 16 kHz 时，
44.1 kHz 的 MP3 和触摸音都起不来。`audio_manager` 是 codec 的唯一持有者（PDF §12），它用一个「临时让出」
状态机把三方错开：

```
音乐/触摸音要用 codec
  → s_codec_taken = true                    (先预约，再让出：防语音抢回)
  → s_voice_yield_cb → voice_afe_codec_yield() → audio_manager_voice_close()   (16 kHz 会话关掉)
  → board_es8389_open()/touch_open()  按 44.1 kHz 打开
  → ……播完之后 audio_manager_close() / 点击播完 + AM_TOUCH_TAIL_US(120 ms) 让 DMA 排空
  → s_codec_taken = false
  → voice_afe 任务（每 100 ms 轮询 audio_manager_codec_busy()）重新 audio_manager_voice_open(16000)
     → board_es8389_voice_open() → 语音恢复监听（AFE reset_buffer）
```

两个坑（都实测过）：

* **抢回竞态**：最初的版本只在 `audio_manager_open()` 里先让出、再打开 codec，语音任务看到
  `!audio_manager_is_open()` 就在这几十毫秒里把 codec 抢回去了 → 第一次播 MP3 直接
  `audio_manager voice session holds the codec` / `mp3_player: audio output open failed`。
  现在 `s_codec_taken` 在**让出之前**就置位，`audio_manager_voice_open()` 也会拒绝（返回
  `ESP_ERR_INVALID_STATE`），语音任务只看 `audio_manager_codec_busy()`。
* **触摸音被拒**：`touch_sound` 原来直接调 `board_es8389_touch_open()`，语音一开就永远
  `ESP_ERR_INVALID_STATE`（点了没声音），因为 `board_es8389_touch_open()` 拒绝 `s_voice_in_open`。
  现在 `touch_sound` 走 `audio_manager_touch_open()/touch_write()`，跟音乐一样拿 / 还 codec。

实测日志（语音开着，串口 `/audio click` + `/audio play`）：

```
[HOST SENT] /audio                 →  stream=0(stopped) voice=1 codec_busy=0
[HOST SENT] /audio click
I audio_manager: touch sound takes the codec over from the voice assistant
I voice_afe: codec handed over to the music player
I board_es8389: DAC opened: 44100 Hz, 16 bit stereo, volume 88%, TC8002D on
I voice_afe: voice assistant back on the codec (wake word active)        ← 120 ms 后自己回来
[HOST SENT] /audio play
I audio_manager: music takes the codec over from the voice assistant
I board_es8389: DAC opened: 44100 Hz, 16 bit stereo, volume 44%, TC8002D on
I audio_manager: stream open: 44100 Hz, 2 ch -> 本机扬声器
I mp3_player: play: 西海情歌 (file:///sdcard/mp3/西海情歌-降央卓玛.mp3)
[HOST SENT] /audio                 →  stream=1(playing) voice=0 codec_busy=1
[HOST SENT] /audio stop
I voice_afe: voice assistant back on the codec (wake word active)
[HOST SENT] /audio                 →  stream=0(stopped) voice=1 codec_busy=0
```

音乐播放期间语音是「失聪」的（codec 不在手上）；TTS 播报时如果用户点了屏幕，触摸音会按同一路径
把 codec 拿走、回复会被截断（日志 `music / touch sound owns the codec: the reply is not spoken`）。

**唤醒词默认开启**：`voice_settings_load()` 里 `s_settings.enabled` 初值是 `true`（NVS 里没有
`enable` 记录时就是开），ETS 的 `Voice_assistant_enable` 默认值也是 1；只有明确 `/voice off`
（NVS enable=0）或 ETS 选 0 才关。开机 `voice settings loaded (enabled)` / `voice assistant started`。

---

## 6. 内存：内部 SRAM 才是瓶颈

voice 相关实测（`voice_afe.c` 每个阶段都打 `voice_heap_log()`）：

| 阶段 | 内部 RAM 空闲 |
| --- | --- |
| 开机 `heap: internal ...`（radios 之前） | 161 195 B |
| 模型镜像读入 PSRAM + 解析 | 153 679 B（−7.5 KB） |
| AFE 创建（NS+VAD+WakeNet，Type FD / Low-Cost，`AFE_MEMORY_ALLOC_MORE_PSRAM`） | 135 355 B（−18.3 KB） |
| MultiNet7 `create(mn7_cn, 3000)` | 117 995 B（−17.4 KB） |
| 采集任务起来（`voice running`） | 117 631 B |
| radios（Wi-Fi + BT over ESP-Hosted）之后 | **60 047 B** |

问题：voice 一开，ESP-Hosted 的 SDIO/Wi-Fi/BT 就没缓冲了 —— 实测在 39.5 KB 空闲时
**Wi-Fi 关联失败**（只有 `Wi-Fi station started`，拿不到 IP）、`BT_HCI: command_timed_out`、
之后所有 TLS 都是 `getaddrinfo() returns 202`。

解法（`sdkconfig(.defaults)`）：`CONFIG_ESP_HOSTED_DFLT_TASK_FROM_SPIRAM=y`
（ESP-Hosted host 侧任务栈搬到 PSRAM，KNX/音频/LVGL 的栈早就这么做），内部 RAM 回收约 21 KB：

| 状态 | radios 之后内部空闲 |
| --- | --- |
| voice 关闭 | 100 771 B |
| voice 打开 | 60 047 ~ 63 819 B（伴随 Wi-Fi 正常关联、拿到 IP 192.168.1.107） |

PSRAM：模型镜像 4 MB + AFE 1.2 MB + MultiNet 3.0 MB + 语音缓冲 ≈ 8.5 MB，剩余 14.6 MB。

---

## 7. ETS 参数（通用页「语音设置」，ApplicationVersion 9）

| 参数 | 地址 | 长度 | 说明 |
| --- | --- | --- | --- |
| `Voice_assistant_enable` | 13736 | 1 B | **1 开机启用语音助手（默认，值为 1）** / 0 关闭 |
| `Voice_api_key` | 13744 | 128 B | ASR/TTS 的 Key（留空 = 用 AI 大模型的 Key） |
| `Voice_asr_url` | 13872 | 128 B | ASR 接口地址（留空 = AI 模型地址 + `/audio/transcriptions`） |
| `Voice_asr_model` | 14000 | 64 B | ASR 模型（留空 = `whisper-1`） |
| `Voice_tts_url` | 14064 | 128 B | TTS 接口地址（留空 = AI 模型地址 + `/audio/speech`） |
| `Voice_tts_model` | 14192 | 64 B | TTS 模型（留空 = `tts-1`） |
| `Voice_tts_voice` | 14256 | 32 B | 发音人（留空 = `alloy`） |

XML 里新增 `PT-32byteTxT`、`PT-VoiceEnable`（0/1 枚举）两个类型、`P-4610..4616`、`R-4210..4216`、
`PB-131`「Voice setting / 语音设置」、`PS-1701..1703`、zh-CN 翻译；`.\build.ps1` 自动把版本从 7 升到 8
（`AD04-08-0000`，`ReplacesVersions="1 2 3 4 5 6 7"`），`Voice_assistant_enable` 的默认值在
v9（`AD04-09-0000`）改成 **1**；`knxprod.h` 生成
`Voice_assistant_enable` / `Voice_api_key`(+`Length`) / `Voice_asr_url` / `Voice_asr_model` /
`Voice_tts_url` / `Voice_tts_model` / `Voice_tts_voice`。

设置存在 NVS 命名空间 `claw_voice`；`voice_settings_load()` 开机先读 NVS 再用 ETS 参数覆盖
（ETS 留空的字段保留设备已有值；**NVS 里没有 `enable` 记录时默认开启**）。Key 在日志里只显示 `sk-***abcd`。

---

## 8. 串口命令（`/voice`）

| 命令 | 作用 |
| --- | --- |
| `/voice` | 状态一行：running / afe wake-word / paused / enabled / 各设置（Key 脱敏）+ 麦克风电平 `mic -65.4 dBFS (peak -46.9, noise -71.8, gate -65.7)`：当前块电平、衰减峰值、底噪、唤醒门限（峰值超过 gate 才会被接受） |
| `/voice on` / `/voice off` | 开关语音助手（存 NVS；off 会停采集并释放 codec） |
| `/voice set <字段> <值>` | 改 `asr_url` / `asr_model` / `tts_url` / `tts_model` / `tts_voice` / `key`（空值 = 清空） |
| `/voice say <文字>` | 直接跑一次在线 TTS 并播放 |
| `/voice rec [毫秒]` | 报左麦 RMS 电平 + 录一段走一次在线 ASR |
| `/voice cmd <文字>` | 走一次离线固定命令处理（例 `/voice cmd 打开灯`） |
| `/voice ask <文字>` | 走一次完整语音轮次：提交给 Agent，并把回复交给 TTS 播报 |
| `/voice` 的 `rec` 里的 `RMS` | 麦克风链路自检（静音 ~70~200，说话/碰面板上到几千~1.3 万） |

`/voice rec` 里的「录音电平」用的是采集任务算的左麦 RMS，语音助手被暂停（ASR 中）时读到的可能是旧值。

音频通道的诊断命令（不属于 `/voice`，见 §5.2）：

| 命令 | 作用 |
| --- | --- |
| `/audio` | 一行状态：`stream=<open>(<MP3 状态>) voice=<监听中> codec_busy=<被别人占用>` + 输出/音量/静音/触摸音音量/曲目 |
| `/audio click` | 播一次触摸音（走 `audio_manager_touch_*`，会先从语音手里拿 codec） |
| `/audio play` / `/audio stop` | 播 / 停 MP3（`mp3_player_play()` / `mp3_player_stop()`） |

---

## 9. 代码分布

```
components/voice_capability/
  include/voice_capability.h   PDF §9 接口 + 项目扩展（状态/开关/测试钩子/本地命令）
  voice_internal.h             内部结构（voice_settings_t、采样率、各缓冲上限、内部函数）
  voice_settings.c             NVS + ETS 参数、地址/Key 兜底、脱敏摘要
  voice_afe.c                  模型加载、AFE + WakeNet + MultiNet、采集任务、云端让出、诊断
  voice_net.c                  ASR（multipart wav）/ TTS（JSON → PCM）客户端
  voice_capability.c           语音轮次状态机、worker 任务、离线固定命令、TTS 播放、事件回调
```

依赖：`audio_manager`、`board_es8389`、`claw_adapter`、`device_model`、`device_registry`、
`knx_capability`、`knx_app`、`esp_http_client`、`esp-tls`、`mbedtls`、`spi_flash`、`espressif__esp-sr`。

---

## 10. 遗留 / 下一步

1. **在线 ASR / TTS 需要服务商**：拿到支持 `/audio/transcriptions`、`/audio/speech` 的 Key 后，在 ETS
   「语音设置」或 `/voice set` 里填地址即可验收 PDF §14 的完整验收（真人说「你好小智」→ 中文控制 KNX）。
2. **唤醒词与设备名**：目前固定命令只有 12 条通用说法；「打开客厅灯」这类带设备名的说法只能用在线语音。
3. ~~`ota_1` 在 16 MB 以上~~ —— **已修**：两个 OTA 槽都挪到 16 MB 以下（ota_0 0x20000 / ota_1 0x810000，
   各 7.75 MB），littlefs 整块挪到 16 MB 以上（0x1000000 / 8 MB），见 §2.1。
4. **DeepSeek Key 已出现在会话里**：请轮换（NVS 里那份也要重新 `/key` 写入）。
