#pragma once

#include <QString>

#include <cstdint>
#include <cstring>

// 投屏协议 v1 —— 四端共同遵守的唯一契约。完整说明见仓库根目录 PROTOCOL.md。
//
// 这里只放「常量 + 解析」这类没有状态的东西。
// 收发逻辑在 TcpVideoSource（接收端）和 testsender（测试发送端）里。
namespace Proto {

constexpr uint32_t kMagic = 0x54504D31;  // ASCII "TPM1"
constexpr uint16_t kVersion = 1;
constexpr uint16_t kDefaultPort = 52100;

constexpr int kHandshakeFixed = 20;   // 握手包固定部分长度（不含设备名）
constexpr int kMaxNameLen = 64;
constexpr int kFrameHeader = 12;      // 每帧头：size(4) + ptsUs(8)

constexpr uint8_t kCodecH264 = 0x01;

constexpr uint8_t kAckAccept = 0x00;
constexpr uint8_t kAckBadMagic = 0x01;
constexpr uint8_t kAckBadCodec = 0x02;

// ── 大端读写。协议里所有整数都是网络序。 ──────────────────────────────
inline uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

inline uint32_t rd32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline uint64_t rd64(const uint8_t* p) {
    return (static_cast<uint64_t>(rd32(p)) << 32) | rd32(p + 4);
}

inline void wr16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

inline void wr32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

inline void wr64(uint8_t* p, uint64_t v) {
    wr32(p, static_cast<uint32_t>(v >> 32));
    wr32(p + 4, static_cast<uint32_t>(v));
}

// ── 握手包 ────────────────────────────────────────────────────────────
struct Handshake {
    uint16_t version = 0;
    uint8_t codec = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 0;
    QString name;
    bool valid = false;
    uint8_t rejectReason = kAckBadMagic;
};

// 解析握手包固定部分。nameBytes 是紧随其后的 nameLen 个字节。
inline Handshake parseHandshake(const uint8_t* fixed, const QByteArray& nameBytes) {
    Handshake h;
    if (rd32(fixed) != kMagic) {
        h.rejectReason = kAckBadMagic;
        return h;
    }
    h.version = rd16(fixed + 4);
    h.codec = fixed[6];
    const uint8_t nameLen = fixed[7];
    h.width = rd32(fixed + 8);
    h.height = rd32(fixed + 12);
    h.fps = rd32(fixed + 16);
    h.name = QString::fromUtf8(nameBytes);
    h.valid = true;

    if (h.version != kVersion) {
        h.valid = false;
        h.rejectReason = kAckBadMagic;
    } else if (h.codec != kCodecH264) {
        h.valid = false;
        h.rejectReason = kAckBadCodec;
    }
    return h;
}

// 生成握手包（发送端用）。
inline QByteArray buildHandshake(const QString& name, uint32_t w, uint32_t h, uint32_t fps) {
    QByteArray nameUtf8 = name.toUtf8();
    if (nameUtf8.size() > kMaxNameLen) {
        nameUtf8.truncate(kMaxNameLen);
    }

    QByteArray out(kHandshakeFixed, Qt::Uninitialized);
    auto* p = reinterpret_cast<uint8_t*>(out.data());
    wr32(p, kMagic);
    wr16(p + 4, kVersion);
    p[6] = kCodecH264;
    p[7] = static_cast<uint8_t>(nameUtf8.size());
    wr32(p + 8, w);
    wr32(p + 12, h);
    wr32(p + 16, fps);
    out.append(nameUtf8);
    return out;
}

// 生成帧头（发送端用）。
inline void buildFrameHeader(uint8_t* dst, uint32_t size, uint64_t ptsUs) {
    wr32(dst, size);
    wr64(dst + 4, ptsUs);
}

}  // namespace Proto
