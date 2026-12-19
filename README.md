# NBT-CarLink (BMW NBT EVO ID5/ID6 + OPPO Car+)

为宝马 NBT EVO (ID5/ID6, QNX 6.5.0 ARMv7 `hu-omap`) 提供原车硬解无线 OPPO Car+ 车联（零硬件 CarLife+ 7 通道 + ICCOA-v2 双栈）与安卓一键部署/无线投屏伴侣 App。

## 目录结构

- `headunit/`：宝马车机端 QNX 6.5.0 ARMv7 C++11 守护进程（`nbt-carlinkd`）、ID6 中控菜单插件（`libNbtCarlink.so`）、防火墙规则（`pf_carlink`）与交叉编译脚本。
- `mobile-installer/`：Expo (React Native) + 原生 Kotlin 模块（ENET 有线发现与 SSH/SFTP 部署、零硬件 OPPO Car+ 7 通道 Wi-Fi 桥接、直连 `chooleys/nbt-car` Releases 在线选包与提前离线下载）。
- `scripts/publish_release.ps1`：一键将本地编译好的 `nbt-carlink-qnx-armv7.tar.gz` 发布到 GitHub Releases。

## 发布新版本车机包到 GitHub Releases

在 WSL `QNX-Dev` 编译完 `headunit/nbt-carlink-qnx-armv7.tar.gz` 后，可在 https://github.com/chooleys/nbt-car/releases/new 手动上传，或运行：

```powershell
.\scripts\publish_release.ps1 -Repo "chooleys/nbt-car" -Tag "v0.8.0" -Notes "零硬件纯无线 OPPO Car+ 7通道 + 原车硬解"
```

手机 App 打开后会自动直连 `chooleys/nbt-car` 拉取全部在线版本，在家可提前下载到本地，上车断网随时选包刷入。
