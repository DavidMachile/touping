# 接收端（Windows / macOS 共用）

收 TCP 流 → FFmpeg 解码 → 上屏，逐帧计时。协议见仓库根目录
[`PROTOCOL.md`](../PROTOCOL.md)。

**Windows 和 macOS 用的是同一份代码。** 唯一分平台的地方是硬件解码后端
（macOS 是 VideoToolbox，Windows 尚未实现，见文末）。

---

## 先跑本机回路，再连手机

不管在哪个平台，**第一件事都是跑本机回路**：

```bash
# macOS
cd receiver && bash build.sh --run
```

会弹出一个窗口放 30 秒测试图案。**这一步不通过就别去连手机了** ——
它验证的是协议、传输、解码、上屏整条链路，手机端接入后出问题，
就能确定锅在手机端。

---

## macOS

```bash
brew install qt cmake ninja ffmpeg
cd receiver && bash build.sh        # 只构建
cd receiver && bash build.sh --run  # 构建 + 本机回路
```

`build.sh` 会把所有东西都处理好（测试素材、CMake 配置、构建）。

---

## Windows

### 1. 装依赖

| 依赖 | 怎么装 |
|---|---|
| **Visual Studio 2022** | 装「使用 C++ 的桌面开发」工作负载 |
| **CMake** | cmake.org 下载安装包，安装时勾选「加入 PATH」 |
| **Ninja**（可选） | `winget install Ninja-build.Ninja`。不装就用 VS 生成器 |
| **Qt 6** | 见下 |
| **FFmpeg** | 见下 |

**Qt 6**：最简单是用官方在线安装器（qt.io），勾选 MSVC 2019/2022 64-bit 那一组。
装完记住路径，比如 `C:/Qt/6.7.2/msvc2019_64`。

**FFmpeg**：要的是**带头文件和 .lib 的完整包**，不是只有 exe 的版本。

- BtbN 的 `ffmpeg-master-latest-win64-gpl-shared.zip`
- 或 gyan.dev 的 `ffmpeg-*-full_build-shared.7z`

解压后目录里应该有 `include/`、`lib/`、`bin/` 三样。记下这个路径。

> **为什么不能直接用 `winget install ffmpeg`**：那种只装 exe，没有开发用的
> 头文件和导入库，编译时 `find_path` 会找不到 `libavcodec/avcodec.h`。

### 2. 目录结构要对

`receiver/` 引用了 `../m1a/src` 下的三个模块，**必须保持这个结构**：

```
<某个目录>/
├── receiver/
└── m1a/
    └── src/
```

少了 `m1a/src`，CMake 会直接报错并告诉你原因（不是一堆找不到头文件的编译错误）。

### 3. 编译

在「x64 Native Tools Command Prompt for VS 2022」里执行（这样 MSVC 的环境变量才是对的）：

```bat
set FFMPEG_ROOT=D:\ffmpeg\ffmpeg-master-latest-win64-gpl-shared
set QTDIR=C:\Qt\6.7.2\msvc2019_64

cd <某个目录>\receiver
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_PREFIX_PATH=%QTDIR%
cmake --build build
```

不用 Ninja 的话，把 `-G Ninja` 换成 `-G "Visual Studio 17 2022" -A x64`，
后面的 `cmake --build build` 加 `--config Release`。

### 4. 把 DLL 拷到 exe 旁边

编译能过，但一运行就报「找不到 avcodec-61.dll」之类 —— 因为运行时还得有动态库：

```bat
copy %FFMPEG_ROOT%\bin\*.dll build\
windeployqt build\touping-receiver.exe
```

`windeployqt` 是 Qt 自带的工具，负责把 Qt 的 DLL 和插件拷过去。

### 5. ⚠ 放行防火墙

**这是 Windows 上最容易卡住的一步。**

第一次运行 `touping-receiver.exe` 时，Windows 会弹一个防火墙对话框问
「是否允许此应用通过防火墙」。**必须点「允许访问」，并且至少勾上「专用网络」。**

点错或点掉的后果：接收端自己显示「正在监听」，手机也显示「已连接」以外的状态，
两边都不报错，但就是连不上 —— 因为包在电脑这一侧就被防火墙丢了。

补救办法（管理员权限的 PowerShell）：

