# NBT-CarLink

> **宝马 NBT EVO（ID5 / ID6）原生无线 CarLife+ 车联套件 & 通用 QNX 车机部署助手**

[![Head-Unit Release](https://img.shields.io/github/v/release/chooleys/nbt-car?label=Head-Unit&color=1d4ed8)](https://github.com/chooleys/nbt-car/releases)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/Platform-BMW%20NBT%20EVO%20ID5%2FID6%20(QNX%206.5%20ARMv7)-0f172a)](https://github.com/chooleys/nbt-car)
[![Wireless](https://img.shields.io/badge/Mode-Zero--Hardware%205GHz%20Wi--Fi-16a34a)](https://github.com/chooleys/nbt-car)
[![Android App](https://img.shields.io/badge/Android-Deployer%20App%20v1.3.0-7c3aed)](https://github.com/chooleys/nbt-car/releases/tag/app-v1.3.0)

**NBT-CarLink** 是一套专为 **BMW / MINI / Supra NBT EVO（ID5 / ID6，QNX 6.5.0 ARMv7 `hu-omap`）** 打造的原生无线车机互联方案。  
通过宝马原车自带 5GHz Wi-Fi（`wfd0` / `uap0`）与 TI IVA-HD 硬件 H.264 解码通道，实现**零硬件盒子、免车厂证书授权**的原生无线 **CarLife+** 全屏投屏、整车按键与 6WA 半液晶仪表深度联动，并附带支持多项目部署的安卓伴侣 App。

> [!IMPORTANT]
> **免费开源与防倒卖声明（GPL-3.0）**：本项目依据 **GNU General Public License v3.0 ([LICENSE](LICENSE))** 免费开源，官方唯一仓库为 `https://github.com/chooleys/nbt-car`。**严禁将本项目闭源商用或倒卖牟利**——若您是在闲鱼/淘宝等平台付费购买本软件，说明您已被骗，请立即申请退款！所有自 `v1.3.3` 起发布的官方车机包均附带 ECDSA P-256 数字签名（`.sig`），安卓部署助手会自动核验是否为官方原版。

> [!WARNING]
> **风险与免责声明**：本软件运行在车载信息娱乐主机（QNX）上，刷写或修改车机文件存在系统异常风险，操作前请务必做好备份并自行承担使用风险。本项目为开源技术研究项目，与 BMW AG、BlackBerry QNX、OPPO、百度等厂商无任何官方关联。

---

## 核心特性

### 1. 车机端（`nbt-carlinkd` + `libNbtCarlink.so`）

- **零硬件纯无线互联（免授权）**
  - 原生实现 CarLife+ 7 通道接收端与自动发现信标，直接复用宝马原车 5GHz Wi-Fi Direct（`wfd0`）或 CarPlay 热点（`uap0`）。
  - 重点实测适配 **OPPO Car+**（内置 CarLife+ 通道），兼容主流支持 CarLife+ 协议的手机车联，日常上车可自动无线连接，**无需常驻伴侣 App**。
- **原车硬件解码与原厂风格 ID6 菜单**
  - 直接驱动宝马原车 TI IVA-HD `mm-renderer` + `mdevpush` 硬件 H.264 管线，低延迟全屏渲染（自动识别中控屏分辨率，不依赖原车 CarPlay 激活状态）。
  - 内置与宝马 ID6 视觉统一的原厂风格 **`CarLife+`** 菜单图标、分屏预览卡片与中文/英文设置菜单。
- **整车音频、触控与实体按键深度整合**
  - **原车音频通道**：走宝马原生 A2I 娱乐音频路由，支持导航 TTS 播报自动压低媒体音量（-12dB Ducking）及原车吸顶麦克风语音输入。
  - **操控与快捷键**：支持中控屏多点触控、iDrive 旋钮全向操作与确认、中控台 `MEDIA` / `NAV` / `MAP` 快捷键直达音乐与地图、音量旋钮按压静音并联动暂停/播放。
  - **方向盘与安全让出**：支持方向盘滚轮切歌/暂停、拨号键通话记录防误触保护、语音键直唤手机语音助手；挂倒挡时自动瞬间让出画面至原车倒车影像 / PDC。
- **宝马 6WA 半液晶仪表盘联动**
  - **巡航模式**：实时车速（高响应刷新）、室外温度、续航里程、12V 蓄电池电量（IBS SOC）与海拔高度。
  - **导航模式**：下一路口转向箭头、剩余距离、路名及车况摘要。
  - **整车传感反哺**：支持原车 MOST 车速 + 鲨鱼鳍 GPS 反哺手机导航，以及原车大灯感光自动切换日/夜模式。
- **正式版稳定性与存储保护（`v1.3.x`）**
  - **纯 C ABI 安全插件**：`libNbtCarlink.so` 编译期强制零 `libstdc++` / `_Unwind_` 依赖、严格校验 24 字节 `pluginAppInfo`，内置 2 次启动异常自动熔断保护（`hmi_boot_guard`）。
  - **零磁盘日志写入**：默认静默运行不产生持久磁盘日志，保护车机存储寿命（排障时可通过 SSH 手动传 `--verbose`）。
  - **守护进程自愈看门狗**：非手动停止时若守护进程异常退出，确认后自动拉起（含冷却与次数上限保护）。
  - **自动备份裁剪**：每次部署自动清理旧备份，仅保留最新 2 份。
  - **按需「Wi-Fi SSH 开关」**：ID6 设置内默认关闭，按需开启时通过纯内存 PF 规则放行 `172.16.222.1:22`（不修改磁盘 `pf.conf`）并拉起独立 `sshd`，用完即关，后续升级维护免插 ENET 线。

### 2. 安卓伴侣端（宝马 CarLife+ 部署助手 `app-v1.2.0`）

- **4 分页清爽布局**：`互联` / `部署` / `车机` / `日志`，告别冗长单页。
- **开 4G/5G 流量直连车机 Wi-Fi SSH**：通过 Android `ConnectivityManager` 临时无外网 Wi-Fi 路由租约，无需关闭手机移动数据即可直连 `172.16.222.1:22`。
- **分模式独立记忆 SSH 参数**：支持 `车机 Wi-Fi`、`本机转发`、`ENET 有线` 三种模式，各自独立记住 IP、端口、账号、密码与认证方式。
- **通用 QNX 多项目部署器**：支持添加任意 GitHub Releases 仓库、在家提前离线下载（地库断网直刷）、自动解包 `.tar.gz`/`.tgz`（无需车机内置 `tar`）、单文件 SFTP 上传与 QNX 远程快捷终端。

---

## 系统架构

```mermaid
flowchart LR
  Phone["Android 手机\n(OPPO Car+ / 厂商车联)"]
  WiFi["宝马原车 5GHz Wi-Fi\n(wfd0 172.16.222.1 / uap0 172.16.224.1)"]

  subgraph HU["BMW NBT EVO (QNX 6.5.0 ARMv7 hu-omap)"]
    HMI["HmiMain3D 插件\nlibNbtCarlink.so\n(ID6 菜单 / 设置 / CDS 车况 / 看门狗)"]
    Daemon["守护进程 nbt-carlinkd\n(CarLife+ 7通道 / 信标 / 路由控制)"]
    MMR["TI IVA-HD 硬解\nmm-renderer + mdevpush"]
    Audio["原车 A2I 音频\n媒体 + TTS Ducking + 麦克风"]
    MOST["MOST 总线\niDrive / 方向盘 / 倒车 / 6WA 仪表"]
    PF["pf_carlink\n防火墙 & 按需 Wi-Fi SSH"]
  end

  Phone <-->|"CarLife+ 7Ch (H.264 / PCM / Touch / Nav)"| WiFi
  WiFi <--> Daemon
  HMI <-->|"AF_UNIX IPC"| Daemon
  Daemon --> MMR
  Daemon <--> Audio
  Daemon <--> MOST
  HMI -.->|"按需开关"| PF
```

---

## 兼容性要求

| 项目 | 要求 / 说明 |
| --- | --- |
| **车机平台** | BMW / MINI / Supra **NBT EVO（ID5 / ID6，QNX 6.5.0 ARMv7 `hu-omap`）**，不支持老款 NBT（x86 ID4）与 EntryNav2 |
| **手机端** | 内置 CarLife+ 无线通道的安卓手机（实测重点适配 **OPPO Car+**；兼容支持 CarLife+ 通道的厂商车联） |
| **首次部署** | 需具备一次车机 SSH 访问条件（ENET 线解锁 SSH 或本机授权转发）；刷入 `v1.3.2+` 后可开启中控「Wi-Fi SSH 开关」免线维护 |

---

## 快速开始

### 1. 下载安装包

- **车机端最新版（推荐 `v1.3.2` 及以上）**：前往 [GitHub Releases](https://github.com/chooleys/nbt-car/releases) 下载 `nbt-carlink-qnx-armv7.tar.gz`（也可直接在手机 App 内在线拉取）。
- **安卓部署助手 APK（`app-v1.2.0`）**：前往 [app-v1.2.0 Release](https://github.com/chooleys/nbt-car/releases/tag/app-v1.2.0) 下载 `nbt-carlink-installer-v1.2.0.apk`。

### 2. 首次刷入车机

1. 打开手机 App，进入 **`部署 → 在线版本`**，提前下载最新车机包到手机本地（地库无网时可直接在「离线缓存」刷入）。
2. 进入 **`车机`** 页，选择对应连接方式（`ENET 有线` / `本机转发` / `车机 Wi-Fi`），连接车机 SSH。
3. 切回 **`部署 → 离线缓存`**，点击 **`刷入车机`**（App 会在手机端解包并直传至 `/var/opt/carlink-stage`，自动备份、安装并配置 `pf.conf`）。
4. 刷入完成后，在 **`车机 → 重启车机 → 仅重启界面`** 刷新 ID6 菜单，中控屏媒体/互联菜单中即出现 **`CarLife+`** 图标。

### 3. 日常使用与免线 Wi-Fi SSH 维护

- **日常无线连接**：手机连接一次宝马原车常驻热点 `DIRECT-03-BMWxxxxx`（可在 ID6 `CarLife+ → 设置` 顶部直接查看 Wi-Fi 密码），之后上车自动无线连接并全屏上屏。
- **免线 Wi-Fi SSH**：需要升级车机包或排查时，在中控屏 **`CarLife+ → 设置`** 勾选 **`Wi-Fi SSH 开关 (172.16.222.1:22)`**，手机保持 4G/5G 流量开启的同时连着车机 Wi-Fi，在 App 中切到 `车机 Wi-Fi` 模式直连 `root@172.16.222.1:22` 即可；维护结束后取消勾选开关即可立即关闭 22 端口。

---

## ID6 中控屏设置项一览

进入中控屏 **`CarLife+ → 设置`** 可实时开关以下功能（持久化保存于 `/var/opt/carlink/carlink.ini`）：

| 设置项 | 默认值 | 说明 |
| --- | --- | --- |
| **6WA 仪表盘导航显示** | 开 | 在宝马 6WA 半液晶仪表显示巡航车速/车况与导航转向信息 |
| **倒车自动切换倒车影像** | 开 | 挂倒挡时立即退出投屏图层，优先显示原车倒车影像与雷达 |
| **原车车速 + GPS 反哺导航** | 开 | 将原车 MOST 车速与鲨鱼鳍 GPS 数据反哺给手机导航 |
| **开机自动启动并全屏** | 开 | 车机启动后自动拉起服务并在手机连入时自动切至全屏 |
| **自动切换日 / 夜模式** | 开 | 跟随宝马大灯感光器（CDS）自动切换投屏与仪表日夜主题 |
| **虚拟光标模式** | 关 | 非触屏车型的备用虚拟光标控制模式 |
| **使用 Wi-Fi Direct (`wfd0`)** | 关 | 指定默认接口（守护进程同时监听并自动探测 `wfd0` 与 `uap0`） |
| **Wi-Fi SSH 开关 (`172.16.222.1:22`)** | 关 | 按需在内存中放行 Wi-Fi 22 端口并拉起独立 `sshd`，关闭即收回 |

---

## 仓库目录结构

```text
.
├── headunit/                   # 宝马车机端源码 (QNX 6.5.0 ARMv7)
│   ├── src/daemon/             # nbt-carlinkd 主进程、配置、MOST/6WA 仪表输入
│   ├── src/protocol/           # CarLife+ 7通道服务端与加密握手
│   ├── src/media/              # TI IVA-HD mm-renderer 硬解、A2I 音频、音量条 OSD
│   ├── src/hmi_plugin/         # 纯 C ABI ID6 菜单插件 (libNbtCarlink.so)
│   ├── hmi_assets/             # RHMI XML 描述文件、多语言文案与原厂风格图标资源
│   └── scripts/                # QNX 交叉编译脚本 (build_qnx.sh)、pf_carlink、图标生成脚本
├── mobile-installer/           # 安卓伴侣 App (Expo + React Native + 原生 Kotlin SSH/SFTP 模块)
│   ├── App.tsx                 # 4 分页主界面与分模式 SSH 配置记忆
│   ├── src/                    # 部署脚本模板、类型定义与样式
│   └── modules/enet-ssh/       # 原生 Android Wi-Fi/ENET 路由、JSch SSH/SFTP、GitHub Releases 拉取
├── .github/workflows/
│   ├── publish-release.yml     # 推送 v* 标签自动发布车机包 Release
│   └── build-android-apk.yml   # 推送 app-v* 标签云端自动编译并发布 Android APK
└── scripts/
    └── publish_release.ps1     # 本地手动发布 Release 辅助脚本
```

---

## 构建与发布（开发者）

### 车机端交叉编译（WSL `QNX-Dev`）

```powershell
# 1. 如修改了文案或图标，先重新生成 ID6 资源包
python .\headunit\scripts\gen_hmi_assets.py

# 2. 在 QNX 6.5.0 ARMv7 交叉编译环境中编译并通过纯 C ABI 安全门禁校验
wsl -d QNX-Dev -u root -- bash -c "tr -d '\r' < /mnt/d/anti/car/headunit/scripts/build_qnx.sh > /tmp/build_qnx.sh && chmod +x /tmp/build_qnx.sh && sed -i 's|ROOT_DIR=.*|ROOT_DIR=/mnt/d/anti/car/headunit|' /tmp/build_qnx.sh && /tmp/build_qnx.sh"
```

编译产物自动输出至 `headunit/nbt-carlink-qnx-armv7.tar.gz`，并同步嵌入至 `mobile-installer` 离线兜底资源目录。

### 自动化 GitHub Releases

- **发布车机包**：打 `v*` 标签并推送（例如 `git tag -a v1.3.3 -m "..." && git push origin main v1.3.3`），GitHub Actions 自动发布 `nbt-carlink-qnx-armv7.tar.gz`。
- **编译发布 Android APK**：打 `app-v*` 标签并推送（例如 `git tag -a app-v1.2.1 -m "..." && git push origin main app-v1.2.1`），GitHub Actions 自动执行 `expo prebuild` + Gradle Release 打包并上传 APK 到对应 Release。

---

## 安全机制与排障提示

- **防循环重启熔断**：`libNbtCarlink.so` 加载前会写入 `/var/opt/carlink/hmi_boot_guard`，若连续 2 次未正常初始化完成，插件将自动跳过加载，确保原车系统可正常启动；手动创建 `/opt/carlink/app.disable` 也可临时禁用插件。
- **临时开启调试日志**：正式版默认零磁盘日志。如需排查问题，可通过 SSH 手动前台运行：
  ```sh
  /opt/carlink/nbt-carlinkd --config /var/opt/carlink/carlink.ini --verbose
  ```
- **备份与回滚**：每次刷入都会备份原文件至 `/opt/nbt-carlink-backups` 与 `/var/opt/nbt-carlink-backups`（自动仅保留最新 2 份），如需彻底移除可在手机 App 点击「卸载」。

---

## 官方车机包数字签名验证（防伪与防篡改）

自 **`v1.3.3`** 起，每个官方发布的 `nbt-carlink-qnx-armv7.tar.gz` 均由维护者离线私钥使用 **ECDSA P-256 (`SHA256withECDSA`)** 签名，并在 Release 中附带 `nbt-carlink-qnx-armv7.tar.gz.sig`：

- **官方验证公钥**：[signing/official-public.pem](signing/official-public.pem)
- **公钥 DER SHA-256 指纹**：`a816ce090a1095c7da7bc3074ed29e6774fcfe542c76d772c9480dd09c7c048a`
- **手机 App 自动验签**：使用官方「宝马 CarLife+ 部署助手 (`app-v1.3.0+`)」下载或刷入车机包时会自动核验签名并显示 **「官方原版已验签」**；如文件被第三方篡改或替换，刷入前会弹出强安全警告。
- **命令行手动验签**：
  ```sh
  base64 -d nbt-carlink-qnx-armv7.tar.gz.sig > release.sig
  openssl dgst -sha256 -verify signing/official-public.pem -signature release.sig nbt-carlink-qnx-armv7.tar.gz
  ```

## 开源协议（License）

本项目采用 **[GNU General Public License v3.0 (GPL-3.0)](LICENSE)** 开源许可证。向本仓库提交的 Pull Request / 代码贡献默认遵循同一 GPL-3.0 协议。任何分发或二次修改版本均须完整保留原作者版权声明，并按 GPL-3.0 开放全部衍生源代码。
