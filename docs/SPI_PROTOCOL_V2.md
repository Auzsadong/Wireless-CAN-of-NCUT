# STM32 ↔ ESP32 SPI 协议 V2（P3/P4 实施基线）

版本：`SPI_PROTO_VERSION=2`；制定日期：2026-10-23，V2 修订 2026-10-24。本文是两端共同实现依据。**V2 起包头 version 必须为 2；V1/V2 固件不能混用，升级时 STM32 与 ESP32 必须同时烧录。****P3-L0 先验证 256 B、低速事务；时序与电气测量完成后才将实测参数冻结。** 修改字节布局、极性、ACK 语义或记录格式时，两端必须同步修改本文和版本号，不能各自猜测。

## 1. 硬件与启动门槛

| 信号 | STM32F405 | ESP32-S3 | 方向 |
| --- | --- | --- | --- |
| SCLK | PA5 / SPI1_SCK | GPIO12 / SPI2_SCK | STM32 → ESP32 |
| MOSI | PA7 / SPI1_MOSI | GPIO11 / SPI2_MOSI | STM32 → ESP32 |
| MISO | PA6 / SPI1_MISO | GPIO13 / SPI2_MISO | ESP32 → STM32 |
| CS | PA4 / GPIO 手动片选 | GPIO10 / SPI2_CS | STM32 → ESP32 |
| ESP_READY | PB0 输入 | GPIO9 输出 | ESP32 → STM32 |
| STM_NOTIFY | PB1 输出 | GPIO14 输入 | STM32 → ESP32 |

- SPI mode 0、8 bit、MSB first；CS 低有效。空闲 CS 高。STM32 必须使用 **SPI1 Master**，ESP32 使用 **SPI2 Slave**。
- P3-L0 先用可配置低速 SCLK（建议 100 kHz 起），确认逻辑分析仪上的线序、极性、建立/保持时间和 3.3 V 电平后逐步升速。**不得在 READY 断言仍关闭、GPIO 极性未核实的状态下盲目发起事务。**
- 约定 READY **高有效**、NOTIFY **高有效**、空闲低；这是待实测确认的协议选择。若实板反相，两端先统一修改本文/配置再联调。READY 只表示 ESP32 已将完整 SPI Slave DMA 事务排队并可接收，不能表示上一包已写入 TF 卡。
- ESP32 先排队事务再拉高 READY；STM32 在看到 READY 高并稳定后拉低 CS。ESP32 事务完成时拉低 READY，处理收包并排下一事务后才能再次拉高。STM32 在 READY 低时不得拉低 CS；一次 READY 只允许一次 CS 事务。NOTIFY 表示 STM32 有待发数据，只作提示，不能代替 READY 或 SPI 时钟。
- STM32 释放 CS 后应等待 READY 回到低电平，再等待下一次 READY 高电平；若超时则记录握手故障并重同步，防止同一次 READY 被重复使用。

当前已验收的板间运行配置（2026-10-23 L3）为 STM32 SPI1 `/4`（PCLK2 84 MHz，SCLK 配置计算值 **21 MHz**）、mode 0、每方向 **4096 B/事务**、READY 高有效。此前 10.5 MHz / 256 B 配置仍保留为回退与调试基线。ESP32 自完成回调拉低 READY 起，保持**至少 1500 µs**后才允许排队下一笔；STM32 在 CS 释放后立即等待 READY 低电平，再处理收包。10.5 MHz / 256 B 的 20,000 笔双向测试记录 READY 低电平 1554–1767 µs、低于 1500 µs 的次数为 0；L3 运行中软件统计为 1555–1571 µs。该时间戳不替代逻辑分析仪测得的引脚脉宽。

**V1.1（2026-11-02）起，正式默认改为 STM32 SPI1 `/8` = 10.5 MHz；`/4` 21 MHz 保留为信号完整性良好的板子可选项。** 新板若 21 MHz 波形畸变，默认 10.5 MHz；仍异常可降到 **5.25 MHz（`-SpiPrescaler 16`）**。4096 B 事务在 10.5 MHz 下约 3.12 ms、5.25 MHz 下约 6.24 ms；4000 帧/s 数据仅 96 KB/s，降速后带宽仍充足。ESP32 Slave 不需要改时钟，跟随 STM32 Master。
- 当前双方固定每方向 **4096 B/事务**，`DATA` 单包最多 **169 条**记录；256 B / 9 条为兼容/调试配置。上限 4096 B，长度始终为 4 的倍数。ESP32 Slave 预排队长度必须等于本次 Master 时钟长度，记录 `trans_len` 并拒绝短传输。事务大小属于双方共同配置，不在单边运行时私自改变。

## 2. 字节格式

