# iOS 发送端

> ## ⚠ 当前不投入使用，先读 [`../airplay/README.md`](../airplay/README.md)
>
> **iOS 投屏已经改走系统自带的「屏幕镜像」(AirPlay) 了** —— iOS 端零代码，
> 不需要开发者账号、不用管 7 天签名和 50MB 扩展内存限制，而且自带声音。
>
> 这份代码保留着，是为了将来可能需要 AirPlay 给不了的能力时（录音、
> 触控回传、或者要把 iOS 和安卓统一到同一套自研协议上）不用从头再来。
>
> **现在不要花时间构建它。** 想验证 iOS 投屏，跑 `airplay/01-mac-receiver.sh`。

---

把 iPhone/iPad 屏幕采集、硬编 H.264、按投屏协议 v1 发给接收端。

协议见仓库根目录 [`PROTOCOL.md`](../PROTOCOL.md)。本目录的 `Protocol.swift`
与接收端的 `receiver/src/Protocol.h` 一一对应 —— **改一处必须同步另一处**。

---

## 这个工程为什么这么"碎"

iOS 不允许普通 App 直接录自己的屏幕。唯一合法的途径是
**ReplayKit 广播上传扩展**（broadcast upload extension）—— 一个由系统录屏入口
拉起的独立进程。所以这里必然是**两个 target**：

| target | 干什么 | 谁能启动它 |
|---|---|---|
| `TouPing` | 只负责填地址、存配置、显示操作说明 | 用户点图标 |
| `BroadcastExtension` | 采集 + 编码 + 发送，真正干活的地方 | **只能从控制中心启动** |

这直接决定了一件事：**App 里那个「开始投屏」按钮是不可能存在的。**
任何宣称能在 App 内一键开始的 iOS 投屏，走的都不是这条路。

两者是独立进程，靠 App Group 共享的 `UserDefaults` 传配置（见 `Shared/SharedConfig.swift`）。

---

## 怎么构建

### 前置条件

1. **Xcode**（App Store 装最新版即可）
2. **XcodeGen**：`brew install xcodegen`
3. **Apple 开发者账号**
   - **免费账号就够跑通**，但签名 7 天过期，过期后要重新装一次
   - 真机长期用建议 99 美元/年，签名一年有效，还能用 TestFlight 分发

### 生成工程并编译

```bash
cd ios
xcodegen generate            # 由 project.yml 生成 TouPing.xcodeproj
open TouPing.xcodeproj
```

然后在 Xcode 里：

1. 选中 `TouPing` target → **Signing & Capabilities**
   - Team 选你的账号
   - Bundle Identifier 改成全球唯一的（比如 `com.你的名字.touping`）
2. 选中 `BroadcastExtension` target → 同样操作
   - Bundle Identifier 必须是 `容器App的ID + .broadcast`，**这是硬要求**
3. 两个 target 都要确认有 **App Groups** capability，且值是 `group.com.touping.sender`
   - 免费账号也能建 App Group，但要和上面的 Bundle ID 一起在开发者后台注册
   - 改过 Bundle ID 的话，`Shared/SharedConfig.swift` 里的 `appGroup` 要一起改

> **改了 Bundle ID 之后 `xcodegen generate` 要重跑吗？** 不用。Bundle ID 写在
> `project.yml` 里，直接改 YAML 再 `xcodegen generate` 更省事，也不会漏掉扩展那边。

### 装到手机上

Xcode 选中你的设备 → Run。

首次运行会提示「不受信任的开发者」，去
**设置 → 通用 → VPN与设备管理** 里信任你的开发者证书。

---

## 怎么用

1. 电脑上启动接收端（`receiver/build.sh --run`），窗口会直接显示本机 **IP** 和 **端口**
2. 手机和电脑连**同一个 Wi-Fi**
3. 打开「投屏」App，填地址，点保存
4. **从屏幕右上角下拉出控制中心**
5. **长按**「屏幕录制」按钮（不是点一下）
6. 在弹出列表里选「投屏」，点「开始直播」
7. 第一次会弹**本地网络权限**，必须点允许 —— 点错了要重来（见下面第 1 条）

停止：点屏幕顶部的红色状态栏，或再进一次控制中心点「停止」。

---

## ⚠ 必须真机验证的点

以下是写代码时无法确定、必须真机跑过才知道的地方，按重要性排序。

### 1. 本地网络权限（最可能卡住的地方）

iOS 14 起，连局域网 IP 需要用户授权。已经在两个 Info.plist 里加了
`NSLocalNetworkUsageDescription`，但**广播扩展是独立进程，权限提示归谁弹、
扩展能不能复用容器 App 的授权，这件事我无法从代码上确定。**

