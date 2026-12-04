# 无线双路 CAN 盒 V1.0 软件开发计划

> 项目代号：2.4GCANPro / WirelessCANBox  
> 文档版本：V1.0 · 2026-10-23  
> 状态：**开发基线（待分阶段实测确认）**  
> 硬件依据：`SCH_Schematic1_2026-10-23.pdf`（单页原理图）  
> 适用对象：固件开发、PC 上位机开发、测试与后续 Codex 协作

---

## 0. 文档目的与原则

本计划用于统一无线双路 CAN 盒的软件目标、模块边界、硬件接口、通信协议、性能预算、测试方法和交付标准。后续代码实现、问题排查及阶段验收均以本文件为基础；如修改硬件引脚、通信格式或验收指标，应同步修改本文件并注明版本。

**基本原则：**

1. **接收优先：** STM32 的 CAN 接收中断不得因 SPI、Wi-Fi、TF 卡写入或上位机操作而阻塞。
2. **先稳定、再提速：** 先完成分层单元测试，再完成双路满载和全链路长测。
3. **默认只监听：** 实车接入默认 CAN 只监听模式。发帧必须由独立权限和显式操作开启。
4. **日志优先于显示：** Wi-Fi 或上位机变慢时，不能反向阻塞 CAN 中断；网络可降采样显示，原始日志需尽最大努力完整保存。
5. **丢失可证明：** 每一处队列、DMA、文件写入和网络交接都要提供统计计数；任何丢帧必须能定位到具体环节。
6. **指标分层：** 本文将 **硬件事实**、**理论上界**、**工程目标** 和 **实测结论** 分开描述；尚未测试的数据不得写作“已实现”。

## 1. 项目目标与范围

### 1.1 最终产品定位

面向车队现场检修的无线双路经典 CAN 诊断与记录终端，通过 Wi-Fi 连接电脑/手机，完成两路 CAN 报文监控、过滤、保存、导出及后期协议解析，减少检修时对有线 PC-CAN 连接的依赖。

### 1.2 V1.0 必须实现（Must Have）

- STM32F405RGT6 与 ESP32-S3-WROOM-1-N16R8 可稳定烧录、启动和独立复位。
- CAN1/CAN2 同时工作，支持经典 CAN 2.0 标准帧（11-bit ID）和扩展帧（29-bit ID），DLC 0～8。
- 两路 CAN 可独立配置波特率；具备只监听、正常收发、错误状态和接收过滤接口。
- STM32 产生单调时间戳，提供报文计数、错误计数和各级队列溢出统计。
- STM32 经 **SPI1 Master** 批量将数据交付 ESP32 **SPI2 Slave**，有包序号、校验和异常恢复机制。
- ESP32 建立 Wi-Fi AP，向 PC 提供可编程的实时二进制数据接口。
- TF 卡实现原始二进制日志、文件轮转、存储故障检测及离线导出。
- Python 调试工具能够展示双路 CAN 数据、统计信息并生成测试报告。
- 完成双路满载、模拟极限帧率、全链路长测和故障注入验收。

### 1.3 后续版本（Should / Could Have）

- V1.1：DBC 解码、过滤规则管理、图形化曲线、历史回放、日志索引。
- V1.1：STA 模式、自动重连、设备发现、Web 页面和正式 PySide6 上位机。
- V1.2：安全受控的无线远程 CAN 发送、发送队列和权限审计。
- 远期：数据压缩、OTA 升级、多设备同步、统一时间基准、远程诊断。

**不作为 V1.0 强制交付：** CAN FD、蓝牙通信、云平台、蜂窝网络、复杂 DBC 引擎以及不受限制的远程发帧。

## 2. 固定硬件条件与接口表

### 2.1 核心器件

| 模块 | 硬件 / 功能 | 软件定位 |
| --- | --- | --- |
| 主控 MCU | STM32F405RGT6 | 双路 bxCAN、时间戳、CAN Ring Buffer、SPI1 Master、状态统计 |
| 无线 MCU | ESP32-S3-WROOM-1-N16R8 | SPI2 Slave、Wi-Fi、TF 卡、数据分发与日志 |
| CAN 收发器 | TJA1051TK/3/1 × 2 | 经典 CAN 物理收发；软件需控制 CAN 控制器模式 |
| 外部存储 | TF 卡座 + SD 电源开关 | ESP32 SDMMC 4-bit + FatFs |
| USB | ESP32-S3 原生 USB Serial/JTAG 接口 | 烧录、日志、故障诊断；先验证应用启动时 USB 稳定性 |
| 状态指示 | STM32 / ESP32 的独立 LED | 显示运行、收发和故障状态 |

> 注：从原理图可确认上述网络连接，但实际器件装配情况、USB 供电切换、TF 卡和 CAN 终端匹配需通过 P0 实物测试确认。

