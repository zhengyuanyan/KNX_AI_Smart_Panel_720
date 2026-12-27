# ESP32-P4 主控固件（KNX AI Smart Panel 720）

720×720 KNX 触摸面板的主控固件：**ESP32-P4**（ESP-IDF v6.1.1，目标 `esp32p4`，32 MB flash +
32 MB PSRAM）跑 LVGL 9 界面和 OpenKNX/knx 协议栈，Wi-Fi 与蓝牙控制器由 **ESP32-PICO-D4**
协处理器通过 4 位 SDIO 以 ESP-Hosted 3.1.0 提供（详见
[../ESP32-PICO-D4/ESP-Hosted/README.md](../ESP32-PICO-D4/ESP-Hosted/README.md)）。

```
┌──────────────────────────── ESP32-P4 ─────────────────────────────┐
│ gui/  ui_core  LVGL 任务 / 显示 / 触摸 / 背光 / 熄屏 / 主题 / 事件队列│
│       ui_nav   页面注册与切换   ui_pages  home / page<n> / channel /│
│       ui_widgets 控件库 + Lottie         settings（下拉设置面板）     │
│ device_model  room→device→field（由 ETS XML 生成）→ knx_service 绑定  │
│ knx_service   OpenKNX/knx 2.4.0 + tpuart 1.1.0（Bau07B0，TP1）      │
│ weather_service  Open-Meteo 天气（首页天气卡片）                     │
│ wifi_hosted   协处理器 EN 电源 + Wi-Fi STA + 协处理器信息             │
│ bt_audio      hosted BT + Bluedroid + A2DP Source + 提示音           │
│ audio_manager 本机 ES8389 / 蓝牙 A2DP 输出路由（环形缓冲 + 重采样）    │
│ mp3_player    SD 卡 MP3 播放（ESP-GMF esp_audio_simple_player）      │
│ haptic        DRV2605 振动反馈（espp/drv2605，I2C 0x5A + EN GPIO12） │
│ panel_log     日志钩子：串口 / PSRAM 环形缓冲 → /sdcard/log          │
│ font_storage  W25Q128 (LittleFS) 字库 + 天气动画；sys_storage 内部资源 │
└──────┬───────────────┬──────────────┬──────────────┬──────────────┘
   MIPI-DSI / I2C   UART1 TPUart   SDIO + EN      SDMMC + I2S + I2C
   FL7702NI+FT6336U NCN5120→KNX   ESP32-PICO-D4  SD 卡 / ES8389+TC8002D
                                  （Wi-Fi/BT）
```

## 1. 硬件与引脚（`sdkconfig.defaults`）

| 模块 | 引脚 / 参数 |
| :--- | :--- |
| 屏 FL7702NI 720×720 MIPI-DSI | 电源 GPIO22（低有效）、复位 GPIO47、背光 PWM GPIO21（高有效，20 kHz）；DSI 750 Mbps/lane，**DPI 46 MHz**（HAL 吸附到 240 MHz 的 5 分频 = 48 MHz，`compensated hfp=150, htotal=1050`，刷新 ≈ **60 Hz**），LVGL 渲染 RGB565、PPA 硬件 180° 旋转写入 PSRAM 里的 RGB888 帧缓冲。**时钟不能随便往上调**：60 MHz 时像素数据率 60 MHz × 24 bit = 1.44 Gbps，而 2 lane × 750 Mbps 只有 1.5 Gbps（占用 96%），且 DPI 从 PSRAM 取帧缓冲的速率也要 93 MB/s，一旦取数来不及（DSI FIFO underrun），IDF 驱动注释里写得很明白「the LCD display may already becomes blue」——屏会整屏发蓝闪一下，而帧缓冲内容始终是对的、`dbg` 采样也看不到异常。60 MHz 时确实会闪；40 MHz（52 Hz）是留足余量的保守值，46/48 MHz 配上 256 KB L2 cache、48 行 draw buffer 后整屏重画快了 1.7 倍（见「渲染性能」），实测不再闪蓝 |
| 触摸 FT6336U | 软件 I2C：SDA GPIO35 / SCL GPIO36，400 kHz；INT GPIO26、RST GPIO23、地址 **0x48**（`CONFIG_BOARD_TOUCH_ADDR`）；轮询 6 ms |
| W25Q128 字库盘（SPI2） | 16 MB SPI NOR（JEDEC 0xEF4018；兼容旧板 8 MB W25Q64），/CS GPIO7、DI GPIO8、CLK GPIO9、DO GPIO10、/WP GPIO11、/HOLD GPIO6，20 MHz，0x0B 快速读 |
| KNX TPUart（NCN5120） | UART1 TX GPIO50 / RX GPIO51（19200 → 38400 8E1）；SAVE 输入 GPIO52（低有效）；编程按钮 GPIO49（低有效）；编程 LED 由界面自绘（`CONFIG_KNX_PROG_LED_GPIO=-1`） |
| 协处理器 SDIO（slot 1） | CLK GPIO33、CMD GPIO30、D0 GPIO29、D1 GPIO28、D2 GPIO32、D3 GPIO31；EN GPIO27（**开漏输出**，低 = 断电/复位，释放靠上拉为高，`cp_en_set()`：`GPIO_MODE_OUTPUT_OD` + 内部上拉，不再推挽拉高去顶模块上的上拉）；**4 位，20 MHz**（`CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4=y` + `CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ=20000`，D1/D2/D3 与 CLK/CMD/D0 一起加强驱动 + 内部上拉）。D1/D2/D3 刚接上那阵子 4 位是这样失败的：transport 初始化正常、协议控制块里 CMD5 一直超时（`sdmmc_init_ocr: send_op_cond (1) returned 0x107`），连 1 位都不稳、改 400 kHz / 推挽 EN / 加长等待都没用——重焊 SDIO 走线后 4 位 20 MHz 一次就枚举成功并稳定（见下面的联调记录）。1 位 4 MHz 仍是退路（`BUS_WIDTH_1` + `4000`）。协处理器用 EN 做真正的上电复位（`CP_POWER_OFF_MS` 拉低 300 ms → 放开 **`CP_BOOT_MS` 1500 ms** 后再探测：EN 线上有 10 kΩ + 1 µF 的 RC，释放要几毫秒，协处理器从 EN 到 SDIO 从机初始化好本身要 ~700 ms，900 ms 时探测会拿到 `sdmmc_io_reset: unexpected return: 0x108`）。**建链失败后协处理器不再断电**（`cp_hold_for_flashing()`）：EN 保持释放、SDIO D0（P4 GPIO29 = 协处理器 GPIO2）被拉低、并打印「按 PICO 板上的 BOOT + 点 RESET 再烧 merged-binary.bin」，这样就能在面板上直接按 BOOT 给协处理器重烧固件（ESP32 进串口下载模式要求复位沿上 GPIO2 为低；把 EN 拉低会把它按在复位里，反而没法烧了），并设 `CONFIG_ESP_HOSTED_HOST_CP_RESET_STRATEGY_ONLY_IF_NECESSARY`：ESP-Hosted 先探测已启动的协处理器，探测失败才用它自己那个 10 ms 的 EN 脉冲再试一次（它会把 EN 重新配成推挽，所以 `esp_hosted_init()` 之后 `cp_en_set(true)` 再改回开漏）。**已查清的问题**：链路断开时协处理器本身是活的（串口日志正常、Wi-Fi 还在），断的是 SDIO 总线——先是一次数据 CRC 错（0x109），之后所有命令超时（0x107），SDMMC slot 1 就此卡死，连 `esp_hosted_deinit()` 都不再返回。所以关掉 `CONFIG_ESP_HOSTED_HOST_TRANSPORT_RESTART_ON_FAILURE`（不再由 ESP-Hosted 自己 `abort()`），并且**不再因为链路失效而重启面板**：`wifi_hosted.c` 收到 `EH_HOST_EVENT_TRANSPORT_FAILURE` 只把状态标成失效（`s_link_dead`）并打一条日志，Wi-Fi/蓝牙停用，界面、KNX、音频继续正常工作（`esp_hosted_deinit()` 在传输死掉后不会返回，所以链路死时 `wifi_stop()`/`cp_power_down()` 也跳过所有会和协处理器说话的调用，避免卡死 UI 任务）；建链失败同理，只打日志让面板继续跑。**最关键的稳定化改动是关掉 Wi-Fi 省电**（`esp_wifi_set_ps(WIFI_PS_NONE)`）：省电模式下协处理器 Wi-Fi 在第一笔数据前后要进出 modem sleep，SDIO 链路每次都是在这个点断的；关掉以后 9 次启动里 8 次链路一直保持，两次 2 分钟长跑都没断。另外 Wi-Fi 发射功率限到 13 dBm（`CONFIG_WIFI_HOSTED_TX_POWER_QDBM=52`）以减小 3.3 V 瞬态压降。**遗留**：SDIO 走线（杜邦/排线）本身是薄弱环节（espressif/esp-hosted 文档也这么写），偶发断链仍可能发生，但只是 Wi-Fi/蓝牙停用、面板不再重启；换短而牢的走线、保证共地、别再让协处理器同时被面板和它的 USB-UART 板供电 |
| SD 卡（SDMMC slot 0，4 位，FAT） | SD CLK = GPIO43、SD CMD = GPIO44、SD DAT0..DAT3 = GPIO39..42（P4 的 SDMMC slot 0 原生引脚，与协处理器的 slot 1 共用同一个 SDMMC 控制器）；CD = GPIO45（低有效）、**VDD 来自芯片内部 LDO_VO4**（`CONFIG_SD_CARD_PWR_LDO=4`、3300 mV：LDO4 给 VDD_IO_5 / 引脚 85 这个 IO 域和卡供电轨，启动时 `esp_ldo_acquire_channel()` 一次并**保持常开**），**卡本身的 VDD 再经 GPIO46 驱动的外接 MOS 管开关**（`CONFIG_SD_CARD_PWR_EN_GPIO=46`、`_PWR_EN_LEVEL=0`：低电平导通）；断电时所有卡信号线拉低、slot 0 从控制器上摘掉（`pins_park()`），避免通过 ESD 二极管反灌把卡置于半供电状态（这是 SD 卡变成电脑读不出来的原因）。**两个 slot 共用控制器的 host 分频器/时钟源**：slot 1 的 4 MHz 是 host_div=2/card_div=10，卡slot 0 也用同一个 host_div=2、只是自己的 card_div 不同 —— **卡跑 8 MHz（host_div=2/card_div=5）**：两段分频只在总分频大于 16 时才会被选中，所以 8 MHz 是「不改动 SDIO slot 时钟」前提下的最高数据时钟（`CONFIG_SD_CARD_MAX_FREQ_KHZ=8000`，再高驱动会退到单段分频、顺手把 slot 1 重新时钟化）。实测 8 KB 顺序读一个 12 MB 的 MP3：3.36 MB/s（4 位 @ 8 MHz 理论 4 MB/s，接近满速），卡照样认得出、读得出（以前 4 MHz 是约一半）；驱动做识别时固定 400 kHz（host_div=10），所以 `card_init()` 在 `sdmmc_card_init()` 之后**无条件**再设一次数据时钟，把共用分频器拉回来（识别失败时也要设，否则协处理器的 slot 会停在慢分频上）。注意不要在第一笔传输之前调用 `sdmmc_host_set_card_clk()`：那会把 slot 状态置成 READY 但 `slot->clk_src` 仍是 0，下一笔传输里 `sd_host_calc_freq()` 直接 `assert` 崩溃（这是之前插卡就“蓝屏重启”的原因）；`CONFIG_SD_CARD_MAX_FREQ_KHZ` 上限 8000，再高驱动会为卡选另一个 host 分频从而改掉 SDIO slot 的时钟 |
| 音频 DAC ES8389 + TC8002D | I2C0：SDA GPIO19 / SCL GPIO18（地址 0x20）；I2S0：MCLK GPIO17、SCLK GPIO16、LRCK GPIO14、DSDIN GPIO15（ASDOUT GPIO13 未用）；功放 SHUTDOWN = GPIO20（**低 = 开、高 = 关断**，`CONFIG_BOARD_ES8389_PA_SHUTDOWN_LEVEL=0`）。ES8389 用内部 PLL（`use_mclk=false`，支持 8/16/44.1/48/96 kHz），16 bit 立体声 |
| 振动 DRV2605（I2C，与音频共用总线） | SDA GPIO19 / SCL GPIO18（和 ES8389 同一条 I2C0，地址 **0x5A**，100 kHz）、EN GPIO12（高 = 使能，`CONFIG_HAPTIC_DRV2605_EN_GPIO`）；`components/haptic` 通过 `board_es8389_i2c_bus()` 把编解码器的总线借过来加一个器件，不再在同样的引脚上新建第二条总线（EN 拉低时器件掉电，寄存器恢复默认，重新使能会重建驱动）。驱动用 esp-cpp 的 `espp/drv2605`；振动强度写 RATEDV 0x16 / CLAMPV 0x17（约 21.59 mV/步，100 % = `CONFIG_HAPTIC_DRIVE_MAX` = 150 ≈ 3.2 V，对应 3.3 V 马达供电），ECM 走开环（CONTROL3 bit5 = 1，幅度跟 OD_CLAMP 走、库 1）、LRA 走闭环（RATEDV 定幅度、库 6） |
| 日志 / 烧录 | USB-Serial/JTAG（USB1，GPIO24/25），115200 8N1 |

## 2. 目录结构