全双工每个方向各有一个独立的 32 B 包头。整数均为**小端序**，多字节字段必须显式读写，禁止直接发送 C 结构体。CRC-32/ISO-HDLC：多项式反射形式 `0xEDB88320`、初始值 `0xFFFFFFFF`、结果异或 `0xFFFFFFFF`；测试串 `123456789` 应得 `0xCBF43926`。

| 偏移 | 长度 | 字段 | 说明 |
| ---: | ---: | --- | --- |
| 0 | 4 | `magic` | ASCII `WCAN`，字节 `57 43 41 4E` |
| 4 | 1 | `version` | `2` |
| 5 | 1 | `type` | `1=HELLO`，`2=PING`，`3=DATA`，`4=STATS`，`5=ERROR`；未定义类型拒收并计数 |
| 6 | 2 | `flags` | bit0=`ACK_VALID`；其余为 0，接收端忽略未知位并计数 |
| 8 | 4 | `session_id` | 本端启动会话号；每次重新启动应改变，0 禁用 |
| 12 | 4 | `seq` | 本端包序号，从 0 起；每个实际发送的包加 1，包括 PING |
| 16 | 4 | `ack_session_id` | 仅 `ACK_VALID=1` 时有效；对应对端包的会话号 |
| 20 | 4 | `ack_seq` | 仅 `ACK_VALID=1` 时有效；**上一次已校验且已放入有界内存接收队列的对端包**序号 |
| 24 | 2 | `payload_len` | 有效载荷字节数，不含包头和 padding |
| 26 | 2 | `record_count` | `DATA` 时为记录数；其他类型必须为 0 |
| 28 | 4 | `crc32` | 对包头字节 `0..27` 后接有效 payload 计算；不含自身及 padding |
| 32 | 变长 | `payload` | 由 type 决定；P3-L0 仅 HELLO/PING/DATA 有定义 |
| 末尾 | 变长 | padding | 固定填 0；不参与 CRC，不当作记录 |

`payload_len <= transaction_bytes - 32`。`DATA` 必须满足 `payload_len = record_count × 24`；256 B 事务最多 9 条记录，4096 B 事务最多 169 条记录。`HELLO` 使用空 payload；`PING` 允许空 payload 或 **16 B 时间控制 payload**（见下节）；`STATS`、`ERROR` 的 payload 另行定义，当前不发送。两方向独立编号；ESP32 在事务开始前准备的 MISO 包**不可能确认同一事务内刚收到的 MOSI 包**，ACK 最早出现在下次事务。

### PING 时间控制 payload（16 B）

| 偏移 | 长度 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0 | 4 | `token` | 请求序号；STM32 回包原样带回 |
| 4 | 8 | `epoch_utc` | Unix UTC 秒；SET 时由 ESP32 填，GET/回包填 RTC 当前值 |
| 12 | 1 | `action` | `1=SET`，`2=GET` |
| 13 | 1 | `status` | `0=OK`，`1=RTC_INVALID`，`2=SET_FAIL`，`3=BAD_TIME` |
| 14 | 2 | reserved | 置 0 |

- ESP32 每 1 s 插入一个空数据 PING（不消耗 CAN 队列）；有 SET 请求时每 200 ms 一次，直到收到 `status=0` 的 SET 回包。
- STM32 收到 PING 时间包后，SET 立即写 RTC；并在下一次事务优先回一帧 PING（即使 DATA 队列非空），回包携带写入后的 RTC 值。
- RTC 存 **UTC**；ESP32 用 `CST-8` 生成文件名和网页显示。
- 网页加载自动触发；RTC 无效或偏差 >2 s 才写，60 s 最多一次；网页“手动校准 RTC”按钮强制写入。


空 payload 的 HELLO 测试向量：`session_id=0x01020304`、`seq=0`、无 ACK，包头前 28 B 为 `57 43 41 4E 02 01 00 00 04 03 02 01` 后接 16 个 `00`；CRC32 数值为 `0x11D5DA4B`，偏移 28..31 写 `4B DA D5 11`，其余字节补零至 256 B。两端单独编码时应得到相同字节序列。

### `CanRecordV1`（24 B）

| 偏移 | 长度 | 字段 | 约束 |
| ---: | ---: | --- | --- |
| 0 | 1 | channel | 1=CAN1，2=CAN2 |
| 1 | 1 | frame_type | 0=标准帧，1=扩展帧 |
| 2 | 1 | flags | bit0=RTR；其他位写 0。错误状态走统计，不伪造 CAN 数据帧 |
| 3 | 1 | dlc | 0..8 |
| 4 | 4 | can_id | 小端；标准 ID ≤`0x7FF`，扩展 ID ≤`0x1FFFFFFF` |
| 8 | 8 | timestamp_us | STM32 单调相对时间，不是 UTC |
| 16 | 8 | data | DLC 以下有效，其余填 0；RTR 全 0 |
### 反向控制记录（ESP32 → STM32，24 B）

