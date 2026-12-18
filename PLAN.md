# 手机投屏到电脑（Windows / macOS）——可行性调研与实施计划

> ## ⚠ 这份文档已经过时，先读 `README.md`
>
> 本文是**调研阶段**的产物，写于「还没决定怎么做」的时候。
> 后续需求变了（要求交付 iOS / 安卓 / Windows / macOS **四个端**），
> 方案随之大改。本文保留下来是因为其中的可行性调研和协议分析仍然有效，
> 但**结论部分有几条已经不成立了**：
>
> | 本文的说法 | 现在的情况 |
> |---|---|
> | 「未开始编码」 | 四个端都写了，见 `README.md` |
> | 第 1 条把 AirPlay 列为可选路线 | **已否决**。AirPlay 的价值是手机免装 App，而需求要求必须有手机端 App，前提消失 |
> | 第 4 条「安卓先做」 | 四端并行，见 `README.md` |
> | 第 5 条「Mac 上 iOS 投屏价值有限」 | 仍然成立，但既然四个端都要交付，macOS 接收端照做 |
>
> **当前状态、构建方法、真实验证进度，全部以 `README.md` 为准。**
>
> ---

> 状态：**仅调研与规划，未开始编码**（← 这一行已过时，见上方说明）
> 调研日期：2026-09-23
> 调研环境：macOS + Xcode；当时本机尚未安装 cmake、ninja、ffmpeg、Qt，
> 也没有 Windows 虚拟机（详见下文）。

---

## 一、核心结论（先读这段）

1. **能做，但 iOS 是短板，且无法绕过。** 没有任何官方 API 让第三方 App 把 iPhone 的**整个屏幕**镜像到电脑。只有两条路：
   - 让用户装你的 App，用 **ReplayKit 广播扩展**推流
   - 反向工程 **AirPlay** 协议做接收端（手机端零代码，用户免装 App）

   这是苹果的产品设计，不是技术难度。

2. **越"正规"的路，体验越差。** AirPlay 到 Apple TV 实测 88.7ms；自研 ReplayKit 方案 100–200ms。也就是说免装 App 的破解路线反而比正规 API 快。

3. **镜像画质天花板是 1080p / ~8Mbps（H.264/HEVC）。** AirPlay 镜像协议本身如此，投 4K 做不到。

4. **安卓方向完全可控**，可行性 9/10，是应该先做的部分。

5. **macOS 上 iOS 投屏价值有限**——macOS Monterey 起系统自带 AirPlay 接收。你的产品在 Mac 上的真实价值是「**安卓投 Mac**」。

---

## 二、四条技术路线对比

| 路线 | 手机侧 | 接收端 | 可行性 | 端到端延迟 | 最大问题 |
|---|---|---|---|---|---|
| **A. 安卓自研 App** | MediaProjection + MediaCodec | Win/Mac | **9/10** | 100–250ms（scrcpy 证明可压到 35–70ms） | Android 14+ 每次投屏都要重新弹窗授权；锁屏自动停止 |
| **B. iOS 自研 App** | ReplayKit Broadcast Upload Extension | Win/Mac | **6/10** | 100–200ms | **50MB 内存硬上限，超限直接杀进程，无回调** |
| **C. iOS 免装 App** | 无（手机端 0 代码） | Win/Mac | 自用 **8/10**<br>商用 **4/10** | 100–300ms | 命脉系于 Apple 未承诺的 Legacy Pairing；UxPlay 是 **GPL-3.0** |
| **D. Miracast 白嫖** | 系统自带功能 | Windows 自带 | **3/10** | 243ms 均值 | AOSP 2017 年已删除发射端代码；仅三星/华为等少数保留 |

### 关键证据摘要

**路线 C（AirPlay）**
- UxPlay 官方支持 Windows，但**只测过 MSYS2 + MinGW-64**，官方不发安装包，依赖 GStreamer + Apple Bonjour SDK。
- 社区封装 `leapbtw/uxplay-windows`：提供 MSI / 便携 ZIP / **WinGet 包 `leapbtw.uxplay`**，2.0 起自带 mDNSResponder（不再需要 Apple Bonjour）、Qt6 GUI。
- FairPlay `fp-setup` + playfair 算法**已完整逆向并稳定多年**。
- **重大风险（需上线前自查）**：UxPlay 走 Apple Legacy Pairing，README 明言"不保证未来 iOS 继续支持"。社区报告 iOS 26 镜像异常、**iOS 27 兼容性问题（上游 issue #535：已连接但无视频流）**。此条**未被我直接验证**，动手前必须自己拉最新 issue 确认。
- 商业软件（AirServer / Reflector）的做法不是自研算法，而是从 Apple `fairplayd` 二进制中抽取混淆函数嵌入。
- 中国厂商（乐播/傲软/幕享）**主流是自有 App + 私有协议**，AirPlay 仅作兼容层——即普遍规避纯反向路线。