| 路径 | 作用 |
| :--- | :--- |
| `main/app_main.c` | 启动流程（见第 3 节）、`radio_restore_task`（开机恢复 Wi-Fi/蓝牙）、`weather_service_start()`、KNX/设备模型自检、堆统计日志 |
| `gui/ui_core` | LVGL 任务（栈在 PSRAM）、`lv_mem_psram.c`（LVGL 堆放 PSRAM 的自定义分配器）、MIPI-DSI + PPA 刷新（draw buffer 在 PSRAM）、触摸输入、背光、无触控熄屏、深浅主题（`ui_theme`）、跨任务事件队列（`ui_event`）、`firmware_version.h` |
| `gui/ui_nav` | 页面注册表、前进/返回栈、标题栏状态（时间/日期、KNX 在线、Wi-Fi/蓝牙图标；时间来自 KNX 时间对象，未配置时用 SNTP/NTP 系统时间，时区由 ETS「Coordinates location setting」里的 `Time difference from Universal Time (UTC+)` 参数决定（`dm_ui_timezone_minutes()`，XML 默认 27 = UTC+8，`app_main` 里 `apply_timezone()` 换算成 POSIX TZ），`ui_pages.c` 每秒检查一次且只在变化时刷标签） |
| `gui/ui_pages` | `home`（左列天气卡片 + 其下并排的内部温度/内部湿度卡片（两者宽度之和 = 天气卡片宽度，三张卡片总高 = 音乐卡片高度）+ 右侧音乐播放卡片 + 功能入口，主页下拉打开设置面板）、`ui_weather_card.c`（首页天气卡片，Lottie 动画从 W25Q128 读）、`ui_music_card.c`（首页音乐播放卡片：曲目/进度/上一首/播放暂停/下一首/音量/输出切换）、`page<n>`（XML 功能页：单通道或 6 宫格图标）、`channel`（设备控制页）、`settings`（设置面板：外观 / 屏幕 / 触控感知 / 日志 / 网络 / KNX / 固件升级 / 系统信息，每个分组一张卡片）、`ui_ota.c`（「固件升级」卡片的弹窗：选文件 → 确认 → 进度，见第 12 节）、`ui_task_list.c`（设置里点开的任务栈弹窗）、`ui_network.c`（Wi-Fi/蓝牙开关与弹窗）、`ui_ime_keyboard.c` + `ui_ime_pinyin_dict.c`（搜狗风格的软键盘：中文拼音 26 键 + LVGL lv_ime_pinyin 候选条、英文 QWERTY、数字键盘、特殊符号键盘）、`ui_pages_common.c`（卡片/行/开关等排版助手） |
| `gui/ui_widgets` | 自绘控件库：`ui_switch`、`ui_button`、`ui_card`、`ui_device_card`、`ui_slider`、`ui_gauge`、`ui_chart`、`ui_temperature`、`ui_air_quality`、`ui_icon`、`ui_dialog`、`ui_popup`、`ui_navigation`、`ui_status_bar`、`ui_lottie`（ThorVG 矢量动画，固定帧率） |
| `components/weather_service` | 用 ETS 经纬度（`地点经纬度设置`）请求 Open-Meteo：当前天气 + 今日/昨日最高最低温 + 今日紫外线 + PM2.5，15 分钟刷新一次，结果经 `UI_EVENT_WEATHER` 通知界面 |
| `components/device_model` | 由 `KNX_Smart_Panel_720.xml` 生成的房间/设备/字段模型（`device_model_xml.c`）、分组对象绑定与面板级对象（时间/日期/屏幕/接近感应等 `dm_system_*`）、`device_model_ui.c` 把模型映射成控件（含天气卡片用的经纬度 `dm_ui_location()`） |
| `components/knx_service` | KNX 协议栈封装（C API）、EEPROM 仿真、分组对象读写与 DPT 编解码（`knx_dpt.c`）、`third_party/` 内为 OpenKNX/knx V2.4.0 与 OpenKNX/tpuart 1.1.0（GPLv3） |
| `components/knx_app` | 应用侧参数访问：`knxprod.h`（由 `tools/make_knxprod.py` 从 `KNX_Smart_Panel_720.h` 生成）、未编程时使用 XML 默认参数镜像 |
| `components/wifi_hosted` | 协处理器电源管理（EN 开漏输出，`cp_en_set()`）、Wi-Fi STA（扫描/连接/重连/凭据 NVS）、协处理器芯片与固件信息（`wifi_hosted_cp_info`）、SDIO 断链后的恢复（`link_recovery`）、**DNS 策略**（`dns_policy_apply()`：拿到 IP 后把 lwIP 的服务器表设成 `CONFIG_WIFI_HOSTED_DNS_PRIMARY` / `_BACKUP` 两个公共 DNS，并把 DHCP 给的那个放进 lwIP 的后备槽（index 2）——家用路由器的 DNS 转发实测会整段时间不响应，而 lwIP 单服务器只有 4 次重发、约 6.2 s 就判死；把 `CONFIG_WIFI_HOSTED_DNS_PRIMARY` 置空即恢复纯 DHCP 行为），连上时记一行 `link: RSSI … dBm, channel …` |
| `components/bt_audio` | hosted BT 初始化、Bluedroid + A2DP Source + AVRCP、配对设备自动回连、配对名字缓存、提示音（`tone.c` 读 W25Q128 `/audio/tone.wav`，缺失时回退 `melody.c`）、PCM 源钩子（`bt_audio_set_pcm_source()`，音乐播放时由 audio_manager 供数据） |
| `components/board_es8389` | ES8389 DAC + TC8002D 功放驱动（espressif/esp_codec_dev）：I2C0 控制、I2S0 标准 TX（16 bit 立体声）、开关 DAC/功放（SHUTDOWN 低 = 开）、MP3 音量与触控音量**各自独立**、功放使能开关 `board_es8389_set_amp_enabled()`（由设置里的「静音」控制，SHUTDOWN 不再随触摸/播放反复开关；不静音时 DAC 常驻 44.1 kHz 输出静音，功放输入始终是确定电平）、空闲/触控会话 `board_es8389_touch_open/write/close()`（codec 只在第一次使用时配置一次）。音量走**感知曲线** `board_es8389_volume_db()`：0 = 静音，1..100 = -30…0 dB（约 0.3 dB/步，`ES8389_VOLUME_RANGE_DB`），用 `esp_codec_dev_set_vol_curve()` 装进编解码器，蓝牙软件增益用同一条曲线的 `board_es8389_volume_gain()`。**SHUTDOWN 引脚在 `board_es8389_init()` 的最后才配置**：先把输出锁存写成「关断」电平再打开输出驱动，引脚不会出现低电平毛刺（低 = 开功放，复位默认就是低），避免开机时把编解码器上电瞬态放大成破音 |
| `components/touch_sound` | 触控声音：播放 `/audio/touch_click.wav`（W25Q128 上，源文件 `resources/fs/audio/touch_click.wav`，44.1 kHz/16 bit/立体声 100 ms；缺失时回退 35 ms 合成音）；功放由设置里的「静音」开关统一控制（不再随触摸开关）；只有音量存 NVS（`panel/touch_vol`，0 = 不出声，没有独立的开关）。播放任务栈在 **PSRAM**，NVS 写入另起 2 KB 内部 RAM 小任务（写 flash 时 cache 关闭，PSRAM 栈不能碰） |
| `components/haptic` | 振动反馈（DRV2605，`espp/drv2605` 组件）：`haptic_init()` 清 EN、把 0x5A 挂到编解码器的 I2C 总线并探测（STATUS 的 device id 3/7；没有芯片只打日志，面板照常运行）、起内部 RAM 的 2 KB `haptic_nvs` 任务；`haptic_play()` 用内部触发模式播放 WAVESEQ1 里的效果（先读 GO 位 0x0C，上一段还在播就跳过，不叠加）；`haptic_set_enabled()`（振动开关，关 = EN 拉低、驱动销毁）、`haptic_set_intensity()`（振动强度 0–100，立刻改 RATEDV/CLAMPV）、`haptic_set_motor()`（ECM/LRA，换马达会重建 `espp::Drv2605`，因为 espp 把马达类型和校准配置放在 protected）、`haptic_set_effect()`（16 个带中文名的 ROM 波形）。四项存 NVS（`panel/haptic_on`/`haptic_int`/`haptic_eff`/`haptic_motor`），写入由 `haptic_nvs` 任务做（400 ms 防抖）。面板每次按下的瞬间（`ui_core.c` 的 `lvgl_touch_read_cb()`）在触控提示音之后调用 `haptic_play()` |
| `components/sd_card` | SD 卡（**SDMMC slot 0、4 位**，按 IDF 官方 `sd_card` 示例：`SDMMC_HOST_DEFAULT()` + `SDMMC_SLOT_CONFIG_DEFAULT()` + `esp_vfs_fat_sdmmc_mount()`，UTF-8 文件名，挂载点 `/sdcard`）：上电/断电顺序（LDO_VO4 + GPIO46 MOSFET）、信号线拉低、CD 检测；容量与剩余空间用 `esp_vfs_fat_info()`；`sdmmc_host_init()` 是单例（协处理器可能已经建过控制器），卸载时只摘掉 slot 0（`sdmmc_host_deinit_slot(0)`），**不会 deinit 整个控制器**（那会把 slot 1 的 SDIO 链路一起拆掉）；挂载失败 15 s 重试、每次插入最多 3 次（`SD_CARD_MAX_ATTEMPTS`），之后卡槽保持断电直到拔插或点「文件夹」；**`sd_card_format()`** 用官方的 `esp_vfs_fat_sdcard_format()` 重建 FAT（FAT 坏到挂不上时走 `esp_vfs_fat_sdmmc_mount(format_if_mount_failed=true)` 官方路径），不再自己写分区表/FAT |
| `components/audio_manager` | 输出路由（本机 ES8389 / 蓝牙 A2DP）：单声道↔立体声、重采样到 44.1 kHz（蓝牙）、**两条输出都走同一个 PSRAM 64 KB 环形缓冲**（约 370 ms 44.1 kHz 立体声：蓝牙由 A2DP 数据回调 `bt_pcm_pull()` 拉走，本机由 PSRAM 栈的 `audio_feed` 任务（优先级 6）每 2 ms 取一块写 I2S）、音量（本机 = 寄存器，蓝牙 = 软件增益；存 NVS `panel/music_vol`，重启后恢复）、「静音」功放使能（存 NVS `panel/amp_mute`）；两项的 NVS 写入都由内部 RAM 的 `audio_nvs` 任务做（400 ms 合并，滑块拖动只写一次）——界面回调跑在 PSRAM 栈的 LVGL 任务里，直接写 flash 会触发 `esp_task_stack_is_sane_cache_disabled()` 断言重启。**本机输出以前是 MP3 解码任务直接 `board_es8389_write()`**：I2S DMA 只有 6 × 240 帧 = 33 ms，解码/读卡慢一拍就是一次可听的断音（`auto_clear` 补零）；加了环形缓冲后解码提前 370 ms，实测播放时环一直满着（61–65 KB / 64 KB）、feeder 每秒 0 次空轮询 |
| `components/mp3_player` | SD 卡 MP3 播放（含 `CMD_FORMAT`：在播放任务里格式化卡后自动重新挂载并重扫）：扫描 `/sdcard/mp3` 与 `/sdcard`、ID3v2/ID3v1 标题与歌手、时长估算；**解码播放用官方 `espressif/esp_audio_simple_player`（ESP-GMF，ESP-ADF v3 的播放引擎）**：`file:///sdcard/...mp3` URI → 文件 IO → `aud_dec`（MP3）→ 重采样/声道转换到 44.1 kHz 立体声 16 bit → PCM 回调写 `audio_manager`；上一首/下一首/暂停/继续/跳转/音量，状态经 `UI_EVENT_MUSIC` 通知界面；任务与缓冲在 PSRAM |
| `components/panel_log` | 日志输出：`esp_log_set_vprintf()` 钩子把每条日志按两个开关分流——**串口日志**（USB 串口，默认开，量产后可关）、**本地日志**（PSRAM 32 KB 环形缓冲 → `panel_log` 任务每 500 ms 追加写入 `/sdcard/log/panel_N.log`，无 `log` 目录时自动创建，单文件 1 MB 轮转，`panel_1..8.log` 循环复用，最多占 8 MB；无卡时不写、缓冲满了整行丢弃并在文件里记一条丢弃说明）；开关存 NVS `panel/log_sd`、`panel/log_uart` |
| `components/font_storage` | W25Q128 上的 LittleFS 卷（原始 lfs API + `esp_flash`，卷容量按芯片实际容量（16 MB）建立；容量与旧卷不符时自动格式化并重新灌入字库），开机把内部 `/littlefs/fonts`（字库）和 `/littlefs/weather`（天气 Lottie 动画，`.json`）同步到 W25Q128（每个目录各自一份大小 + CRC32 清单），提供按需读字形、`font_storage_open()` 读动画 JSON 与 `font_storage_write_file()` |
| `components/resource_manager` | `font_manager.c`：把 W25Q128 注册成 LVGL 文件驱动 `L:`（按需读取字形），并给每个字体内置字形位图缓存（512 项 LRU，A8 mask 存 PSRAM） |
| `components/system_service` | `sys_storage.c`：挂载内部 `littlefs` 分区到 `/littlefs` |
| `components/ota_service` | 固件升级（见第 12 节）：`ota_service_check_file()` 校验 SD 卡上的 `.bin`（镜像 magic、芯片 id、app 描述符的项目名：面板 `knx_smart_panel_720` / 协处理器 `eh_cp_wifi_bt_audio`，并回读文件内的版本号），`ota_service_start()` 起内部 RAM 栈的 `ota` 任务写固件（面板走 `esp_ota_begin/write/end` + `esp_ota_set_boot_partition`，协处理器走 ESP-Hosted 的 `esp_hosted_cp_ota_begin/write/end/activate` RPC，按最大分片 `EH_HOST_CP_OTA_CHUNK_MAX` 传输），`ota_service_confirm_boot()` 在开机 UI 起来后 `esp_ota_mark_app_valid_cancel_rollback()` |
| `components/board_fl7702ni` / `board_w25q128` | 屏 + 触摸驱动 / 外部 SPI flash 驱动（引脚均来自 Kconfig） |
| `managed_components/esp_claw` | 官方 `espressif/esp-claw` 子集（**第三方依赖，放 managed_components，不进版本库**；`master @ 1402b2f8`，用 `python tools/fetch_esp_claw.py` 恢复，见 `docs/esp_claw/04_vendored_subset.md`）：`agent-framework`（含 `crates/claw-cabi` 的 P4 预编译 `libclaw_cabi.a`）、`components/runtime/{agent_host,claw_lua_runtime}`、`components/foundation/{claw_utils,settings,claw_hw_registry}`。`agent-framework` 的 CMake 用 `zstd` 解压预编译库并 `WHOLE_ARCHIVE` 链接；`claw-sys` 的 ABI guard（Newlib、IDF≥6.1、errno/O_* 取值）不得关闭 |
| `components/claw_adapter` | PDF §5 的 C 接口（`claw_adapter_create/start/stop/destroy/session_create/submit/interrupt/register_callback`）+ 事件队列（`claw_event.c`：16 项 × 512 B 文本，PSRAM；`claw_evt` 任务 6 KB PSRAM 栈；开了 `emit_output_deltas`，`OUTPUT_DELTA` → `CLAW_EVENT_TEXT_DELTA` 流式片段）、会话（`claw_session.c`，Ephemeral）、`claw_adapter.c`（目录 `/littlefs/claw/{agent,data,skills,results,tmp}`、host 限额、start/stop 可重入、`claw_agent_link_api` 排在 init 之后 start 之前、断流后 `claw_recover` 任务重建会话）。**Phase 2** 加了 `claw_llm.{c,h}`（官方 `llm_settings_t` + settings schema，NVS 命名空间 `claw_llm` / 记录 `cfg_llm`，Key 由 `SETTINGS_SECRET` 脱敏）和 `claw_console.{c,h}`（串口中文对话 + `/llm`、`/preset`、`/key`、`/set`、`/auth`、`/new`、`/stop`、`/status`、`/net`、`/netloop`、`/dns`、`/tls`、`/llmets`）和 `claw_llm_ets.{c,h}`（ETS 通用页「AI 大模型设置」→ LLM 配置），见 `docs/esp_claw/05_phase2_agent_chat.md`；**Phase 3** 加了 `claw_adapter_lua_runtime()` / `claw_adapter_system_skills_dir()` / `claw_adapter_skills_catalog()` 给能力组件用，控制台加了 `/knx`、`/knxcall`、`/skills` |
| `components/device_registry` | **Phase 3**（PDF §8）统一设备信息层：`knx_device_info_t`（PDF §8 原样，一条 = 一个组对象：设备名/房间/组对象号/DPT/读写权限）+ `dr_device_t`（设备级：类型 + 可写字段位图）。内容全部来自 `device_model`（ETS 配置，不硬编码设备）；表在 **PSRAM**（48 台设备 + 160 个组对象，内部 RAM 要 23 KB）；`device_registry_resolve()` 做「去空格 + 小写 + 精确/房间+名字/子串」的设备名解析 |
| `components/knx_capability` | **Phase 3**（PDF §7/§13）KNX 工具：`knx_tool_registry.c`（17 个工具的 JSON Schema、白名单、类型/范围校验、权限、1.5 s 重复防护、超时、操作日志，以及 Lua 模块 `knx` 和 Skill 文档的注册）+ `knx_device/light/climate/curtain/scene_tools.c`（全部走 `device_model` → `knx_go_write()`，不碰 KNX 驱动；场景要 `confirm=true`）。工具面按官方做法做成 **Lua 模块 + Skill**（模型在 `lua_exec` 里 `require("knx")`），开机把 `SKILL.md` 写到 `/littlefs/claw/system/skills/knx_control/`，见 `docs/esp_claw/06_phase3_knx_capability.md` |
| `components/voice_capability` | **Phase 4**（PDF §9）语音助手：`voice_settings.c`（ETS「语音设置」+ NVS `claw_voice`，地址/Key 留空时回落到 AI 大模型的地址 + `/audio/...`）、`voice_afe.c`（ESP-SR：模型镜像从 `model` 分区读进 PSRAM 再 `srmodel_load()`、AFE WebRTC NS+VAD+WakeNet10「你好小智」（`DET_MODE_95` + −45 dBFS 能量门）、MultiNet7 中文 12 条**拼音**固定命令 → 离线控制 KNX）、`voice_net.c`（OpenAI 兼容 ASR/TTS 客户端）、`voice_capability.c`（一次语音轮次的状态机、worker 任务、TTS 重采样播放、Agent 回复→播报）。音频外设仍由 `audio_manager` 独占：语音 16 kHz 监听期间，MP3 或触摸音要播时语音先让出 codec、播完自动交回（`audio_manager_codec_busy()` 带「已预约」标志，避免语音在音乐打开前抢回 codec）。见 `docs/esp_claw/07_phase4_voice.md` |
| `KNX_Smart_Panel_720.xml` `.h` `.knxprod` | ETS 产品数据库（OpenKNXproducer 输入 / 生成物） |
| `Baggages/`、`build.ps1`、`pack_baggages.ps1` | ETS 图标/预览图资源，以及 XML → `.knxprod`/`.h`/设备模型的构建脚本 |
| `resources/` | `fs/`（字库 + 提示音 + `weather/*.json` 天气动画，见 `resources/fs/README.txt`）与生成的 `littlefs.bin` |
| `tools/` | `build_littlefs.py`（资源镜像）、`gen_device_model.py`（XML → 设备模型）、`make_knxprod.py`（.h → knxprod.h）、`gen_fonts.ps1`（从 Noto Sans SC 生成 LVGL 字库） |
| `gui/ui_pages/ui_clock_font.c` | 屏保数字时钟的 160 px 数字字体（只含 0–9 与冒号，压缩 4 bpp，编进固件而不是放 W25Q128；用 `lv_font_conv` 从 Noto Sans SC 生成，命令写在文件头注释里） |
| `partitions.csv` | nvs 0x9000/24K、phy_init 0xf000/4K、otadata 0x10000/8K、**ota_0 0x20000/7.75M、ota_1 0x810000/7.75M**（两个 OTA 槽都 **在 16 MB 以下**）、**littlefs 0x1000000/8M**（整块在 16 MB 以上，不跨 16 MB 边界）、model 0x1820000/4M（ESP-SR 模型）。应用镜像靠 24-bit flash mmap 窗口做 XIP，所以 app 分区必须在 16 MB 以下；两个槽各剩 ~1.4 MB（17 %），和原来 2 × 8 MB 的余量相同。旧布局（littlefs 0x820000、ota_1 0x1020000）的设备要整片烧一次（含分区表、`ota_data_initial.bin`、`0x1000000` 的 littlefs 和 `0x1820000` 的 srmodels） |

