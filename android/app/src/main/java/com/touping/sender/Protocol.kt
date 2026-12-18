package com.touping.sender

import java.nio.ByteBuffer

/**
 * 投屏协议 v1 —— 与接收端的 `receiver/src/Protocol.h` 一一对应。
 * 完整说明见仓库根目录 `PROTOCOL.md`。
 *
 * 两边任何一处不一致都会导致握手失败或花屏，改动时必须同步。
 *
 * 注意：ByteBuffer 默认就是大端（BIG_ENDIAN），而协议要求网络序即大端，
 * 所以这里不需要显式设置字节序。
 */
object Protocol {

    const val MAGIC = 0x54504D31          // ASCII "TPM1"
    const val VERSION = 1
    const val DEFAULT_PORT = 52100

    const val HANDSHAKE_FIXED = 20        // 握手包固定部分长度（不含设备名）
    const val MAX_NAME_LEN = 64
    const val FRAME_HEADER = 12           // 每帧头：size(4) + ptsUs(8)

    const val CODEC_H264: Byte = 0x01

    const val ACK_ACCEPT: Byte = 0x00
    const val ACK_BAD_MAGIC: Byte = 0x01
    const val ACK_BAD_CODEC: Byte = 0x02

    /** H.264 Annex-B 起始码。协议 5.1 节规定用 Annex-B 而不是 AVCC。 */
    val START_CODE = byteArrayOf(0, 0, 0, 1)

    /** 构造握手包。见 PROTOCOL.md 4.1。 */
    fun buildHandshake(name: String, width: Int, height: Int, fps: Int): ByteArray {
        var nameBytes = name.toByteArray(Charsets.UTF_8)
        if (nameBytes.size > MAX_NAME_LEN) {
            nameBytes = nameBytes.copyOf(MAX_NAME_LEN)
        }

        val buf = ByteBuffer.allocate(HANDSHAKE_FIXED + nameBytes.size)
        buf.putInt(MAGIC)
        buf.putShort(VERSION.toShort())
        buf.put(CODEC_H264)
        buf.put(nameBytes.size.toByte())
        buf.putInt(width)
        buf.putInt(height)
        buf.putInt(fps)
        buf.put(nameBytes)
        return buf.array()
    }

    /** 构造帧头。见 PROTOCOL.md 第五节。 */
    fun buildFrameHeader(size: Int, ptsUs: Long): ByteArray {
        val buf = ByteBuffer.allocate(FRAME_HEADER)
        buf.putInt(size)
        buf.putLong(ptsUs)
        return buf.array()
    }
}
