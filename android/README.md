# 安卓发送端

把本机屏幕采集、硬编 H.264、按投屏协议 v1 发给接收端。

协议见仓库根目录 [`PROTOCOL.md`](../PROTOCOL.md)。本目录的 `Protocol.kt`
与接收端的 `receiver/src/Protocol.h` 一一对应 —— **改一处必须同步另一处**。

---

## 怎么构建

**用 Android Studio 打开 `android/` 目录**，等它 Sync 完，点绿色的 Run 按钮。
这是唯一推荐的路径 —— Eclipse + ADT 早在 2015 年就被 Google 废弃了，不要用 Eclipse。

命令行也行：

```bash
cd android
./gradlew assembleDebug        # 产物在 app/build/outputs/apk/debug/app-debug.apk
./gradlew assembleRelease      # 正式版（需要自己配签名）
```

### 关于 Gradle wrapper

工程里**没有** `gradlew` 脚本和 `gradle-wrapper.jar`（二进制，没法用文本提供）。
`gradle/wrapper/gradle-wrapper.properties` 也可能缺失。**这会影响命令行构建，
但不影响 Android Studio** —— AS 读到 properties 里的 `distributionUrl` 会自己下载
对应版本的 Gradle，用 Tooling API 直接跑，不走 `gradlew`。

如果 `android/gradle/wrapper/gradle-wrapper.properties` 不存在，自己建一个：

```properties
distributionBase=GRADLE_USER_HOME
distributionPath=wrapper/dists
distributionUrl=https\://services.gradle.org/distributions/gradle-8.9-bin.zip
networkTimeout=10000
validateDistributionUrl=true
zipStoreBase=GRADLE_USER_HOME
zipStorePath=wrapper/dists
```

注意 `https\:` 里的反斜杠是 properties 文件的标准转义，**不能省**。

想用命令行 `./gradlew` 的话，让 Android Studio Sync 一次它会补齐 jar，
或者本机装了 gradle 后执行一次 `gradle wrapper`。

**版本对应关系**：AGP 8.5.x 要求 Gradle 8.7 以上。`build.gradle.kts` 里的
AGP 版本和这里的 Gradle 版本要配套改，不配套时 Gradle 会直接报错告诉你该用哪个版本。

### 其他需要 AS 生成的文件

`local.properties`（里面是 `sdk.dir`）由 Android Studio 自动生成，不需要手工建。

---

## 怎么用

1. 电脑上启动接收端（`receiver/build.sh --run` 或 `touping-receiver`），
   窗口会直接显示本机 IP 和端口（默认 52100）
2. 手机和电脑连同一个 Wi-Fi
3. 打开本应用，填电脑的 IP 和端口
4. 点「开始投屏」，在系统对话框里**允许录屏**
5. 投屏开始。可以切到别的应用，投屏不会中断

停止：回到本应用点「停止投屏」，或从状态栏通知里停止。

---

## ⚠ 必须实机验证的点

以下是写代码时无法确定、必须真机跑过才知道的地方，按重要性排序：

### 1. 编码器是否接受 1440p/120Hz 等极端参数（最可能出问题）

`ScreenCaptureService` 把长边缩到 1920，但如果设备屏幕是 1440p 竖屏，
实际编码尺寸会是 1080x2400 这类**竖长比例**。部分编码器在这种超长宽比下
会初始化失败。失败时会走到「编码器启动失败」状态，真机第一次跑请留意这个提示。

**如果失败**：把 `MAX_LONG_SIDE` 改小（如 1280），或在 `encodeSize()` 里
把宽高各自限制到不超过 1920 和 1088。

### 2. `KEY_LOW_LATENCY` 的实际效果

API 30+ 才设了这个键。部分设备忽略它，部分设备设了之后行为异常
（有报告说某些芯片上会导致首帧延迟反而变大）。真机上对比一下开关前后的延迟。

### 3. 部分设备的编码器不返回 `BUFFER_FLAG_CODEC_CONFIG`，只走 format-changed

`H264Encoder` 两条路都接了，理论上都覆盖。但如果真机上接收端黑屏，
第一件事是看日志里有没有打印「已捕获 SPS/PPS，共 N 字节」——
**没有这行就说明 SPS/PPS 没拿到，接收端必然黑屏。**

### 4. 前台服务在国产 ROM 上的存活

小米、华为、OPPO 等系统对后台进程管控较严。本应用用了前台服务，
理论上不会被杀，但部分 ROM 需要用户在设置里额外允许「后台弹出界面」
或关闭「省电优化」。真机上如果投屏几十秒后自己断了，先查这个。

### 5. Android 14 的前台服务类型限制

`FOREGROUND_SERVICE_MEDIA_PROJECTION` 权限和 `foregroundServiceType="mediaProjection"`
都配了。Android 14 要求**启动前台服务时必须先获得 MediaProjection 授权**，
本代码的顺序是「先拿到授权结果 → 再 startForegroundService」，符合要求，
但这是需要实机确认的点。

---

## 已知的设计取舍

| 取舍 | 原因 |
|---|---|
| 用 TCP 不用 UDP | 协议 v1 的决定，见 PROTOCOL.md 第三节。UDP 留给 v2 |
| 不做音频 | 协议 v1 明确排除 |
| 队列满了丢帧，不排队 | 实时投屏的核心原则，见 `TopLinkClient` 的注释 |
| 每次开始都重新申请录屏授权 | Android 的授权令牌一次性，无法绕过 |
| 竖屏时编码尺寸是竖长比例 | 不做旋转，交给接收端按画面比例显示 |

---

## 调试路径

两端都会落盘裸流。**排查顺序永远是：先确认裸流本身是好的，再怀疑传输，最后怀疑解码。**

如果接收端黑屏或花屏，先把接收端收到的流落盘（`--dump /tmp/recv.h264`），
用 VLC 打开：

- **VLC 能正常播** → 编码和传输都没问题，锅在接收端的解码之后
- **VLC 花屏** → 关键帧缺 SPS/PPS，查 `H264Encoder.withSpsPps()`
- **VLC 打不开** → 数据本身就是坏的，查传输或编码

---

## 目录

```
android/
├── settings.gradle.kts
├── build.gradle.kts
├── gradle.properties
└── app/
    ├── build.gradle.kts
    └── src/main/
        ├── AndroidManifest.xml
        ├── res/layout/activity_main.xml
        ├── res/values/strings.xml
        └── java/com/touping/sender/
            ├── Protocol.kt           协议常量与打包（对应 Protocol.h）
            ├── TopLinkClient.kt      TCP + 协议收发，有界队列丢帧
            ├── H264Encoder.kt        MediaCodec 封装，SPS/PPS 处理
            ├── ScreenCaptureService.kt  前台服务：采集 + 编码 + 发送
            └── MainActivity.kt       界面与授权
```
