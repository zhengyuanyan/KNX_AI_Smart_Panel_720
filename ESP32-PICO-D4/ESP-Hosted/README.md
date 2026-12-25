# ESP32-PICO-D4 ESP-Hosted 协处理器固件

ESP32-PICO-D4（CP210x USB-UART，换 USB 口后可能是 COM11 / COM13 / COM14 / COM15）作为
ESP32-P4（COM6）的**无线协处理器**，通过 **SDIO** 运行 ESP-Hosted（`espressif/esp_hosted`
3.1.0，coprocessor 模式）：

* **Wi-Fi** 以 hosted Wi-Fi 的形式交给 ESP32-P4（标准 `esp_wifi` / `esp_netif` API）；
* **蓝牙控制器**（Classic + BLE）以 hosted BT（HCI over VHCI）交给 ESP32-P4，蓝牙协议栈
  （Bluedroid + A2DP Source + 测试旋律）跑在 ESP32-P4 上，不在本芯片。

```
ESP32-P4 (host, KNX 智能面板)                      ESP32-PICO-D4 (coprocessor)
  wifi_hosted (Wi-Fi STA, 扫描/连接/NVS 凭据)      esp_hosted CP: feat_wifi + feat_bt
  bt_audio (Bluedroid + A2DP Source + 旋律)  ◄─SDIO─►  Wi-Fi 基带 + 蓝牙控制器
  KNX / LVGL UI                                     UART0 控制台: status / poweroff / help
```

电源：**ESP32-P4 的 GPIO27 接本芯片 EN**。P4 默认把 EN 拉低（本芯片保持关断），只有面板
设置里打开 **Wi-Fi** 或 **蓝牙** 开关时才拉高 EN、唤醒本芯片并建立 SDIO 链路；两个开关
都关掉后 P4 会 `esp_hosted_deinit()` 再把 EN 拉低。串口命令 `poweroff` 可让本芯片自己
进入 **deep sleep（≈10 µA）**，唤醒同样靠 P4 拉一次 EN。

## 1. 接线（与 sdkconfig / 代码一致）

| 信号 | ESP32-PICO-D4 | ESP32-P4 | 说明 |
| :--- | :---: | :---: | :--- |
| SDIO CLK | GPIO14 | GPIO33 | ESP32 SDIO slave 固定引脚 |
| SDIO CMD | GPIO15 | GPIO30 | 外部 10K 上拉到 3.3V |
| SDIO D0 | GPIO2 | GPIO29 | 外部 10K 上拉到 3.3V |
| SDIO D1 | GPIO4 | GPIO28 | 外部 10K 上拉到 3.3V |
| SDIO D2 | GPIO12 | GPIO32 | 外部 10K 上拉到 3.3V（eFuse 已强制 VDD_SDIO=3.3V） |
| SDIO D3 | GPIO13 | GPIO31 | 外部 10K 上拉到 3.3V |
| EN / 复位 / 电源 | EN | GPIO27 | P4 控制：低 = 关断，高/脉冲 = 上电唤醒 |
| WAKEUP | GPIO25（10K 下拉） | GPIO34 | Host power-save 唤醒线（当前两端都未启用） |

4 位 SDIO；主机时钟 20 MHz（`CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ=20000`）。

## 2. 固件结构（本芯片）

| 文件 | 作用 |
| :--- | :--- |
| `main/main.c` | NVS 初始化、串口控制台（`status` / `poweroff` / `help`）、开机复位原因日志；ESP-Hosted CP 由 constructor 在 `app_main()` 之前自动初始化；**A/B 升级**：打印 `running partition: ota_0/ota_1` 后调用 `esp_ota_mark_app_valid_cancel_rollback()` 确认镜像 |
| `main/Kconfig.projbuild` | `CP_CONSOLE_HELP_ONLY` |
| `sdkconfig.defaults` | ESP-Hosted CP：`CP_FEAT_WIFI=y`、`CP_FEAT_BT=y`、`CP_BT_ENABLED=y`、`CP_FEAT_BT_HCI_VHCI=y`、`CP_FEAT_BT_AUTO_INIT=y`、`BT_ENABLED=y`、`BT_CONTROLLER_ONLY=y`、coex；`BOOTLOADER_APP_ROLLBACK_ENABLE=y`（A/B 回滚） |
| `sdkconfig.defaults.esp32` | ESP32 目标：240 MHz、Wi-Fi 缓冲、`BTDM_CTRL_MODE_BTDM=y`、`BTDM_CTRL_HCI_MODE_VHCI=y`、Wi-Fi 核 1 / BT 核 0、IRAM 优化 |
| `partitions.csv` | 4 MB flash：nvs 0x9000/24K、phy_init 0xf000/4K、otadata 0x10000/8K、**ota_0 0x20000/0x1f0000（1.94 MB）、ota_1 0x210000/0x1f0000**（A/B 双系统；app 现在约 0x11ca20，剩余 43 %） |

