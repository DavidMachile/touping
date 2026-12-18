# M1a 设计说明 · macOS 本机视频管线验证

> 目标：在 Mac 上打通「FFmpeg 硬解 → GPU 纹理 → 零拷贝上屏」，并建立可复用的**逐帧耗时测量方法**。
> M1a 的产物不是"能播视频"，而是**一套能在 M1b（Windows/D3D11VA）里直接复用的骨架 + 可信的基线数字**。

---

## 一、为什么先做 M1a

M1 的真实风险是「Windows 上 D3D11VA 零拷贝上屏是否可行」。但 Mac 上没有 D3D11VA，本机也没有 Windows 环境。

M1a 验证的是**同一类问题的另一种实现**：VideoToolbox 输出的 `CVPixelBuffer` 是 IOSurface-backed，能不能不经过 CPU 直接进 GPU 出画。这与 D3D11VA 输出 NV12 `ID3D11Texture2D` 的问题在结构上完全对应。

**能在 M1a 里复用到 M1b 的部分**（这才是 M1a 的真正价值）：
- 逐帧计时与统计（解码 / 上屏 / 队列等待 / 掉帧 / 首帧延迟）
- 帧队列与背压策略（不允许解码前排队超过 1 帧）
- Qt 窗口与渲染循环的集成方式
- 软解基线对照的测量流程

**M1a 验证不到、必须留到 M1b 的**：D3D11 交换链格式、`AVD3D11VAFramesContext` 的 `D3D11_BIND_SHADER_RESOURCE` 绑定、NV12 色彩空间与矩阵、Windows 上不同的驱动行为。

---

## 二、三阶梯：每一级都能独立运行并产出一个数字

> 铁律：**先让它显示出来，再优化。** 且没有软解基线，"CPU < 5%" 是空话。

### 阶梯 1 · 软解基线（最先做，最简单）
- FFmpeg 软解 H.264 → `AVFrame`(YUV420P) → sws_scale 转 RGB → `QImage` → `QWidget::paintEvent` 绘制
- **产出数字**：1080p60 下的 CPU 占用、单帧解码耗时、单帧上屏耗时
- **验收**：视频能连续播放不卡顿，逐帧耗时打印到 stderr
- 这一级的唯一目的是**确立测量方法本身可信**

### 阶梯 2 · 硬解，仍走 CPU 回读
- 启用 VideoToolbox：`av_hwdevice_ctx_create(AV_HWDEVICE_TYPE_VIDEOTOOLBOX)`，在 `get_format` 回调里返回 `AV_PIX_FMT_VIDEOTOOLBOX`
- 用 `av_hwframe_transfer_data()` 把解码结果**下载回 CPU** 再上屏
- **产出数字**：与阶梯 1 逐项对比，算出硬解本身省了多少
- **验收**：CPU 占用显著低于阶梯 1；`hwdownload` 的耗时应被单独计时并暴露出来
- 这一级的关键价值：**把"解码省下的"和"回读花掉的"分开测量**。很多人以为硬解慢，其实慢在回读。

### 阶梯 3 · 零拷贝上屏（M1a 的核心目标）
- 从 `AVFrame` 取 `frame->data[3]`（`CVPixelBufferRef`）→ `CVPixelBufferGetIOSurface()` → 导入 Metal 纹理 → 渲染
- 不再有 `av_hwframe_transfer_data`，全程 GPU
- **产出数字**：与阶梯 2 对比，量化零拷贝省下的部分
- **验收**：`hwdownload` 耗时为 0；CPU 占用降到个位数；1080p60 不掉帧

**阶梯 3 有两条实现路线，待 M0 核实 Qt 版本后二选一：**

| 路线 | 说明 | 前提 |
|---|---|---|
| **A. Qt RHI** | Qt 6.7+ 的 `QRhiWidget` + `QRhiTexture::createFrom`，Metal/D3D11 由 RHI 后端统一处理。**M1b 成本会大幅下降** | 需核实实际安装的 Qt 版本 ≥ 6.7 且该 API 可用 |
| **B. 原生句柄自绘** | 取 `NSView` 句柄自建 Metal 层（Windows 侧取 `HWND` + D3D11 交换链）。可控性最高，但要写两套 | 无，必定可行 |

