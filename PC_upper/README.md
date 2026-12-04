# WCAN PC Upper

**V1.0** · 2026-10-24

面向 WCAN 双通道 CAN 盒的 Windows 数据终端。PC 连接 ESP32 的 Wi-Fi 后，程序直接连接 ESP32 WebSocket，接收 `CanRecordV1` 帧，使用 `CAN_upper` 已试车验证过的 `protocol.py` 解码器，实时显示整车和 BMS 数据。

![dashboard demo](docs/dashboard-demo.png)

> 截图使用合成数据演示布局；真实数据来自 ESP32 WebSocket。

| 电池页 | 原始报文 / 诊断 |
|---|---|
| ![battery demo](docs/battery-demo.png) | ![raw demo](docs/raw-demo.png) |

**实时曲线**

![curve demo](docs/curve-demo.png)

## 运行

```powershell
cd E:\project\engineer\2.4GCAN\PC_upper
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements.txt
.\.venv\Scripts\python.exe main.py
```

如果 `python` 是 WindowsApps 的占位别名，改用实际 Python，例如：

```powershell
E:\develop\python\python.exe -m venv .venv
```

也可以双击 `启动PC_upper.bat`。

## 演示数据

没有连接板子时，可以直接看完整界面：

```powershell
.\.venv\Scripts\python.exe main.py --demo
```

`--demo` 只向 PC 界面注入合成 ZC/NW 帧，不连接 ESP32、不向 CAN 总线发送任何报文，也不会触发充电控制。界面顶部会显示 `LINKED DEMO DATA`，底部显示 `DEMO`。

## 连接

1. PC 连接 ESP32 的 AP：`NRT_CANA33`；
2. 默认地址 `192.168.4.1`，程序连接 `ws://192.168.4.1/ws`；
3. 如果 ESP32 已配 STA，或 IP 不同，点右上角“设置”修改 host；
4. 断线会自动 2 s 重连。

WebSocket 读取是匿名的，不需要登录；登录只在网页端做 CAN 发送/删除时使用。PC 上位机只保留一个显式发送入口：电池页的充电控制 `0x099`，不提供任意 CAN 帧发送；任意帧收发请用网页 CAN 页。

## 默认映射

| ESP32 通道 | 默认逻辑总线 | 用途 |
|---|---|---|
| CAN1 | ZC | 整车/MCU/BMS 汇总 |
| CAN2 | NW | BMS 汇总/96 节单体/温度/故障 |

可在设置里改 CAN1/CAN2 的逻辑总线（ZC/NW/CD）。

> **充电 `0x099` 走 NW 逻辑总线。** 默认 `CAN2=NW`，所以它会发到物理 CAN2。若 CAN2 未接线，或总线上没有第二个 ACK 节点，发送会显示“无 ACK/总线错误”，这是正常的总线行为，不是 PC 发送函数故障。若只接了 CAN1，可在设置里把 `CAN1` 改成 `NW`；但这样整车 ZC 数据就应从 CAN2 进入，需按实际线束调整。


## 显示内容

程序分为五个页面：

1. **整车**：车速仪表、档位、控制模式、驱动请求、动力系统卡片、整车明细、关键帧健康度。
2. **电池**：电池图形、估算电量、BMS 汇总、96 节单体逐节电压、采集板汇总、32 路温度、BMS 故障与明细、充电控制。
3. **实时曲线**：最多 10 条曲线，每条一张独立小表、各自 Y 自适应、0/1 方波、实时采样、X/Y 滚轮缩放、悬停读数、暂停/清空/跟随最新。
4. **历史回放**：从 SD 卡选择 `.WCN`，流式下载并逐步绘图；时间跨度最长 3 小时，可选起点和应用范围。
5. **原始报文 / 诊断**：原始帧表、筛选、暂停、CSV 导出、总帧数/丢弃/序号缺口/固件、关键帧健康度。

### 整车

- 车速（ZC `0x121` 电机转速换算）
- 档位、控制模式、驱动请求
- 电机转速/转矩、直流电压/电流/功率
- 电机/MCU 温度、刹车输入
- 目标转矩/转速、转矩/转速限值、Demand 原始值
- 电机交流电流、预充/放电/IGBT、Alive
- DTC、Relay5/4/44/55、车辆指令/解锁、B1/状态位图
- BMS 状态标志、ZC 故障

### 电池 / BMS

- 电池图形、SOC 估算、总电压/电流
- 单体最高/最低/压差、最高温度
- 96 节单体逐节电压值
- 4 块采集板汇总（最高/最低温度、通道、最高/最低单体、电压通道）
- 32 路采集板温度
- 电流原始值、电表电流、累计电量、PH、HV4/HV5、TID
- 当前/最近故障位图与故障项
- ZC `0x201` BMS 汇总、采集板状态
- CD 充电侧明细（映射包含 CD 时显示）
- 充电上电/下电控制（NW `0x099`）

### 实时曲线

- 最多 10 条曲线，左侧选择器列出预设信号和所有已解析到的数值信号。
- 每条曲线使用自己的 Y 轴，按当前窗口自动适配幅度；不再共用归一化 Y 轴。

- 0/1 数字量（例如制动输入、继电器/状态位）自动用方波绘制。
- X 轴区域滚轮缩放时间；单张曲线左 Y 轴滚轮缩放该曲线。
- 鼠标移到曲线附近，显示十字线和各曲线真实值。
- “跟随最新”“自适应 Y”“暂停”“清空”；采样 10 Hz。