> 老版本里跑在本芯片的 Bluedroid + A2DP Source + 测试旋律已经搬到 ESP32-P4 的
> `ESP32P4/components/bt_audio/`（hosted BT：`esp_hosted_bt_host_stack_setup()` + Bluedroid）。

## 3. 编译

```powershell
cd ESP32-PICO-D4\ESP-Hosted
. ..\..\ESP32P4\idf_env.ps1          # 激活 ESP-IDF v6.1.1
$env:IDF_COMPONENT_CACHE_PATH='C:\idfcache'   # 组件管理器缓存用短路径（Windows 260 字符限制）
idf.py build
idf.py merge-bin                     # 生成 build\merged-binary.bin（bootloader+分区表+app）
```

## 4. 烧录

不同 USB-UART 板子表现不同，两种都记录一下：

* **自动下载（可用）**：`python -m esptool -p COMxx -b 115200 write-flash 0x0 build\merged-binary.bin`
  （DTR/RTS 接了 EN/GPIO0 的板子，如 COM13 那块）。
* **手动下载**：按住 **BOOT** → 按一下**复位键** → 松开 BOOT，然后
  `python -m esptool -p COMxx -b 115200 --before no-reset --after no-reset write-flash 0x0 build\merged-binary.bin`，
  烧完按一下**复位键**启动（COM15 那块）。

注意：
* `merged-binary.bin` = bootloader + **新的 A/B 分区表 / otadata** + app（烧到 0x0 会把启动槽重置成 `ota_0`）。
  日常升级不用串口，走面板「设置 → 固件升级」（见第 8 节）；
* 波特率用 115200 最稳（460800 在部分板子上报 `Invalid head of packet`）；
* 串口监视器会独占 COM 口，先关掉；
* **必须人工进下载模式**：这块板的 USB-UART（FT232，COM15）没有把 DTR/RTS 接到 EN/GPIO0，所以
  `idf.py -p COM15 flash`（`--before default-reset`）进不去；要先用下面的 esptool 命令起好（它会一直
  `Connecting...`），再按 **BOOT + 点 RESET**。也可以加 `--connect-attempts 0` 让 esptool 一直等；
* **GPIO2 必须是低电平**：ESP32 进串口下载模式要求复位沿上 GPIO0 和 **GPIO2** 都为低，而 GPIO2 就是
  SDIO D0（P4 的 GPIO29），板上还有上拉。面板上跑着的 P4 固件在 SDIO 建链失败后会**保持协处理器上电并把
  这条线拉低**（`cp_hold_for_flashing()`，日志里会打印提示），所以只要 P4 已经跑过建链失败（开机 20 s 左右日志里出现 did not answer），
  直接按 BOOT + RESET 就能烧；如果 D0 上有外部上拉而 P4 没在拉低，需要自己把它接地或串 10 k 下拉；
* 若面板已经连着 P4 且 P4 正在运行，**EN(GPIO27) 被 P4 拉低时本芯片处于复位**，串口无输出属正常
  ——先在面板设置里打开 Wi-Fi/蓝牙开关把它唤醒（或者让 P4 建链失败，它会把 EN 释放并拉低 GPIO2）。

## 5. 串口控制台（115200 8N1）

```
cp> help
  status    free heap
  poweroff  enter deep sleep (~10 uA); the host wakes this chip by pulsing its EN pin
  help      this help
cp> status
free heap  : 71xxx bytes
cp> poweroff
powering down (console command): deep sleep, wake = host EN reset
```

启动第一行日志是复位原因（`cp_main: reset reason: ...`），用于区分正常 EN 脉冲上电、
看门狗、panic 和 `brownout (power supply too weak)`。本芯片启动后正常还会看到：