### 2.2 STM32 引脚（以原理图为准）

| 引脚 | 原理图网络 / 功能 | 固件配置 |
| --- | --- | --- |
| PB8 | CAN_RXD1 | CAN1_RX，AF9 |
| PB9 | CAN_TXD1 | CAN1_TX，AF9 |
| PB5 | CAN_RXD2 | CAN2_RX，AF9 |
| PB6 | CAN_TXD2 | CAN2_TX，AF9 |
| PA5 | `SPI2_SCK` | **实际 SPI1_SCK，AF5** |
| PA7 | `SPI2_MOSI` | **实际 SPI1_MOSI，AF5** |
| PA6 | `SPI2_MISO` | **实际 SPI1_MISO，AF5** |
| PA4 | `SPI2_CS` | SPI1 片选，优先 GPIO 手动控制 |
| PB0 | `ESP_READY` | 输入，ESP32→STM32 握手 |
| PB1 | `STM_NOTIFY` | 输出，STM32→ESP32 数据待处理通知 |
| PC6 | STATUS_LED | GPIO 输出 |
| PC7 | CAN1_LED | GPIO 输出 |
| PC8 | CAN2_LED | GPIO 输出 |
| PC9 | FAULT_LED | GPIO 输出 |
| PA0 | VIN 检测分压后 ADC | ADC，校准及阈值后续确定 |
| PA13 / PA14 | SWDIO / SWCLK | 调试烧录 |
| PH0 / PH1 | 8 MHz HSE 晶振 | 外部高速时钟 |
| PC14 / PC15 | 32.768 kHz LSE 晶振 | 可选低速时钟 / RTC |

**重要：** 原理图中 STM32 PA4～PA7 的 `SPI2_*` 为网络名，不能据此调用 `SPI2` 外设；STM32 上应使用 **SPI1**。此处不是 PCB 重制需求。

### 2.3 ESP32-S3 引脚（以原理图为准）

| GPIO | 网络 / 用途 | 固件配置 |
| --- | --- | --- |
| GPIO9 | ESP_READY | 输出握手 |
| GPIO10 | SPI2_CS | SPI2 Slave 片选 |
| GPIO11 | SPI2_MOSI | SPI2 Slave 输入 |
| GPIO12 | SPI2_SCK | SPI2 Slave 时钟 |
| GPIO13 | SPI2_MISO | SPI2 Slave 输出 |
| GPIO14 | STM_NOTIFY | 输入握手 |
| GPIO4 | CLK | TF 卡 SDMMC_CLK |
| GPIO5 | CMD | TF 卡 SDMMC_CMD |
| GPIO6 | DAT0 | TF 卡 SDMMC_D0 |
| GPIO7 | DAT1 | TF 卡 SDMMC_D1 |
| GPIO15 | DAT2 | TF 卡 SDMMC_D2 |
| GPIO16 | DAT3 | TF 卡 SDMMC_D3 |
| GPIO17 | CARD_DETECT | TF 卡插卡检测 |
| GPIO18 | SD_PWR_EN | TF 卡供电开关 |
| GPIO1 | SD_STATUS_LED | GPIO 输出 |
| GPIO48 | ESP_STATUS_LED | GPIO 输出 |
| GPIO0 | ESP32_BOOT | 下载模式启动脚；不作为普通业务 GPIO |
| EN | ESP32_NRST | 硬件复位 |
| USB D+/D- | USB Serial/JTAG | 固件下载、日志与诊断 |

**SPI 线序与握手极性均需在 P0/P3 阶段用逻辑分析仪确认。** ESP32 侧选用 ESP-IDF 的通用 SPI Slave 驱动；DMA 缓冲区采用符合驱动要求的内存、长度和对齐方式。TF 卡 4-bit 引脚属于实际 PCB 接线，应通过 GPIO Matrix 配置，不直接使用示例工程默认引脚。

### 2.4 硬件约束清单

- 双 CAN 采用 **bxCAN**，不支持 CAN FD；CAN1/CAN2 共享过滤器资源，须正确设置 CAN2 起始过滤器组并初始化 CAN1 相关时钟。
- CAN 收发器 S 管脚电路需结合实板核对；**默认只监听**依赖 STM32 bxCAN 软件模式，不假定收发器存在可由 MCU 控制的独立静默脚。
- 原理图中的 CAN 终端匹配网络标识为 DNP option：实际装配和车端终端电阻须在外部测试前确认。
- CAN 接口未在本原理图中体现隔离器，不能按隔离式接口使用；车端共模、电源与接地条件在接实车前单独评估。
- ESP32 USB 反复枚举问题已定位：此前芯片尚未烧录应用程序；通过 BOOT（GPIO0）+ RESET 进入下载模式后可烧录。P0 仍需用已烧录的最小应用复测正常启动及 USB 稳定性，并保存串口日志。

