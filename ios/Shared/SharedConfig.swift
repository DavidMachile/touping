import Foundation
import UIKit

/// 容器 App 和广播扩展之间的共享配置。
///
/// 两者是**两个独立进程**，不能直接传变量，只能通过 App Group 共享的
/// `UserDefaults` 通信。用户在容器 App 里填的地址，扩展在这儿读。
///
/// ⚠ 前提：两个 target 的 entitlements 里都必须有 `group.com.touping.sender`，
/// 且和 Apple Developer 后台注册的 App Group 一致。写错了 `UserDefaults(suiteName:)`
/// 会返回 nil 或读不到数据 —— 表现为「填了地址但扩展说没填」。
enum SharedConfig {

    static let appGroup = "group.com.touping.sender"

    private static let hostKey = "host"
    private static let portKey = "port"

    static let defaultPort: UInt16 = 52100

    /// Bonjour 服务类型。接收端用 dns_sd 注册 `_touping._tcp`，
    /// 这里必须和 `receiver/src/TcpVideoSource.cpp` 里的 `kType` 一致。
    static let serviceType = "_touping._tcp"

    struct Values {
        var host: String?
        var port: UInt16
    }

    private static var store: UserDefaults? {
        UserDefaults(suiteName: appGroup)
    }

    static func load() -> Values {
        let defaults = store
        let host = defaults?.string(forKey: hostKey)
        let portValue = defaults?.integer(forKey: portKey) ?? 0
        return Values(
            host: host,
            port: (portValue > 0 && portValue <= 65535) ? UInt16(portValue) : defaultPort
        )
    }

    static func save(host: String, port: UInt16) {
        store?.set(host, forKey: hostKey)
        store?.set(Int(port), forKey: portKey)
    }

    /// 握手包里带的设备名，接收端窗口标题会显示。
    static func deviceName() -> String {
        let name = UIDevice.current.name
        return name.isEmpty ? "iOS 设备" : name
    }
}