```
ehcp_core: ESP-Hosted Firmware version :: EH-3.1.0 / Transport used :: SDIO only
ehcp_bt: BT feature extension init ok
cp_main: ESP32-PICO-D4 co-processor starting: Wi-Fi + Bluetooth controller for the ESP32-P4
```

## 6. ESP32-P4 侧（主机）

* `ESP32P4/components/wifi_hosted/`：协处理器电源管理（EN=GPIO27）+ Wi-Fi（扫描列表、
  SSID/密码存 NVS、连接/重连）+ `UI_EVENT_WIFI_STATUS` / `UI_EVENT_WIFI_SCAN_DONE` 事件；
  * `wifi_hosted_init()`：开机只把 EN 拉低（协处理器关断），**不** `esp_hosted_init()`；
  * `wifi_hosted_cp_acquire(WIFI_HOSTED_USER_WIFI | _BT)`：需要时 `esp_hosted_init()` +
    `esp_hosted_connect_to_slave()`（hosted 自己复位 EN 并等 INIT）；
  * `wifi_hosted_cp_release()`：最后一个用户释放后 `esp_hosted_deinit()` + EN 拉低。
  * **协处理器自报信息**：链路建立后调 `esp_hosted_get_cp_info()` / `esp_hosted_get_coprocessor_fwversion()`
    拿到芯片（`idf_target` = `esp32` → 显示 `ESP32`，chip id 0x0000）和 ESP-Hosted 从机固件版本
    （`3.1.0`），存 NVS `cp_info` 并缓存到 RAM；`wifi_hosted_cp_info()` 供设置页读取（协处理器断电时
    仍能显示上次读到值）。设置页「系统信息」新增两行：`协处理器` = `ESP32-PICO-D4 · ESP32`、
    `协处理器固件` = `ESP-Hosted 3.1.0`。
* `ESP32P4/components/bt_audio/`：hosted BT + Bluedroid + A2DP Source（`bt_audio.h`：
  `bt_audio_init/deinit/start/scan/connect/disconnect/state_name/is_started/saved_enabled/restore/
  bond_count/bond/unpair`），连上后播放提示音（`tone.c`：W25Q128 上的 `/audio/tone.wav`，没有该文件时回退到内置测试旋律 `melody.c`）。
  * **开关状态存 NVS**（`bt_cfg/enabled`）：`bt_audio_init()` 写 1、`bt_audio_deinit()` 写 0；
    开机由 `main/app_main.c` 的 `radio_restore_task` 调 `bt_audio_restore()` 恢复。
  * **配对设备自动回连**：`bt_audio_start()` 先直接 paging 每个已配对设备（耳机/音箱配对后
    往往不再应答 inquiry 扫描），都连不上才退回扫描；扫描结果里出现已配对地址也会自动连接；
    意外断开会自动重连（最多 3 次），空闲时每 30 秒重试一次已配对设备（`断开` 后不重试）。
  * 等 `ESP_A2D_PROF_STATE_EVT`（A2DP profile ready）之后才发起连接，否则 `esp_a2d_source_connect`
    会返回 `ESP_ERR_INVALID_STATE`。
  * 已配对设备名称存 NVS（`bt_names`，key = 12 位十六进制地址；Bluedroid 只存链路密钥）。
* `ESP32P4/gui/ui_pages/ui_network.c`：设置页「网络」分区 —— Wi-Fi / 蓝牙开关、
  AP 列表弹窗、软键盘密码输入、蓝牙设备列表弹窗（「已配对设备」分组带「取消配对」按钮 +
  「附近设备」分组），状态文字中文（空闲/正在扫描/正在连接/已连接/正在播放…）。
* `ESP32P4/gui/ui_widgets/ui_status_bar.c` + `ui_nav.c`：标题栏右侧的 Wi-Fi / 蓝牙图标
  （自绘，因为内置字体没有这两个字形）；开关打开才显示，最后一个打开的排在最前（手机样式），
  状态用 `UI_EVENT_WIFI_STATUS`（bit0 开、bit1 已连接）和 `UI_EVENT_BT_STATUS`
  （bit0 开、bit1 已连接、bit2 播放中）通知。