**症状**：点了开始直播，顶部红条出来了，但接收端一直「监听中」，两端都不报错。
**排查**：先单独在容器 App 里触发一次连接（比如加个测试按钮），让权限提示弹出来并允许；
或者去 **设置 → 隐私与安全性 → 本地网络**，确认「投屏」是开着的。

如果确认是权限问题且扩展拿不到授权，退路是改用 Bonjour 服务发现
（`NWBrowser`）—— 那条路对本地网络的权限处理不一样。这是备选方案，不是首选。

### 2. 50MB 内存限制

广播扩展有 50MB 硬上限，超了系统直接杀进程，**没有任何回调**。

代码里已经做了该做的（有界丢帧、不缓存、不排队），但**实际占用多少必须测**：
用 Xcode 的 Debug Navigator 挂到扩展进程上看。1080p30 + 8Mbps 应该远低于上限，
但 4K 屏的 iPad 上 ReplayKit 可能送来更大的 buffer，那时要把分辨率降下来
（加一个 `VTPixelTransferSession` 缩放到 ≤1080p）。

**症状**：投屏跑几十秒后突然停，容器 App 没有任何报错。
**排查**：Xcode → Window → Devices and Simulators → 选中设备 → 看崩溃日志里有没有
`BroadcastExtension` 的 `SIGKILL`。

### 3. 横竖屏切换时的尺寸变化

ReplayKit 在设备旋转后会送来不同尺寸的 buffer。`H264Encoder.encode` 里检测到
尺寸变化会重建编码器 —— 逻辑是通的，但**重建期间会丢几帧、并且接收端要等下一个
IDR 才恢复**（最长 1 秒）。真机上转一下屏幕看是不是能自愈。

### 4. `AllowOpenGOP = false` 是否被支持

这个键主要是 macOS 的文档里出现的。设置失败不会报错（代码里当可选参数处理），
但如果不生效，接收端在关键帧之后仍然会花几帧。

**症状**：每次关键帧后画面短暂花屏再恢复。
**排查**：如果确认是这个，退路是强制所有帧都带 SPS/PPS，或者把关键帧间隔调小。

### 5. 长时间投屏的稳定性

ReplayKit 在低电量模式、来电、切后台等情况下行为不同。跑一次 10 分钟以上，
看 `TopLinkClient` 的丢帧计数（`fetchStats`）涨得快不快。

---

## 已知的设计取舍

| 取舍 | 原因 |
|---|---|
| 必须在控制中心手动启动 | ReplayKit 的硬约束，绕不过去 |
| 不做音频 | 协议 v1 明确排除 |
| 队列满了丢帧，不排队 | 50MB 上限下排队等于自杀，见 `TopLinkClient` 注释 |
| AVCC→Annex-B 手动转换 | VideoToolbox 输出格式和协议要求不一致，见 `H264Encoder` 注释 |
| 尺寸必须是偶数 | H.264 的 4:2:0 色度采样要求，奇数会让编码器创建失败 |
| 不做分辨率缩放 | 先保证能跑。要降分辨率时加 `VTPixelTransferSession` |

---

## 调试路径

两端都会落盘裸流。**排查顺序永远是：先确认裸流本身是好的，再怀疑传输，最后怀疑解码。**

接收端黑屏时，先看接收端日志有没有打印握手成功和设备名：

- **没有握手日志** → 连接就没建立，查本地网络权限（第 1 条）
- **握手成功但黑屏** → 查编码器有没有吐出 IDR。在 `H264Encoder.handle` 里
  `if isKeyframe` 分支加一行日志，看有没有打印
- **有 IDR 但没画面** → 接收端 `--dump /tmp/recv.h264` 落盘，用 VLC 打开试试
  - VLC 能播 → 锅在接收端解码之后
  - VLC 花屏 → SPS/PPS 有问题
  - VLC 打不开 → 传输层出了问题

---

## 目录

```
ios/
├── project.yml                       XcodeGen 配置（工程结构的唯一真相）
├── Shared/
│   └── SharedConfig.swift            App Group 配置读写（两个 target 共用）
├── TouPing/                          容器 App
│   ├── App.swift
│   ├── ContentView.swift             填地址 + 操作说明
│   └── Info.plist
└── BroadcastExtension/               广播扩展（真正干活）
    ├── SampleHandler.swift           ReplayKit 入口，把各部件接起来
    ├── H264Encoder.swift             VideoToolbox 硬编 + AVCC→Annex-B
    ├── TopLinkClient.swift           TCP + 协议收发 + 有界丢帧
    ├── Protocol.swift                协议常量与打包（对应 Protocol.h）
    └── Info.plist
```