## 3. 启动流程（`app_main`）

1. `boot_stack_region_reserve()`（先占住 bootloader 留下的 18 KB 栈区，见第 7 节 XIP 说明）→ `nvs_flash_init()` → `panel_log_init()`（装 `esp_log_set_vprintf` 钩子：串口日志开、本地日志关，见第 10 节）→ 打印 PSRAM 容量
2. `sys_storage_init()` 挂载内部 littlefs（`/littlefs`）→ `font_storage_init()` 同步/校验 W25Q128 字库
3. `board_fl7702ni_init()`（MIPI-DSI + 背光）→ `board_touch_init()`（FT6336U）
4. `knx_service_init()`（建 EEPROM 镜像、加载 `/littlefs/knx_eeprom.bin`）→ `device_model_load_xml()`
   → `device_registry_init()`（Phase 3：把 ETS 配置整理成 Agent 用的设备注册表，表放 PSRAM）
5. `ui_core_init()` → `ui_nav_init()` → `ui_pages_init()` → `ui_nav_goto("home")`
6. `knx_service_start()` 创建 `knx_stack` 任务（PSRAM 栈），并跑 `knx_selftest_task`（KNX / 设备模型自检）
7. `wifi_hosted_init()` 只把协处理器 EN 拉低（断电）；`radio_restore_task` 2 s 后按 NVS 里保存的开关状态启动 Wi-Fi / 蓝牙
8. `weather_service_start()` 起 `weather` 任务（PSRAM 栈）：等 Wi-Fi 连上 → SNTP 对时 → 请求 Open-Meteo（见第 6 节）
9. `audio_manager_init()`（读 NVS 的静音 / 音乐音量 → ES8389 + PSRAM 缓冲，起内部 RAM 的 `audio_nvs` 任务）→ `touch_sound_init()`（读 NVS 开关/音量，起 `touch_sound` 任务）
   → `haptic_init()`（读 NVS 的振动开关/强度/效果/电机，把 DRV2605 挂到编解码器的 I2C 总线并配置，起内部 RAM 的 2 KB `haptic_nvs` 任务）
   → `mp3_player_start()`（挂 SD 卡探测、起 `mp3_player` 任务，PSRAM 栈）
10. 等首帧渲染后打开背光（80%）→ `claw_adapter_create()`（建目录、Lua 运行时、hw registry、读 NVS 里的 LLM 配置）
    → `claw_adapter_register_callback()` → `claw_adapter_llm_apply_ets()`（把 ETS「通用」页的
    `AI model setting` 参数落到 LLM 配置并写 NVS；设备没被 ETS 编程时跳过）→ `claw_adapter_llm_ets_selftest()`
    （用假的 ETS 参数镜像校一遍映射，不写 NVS）→ `knx_capability_init()` + `knx_capability_register_lua()`
    （注册 Lua 模块 `knx`、写 `knx_control` Skill，必须赶在 agent 启动前）+ `knx_capability_selftest()`
    → `claw_console_start()`（串口中文对话控制台，打印
    `[claw] 串口对话已就绪`）→ `claw_selftest` 任务（start → 建会话 → 未配置 LLM 时 submit 探测、配置了就跳过
    → 销毁重建会话 → stop → 再 start，成功打 `claw selftest PASSED`；失败只打警告，KNX/UI/音频不受影响）
    → `ota_service_confirm_boot()`（确认 A/B 升级后的新镜像，普通启动是空操作，见第 12 节），
    打印 `Phase 3 boot complete, fw=..., heap: internal ... / PSRAM ...`

## 4. 界面

* 页面由 `KNX_Smart_Panel_720.xml` 决定：`home`（天气卡片 + 首页环境项 + 4 个功能入口）、`page1..n`
  （每个 XML 功能页一个，单通道或 Icon 宫格）、`channel`（从功能页 `ui_nav_push` 进入的设备控制页）。
* 首页第一行（`build_media_row()`）：左列 = 天气卡片 + 其下并排的首页环境项卡片（内部温度 / 内部湿度），右列 = 音乐播放卡片；两张环境卡片宽度之和等于天气卡片宽度，左列三张卡片的高度之和等于音乐卡片高度（`lv_obj_update_layout()` 后按音乐卡片高度调整天气卡片，天气卡片内容高度为下限），
  因为左列不能再高，天气卡片去掉了「比昨天高/低 x°」一行并压缩了内边距（`WC_GAP`/`WC_TILE_PAD` 8 px），去掉了「环境」小标题。
* 首页天气卡片（`gui/ui_pages/ui_weather_card.c`，位于内部温度/内部湿度卡片之上）：
  Lottie 动画在被设置面板/模态弹窗遮挡时暂停渲染（见 `ui_lottie.c` 的 `canvas_covered()`），露出后自动继续。
  * 左上定位图标 + ETS「地点经纬度设置」（`Latitude_longitude_setting_location`，默认 `Beijing, China`；
    文本不是中文时 `weather_service` 用 BigDataCloud 反向地理编码取中文地名，实测显示 `北京市西城区`），
    大号当前温度（`th->font.number`），一行说明（`今天天气阴`），
    右上角是当前天气的 **Lottie 矢量动画**（`gui/ui_widgets/ui_lottie.c` + LVGL 自带 ThorVG，
    动画文件在 W25Q128 的 `/weather/weather_{sunny,partly_cloudy,cloudy,rainy,snowy,thunderstorm,foggy,windy}.json`）；
  * 第二行两个子卡：紫外线（`弱/中等/强/很强`）、微尘 PM2.5（`优/良/轻度/重度`），文字与卡片底色按等级着色；
  * 第三行三个子卡：体感温度、湿度、风向风速（风向中文 `北风 … 西北风`，`m/s`）；
  * 数据来自 `weather_service`（`UI_EVENT_WEATHER` 触发刷新）；没有数据时显示占位文本
    （`暂无天气数据` / `等待 Wi-Fi 联网后自动更新`），数据一到自动切到真实数值与对应动画；
  * 动画由自己的定时器按 **12 fps** 渲染（`lv_lottie` 自带的 `lv_anim` 会在每个 LVGL 动画 tick
    ——8 ms 刷新周期下最多 125 次/秒——重画，太占 CPU 并拖慢滑动），不可见时不渲染；
    离开首页时卡片连同动画对象、帧缓冲、JSON 缓冲一起释放。
* 首页音乐播放卡片（`gui/ui_pages/ui_music_card.c`）：
  * 顶部一行两个按钮：左「⏏ 弹出SD卡」（未挂载时置灰）= `mp3_player_eject()` 停止播放 + 卸载文件系统 +
    **断开 SD 卡电源**（`sd_card_unmount()` 断电）；右「📁 文件夹」= 打开 SD 卡文件夹浏览器
    （`gui/ui_pages/ui_music_files.c`，弹在 `lv_layer_top()` 上）：列出当前目录的子文件夹与 `*.mp3`
    （文件夹在前、按名称排序），点子文件夹进入、点「上一级」返回、点 mp3 文件就把该文件夹的 mp3 设为播放列表
    并从该曲播放（`mp3_player_play_path()` → 播放器任务 `open_dir()`）；
  * SD 卡**只在卡插入时上电挂载**：CD（GPIO45）检测到卡 → `sd_card_mount()` 上电 + 挂载；弹出后保持断电，
    直到把卡拔出再插入（CD 由低变高再变低）或点「文件夹」重新挂载（`mp3_player_refresh()`）；
  * 标题（ID3 `TIT2`，无标签时用文件名）、歌手（`TPE1`，无则 `未知艺术家`）；
  * 播放进度条（**无旋钮**：滑块 `LV_PART_KNOB` 尺寸 0 + 全透明，只剩 10 px 轨道与主色进度；
    值 = 秒，拖动松手 `mp3_player_seek()`），下面左右两端是已播/总时长 `m:ss`；
  * 一行三个按钮：上一首 / 圆形播放暂停（主色圆形 + 白三角，`LV_SYMBOL_PLAY/PAUSE`）/ 下一首；
  * 音量一行：喇叭图标 + 音量滑块（0–100，带旋钮，`mp3_player_set_volume()`；存 NVS `panel/music_vol`，重启后滑块和输出都回到上次的音量）——**音量走感知曲线**，不是线性幅度：`board_es8389_volume_db(percent)` 给出 `-30 dB … 0 dB`（`ES8389_VOLUME_RANGE_DB = 30`，约 0.3 dB/步，0 = 静音），
    由 `esp_codec_dev_set_vol_curve()` 装进编解码器（默认曲线是 `-50…0 dB`，滑块下半段几乎听不见），
    蓝牙 A2DP 的软件增益用同一个 `board_es8389_volume_gain(percent)`（`audio_manager.c` 的 `bt_pcm_pull()`），
    触控提示音的音量也走 `board_es8389_volume_db()`，三处手感一致；
    **与触控音量互不影响**（MP3 音量走 `audio_manager_set_volume()` → ES8389 寄存器 / 蓝牙软件增益，
    触控提示音走 `board_es8389_touch_*()` 用自己的 `touch_vol` 值，MP3 播放占用 DAC 时触控声音自动跳过）；
  * 底部一枚可点的输出条：`输出：本机扬声器（点击切换）` ↔ `输出：蓝牙音箱（点击切换）`
    （`audio_manager_set_output()`；没有连上蓝牙音箱时提示并保持本机输出）；
  * 进度每 500 ms 轮询刷新（拖动中不覆盖手指位置），曲目/状态变化由 `UI_EVENT_MUSIC` 立刻刷新；
  * 操作行三个按钮：`⏏ 弹出` / `📁 文件夹` / `格式化`（格式化要二次确认；卡槽里没卡或正在格式化时按钮置灰；期间标题显示
    `正在格式化 SD 卡…`，结束后显示 `SD 卡格式化完成` / `SD 卡格式化失败` 约 4 s）。
  * 无卡时只显示一行状态 `未检测到 SD 卡`；点过「弹出」显示 `SD 卡已弹出`；卡在槽里但挂载失败（FAT 损坏 / exFAT）显示
    `SD 卡无法读取（可点格式化）`（不再显示第二行提示）。
    卡片也不再被拉伸到天气卡片的高度：`build_media_row()` 里两张卡片各按内容高度排布，音乐卡片更紧凑。
* 主题切换（`ui_nav` 的 `theme_changed_cb` → `rebuild_all()`）会重建当前页面，两张卡片随之按新配色重建。
* 底部导航栏（`ui_navigation`，最多 8 项 = 首页 + 7 个功能页）只列出 XML 功能页里
  `Show_in_bottom_menu`（ETS「是否在屏幕下菜单栏显示」）为使能的页面。
  * 不使能的页面不占菜单栏位置：由功能页图标（81..95）或首页「快捷功能」等链接打开时走
    `ui_nav_open_link()` → `ui_nav_push()` 入栈，页面顶部出现「返回上一页」按钮（标题栏同时显示返回箭头），
    底部导航栏隐藏、内容区占满整屏，因此页面数量不再受菜单栏 8 项限制（最多 15 个功能页）。
  * 使能的页面由链接打开时仍作为根页面切换（`ui_nav_goto()`，清空返回栈，菜单栏高亮对应项）。
  * 启动日志 `ui_pages: registered pages from ... (x in the bottom bar, y as sub-page)` 可核对结果。
