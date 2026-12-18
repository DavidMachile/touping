# TouPing 投屏

把手机屏幕投到电脑的低延迟局域网投屏方案。支持 **Android → macOS / Windows**（自研 TCP + H.264 协议）以及 **iPhone → macOS / Windows**（AirPlay 路线 + 可选自研 iOS App）。

```
  ┌─ iPhone / iPad ────────────────┐    ┌─ Android 手机 ──────────┐
  │  系统自带「屏幕镜像」= AirPlay  │    │  android/               │
  │  ← 零代码、免装 App、带声音     │    │  MediaProjection + 硬编  │
  └───────────┬────────────────────┘    └────────────┬────────────┘
              │                                      │
     ┌────────┴─────────┐                            │  TCP :52100
     │                  │                            │  H.264 Annex-B
  Mac 自带接收器    Windows 装 uxplay                │  见 PROTOCOL.md
  （零安装）        （GPL-3.0，见 airplay/）          │
                                                     │
                                    ┌────────────────┴────────────────┐
                                    │                                 │
                              touping-receiver.exe              touping-receiver
                              （Windows）                       （macOS）
                                    └── 同一份代码：receiver/ ──┘
```

---

## 功能特性

- **自研投屏协议 v1**：TCP 单端口（默认 `52100`），握手 + 每帧一个头 + H.264 Annex-B 裸流，实现简单、延迟低、易调试
- **低延迟**：Apple Silicon 上 1080p60 解码 + 转换 + 上屏合计约 5~7 ms/帧（见 [`M1A.md`](M1A.md)）
- **接收端地址提示**：等待连接时窗口中央直接显示本机 IP 和端口（多网卡会列出全部地址），标题栏同步显示，发送端照着填写即可
- **自动发现**：macOS 接收端通过 Bonjour 广播 `_touping._tcp`，iOS 自研 App 可自动发现；Android 端手动填写 IP/端口
- **断线自动恢复**：发送端切后台、锁屏断开后，接收端回到监听状态等待重连；重连后从下一个关键帧恢复画面
- **调试友好**：接收端/测试发送端都支持 `--dump` 落盘裸流，可用 VLC 直接验证数据本身是否正常
- **USB 直连**：Android 可用 `adb reverse tcp:52100 tcp:52100` 走数据线，不经过 Wi-Fi

---

## 仓库结构

```
.
├── README.md              项目总览（本文件）
├── PROTOCOL.md            ★ 自研投屏协议 v1 规范
├── M1A.md                 解码管线测量记录（含实测数据）
├── PLAN.md                调研阶段文档（结论部分已过时，开头有说明）
│
├── airplay/               iOS AirPlay 路线：系统自带屏幕镜像
│   ├── README.md              iOS 投 Mac（零安装）/ 投 Windows（装 uxplay）
│   ├── 01-mac-receiver.sh     检查 macOS 自带 AirPlay 接收器是否已开启
│   └── 03-check-receiver.sh   mDNS 广播诊断
│
├── receiver/              ★ 接收端（macOS / Windows 共用同一份代码）
│   ├── README.md              各平台构建方法、防火墙与排查
│   ├── CMakeLists.txt
│   ├── build.sh               macOS 构建 + 本机端到端回路验证
│   ├── src/
│   │   ├── Protocol.h             协议常量与解析
│   │   ├── TcpVideoSource.*       TCP 收流 -> FFmpeg 解码 -> QImage
│   │   ├── LocalAddresses.*       本机可用 IP 枚举（窗口地址提示）
│   │   └── main.cpp               CLI、逐帧计时、窗口
│   └── tools/testsender.cpp   本机测试发送端（端到端回路的关键）
│
├── android/               ★ Android 发送端（MediaProjection + MediaCodec）
│   ├── README.md
│   └── app/src/main/java/com/touping/sender/
│       ├── Protocol.kt            协议打包（对应 Protocol.h）
│       ├── H264Encoder.kt         MediaCodec 硬编
│       ├── ScreenCaptureService.kt 采集 + 前台服务
│       ├── TopLinkClient.kt       TCP 发送
│       └── MainActivity.kt        填地址 + 开始/停止
│
├── ios/                   iOS 自研发送端（ReplayKit + VideoToolbox，可选路线）
│   ├── README.md
│   ├── project.yml                XcodeGen 配置
│   ├── TouPing/                   容器 App
│   ├── BroadcastExtension/        广播上传扩展
│   └── Shared/                    App Group 配置、Bonjour 发现
│
├── m1a/                   解码管线测量程序（macOS，含 VideoToolbox 硬解后端）
└── dist/                  打包产物说明（二进制见 GitHub Releases）
```

---

## 快速开始

### 1. macOS 接收端

从 GitHub Releases 下载 `TouPingReceiver-mac-arm64.zip`，解压后双击 `TouPingReceiver.app`；
也可以从源码构建：

```bash
brew install qt cmake ninja ffmpeg
cd receiver
bash build.sh          # 只构建
bash build.sh --run    # 构建 + 本机端到端回路验证（不需要手机）
```

> 接收端窗口会直接显示本机 IP 和端口，例如 `192.168.1.20:52100`。
> 首次运行若被 Gatekeeper 拦截：右键 App → 打开。