## 3. 系统软件架构

```text
CAN1 ─ TJA1051 ─┐
                 ├── STM32F405 ── SPI1 Master + DMA ── ESP32-S3 SPI2 Slave
CAN2 ─ TJA1051 ─┘   │            ESP_READY / STM_NOTIFY      │
                     │                                         ├── Wi-Fi AP / WebSocket 或 TCP ── PC
                     ├── ISR 快速搬运 / 过滤                      ├── SDMMC 4-bit ── TF 日志
                     ├── 时间戳 / Ring Buffer                     └── 运行状态、错误统计与控制
                     └── 收发权限与错误恢复
```

**数据面与控制面分离：**

- **数据面：** CAN RX → STM32 Ring Buffer → SPI 批处理 → ESP32 分发 → TF 卡 / 无线网络。
- **控制面：** PC 命令 → ESP32 命令队列 → SPI 全双工返回方向 → STM32 参数配置或受控发帧。
- CAN 接收 ISR 不直接调用 SPI 驱动，更不直接访问网络或文件系统。
- ESP32 TF 写入任务与 Wi-Fi 发送任务分别使用队列，任意一方阻塞不得占用 SPI 接收队列的唯一工作线程。
- 网络无法发送时默认保存日志并累加 `net_drop_count` / `net_backpressure_count`；不能无限消耗 PSRAM。

### 3.1 开发框架

| 端 | 推荐技术栈 | 工具链 |
| --- | --- | --- |
| STM32 | C、STM32 HAL、必要处 LL、CMSIS | CLion + CMake + arm-none-eabi-gcc + OpenOCD |
| ESP32 | C、ESP-IDF、FreeRTOS、FatFs | ESP-IDF 官方工具链 + CMake / idf.py |
| PC 工具 | Python 3 | `socket`/WebSocket 客户端、CLI、PySide6（后续） |
| 版本控制 | Git | 每阶段单独提交、测试报告与固件标记 |

版本固定原则：新建工程时记录 STM32CubeF4/HAL、ESP-IDF、编译器和烧录器的**准确版本号**。ESP-IDF 稳定版按建立工程时可复现的版本锁定，不能自动追随 latest。

## 4. 极限吞吐量与缓存预算

### 4.1 理论值、定义及使用条件

- 两条独立经典 CAN：每路最大位速率 1,000,000 bit/s，合计总线位速率 2 Mbit/s。
- 经典数据帧，标准帧无位填充长度（含帧间隔）约 `47 + 8×DLC` bit；扩展帧约 `67 + 8×DLC` bit。
- 此长度不包含动态位填充、错误帧、重发、实际仲裁空闲和控制器软件开销；由此算得的是**理想帧率上界**。
- V1.0 原始日志建议使用 **24 B/帧** 的定长二进制记录（见 5.1）。

| 工况：双路均为 1 Mbps | 理论合计帧率 | CAN 有效载荷 | 24 B 日志产生速率 |
| --- | ---: | ---: | ---: |
| 标准帧，DLC=0 | 42,553 帧/s | 0 B/s | 1.021 MB/s |
| 标准帧，DLC=4 | 25,316 帧/s | 0.101 MB/s | 0.608 MB/s |
| 标准帧，DLC=8 | 18,018 帧/s | 0.144 MB/s | 0.432 MB/s |
| 扩展帧，DLC=0 | 29,851 帧/s | 0 B/s | 0.716 MB/s |
| 扩展帧，DLC=8 | 15,267 帧/s | 0.122 MB/s | 0.366 MB/s |

> MB/s、GB 均按十进制单位计算；最终日志速率还需加 SPI 封装、日志文件头、块填充和文件系统管理开销。上表不是实测数据。

**最苛刻的两类压力：**

1. **高帧率压力：** 标准帧 DLC=0 等短帧，理论上可逼近 42.6k 帧/s，对 CAN ISR、中断嵌套、入队、时间戳和协议封装要求最高。
2. **高有效数据压力：** DLC=8 且大量随机数据帧，对 CAN 有效载荷、上位机解析和持续记录完整性更有代表性。

另外建立 **45,000 条/s 的内部模拟记录注入** 用例，此工况不要求由真实 CAN 物理总线产生，用来压力验证 SPI/ESP32/文件系统流水线。

### 4.2 SPI 预算

STM32 侧先验证 10.5 MHz（84 MHz APB2 / 8），再验证 21 MHz（/4）；仅在稳定后考虑更高时钟。具体时钟以实际 RCC 配置为准。

| SPI 时钟 | 线速字节上限 | 1.021 MB/s 原始日志占线速（不含协议开销） |
| --- | ---: | ---: |
| 10.5 MHz | 1.3125 MB/s | 77.8% |
| 21 MHz | 2.625 MB/s | 38.9% |
| 42 MHz | 5.25 MB/s | 19.5% |