| `flags` | 用途 | 关键字段 |
| ---: | --- | --- |
| `0x02` | CAN 发送命令/状态 | `timestamp_us=token`；命令带 `channel/frame_type/RTR/dlc/can_id/data` |
| `0x04` | 波特率配置/状态 | `can_id=bitrate`；`timestamp_us=token` |
| `0x06` | 波特率配置状态（bit2 置位时同时带 bit1） | `data[0]=0` 成功，`1` 失败 |

CAN 发送状态记录的 `can_id=0`、`dlc=1`、`timestamp_us=token`、`data[0]`：

| 状态 | 含义 |
| ---: | --- |
| 0 | **总线 ACK 已确认**（bxCAN TX complete 回调，且 ACK 槽被其他节点驱动） |
| 1 | 发送失败：无 ACK、总线错误、模式切换失败 |
| 2 | 发送邮箱忙 |
| 3 | 已入队，等待完成（ESP32 本地状态） |
| 4 | 100 ms 内未收到完成/错误，STM32 主动 abort 后超时 |

`data[0]=0` 不再表示“进入邮箱”，而是**真实总线 ACK**。PC 上位机应等待该字段，而不是只看 HTTP 202/200。

## 3. 顺序、ACK 和故障语义

- 每端启动时生成非零 `session_id`；优先使用可用的随机数或持久化启动计数，不能把固定常量当作跨复位唯一会话。首个发送包为 `HELLO(seq=0)`。收到新的 HELLO/会话号时重置该方向的期望序号和 ACK 状态，并计数 `spi_recovery_count`。若会话号来源尚不能保证跨复位变化，L0/L1 可以运行，但 L2 单侧复位验收须延后。复位后不得把旧会话 ACK 当作新会话的确认。
- 接收端先检查事务长度、magic、版本、类型、长度关系、CRC 和记录字段；通过且成功进入有界内存队列后才更新 `ack_session_id/ack_seq`。ACK 表示**已进入 ESP32 内存队列**，不表示 TF 已落盘或 PC 已收到。HELLO/PING 成功处理后也可 ACK。队列满时不 ACK，累计 `dispatch_drop`/背压，不能静默覆盖。
- 对同一 `session_id` 的重复 `seq` 不重复入队，累计 duplicate；跳号累计 `spi_seq_gap` 与缺口范围。CRC 失败累计 `spi_crc_fail`，不入队、不 ACK。P3-L0 **不做重传承诺**；任何丢失必须可计数、可定位。重传/窗口策略待 256 B 低速稳定后另议。
- READY 等待、DMA 完成和 ACK 等待均需有有界超时及计数；超时释放 CS、复位本端 SPI 状态机、重新等待 ESP 排队。**不得阻塞 CAN ISR**。单侧复位、CS 中断、短事务和 CRC 错误后允许重新 HELLO 并继续，无需人工重刷。
- 初次联调使用确定性测试记录，不依赖外部 CAN 信号源。正式固件仍默认 CAN 双路静默监听，不能为 SPI 测试开启对外 CAN 发送。

## 4. P3 分阶段验收

| 阶段 | 内容 | 通过标准 |
| --- | --- | --- |
| L0 电气/握手 | 测 READY/NOTIFY/CS/SCLK/MOSI/MISO 电平及线序，低速 256 B HELLO/PING | 两端日志与逻辑分析仪波形一致；READY 先于 CS，事务长度恰为 256 B；双方可识别会话与 CRC |
| L1 固定记录 | 1/9 条确定性记录、双路标识、标准/扩展、DLC0/8；重复至少 1000 事务 | 每条字段一致；CRC/序号/ACK 守恒；正常运行 `crc_fail=0`、无未解释缺口 |
| L2 恢复 | 单侧复位、READY 超时、短事务、错 CRC | 各错误有计数及缺口记录，重新 HELLO 后恢复；CAN ISR 不受阻塞 |
| L3 速率与 DMA | 21 MHz、4096 B、169 条/包、STM32 SPI DMA | 2026-10-23 已通过 30 min：540,000 笔 / 91,259,493 条全部 ACK，1,799.999638 s → 50,699.7 条/s（1.217 MB/s），零 CRC/序号/丢弃，ESP32 队列高水位 507/4096；逻辑分析仪波形仍待完成 |

两端报告均记录固件 SHA-256、协议版本、事务大小/SCLK、逻辑分析仪设置、各层计数及已知限制。外部 CAN 台架测试继续留在 P2 待验收，不作为 P3-L0 固定记录联调的前置条件。