### 2. Android 发送端

- **直接安装**：从 GitHub Releases 下载 `touping-sender-0.1.0.apk` 安装（Android 8.0+）
- **源码构建**：用 Android Studio 打开 `android/` 目录，Sync 后点 Run；
  或按 [`android/README.md`](android/README.md) 的命令行说明构建

使用步骤：

1. 电脑上启动接收端（默认端口 52100），记下窗口显示的 IP 和端口
2. 手机和电脑连接**同一个局域网**
3. 打开 App，填入电脑 IP 和端口，点「开始投屏」
4. 系统弹窗中允许录屏，即可开始投屏

> USB 直连：`adb reverse tcp:52100 tcp:52100` 后，App 里地址填 `127.0.0.1` 即可。

### 3. iPhone / iPad

**推荐：AirPlay（零安装）**

- 投到 Mac：打开「系统设置 → 通用 → 隔空投送与接力 → 隔空播放接收器」，然后在 iPhone 控制中心 → 屏幕镜像 → 选择这台 Mac
- 投到 Windows：Windows 需安装 AirPlay 接收端（如 uxplay），详见 [`airplay/README.md`](airplay/README.md)

**可选：自研 iOS App**（源码在 `ios/`）

需要自己用 Apple 开发者账号签名（`xcodegen generate` 后设置 Team 和唯一 Bundle ID），从控制中心长按「屏幕录制」选择「投屏」启动。公开仓库不提供带个人签名的 `.ipa`。

### 4. Windows 接收端

macOS 无法交叉编译 Windows 程序，仓库提供完整源码 + CMake + `build.bat`：

- 参见 [`receiver/README.md`](receiver/README.md) 的 Windows 章节，或 Release 里的 `touping-receiver-windows-src.zip`
- 第一次运行务必在 Windows 防火墙弹窗中点击「允许访问」并勾选「专用网络」

---

## 验证状态

| 部分 | 代码 | 构建 | 运行验证 |
|---|---|---|---|
| `m1a/` 解码管线测量 | ✅ | ✅ | ✅ 有实测数据（`M1A.md`） |
| `receiver/` macOS 接收端 | ✅ | ✅ | ✅ 本机回路 1080p60 端到端通过 |
| `android/` 发送端 | ✅ | ✅ | ✅ Android 13 环境实测通过 |
| `ios/` 自研发送端 | ✅ | ✅ | ✅ 真机实测通过（需自行签名） |
| `airplay/` AirPlay 路线 | ✅ 文档 + 脚本 | — | 系统自带能力，未做自动化验证 |
| `receiver/` Windows 接收端 | ✅ | — | ⚠️ 仅提供源码，需在 Windows 上编译 |

---

## 协议摘要

完整规范见 [`PROTOCOL.md`](PROTOCOL.md)。

- 传输：TCP，默认端口 `52100`，大端字节序
- 握手：发送端连上后发送 `TPM1` + 版本 + 编码器 + 设备名 + 宽高帧率；接收端回 `0x00` 表示接受
- 视频帧：每帧 12 字节头（`size` + `ptsUs`）+ H.264 Annex-B 裸流
- SPS/PPS 随关键帧带内发送，接收端可中途接入、丢帧后自愈
- 修改协议时需同步三处实现：`receiver/src/Protocol.h`、`android/.../Protocol.kt`、`ios/.../Protocol.swift`

---

## 排查问题

**永远是：先确认裸流本身是好的，再怀疑传输，最后怀疑解码。**

```bash
# 接收端落盘裸流
./touping-receiver --dump /tmp/recv.h264

# 本机测试发送端
./testsender 127.0.0.1 52100 video.mp4 --dump /tmp/send.h264
```

用 VLC 打开落盘文件：

| VLC 的表现 | 结论 |
|---|---|
| 能正常播放 | 编解码和传输都没问题，问题在接收端解码之后 |
| 花屏 / 只出第一帧 | 关键帧缺少 SPS/PPS |
| 打不开 | 数据本身损坏，检查传输或编码 |

常见问题：

- **接收端一直等待连接**：确认手机与电脑在同一局域网（非访客网络/未开启 AP 隔离）、Windows 已放行防火墙、填的 IP 不是 `127.0.0.1`
- **窗口看不到本机 IP**：确认使用的是最新版本接收端（等待连接时会显示 IP:端口）
- **安卓端连不上**：检查端口是否为 52100、手机是否允许 App 访问局域网
- **iOS 自研 App 扩展列表里没有「投屏」**：必须用 Release 构建，且签名正确

---

## 已知限制

- Android 自研链路**不传输音频**（协议 v1 未包含音频）
- 不支持触控回传，只能在电脑上观看
- Android 端无自动发现，需要手动填写 IP（macOS 接收端提供 Bonjour 广播供 iOS 自研 App 发现）
- 协议 v1 在局域网内**明文传输**，没有加密，请仅在可信网络中使用
- Windows 接收端目前只有软解（`--level 1`），无硬件解码后端
- Mac 预编译包仅支持 Apple Silicon（arm64），Intel 需自行从源码编译
- iOS 自研 App 受 ReplayKit 限制，必须从控制中心启动，且需要自备开发者签名