**工程目标：** 优先让 **21 MHz + 约 4 KiB 批量 SPI DMA** 在满载工况持续无协议丢包。实际吞吐必须按 payload/s、事务间隔、CS 间隙和握手等待统计，不能直接以 SCLK 频率代替应用层吞吐量。

### 4.3 内存预算

| 位置 | 初版建议 | 意义 / 限制 |
| --- | ---: | --- |
| STM32 CAN1 Ring | 1024 × 24 B = 24 KiB | CAN1 内存队列 |
| STM32 CAN2 Ring | 1024 × 24 B = 24 KiB | CAN2 内存队列 |
| STM32 SPI DMA | 按实际剩余 SRAM 分配，优先双缓冲 | 必须放在 DMA 可访问内存 |
| ESP32 SPI DMA | 2 × 4 KiB 起步 | 优先使用 DMA-capable 内存，满足对齐要求 |
| ESP32 日志缓冲 | 4 MiB PSRAM（目标） | 吸收 TF 写入停顿，需进行连续写入测试 |
| ESP32 Wi-Fi 缓冲 | 有界队列 | 网络停顿时不得无限膨胀 |

极限 1.021 MB/s 下，STM32 两路 48 KiB 队列总共只能覆盖约 **48 ms** 的堆积；4 MiB 日志缓冲约覆盖 **4.1 s**。这些是容量换算，**不是可靠运行时间保证**。STM32F405 的 CCM 内存不可按普通 DMA 内存使用，必须核对链接脚本及 DMA 地址归属。

### 4.4 日志空间预算

| 假设：双路 1 Mbps、24 B/帧、无位填充 | 24 h 原始记录量 |
| --- | ---: |
| 全部标准帧 DLC=8 | 约 37.37 GB |
| 全部标准帧 DLC=0 | 约 88.24 GB |

现阶段典型业务若两路合计约 2,000 帧/s，则日志约 48 kB/s、4.15 GB/天。实际业务模式、位填充、总线空闲、日志附加信息会改变该数值。

**储存目标：** TF 卡持续有效写入 ≥ **5 MB/s（待实测）**，并测量 99%/99.9% 写入延迟、最慢单次写入时长、队列最高水位。日志建议采用二进制原始记录 + 约 1 GiB 分卷；FAT32 单文件不得超过 4 GiB，128/256 GB 卡的文件系统格式需明确验证。

### 4.5 时间戳要求

- 基础实现：STM32 使用 32-bit 硬件定时器构建 **单调 64-bit、单位 1 μs** 时间基准（处理溢出）。
- 记录采样点：CAN FIFO 读出时捕获软件时间戳；它不等于 CAN 帧在物理总线的精准 SOF 时间，**时间戳中断延迟和抖动须测量并报告**。
- 两路 CAN 共用同一 STM32 时间基准；ESP32 与 PC 不直接重写原始相对时间戳。
- 设备实时时钟 / PC UTC 对时另存为元信息，避免将相对时间戳错误标为 UTC。

## 5. 数据协议草案（V1，待 P3 冻结）

### 5.1 单帧 `CanRecordV1`：固定 24 B

| 字段 | 字节数 | 说明 |
| --- | ---: | --- |
| `channel` | 1 | 1=CAN1，2=CAN2 |
| `frame_type` | 1 | 0=标准帧，1=扩展帧 |
| `flags` | 1 | RTR/错误/预留；位定义待冻结 |
| `dlc` | 1 | 0～8 |
| `can_id` | 4 | 标准/扩展 ID 统一用 uint32 |
| `timestamp_us` | 8 | STM32 单调时间，uint64 |
| `data[8]` | 8 | DLC 以下有效，其余补零 |
| **合计** | **24** | 小端序；序列化时明确字节偏移，禁止依赖 C 结构体编译器填充 |

日志必须同时保存会话元信息：固件版本、协议版本、CAN 波特率、设备 ID、启动原因、时间同步点、丢帧统计和记录格式版本。

### 5.2 SPI 分包

- 建议报文类型：`DATA`、`HEARTBEAT`、`CONTROL`、`ACK`、`ERROR`、`STATS`。
- 每个 SPI 包至少包含：魔数、版本、报文类型、有效长度、序列号、记录数、CRC32。
- 建议单次事务最大 **4096 B**；payload 应优先装入整数个 24 B 记录，并按 DMA 要求对齐长度。
- **不能假定 4096 B 等于有效 CAN 数据长度。** 需要区分包头、payload 和末尾 padding。
- 批量触发：数量/字节门限或等待时间门限（初始建议 2～5 ms，待实测优化），避免每一帧 CAN 都启动一次 SPI 事务。
- 接收端按包序号检查缺口与重复，CRC32 检出错误；ESP32 仅对通过校验的数据入队。
- `ACK` 的生效点须在协议中定义清楚（ESP 已收到、已入内存队列、或已写入存储）。这三个状态不能混用。
- 丢包重发 / ACK 滑动窗口的实现以最坏缓存压力为约束；**P3 初期可先做序号、CRC 和错误统计，再单独评估重发策略**。