* 设置面板（`ui_settings_sheet.c`）：主页向下拉动或点击顶部把手呼出，向上滑或点「收起」关闭；
  分「外观 / 屏幕 / 触控感知 / 日志 / 网络 / KNX / 系统信息」，每个分组一张卡片。
  * 外观：深色/浅色主题（默认深色，存 NVS `panel/theme`，重启后保持上次的选择；开机在
    `ui_theme_init()` 里先读出来再套配色，界面从第一帧就是上次的主题）；浅色主题背光按 55% 驱动。
  * 屏幕：亮度滑块（默认 80%）、无触控熄屏时间（默认 60 s，最大 3600 s，存 NVS `panel/scr_off`）、
    **灭屏/亮屏**开关（KNX 对象 `Screen_on_off`，存 NVS `panel/scr_on`，1 = 亮屏 / 0 = 灭屏，重启后保持上次的选择）、
    整机屏锁开关、接近感应开关（后三项是 ETS 参数）。
    **亮屏**=一直亮着、不看无触控熄屏时间（熄灭中的屏幕会立刻点亮），**灭屏**=交给无触控熄屏时间管
    （超时后熄灭，触摸再点亮）；写这个对象走 `dm_system_write()`，`ui_pages.c` 的 `system_event_handler()`
    收到 `UI_EVENT_SYSTEM_VALUE` 后调 `ui_core_screen_always_on_set()`，开关本身不做别的事，所以 ETS 总线
    写 1/0 和面板上的开关效果一样。开机的顺序：`ui_core_init()` 先从 NVS 恢复上次的模式（`screen_mode_load()`，
    日志 `screen mode from NVS: 亮屏/灭屏`），`ui_pages_init()` 再套用 KNX 对象的值（总线在开机时给过值就以总线为准）；
    两个值都通过内部 RAM 的 `ui_nvs` 任务写 NVS（界面回调跑在 PSRAM 栈上，不能直接写 flash，改动后防抖约 2 s 再落盘）。
  * 屏保（同一张「屏幕」卡片，`ui_screensaver.c`）：**屏保**开关（存 NVS `panel/scr_sv`，重启后保持）+ **时钟主题**
    （点开列表弹窗三选一，存 NVS `panel/clk_thm`：深色指针 / 白色指针 / 数字时钟）。语义：
    - **屏保打开 → 灭屏/亮屏 自动变成亮屏**（并写一次 KNX 对象 `Screen_on_off` = 1，ETS 与面板一致），
      屏幕不再被无触控熄屏关掉；反过来把「灭屏/亮屏」切到灭屏（含总线写 0）会把屏保一起关掉（时钟需要亮屏）。
    - **进入屏保的时间就是「无触控熄屏」的时间**（`ui_core_screen_timeout()`；设 0 = 常亮时永不进屏保）。
      计时用 `lv_display_get_inactive_time()`，每 200 ms 查一次；有弹窗（升级、Wi-Fi、任务列表、键盘…）盖在
      `lv_layer_top()` 上时不进屏保，避免时钟压住正在用的对话框。
    - **屏保状态下触碰屏幕 → 关闭时钟、收起设置面板、返回首页**（`ui_nav_goto("home")`），日志
      `screensaver touched -> home`。
    - 三个时钟（`build_dark_dial()` / `build_white_dial()` / `build_digital()`，全部画在 `lv_layer_top()` 的整屏
      对象上，固定深色配色，不随界面主题变），都只占屏幕中间（深色盘直径 350、白色盘 410、数字时钟约
      370 px 宽），四周留白：
      * **深色指针**（CHRONO 表盘，全部是普通 LVGL 对象，不用自绘回调）：纯黑表盘（0x0d0d0d）+ 2 px 细边
        （0x2a2a2a）、12 根 3×11 px 时标（0x8c8c8c）+ 48 根 1×6 px 细刻度（0x555555）、4 个数字 12/3/6/9
        （Montserrat 10，0x555555，半径 141 px）、表盘上方「CHRONO」（Montserrat 12）/「TIMEPIECE」
        （Montserrat 8）、下方「FIELD CERTIFIED」（Montserrat 8）与秒数「07s」（Montserrat 10）；左右两个
        d=107 px 的副表盘（填充 0x111111 + 2 px 细环，圆心 (∓67, +32)）里是 24 小时制的「19 HRS」/「17 MIN」
        （Montserrat 32 白色数字 + 10 号小字）；指针：时针 5 px 宽 0.49R（0xe8e8e8）、分针 3 px 宽 0.66R
        （0xd0d0d0）、秒针 1 px 发丝线 0.84R + 轴心处一小段 4 px 粗根；轴心是 0x0d0d0d 小圆外套 3 px 亮环。
        实现：表盘/副表盘/轴心用 `disc()`（`lv_obj` + `LV_RADIUS_CIRCLE`），60 根刻度用 `mark()`（`lv_line`，
        共用静态点池 `s_tick_pts`），三根指针用 `hand_part()` / `hand_draw()`（`lv_line`，和白色表盘同一套），
        文字用 `dark_label()`（`lv_label` + `lv_obj_align(LV_ALIGN_CENTER, dx, dy)`）。`dark_update()` 每秒
        只动指针的线对象和变化的读数标签，LVGL 自己只重绘这些对象覆盖的小块区域。
        所有尺寸/配色是把样图的 530 px 表盘按 350/530 等比缩小（字号取整数档：8 / 10 / 12 / 32）。
      * **白色指针**：白色表盘、1–12 数字（`th->font.number`）、60 根刻度、圆头黑色时/分针 + 红色秒针，表盘上方
        一个「上午 / 下午」胶囊（当前半天高亮）。
      * **数字时钟**：编进固件的 160 px 数字字体（`ui_clock_font.c`，只有 0–9 和冒号）+ 秒 + 中文日期
        （`星期六, 2026年12月26日`）。
    - 时间源与状态栏一致：SNTP 系统时间有效（≥ 2023-11-14）时用系统时间（有秒、有完整日期和星期），
      否则退回 KNX 的日期/时间对象（星期用 Sakamoto 公式从年月日算）。
  * 触控感知（独立卡片 `build_touch()`）：**静音（关闭功放）**开关（`audio_manager_set_muted()`，控制 TC8002D 的
    SHUTDOWN 使能，存 NVS `panel/amp_mute`；打开后本机喇叭全部静音，播放照常继续；NVS 写入由内部 RAM 的
    `audio_nvs` 任务异步做，界面任务（PSRAM 栈）里不会碰 flash）+ **触控音量**滑块（默认 60%，存 NVS
    `panel/touch_vol`，0 = 不出声；拖滑块时会试听当前音量）。触控声音不再单独设开关（原来那个「触控声音」开关已去掉，
    音量 0 即静音，功放使能由「静音」统一管）。
    同一张卡片里还有 DRV2605 的振动：**振动**开关（`haptic_set_enabled()`，关 = EN 拉低、芯片掉电，存 NVS
    `panel/haptic_on`）、**振动强度**滑块（0–100 %，默认 60，拖动时每步立刻改 RATEDV/CLAMPV 并试振，存
    `panel/haptic_int`）、**振动效果**（点开列表弹窗，16 个 ROM 波形带中文名：强烈点击 / 清脆点击 / 柔和碰撞 /
    双击 / 三击 / 柔和蜂鸣 / 强烈蜂鸣 / 短提醒 / 长提醒 / 尖锐轻点 / 蜂鸣 / 强脉冲 / 过渡点击 / 过渡低鸣 / 长蜂鸣 /
    平滑轻鸣，当前项高亮，点选即试振、弹窗不关可以连着对比，存 `panel/haptic_eff`）、**振动电机**（弹窗二选一：
    偏心转子（ECM）/ 线性马达（LRA），换马达会重建 DRV2605 并试振，存 `panel/haptic_motor`）。四项的 NVS 写入都由
    内部 RAM 的 `haptic_nvs` 任务异步做（400 ms 防抖）。
  * 日志（独立卡片 `build_log()`）：**本地日志**开关（`panel_log_set_local()`，日志写到 SD 卡 `/sdcard/log`，
    默认关，存 NVS `panel/log_sd`）、**串口日志**开关（`panel_log_set_uart()`，USB 串口输出，默认开，量产后可关掉，
    存 NVS `panel/log_uart`）。
  * 网络：Wi-Fi / 蓝牙开关、AP 列表 + 密码软键盘、蓝牙「已配对设备 / 附近设备」列表（可取消配对）。
  * Wi-Fi 密码软键盘（`gui/ui_pages/ui_ime_keyboard.c`，搜狗风格四套键盘，底行 `符` / `123` / `中·英` 切换）：
    * **中文拼音 26 键** = LVGL 9.6 的 `lv_ime_pinyin`（26 键模式 + `ui_ime_pinyin_dict.c` 的简体词库，
      396 个音节、常用字在前）：打字母 → 键盘上方候选条列出候选字（`<` `>` 翻页）→ 点候选上屏；
      不在中文模式时 IME 不参与，字母直接输入；
    * **英文 QWERTY**（shift 键 = LVGL 的 `LV_SYMBOL_UP` 图标，切大写/回小写；中文模式下按它直接跳到大写英文），
      密码对话框默认英文；
    * **数字键盘**（1–9、0、`.`、`@`）与**特殊符号键盘**（三行 ASCII 标点：`!@#$%^&*()`、
      `-_=+[]{}\|`、`~<>/?:;"'`）；
    * 布局与全部按键处理都在 `ui_ime_keyboard.c`（`lv_keyboard` 自带的按键处理被替换掉），
      弹窗关闭时（`LV_EVENT_DELETE`）键盘状态复位。
  * KNX：总线状态、物理地址、编程模式按钮（按钮中央 LED 反馈，绿色 = 编程模式，同步硬件按钮 GPIO49）。
  * 系统信息：固件、固件版本、芯片、协处理器（`ESP32-PICO-D4 · ESP32`）、协处理器固件（`ESP-Hosted 3.1.0`）、运行时间、内部 RAM、PSRAM、**任务栈**（行内摘要 `N 个任务 · 内部 x KB · 点此查看 ›`，点开是全屏弹窗 `ui_task_list.c`）、字库存储、KNX 总线、复位原因、显示、LVGL 版本。
  * 任务栈弹窗（`gui/ui_pages/ui_task_list.c`）：`lv_layer_top()` 模态，顶部两个页签 **内部 RAM (n)** / **PSRAM (n)**
    （`pg_pill`，点一下切换，两个滚动列表各自独立、只显示当前页签那个），分别列出栈在内部 RAM 和栈在 PSRAM 的任务，
    每个页签内按栈大小从大到小排列（当前共 35 个：内部 RAM 28 个、PSRAM 7 个；**升级面板固件的那 20 秒里是 37 个**，
    多出 `ota`（12 KB PSRAM）和 `ota_flash`（4 KB 内部 RAM），在升级进度弹窗点「关闭」后升级仍在继续，
    这时打开 设置 → 系统信息 → 任务栈 就能看到这两行），
    行首带该页签内的排列序号（1…N，栈大小相同时按任务名排序，保证顺序固定）；
    每行左侧任务名 + 明细 `栈 x KB PSRAM/内部 RAM · 已用 x KB · 峰值余量 x KB · 优先级 n · Core x`，
    右侧 `状态 CPU%`。行只在打开弹窗时创建一次，每秒刷新的刷新只重写变化的文本（文本不变就不动标签），
    页签标题里的数量（`内部 RAM (28)` / `PSRAM (7)`）随刷新更新；
    一次最多读 `TL_MAX_TASKS = 72` 个任务（每组最多 `TL_MAX_ROWS = 72` 行，名字→栈大小缓存 96 项），
    真不够用时摘要会写 `n / 总数 个任务（列表已满）` 并打一条 `ui_task_list` 警告日志，不会静默丢任务；
    ESP-GMF 的管线线程名字是 `TSK_<句柄>`（`esp_gmf_task.c`），在列表里显示成 **GMF 音频管线**；
    任务快照本身做了节流：`uxTaskGetSystemState()` 会为每个任务逐字节扫描栈来算水位（含 PSRAM 里的栈），
    实测一次约 2 ms，所以最多 3 秒取一次样（打开弹窗时强制取一次），栈大小另按任务名缓存
    （`heap_caps_get_containing_block_size()` 要走完整条 TLSF 块链，一秒 31 次也是 2~3 ms 的 PSRAM 突发）；
    **不重建行、不重新排序**：新出现的任务追加到末尾（序号接续），退出的任务保留原行并显示「已退出」，
    因此列表不会跳动、也不会因为整表重建而闪烁。
    数据来源：`uxTaskGetSystemState()`（`CONFIG_FREERTOS_USE_TRACE_FACILITY`）、
    `ulRunTimeCounter`（`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` + `..._USING_ESP_TIMER`，U64 计数）算 CPU 占用，
    `xCoreID`（`CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID`）显示核（`tskNO_AFFINITY` 显示「任意」），
    栈大小取 `heap_caps_get_containing_block_size(pxStackBase)`（任务栈本身就是一块堆块），
    峰值余量取 `usStackHighWaterMark`（字节），`esp_ptr_external_ram(pxStackBase)` 判断 PSRAM / 内部 RAM。
* 滑块（`ui_slider.c` + `ui_theme.c` 的 `slider_*` 样式，几何常数在 `ui_theme.h`）：
  10 px 圆角轨道（已填充部分为主色）、直径 40 px 的白色圆形旋钮（上下渐变 + 细边框 + 下方柔和投影，
  立体感），滑块宽度 = 卡片内容宽度（`LV_PCT(100)`，卡片尺寸变化时自动跟随）。
  轨道两端各内缩 `UI_SLIDER_TRACK_PAD`（`transform_width`），旋钮中心只在这段范围内移动，
  因此拉到最小/最大值时旋钮仍是完整圆形（旧实现旋钮会超出滑块边界被父容器裁成半圆）；
  `ui_slider` 根部再预留旋钮半径 + 投影的高度，旋钮与投影都落在卡片内、不会压到上面的标签行。
* 跨任务通信统一走 `ui_event_post()` → UI 任务内 `ui_event_dispatch()`，事件类型见 `ui_core/include/ui_event.h`
  （`UI_EVENT_KNX_STATUS`、`UI_EVENT_WIFI_STATUS`、`UI_EVENT_BT_STATUS`、`UI_EVENT_WEATHER`、`UI_EVENT_DEVICE_VALUE` …）。

## 5. KNX

* 栈：OpenKNX/knx V2.4.0（`Bau07B0`，TP1）+ OpenKNX/tpuart 1.1.0，掩码版本 0x07B0（`MV-07B0`），应用号 44292（`M-00FA_A-AD04-07-0000`，`ApplicationVersion` 7，`ReplacesVersions="1 2 3 4 5 6"`）。
* EEPROM 仿真：`CONFIG_KNX_EEPROM_PATH="/littlefs/knx_eeprom.bin"`，32 KB，镜像常驻 PSRAM；
  读写由内部 RAM 栈的临时任务 `knx_flash` 按 4 KB 分块执行（原因见第 7 节）。
* 编程模式：界面按钮或 GPIO49 按钮翻转 `progMode`；LED 由界面自绘。`SAVE`（GPIO52）拉低时
  `writeMemory()` 保存配置内存，抬高后恢复 TPUart。
* 参数访问：`knx_param_read()` / `knx_param_data()` 读 ETS 参数段；未编程时使用 `knx_app` 的 XML 默认参数镜像。
* ETS 产品库：修改 `KNX_Smart_Panel_720.xml`（及 `Baggages/`）后运行 `.\build.ps1`，自动递增
  `ApplicationVersion`、更新 `ReplacesVersions`、重签名并重新生成 `.knxprod` / `.h` / 设备模型。
* ETS「通用」页的 **AI 大模型设置**（`AI model setting`）：`LLM_service_provider`（在 13408，
  0 DeepSeek、1 通义千问 DashScope、2 月之暗面 Kimi、3 智谱 GLM、4 硅基流动、5 百度文心千帆、
  6 讯飞星火、7 腾讯混元、8 自定义）、`LLM_api_key`（13416，128 B）、`LLM_model_name`（13544，64 B）、
  `LLM_base_url`（13608，128 B）。四个参数在参数段尾部空区，**不移动任何已有参数地址**。开机由
  `claw_adapter_llm_apply_ets()` 落到 `claw_llm` 的 NVS 配置并 link 到 agent（空 Key 不覆盖已存的 Key），
  串口 `/llmets` 可查看 ETS 下发的值，详见 `docs/esp_claw/05_phase2_agent_chat.md` §3.2。

## 6. Wi-Fi / 蓝牙（ESP32-PICO-D4 协处理器）

* 协处理器默认断电（EN GPIO27 低，开漏输出）。打开 Wi-Fi 或蓝牙开关时 `wifi_hosted_cp_acquire()` 释放 EN
  （开漏 + 上拉 = 高）并 `esp_hosted_init()/connect_to_slave()`；两个开关都关闭后释放并断电。
* 建链失败（协处理器不应答）时**不**再把它断电：EN 保持释放、SDIO D0（P4 GPIO29 = 协处理器 GPIO2）拉低，
  日志提示「按 PICO 板 BOOT + 点 RESET 后烧 merged-binary.bin」。这是为了能在面板上直接重烧协处理器固件
  （ESP32 串口下载模式要求复位沿上 GPIO2 为低；EN 拉低会让芯片一直处于复位，COM 口上根本连不上）。
  烧写命令见 `ESP32-PICO-D4/ESP-Hosted/README.md`（必须人工按 BOOT 或断电重上，`idf.py flash` 的自动复位
  在这块板子的 USB-UART 上不生效）。
* Wi-Fi：`esp_wifi` / `esp_netif`（经 `esp_wifi_remote` 走 SDIO），扫描列表 `wifi_hosted_ap()`，
  连接失败按 `CONFIG_WIFI_HOSTED_MAX_RETRY` 重试后暂停。
* 联调（4 位 SDIO 20 MHz，P4 COM6 / PICO COM15）：`eh_sdio: transport[host]: SDIO 4-bit 20000 kHz ...`
  → `wifi_hosted: co-processor link up` → `co-processor: ESP32 (chip id 0x0000), ESP-Hosted 3.1.0`
  → `SDIO SW_AGGR negotiated (e2h=3584B h2e=3584B)` → `connected to "<ssid>", got IP ...`。
  连续 4 次复位都一次建链、拿到 IP；160 s 长跑无 SDIO 错误（`0x107/0x109`、`TRANSPORT_FAILURE` 均为 0），
  Open-Meteo 天气两次 HTTPS 更新成功（第 2 次在 147 s，跨过了一次网络抖动）。
* 天气（`components/weather_service`）：Wi-Fi 连上后用 `esp_netif_sntp` 对时（`ntp.aliyun.com`，HTTPS
  证书校验需要正确时间；**同一份系统时间也用于标题栏时钟**，`app_main` 里 `apply_timezone()` 按 ETS 时区参数设置 TZ，
  KNX 时间对象有值时优先用 KNX 时间），
  再请求两个无需 API key 的接口（HTTPS + `esp_crt_bundle_attach`，`esp_http_client`）：
  * `api.open-meteo.com/v1/forecast` — `current` 温度/体感/湿度/天气码/风向风速/昼夜 + `daily` 今日与昨日
    最高/最低温、今日紫外线（`past_days=1&forecast_days=1`）；
  * `air-quality-api.open-meteo.com/v1/air-quality` — 当前 PM2.5（失败不影响卡片其它字段）。
  经纬度取自 ETS 参数 `Latitude_in_degrees_0_90 / Latitude_in_minutes_0_59 / Longitude_in_degrees_0_180 /
  Longitude_in_minutes_0_59` 与南北/东西半球位（默认 `39°56' N 116°20' E`，未编程时用 `dm_xml_param_defaults`
  里的 XML 默认值）。WMO 天气码映射到 8 种动画与中文描述；15 分钟刷新一次，失败 60 s 重试，
  首页显示/切换回来时若数据超过 60 s 也立即刷新。响应是扁平 JSON，用一个只取所需数字/数组的小扫描器解析，
  不引入 JSON 依赖。请求在 `weather` 任务里跑（PSRAM 栈 8 KB），结果经 `UI_EVENT_WEATHER` 送到界面任务。
* 位置中文名：ETS 的「地点」文本不含中文时，`weather` 任务再请求一次
  `api.bigdatacloud.net/data/reverse-geocode-client?...&localityLanguage=zh`
  （`city` + `locality`，相同则只留一个，实测 `北京市西城区`），结果按经纬度缓存（变化 > 0.01° 才重新请求），
  失败则回退 ETS 文本 / 经纬度。