**路线 B（ReplayKit）**
- 内存硬上限 50MB，超限 `EXC_RESOURCE ... ActiveHard 50 MB (fatal)`，**无回调**。一帧 NV12 全分辨率约 4.4MB，可用不到 5 帧。
- CPU 限制 150 wakeups/秒（300 秒窗口），超限同样被杀。
- 必须用 `VTCompressionSession` 硬编；用 `VTPixelTransferSession` 降到 720p NV12 / 24fps；**禁止缓存/排队 CMSampleBuffer**；禁止像素级旋转（改用 `RPVideoSampleOrientationKey` 传元数据）。
- 实测：峰值稳定在 ~36MB 可连跑 90 分钟不被杀。
- **DRM 内容采不到**（Netflix 等在系统合成器层输出黑帧），且 `UIScreen.isCaptured` 可被 App 反检测。
- 免费 Apple 账号：3 台设备、profile 7 天过期、无 TestFlight。**TestFlight 与上架必须 $99/年付费账号。**
- 注意：`com.apple.developer.broadcast-upload` **不是真实 entitlement**，不要加。

**路线 A（Android）**
- Android 14+ 必须声明 `foregroundServiceType="mediaProjection"`，顺序固定：可见 Activity 内授权 → `startForeground()` → `getMediaProjection()`。
- **consent token 单次使用，每次新建 VirtualDisplay 都要重新弹窗同意。**
- 15 QPR1+ 锁屏自动停止，必须处理 `onStop()`。Play Console 需完成 FGS 类型声明（含演示视频）。
- 编码最佳实践：`KEY_LOW_LATENCY=1`（API 30+）、`KEY_REPEAT_PREVIOUS_FRAME_AFTER`（**仅 surface 输入模式生效**，静态画面省带宽）、VBR 优于 CBR、`max-bframes=0`。
- 传输协议延迟排序：**WebRTC/QUIC（100–500ms）> SRT > RTMP（TCP 队头阻塞，数百 ms–秒级）**。

**路线 D（Miracast）**
- AOSP 2017 年提交 `remove Miracast sender code`（"deprecated for some time"，避免新增 HDCP HAL）。
- Pixel 6 起无 Miracast。Windows"投影到此电脑"是 sink，**只有仍保留发射端的安卓机能连**（三星 Smart View、华为无线投屏）。
- 移除主因：HDCP/安全债、Wi-Fi Direct 功耗与体验、各家推自有协议。

---

## 三、推荐架构：把协议做成产品，平台做成插件

```
        发送端 (Sender)                  网络                接收端 (Receiver)
   ┌──────────────────────┐                          ┌────────────────────────┐
   │ Android App          │                          │ Windows  (Qt 6)        │
   │  MediaProjection     │                          │  FFmpeg D3D11VA 硬解   │
   │  MediaCodec 零拷贝    │──┐                    ┌──│  → 交换链 零拷贝上屏   │
   ├──────────────────────┤  │   统一私有协议       │  ├────────────────────────┤
   │ iOS App              │  ├── (自定义二进制) ────┤  │ macOS    (Qt 6)        │
   │  ReplayKit 广播扩展   │  │  TCP/UDP + 控制信道  │  │  FFmpeg VideoToolbox   │
   ├──────────────────────┤  │                    │  │  IOSurface→Metal       │
   │ [可选] AirPlay 模块    │──┘                    └──│  (iOS 免装入口)         │
   │  (手机端零代码)        │                          └────────────────────────┘
   └──────────────────────┘
```

**技术选型（接收端）**

