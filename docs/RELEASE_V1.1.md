# WCAN V1.1 发布说明（SPI 降速补丁）

日期：2026-11-02

## 变更

V1.1 是 V1.0 的硬件兼容补丁，只改 STM32 SPI1 主机时钟：

```text
V1.0: PCLK2 84 MHz ÷ 4 = 21 MHz
V1.1: PCLK2 84 MHz ÷ 8 = 10.5 MHz
```

原因：新开发板在 21 MHz 下 SCLK 波形畸变，导致 SPI 通信错误。降到 10.5 MHz 后波形恢复，通信正常。

未改变：

- SPI 协议 V2、24 B 记录、4096 B 事务、169 条/包；
- CAN1/CAN2 500 kbit/s、CAN 收发逻辑；
- ESP32 固件和 AP `NRT_CANA33` / `NRT20261024`；
- Android APK 和 PC 上位机。

## 性能

```text
4096 B 事务时间：约 3.12 ms
4k 帧/s 有效数据：96 KB/s
SPI 链路占用：约 7.5%
```

10.5 MHz 对 4k 帧/s 仍有充足余量；如果新板仍然畸变，可临时用 `-SpiPrescaler 16` 降到 5.25 MHz。

## 正式构建

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/local-firmware.ps1 `
  -Target STM32 -SpiPrescaler 8
```

默认 `-SpiPrescaler` 已改为 `8`，所以 V1.1 默认构建就是 10.5 MHz。

## 固件

```text
release/firmware/STM32_V1.1_10M5.elf
大小      56,672 B
SHA-256   3AB4C5117C6F0D2670F0C857AE8A4969D9F38EBB6D34D41C6DAC08918457CEC1
```

该 ELF 已通过 ST-Link 烧录到新板并回读校验，实际 Flash 前 22,020 B 与 ELF 生成的 binary 完全一致。

STM32 内部 `BSP_FIRMWARE_VERSION` 仍为 `0.4.0-CANSPI`；V1.1 是整机发布版本号，不是 SPI 协议版本号。

## 版本

```text
Git tag: v1.1
基线:    V1.0（19c2a98）
```