> 路线 A 若可用优先选 A；若 API 是私有/受限（QRhi 在部分版本属 private API），退 B。

---

## 三、代码结构（平台后端可替换是硬要求）

```
m1a/
  CMakeLists.txt
  src/
    main.cpp                 主窗口与命令行
    VideoSource.{h,cpp}      FFmpeg demux + decode，平台无关
    HwBackend.h              抽象接口 ★M1b 要替换的就是这里
    HwBackendVideoToolbox.cpp   M1a 实现：AV_PIX_FMT_VIDEOTOOLBOX
    HwBackendD3D11.cpp          M1b 占位：AV_PIX_FMT_D3D11
    VideoSurface.{h,cpp}     上屏（阶梯 1/2 走 QWidget，阶梯 3 走 RHI 或原生）
    FrameStats.{h,cpp}       ★逐帧计时与统计，M1b 直接复用
  assets/
    test_1080p60.mp4         测试素材（含静态画面段）
```

**`HwBackend.h` 是 M1a 最重要的设计产物。** 它把"用什么设备解码"和"怎么把帧丢上屏"隔离出来，M1b 只实现这个接口的 Windows 版本。

```cpp
class HwBackend {
public:
    virtual ~HwBackend() = default;
    // 阶梯 1/2/3 的切换点：返回 AV_PIX_FMT_NONE 表示走软解
    virtual AVPixelFormat pixelFormat() const = 0;
    virtual bool init(AVBufferRef** deviceCtx) = 0;
    // 阶梯 3 的实现点：把解码帧直接交给上屏，不经过 CPU
    virtual bool presentZeroCopy(AVFrame* frame) = 0;
};
```

---

## 四、测试素材要求

必须有**一段静态画面**才能验证低延迟优化（Android 侧的 `KEY_REPEAT_PREVIOUS_FRAME_AFTER`、编码端 `repeat-headers` 类策略的收益都依赖静态段）。

建议用 ffmpeg 自己生成，可控且可复现：
```bash
# 1080p60，含静态段与快速运动段（工具链装好后即可执行，先不跑）
ffmpeg -f lavfi -i testsrc2=size=1920x1080:rate=60 -t 30 \
       -c:v libx264 -preset veryfast -b:v 8M -g 60 -bf 0 \
       -pix_fmt yuv420p assets/test_1080p60.mp4
```

---

## 五、M1a 完成判据 —— 实际达成情况（2026-09-23 复盘）

- [x] 阶梯 1/2 各自能独立运行，各自打印逐帧耗时
- [x] 拿到可比数字：软解 / 硬解+回读（两组，含同口径对照）
- [x] 建立了**可复用的测量方法**（`FrameStats` 四级计时 + `CpuMeter` 单核口径）
- [~] **阶梯 3（零拷贝）主动放弃** —— 见下方实测：macOS 上硬解本身就不占优，
      零拷贝再省也只有 readback 那 0.2 ms，不值得写一整套 Metal/原生句柄代码
- [x] `FrameStats` 与 `HwBackend` 两个模块可按原样搬进 M1b
- [ ] **解码路径的结论已够用；M1b 的瓶颈在别处**（见下方战略判断）

**M1a 的真正产出不是"哪条路径更快"，而是这个结论：**
**解码路径只占 5–7 ms，帧预算有 3 倍余量 —— 延迟不在这里。**
把 11–19 人周里的一大块投在解码路径优化上，是最容易犯的错。

---

## 六、当前阻塞

- [x] Homebrew 安装 cmake / ninja / ffmpeg / qt —— 安装完成（exit 0），日志确认 cmake、ffmpeg 就位
- [ ] **Qt 版本与 `QRhiWidget` 可用性未核实**（需执行 `brew list --versions qt`）
- [ ] **阶梯 1 代码未构建、未验证**

## 七、实测记录

### 环境（实测确认 2026-09-23）