* `ESP32P4/sdkconfig`：`CONFIG_ESP_HOSTED_HOST_FEAT_BT=y`、`CONFIG_BT_ENABLED=y`、
  `CONFIG_BT_CONTROLLER_DISABLED=y`、`CONFIG_BT_BLUEDROID_ENABLED=y`、`CONFIG_BT_CLASSIC_ENABLED=y`、
  `CONFIG_BT_A2DP_ENABLE=y`、`CONFIG_BT_AVRCP_ENABLED=y`、`# CONFIG_BT_BLE_ENABLED is not set`、
  `# CONFIG_ESP_HOSTED_AUTO_CALL_INIT_BEFORE_APP_MAIN is not set`（开机不碰协处理器）。

## 7. 联调记录

* 面板打开 Wi-Fi 开关：P4 日志 `wifi_hosted: powering up the ESP32-PICO-D4 co-processor (EN=GPIO27)`
  → `co-processor link up` → `wifi_hosted: scan finished: 20 access point(s)`；选 AP、软键盘输密码后
  `connected to "<ssid>", got IP ...`。
* 面板打开蓝牙开关：`bt_audio: discovery finished: 1 device(s)` → 选设备后
  `A2DP connected` → `AVDTP ready, starting media ...` → `streaming test melody (mono, 44.1 kHz)`，音箱出声。
* 断电/重启后自动恢复（实测 5 次复位）：
  `wifi_hosted: Wi-Fi station started, connecting to "<ssid>"` → `app_main: Wi-Fi restored from the last session: ESP_OK`
  → `connected to "<ssid>", got IP 192.168.1.107`；`bt_audio: A2DP profile ready` →
  `paired device list: 1 device(s)` → `trying paired device ac:40:1e:b5:0e:23 (1/1)` →
  `A2DP connected` → `streaming test melody`。
* 老版本（本芯片本地跑 A2DP 时）踩过的坑：`fgets()` 只认 `\n` 导致串口命令无响应（已改逐字节
  `fgetc` + CR/LF + 回显）；`ESP_A2D_CONNECTION_STATE_EVT == 0` 与内部事件号冲突（现内部事件 ≥ 0xff00）。

## 8. A/B 双系统与无线升级（OTA）

