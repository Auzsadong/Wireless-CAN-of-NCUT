# WCAN Monitor Android (V2.0)

Flutter Android 客户端，底部 5 个页面：整车、电池、实时曲线、历史回放、**调试**（覆盖原报文监视 + 单 ID 监视 + 全部网页端 CAN 盒调试功能），并包含统一管理员鉴权与充电控制。

## 安装包

```text
../release/android/WCAN-Monitor-v1.0.apk
BIN 53,456,902 B
SHA-256 D0DC3CAC2BA4FB2BF38ADF2F58C1398EEB55FBBAAF7F53E3F41B26037B403D43
```

Release APK 使用 Flutter 模板的 debug 签名，适合直接安装测试，不适合上架应用商店。

安装：把 APK 发到手机，允许“安装未知来源应用”，安装后打开 **WCAN 监控台**。

## 连接

手机先连接板子：

- AP 模式：`NRT_CANA33`，密码 `NRT20261024`，板子地址 `192.168.4.1`
- STA 模式（板子加入手机热点）：在 App 设置里填板子的 STA IP，例如 `10.155.241.135`

打开 App 右上角 **设置**：

```text
板子地址 / WebSocket URL
传动比
轮胎周长
电池/单体电压范围
```

默认地址是 `192.168.4.1`。连接状态显示 `LINKED` 表示 WebSocket 在线。

> 实时流固件最多 4 个客户端；手机 + PC + 网页合计不要超过 4 个。

## 功能

- 整车：车速仪表、档位/模式/制动、电机/控制器/直流侧、BMS 汇总。
- 电池：SOC 估算、96 节单体、BMS 汇总、温度、故障、充电上电/下电。
- 实时曲线：最多 10 条，每曲线独立小表、独立 Y 自适应，0/1 方波；支持暂停和时间窗。
- 历史：SD 文件夹、全选当前、最近 3 小时；128 文件 ZIP 批量下载，ZIP 保存到手机本地，逐文件解析并绘图。
- 原始报文：最新帧、筛选、暂停、CSV 文本分享。
- 设置：主机、传动比、轮胎周长、电压范围。
- 充电控制：NW `0x099`，需要 ESP32 管理员密码；密码不保存。

## 本地构建

当前电脑已安装：

```text
Flutter 3.47.8
JDK 17 (E:\dev\jdk17)
Android SDK 36 (C:\Android\Sdk)
```

构建命令：

```powershell
cd E:\project\engineer\2.4GCAN\MobileApp\wcan_mobile
$env:JAVA_HOME='E:\dev\jdk17'
$env:ANDROID_HOME='C:\Android\Sdk'
$env:PATH="E:\dev\flutter_sdk\flutter\bin;$env:JAVA_HOME\bin;$env:PATH"
$env:PUB_HOSTED_URL='https://pub.flutter-io.cn'
$env:FLUTTER_STORAGE_BASE_URL='https://storage.flutter-io.cn'
flutter pub get
flutter build apk --release
```

产物：

```text
build/app/outputs/flutter-apk/app-release.apk
```

## 已知限制

- 手机端图表目前没有 PC 端的鼠标悬停十字线；触摸可看当前值，后续可加长按读数。
- 原始报文 CSV 通过系统分享发送文本，不直接写手机文件。
- Release APK 使用 debug keystore 签名。
- 历史回放曲线目录目前是预设 16 条，实时页支持全部已解析数值信号。
- 手机与板子 AP 连接时没有互联网，这是板子 AP 的正常状态。