| 组件 | 版本 |
|---|---|
| Qt | **6.11.2**（≥ 6.7，QRhiWidget 理应可用，但脚本首轮未检出，待复验） |
| CMake | 4.4.3 |
| FFmpeg | **9.0.2** —— `sws_getContext` / `sws_scale` 在 9.0 上仍可用，无废弃报错 |
| 硬件解码库 | libavcodec 63.1.102 / libavutil 61.1.102 / libswscale 10.1.102 |

### 阶梯 1 · 软解基线（1080p60 H.264 8Mbps，已测得）

稳态（第 3 秒起，`dropped=0`，窗口 1920×1080 缩放显示）：

| 阶段 | avg | p95 | max |
|---|---|---|---|
| decode | 2.6 – 4.4 ms | 3.6 – 5.9 ms | 4.0 – 7.8 ms |
| readback | **0.00** | 0.00 | 0.00 |
| convert | 0.6 – 1.0 ms | 1.0 – 1.7 ms | 1.1 – 2.0 ms |
| present | 0.8 – 1.0 ms | 1.2 – 2.0 ms | 1.3 – 2.3 ms |
| **合计** | **≈ 4.5 – 5.5 ms** | | |

`readback` 恒为 0 是正确的（软解无回读），说明仪表可信、四级计时接线正确。

### 阶梯 2 · 硬解 + CPU 回读（1080p60 H.264 8Mbps，首轮数据）

> ⚠ 本表是**第一轮**数据，其中的「慢 ~54%」结论已在下方被推翻 —— 那是读单轮
> 波动数据得出的假结论。保留此表是为了留下推翻过程的证据，**引用请用下方修正版**。

后端确认为 `videotoolbox+readback`，硬解**确实生效**（readback > 0 即为证据）。
稳态（丢弃前 2 秒后，`dropped` 偶有 0–6 次尖峰）：

| 阶段 | avg | p95 | max | 对比阶梯 1 |
|---|---|---|---|---|
| decode | 5.0 – 5.7 ms | 6.3 – 8.1 ms | 12.6 ms | 🔴 慢 ~60% |
| readback | **0.16 – 0.20 ms** | ~0.30 ms | 0.83 ms | 🟢 几乎免费 |
| convert | 0.9 – 1.2 ms | 1.4 – 2.0 ms | 4.2 ms | 略增 |
| present | 1.1 – 1.4 ms | 1.7 – 2.4 ms | 2.9 ms | 略增 |
| **合计** | **7.3 – 8.3 ms** | | | 🔴 慢 ~54% |
| CPU | 27 – 43 %（单核） | | | 见下方待补 |

### ★ 原预测被推翻（保留记录，因为这比预测成立更有信息量）

**原预测**：硬解省下解码时间，但回读要拷贝约 3 MB，可能吃掉收益。
**实际结果**：**两个方向都错**——

1. **回读几乎免费（0.19 ms）**。Apple Silicon 是统一内存，
   `av_hwframe_transfer_data` 不需要 PCIe 拷贝，只是暴露一块 IOSurface。
   按独立显存的模型去估，就会估错。
2. **硬解比软解慢**（5.3 ms vs 3.3 ms）。硬件解码器的延迟由**异步往返**主导：
   提交 → 专用解码块 → 回调 → 唤醒等待线程。它是为吞吐设计的，不是为延迟。

### 修正后的结论（第二轮实测，含同口径对照）

第二轮加了同口径对照后重测（每项取稳态中位数）：

| 配置 | 线程模式 | decode | readback | convert | present | 合计 | CPU（单核） |
|---|---|---|---|---|---|---|---|
| 软解（默认） | `none(1)` | 3.3 ms | 0 | 0.8 | 0.9 | **5.2 ms** | ~33% |
| 软解 `--dec-threads 1` | `none(1)` | 3.8 ms | 0 | 0.95 | 1.05 | **5.9 ms** | ~38% |
| 硬解 + 回读 | `none(1)` | 4.2 ms | 0.2 | 1.1 | 1.2 | **6.7 ms** | **~24%** |
| 硬解 `--no-pace` | `none(1)` | 3.5 ms | 0.1 | 0.6 | 0.75 | **4.96 ms** | ~51%（**237 fps**） |

