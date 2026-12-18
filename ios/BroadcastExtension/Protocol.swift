import Foundation

/// 投屏协议 v1 —— 与接收端的 `receiver/src/Protocol.h` 一一对应。
/// 完整说明见仓库根目录 `PROTOCOL.md`。
///
/// 两边任何一处不一致都会导致握手失败或花屏，改动时必须同步。
enum Protocol {
    static let magic: UInt32 = 0x54504D31        // ASCII "TPM1"
    static let version: UInt16 = 1
    static let defaultPort: UInt16 = 52100

    static let handshakeFixed = 20               // 握手包固定部分长度（不含设备名）
    static let maxNameLen = 64
    static let frameHeader = 12                  // 每帧头：size(4) + ptsUs(8)

    static let codecH264: UInt8 = 0x01

    static let ackAccept: UInt8 = 0x00
    static let ackBadMagic: UInt8 = 0x01
    static let ackBadCodec: UInt8 = 0x02

    /// H.264 Annex-B 起始码。协议 5.1 节规定用 Annex-B 而不是 AVCC。
    static let startCode: [UInt8] = [0, 0, 0, 1]

    /// 构造握手包。见 PROTOCOL.md 4.1。
    static func buildHandshake(name: String, width: Int, height: Int, fps: Int) -> Data {
        var nameBytes = Array(name.utf8)
        if nameBytes.count > maxNameLen {
            nameBytes = Array(nameBytes.prefix(maxNameLen))
        }

        var d = Data()
        d.append(contentsOf: withUnsafeBytes(of: magic.bigEndian) { Array($0) })
        d.append(contentsOf: withUnsafeBytes(of: version.bigEndian) { Array($0) })
        d.append(codecH264)
        d.append(UInt8(nameBytes.count))
        d.append(contentsOf: withUnsafeBytes(of: UInt32(width).bigEndian) { Array($0) })
        d.append(contentsOf: withUnsafeBytes(of: UInt32(height).bigEndian) { Array($0) })
        d.append(contentsOf: withUnsafeBytes(of: UInt32(fps).bigEndian) { Array($0) })
        d.append(contentsOf: nameBytes)
        return d
    }

    /// 构造帧头。见 PROTOCOL.md 第五节。
    static func buildFrameHeader(size: Int, ptsUs: UInt64) -> Data {
        var d = Data()
        d.append(contentsOf: withUnsafeBytes(of: UInt32(size).bigEndian) { Array($0) })
        d.append(contentsOf: withUnsafeBytes(of: ptsUs.bigEndian) { Array($0) })
        return d
    }
}