```powershell
# 先看看有没有被拒绝的规则
Get-NetFirewallRule -DisplayName "*touping*" | Format-Table DisplayName, Action, Profile

# 没有就自己加一条
New-NetFirewallRule -DisplayName "touping-receiver" -Direction Inbound ^
    -Protocol TCP -LocalPort 52100 -Action Allow -Profile Private, Domain
```

### 6. 中文乱码

接收端往 stderr 打的是 UTF-8，Windows 控制台默认不是 UTF-8。先执行一次：

```bat
chcp 65001
```

不然 `[recv] 已连接` 会显示成乱码（不影响功能，只是看不懂）。

### 7. 命令行参数

```bat
touping-receiver.exe --port 52100 --dump recv.h264
```

| 参数 | 说明 |
|---|---|
| `--port` | 监听端口，默认 52100 |
| `--level` | **Windows 上只能是 1**（软解）。填 2 会被直接拒绝并说明原因 |
| `--dump` | 把收到的裸流落盘，可以用 VLC 打开验证数据本身是好的 |

---

## iOS 投屏到 Windows 的完整流程

1. **在 Windows 上编好接收端**（上面第 1–4 步），双击运行
2. **看接收端窗口**，会直接显示本机 IP 和端口（如 `192.168.1.20:52100`，标题栏同步显示），照着填即可
3. **查这台 Windows 电脑的局域网 IP**：
   ```bat
   ipconfig
   ```
   找「无线局域网适配器 WLAN」下面的 IPv4 地址，形如 `192.168.1.10`。
   **不要用 `127.0.0.1`** —— 那是本机自己，手机连不上。
4. **确认手机和电脑连的是同一个网络**。手机要连 Wi-Fi（不是蜂窝数据），
   而且不能是「访客网络」—— 很多路由器的访客网络开了 AP 隔离
   （同一个 Wi-Fi 下设备互相 ping 不通），开了就连不上。
5. **在 iPhone 上打开「投屏」App**，填第 3 步的 IP，端口 `52100`，点保存
6. **从手机屏幕右上角下拉出控制中心 → 长按「屏幕录制」→ 选「投屏」→ 开始直播**
7. 第一次会弹**本地网络权限**，必须点允许

接收端窗口标题会变成「投屏 — <你的 iPhone 名字> (1920x1080 @30)」，
画面出来。stderr 每秒打印一行 `[stats] ... 合计 avg=X ms`。

**连不上时按这个顺序查**：

| 现象 | 先查什么 |
|---|---|
| 接收端一直「等待连接」 | 防火墙（第 5 步）→ 手机和电脑真的在同一网络吗 |
| 手机端报「连不上接收端」 | IP 填错？用了 `127.0.0.1`？ |
| 连上了但黑屏 | 接收端有没有打印「已连接…」？有的话看编码侧；没有就是没连上 |
| 黑屏但不报错 | 接收端起 `--dump recv.h264`，用 VLC 打开看数据本身是不是好的 |

**「先确认裸流本身是好的，再怀疑传输，最后怀疑解码」** —— 这个顺序能省掉大量猜测。

---

## Windows 上没有硬件解码

`--level 2/3`（硬解）在 Windows 上**未实现**。`HwBackend` 抽象已经留好了位置：

```
m1a/src/HwBackend.cpp 的 createBackend()
    case 2/3:
        #if defined(__APPLE__)  → VideoToolbox
        #else                   → 需要在这里补一个 D3D11 后端
```

补上之后，`TcpVideoSource` / `FrameStats` / `VideoWidget` **一行都不用改** ——
这正是当初做这层抽象的目的。

**但这不影响能用。** 软解在 M1a 实测是 5.2ms/帧（单核 33%），
对着 16.7ms 的帧预算绰绰有余。硬解省的是那 ~1.5ms 和一部分 CPU，
对「能不能用」没有影响。Windows 上先跑软解完全够。

---

## 构建脚本说明

`build.sh` 是给 macOS / Linux 用的 bash 脚本。Windows 上用上面的 cmake 命令，
或者在 Git Bash 里跑它（但 `brew --prefix qt` 那行在 Windows 上没意义，
得改成 `-DCMAKE_PREFIX_PATH=%QTDIR%`）。