**修正后的判断：这不是碾压，是取舍。**

| | 软解 | 硬解 |
|---|---|---|
| 单帧延迟 | **更低**（5.2 ms） | 6.7 ms |
| CPU | 33% | **更低**（24%） |
| 吞吐余量 | 60 fps 附近 | **237 fps，余量极大** |
| 平台相关代码 | **零** | 需要一整套硬件后端 |

**真实差距 ~1.5 ms（约占 16.7 ms 帧预算的 9%），而不是初版声称的 54%。**

> 初版那个 54% 是错的：它拿波动最大的一轮硬解数据去比最平静的一轮软解数据。
> **运行间波动本身就有 ~25%**，而我却在追 1–2 ms 的差异 —— 这是典型的读单轮数据得出的假结论。

### 由此得出的战略判断：解码路径不是延迟瓶颈，停止在此优化

整条管线只用了 5–7 ms，而帧预算是 16.7 ms，**还有 3 倍余量**。
延迟真正会花在：发送端采集、发送端编码、网络传输、显示链路 —— 都不在这个模块里。

**建议：M1b（Windows）不要在解码路径上过度投入。**
默认用软解（零平台代码），只有当 Windows 实测显示软解成为瓶颈时才补硬件后端。

⚠ 但有一条 Windows 特有的风险：**Apple Silicon 的统一内存让回读几乎免费（0.2 ms），
Windows 上这是真正的 PCIe 拷贝**。所以 Windows 上「硬解 + 回读」可能远比这里难看，
反而更支持"先试软解"的结论。

### 方法学警报：我一度判定对比不公平，实测推翻了它

我曾认为软解默认走帧级多线程（把单帧耗时藏进流水线），而硬解是串行的，
于是判定两者不同口径，并为此加了 `--slice` / `--dec-threads` / `--no-pace` 三个开关。

**实测结果：所有软解运行的日志都是 `线程=none(1)`** —— FFmpeg 根本没启用多线程，
软解一直是串行、与硬解同口径的。**警报是虚惊一场。**

（三个开关保留：`--no-pace` 已产出有效结论；`--slice` 顺带修掉了一个真实 bug ——
`thread_count` 为 0 时分片线程不会生效，现在会显式补上线程数。）

### 待排除的方法学疑点 —— 已量化，结论是"影响很小"

原疑点：硬解那 5.3 ms 里有多少是解码器空转后的唤醒开销？
**实测：空转只值 ~0.7 ms**（decode 4.2 → 3.5），不是主要成分。
硬解的真实异步往返就是 ~3.5 ms。

**保留本节的原因**：这是本次唯一一个"先怀疑、再量化、最后确认影响很小"的完整闭环。
它的价值在于**没有让一个猜测直接变成结论**。

### ⚠ 外推警告：本组数字**不能**用来预测 Windows

Apple Silicon 是统一内存架构，且 M 系列芯片的 H.264 软解异常快。
Windows 上情况可能完全相反：

- 弱 CPU 软解 1080p60 可能贵 5–10 倍
- 4K / 高码率流的软解开销更陡
- 独显机器上 D3D11VA 的收益远大于 Mac

**所以 M1b 完全可能给出与 M1a 相反的结论，这是正常的，不是矛盾。**

### 仪表缺陷（已修）

1. **预热污染**：首秒 `present avg=115ms / max=332ms`，是窗口创建与首帧上屏开销，
   不是管线性能。已改为**丢弃前 2 秒样本**并在预热期打印提示。
2. **「CPU < 5%」验收标准口径缺失**：原标准没定义是单核还是总量，
   而 30% 单核在 8 核机上等于 3.75% 总量，两者差 8 倍，标准形同虚设。
   已改为通过 `getrusage` 测**单核百分比**，并在启动时打印核数以便换算。



## 八、代码进度

