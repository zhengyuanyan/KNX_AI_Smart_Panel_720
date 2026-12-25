# KNX AI Smart Panel 720

720×720 触摸屏 KNX 智能面板，主控 **ESP32-P4**（LVGL 界面 + KNX 协议栈），
无线部分由 **ESP32-PICO-D4** 协处理器通过 SDIO 以 ESP-Hosted（Wi-Fi + 蓝牙控制器）方式提供，
整块面板可被 ETS 编程（OpenKNX/knx 协议栈 + `KNX_Smart_Panel_720.knxprod` 产品库）。

```
┌──────────────────────── ESP32-P4 (主控, COM6 USB-Serial/JTAG) ───────────────────────┐
│  LVGL 9 界面(ui_core/ui_pages/ui_widgets)   KNX 协议栈(knx_service: OpenKNX knx 2.4.0 │
│  720x720 MIPI-DSI(FL7702NI) + PPA 旋转       + tpuart 1.1.0, TP1 TPUart)              │
│  FT6336U 触摸   W25Q128 字库盘   设备模型(device_model, 由 ETS XML 生成)                │
└───────────────┬─────────────────────────────────────────────────┬─────────────────────┘
        4 位 SDIO（GPIO28..33 + EN=GPIO27）                 UART1 GPIO50/51
                │                                            SAVE=GPIO52, 编程按钮=GPIO49
┌───────────────┴──────────────┐                      ┌──────────┴───────────┐
│ ESP32-PICO-D4 协处理器         │                      │ KNX TPUart 收发器      │
│ ESP-Hosted 3.1.0 CP          │                      │ (NCN5120 / TP-UART-2) │
│ Wi-Fi 基带 + 蓝牙控制器         │                      │     KNX TP 总线        │
└──────────────────────────────┘                      └──────────────────────┘
```

## 目录结构

| 路径 | 内容 |
| :--- | :--- |
| `ESP32P4/` | 面板固件（ESP-IDF v6.1.1，目标 `esp32p4`） |
| `ESP32P4/gui/ui_core` | LVGL 任务、显示/触摸、背光、熄屏、主题 |
| `ESP32P4/gui/ui_pages` `ui_widgets` `ui_nav` | 页面（含首页天气卡片）、控件（含 Lottie 动画）、导航、状态栏、网络设置 |
| `ESP32P4/components/knx_service` | KNX 协议栈封装 + EEPROM 仿真 + 分组对象绑定（`third_party/` 内为 OpenKNX/knx、OpenKNX/tpuart，GPLv3） |
| `ESP32P4/components/device_model` | 由 `KNX_Smart_Panel_720.xml` 生成的房间/设备/字段模型 |
| `ESP32P4/components/weather_service` | Open-Meteo 天气（ETS 经纬度 → 当前天气/今天昨天温差/紫外线/PM2.5，中文地名反向地理编码） |
| `ESP32P4/components/wifi_hosted` | 协处理器电源管理（EN）+ Wi-Fi STA + 协处理器信息查询 |
| `ESP32P4/components/bt_audio` | hosted BT + Bluedroid + A2DP Source + 提示音（`tone.c`，W25Q128 `/audio/tone.wav`）+ PCM 源钩子 |
| `ESP32P4/components/board_es8389` | ES8389 DAC + TC8002D 功放驱动（esp_codec_dev），含触控提示音 |
| `ESP32P4/components/touch_sound` | 触控声音（提示音 + 功放按需开关 + 开关/音量存 NVS） |
| `ESP32P4/components/sd_card` | SD 卡（SPI3 + FATFS，CD/电源使能 GPIO） |
| `ESP32P4/components/audio_manager` | 音频输出路由（本机 / 蓝牙 A2DP）、音量、重采样与环形缓冲 |
| `ESP32P4/components/mp3_player` | SD 卡 MP3 播放（`esp_audio_codec` 解码 + ID3） |
| `ESP32P4/components/font_storage` `board_*` | W25Q128 (LittleFS) 字库 + 天气动画存储、MIPI-DSI 屏、触摸、SPI 屏驱动 |
| `ESP32P4/components/ota_service` | A/B 双系统固件升级（面板 `esp_ota_*` / 协处理器 ESP-Hosted CP OTA RPC）、固件文件校验 |
| `ESP32P4/KNX_Smart_Panel_720.xml` | ETS 产品数据库（OpenKNXproducer 输入） |
| `ESP32P4/build.ps1` `pack_baggages.ps1` | XML → `.knxprod` / `.h` / 设备模型 的构建脚本 |
| `ESP32P4/resources/` | 内部 littlefs 资源（字库、提示音、`weather/*.json` 天气动画），`tools/build_littlefs.py` 生成镜像 |
| `ESP32-PICO-D4/ESP-Hosted/` | 协处理器固件（ESP-Hosted CP：Wi-Fi + 蓝牙控制器），详见该目录 README |