| 层 | 选择 | 理由 |
|---|---|---|
| 桌面壳 / UI | **Qt 6 (C++/QML)** | 唯一能干净实现"零拷贝硬解直上屏"、无 WebView z-order 冲突；LGPLv3 动态链接可闭源商用、零授权费；包体 50–90MB |
| 解码 | **FFmpeg (libavcodec)** 自行控制管线 | 不引入 GStreamer（Windows 运行时 MSI 达 337MB，且依赖 13 年未更新、许可禁止再分发的 Apple Bonjour SDK） |
| Windows 上屏 | D3D11VA → NV12 `ID3D11Texture2D` → SRV + 像素着色器 → 交换链 | 全程不回读 CPU |
| macOS 上屏 | VideoToolbox → `frame->data[3]` 是 IOSurface-backed CVPixelBuffer → 直导 Metal | 绕过 hwdownload |
| 设备发现 | mDNS（`ETCLabs/mDNSWindows` 或 Rust `mdns-sd`）+ **手输 IP/二维码兜底** | Apple Bonjour SDK 事实上已死（许可禁止再分发） |
| 分发 | Windows: Inno Setup（内建 SignTool，可插防火墙规则）；macOS: DMG + 公证 | |

**备选方案**
- 团队是 Web/Rust 背景且体积优先 → **Tauri 2 + 原生子窗口渲染**（注意：官方明确说 webview OSR **不支持且可能永不支持**）
- 只想最快跑通 MVP 验证延迟 → **Flutter + media_kit (libmpv)**，硬解现成

**明确不推荐**：Electron（包体 80–150MB、内存 150–300MB，视频同样要开原生子窗口）、Avalonia/.NET、PySide6。

---

## 四、里程碑计划（每步自带可执行的验收标准）

> 原则：**每个里程碑都必须能独立运行并观察到结果**，不通不往下走。

### M0 · 环境与骨架
- 装 Qt6 / FFmpeg / CMake；编译出空窗口程序
- **验收**：Windows 上得到 `.exe`，macOS 上得到 `.app`，各能弹出空白窗口

### M1 · 视频管线打通（本地，无网络）★技术风险中心

用一段 H.264 测试片源，接收端硬解 + 零拷贝上屏，并建立可复用的耗时测量脚手架。

**M1 拆成两段做**，因为验证 D3D11VA 需要有 Windows 机器，而架构骨架可以在 Mac 上先打通：

| 子步骤 | 平台 | 验证什么 | 验收标准 |
|---|---|---|---|
| **M1a** | macOS（本机可测） | FFmpeg 硬解 → GPU 纹理 → 零拷贝上屏的**架构骨架**、耗时测量方法、Qt 集成方式 | VideoToolbox 硬解 1080p60 上屏，CPU < 5%，逐帧打印解码/上屏耗时 |
| **M1b** | Windows（**需真机**） | D3D11VA 后端 —— 真正的项目风险 | D3D11VA 硬解 1080p60，CPU < 5%，GPU 可见解码占用，不掉帧 |

**关键设计：平台后端必须是可替换的抽象层。** 解码器设备类型 + 纹理导入方式做成两个实现，M1a 的协议层、帧队列、计时器、Qt 窗口集成全部复用。

**跨平台上屏的候选方案（M0 时定）**
1. **Qt 6.7+ `QRhiWidget` + `QRhiTexture::createFrom`** —— 用 Qt RHI 做统一抽象，Metal / D3D11 各自由 RHI 后端处理。若可用，是最干净的路。*（QRhiWidget 引入版本需在 M0 核实）*
2. **拿原生窗口句柄自绘** —— `HWND` 走 D3D11 交换链、`NSView` 走 Metal。可控性最高，代码量更大。

**M1 必须先建立的东西（否则后面全靠猜）**
- 逐帧计时：解码耗时 / 上屏耗时 / 队列等待，打印到 stderr
- 掉帧计数器 + 首帧延迟
- 测试素材：固定 1080p60 H.264 文件（含静态画面段，用于验证 `KEY_REPEAT_PREVIOUS_FRAME_AFTER` 类优化的收益）
- 基线对照：**先用软解跑一遍拿到基线数字**，再开硬解对比。没有基线的"CPU < 5%"没有意义。

### M2 · 网络链路（先回环，再局域网）
- 自定义极简协议（参考 scrcpy：`[type][flags][pts][size][payload]`），TCP 起步 + `TCP_NODELAY`
- **验收**：Mac 上用 ffmpeg 推流模拟发送端 → Windows 接收，局域网 1080p60 稳定播放；记录端到端延迟与丢包表现