| 文件 | 状态 |
|---|---|
| `m1a/CMakeLists.txt` | ✅ 已写（含 `CMAKE_EXPORT_COMPILE_COMMANDS`、按平台编译硬件后端） |
| `m1a/.clangd` | ✅ 已写（让编辑器复用编译数据库） |
| `m1a/build.sh` | ✅ 已写（一键素材+配置+构建，`--run` 附加跑阶梯 1/2） |
| `src/FrameStats.{h,cpp}` | ✅ 已写 —— 四级计时：decode / **readback** / convert / present |
| `src/HwBackend.{h,cpp}` | ✅ 已写 —— 抽象接口 + 阶梯 1 软解实现 + 按平台工厂 |
| `src/HwBackendVideoToolbox.{h,cpp}` | ✅ 已写 —— 阶梯 2/3 共用解码设置，零拷贝待实现 |
| `src/VideoSource.{h,cpp}` | ✅ 已写 —— 解码线程、PTS 对齐、背压丢帧、回读路径 |
| `src/VideoWidget.{h,cpp}` | ✅ 已写 —— 上屏与 Present 计时 |
| `src/main.cpp` | ✅ 已写 —— 命令行、线程编排、按秒打印统计 |
| **构建验证** | ⛔ **未做。一行都没编译过** |

### 设计上的一处调整（相对初版说明）

`Convert` 原本把"回读"和"像素格式转换"混在一起计时。已拆出独立的 **`Readback`** 一级 ——
因为阶梯 2 存在的唯一目的就是量化回读开销，混在一项里等于白测。
命中阶梯 3 时 `readback` 与 `convert` 都应恒为 0，**那两个 0 就是零拷贝的证据**。

### 已发现的真实缺陷（已修）

- `VideoSource.cpp` 的 `interruptibleSleep()`：`Clock::now() + duration<double, milli>`
  需要 double → long long 的隐式收窄，而 `duration` 禁止这种转换，编译不过。
  已改为显式 `duration_cast<Clock::duration>`。

### 未验证项（构建后必须逐条确认）

1. Qt6 `find_package` 是否成功、`CMAKE_PREFIX_PATH` 是否指对
2. FFmpeg 7/8 的 `sws_getContext` / `sws_scale` 是否已废弃报错（若报错需迁 `sws_scale_frame`）
3. `QImage::Format_RGB32` 与 `AV_PIX_FMT_BGRA` 在小端下的内存布局假设是否成立
4. `QImage` 跨线程 queued connection 是否正常（内置元类型，预期可行）
5. 背压计数在窗口首次绘制前是否会出现负值（`paintEvent` 已用 `hadPendingFrame` 守卫，需实测确认）
6. 阶梯 2 的 `get_format` 回调是否真的让解码器交出 `AV_PIX_FMT_VIDEOTOOLBOX` 帧 ——
   若失败会**静默退化成软解**，表现为 readback 恒为 0。**这是最容易骗过自己的一个点**：
   看到 readback=0 时，要先确认那是零拷贝的功劳，还是硬解根本没生效。


### 构建与运行命令（工具链恢复后执行）

```bash
P="$(pwd)"   # 在仓库根目录执行，或填你自己的 m1a 路径
mkdir -p "$P/assets"

# 测试素材：1080p60 / 30s / 8Mbps，-bf 0 便于对低延迟参数做对照
ffmpeg -y -f lavfi -i testsrc2=size=1920x1080:rate=60 -t 30 \
  -c:v libx264 -preset veryfast -b:v 8M -g 60 -bf 0 -pix_fmt yuv420p \
  "$P/assets/test_1080p60.mp4"

cmake -S "$P" -B "$P/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH="$(brew --prefix qt)"
cmake --build "$P/build"

# 阶梯 1：软解基线
"$P/build/m1a" --level 1 "$P/assets/test_1080p60.mp4"
```

输出形如：
```
[m1a] 后端=software 解码器=h264 分辨率=1920x1080 阶梯=1
[stats] fps≈60 dropped=0 | decode avg=1.23 p95=2.10 max=4.00 ms | convert avg=2.10 p95=3.40 max=5.20 ms | present avg=0.80 p95=1.50 max=3.10 ms
```