### 历史回放

- 从 `/api/sd/files` 列出 SD 卡中的 `.WCN` 文件，可多选。
- “全选当前”选择当前列表所有可导入文件；正在写入的当前文件自动禁用。
- “最近 3 小时”会一次加载最近 3 个小时文件夹，合并文件列表并自动全选，适合直接补看最近三小时；文件表新增“文件夹”列。
- 下载走 `/api/sd/download_batch`：每 128 个文件合并成一个 ZIP 批量请求，约 1000 个文件只需 8 次 HTTP；ZIP 内逐文件流式解析 `WCAN` 头 + 24 B `CanRecordV1`，边导入边追加曲线。
- 文件表显示最新文件优先，但导入前会按文件名时间升序排序，避免多文件曲线倒序拼接成折返线。
- 历史回放页提供 **SD 复位**：ESP32 GPIO18 拉低 200 ms 再上电，重新挂载 SD 卡；卡掉线或容量为 0 时可尝试。
- 历史导入使用 ZIP 批量流，实时 WebSocket 保持连接，不再因为点击下载而显示 OFFLINE。
- 每个 ZIP 批最多重试 3 次；单个 ZIP 条目损坏会跳过并汇总，不再中断整批导入。
- 正在写入的当前文件不可选。
- 历史曲线采样约 2 Hz，最长 X 轴跨度 3 小时；每条历史曲线也独立一张小表。
- 下载完成后点“曲线选择…”最多选 10 条预设曲线，选时间跨度（5 min–3 h）和起点；“最新”显示最近一段。
- 历史数据使用文件头 `start_unix_s` 对齐记录时间，不会把 STM32/ESP32 运行时钟混用。

### 原始报文 / 诊断

- 最近 5000 帧缓存、表格显示最新 1200 帧
- 按总线/ID/数据筛选、暂停刷新
- CSV 导出
- 网页流丢弃、序号缺口、总帧数、固件
- 关键帧 `OK` / `MISSING` / `STALE`

## 充电控制

电池页的“充电上电/下电”发送 NW 标准帧 `0x099`：

- 上电：`11 11 11 11 11 11 11 11`
- 下电：`11 11 11 11 11 11 11 00`

首次发送会弹窗要求 ESP32 管理员密码，通过 `/api/auth/login` 获取内存 token，再调用 `/api/can/tx`。密码不会写入设置文件，token 也只保存在本次运行内存中。实际高压状态仍以 BMS 反馈为准。

## 车速换算

参考解析器没有直接车速字段，使用 ZC `0x121` 的电机转速换算：

```text
speed_kmh = abs(rpm) * tire_circumference_m * 60 / (1000 * gear_ratio)
```

设置里可调：

- 传动比 `Final drive ratio`，默认 `8.0 : 1`
- 轮胎周长 `Tire circumference`，默认 `1.9 m`
- 仪表满量程，默认 `160 km/h`

例如电机 1000 rpm、8:1、1.9 m 轮胎，约 14.25 km/h。

## 电量估算

参考解析器没有 SOC 字段。程序用 BMS 总电压线性估算，并明确标注 `ESTIMATED · NOT BMS SOC`：

- 电池包空/满：默认 `360 V / 400 V`
- 单体空/满：默认 `3.2 V / 4.2 V`（用于单体显示标定）
- 设置里可改；真实 SOC 有专用帧后再替换。


## 文件结构

| 文件 | 作用 |
|---|---|
| `main.py` | 主窗口、五页 Tab、数据刷新、连接状态 |
| `protocol.py` | 从 `CAN_upper` 原样移植的帧解析器 |
| `frames.py` | WDC1 WebSocket 批格式/CanRecordV1 解析 |
| `store.py` | 解码结果缓存、单体电压和序号统计 |
| `transport.py` | Qt WebSocket 客户端、断线重连 |
| `board_api.py` | ESP32 管理员登录/CAN TX HTTP 客户端 |
| `charge_panel.py` | 电池页 NW 0x099 充电控制 |
| `mini_curve_page.py` | 实时小表多曲线、单曲线独立 Y、0/1 方波 |
| `curve_page.py` | 历史曲线选择器/旧多曲线组件 |
| `curve_values.py` | 从解码信号中提取曲线数值 |
| `curve_specs.py` | 预设/动态数值信号目录、数字量识别 |
| `history.py` | SD 卡 WCN 流式下载、历史小表曲线、时间范围 |
| `raw_page.py` | 原始报文/诊断页、CSV 导出 |
| `widgets.py` | 车速仪表、电池、单体阵列、指标卡 |
| `theme.py` | 深色数据终端主题 |
| `settings.py` | IP、通道映射、传动比、电池/单体电压范围 |
| `settings_dialog.py` | 设置弹窗 |

## 备注

- 原始报文页缓存最近 5000 帧，表格只渲染最新 1200 帧；CSV 导出包含缓存内全部帧。
- 充电命令需要 ESP32 管理员密码；密码仅本次运行内存使用，不写入设置文件。
- 当前 WebSocket 数据格式见 `docs/P4_WEB_MONITOR.md` 第 5 节。
- 若 ESP32 固件换了 WebSocket 路径或端口，改设置里的 host 为完整 `ws://...` URL。
