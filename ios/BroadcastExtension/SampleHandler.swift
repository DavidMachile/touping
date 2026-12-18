import ReplayKit
import CoreMedia
import CoreVideo
import Network

/// ReplayKit 广播上传扩展的主体。
///
/// ## 整体流程
///
/// ```
/// 系统录屏 ──► processSampleBuffer ──► H264Encoder ──► TopLinkClient ──► TCP ──► 接收端
///              (BGRA 像素)            (AVCC→AnnexB)     (有界丢帧)
/// ```
///
/// ## 关于 50MB 内存限制（写这个文件时最需要记住的一件事）
///
/// 广播扩展跑在一个 **50MB 硬上限**的独立进程里，超了系统直接 `SIGKILL`，
/// **没有任何回调、没有崩溃日志、没有异常**，从用户视角看就是「投屏莫名其妙停了」。
///
/// 所以这里的每一处都不能攒数据：不缓存帧、不排队、不重试。
/// 编码和发送的背压由 `TopLinkClient.pendingBytes` 负责。
///
/// ## 关于音频
///
/// 协议 v1 不传音频（见 PROTOCOL.md 第六节），所以这里直接过滤掉 `.audioApp`
/// 和 `.audioMic`。留着的话会白白占用内存和带宽。
class SampleHandler: RPBroadcastSampleHandler {

    private var encoder: H264Encoder?
    private var client: TopLinkClient?
    private var discovery: ReceiverDiscovery?

    /// 编码参数。分辨率由 ReplayKit 给的实际尺寸决定，这里只定帧率和码率。
    private let fps = 30
    private let bitrate = 8_000_000       // 8 Mbps，1080p30 够用

    override func broadcastStarted(withSetupInfo setupInfo: [String: NSObject]?) {
        // 设备名用系统名字，接收端窗口标题会显示它
        let deviceName = SharedConfig.deviceName()

        // 先自动发现（Bonjour 搜 _touping._tcp），3 秒找不到再回退到手填地址。
        // 发现和「能不能连上」分开：发现了但握手失败，也要回退 —— 因为那台电脑
        // 可能开着旧版本/别的东西占了这个服务名。
        let disc = ReceiverDiscovery()
        discovery = disc
        NSLog("[TouPing] 正在自动发现接收端...")
        disc.start(timeout: 3.0,
                   onFound: { [weak self] receiver in
                       NSLog("[TouPing] 发现接收端: \(receiver.name)，直接连接")
                       self?.connect(endpoint: receiver.endpoint, deviceName: deviceName,
                                     fallback: true)
                   },
                   onTimeout: { [weak self] in
                       NSLog("[TouPing] 自动发现超时，改用填写的地址")
                       self?.connectManual(deviceName: deviceName)
                   },
                   onError: { message in
                       NSLog("[TouPing] 自动发现出错: \(message)")
                   })
    }

    // MARK: - 连接

    private func connectManual(deviceName: String) {
        let config = SharedConfig.load()
        guard let host = config.host, !host.isEmpty else {
            finishBroadcastWithError(NSError(
                domain: "TouPing", code: 1,
                userInfo: [NSLocalizedDescriptionKey:
                    "没发现接收端，也没填地址。请打开「投屏」App 填写，或确认电脑上的接收端已启动。"]
            ))
            return
        }
        let client = TopLinkClient(host: host, port: config.port)
        attach(client: client, label: "\(host):\(config.port)", deviceName: deviceName,
               fallback: false)
    }

    /// - Parameter fallback: 连的是自动发现的结果。失败后还值得再试一次手填地址。
    private func connect(endpoint: NWEndpoint, deviceName: String, fallback: Bool) {
        let client = TopLinkClient(endpoint: endpoint)
        attach(client: client, label: "\(endpoint)", deviceName: deviceName, fallback: fallback)
    }

    private func attach(client: TopLinkClient, label: String, deviceName: String, fallback: Bool) {
        let encoder = H264Encoder(
            fps: fps,
            bitrate: bitrate,
            onFrame: { [weak client] data, ptsUs in
                client?.sendFrame(data, ptsUs: ptsUs)
            },
            onError: { message in
                // 编码错误多半是致命的（比如尺寸非法），但这里不主动断开：
                // 有些错误是单帧的，断掉反而更糟。记录到日志即可。
                NSLog("[TouPing] 编码错误：\(message)")
            }
        )

        self.encoder = encoder
        self.client = client

        client.start(name: deviceName, width: 0, height: 0, fps: fps) { [weak self] ok, error in
            guard let self = self else { return }
            if ok {
                NSLog("[TouPing] 已连接 \(label)")
                return
            }
            let reason = error ?? "未知原因"
            NSLog("[TouPing] 连接 \(label) 失败：\(reason)")

            // 自动发现的不通，还有机会回退到 App 里填的地址（可能那才是对的）
            if fallback {
                let cfg = SharedConfig.load()
                if let host = cfg.host, !host.isEmpty {
                    NSLog("[TouPing] 回退到手填地址 \(host):\(cfg.port)")
                    self.connectManual(deviceName: deviceName)
                    return
                }
            }

            self.finishBroadcastWithError(NSError(
                domain: "TouPing", code: 2,
                userInfo: [NSLocalizedDescriptionKey:
                    "连不上接收端（\(label)）。请确认接收端已启动、且和手机在同一网络。\n\n\(reason)"]
            ))
        }
    }

    override func broadcastPaused() {
        // 暂停时系统不再送样帧，什么都不用做。
        // 刻意不主动断连接 —— 暂停通常是暂时的（比如来了电话）。
        NSLog("[TouPing] 广播已暂停")
    }

    override func broadcastResumed() {
        NSLog("[TouPing] 广播已恢复")
    }

    override func broadcastFinished() {
        // 顺序重要：先停发现/编码（不再产生新帧），再断连接。
        // 反过来会有帧被送进已经关闭的 socket。
        discovery?.stop()
        discovery = nil
        encoder?.stop()
        encoder = nil
        client?.disconnect()
        client = nil
        NSLog("[TouPing] 广播已结束")
    }

    override func processSampleBuffer(_ sampleBuffer: CMSampleBuffer,
                                      with sampleBufferType: RPSampleBufferType) {
        // 协议 v1 不传音频，直接丢
        guard sampleBufferType == .video else { return }
        guard let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        // 用系统给的 PTS，不要自己拿时钟生成 ——
        // 系统 PTS 才是这帧画面真正对应的时刻，自造的时钟会把抖动的锅算到编码上。
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        encoder?.encode(pixelBuffer: pixelBuffer, presentationTime: pts)
    }
}
