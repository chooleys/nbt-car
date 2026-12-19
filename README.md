# NBT-CarLink (BMW NBT EVO ID5/ID6 + OPPO Car+)

私人自用项目：为宝马 NBT EVO (ID5/ID6, QNX 6.5.0 ARMv7 `hu-omap`) 提供原车硬解无线 OPPO Car+ 车联（零硬件 CarLife+ 7 通道 + ICCOA-v2 双栈）与安卓一键部署/无线投屏伴侣 App。

## 目录结构

- `headunit/`：宝马车机端 QNX 6.5.0 ARMv7 C++11 守护进程（`nbt-carlinkd`）、ID6 中控菜单插件（`libNbtCarlink.so`）、防火墙规则（`pf_carlink`）与交叉编译脚本。
- `mobile-installer/`：Expo (React Native) + 原生 Kotlin 模块（ENET 有线发现与 SSH/SFTP 部署、零硬件 OPPO Car+ 7 通道 Wi-Fi 桥接、私有 GitHub Releases 在线选包与提前下载）。
- `scripts/publish_release.ps1`：一键将本地编译好的 `nbt-carlink-qnx-armv7.tar.gz` 发布到您的私有 GitHub Releases。

## 仅自己可用的私有仓库配置指南

1. **在 GitHub 网页新建私有仓库（Private）**
   - 打开 https://github.com/new
   - Repository name 填 `nbt-carlink`（或任意名称）
   - **Visibility 务必选择 `Private`（私有，仅自己可见可用）**
   - 不要勾选 Add README / .gitignore，点 Create repository。

2. **推送本地代码到私有仓库**
   ```powershell
   cd d:\anti\car
   git remote add origin https://github.com/<你的用户名>/nbt-carlink.git
   git push -u origin main
   ```

3. **发布车机包到 GitHub Releases**
   - 在 WSL `QNX-Dev` 编译完 `headunit/nbt-carlink-qnx-armv7.tar.gz` 后，可在 GitHub 网页 Releases 手动上传，或直接运行：
     ```powershell
     .\scripts\publish_release.ps1 -Repo "<你的用户名>/nbt-carlink" -Tag "v0.8.0" -Notes "零硬件纯无线 OPPO Car+ 7通道 + 原车硬解"
     ```

4. **手机 App 访问私有仓库（仅自己可用）**
   - 在 GitHub 创建 **Fine-grained Personal Access Token**：
     - 打开 https://github.com/settings/personal-access-tokens/new
     - Repository access 选择 **Only select repositories** → 只勾选您的 `nbt-carlink` 私有仓库
     - Repository permissions → **Contents** 设为 **Read-only**（手机端只需要只读权限，最安全）
   - 打开手机 App → **「私有 GitHub 车机包仓库」** 卡片：
     - 填入 `<你的用户名>/nbt-carlink` 和刚才生成的只读令牌（仅保存在手机 App 私有存储中，不会上传到任何地方）
     - 点击 **「保存配置并刷新在线车机包列表」**
     - 在家连 Wi-Fi/5G 时点 **「提前下载」** 将任意版本的车机包缓存到手机本地，上车断网即可随时选包刷入！