### 5.3 握手状态机

1. ESP32 预先将 SPI Slave DMA 事务入队并确认可接收。
2. ESP32 拉起 `ESP_READY`（逻辑极性在 P3 冻结）。
3. STM32 如有数据或到轮询时机，检测 READY 后发起 SPI Master 事务。
4. 完成后 STM32/ESP32 依据传输长度、CRC、包序号和 ACK 更新状态。
5. 任意一侧复位、CS 异常、READY 超时、CRC 错误均进入可重同步状态。
6. `STM_NOTIFY` 只作为 STM32 有数据的提示，不代替 SPI 主设备时钟，也不等同于事务已经开始。

**回归目标：** ESP32 单独复位、STM32 单独复位、SPI CS 被中断、延迟注入、包校验失败后可恢复，不需要人工重新插拔线缆或重刷固件。

### 5.4 PC 实时协议

- V1.0 首选简单 TCP 二进制流；若要浏览器直接连接，再提供 WebSocket 传输层，**底层记录结构保持一致**。
- PC 接收端按网络数据包的长度和序号重组，不以 `recv()` 调用次数作为报文边界。
- 必须区分设备采集计数、设备发送计数、PC 接收计数；TCP 断连后客户端应明确告知时间缺口。
- 默认 1 个客户端，后续扩展多客户端时每客户端队列单独限流。
- Wi-Fi 实时目标：应用层持续有效净吞吐 ≥ **12 Mbps（待实测）**；更高目标 20 Mbps，均需在存储同步工作下测量。

## 6. 任务划分及优先级

### 6.1 STM32 端

| 模块 | 职责 | 实现要点 |
| --- | --- | --- |
| `bsp_clock` | HSE、PLL、RCC、时钟测量 | 先核对真实 8 MHz HSE 和 168 MHz 主频 |
| `bsp_gpio` | LED、按键、握手线 | LED 电平按实测配置 |
| `bsp_can` | bxCAN1/2 初始化、过滤、ISR | FIFO0/1、错误中断、只监听 |
| `can_buffer` | 两路 Ring Buffer | 固定分配、无中断内阻塞、溢出计数 |
| `can_time` | 64-bit 时间戳 | 定时器溢出、安全读写 |
| `spi_link` | SPI1 Master DMA | 队列、CS/READY、超时、CRC、包序号 |
| `command_service` | 配置和发帧命令 | 默认拒绝 TX；显式授权，参数边界检查 |
| `telemetry` | 健康统计 | 高水位、错误状态、供电 ADC、复位原因 |
| `watchdog` | 看门狗与恢复 | 关键服务状态真实健康后喂狗 |

**中断优先级顺序原则：** CAN RX / 错误处理优于批量 SPI 任务处理；具体 NVIC、HAL ISR 时耗与中断嵌套必须实测。

### 6.2 ESP32-S3 端

| 任务 / 组件 | 职责 | 约束 |
| --- | --- | --- |
| `spi_receiver` | SPI Slave 排队收包、CRC/序号 | 高优先级，DMA 内存对齐，不能等待 TF/Wi-Fi |
| `dispatcher` | 根据记录和命令分流 | 对每个队列设容量与溢出策略 |
| `sd_logger` | SDMMC、FatFs、批量写入 | 统计慢写、错误、剩余空间、文件轮转 |
| `wifi_manager` | AP、STA（后续）、重连 | 网络断连不影响采集与本地日志 |
| `network_server` | TCP / WebSocket / 命令 | 有界网络队列与应用层背压 |
| `health_monitor` | CPU、堆内存、PSRAM、队列 | 周期输出统计，不做大量阻塞日志 |
| `control_service` | 向 STM32 下发配置指令 | 控制命令鉴权与状态机 |
| `led_service` | 运行/故障状态 | 低优先级 |

**资源测试：** Wi-Fi + SDMMC + SPI DMA 同开时观察 PSRAM 使用率、空闲任务运行情况、任务栈最低余量和持续吞吐。

## 7. 分阶段计划、依赖与验收标准

> 工期为 1 人专注开发的粗估。阶段完成必须有**可复现测试 + 日志/截图/统计 + Git 提交**；未通过不得仅凭“偶尔成功”进入下一阶段。

### P0｜硬件及烧录基线（0.5～1 天）

**开发项：**

- 确认 5 V、3.3 V、VIN、STM32 NRST、ESP32 EN/BOOT、USB D+/D- 及外设供电是否满足要求。
- STM32：SWD 连接、芯片 ID、Flash 烧写校验、硬件复位、LED 心跳。
- ESP32：BOOT+RESET 进入 Download Mode、烧录空白应用、正常启动时 USB 枚举、重启原因记录。
- 确认 ESP32 正常应用与下载模式都不会无故反复掉线。
- 按键、LED、SWD/USB 等信号的极性与引脚实物核对。

