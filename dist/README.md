# 投屏打包产物（dist）

各平台的打包产物说明（协议见根目录 [`PROTOCOL.md`](../PROTOCOL.md)）。

> 公开仓库只包含源码；预编译产物可在 GitHub Releases 下载，或按下方说明自行构建。

| 目录 | 产物 | 平台 | 状态 |
|---|---|---|---|
| `ios/` | 源码（需自行签名构建） | iOS 15+（App + Broadcast 扩展） | ✅ 真机实测通过 |
| `android/` | `touping-sender-0.1.0.apk` | Android 8.0+（API 26+） | ✅ Android 13 环境实测通过 |
| `mac/` | `TouPingReceiver.app` + `.zip` | macOS 12+ Apple Silicon | ✅ 端到端验证通过 |
| `windows/` | `touping-receiver-windows-src.zip` | Windows 10/11 64 位 | ⚠️ 源码包，需在 Windows 上编译（无法交叉编译） |

---

## iOS（`ios/TouPing.ipa`）

- 用 Xcode 的 Release 配置构建，**两个 target**：
  - `TouPing`（容器 App，com.touping.sender）—— 自动发现 + 手动填地址
  - `BroadcastExtension`（ReplayKit 广播上传扩展，com.touping.sender.broadcast）—— 采集 + 硬编 H.264 + 发送
- 需要用你自己的 Apple 开发者证书签名（Xcode 里选自己的 Team，或重新 `xcodebuild`）。
  公开仓库不提供带开发签名的 `.ipa`（内含个人设备列表与签名信息）。
- 安装：`xcrun devicectl device install app --device <设备UDID> ios/TouPing.ipa`，
  或把 ipa 拖进 Xcode 的 Devices 窗口。

### 怎么用

1. Mac 上启动接收端（`mac/TouPingReceiver.app` 或 `receiver/build/touping-receiver`）
2. iPhone 上打开「投屏」App，在「自动发现」里能看到 `TouPing <电脑名>`（点一下即可；
   也可以手动填 IP）
3. 控制中心 → 长按「屏幕录制」→ 选「投屏」→ 开始直播

> **注意**：必须用 **Release 构建**。Debug 构建的扩展产物依赖
> `BroadcastExtension.debug.dylib`，ReplayKit 拉不起来（控制中心扩展列表里看不到「投屏」）。

---

## 安卓（`android/touping-sender-0.1.0.apk`）

- Release 构建，用 Android debug keystore 签名（v2/v3 签名方案，已 `apksigner verify` 通过）。
- 已在 Android 13 设备上实测通过：`[recv] 已连接: "Android" 1080x1920 @60 fps`，`ffprobe` 确认 H.264 裸流正常。

### 怎么用

1. 电脑上启动接收端（端口 52100）
2. 打开 App，填**电脑的局域网 IP**（不是 127.0.0.1）和端口 52100
3. 点「开始投屏」→ 系统弹窗里允许录屏
4. 投屏期间保持前台服务运行，切到别的 App 不影响

> ⚠ 安卓端**没有自动发现**，要手填 IP。测试环境可用 `adb reverse tcp:52100 tcp:52100`
> 后用 `127.0.0.1`，真机直接用局域网 IP。

---

## Mac 接收端（`mac/TouPingReceiver.app`、`mac/TouPingReceiver-mac-arm64.zip`）

- 自包含 bundle：Qt 框架（macdeployqt）+ FFmpeg 动态库都已打进 `Contents/Frameworks`，
  无 Homebrew 路径依赖（已验证在 `env -i` 干净环境下能启动并收流）。
- 只支持 **Apple Silicon (arm64)**。要 Intel 版需要在 Intel 机器上重新编译。
- 功能：TCP 收流 → FFmpeg 软解 → 上屏；同时 **Bonjour 广播 `_touping._tcp`**（iOS 自动发现用）。
- **等待连接时窗口会直接显示本机局域网 IP 和端口**（例如 `192.168.1.20:52100`，有多张网卡时列出全部地址），
  发送端照着填写即可；标题栏也会显示 `投屏接收端 — IP:端口，等待连接`。已连接后浮层消失显示画面，断开后自动恢复地址提示。
- 双击 `TouPingReceiver.app` 即可运行；或命令行：
  `TouPingReceiver.app/Contents/MacOS/touping-receiver --port 52100`
- 命令行参数：`--port`、`--level`（1=软解，默认）、`--dump file`（把收到的裸流落盘，可用 VLC 验证）
- 首次运行可能有 Gatekeeper 提示（ad-hoc 签名）：右键 → 打开。

---

## Windows 接收端（`windows/touping-receiver-windows-src.zip`）

macOS 上**无法交叉编译** Windows 可执行文件，所以这里是**完整源码 + CMake + `build.bat`**。

在 Windows（VS 2022 的 x64 Native Tools 命令提示符）里：

```bat
set FFMPEG_ROOT=D:\ffmpeg\ffmpeg-master-latest-win64-gpl-shared
set QTDIR=C:\Qt\6.7.2\msvc2019_64
build.bat
```

产物 `receiver\build\touping-receiver.exe`。

**和 Mac 版的两个差异**：
1. **没有 Bonjour 广播**（`dns_sd` 是 macOS 的，代码在 `#ifdef __APPLE__` 里）→
   Windows 上 iOS 自动发现搜不到，需要在 iPhone 的「投屏」App 里**手动填 Windows 的局域网 IP**
   （Windows 版同样会在窗口里显示本机 IP 和端口）。
2. **没有硬件解码**（只有阶梯 1 软解，`--level 2` 会被拒绝）。软解实测够用。

详细步骤、防火墙放行、排查表见 zip 里的 `README.md`。

---

## 已知没做的事

- Windows 接收端未编译、未实测（本机无 Windows 环境）
- Windows 上没有 Bonjour 自动发现
- 协议 v1 不传音频、不支持触控回传
- 安卓端没有自动发现
- Mac 接收端仅有 arm64 版本
- iOS 自研 App 需要自行签名构建（公开仓库不含带开发签名的 ipa）
