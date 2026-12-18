import Foundation
import Network

/// 通过 Bonjour 自动发现接收端（`_touping._tcp`）。
///
/// 容器 App 和广播扩展都用这个类：
/// - 扩展：`broadcastStarted` 时先搜 3 秒，找到就直接连，找不到再回退到手填地址
/// - App：进界面后刷新列表，让用户看到「当前网络上有哪些电脑在等投屏」
///
/// ⚠ 依赖 Info.plist 的 `NSBonjourServices` 里声明 `_touping._tcp`。
/// 没声明的话 NWBrowser 会立刻以 `-65537`（policy denied）失败 —— 而且不会有任何提示。
final class ReceiverDiscovery {

    struct Receiver {
        /// 服务实例名（接收端用它显示主机名，比如 "TouPing My-MacBook-Pro.local"）
        let name: String
        /// 直接可用于 NWConnection 的 endpoint，不需要再解析 IP
        let endpoint: NWEndpoint
    }

    /// 发现过程的错误（用于 UI 展示；网络权限被拒时能看到明确提示）
    private(set) var lastError: String?

    private var browser: NWBrowser?
    private let queue = DispatchQueue(label: "com.touping.discovery")
    private var onFound: ((Receiver) -> Void)?
    private var onTimeout: (() -> Void)?
    private var onError: ((String) -> Void)?
    private var timeoutWork: DispatchWorkItem?
    private var stopped = false

    /// 启动浏览。
    ///
    /// - Parameters:
    ///   - timeout: 多少秒内没发现就触发 `onTimeout`（传 nil 表示一直找，用于 App 界面）
    ///   - onFound: 找到一个接收端就回调（只调一次）
    func start(timeout: TimeInterval?,
               onFound: @escaping (Receiver) -> Void,
               onTimeout: (() -> Void)? = nil,
               onError: @escaping (String) -> Void = { _ in }) {
        stop()
        stopped = false
        lastError = nil
        self.onFound = onFound
        self.onTimeout = onTimeout
        self.onError = onError

        let params = NWParameters.tcp
        params.allowLocalEndpointReuse = true

        let browser = NWBrowser(
            for: .bonjour(type: SharedConfig.serviceType, domain: nil),
            using: params
        )
        self.browser = browser

        browser.stateUpdateHandler = { [weak self] state in
            guard let self = self, !self.stopped else { return }
            switch state {
            case .ready:
                break
            case .failed(let error):
                self.lastError = "无法浏览 Bonjour 服务：\(error)"
                self.onError?(self.lastError!)
                self.stop()
            case .waiting(let error):
                // 本地网络权限被拒时会走到这里或 failed
                self.lastError = "等待本地网络权限：\(error)"
            default:
                break
            }
        }

        browser.browseResultsChangedHandler = { [weak self] results, _ in
            guard let self = self, !self.stopped else { return }
            guard let result = results.first else { return }
            if case .service(let name, _, _, _) = result.endpoint {
                self.onFound?(Receiver(name: name, endpoint: result.endpoint))
                self.stop()
            }
        }

        browser.start(queue: queue)

        if let timeout = timeout {
            let work = DispatchWorkItem { [weak self] in
                guard let self = self, !self.stopped else { return }
                self.onTimeout?()
                self.stop()
            }
            timeoutWork = work
            queue.asyncAfter(deadline: .now() + timeout, execute: work)
        }
    }

    func stop() {
        stopped = true
        timeoutWork?.cancel()
        timeoutWork = nil
        browser?.cancel()
        browser = nil
        onFound = nil
        onTimeout = nil
        onError = nil
    }
}