**验收：** 两颗 MCU 各自重复冷启动/复位 **30 次**可稳定启动；ESP32 正常应用下 USB 不反复枚举；分别保存正常串口日志及烧录命令。

### P1｜双 MCU BSP（1～2 天）

**开发项：** STM32 时钟、GPIO、ADC、定时器；ESP32 FreeRTOS、GPIO、日志、堆内存/PSRAM 自检、看门狗基础。

**验收：** 外设读写、LED 心跳、STM32 时间戳自增、ESP32 PSRAM 检测均通过；保留最小稳定固件镜像。

### P2｜STM32 双路 bxCAN（1～2 天）

**开发项：** CAN1/2、共享过滤器切分、Loopback、只监听、正常收发测试接口、中断 Ring Buffer、时间戳、计数器。

**测试顺序：** 单 CAN 内部 Loopback → 双 CAN 内部 Loopback → 台架外部设备 125/250/500 kbps → 台架 1 Mbps（布线和收发条件满足时）。

**验收：** 标准/扩展帧、DLC0/8、双路同时接收；明确统计 `rx_ok`、`fifo_overrun`、`ring_overflow`、`bus_off`、`error_warning`；与可信 USB-CAN 仪器比对计数。

### P3｜SPI DMA 双 MCU 链路（2～3 天，重点风险）

**开发项：** STM32 SPI1、ESP32 SPI2 Slave、READY/NOTIFY、DMA、包序号、CRC、延迟与超时管理。

**测试顺序：** 低速固定 pattern → 可变长度 → 10.5 MHz → 21 MHz → 4 KiB 批量 → 持续模拟 45,000 记录/s → 故障注入。

**验收：** 完整校验通过、无静默漏包；SPI 持续有效 payload 大于极端日志产生速率并留有余量；双方分别复位后能恢复。**具体压测时长：至少 30 分钟**。

### P4｜Wi-Fi 实时服务（1～2 天）

**开发项：** AP 模式、TCP 二进制服务、设备信息与统计命令、PC Python CLI 客户端。

**验收：** PC 能显示 CAN1/CAN2、时间戳、DLC/ID/DATA、帧率和设备统计；Wi-Fi 断连/重连不导致 STM32 CAN 接收被阻塞；记录应用层净吞吐和网络队列水位。

### P5｜TF 卡日志（1～2 天）

**开发项：** SD_PWR_EN、CARD_DETECT、SDMMC 4-bit、FatFs、原始二进制文件、元信息、1 GiB 分卷、异常处理。

**验收：** 卡插拔、满盘、写失败、文件轮转、断电后文件损坏范围可报告；实测持续写入能力和最长写入停顿；存储格式可由 PC 脚本解码。

### P6｜上位机与全系统联调（2～4 天）

**开发项：** CLI 监控、统计导出、CSV 转换、双路过滤、数据接收测试；如进度允许再开发简洁 GUI。

**验收：** 从外部 CAN 源发送的每条测试帧可按通道及时间顺序在文件/PC 查到；多源统计一致；完整测试报告可自动生成。

### P7｜性能、稳定性与发布（2～3 天，必要时延长）

**开发项：** 极限短帧、DLC8、双路混合、SPI 注入、Wi-Fi+SDMMC 并发、断连恢复、看门狗、供电扰动（安全台架）。

**验收：** 按第 8 节测试矩阵逐条通过，完成 **24 h 连续运行**与异常报告；产出可重复烧录的固件和版本说明。

**依赖路线：** `P0 → P1 → P2 → P3 → (P4 和 P5 可并行) → P6 → P7`。

## 8. 强制测试矩阵与性能 KPI

| 编号 | 工况 | 核心指标 | 阶段 |
| --- | --- | --- | --- |
| T01 | STM32/ESP32 各冷启动、复位 30 次 | 成功启动率、USB 稳定性 | P0 |
| T02 | CAN1/2 Loopback + 外部 CAN 源 | 报文校验正确、通道无串扰 | P2 |
| T03 | 双路 500 kbps、DLC8 连续 1 h | 无未解释的接收丢失 | P2/P7 |
| T04 | 双路 1 Mbps、DLC8 满载 1 h | 对照仪器统计和延迟 | P7 |
| T05 | 双路 1 Mbps、DLC0～2 高频帧 1 h | FIFO/队列水位及丢失计数 | P7 |
| T06 | 内部注入 45,000 记录/s，持续 30 min | SPI/ESP 协议校验无缺口 | P3 |
| T07 | TF 卡连续写入、滚动分卷 | ≥5 MB/s 有效写入目标，延迟统计 | P5 |
| T08 | 真实双 CAN + TF + Wi-Fi 并发 | 采集、网络、日志计数守恒 | P7 |
| T09 | Wi-Fi 断开 1/10/60 s 后恢复 | CAN 采集不中断；离线日志状态明确 | P4/P7 |
| T10 | TF 卡拔出、满盘、突发慢写 | 错误可见、无死锁、缓存行为符合定义 | P5/P7 |
| T11 | ESP32 或 STM32 单侧复位 | SPI 自动重新握手、无静默数据错序 | P3/P7 |
| T12 | 24 h 混合帧连续运行 | 无死锁/意外重启；丢失有精确归因 | P7 |

