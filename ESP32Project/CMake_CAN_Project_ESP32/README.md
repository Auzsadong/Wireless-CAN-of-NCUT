# ESP32 P0/P1/P3 最小 BSP

目标模块为 ESP32-S3-WROOM-1-N16R8，ESP-IDF 固定为 **v6.1**，target 为 `esp32s3`。版本标签及提交号见 [`idf-version.lock`](idf-version.lock)。此版本与当前 EIM 安装环境一致，并以完整提交号锁定，不跟随浮动的 `latest`。

## 工程内容

- `health` 每 5 秒输出 firmware/IDF、uptime、reset reason、Flash/PSRAM 容量及 free/min heap、任务栈余量、SPI 状态和 P3 V1 协议统计。
- GPIO48 每 500 ms 翻转一次；原理图标注 LED active-high（GPIO→LED→1 kΩ→GND），实板可见性按 P0 报告记录。`idf.py menuconfig` 中 `Wireless CAN Box P0/P1/P3` 菜单可配置 GPIO 与 P3 电气验证互锁。
- P3/L3 软件层实现 SPI Protocol V1 显式小端编解码、CRC32/ISO-HDLC（查表）、HELLO/PING、会话/序号/ACK 语义和 **4096 条**有界 CAN 记录队列。READY/NOTIFY 采用无内部上下拉输入；GPIO10～13 只在电气验证互锁开启后才初始化为 SPI2 Slave。
- 当前事务为 **4096 B**，单包最多 **169 条**记录；`CONFIG_APP_SPI_TRANSACTION_BYTES=4096`。21 MHz 链路 30 min 长测 50,699.7 条/s / 1.217 MB/s，`dispatch_drop=0`（见根目录 `docs/CAN_SPI_E2E_20261023.md`）。
- `record_sink` 在 SPI 链路启动后持续消费 `spi_link_receive_record()`，统计总记录、每通道记录、时间戳回退和队列高水位；对测试帧按 16 位序号 + 16 位 run id 检查缺口/重复/模式错误，STM32 重启后自动重置期望序号。每 5 秒有变化时输出 `sink:` 日志。正式镜像默认启用；P4.1 旁路到网页，P4.2 优先写 SD，SD 积压时跳过网页。
- `CONFIG_APP_P3_ELECTRICAL_VALIDATED` 和 `CONFIG_APP_READY_ASSERT_ENABLE` 已在 `sdkconfig.defaults` 中打开（板级线序/波形已确认）；互锁关闭时不初始化 SPI2、不建立 SPI 事务任务，GPIO9 READY 保持高阻。GPIO14 NOTIFY 保持输入。
- `CONFIG_APP_PROTOCOL_SELFTEST` 默认关闭；仅启用时在启动阶段运行离线协议软件向量，不初始化 SPI，也不会打开电气互锁。
- GPIO18 是 TPS22918 高有效 SD 电源使能，原理图有 10 kΩ 下拉；P4.2 已启用输出（启动低、挂载时高）。GPIO17 原理图有 10 kΩ 上拉，但卡座检测触点状态未展开，固件保留未知极性并只报 raw 电平。
- 看门狗启用 10 秒超时，监视两个 idle task；LED 与 health task 在持续工作时喂狗。SPI receiver 阻塞等待外部 Master，因此不单独订阅任务看门狗；idle task 监视仍用于检测 CPU 被占满。TWDT panic 默认关闭。
- `sdkconfig.defaults` 为 ESP32-S3-WROOM-1-N16R8 配置 16 MB Quad Flash、8 MB Octal PSRAM 和原生 USB Serial/JTAG 控制台；esptool 与启动日志已确认 Flash 16 MB、PSRAM 8 MB。

## 工具链

本工程不携带 ESP-IDF 或编译器。当前工作站通过 Espressif Installation Manager (EIM) 3.0 安装了 ESP-IDF v6.1；IDF 路径为 `C:\esp\v6.1\esp-idf`，工具目录为 `C:\Espressif\tools`。已记录 Python、Xtensa GCC、esptool、CMake 和 Ninja 版本，详见 [`idf-version.lock`](idf-version.lock)。

固定来源：Espressif `espressif/esp-idf` 仓库 tag `v6.1`，提交 `fff9895c82d744c7237be8847347bdd1b07c6643`。不要使用 `master` 或浮动的版本别名。

## 构建、烧录、监视

推荐使用仓库根目录的脚本，它会同时处理 STM32 与 ESP32 的本机工具链：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File ..\..\tools\local-firmware.ps1 -Target Both -Flash -EspPort COM7
```

只构建/烧录 ESP32 时：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File ..\..\tools\local-firmware.ps1 -Target ESP32 -Flash -EspPort COM7
```

也可在 ESP-IDF v6.1 PowerShell 环境中从本目录执行：

```powershell
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash
idf.py -p COMx monitor
```

将 `COMx` 换成设备管理器中实际的 USB Serial/JTAG 端口（本机当前为 COM7）。P0 最终镜像 SHA-256 见 `../TEST_RESULTS/P0_BASELINE.md`；P1 镜像与实测状态见 `../TEST_RESULTS/P1_BASELINE.md`；CAN→SPI→ESP32 闭环见 `../../docs/CAN_SPI_E2E_20261023.md`。

下载模式步骤：按住 BOOT（GPIO0），按下再释放 RESET/EN，然后释放 BOOT；确认 ROM 下载设备枚举后执行烧录。正常应用启动测试时不按 BOOT，只对 EN/RESET 复位或断电冷启动。分别保留下载模式和普通应用模式的日志。

## P0 实测边界

P0/P1 证据见 `../TEST_RESULTS/P0_BASELINE.md`、`../TEST_RESULTS/P1_BASELINE.md`。P3 协议实现及构建证据见 `../TEST_RESULTS/P3_L0_L1_BASELINE.md`。当前 READY/NOTIFY 电平和现场线序尚未实测，故 P3 硬件互锁保持关闭；不能把编解码或 host 检查写成 SPI 硬件回环/1000 事务通过。
