# WCAN 双通道无线 CAN 盒 V1.0

日期：2026-10-24

## 交付内容

- STM32F405：双路 bxCAN、SPI1 主机、V2 线协议（32 B 头 + 24 B 记录，CRC-32）。
- ESP32-S3：SPI2 从机、SD `.WCN` 记录、Wi-Fi AP/STA、网页监视、四路 WebSocket 实时流。
- PC_upper：PySide6 数据终端，整车 / 电池 / 实时曲线 / 历史回放 / 原始报文诊断五个页面。
- 历史回放：SD 文件夹 / 最近 3 小时 / 全选当前，128 文件一个 ZIP 批次，最多 3 小时，逐文件流式解析并逐步绘图。
- 实时曲线：最多 10 条，每曲线独立小表、独立 Y 自适应，0/1 信号方波。
- 网页端：SD 批量 ZIP 下载、原始帧、ID 汇总、CAN 发送、权限登录。
- 四客户端广播：PC_upper、网页、手机等最多 4 个实时客户端；第 5 个会被主动断开而不是假连接。

## 验证摘要

| 项目 | 结果 |
|---|---|
| 四路 WebSocket | 4.5 s 内 87 / 88 / 87 / 89 批，全部持续刷新 |
| 第 5 客户端 | 握手后服务端关闭，最终 `UnconnectedState` |
| ZIP 批量导入 | 20 文件 19,433 帧；128 文件 160,489 帧 |
| 2026-10-24 掉线阈值 | 4 路连续 20 s 无断连 |
| 历史时间轴 | 多文件按记录时间统一对齐，重复时间点去重 |
| SD 供电 | GPIO18 高有效控制 TPS22918，复位前释放 SDMMC 数据线 |

## 构建

PC_upper：

```powershell
cd E:\project\engineer\2.4GCAN\PC_upper
.\.venv\Scripts\python.exe main.py --host 192.168.4.1
```

ESP32 正式镜像（默认不包含伪数据）：

```powershell
.\tools\local-firmware.ps1 -Target ESP32 -Flash -EspPort COM7
```

V1.0 生产镜像：

```text
BIN 1,050,912 B
SHA-256 C67022125170FAA8DE62E25BFDD92321172EDD37F862EFA80BF27ECA7C13E642
```

## 已知限制

- 板子 AP `NRT_CANA33` 没有外网，连接它会失去互联网；STA 模式可接手机热点。
- 实时流最多 4 个客户端；超过时第 5 个会被断开。
- 历史回放的曲线选择目前使用预设 10 条曲线；实时页可发现全部数值信号。
- SD 卡座/供电偶发接触问题；历史页提供“SD 复位”（GPIO18 断电重启）。
- 批量 ZIP 每批最多 128 个文件，ZIP32 总计小于 4 GB。
- 伪数据测试固件只在 `-PseudoData` 构建中出现，不属于 V1.0 生产镜像。

## 版本

Git tag：`v1.0`