### M3 · 设备发现 + 简洁 UI
- mDNS 广播；手动输入 IP / 二维码配对兜底；安装时自动写防火墙规则
- 防火墙命令须**同时含 `advfirewall` 和 `firewall` 两个关键字**：
  ```
  netsh advfirewall firewall add rule name="X" dir=in action=allow protocol=UDP localport=5353 profile=private
  ```
- **验收**：两台机器互相可见、一键连接；干净系统上安装后无需手动配防火墙

### M4 · Android 发送端
- MediaProjection + MediaCodec（Surface 零拷贝输入）+ `KEY_LOW_LATENCY` + `KEY_REPEAT_PREVIOUS_FRAME_AFTER`
- **验收**：真机投到 Windows，实测端到端延迟；切后台 / 锁屏 / 旋转 / 重新授权均不崩溃

### M5 · macOS 接收端
- VideoToolbox 解码路径 + IOSurface→Metal 上屏
- **验收**：同一台安卓机投到 Mac，功能与 Windows 端对齐

### M6 · iOS（两条路，见决策点）
- **6a ReplayKit**：50MB 红线调优、VideoToolbox 硬编、720p 降采样、双音频流、旋转元数据处理
  - **验收**：iOS 真机连续投 30 分钟不被系统杀；实测延迟
- **6b AirPlay 接收模块**：免装 App 入口
  - **验收**：iPhone 控制中心 → 屏幕镜像 → 选中电脑，免装直接出画

### M7 · 打包与分发
- Inno Setup + 防火墙规则 / DMG + 公证
- **验收**：干净的 Windows 机器上双击安装即可使用

---

## 五、风险登记册

| # | 风险 | 影响 | 应对 |
|---|---|---|---|
| 1 | **iOS 系统更新破坏 AirPlay 兼容**（iOS 26/27 已现裂缝） | 免装路径集体失效 | 双路冗余：ReplayKit 作为保底；上线前必须自查 UxPlay 最新 issue |
| 2 | **UxPlay 是 GPL-3.0** | 传染性许可，闭源商用受限 | 自用无所谓；商用需三选一：① 你的 App 也开源 GPL-3.0 ② 独立进程调用（法律灰区）③ 自研 AirPlay 接收端 |
| 3 | ReplayKit 50MB 内存红线 | 进程被静默杀死 | 720p NV12 / 24fps、不缓存 sample buffer、循环 autoreleasepool |
| 4 | DRM 内容黑屏 | Netflix 等采不到 | 无解，属平台硬限制；文档明确说明 |
| 5 | Windows 代码签名 | SmartScreen 拦截 | **EV 证书自 2024 年起不再免检**，与 OV 同一套信誉积累，实测需数月。可先上 Microsoft Store（MSIX 免费重签、无警告） |
| 6 | 反向工程 AirPlay 的法律灰区 | — | 未发现 Apple 对 UxPlay/RPiPlay 的实际诉讼或 DMCA 记录（此为"无公开记录"，非"不存在"） |
| 7 | 本机无法验证 Windows 硬解 | M1 卡死 | **需要一台真实 Windows 机器**；VM 里通常拿不到 D3D11VA |

---

## 六、工作量估算

| 模块 | 人周 |
|---|---|
| iOS 扩展端（内存调优、双流音频、旋转、签名） | 6–10 |
| Android 端（MediaCodec + 传输） | 3–5 |
| 接收端 + 信令 | 2–4 |
| **合计** | **11–19 人周** |

不含 UI 打磨与长期兼容性维护。

---

## 七、如何给 AI 下达可准确执行的指令

### 7.1 规格模板

```
【目标】一句话：谁，在什么场景，用这个功能干什么
【当前状态】涉及哪些文件/模块，现在是什么样
【验收标准】可执行、可观察的判断
        例：iPhone 15 投到 Windows 11，1080p@60，连续 30 分钟不中断，
            端到端延迟 < 200ms，ffprobe 测码率稳定在 6–8Mbps
【约束】技术栈、不能引入的依赖、性能/体积预算、许可证要求
【范围外】明确不做什么（防止发散）
【环境】我能提供哪些真机/系统用于测试
```

### 7.2 三条铁律