## 功能

* 720×720 LVGL 界面：首页/房间/设备/功能页，自适应布局，浅色/深色主题，无触控熄屏（时间存 NVS）。
* 触控声音：设置里可开关并调节音量（与 MP3 音量互不影响），每次触摸播放 W25Q128 上的 `/audio/touch_click.wav`；
  TC8002D 功放只在发声瞬间打开（闲置/蓝牙播放时关断）；播放任务栈在 PSRAM。
* 首页音乐卡片：进度条无旋钮，顶部「弹出SD卡」「文件夹」——弹出会卸载并断开 SD 卡电源（插入才上电），
  文件夹用来浏览 SD 卡目录挑 MP3 播放。
* 标题栏时钟：KNX 时间对象未配置时用 SNTP（ntp.aliyun.com，北京时间 CST-8）的系统时间。
* 首页天气卡片：位置与经纬度取自 ETS（`地点经纬度设置`，中文地名由反向地理编码得到），Wi-Fi 联网后由
  Open-Meteo 取当前天气、今日/昨日温差、紫外线、PM2.5、体感/湿度/风，配合 W25Q128 上的 Lottie
  矢量天气动画（12 fps，ThorVG），每 15 分钟刷新。
* 首页音乐播放卡片（天气卡片右侧）：SD 卡上的 MP3 本地播放（`esp_audio_codec` 解码，ID3 标题/歌手，
  进度/上一首/播放暂停/下一首/音量），输出可在**本机扬声器（ES8389 + TC8002D）**与**蓝牙 A2DP 音箱**
  之间切换；音频缓冲全部在 PSRAM。
* KNX：TP1（TPUart）设备，支持 ETS 下载/编程、编程模式按钮 + LED 指示、分组对象读写、参数读取。
* 网络：设置页 Wi-Fi 开关 + AP 扫描 + 密码软键盘；蓝牙开关 + 配对/附近设备列表（可取消配对），
  配对设备自动回连；标题栏图标按最近使用排序；Wi-Fi/蓝牙开关状态掉电保持。
* 蓝牙音频：A2DP Source，连接后播放 W25Q128 上的提示音 `/audio/tone.wav`，并可作为音乐播放器的输出。
* 协处理器按需上电：Wi-Fi/蓝牙都关闭时 ESP32-PICO-D4 保持关断（P4 GPIO27 拉低）。
* **A/B 双系统 OTA**：面板和协处理器都用 `ota_0` / `ota_1` + `otadata`，设置页「固件升级」卡片里选 SD 卡
  `/firmware` 下的 `.bin` 即可升级（面板固件 / 协处理器固件各一个入口），新镜像第一次启动自己确认，
  起不来则 bootloader 自动回滚到旧槽，不会变砖；界面同步显示「启动分区」（`ota_0` / `ota_1`）。

## 编译

需要 ESP-IDF **v6.1.1**（`idf_env.ps1` 默认指向 `E:\Espressif\esp-idf-v6.1.1`，可用环境变量
`KNX_PANEL_IDF_PATH` / `KNX_PANEL_IDF_TOOLS_PATH` 覆盖）。

```powershell
# 1) 主控固件
cd ESP32P4
. .\idf_env.ps1
idf.py build

# 2) 内部资源镜像（字库 + 提示音 + 天气动画，需要系统 python 且装有 littlefs 包）
python tools\build_littlefs.py --src resources\fs --output resources\littlefs.bin --size 8M

# 3) 协处理器固件
cd ..\ESP32-PICO-D4\ESP-Hosted
. ..\..\ESP32P4\idf_env.ps1
$env:IDF_COMPONENT_CACHE_PATH='C:\idfcache'   # Windows 260 字符路径限制
idf.py build
idf.py merge-bin
```

