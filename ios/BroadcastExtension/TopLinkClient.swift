import Foundation
import Network

/// TCP 客户端 + 协议收发，基于 Network.framework。
///
/// ## ⚠ 为什么必须自己做背压（这一条是本文件存在的最大理由）
///
/// ReplayKit 的广播扩展有 **50MB 硬内存上限，超了系统直接杀进程且没有任何回调**。
/// 而 `NWConnection.send` 的待发数据会**在框架内部排队**——你不停往里塞，
/// 它就默默占着内存，直到某次突然被杀，而且你完全不知道发生了什么。
///
/// 所以这里用 `pendingBytes` 自己记账：在途字节数超过阈值就主动丢帧。
/// 丢帧的代价是掉几帧画面，排队的代价是整个扩展被杀 —— 后者严重得多。
///
/// ## 关于线程
///
/// `sendFrame` 是从 **VideoToolbox 的输出线程**调用的，不是我们自己的队列，
/// 所以它对 `pendingBytes` 的读写全部 dispatch 回 `queue` 串行执行。
/// 这个 dispatch 很便宜（就是往队列里塞个 block），换来的是不用到处加锁。
final class TopLinkClient {

    private let connection: NWConnection
    private let queue = DispatchQueue(label: "com.touping.toplink")

    private var pendingBytes = 0
    private var isReady = false
    private var didHandshake = false

    /// 在途字节上限。超过就丢帧。
    /// 8Mbps 下 1 秒约 1MB，所以 4MB 约等于 4 秒的积压 —— 那已经毫无实时性可言了，
    /// 与其让它继续堆积，不如丢掉。
    private let maxPendingBytes = 4 * 1024 * 1024

    private(set) var droppedFrames: UInt64 = 0
    private(set) var lastError: String?

    init(host: String, port: UInt16) {
        self.connection = TopLinkClient.makeConnection(
            endpoint: .hostPort(host: NWEndpoint.Host(host),
                                port: NWEndpoint.Port(rawValue: port) ?? NWEndpoint.Port(rawValue: Protocol.defaultPort)!)
        )
    }

    /// 直接连 Bonjour 发现的 endpoint（自动发现用）。
    ///
    /// 不用先解析成 IP —— NWConnection 原生支持 `.service` endpoint，
    /// 交给系统按当前网络选路（Wi-Fi / USB 网桥 / 有线），手机换 IP 也不受影响。
    init(endpoint: NWEndpoint) {
        self.connection = TopLinkClient.makeConnection(endpoint: endpoint)
    }

    private static func makeConnection(endpoint: NWEndpoint) -> NWConnection {
        let tcpOptions = NWProtocolTCP.Options()
        // 必须开：投屏是高频小包，Nagle 算法会攒包再发，直接增加延迟。
        tcpOptions.noDelay = true

        let params = NWParameters(tls: nil, tcp: tcpOptions)
        params.allowLocalEndpointReuse = true

        return NWConnection(to: endpoint, using: params)
    }

    /// 建立连接 + 完成协议握手。异步回调在主队列上执行。
    func start(name: String, width: Int, height: Int, fps: Int,
               completion: @escaping (Bool, String?) -> Void) {
        connection.stateUpdateHandler = { [weak self] state in
            guard let self = self else { return }
            switch state {
            case .ready:
                self.isReady = true
                self.performHandshake(name: name, width: width, height: height,
                                      fps: fps, completion: completion)
            case .failed(let error):
                self.lastError = "连接失败：\(error)"
                completion(false, self.lastError)
            case .cancelled:
                break
            default:
                break
            }
        }
        connection.start(queue: queue)
    }

    private func performHandshake(name: String, width: Int, height: Int, fps: Int,
                                  completion: @escaping (Bool, String?) -> Void) {
        let handshake = Protocol.buildHandshake(name: name, width: width, height: height, fps: fps)
        connection.send(content: handshake, completion: .contentProcessed { [weak self] error in
            guard let self = self else { return }
            if let error = error {
                self.lastError = "发送握手包失败：\(error)"
                completion(false, self.lastError)
                return
            }
            // 等 1 字节应答
            self.connection.receive(minimumIncompleteLength: 1, maximumLength: 1) {
                [weak self] data, _, _, error in
                guard let self = self else { return }
                if let error = error {
                    self.lastError = "读取应答失败：\(error)"
                    completion(false, self.lastError)
                    return
                }
                guard let data = data, data.count == 1 else {
                    self.lastError = "接收端在握手阶段断开了连接"
                    completion(false, self.lastError)
                    return
                }
                let ack = data[0]
                if ack == Protocol.ackAccept {
                    self.didHandshake = true
                    completion(true, nil)
                } else {
                    let reason: String
                    switch ack {
                    case Protocol.ackBadMagic: reason = "接收端拒绝了连接：协议不匹配（版本或魔数）"
                    case Protocol.ackBadCodec: reason = "接收端拒绝了连接：不支持 H.264"
                    default: reason = "接收端拒绝了连接（应答码 \(ack)）"
                    }
                    self.lastError = reason
                    completion(false, reason)
                }
            }
        })
    }

    /// 发送一帧。**永不阻塞、永不排队**：在途字节超限时直接丢弃这一帧。
    ///
    /// 调用方是 VideoToolbox 的输出线程，所以整个函数体 dispatch 到自己的串行队列上。
    func sendFrame(_ payload: Data, ptsUs: UInt64) {
        queue.async { [weak self] in
            guard let self = self, self.isReady, self.didHandshake else { return }

            // 关键的一行。见文件头注释：排队 = 内存涨 = 扩展被杀。
            if self.pendingBytes > self.maxPendingBytes {
                self.droppedFrames += 1
                return
            }

            var packet = Protocol.buildFrameHeader(size: payload.count, ptsUs: ptsUs)
            packet.append(payload)

            self.pendingBytes += packet.count
            self.connection.send(content: packet, completion: .contentProcessed { [weak self] _ in
                // 无论成功还是失败都要把账减回去，
                // 否则一次失败会让 pendingBytes 永远偏高，之后一帧都发不出去。
                // （这个回调也是在自己的 queue 上执行的，不需要额外同步。）
                self?.pendingBytes -= packet.count
            })
        }
    }

    /// 取一次统计。回调在自己的队列上读，避免跨线程读计数器。
    func fetchStats(_ completion: @escaping (UInt64, Int) -> Void) {
        queue.async { [weak self] in
            guard let self = self else { return }
            completion(self.droppedFrames, self.pendingBytes)
        }
    }

    func disconnect() {
        queue.async { [weak self] in
            guard let self = self else { return }
            self.isReady = false
            self.didHandshake = false
            self.connection.stateUpdateHandler = nil
            self.connection.cancel()
        }
    }
}