* 音乐（`components/mp3_player` + `components/audio_manager`）：
  * 音源是 SD 卡上的 `*.mp3`（先扫 `/sdcard/mp3`，再扫 `/sdcard` 根目录，最多 64 首，
    文件名与 ID3 均为 UTF-8：`CONFIG_FATFS_API_ENCODING_UTF_8=y`）。
  * 解码播放用官方 **`espressif/esp_audio_simple_player` 1.2.0**（ESP-GMF，ESP-ADF v3 的播放管线；
    依赖 `gmf_core` / `gmf_audio` / `gmf_io` / `esp_audio_codec` 2.7.0 / `esp_audio_effects` / `esp_asrc` /
    `esp_muxer`，一并由组件管理器安装）：`esp_audio_simple_player_run(handle, "file:///sdcard/mp3/x.mp3", NULL)`
    起管线（`io_file` → `aud_dec` → `aud_rate_cvt` → `aud_ch_cvt`），PCM 经 `cfg.out.cb` 回调交给
    `audio_manager_write()`；Kconfig 只保留 MP3 解码（`AUDIO_DECODER_MP3_SUPPORT`），并把
    `AUDIO_SIMPLE_PLAYER_RESAMPLE_DEST_RATE=44100`、`ESP_AUDIO_SIMPLE_PLAYER_CH_CVT_EN=y` 打开，
    所以回调里永远是 44.1 kHz 立体声 16 bit；HTTP / embed flash IO 关掉省 flash。
  * 输出两路：本机（ES8389 + TC8002D，`board_es8389`）或蓝牙 A2DP 音箱（`bt_audio`）。
    功放 TC8002D 的使能由设置里的**「静音」开关**统一控制（`board_es8389_set_amp_enabled()`，存 NVS
    `panel/amp_mute`）：不静音时本机通路一旦打开就保持 DAC 常驻 44.1 kHz 输出静音，功放输入始终是确定电平，
    SHUTDOWN 不再随每次触摸/播放反复开关；静音时 SHUTDOWN 拉高（硬件静音）并关掉空闲会话；播蓝牙时本机通路
    不打开。打开 DAC 后先等 15 ms（`ES8389_PA_SETTLE_MS`）再放开功放，避免上电瞬态被放大。
    `audio_manager` 接受解码器给出的 PCM（16 bit、1/2 声道、任意采样率）：本机把单声道复制成立体声后
    **写进 64 KB PSRAM 环形缓冲**（`xStreamBufferCreateWithCaps`），由 `audio_feed` 任务（优先级 6，
    PSRAM 栈）每 2 ms 取一块写 ES8389；蓝牙则转换声道 + 线性插值重采样到 44.1 kHz，写同一个环形缓冲，
    由 `bt_audio_a2d_data_cb` 通过 `bt_audio_set_pcm_source()` 钩子每帧取走（不足部分补静音），音量在那里
    用同一个感知曲线做软件增益（`board_es8389_volume_gain()`，见下面「音量」一条）。
    环形缓冲同时是解码端的节拍器：环满即阻塞解码，所以解码/读卡永远提前约 370 ms 于 DAC，
    I2S DMA 那 33 ms 不再是唯一的余量（播放时实测环一直 61–65 KB、feeder 0 次空轮询）。
  * 暂停/继续 = `esp_audio_simple_player_pause()/resume()`（GMF 任务挂起，不再回调 PCM）；
    跳转 = 暂停管线 → `esp_gmf_pipeline_seek()` 把文件定位到「字节比例 × 时长」→ 复位解码器
    （`esp_gmf_element_process_reset`）→ 继续；一首放完（`ESP_ASP_STATE_FINISHED`）自动接下一首，
    坏文件连续 4 次后停；播放中蓝牙音箱断开/切换输出会自动回落到本机。
  * 缓冲全部在 PSRAM：GMF 管线（元素/IO/端口缓冲，`esp_gmf_oal_malloc` 在开了
    `CONFIG_SPIRAM_BOOT_INIT` 时一律走 PSRAM）、`audio_manager` 转换缓冲 2×32 KB、
    环形缓冲 64 KB、曲目表 ~10 KB、`mp3_player` 任务栈 12 KB、GMF 管线任务栈 12 KB（`task_stack_in_ext`）。
* 蓝牙：hosted BT（`CONFIG_BT_CONTROLLER_DISABLED=y`，控制器在协处理器上），P4 上跑 Bluedroid +
  A2DP Source + AVRCP；`A2DP profile ready` 之后才发起连接；已配对设备直接 paging，**开机不再自动做 inquiry 扫描**（协处理器在 Wi-Fi 同时在线的负载会把 ESP-Hosted 的 SDIO 链路拖垮，`eh_host_port_restart_host()` 直接 `abort()` 导致面板重启；要配对时在 设置 → 网络 → 蓝牙 里点扫描）；
  连接成功播放提示音（W25Q128 `/audio/tone.wav`，一次后静音）。
* 持久化（NVS）：

| 命名空间 / key | 内容 |
| :--- | :--- |
| `wifi_cfg/ssid`、`pass` | 上次连接成功的 AP |
| `wifi_cfg/enabled` | Wi-Fi 开关状态（开机恢复） |
| `bt_cfg/enabled` | 蓝牙开关状态（开机恢复） |
| `bt_names/<12 位 hex 地址>` | 已配对设备名字（Bluedroid 只保存链路密钥） |
| `cp_info/chip`、`hosted`、`chip_id` | 协处理器芯片与 ESP-Hosted 固件版本（断电时仍可显示） |
| `panel/scr_off` | 无触控熄屏时间（秒） |
| `panel/scr_on` | 亮屏/灭屏：1 = 亮屏（忽略无触控熄屏时间），0 = 灭屏 |
| `panel/scr_sv` | 屏保开关（1 = 开：无触控熄屏时间到了显示时钟而不是熄屏） |
| `panel/clk_thm` | 屏保时钟主题（0 = 深色指针，1 = 白色指针，2 = 数字时钟） |
| `panel/theme` | 界面主题（0 = 深色，1 = 浅色，设置面板 → 外观） |
| `panel/touch_vol` | 触控音量（0–100，0 = 不出声） |
| `panel/log_sd`、`log_uart` | 本地日志（写 SD 卡）与串口日志开关（0/1） |
| `panel/amp_mute` | 「静音（关闭功放）」开关（0/1，1 = TC8002D SHUTDOWN 关断） |
| `panel/music_vol` | 音乐音量（0–100，音乐卡片的音量滑块） |
| `panel/haptic_on` | 「振动」开关（0/1） |
| `panel/haptic_int` | 振动强度（0–100，0 = 不振） |
| `panel/haptic_eff` | 振动效果序号（0–15，对应效果表里的中文名） |
| `panel/haptic_motor` | 振动电机（0 = ECM，1 = LRA） |

## 7. 内存与任务

| 任务 | 栈 | 说明 |
| :--- | :--- | :--- |
| `lvgl`（core 1，优先级 5） | 32 KB，**PSRAM** | `xTaskCreatePinnedToCoreWithCaps()`；失败回退内部 RAM。天气卡片的 Lottie 动画在 LVGL Locker 内由 ThorVG 解析 + 光栅化，需要比普通控件深得多的栈（12 KB 时加载动画会 `Stack protection fault`）。**LVGL 的内存全部放 PSRAM**（堆 `lv_mem_psram.c`、两块 48 行 draw buffer、任务栈），内部 RAM 留给音频 / KNX / DMA / 256 KB L2 cache；屏闪蓝靠 DPI 时钟余量（46 MHz → 48 MHz ≈ 60 Hz）加上 256 KB L2 cache 的带宽余量解决（见第 1 节屏那一行） |
| `knx_stack`（优先级 5） | 8 KB，**PSRAM** | `xTaskCreateWithCaps()`，自删用 `vTaskDeleteWithCaps()` |
| `weather`（优先级 3） | 8 KB，**PSRAM** | `xTaskCreateWithCaps()`；HTTPS 请求与 JSON 解析，不占 UI 任务时间 |
| `mp3_player`（优先级 4，低于 LVGL 任务） | 12 KB，**PSRAM** | `xTaskCreateWithCaps()`；SD 卡探测/挂载、命令队列（播放/暂停/上一首/下一首/跳转/重扫）、轮询 GMF 播放器状态 |
| `mp3_player` 里的 GMF 管线任务（优先级 5，core 0） | 12 KB，**PSRAM** | `esp_audio_simple_player_new()` 创建（`task_stack_in_ext`）；跑 `io_file → aud_dec → aud_rate_cvt → aud_ch_cvt`，PCM 回调里写 `audio_manager` 的环形缓冲（环满才阻塞，给出实时节拍）。LVGL 任务钉在 core 1，所以它和 UI 抢不到一起 |
| `touch_snd`（优先级 4） | 4 KB，**PSRAM** | `xTaskCreateWithCaps()`；播触控提示音（`board_es8389_touch_open/write`，DAC 会话保持打开，功放只跟设置里的「静音」开关走，不再按每次点击开关） |
| `touch_nvs`（优先级 3） | 2 KB，内部 RAM | 只做触控音量的 NVS 写入（内部 RAM 栈才能碰 flash） |
| `audio_nvs`（优先级 3） | 2 KB，内部 RAM | 只做静音开关 / 音乐音量的 NVS 写入（同上；400 ms 防抖，滑块拖动只写一次） |
| `audio_feed`（优先级 6） | 3 KB，**PSRAM** | `xTaskCreateWithCaps()`；把 64 KB 环形缓冲里的 PCM 写给 ES8389（每块 2 KB = 11.6 ms，写满 I2S DMA 后自然阻塞）。只碰 I2S、不做 flash 操作，所以 PSRAM 栈安全；优先级高于解码任务（5）、低于系统/无线任务 |
| `haptic_nvs`（优先级 3） | 2 KB，内部 RAM | 只做振动开关 / 强度 / 效果 / 电机的 NVS 写入（同上；400 ms 防抖，拖滑块只写一次）。振动本身不占任务：`haptic_play()` 只是在 LVGL 任务里发一次 I2C（先读 GO 位，再写 GO = 1） |
| `panel_log`（优先级 2） | 6 KB，**PSRAM** | `xTaskCreateWithCaps()`；每 500 ms 把 PSRAM 环形缓冲里的日志追加写入 `/sdcard/log/panel_N.log`（写卡不关 flash cache，PSRAM 栈安全） |
| `panel_nvs`（优先级 2） | 2 KB，内部 RAM | 只做本地/串口日志开关的 NVS 写入（写 flash 关 cache，PSRAM 栈不能碰） |
| `ui_nvs` | 2 KB，内部 RAM | 代理 `panel/scr_off`（无触控熄屏时间）、`panel/scr_on`（亮屏/灭屏）与 `panel/scr_sv`（屏保开关）的 NVS 写入（`xTaskNotifyGive` 唤醒） |
| `saver_nvs`（优先级 2） | 2 KB，内部 RAM | 只做屏保时钟主题 `panel/clk_thm` 的 NVS 写入（`ui_screensaver_clock_set()` 跑在 LVGL 任务里，PSRAM 栈不能碰 flash） |
| `theme_nvs`（优先级 2） | 2 KB，内部 RAM | 只做「界面主题」的 NVS 写入（`ui_theme_set_mode()` 跑在 LVGL 任务里，PSRAM 栈不能碰 flash） |
| `knx_flash` | 4 KB，内部 RAM | 代理 `/littlefs/knx_eeprom.bin` 读写，4 KB 内部缓冲分块拷贝 |
| `ota`（优先级 4） | 12 KB，**PSRAM** | `xTaskCreateWithCaps()`，固件升级的读文件 / 写协处理器线程（见第 12 节）；退出用 `vTaskDeleteWithCaps()` |
| `ota_flash`（优先级 4） | 4 KB，内部 RAM | 只在升级面板镜像时临时创建，代理 `esp_ota_begin/write/end/set_boot_partition`（写 flash 关 cache，PSRAM 栈不能碰），4 KB 内部读缓冲 |
| `wifi_scan`（优先级 4） | 4 KB，**PSRAM** | `xTaskCreateWithCaps()`；`wifi_hosted_wifi_scan()` 扫描 AP，只做无线操作、不碰主 flash |
| `net_job` / `radio_restore` / `link_recovery` / `knx_link` / `touch_poll` / `knx_selftest` | 内部 RAM | Wi-Fi / 蓝牙开关动作、开机恢复、UI↔KNX 状态桥、触摸轮询、KNX 自检（`knx_selftest` 读 KNX 存储、`link_recovery` 会重写协处理器 NVS，都必须用内部 RAM 栈）；`knx_link` 和 `touch_poll` 的栈是 2 KB（实测峰值只用 0.8 KB / 0.4 KB） |

**开机阶段的任务栈不要搬 PSRAM**：实测把 `touch_poll`（3 KB）和 `knx_link`（3 KB）的栈放到 PSRAM 后，
约 20% 的开机会在**首次 PPA 刷屏**时 panic（`Guru Meditation … Load access fault`，栈回溯落在
`dma2d_default_isr` / `ppa_transaction_done_cb` / `shared_intr_isr`），原因是 IDF 的 PPA/DMA2D 驱动结构体用
`MALLOC_CAP_DEFAULT` 分配，落在了 PSRAM（`ppa_priv.h` 的 `PPA_MEM_ALLOC_CAPS`），中断里读这些结构体时一旦
撞上 flash cache 被关闭的窗口就会缺页；这两个 3 KB 的栈搬回内部 RAM 后连续 20+ 次开机不再复现。
（后来复测同样现象：`touch_poll` + `knx_link` + `knx_selftest` 三个栈搬 PSRAM 后 12 次开机 panic 3 次，
符号化后的栈是 `ppa_transaction_done_cb → ppa_recycle_transaction → xQueueGenericSendFromISR`
（`ppa_core.c:529/466`，取的是 PSRAM 里的 0x4818xxxx 地址），搬回内部 RAM 后 12 次开机 0 次 panic。）
`touch_snd`、`panel_log`、`knx_stack`、`weather`、`mp3_player`、`ota` 这些 PSRAM 栈任务本身不做主 flash 操作，保持 PSRAM。

**2D-DMA 驱动自己的结构体不要落在 PSRAM**（`sdkconfig` 里 `CONFIG_DMA2D_OPERATION_FUNC_IN_IRAM=y`）：
`dma2d.c` 建 group / channel 用的是 `DMA2D_MEM_ALLOC_CAPS`，默认是 `MALLOC_CAP_DEFAULT`（`dma2d_priv.h:26`），
所以 2D-DMA 的 group（panic 日志里 `_dma2d_default_rx_isr(group=0x48185e84)` 那个 0x4818xxxx 句柄）本来就在 PSRAM；
打开 `CONFIG_DMA2D_OPERATION_FUNC_IN_IRAM` 之后该宏变成 `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT`，
完成中断（`_dma2d_default_rx_isr` → `ppa_transaction_done_cb`）遍历的 group / channels 全部落到内部 RAM，
中断里只碰内部 RAM，代价是 IRAM 多约 1 KB、内部 RAM 多几百字节。
**不要开 `CONFIG_DMA2D_ISR_IRAM_SAFE`**：它会额外给 2D-DMA 中断加 `ESP_INTR_FLAG_IRAM`，让中断在 flash cache 关闭
（写 flash / 读 littlefs 等）期间照跑，而它调进去的 PPA 代码（`ppa_transaction_done_cb`、`ppa_recycle_transaction`
里的队列 / 信号量）都在 flash 和 `MALLOC_CAP_DEFAULT` 里，IDF 的 PPA 驱动至今没有 IRAM-safe 选项——
那正好是上面那串 panic 签名（`ppa_transaction_done_cb` / `xQueueSendFromISR`）的成因。
`lvgl`（32 KB）的栈同样在 **PSRAM**：LVGL 的堆、draw buffer、任务栈全都在 PSRAM，内部 RAM 只留非 LVGL 的东西（屏闪蓝是靠 DPI 时钟 + 256 KB L2 cache 的余量解决的，不是靠搬栈）。

**Lottie 动画在被遮挡时暂停**（`ui_lottie.c` 的 `canvas_covered()`）：动画画布被设置面板或
`lv_layer_top()` 上的模态弹窗整块盖住时直接跳过渲染，露出后再继续。否则 12 fps 的 ThorVG 渲染 + 每帧
`lv_obj_invalidate()` 会让 LVGL 连被遮住的弹窗区域一起重画，白烧 PSRAM 带宽（也会诱发上面说的屏闪蓝）。