### 烧录（ESP32-P4，USB-Serial/JTAG，示例 COM6）

```powershell
python -m esptool --chip esp32p4 -p COM6 -b 460800 --before default-reset --after hard-reset `
  write-flash --flash-mode dio --flash-size 32MB --flash-freq 80m `
  0x2000 build\bootloader\bootloader.bin 0x8000 build\partition_table\partition-table.bin `
  0x10000 build\ota_data_initial.bin 0x20000 build\knx_smart_panel_720.bin `
  0x820000 resources\littlefs.bin
```

分区表是 A/B 双系统（`ota_0` 0x20000/4M、`ota_1` 0x420000/4M、`littlefs` 0x820000/8M）；
之后的日常升级在面板「设置 → 固件升级」里选 SD 卡的 `.bin` 做，见
[ESP32P4/README.md](ESP32P4/README.md) 第 12 节。

协处理器烧录见 [ESP32-PICO-D4/ESP-Hosted/README.md](ESP32-PICO-D4/ESP-Hosted/README.md)（第 4 节）。

### ETS 产品库

```powershell
cd ESP32P4
.\build.ps1        # 校验 XML/Baggages，递增版本号，生成 .knxprod + .h + 设备模型
```

需要 [OpenKNXproducer](https://github.com/OpenKNX/OpenKNXproducer)（`OPENKNXPRODUCER` 环境变量或
`%USERPROFILE%\bin\OpenKNXproducer.exe`）以及 ETS 的 XmlSigning 程序集（用于重签名）。

## 接线要点

| 信号 | ESP32-P4 | 说明 |
| :--- | :---: | :--- |
| 协处理器 SDIO CLK/CMD/D0..D3 | GPIO33 / 30 / 29 / 28 / 32 / 31 | 4 位 SDIO |
| 协处理器 EN | GPIO27 | 低 = 关断，高/脉冲 = 上电唤醒 |
| KNX TPUart TX / RX | GPIO50 / GPIO51 | UART1，19200/38400 8E1 |
| KNX SAVE / 编程按钮 | GPIO52 / GPIO49 | 均低有效 |
| MIPI-DSI 屏 | 见 `board_fl7702ni` | 720×720，PPA 硬件旋转 |
| 触摸 FT6336U | I2C | `board_touch_ft5x06` |
| W25Q128 字库盘 | SPI2 | LittleFS 卷，存 LVGL 字库、提示音与天气动画 |
| 音频 ES8389 | I2C: GPIO19/18，I2S: GPIO17/16/14/15 | MCLK/SCLK/LRCK/DSDIN；TC8002D SHUTDOWN = GPIO20（**低 = 开、高 = 关断**；只在本机发声/触控提示音时打开） |
| SD 卡（SPI3） | MOSI GPIO44、MISO GPIO39、SCLK GPIO43、CS GPIO42 | 即 SD 的 CMD/DAT0/CLK/DAT3；CD = GPIO45（低有效），电源使能 = GPIO46。**不能用 SDMMC**：P4 两个 SDMMC slot 共用一个时钟分频器，slot 1 是协处理器 SDIO |

## 第三方组件

* [OpenKNX/knx](https://github.com/OpenKNX/knx) 与 [OpenKNX/tpuart](https://github.com/OpenKNX/tpuart)
  （`ESP32P4/components/knx_service/third_party/`，**GPLv3**，各自附带 LICENSE）
* [LVGL](https://github.com/lvgl/lvgl)（MIT）、[littlefs](https://github.com/littlefs-project/littlefs)（BSD-3）
* [espressif/esp_hosted](https://github.com/espressif/esp-hosted) 3.1.0（Apache-2.0 / GPL-2.0 双许可）
* [espressif/esp_codec_dev](https://github.com/espressif/esp-adf) 1.6.2（ES8389 驱动，Espressif Modified MIT）
* [espressif/esp_audio_codec](https://github.com/espressif/esp-adf) 2.7.0（MP3 解码，Espressif Modified MIT）
* 字库由 Noto Sans SC Regular 生成（SIL OFL 1.1）