本芯片改成 **A/B 双系统**（`partitions.csv` 里 `otadata` + `ota_0` / `ota_1` 各 1.94 MB，
`sdkconfig.defaults` 打开 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`），由 ESP32-P4 通过 ESP-Hosted 的
**CP OTA RPC** 升级，不再需要插串口：

* `cp_main` 启动时打印 `running partition: ota_0 (offset 0x20000)` / `ota_1 (offset 0x210000)`，
  随后 `esp_ota_mark_app_valid_cancel_rollback()`（`OTA image confirmed: ESP_OK`）；
* 主机侧（`ESP32P4/components/ota_service`）把 `eh_cp_wifi_bt_audio.bin`（**纯 app 镜像**）用
  `esp_hosted_cp_ota_begin/write/end` 按最大分片（SDIO 下 `EH_HOST_CP_OTA_CHUNK_MAX`）发过来，从机侧
  `req_ota_begin_handler()` 用 `esp_ota_get_next_update_partition()` + `esp_ota_begin(OTA_WITH_SEQUENTIAL_WRITES)`
  写进**另一个**槽，`req_ota_end_handler()` 里 `esp_ota_end()` + `esp_ota_set_boot_partition()`，最后
  `esp_hosted_cp_ota_activate()` 触发从机重启进新槽（约 500 ms）；
* 新固件第一次启动若没能确认（起不来 / 崩溃），bootloader 下一次复位自动回滚到旧槽，烧坏不会变砖；
* 主机侧要求 `CONFIG_ESP_HOSTED_HOST_FEAT_OTA=y` + `CONFIG_ESP_HOSTED_HOST_FEAT_OTA_READY=y`，
  从机侧 `CONFIG_ESP_HOSTED_CP_FEAT_SYSTEM=y`（本工程都已打开）；
* 第一次给老固件（factory 单系统）换成分区表还是得走一次串口烧 `merged-binary.bin`（见第 4 节），
  之后就可以只用面板「设置 → 固件升级 → 协处理器固件」升级了。

## 9. LVGL / KNX 任务栈放在 PSRAM

P4 的内部 SRAM 要留给 DMA 缓冲和 flash cache 友好的分配，所以两个大户的任务栈搬到 PSRAM：

* `gui/ui_core/ui_core.c`：`xTaskCreatePinnedToCoreWithCaps(lvgl_task, "lvgl", 12288, …, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)`，
  失败才回退内部 RAM。
* `components/knx_service/src/knx_service.cpp`：`xTaskCreateWithCaps(knxTask, "knx_stack", 8192, …)`，
  自删用 `vTaskDeleteWithCaps(nullptr)`（否则栈内存泄漏）。
* 需要 `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y`（本工程已开）。TCB 始终在内部 RAM（IDF 保证）。

**注意点：PSRAM 栈任务不能触发主 flash 访问。** 主 flash（NVS、内部 LittleFS 分区）读写时 flash cache 被关闭，
此时整片 PSRAM 都不可访问，IDF 会在 `spi_flash_disable_interrupts_caches_and_other_cpu()` 里
`assert(esp_task_stack_is_sane_cache_disabled())` 直接 panic（本工程断言等级为 2 = 全开）。
所以这两个任务里的主 flash 操作都改由内部 RAM 栈的小任务代理，PSRAM 数据用内部 RAM 缓冲中转：

| 触发点 | 代理任务 | 位置 |
| --- | --- | --- |
| 熄屏时间存 NVS（`screen_timeout_save()`） | `ui_nvs`（`xTaskNotifyGive` 唤醒） | `ui_core.c` |
| KNX EEPROM 镜像读/写（`/littlefs/knx_eeprom.bin`） | `knx_flash`（临时任务，4 KB 内部缓冲按块拷贝） | `knx_service/src/esp_idf_platform.cpp` |
| 蓝牙配对名字 NVS 读写 | 蓝牙应用任务（`APP_EVT_UNPAIR` / `APP_EVT_BOND_NAMES` 事件），UI 只读 RAM 缓存 | `bt_audio/bt_a2dp_source.c` |

Wi-Fi / 蓝牙开关的实际操作本来就在 `ui_network.c` 的 `net_job` 任务（内部 RAM 栈）里跑，
`knx_service_set_prog_mode()` 等 UI 调用的接口只读写 RAM；W25Q128（外部字体盘）在 SPI2 上，
`esp_flash_*` 只取总线锁、不关 cache，LVGL 直接读字体是安全的。

实测（COM6 日志）：

```
I (12818) ui_core: LVGL task started, stack in PSRAM RAM
I (13442) knx_service: started: ... online=0, task stack in PSRAM RAM
I (13545) app_main: heap: internal 364335 B free (largest block 319488 B), PSRAM 30745904 B free
I (13336) knx_platform: KNX EEPROM image /littlefs/knx_eeprom.bin loaded (32768 bytes)   # 重启后回读
```

设置页「系统信息」新增 `LVGL/KNX 任务栈` 一行（`ui_core_lvgl_stack_in_psram()` /
`knx_service_stack_in_psram()`，值来自两个任务里对局部变量取地址后的 `esp_ptr_external_ram()`），
正常显示 `LVGL PSRAM · KNX PSRAM`。

**内部 RAM 余量的构成**（读设置页"内部 RAM 有多少"时的解释）：

| 时刻 | 内部 RAM 空闲 | PSRAM 空闲 |
| --- | --- | --- |
| 开机完成（`Phase 3 boot complete`） | ≈ 363 KB（最大连续块 312 KB） | 30.99 MB（29.6 MiB） |
| Wi-Fi + 蓝牙恢复后（`heap after radios`） | ≈ 288 KB（最大连续块 240 KB） | 30.93 MB |

* 掉的那 ~75 KB 是 Bluedroid 主机栈 + esp_wifi_remote/netif/lwip 的缓冲（这些只能放内部 RAM）。
* 两个任务栈在 PSRAM，合计给内部 RAM 省了 12 KB + 8 KB = 20 KB。
* LVGL 的控件/样式/绘制层走自定义分配器放 PSRAM（`ESP32P4/gui/ui_core/lv_mem_psram.c`），
  内部 RAM 里只剩 DMA 需要的小块：2 × 24 行 RGB565 draw buffer = 69 KB（渲染比放 PSRAM 快十几倍，
  见 `ESP32P4/README.md` 的"渲染性能"一节）。
* `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=16384`：小于 16 KB 的普通 `malloc` 仍然落在内部 RAM，
  但 240 KB 的最大连续块足够用。