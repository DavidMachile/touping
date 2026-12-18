# iOS 投屏 —— AirPlay 路线

**iOS 端零代码。** 用 iPhone 系统自带的「屏幕镜像」(就是 AirPlay),不需要装 App、
不需要 Apple 开发者账号、不用管 7 天签名和 50MB 扩展内存限制,而且**自带声音**。

这是和 `ios/` 那条自研 App 路线并行的另一条路。当前决定是:
**iOS 走这条,安卓走自研 App**(安卓不支持 AirPlay)。详见顶层 `README.md`。

---

## 一条前提:AirPlay 到不了 Windows

Windows **从来没有实现过 AirPlay 接收端**,这是微软没做,不是技术难。
而且这里有个对称的坑:Windows 自带的「无线显示器」是 **Miracast**,
**iOS 不支持 Miracast**。所以两边的系统自带功能正好互相不认识。

结论:**iOS 的「屏幕镜像」直接投 Windows 是不行的**,Windows 那一侧必须装东西。

---

## 一、投到 Mac —— 零安装,现在就能用

macOS Monterey(12) 之后**系统自带 AirPlay 接收器**。打开就行:

```
系统设置 → 通用 → 隔空投送与接力 → 隔空播放接收器 → 打开
```

然后 iPhone 上:控制中心 → 屏幕镜像 → 选这台 Mac 的名字。

验证是否开好了:

```bash
bash airplay/01-mac-receiver.sh
```

它会检查端口 7000 和 mDNS 广播,并告诉你差在哪一步。

**这是整条 iOS 路线里最快能拿到实际效果的一步,建议先做这个。**

---

## 二、投到 Windows —— 装一个 AirPlay 接收端

Windows 那一侧需要跑一个 AirPlay 接收软件。可选的有:

| 方案 | 授权 | 说明 |
|---|---|---|
| [`uxplay`](https://github.com/qqq-tech/UxPlay) | GPL-3.0 | 官方支持 Windows,用 MSYS2/MinGW-64 构建,测过 Win10/11 64 位 |
| [`leapbtw/uxplay-windows`](https://github.com/leapbtw/uxplay-windows) | GPL-3.0 | uxplay 的 Windows 分支,一条 PowerShell 命令产出 zip/msi |
| [`CoNSync`](https://github.com/maxishen0090-oss/CoNSync) | GPL-3.0 | uxplay 的 Windows 原生分支,零依赖安装器、自动配防火墙 |
| AirServer / Reflector 4 | 商业 | 付费,但有试用,体验最"原生" |
| AirDroid Cast / LonelyScreen | 商业 | 免费版有水印或广告 |

**自用的话推荐 `CoNSync` 或 `uxplay-windows`** —— 都是 uxplay 内核,
省掉了自己装 MSYS2 编译的麻烦。既然是自己用,GPL-3.0 不构成问题。

自己编译 uxplay 的话(以 `uxplay-windows` 为例):

```powershell
# 装 MSYS2 后
.\build.ps1 package -Architecture x64
# 产物在 out\x64\artifacts 下的 zip / msi
```

> MSYS2 手工编译容易卡在 `libplist` 的链接错误上(`__imp_plist_*` 未定义)。
> 常见原因是链接顺序或版本不一致,**不要**顺手跑 `pacman -Syu` 全量更新,
> 那反而更容易把依赖关系搞坏。

### Windows 上的两个坑

**1. 防火墙。** 和自研接收端一样的问题:第一次运行会弹窗问是否允许,
点掉了就连不上,而且 iPhone 那边只显示"连接失败"、这边什么提示都没有。
要放行 **Bonjour/mDNS(UDP 5353)** 和 **AirPlay(TCP 7000 及若干动态端口)**。

**2. Bonjour。** 有些方案依赖 Apple 的 Bonjour Service 来做设备发现。
Windows 上没装的话,iPhone 的「屏幕镜像」列表里根本不会出现这台电脑 ——
这时候问题不在投屏,在**发现**。

---

## 排查:列表里看不到电脑

**先分清是「发现」的问题还是「投屏」的问题**,这一步能省掉大量猜测。

```bash
# 在 Mac 上跑,看局域网里到底广播了哪些 AirPlay 接收端
bash airplay/02-check-receiver.sh
```

- **列表里有别的接收端,没有你的 Windows 电脑** → 发现问题,查 Bonjour 和防火墙的 UDP 5353
- **Windows 上抓不到任何广播** → 接收端没跑起来,或者被防火墙挡了
- **广播有,但 iPhone 上看不到** → iPhone 侧的缓存/网络问题,重启 Wi-Fi 试试

最常见的原因是**路由器开了 AP 隔离**(同一个 Wi-Fi 下设备互相不通),
尤其是访客网络。这种情况下什么代码都救不了,换个网络即可。

---

## 已知的局限

| 局限 | 说明 |
|---|---|
| **安卓用不了** | 安卓不支持 AirPlay,所以安卓端还是得走 `android/` + `receiver/` |
| **公司网络可能不通** | mDNS 广播常被企业网络挡住,表现为列表里找不到设备 |
| **不是自己的代码** | uxplay 是 GPL-3.0。自用无所谓,要对外分发则是法务问题 |
| **画质上限** | AirPlay 镜像协议本身约 1080p / 8Mbps,投不了 4K |

延迟方面,`PLAN.md` 记录过 AirPlay 到 Apple TV 的实测约 **88.7ms**,
比自研 ReplayKit 方案(预估 100–200ms)反而更低。
