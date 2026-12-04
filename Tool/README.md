# Tool 脚本说明

```text
Tool/
├─ env/set-idf-system-env.ps1      环境配置
├─ firmware/local-firmware.ps1     STM32 / ESP32 构建与烧录
└─ test/wcan_stress.py             上位机协议 / 压力测试
```

另：`PC_upper/启动PC_upper.bat`（启动 PC 上位机）、`MobileApp/wcan_mobile/android/gradlew.bat`（Gradle 包装器）属于各自子工程，保留原位。

## env/set-idf-system-env.ps1

**作用**：把 ESP-IDF 路径写入系统环境变量（`IDF_PATH=C:\esp\v6.1\esp-idf`、`IDF_TOOLS_PATH=C:\Espressif\tools`、`IDF_PYTHON_ENV_PATH=C:\Espressif\tools\python\v6.1\venv`），并回读校验。目录不存在则报错。

**使用**（需管理员 PowerShell，仅首次配置环境时运行）：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Tool/env/set-idf-system-env.ps1
```

## firmware/local-firmware.ps1

**作用**：一键构建（并可选烧录）STM32 与 ESP32 固件。STM32 用 STM32CubeCLT 的 CMake+Ninja，输出 `STM32Project/CMake_CAN_Project/build/codex-local`，经 SWD 烧录；ESP32 用 ESP-IDF v6.1，输出 `ESP32Project/CMake_CAN_Project_ESP32/build/codex-local`。

**前提**：已安装 `C:\ST\STM32CubeCLT_1.21.0`、`C:\Espressif`、`C:\esp\v6.1`；烧 STM32 需 ST-Link。

| 参数 | 说明 | 默认 |
|---|---|---|
| `-Target` | `Both` / `STM32` / `ESP32` | `Both` |
| `-Flash` | 构建后烧录（烧 ESP32 必须配 `-EspPort`） | 关 |
| `-EspPort` | ESP32 串口，如 `COM7` | - |
| `-CanTestMode` | `Off` / `Internal` / `Bus` / `Burst`（STM32 CAN 测试发送源，正式镜像必须 Off） | `Off` |
| `-CanTestBitrate` | 测试波特率 125000/250000/500000/1000000 | `500000` |
| `-CanTestIntervalMs` | 测试发送间隔 ms | `10` |
| `-CanTestBurstCount` | Burst 模式每次帧数 | `4` |
| `-SpiPrescaler` | SPI1 分频 2…256（8 = 10.5 MHz，V1.1 默认；4 = 21 MHz） | `8` |
| `-SpiTestTransactions` | SPI 吞吐诊断笔数，0 关闭 | `0` |
| `-PseudoData` | ESP32 伪造数据测试开关 | 关 |

**示例**（在工程根目录执行）：

```powershell
# 正式镜像：双端构建并烧录
powershell -NoProfile -ExecutionPolicy Bypass -File Tool/firmware/local-firmware.ps1 -Target Both -Flash -EspPort COM7
# 仅 STM32，SPI 5.25 MHz
powershell -NoProfile -ExecutionPolicy Bypass -File Tool/firmware/local-firmware.ps1 -Target STM32 -Flash -SpiPrescaler 16
# CAN1→CAN2 物理回环测试
powershell -NoProfile -ExecutionPolicy Bypass -File Tool/firmware/local-firmware.ps1 -Target STM32 -Flash -CanTestMode Bus -CanTestBitrate 500000 -CanTestIntervalMs 1
```

测试结束后务必用默认参数（`-CanTestMode Off`）重新烧录正式镜像。

## test/wcan_stress.py

**作用**：通过 HTTP API 对 CAN 盒做双通道发送压力测试：批量发帧、轮询 ACK 结果、监控 SD 配额，可导出 CSV。仅用标准库（Python 3）。需要固件开启 `CONFIG_APP_AUTH_STRESS_BYPASS=y`（台架固件），或提供管理员密码。

| 参数 | 说明 | 默认 |
|---|---|---|
| `--host` / `--port` | 板子 IP / HTTP 端口（AP 模式为 `192.168.4.1`） | `10.155.241.135` / `80` |
| `--password` | 管理员密码（或环境变量 `WCAN_PASSWORD`） | 空 |
| `--rate` | 目标发送速率（帧/s） | 0 |
| `--seconds` | 运行时长 | 60 |
| `--fill-percent` | 持续发送直到 SD 配额达到该百分比 | 0 |
| `--batch` | 每批帧数 | 32 |
| `--bitrate` | 先设置 CAN 波特率，0 不设置 | 0 |
| `--csv` | 结果 CSV 路径 | 空 |
| `--poll-status` | 轮询每帧 ACK 状态 | 关 |

```powershell
python Tool/test/wcan_stress.py --host 192.168.4.1 --rate 1000 --seconds 60
python Tool/test/wcan_stress.py --host 192.168.4.1 --rate 3000 --fill-percent 70
python Tool/test/wcan_stress.py --host 192.168.4.1 --password secret --rate 500 --poll-status
```

完整参数以 `python Tool/test/wcan_stress.py -h` 为准。