任务栈弹窗自己的数据都在 PSRAM：任务快照 `s_rows`（72 项）/`TaskStatus`（72 项）数组，以及只在弹窗打开期间存在的界面上下文
（`tl_ctx_t`，含 48 行的行表：任务名 + 明细/CPU 标签 + 是否仍在运行）；内部 RAM 里的常驻开销只剩
FreeRTOS 统计字段（每个 TCB 约 12 B）、栈大小缓存（PSRAM）和一个指针。实测开机内部 RAM 空闲约 232 KB
（LVGL 的堆 / draw buffer / 32 KB 栈全在 PSRAM 之后，且 L2 cache 已从 128 KB 加到 256 KB 又占掉 128 KB；两者都没做时只剩约 166 KB）。

任务栈弹窗需要 FreeRTOS 的统计功能（`sdkconfig.defaults` 已打开）：
`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` + `CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U64`（
71 分钟后 32 位计数会溢出）+ `CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER`（用 esp_timer 计数，
不加额外的定时器开销）、`CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID`、`CONFIG_FREERTOS_USE_TRACE_FACILITY`、
`CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS`（`uxTaskGetSystemState()` 需要前两者，栈里有 `uxTaskNumber`）。

**PSRAM 栈任务不能触发主 flash 访问**：NVS / 内部 littlefs 读写时 flash cache 被关闭，整片 PSRAM
不可访问，IDF 会在 `spi_flash_disable_interrupts_caches_and_other_cpu()` 中断言失败 panic
（`esp_task_stack_is_sane_cache_disabled()`；设置里的「静音」开关曾经因此重启）。
所以 UI 与 KNX 任务里的主 flash 操作都交给内部 RAM 栈的小任务（`ui_nvs`、`theme_nvs`、`panel_nvs`、`touch_nvs`、`audio_nvs`、`haptic_nvs`）；
外部 W25Q128 在 SPI2 上，`esp_flash_*` 只取总线锁、不关 cache，LVGL 直接读字形是安全的。

实测（一次典型开机日志）：

| 时刻 | 内部 RAM 空闲 | PSRAM 空闲 |
| :--- | ---: | ---: |
| `heap: internal ...`（启动末尾，`Phase 3 boot complete` 之后） | 230 KB（最大连续块 188 KB）；L2 cache 128 KB 时是 ≈ 300 KB | 30.53 MB |
| `heap after radios`（Wi-Fi + Bluedroid 起来后） | 130–163 KB（最大连续块 118–120 KB）；128 KB cache 时是 ≈ 195–240 KB | 30.46 MB |

（省内部 RAM 的几处配置见下面的「内部 RAM 优化」：设备模型表放 PSRAM、BT 缓冲优先 PSRAM、NVS 小任务 2 KB。
优化前开机内部 RAM 空闲 225 KB、Wi-Fi/蓝牙起来后 127–153 KB，现在 230 KB / 130–163 KB——大头那两个
（`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 降到 4 KB、`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`）因为会把
PPA/2D-DMA 的结构体顶进 PSRAM 引起刷屏 panic，见下面「试过但回退的」。）

（加入 ES8389 + 蓝牙 A2DP PCM 缓冲 + MP3 解码器后，内部 RAM 比上一版少约 10 KB：
MP3 解码器实例在内部 RAM，其余音频缓冲（转换、环形、PCM、曲目表）都在 PSRAM。）

（**ESP-Claw Phase 1 之后**（`CONFIG_SPIRAM_XIP_FROM_PSRAM=y` + Newlib + `boot_stack_region_reserve()` 占掉
18 KB bootloader 栈区）：`heap after radios` 内部 RAM **99,679 B 空闲（最大连续块 60,416 B）**、
PSRAM 26.08 MB 空闲（XIP 用掉约 4 MB）；启动末尾 `heap: internal` 约 202 KB。

**ESP-Claw Phase 2 之后**（+ LLM 端点配置、串口对话控制台 10 KB 内部栈、断流恢复任务 3 KB、
`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 16 KB → 4 KB、`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`）：
`heap after radios` 内部 RAM **98,107 B 空闲（最大连续块 58,368 B）**、PSRAM 26.04 MB。
**一轮 Agent 对话进行中的内部 RAM 余量：83–119 KB**（`app_main()` 在驱动初始化完后
`heap_caps_malloc_extmem_enable(512)` 把阈值临时降到 512 B 之后；停在 4 KB 时只有 15–23 KB，
面板会「发得出、收不到」——DNS 4 次重发无一应答，`esp-tls` 报 `getaddrinfo() returns 202`，
详见 `docs/esp_claw/05_phase2_agent_chat.md` §3.1）。
每加一个 claw 任务/缓冲都要重新量一次，见 `docs/esp_claw/02_resource_budget.md` §1.3 / §1.4。）

（**ESP-Claw Phase 3 之后**（+ 设备注册表 + 17 个 KNX 工具 + Lua 模块 `knx` + `knx_control` Skill）：
`allocation threshold` 那行 **224,699 B**（Phase 2 是 225,851 B，差 1.1 KB = 工具表 576 B + 重复命令缓存 552 B）、
`heap after radios` 内部 RAM **113,031 B 空闲（最大连续块 73,728 B）**、PSRAM 25.9 MB。
设备注册表（48 台设备 + 160 个组对象，内部 RAM 要 23 KB）在 **PSRAM**，`SKILL.md`（5.6 KB）在 flash 的
`.rodata`；每次开机只在内容变化时才写 LittleFS。工具调用不新起任务、不常驻缓冲，cJSON 用完即释放。）

（启用 ThorVG/Lottie 后内部 RAM 比之前少了约 37 KB：ThorVG 的静态数据 + LVGL 的 SW 绘制线程栈
`CONFIG_LV_DRAW_THREAD_STACK_SIZE=32768` —— ThorVG 打开时 LVGL 要求该栈至少 32 KB。HTTPS 的
TLS 会话还会临时占用约 50 KB 内部 RAM，请求结束即释放。）

PSRAM 主要占用：DPI 帧缓冲 720×720×3 ≈ 1.48 MiB、LVGL 自己的堆（控件/样式/绘制层，`lv_mem_psram.c`）、
提示音 64 KB、两个任务栈 20 KB、字形位图缓存。LVGL 的内存走自定义分配器（PSRAM），
内部 RAM 只留 DMA 用的小块；LVGL 的堆、两块 48 行 draw buffer（各 69 KB）和 32 KB 任务栈都在 PSRAM。
普通 `malloc` 受 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096` 影响：只有小于 4 KB 的才落在内部 RAM。

### 内部 RAM 优化（`sdkconfig.defaults` + 代码）

内部 RAM（768 KB）先不够用的是任务栈和驱动缓冲，PSRAM 还有 30 MB 空闲，所以能搬的都搬：

| 优化 | 省出 | 说明 |
| :--- | ---: | :--- |
| `CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST=y` | ≈ 10–20 KB（蓝牙起来后） | Bluedroid 的缓冲优先从 PSRAM 分配，内部 RAM 不够时自动回退 |
| 设备模型表放 PSRAM（`device_model.c`） | 17 KB | `s_rooms` / `s_devices` / `s_fields`（16 + 48 + 160 项）从 `.bss` 改成 `device_model_init()` 里一次性 `heap_caps_calloc(MALLOC_CAP_SPIRAM)` 的指针，只在任务上下文访问，不进 ISR；表是静态容量，不随使用增长（无泄漏） |
| NVS 代理小任务 2.5 KB → 2 KB（`ui_nvs` / `saver_nvs` / `theme_nvs` / `panel_nvs` / `touch_nvs` / `audio_nvs` / `haptic_nvs`） | 3.5 KB | 实测峰值只用 0.35 KB，2 KB 留 4 倍余量 |
| `knx_link` / `touch_poll` 3 KB → 2 KB | 2 KB | 峰值 0.8 KB / 0.4 KB；栈仍在内部 RAM（见上文 PPA 中断的坑） |
| `CONFIG_ESP_TIMER_TASK_STACK_SIZE` 3584 → 2560 | 1 KB | esp_timer 只跑 `lvgl_tick_cb`（一个整数自增），实测只用 336 B |
| 屏保刻度点池 `SAVER_TICK_POOL` 128 → 80 | 0.75 KB | 深色表盘 60 根 + 白色表盘 72 根，128 是浪费 |

没动的（受硬件/LVGL 限制）：`swdraw`（LVGL 软件绘制线程）32 KB 内部栈 —— ThorVG 打开时 LVGL 编译期要求
`CONFIG_LV_DRAW_THREAD_STACK_SIZE >= 32768`（`lv_conf_internal.h` 的 `#error`）；Bluedroid / esp-hosted 自己的
任务栈（`BTU_TASK` `BTC_TASK` `hciT` `eh_rpc_*` `sdio_*`，共约 40 KB）由组件创建，没有 Kconfig 可调。

**`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 开机是 4096，`app_main()` 在驱动起来之后降到 512**（ESP-Claw Phase 2）：
一轮 Agent 对话（Rust/Lua）要 `malloc` 约 65–70 KB。16 KB 时代内部 RAM 从 85.8 KB 掉到 9 KB；改成 4 KB
后仍有 15–23 KB 的谷底（`/status` 实测 `24479 B / 最大块 15872 B`）——这个余量下 esp_hosted 的 RX 复制、
lwIP pbuf、TLS 记录全都抢不到，面板**发得出、收不到**：DNS 查询 4 次重发没有任何应答（`dns.c` 调试日志里
`dns_send` 有、`dns_recv` 没有，4 次后 `timeout`），`esp-tls` 报 `getaddrinfo() returns 202`，天气同时
`ESP_ERR_HTTP_CONNECT`。所以驱动都初始化完之后由 `app_main()` 调 `heap_caps_malloc_extmem_enable(512)`
（等于把阈值临时降到 512 B）：同一轮对话保持 **83–119 KB**，请求能走到 DeepSeek（占位 Key 拿到 401）。

**这个降阈值只能放在运行时**：阈值一开机就是 512 B 时，每 3 次开机必 panic 在
`ppa_transaction_done_cb`（`&engine->spinlock` / `&client->spinlock` 落在 PSRAM 地址
`0x4832xxxx`，MCAUSE 5）——PPA 驱动的 client/engine 是用 `MALLOC_CAP_DEFAULT` 分配的
（`ppa_priv.h` 的 `PPA_MEM_ALLOC_CAPS`，`CONFIG_DMA2D_OPERATION_FUNC_IN_IRAM` 只管得到
dma2d 自己那一半），门槛太低时它们落进 PSRAM，完成中断里取 PSRAM 上的自旋锁就会缺页。
放运行时后这些结构体早在开机阶段就分好了，仍留在内部 RAM。

**降低阈值的同时要把「会碰主 flash」的任务显式钉在内部 RAM**（`xTaskCreateWithCaps(..., MALLOC_CAP_INTERNAL)`）：
`radio_restore`、`claw_selftest`、`claw_console`、`net_job`；其余开机阶段 2 KB / 4 KB 栈的任务
（`panel_nvs`、`ui_nvs`、`audio_nvs`、`touch_poll`、`knx_link`、`ota_flash`、`BtAppTask`、`knx_selftest`、
`claw_recover`）在降阈值之前就已创建，天然留在内部 RAM。
`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` 依旧**故意不开**：它会把 Wi-Fi TX 缓冲强制改成静态内部 RAM 版本
（`ESP_WIFI_STATIC_TX_BUFFER_NUM=16`，约 25 KB），反而更费内部 RAM。

### 开机随机 panic（2026-12-27 排查到一半，已缓解未根治）

现象：**约 10 %（缓解后）～44 %（原来）的开机会在 `ui_core: UI core initialized` 之后约 20 ms 内 panic**，
`MCAUSE 5 (Load access fault)`，崩溃点每次都不一样：

| 崩溃点 | MEPC | 故障地址（MTVAL） |
|---|---|---|
| `ppa_transaction_done_cb`（PSRAM 里的代码，读 `client->done_cb`） | `0x48112a14` | `0x4832d000`（PSRAM 空档区） |
| `_dma2d_default_tx_isr`（IRAM，读 `group->tx_chans[]`） | `0x4ff452dc` | `0x4ff78918`（内部堆） |
| `shared_intr_isr`（IRAM，读共享中断处理项） | `0x4ff415de` | `0x4ff78a38` / `0x4ff79ebc`（内部堆） |
| `mipi_dsi_dma_trans_done_cb`（IRAM） | `0x4ff4d944` | `0x4ff79488`（内部堆） |
| `vPortTCBPreDeleteHook` → `vPortCleanUpCoprocArea`（PSRAM 里的代码） | `0x483212ae` | `0x4ff74c28`（TCB） |
| `xPortEnterCriticalTimeout`（IRAM，取自旋锁） | `0x4ff51a44` | `0x4ff5d8bc`（ISR 栈里的地址） |

排查矩阵（每次开机一条，脚本自动复位 + 抓 16 s 日志，只看「是否出现 Guru Meditation」）：

| 配置 | 开机次数 | panic | 结论 |
|---|---:|---:|---|
| 现状：XIP 从 PSRAM 开、256 KB/128 B L2、阈值 4 KB、ISR 栈 1536 | 18 | **8** | 复现 |
| `CONFIG_FREERTOS_ISR_STACKSIZE` 1536 → 4096 | 10 | 4 | 不是 ISR 栈深度（`xIsrStack` 只用到 200 B 左右） |
| 开机阈值 4 KB → 16 KB | 8 | 1 | 不是堆布局（但样本小） |
| **`CONFIG_SPIRAM_XIP_FROM_PSRAM=n`** | 8 | **0** | **只跟「代码/常量放在 PSRAM 执行」相关**；但 ESP-Claw 需要它 |
| XIP 开 + L2 **128 B 行 → 64 B 行**（仍 256 KB） | 22 | **2** | 缓存行变短后从 ~44 % 降到 ~9 % |
| L2 128 KB/64 B（IDF 默认大小） | 16 | 16 | 更糟：**bootloader 阶段**就 `Illegal instruction`，XIP 需要 256 KB |
| 最终配置：XIP 开 + 256 KB/64 B | 8 | 1 | 与上一行一致 |

已知事实：
* PPA 的 `client` / `engine`（`PPA_MEM_ALLOC_CAPS` = `MALLOC_CAP_DEFAULT`）实测落在 **PSRAM**
  （日志里 `DIAG ppa client 0x4832d0e4 (PSRAM)`，这次为定位加的，已删除）；`dma2d_group`、共享中断表、
  TCB 等则在内部 RAM —— 但两类地址都出现过故障，所以「PPA 结构体在 PSRAM」**解释不了全部签名**。
* 故障地址全是**合理**的地址（堆块、PSRAM 空档区、TCB、ISR 栈内），只是「这一刻读不动」了；
  配合「关掉 XIP 就不复现」，最像 **PSRAM 里的代码/数据在缓存被挂起（flash 操作的窗口）或缓存行为异常时被访问**。
  12.2 s 正是 LVGL 任务开始刷第一帧（PPA/DMA2D/DSI 中断最密集）而主任务同时在读 NVS 的时刻。
* 与 5f28b74（Phase 1，当时 25/25 次开机干净）相比，中间变了：`ALWAYSINTERNAL` 16 KB→4 KB（Phase 2）、
  `MBEDTLS_EXTERNAL_MEM_ALLOC=y`（Phase 2）、ESP-Claw 控制台/LLM 配置、以及本轮的 DNS 策略。
  去掉本轮全部改动的对照固件同样 2/6 次 panic，所以**不是本轮改出来的**。

已做的缓解：`CONFIG_CACHE_L2_CACHE_LINE_128B` → **64 B**（IDF 默认值，见 `sdkconfig.defaults`）。
代价是 `sdkconfig.defaults` 里记的「128 B 行提升整屏刷新率」那条优化要重新量（256 KB 大小保留）。
（后来仲裁修复落地，128 B 行已改回，见 `sdkconfig.defaults` 的注释。）

**仍未根治**：下一步要么让 `CONFIG_SPIRAM_XIP_FROM_PSRAM` 不需要（去掉 ESP-Claw 里真正碰 flash 的
PSRAM 栈线程 / 把所有 claw 任务钉内部 RAM），要么给 Espressif 报 issue（附上面的矩阵和 6 个寄存器 dump）。

另外 Phase 2 打开了 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`（官方 edge_agent 同项）：天气 + Agent 两路 HTTPS
同时跑时 mbedtls 的缓冲走 PSRAM，改之前内部 RAM 只剩 24 KB 直接 `PSA_ERROR_INSUFFICIENT_MEMORY`。

### 内存泄漏检查（`ui_settings_sheet` / `ui_dialog` / `ui_popup` / `ui_nav`）