**指标解释：**

- `rx_hw_overrun=0`、`rx_ring_drop=0`、`spi_crc_fail=0`、`spi_seq_gap=0`、`sd_record_drop=0` 为**正常设计负载下的验收目标**，不是断电/拔卡等故障中的无条件保证。
- 对无法持续避免丢失的故障场景，必须明确触发条件、丢失区间、原因、恢复动作和可量化统计，不得伪报 0 丢帧。
- 统计守恒应考虑测试开始/停止瞬间的**在途帧**与多个队列中的未完成数据；结束后先停止发送，再排空队列并核对。
- 记录最差延迟与最大队列水位，不以平均吞吐达标替代峰值行为测试。
- 不允许在真实车辆上人为灌满 CAN 带宽进行极限压测；满载测试使用隔离台架或封闭 CAN 测试网络。

### 8.1 必须可读取的诊断计数器

`uptime_ms`、`reset_reason`、`can1_rx_total`、`can2_rx_total`、`can1_fifo_overrun`、`can2_fifo_overrun`、`can1_ring_drop`、`can2_ring_drop`、`spi_tx_packets`、`spi_rx_packets`、`spi_crc_fail`、`spi_seq_gap`、`spi_timeout`、`spi_recovery_count`、`esp_dispatch_drop`、`sd_write_bytes`、`sd_write_errors`、`sd_queue_peak`、`net_tx_bytes`、`net_backpressure_count`、`net_drop_count`、`free_heap_min`、`psram_free_min`。

计数器定义需注明“硬件报文数 / 软件记录数 / 网络包数”的差异，避免不同层的数值误对比。

## 9. 文件与仓库结构

```text
WirelessCANBox/
├── README.md
├── docs/
│   ├── SOFTWARE_DEVELOPMENT_PLAN.md
│   ├── HARDWARE_PINMAP.md
│   ├── SPI_PROTOCOL_V2.md
│   ├── CAN_RECORD_FORMAT_V1.md
│   ├── TEST_PLAN.md
│   └── TEST_RESULTS/
├── stm32/
│   ├── Core/
│   ├── BSP/
│   ├── CAN/
│   ├── Protocol/
│   ├── App/
│   ├── CMakeLists.txt
│   └── README.md
├── esp32/
│   ├── main/
│   ├── components/
│   │   ├── spi_link/
│   │   ├── data_dispatcher/
│   │   ├── sd_logger/
│   │   ├── wifi_service/
│   │   └── telemetry/
│   ├── CMakeLists.txt
│   └── README.md
├── host/
│   ├── monitor.py
│   ├── generate_test_frames.py
│   ├── decode_log.py
│   └── requirements.txt
├── tests/
├── scripts/
└── release/
```

每个阶段提交应附：修改摘要、构建命令、烧录命令、测试命令、实测数据、已知问题及回退 Commit。不要将大体积压力测试原始日志直接加入 Git。

## 10. 风险清单与解决优先级

| 优先级 | 风险 | 影响 | 对策 |
| --- | --- | --- | --- |
| P0 | ESP32 首次使用时未烧录程序，USB 反复枚举（原因已定位） | 影响首次烧录和调试 | BOOT（GPIO0）+ RESET 进入下载模式并烧录；P0 复测正常应用启动和 USB 稳定性 |
| P0 | bxCAN 3 深度 RX FIFO 在短帧下溢出 | 原始 CAN 数据不可恢复 | 最短 ISR、计时、硬件 Overrun 计数、台架验证 |
| P0 | SPI Slave 未排队即被 Master 启动 | 丢包、错帧 | READY 握手、DMA 对齐、包序号、CRC、重同步 |
| P1 | STM32 将 `SPI2_*` 网络误配置为 SPI2 | SPI 完全不通 | 固件强制使用 SPI1，原理图与文档标注 |
| P1 | CAN1/CAN2 共享过滤器设置错误 | CAN2 不接收或接收范围异常 | 独立测试过滤器银行分界及两个 CAN 时钟 |
| P1 | TF 写入瞬时长阻塞 | 缓存耗尽、日志丢失 | PSRAM 日志队列、批量写入、性能监测 |
| P1 | Wi-Fi 拥塞反向拖慢 SPI 接收 | 链路拥塞、日志间断 | 有界分流队列、可降低 UI 刷新、不阻塞采集 |
| P1 | 使用错误的 DMA 内存区 | DMA 错误、内存污染 | STM32 避开 CCM；ESP32 使用 DMA-compatible 缓冲 |
| P1 | 接入车辆时 CAN 终端/地电位不正确 | 总线故障或硬件风险 | 核对终端、线束、共模及地，先封闭台架测试 |
| P2 | 断电后最后若干条日志未落盘 | 文件尾部缺失 | 日志批次标记、定期 sync、恢复扫描、风险披露 |
| P2 | 在实车上误发 CAN 命令 | 影响车辆控制 | 默认只监听、发帧需显式授权和安全限制 |