1. **一次只让 AI 做一件事，每件事自带验收标准。** "做一个投屏软件"这种指令必然失控；"实现 M1，让 FFmpeg 在 Windows 上用 D3D11VA 硬解这段测试片并上屏，打印每帧耗时"才能准确执行。
2. **要求先跑通再优化。** 明确说"先让它显示出来，不要先做控制器/多设备/美化"。
3. **要求不确定时先问，不要猜。** 尤其在协议细节、平台 API 限制上，猜错的代价是返工一整个里程碑。

### 7.3 可直接粘贴的示例指令

> **M1 指令**
> 「实现里程碑 M1。目标：在 Windows 上用 Qt6 + FFmpeg 播放一段本地 H.264 1080p60 测试文件，使用 D3D11VA 硬解，解码后的 NV12 纹理零拷贝直接渲染到 Qt 窗口，不要回读 CPU。要求打印每帧的解码耗时和上屏耗时。先给设计说明和文件结构，我确认后再写代码。验收标准：CPU 占用 < 5%，1080p60 不掉帧。」

> **M4 指令**
> 「实现里程碑 M4 的 Android 发送端。目标：MediaProjection 采集 + MediaCodec 以 Surface 零拷贝输入硬编 H.264，启用 KEY_LOW_LATENCY，通过我们 M2 定义的自定义协议推到接收端。先说明 Android 14 的前台服务类型声明和授权流程顺序，我确认后再写代码。约束：minSdk 29，targetSdk 最新。范围外：不做音频、不做美颜、不做录制。」

---

## 八、已决策 / 待决策

### 已定（2026-09-23）

| 项 | 决定 | 直接后果 |
|---|---|---|
| **用途** | **小范围分享给朋友** | 法律上构成分发 → **GPL-3.0 必须处理**；需要 $99/年苹果开发者账号；Windows 需代码签名 |
| **iOS 路线** | **免装优先（AirPlay）** | 走反向工程接收端。**注意：这与"分享给朋友"存在张力，见下方风险 2** |
| **开发背景** | **会 C++ / Qt** | 确认走 Qt 6 C++ + FFmpeg 主方案，不降级到 Flutter |
| **首个交付** | **先只做 M1 技术验证** | 暂不写安卓/iOS 端、不做 UI、不定协议 |

### 因"分享给朋友"而新增的两个必办事项

1. **GPL-3.0 传染问题必须解决。** UxPlay 是 GPL-3.0，一旦集成进你的软件并分发给朋友，你的软件整体需以 GPL-3.0 开源。可选出路：
   - 接受开源（对分享给朋友来说完全可行，也是最省事的）
   - 把 AirPlay 接收做成**独立进程**，与主程序仅通过 socket 通信（常见做法，但法律上是灰区）
   - 自研 AirPlay 接收端（工作量大幅增加）
2. **签名。** 苹果侧：$99/年 + 免费账号只能 3 台设备且 7 天过期。Windows 侧：**EV 证书自 2024 年起不再免检**，与 OV 共用同一套信誉积累，纯为绕 SmartScreen 买 EV 已无意义；可考虑先上 Microsoft Store（MSIX 免费重签、无 SmartScreen 警告）。

### 待决策

- [ ] **有没有真实的 Windows 机器？** —— M1b 的硬前置条件，见下节
- [ ] AirPlay 接收端的 GPL-3.0 出路选哪条（建议：直接开源）
- [ ] 跨平台上屏方案选 QRhiWidget 还是原生句柄（M0 时定）

### 环境缺口（M0 待补）

调研时环境缺 cmake / ninja / ffmpeg / Qt，且**无任何 Windows 环境**。

**M1 的现实困境**：M1 的价值就是验证 Windows 上的 D3D11VA 零拷贝硬解，但没有 Windows 环境就验证不了。三条出路：

| 方案 | 说明 | 评价 |
|---|---|---|
| **A. 先在 Mac 做 M1a** | 打通架构骨架 + 测量方法 + Qt 集成，D3D11VA 后端留成可替换实现，Windows 机器到位后补 M1b | **推荐**。M1a 与平台无关的部分（协议层、帧队列、计时、Qt 窗口集成）可完全复用，不是白干 |
| **B. 先搞到 Windows 机器** | 直击风险 | 最干净。真机远优于虚拟机——**VM 里通常拿不到 D3D11VA** |
| **C. 云 Windows + GPU** | 需 GPU 直通，成本高、验证麻烦 | 不推荐 |