这些控件的 C 结构体是 `calloc` 出来的（几十字节，落在内部 RAM），LVGL 对象本身在 PSRAM 堆，所以
「删了 LVGL 对象但没 `free` 结构体」这类泄漏不会在 LVGL 堆上看出来。实测（每次 `ui_nav_goto("home")`
重建首页，内部 RAM 空闲掉 168 B）定位到三处，已修：

* `ui_settings_sheet_detach()` 只销毁了亮度滑块和两个按钮，**「无触控熄屏」「触控音量」「振动强度」三个
  `ui_slider_t` 从没被销毁**（每次 `attach`/`detach` 漏 3 × 56 B = 168 B）——现在四个滑块都存进 `s_ctx`
  并在 `detach` 里 `ui_slider_destroy()`；
* `ui_dialog_create()` 的两个 `ui_button_t`、`ui_popup_create()` 的一个 `ui_button_t` 只跟着父对象被 LVGL 删掉，
  结构体没 `free`（每个弹窗 56 × 2 / 56 B）——现在保存在结构体里，`ui_dialog_destroy()` / `ui_popup_destroy()`
  先 `ui_button_destroy()` 再删遮罩；
* `ui_nav.c` 的 `root_build()`（切主题重建根对象）直接 `lv_obj_delete(s_root)`，状态栏和底部导航栏的
  `ui_status_bar_t` / `ui_navigation_t` 结构体没释放——现在先 `ui_status_bar_destroy()` / `ui_navigation_destroy()`。

回归方法：在任意内部 RAM 任务里循环 `ui_core_lock(); ui_nav_goto("home", NULL); ui_core_unlock();`
并比较 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`，现在每轮 ±16 B（分配器碎片噪声），不再单调下降。
屏保（`saver_show()` / `saver_hide()` 各 40 轮）与弹窗（dialog / popup 各 40 轮）实测都是 0 字节。

### 渲染性能（滚动流畅度）

设置页上下滑动时每一帧都要重画整个可视区域，最初只有 **5 fps**（720×546 视口连续滚动，实测）：

| 优化 | 说明 |
| :--- | :--- |
| 字形位图缓存（`font_manager.c`） | LVGL 的 binfont 每次绘制都从 W25Q128 读压缩位图再解压。加 512 项/字体的 LRU 缓存（解码后的 A8 mask 放 PSRAM）后，滚动时不再有 flash 读取：5 → 16 fps |
| draw buffer 放 **PSRAM**（`ui_core.c`，`UI_DRAW_BUF_LINES 48`，`UI_DRAW_BUF_CAPS`） | 两份 48 行 RGB565 缓冲区（各 69 KB）放 PSRAM，渲染后由 PPA 旋转/转 RGB888 写入帧缓冲；PSRAM 分配失败时回退内部 SRAM。历史上这两块缓冲放内部 SRAM 更快（CPU 写 PSRAM 约 60 MB/s，写内部 SRAM 约 1 GB/s；PPA 读内部 SRAM 比读 PSRAM 快约 3 倍，单块 720×120：3.7 ms → 0.31 ms），现在为了把内部 RAM 全部让给音频 / KNX / DMA 又放了 PSRAM，实测这个刷新率下观感没有明显差别 |
| 设置面板只更新变化的标签 | `label_set_if_changed()`：每秒刷新的 10 个标签文本不变时不 `lv_label_set_text`，避免无谓的整块重绘 |
| LVGL 堆放 PSRAM（`gui/ui_core/lv_mem_psram.c`） | `CONFIG_LV_USE_CUSTOM_MALLOC=y`，`lv_malloc_core/realloc/free` 用 `heap_caps_*` 从 PSRAM 分配：内部 RAM 回收约 71 KB（控件、样式、绘制层都不再占用内部 RAM）。滚动的软件渲染因此略慢约 10%（46 → 40 fps @32 行 / 35 fps @24 行），换来内部 RAM 余量回到优化前的水平 |
| **L2 cache 256 KB / 128 B 行**（`sdkconfig.defaults`：`CONFIG_CACHE_L2_CACHE_256KB`、`CONFIG_CACHE_L2_CACHE_LINE_128B`） | LVGL 的堆、draw buffer、字形缓存都在 PSRAM，每帧的读写全走外部存储的 cache 通路；256 KB + 128 B 行比默认的 128 KB + 64 B 行少一半 refill。代价是 128 KB 内部 SRAM（开机空闲 370 → 232 KB）。实测（首页全屏失效后 `lv_refr_now()` 20 次平均）：**107.5 → 74.3 ms**（9.3 → 13.5 fps） |

整屏重画耗时（首页整屏 `lv_obj_invalidate()` + `lv_refr_now()`，20 次平均，含 ThorVG 动画那一块）：

| 配置 | 整屏一帧 | 折合 |
| :--- | :--- | :--- |
| 原始（L2 128 KB/64 B，24 行，无 XIP） | 107.5 ms | 9.3 fps |
| + L2 256 KB/128 B | 74.3 ms | 13.5 fps |
| + draw buffer 48 行 | 57–68 ms（多次开机平均 ≈ 63） | 15.8 fps |
| （对照）再开 `CONFIG_SPIRAM_XIP_FROM_PSRAM` | 55.9 ms | 17.9 fps |

`CONFIG_SPIRAM_XIP_FROM_PSRAM`（把 .text/.rodata 拷到 PSRAM 里取指）**现在是开的**：ESP-Claw 的
Rust/Lua 线程栈在 PSRAM 里，又要读写 LittleFS / NVS，而 `spi_flash` 一旦由 PSRAM 栈的任务操作主 flash 就会
断言（`spi_flash_disable_interrupts_caches_and_other_cpu` → `esp_task_stack_is_sane_cache_disabled()`），
官方 `application/edge_agent` 同样打开它。只多约 10%（在 57–68 ms 的抖动范围内），代价是多占 3.2 MB PSRAM，
并把取指压到给 DSI 扫描供数的那条 PSRAM 总线上（那条总线不够用就是屏闪蓝的成因，需肉眼确认）。
**开着它时的开机 panic（`dma2d` 中断读 PPA 事务 / esp_timer 读定时器句柄，都报 Load access fault）已定位**：
`CONFIG_SPIRAM_XIP_FROM_PSRAM` 下内部堆会优先分配 bootloader 留下的 18 KB 栈区
（`0x4FFBAFC0..0x4FFBFBB0`，`SOC_MEMORY_TYPE_L2MEM` 在最高优先级匹配 `MALLOC_CAP_INTERNAL`），而崩溃时的
`MTVAL` 全部落在这个区间内；`main/app_main.c` 的 `boot_stack_region_reserve()` 在 `app_main` 第一条语句就把
这块区域占住（代价 18 KB 内部 RAM），之后 22/22 次开机 0 panic（对照：不占时 9 次开机 3 次 panic）。

`UI_DRAW_BUF_LINES` 的取舍：每多 8 行 = 2 × 720 × 8 × 2 = 23 KB 内存，帧率约 +5 fps
（24 行 35 fps / 288 KB 空闲；32 行 40 fps / 264 KB 空闲 —— 那条曲线是在 draw buffer 还放内部 SRAM 时测的）。
现在 draw buffer 在 PSRAM，行数只花 PSRAM；48 行比 24 行少一半 PPA 传输次数（整屏 30 → 15 次），实测再快约 6 %。

天气动画（`ui_lottie.c`）不在 LVGL 的动画定时器里重画：`lv_lottie` 自带的 `lv_anim` 每个动画 tick
（`LV_DEF_REFR_PERIOD` = 8 ms，最多 125 次/秒）都会重新解析/光栅化一帧；这里改用独立定时器按 12 fps
渲染 120×120 的 ARGB8888 画布（ThorVG 直接画进 `lv_draw_buf`，再用 `lv_image_cache_drop()` +
`lv_obj_invalidate()` 让 LVGL 重画该区域），对象不可见时跳过渲染，实测 120 帧/10 s（12 fps 准点）。

其它相关调整：DPI 时钟 50 → 60 MHz → 40 MHz（帧率 65 → 78 → 52 Hz；60 MHz 把 DSI 链路顶到 96% 占用，
设置面板/任务栈这类全屏重绘会偶发 DSI 取数不及、屏闪蓝，40 MHz 留足余量后实测不再闪）；现在用
**46 MHz**（HAL 会吸附到 48 MHz，`compensated hfp=150, htotal=1050`，约 **60 Hz** 刷新），加上上面的
cache 优化后整屏重画本身快了 1.7 倍，扫描取数也更有余量；万一再出现闪蓝，把 `BOARD_DPI_CLK_MHZ` 调回 40 即可；
`CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT` 保持 1（试过 2，无收益）；卡片阴影保持 12 px（去掉只多 ~15%）。
`lv_mem_psram.c` 的符号在 `gui/ui_core/CMakeLists.txt` 里用
`-Wl,--undefined=lv_mem_init` 锚定——LVGL 的静态库排在 ui_core 之前，否则该目标文件不会被链接进来。

## 8. 编译、资源镜像与烧录

需要 ESP-IDF **v6.1.1**（`idf_env.ps1` 默认 `E:\Espressif\esp-idf-v6.1.1`，可用 `KNX_PANEL_IDF_PATH` /
`KNX_PANEL_IDF_TOOLS_PATH` 覆盖）。

```powershell
cd ESP32P4
. .\idf_env.ps1
python tools\fetch_esp_claw.py   # 仅第一次 / managed_components 被清空后：铺 managed_components\esp_claw
idf.py build

# 内部资源镜像（fonts + audio + weather；需要系统 python 且装有 littlefs 包）
python tools\build_littlefs.py --src resources\fs --output resources\littlefs.bin --size 8M
```

`managed_components/esp_claw` 是官方 ESP-Claw 子集（第三方依赖，不进版本库），由
`tools/fetch_esp_claw.py` 按锁定 commit 铺出来（离线可用 `--source <已有 esp-claw 克隆>`），
细节见 `docs/esp_claw/04_vendored_subset.md`；它还需要构建机上有 `zstd`。

首次构建会由 `main/idf_component.yml` 与各组件的 `idf_component.yml` 拉取 `lvgl/lvgl` 9.6.1、
`joltwallet/littlefs` 1.23.4、`espressif/esp_hosted` 3.1.0、`espressif/esp_codec_dev` 2.0.0-rc2（ES8389）、
`espressif/esp_audio_simple_player` 1.2.0（MP3 播放，带 `gmf_core` / `gmf_audio` / `gmf_io` /
`esp_audio_codec` 2.7.0 / `esp_audio_effects` / `esp_asrc` / `esp_muxer`）、`espp/drv2605` 1.6.0（DRV2605 振动驱动，
带 `espp/base_peripheral` / `espp/base_component` / `espp/logger` / `espp/format` / `espp/cli`）到 `managed_components/`
（已在 `.gitignore` 中）。

烧录（ESP32-P4 USB-Serial/JTAG，示例 COM6，`sdkconfig.defaults` 已把 flash 设为 32 MB）：

```powershell
python -m esptool --chip esp32p4 -p COM6 -b 460800 --before default-reset --after hard-reset `
  write-flash --flash-mode dio --flash-size 32MB --flash-freq 80m `
  0x2000 build\bootloader\bootloader.bin `
  0x8000 build\partition_table\partition-table.bin `
  0x10000 build\ota_data_initial.bin `
  0x20000 build\knx_smart_panel_720.bin `
  0x1000000 resources\littlefs.bin `
  0x1820000 build\srmodels\srmodels.bin
```

只改了应用代码时只烧 `0x20000` 即可；`0x10000` 的 `ota_data_initial.bin` 只是把启动槽重置成
`ota_0`（用 `idf.py flash` 时因为 `--diff-with` 内容没变会被跳过，要手工写一次才生效）；换了字库/提示音
要重烧 `0x1000000`（W25Q128 上的副本会在下次开机按大小 + CRC32 自动更新）。**分区表改过以后
littlefs 的偏移变了（0x410000 → 0x820000 → 0x1000000），旧的 KNX EEPROM 镜像（`/littlefs/knx_eeprom.bin`）不会
跟着搬，ETS 需要重新编程设备。**

ETS 产品库：`.\build.ps1`（需要 OpenKNXproducer（`OPENKNXPRODUCER` 或 `%USERPROFILE%\bin\OpenKNXproducer.exe`）
与 ETS 的 XmlSigning 程序集）；`pack_baggages.ps1` 单独打包 Baggages。

## 9. 常用 Kconfig（`idf.py menuconfig`）

| 分类 | 选项 |
| :--- | :--- |
| Board: FL7702NI | `BOARD_LCD_PWR_GPIO`/`_ON_LEVEL`、`BOARD_LCD_RST_GPIO`、`BOARD_LCD_BL_GPIO`/`_ON_LEVEL`/`_PWM_FREQ_HZ`、`BOARD_DSI_LANE_BITRATE_MBPS`（750 Mbps）、`BOARD_DPI_CLK_MHZ`（46 → HAL 吸附 48 MHz，刷新 ≈ 60 Hz；40 = 52 Hz 保守值）、`BOARD_TOUCH_I2C_SDA/SCL/FREQ`、`BOARD_TOUCH_ADDR/INT/RST`、`BOARD_TOUCH_POLL_MS`、`BOARD_TOUCH_SWAP_XY/MIRROR_X/MIRROR_Y` |
| Board: W25Q128 | `BOARD_W25Q128_CS/MOSI/CLK/MISO/WP/HOLD_GPIO`、`BOARD_W25Q128_SPI_FREQ_MHZ`、`BOARD_W25Q128_FAST_READ` |
| Board: ES8389 | `BOARD_ES8389_I2C_PORT`、`_I2C_SDA_GPIO`（19）、`_I2C_SCL_GPIO`（18）、`_MCLK_GPIO`（17）、`_SCLK_GPIO`（16）、`_DSDIN_GPIO`（15）、`_LRCK_GPIO`（14）、`_PA_SHUTDOWN_GPIO`（20）、`_PA_SHUTDOWN_LEVEL`（0 = 低电平开功放） |
| Board: SD card | `SD_CARD_CLK/CMD_GPIO`（43/44）、`SD_CARD_D0..D3_GPIO`（39/40/41/42）、`SD_CARD_CD_GPIO`（45）+ `_CD_ACTIVE_LOW`、`SD_CARD_PWR_LDO`（4）+ `_PWR_LDO_MV`（3300）、`SD_CARD_PWR_EN_GPIO`（46）+ `_PWR_EN_LEVEL`（**0 = 低电平供电**，实测 GPIO46 低 = 卡上电）、`SD_CARD_MAX_FREQ_KHZ`（4000，**上限 8000**）、`SD_CARD_INTERNAL_PULLUP` |
| Haptic: DRV2605 | `HAPTIC_DRV2605_I2C_ADDR`（0x5A）、`HAPTIC_DRV2605_I2C_SPEED_KHZ`（100）、`HAPTIC_DRV2605_EN_GPIO`（12，-1 = 没有使能脚）、`HAPTIC_DRV2605_EN_LEVEL`（1）、`HAPTIC_DRIVE_MAX`（150 = 100 % 强度时的 RATEDV/CLAMPV 值 ≈ 3.2 V）、`HAPTIC_DEFAULT_INTENSITY`（60） |
| Audio codec | `CODEC_ES8389_SUPPORT=y`，其余 `CODEC_*_SUPPORT=n`；`AUDIO_DECODER_MP3_SUPPORT=y`，其余 `AUDIO_DECODER_*` / `AUDIO_SIMPLE_DEC_*` / `AUDIO_ENCODER_*` 全关；ESP-GMF 播放器：`ESP_AUDIO_SIMPLE_PLAYER_FILE_EN=y`、`..._HTTP_EN=n`、`..._EMBED_FLASH_EN=n`、`ESP_AUDIO_SIMPLE_PLAYER_RESAMPLE_EN=y` + `AUDIO_SIMPLE_PLAYER_RESAMPLE_DEST_RATE=44100`、`ESP_AUDIO_SIMPLE_PLAYER_CH_CVT_EN=y` + `AUDIO_SIMPLE_PLAYER_CH_CVT_DEST=2`、`..._BIT_CVT_EN=n`；`FATFS_API_ENCODING_UTF_8=y` |
| KNX Service | `KNX_TPUART_CHIP_NCN5120` / `KNX_TPUART_CHIP_TPUART2`、`KNX_TPUART_UART_PORT`、`KNX_TPUART_TX/RX/SAVE_GPIO`、`KNX_PROG_BUTTON_GPIO`、`KNX_PROG_LED_GPIO`、`KNX_EEPROM_PATH` |
| UI Core | `UI_DISPLAY_ROTATION_0/90/180/270`（默认 180） |
| Bootloader | `BOOTLOADER_APP_ROLLBACK_ENABLE=y`（A/B 升级的新镜像先 `pending verify`，确认失败自动回滚，见第 12 节） |
| Wi-Fi | `WIFI_HOSTED_SSID`/`PASSWORD`（默认空，通过界面设置）、`WIFI_HOSTED_MAX_RETRY` |
| Bluetooth audio | `BT_AUDIO_DEVICE_NAME`（默认 `KNX_Panel_720`）、`BT_AUDIO_SCAN_ON_BOOT` |
| Font storage | `FONT_STORAGE_VERIFY_ON_BOOT`（开机会校验 W25Q128 字库 CRC32） |
| LVGL | `LV_USE_LOTTIE` / `LV_USE_THORVG` / `LV_USE_THORVG_INTERNAL` / `LV_USE_VECTOR_GRAPHIC`（`sdkconfig.defaults` 已打开，天气卡片动画用；改动 `LV_DRAW_THREAD_STACK_SIZE` 需 ≥ 32 KB）；软键盘拼音输入法：`LV_USE_IME_PINYIN=y`、`LV_IME_PINYIN_USE_K9_MODE=n`（只用 26 键）、`LV_IME_PINYIN_CAND_TEXT_NUM=6`、`LV_IME_PINYIN_USE_DEFAULT_DICT=n`（词库用 `ui_ime_pinyin_dict.c`） |