## 11. 阶段交付物和变更管理

- **P0：** 硬件验证记录、正常烧录日志、复位/枚举报告。
- **P1：** 两套可独立编译和烧录的 BSP 最小工程。
- **P2：** CAN 驱动、Loopback/外部测试工具、CAN 错误统计。
- **P3：** SPI 协议文档、STM32/ESP32 双端链路、45k 记录/s 测试报告。
- **P4：** Wi-Fi 服务、主机接收 CLI、断连恢复报告。
- **P5：** SDMMC + FatFs 日志模块、二进制格式说明、解码器与写入性能报告。
- **P6：** 可使用的端到端 CAN 无线诊断原型、使用手册。
- **P7：** 24 h 稳定性报告、已知限制、Release 构建、固件 SHA-256、最终引脚/协议冻结文档。

**版本规则：**

- 开发期文档：`V1.0-draft` → `V1.0-rc1` → `V1.0`。
- `CanRecordV1`、SPI 协议版本、日志文件版本分别维护，不能仅依赖固件版本号。
- 发现硬件与原理图不符时，先更新 `HARDWARE_PINMAP.md` 并附测量证据，再调整代码。
- 与 Codex 协作时每次只完成一个可验收的子任务，不能一口气同时重构 STM32、ESP32 和上位机。

## 12. 立即执行的首批任务（P0 + P1）

- [ ] 创建 Git 仓库与上述目录；归档 2026-10-23 原理图 PDF。
- [ ] STM32：建立 CLion/CMake/HAL 最小工程，验证 SWD、8 MHz HSE、168 MHz 系统时钟、PC6 心跳。
- [ ] ESP32：固定 ESP-IDF 版本，建立最小工程，验证 USB 下载、普通应用启动、GPIO48 心跳与重启原因日志。
- [ ] 烧录最小应用后，重复测试 ESP32 正常启动时的 USB 枚举并保存串口日志。
- [ ] STM32：实现 PB0/PB1 握手引脚读写和 PA4～PA7 的 SPI1 引脚初始化（暂不启用高速传输）。
- [ ] ESP32：实现 GPIO9/GPIO14 握手与 GPIO10～13 的 SPI2 Slave 最小驱动。
- [ ] ESP32：测试 GPIO18 SD 电源控制与 GPIO17 插卡检测，暂不同时启用 Wi-Fi/SDMMC/SPI 性能压测。
- [ ] 建立统一的 `health/stats` 文本输出，所有后续模块复用。
- [ ] P0/P1 通过后生成第一份 `TEST_RESULTS/P1_BASELINE.md`，记录构建、烧录及测试命令。

---

## 13. 官方技术参考（开发时核对对应 SDK 版本）

1. ST **RM0090**，STM32F405/407 参考手册，重点章节：bxCAN、SPI、DMA、RCC、TIM。  
   https://www.st.com/resource/en/reference_manual/rm0090-stm32f407-advanced-armbased-32bit-mcus-stmicroelectronics.pdf
2. ESP-IDF：**ESP32-S3 SPI Slave Driver**，重点：握手、SPI DMA 缓冲、事务队列及时序要求。  
   https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/peripherals/spi_slave.html
3. ESP-IDF：**ESP32-S3 SDMMC Host Driver**，重点：4-bit 连接、GPIO Matrix 与 SDMMC 时钟。  
   https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/sdmmc_host.html
4. 硬件来源：`SCH_Schematic1_2026-10-23.pdf`，本项目用户提供的实板原理图。

---

## 14. 成功判据（一句话）

> **V1.0 成功 = 双路经典 CAN 数据在约定设计负载下可连续接收、准确标注时间、通过 SPI 交给 ESP32，并在 TF 卡留下可验证的完整记录，同时 PC 能无线查看；发生超出能力的拥塞或硬件故障时，设备必须准确报告数据缺失和恢复状态。**

**注意：** 本文所有性能数字均为理论计算或待验收的工程目标。只有对应测试报告、可复现条件和固件版本同时齐备，才能宣称指标已实现。