## 10. 日志与自检

串口（USB-Serial/JTAG，115200）开机日志示例：

```
I (12804) ui_core: LVGL task started, stack in PSRAM RAM
I (13444) knx_service: started: ... UART1 TX=50 RX=51 SAVE=52 online=0, task stack in PSRAM RAM
I (13876) board_es8389: ES8389 ready: I2C0 SDA=19 SCL=18, I2S MCLK=17 SCLK=16 LRCK=14 DSDIN=15, PA=GPIO20 (low = on, off)
I (13877) audio_manager: ready: local ES8389, PSRAM buffers (convert 2 x 32 KB, BT ring 64 KB), volume 70%, amplifier on
I (13884) touch_sound: touch sound: /audio/touch_click.wav, 100 ms, 4410 frames
I (13884) touch_sound: ready: on, volume 60% (sound task stack in PSRAM, TC8002D followed by the 静音 switch)
I (14071) haptic: DRV2605 ready: 偏心转子（ECM）, effect 0 (强烈点击), strength 60% (drive 90/150)
I (13885) mp3_player: MP3 player ready (ESP-GMF esp_audio_simple_player, tasks + buffers in PSRAM)
I (13985) app_main: Phase 3 boot complete, fw=1.0.0 touch=ready knx=offline
I (13985) app_main: heap: internal 307227 B free (largest block 262144 B), PSRAM 30682864 B free
I (14436) knx_service: self-test PASSED: ... PA=15.15.255 configured=0 online=0 KOs=0 EEPROM=32768 bytes
I (16030) board_es8389: DAC opened: 44100 Hz, 16 bit stereo, volume 60%, TC8002D on     <- 第一次发声（触控提示音或音乐）时打开 DAC，等 15 ms 再放开功放；之后 DAC 常驻静音
I (17748) wifi_hosted: co-processor: ESP32 (chip id 0x0000), ESP-Hosted 3.1.0
I (21416) app_main: heap after radios: internal 224035 B free (largest 184320 B), PSRAM 30609868 B free
I (24780) weather: position name: 北京市西城区
I (27752) weather: weather updated for 北京市西城区 (39.933, 116.333): -1.4 C, feels -6.4 C, 32 %, wind
    2.5 m/s from 16 deg, code 3, 今天天气阴, today -6.4..4.6 C (yesterday max 1.7 C), UV 2.5, PM2.5 275.7 (ok)
I (29150) sd_card: SD card mounted at /sdcard: "SD32G   " 29784 MB (29700 MB free), SDMMC slot 0, 4-bit CLK=GPIO43 CMD=GPIO44 D0..D3=GPIO39..42, 8000 kHz
```

* `knx_service: self-test`：DPT 编解码往返 + 栈/平台状态；`device_model: ... self-test`：XML 模型与 ETS 参数自检。

### AI 对话（串口，ESP-Claw Phase 2）

串口控制台（`components/claw_adapter/claw_console.c`）开机就绪，直接输入中文回车即可发给 Agent；详细说明见
`docs/esp_claw/05_phase2_agent_chat.md`。

```
/preset deepseek        # 或 dashscope / openai / moonshot；也可 /llm <backend> <url> <model>
/key sk-xxxx...         # 存 NVS（命名空间 claw_llm / 记录 cfg_llm）并立刻生效，日志只显示 sk-***cdef
/auth bearer            # DeepSeek 这类服务商要 Bearer 认证，留空则请求不带认证头
你好，请用一句话介绍你自己
/llmets [apply]         # 看 ETS 通用页「AI 大模型设置」的参数（apply = 立刻按它更新）
/knx                    # Phase 3：设备注册表（房间/类型/可写字段）+ 组对象表 + 工具数
/knxcall knx.light.on {"device":"客厅灯"}   # 不经过 LLM 直调一个 KNX 工具，打印结果 JSON
/skills                 # Agent 能看到的技能目录（knx_control 等）
/voice                  # Phase 4：语音助手状态（running / wake-word / 设置，Key 脱敏）
/voice on|off           # 开关语音助手（存 NVS；唤醒词「你好小智」+ 12 条离线固定命令）
/voice cmd 打开灯       # 走一次离线固定命令（不联网）→ knx.light.on
/voice say 你好         # 在线 TTS 试播；/voice rec 3000 = 麦克风电平 + 在线 ASR；/voice ask 你好 = 完整语音轮次
/audio [click|play|stop]  # 音频通道状态；播一次触摸音 / 播 MP3 / 停止（codec 在语音↔音乐↔触摸音之间的交接自检）
/status  /new  /stop  /llm  /net [host]  /netloop [host] [n]  /dns [ip]  /tls [host]  /help
```

Phase 3 的 KNX 控制（PDF §7/§14）用一句话就能验证：

```
把灯打开                # Agent 激活 knx_control 技能 → lua_exec → require("knx") → knx.light.on{...}
```

设备名来自 ETS（`通用`/功能页里安装商填的通道描述）；设备没被 ETS 编程时工具照常执行，
结果里 `sent:false` + `note` 说明只落了本地（`knx_service_configured()` 为假时 `knx_go_write()` 不会发总线），
详见 `docs/esp_claw/06_phase3_knx_capability.md`。

Phase 4 的语音（PDF §9/§14）：唤醒词「你好小智」+ 中文固定命令在 ESP-SR 里本地跑（断网可用），说完一句才走在线 ASR → Agent → 在线 TTS。**唤醒词默认开着**（ETS「通用」页 **语音设置** 的 `Voice_assistant_enable` 默认 1，用 `/voice off` 才关；ApplicationVersion 9），所以直接对着面板说「你好小智」就行。面板只有一个 codec：语音 16 kHz 监听期间，**MP3 和触摸音要播时语音自动让出 codec、播完自动交回**（`/audio click` / `/audio play` 可单独验证）。DeepSeek 没有 `/audio/*` 接口（实测 404），在线 ASR/TTS 需要在「语音设置」里填支持音频的服务商地址；唤醒、AFE、离线命令、麦克风采集、Agent 中文对话、回复→TTS 链路已实测通过，详见 `docs/esp_claw/07_phase4_voice.md`。
```

用 ETS 配 LLM 就不用敲上面三条命令：在 ETS 工程的「通用」页选 **AI 大模型服务商**、填 **AI 大模型 API Key**
（可选模型名 / 接口地址）→ 下载参数到设备，重启后开机日志会打
`claw LLM from ETS parameters: provider=0 (DeepSeek) key=sk-***32ce model=deepseek-chat url=https://api.deepseek.com/v1`。

* Key 用官方 `SETTINGS_SECRET` 脱敏：`/llm` 里是 `"********"`，日志里是 `sk-***cdef`，源码里没有 Key。
* 网络要看的时候：开机日志里 `wifi_hosted: DNS: main 223.5.5.5, backup 114.114.114.114, fallback
  192.168.1.1 (DHCP handed out 192.168.1.1)` 和 `link: RSSI -47 dBm, channel 12`；`/netloop` 连续解析看
  抖动，`/dns <ip>` 临时换主 DNS 做对照（`docs/esp_claw/05_phase2_agent_chat.md` §3.1）。
* 回答是流式的（`emit_output_deltas`，`OUTPUT_DELTA` → `CLAW_EVENT_TEXT_DELTA`，控制台逐段打印 `AI> …`）。
* 流断了（`CLOSED`）会由内部 RAM 的 `claw_recover` 任务自动重建会话；`/stop` 走 `agent_host_session_interrupt`。
* **日志开关（`components/panel_log`，设置面板 → 日志）**：
  * **串口日志**（默认开）：关掉后 USB 串口一条都不再输出（量产用）。开机到装钩子前的 ROM 日志除外。
  * **本地日志**（默认关）：打开后日志先格式化进 PSRAM 的 32 KB 环形缓冲（`panel_log: ready: ... 32 KB PSRAM buffer`），
    `panel_log` 任务每 500 ms 追加写入 `/sdcard/log/panel_N.log`（没有 `log` 目录时自动建）；
    单文件到 1 MB 换下一个，`panel_1.log`..`panel_8.log` 循环复用（最多占 8 MB），重启后接着写最新那个文件；
    没插卡 / 卡被弹出时不写（数据留在缓冲里，满了整行丢弃并在文件开头记一条 `... bytes of log dropped`）；
    卡被拔掉时下一次写入失败即关闭文件，重新插卡后自动继续。
  * 两个开关都存 NVS（`panel/log_sd`、`panel/log_uart`），关掉串口日志前先打印 `panel_log: serial log off`。
  * 过滤掉 Bluedroid 的一条刷屏日志 `BT_L2CAP: l2cab is_cong_cback_context`（A2DP 播放时 L2CAP 每解一次拥塞就打一条：AVDT 在拥塞回调里塞包、L2CAP 拒绝发送，数据在下一次 TX-complete 再走，无害；每秒约 10 条会刷满串口和 SD 日志），其它 BT_L2CAP 错误照常输出。
* `heap ...`：内部 RAM / PSRAM 余量与最大连续块（判断是否有人把大块内存放在内部 RAM）。
* 常见日志含义：`no KNX EEPROM image ... starting with blank memory`（首次运行，ETS 需编程）；
  `co-processor parked (EN=GPIO27 low)`（协处理器关断，正常）；`A2DP profile ready`（蓝牙可连接）；
  `sd_card: SD card not responding ..., trying again in 15 s (attempt 1 of 3)`（卡槽里没卡或卡不响应，驱动日志已静音，
  插卡后自动挂载并打印 `SD card mounted`；3 次失败后卡槽保持断电直到拔插或点「文件夹」；`sd_card: SD card readable at the SD level but no FAT filesystem`（卡能读但 FAT 损坏或被格式化成 exFAT，需要在电脑上重新格式化为 FAT32））；`sd_card: SD card unmounted (socket power off)`（弹出，断电前先把信号线拉低）。
* SD 卡使用说明：把 MP3 放在卡的 `/mp3` 目录（或根目录）即可，UTF-8 文件名与中文 ID3 标签可正常显示；
  音乐卡片上的输出条可切换本机扬声器 / 蓝牙音箱（需先连上蓝牙音箱）。

## 11. 相关文档

* 仓库总览与硬件架构：[../README.md](../README.md)
* 协处理器固件、接线、烧录与联调记录：[../ESP32-PICO-D4/ESP-Hosted/README.md](../ESP32-PICO-D4/ESP-Hosted/README.md)
* 字库与提示音资源说明：[resources/fs/README.txt](resources/fs/README.txt)
* ESP-Claw 集成：Phase 0 审计 [docs/esp_claw/00_phase0_audit.md](docs/esp_claw/00_phase0_audit.md)、接口映射
  [01_interface_map.md](docs/esp_claw/01_interface_map.md)、资源预算 [02_resource_budget.md](docs/esp_claw/02_resource_budget.md)、
  官方仓库核查 [03_espclaw_official_check.md](docs/esp_claw/03_espclaw_official_check.md)、Phase 2 对话
  [05_phase2_agent_chat.md](docs/esp_claw/05_phase2_agent_chat.md)、Phase 3 KNX 控制
  [06_phase3_knx_capability.md](docs/esp_claw/06_phase3_knx_capability.md)

## 12. 固件升级（A/B 双系统 OTA）

面板和协处理器都是 **A/B 双系统**（`ota_0` / `ota_1` + `otadata`，`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`），
升级失败不会变砖：

* 新固件写到**没在运行**的那个槽，写完 `esp_ota_set_boot_partition()` 切槽并重启；
* 新镜像第一次启动处于 `pending verify`，`app_main` 在 UI 起来后调 `ota_service_confirm_boot()` →
  `esp_ota_mark_app_valid_cancel_rollback()` 才算生效（协处理器侧同样在 `cp_main` 里确认，日志
  `cp_main: OTA image confirmed: ESP_OK`）；
* 如果新镜像起不来（或确认前就 crash / 复位），bootloader 下一次启动自动**回滚**到原来的槽
  （实测：把一启动就 `abort()` 的镜像装进 `ota_1`，面板复位后自动从 `ota_0` 启动，正常开机）。

界面：设置面板最下面新增「**固件升级**」卡片，两行入口 —— 「面板固件（ESP32-P4）」（显示当前
`FIRMWARE_VERSION`）和「协处理器固件（ESP32-PICO-D4）」（显示 `ESP-Hosted x.y.z`）。点进去是
`ui_ota.c` 的三段式弹窗：

1. **选文件**：列 SD 卡 `/firmware`（没有这个目录就从 `/sdcard` 开始）里的 `.bin`，可进子目录；
   选中后立刻用 `ota_service_check_file()` 校验，不是给这个目标的固件（芯片 id / app 描述符项目名不符）
   就在列表下方红字提示「这个固件不是给 ESP32-P4 的」；
2. **确认**：显示目标、文件名、文件内版本号，点「开始升级」；
3. **进度**：进度条 + 百分比 + 状态文字（`ota_service_message()`），升完自动重启（面板升级重启面板，
   协处理器升级会切它的槽并重启它，面板也重启一次重新建 SDIO 链路）。

约定：把 `build\knx_smart_panel_720.bin` 和 `ESP32-PICO-D4\ESP-Hosted\build\eh_cp_wifi_bt_audio.bin`
拷到 SD 卡的 `/firmware` 目录即可。**协处理器要传纯 app 镜像（`eh_cp_wifi_bt_audio.bin`），不能传
`merged-binary.bin`**（后者带 bootloader + 分区表，是串口烧写用的）。协处理器升级前必须先让协处理器
上电（开 Wi-Fi 或蓝牙），否则 `esp_hosted_cp_ota_begin()` 会失败并提示「协处理器无响应」。

任务放在 PSRAM（和 `lvgl` / `knx_stack` 一样，省内部 RAM）：`xTaskCreateWithCaps` 建的 `ota` 任务（12 KB
栈）只读 SD 卡、走 SDIO 发协处理器分片，全程不碰内部 flash，所以栈、任务参数和协处理器路径的读缓冲
（`eh_rpc_blob_take()` 会拷一份）都在 PSRAM —— **协处理器升级期间内部 RAM 占用为 0**。**只有面板镜像的
写 flash 走一个内部 RAM 的小任务 `ota_flash`（4 KB 栈 + 4 KB 内部 RAM 读缓冲）**：
`esp_ota_begin/write/end/set_boot_partition` 会关 flash cache，这时整片 PSRAM 都不可访问，PSRAM 栈的任务
调用它必触发 `esp_task_stack_is_sane_cache_disabled()` 断言（`spi_flash/cache_utils.c` 里那行 `assert`），
而且要写给 flash 驱动的指针本身也得在内部 RAM。两个任务退出时都会打栈水位（实测 `ota` 用 ~1.2 KB、
`ota_flash` 用 ~1.6 KB）。

写 flash 期间 PPA 取不到 PSRAM，正在进行的刷新会丢，所以 `ota_task` 起来后先等 `OTA_UI_SETTLE_MS`
（300 ms）让进度弹窗画完再开始擦写，`ui_ota.c` 的 `build()` 每次换页也会整层 `lv_obj_invalidate()` 重画。

设置面板「系统信息」里新增「启动分区」一行，显示当前运行的槽（`ota_0` / `ota_1`，后面标
「A/B 双系统」）。
