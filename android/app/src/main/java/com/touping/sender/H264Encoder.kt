package com.touping.sender

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Build
import android.util.Log
import android.view.Surface
import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer

/**
 * MediaCodec 硬编 H.264，surface 输入模式。
 *
 * 用 surface 输入（而不是 byte buffer 输入）有两个好处：
 *   1. 采集画面直接进编码器，不经过 CPU 拷贝
 *   2. 色彩空间由系统处理，不用自己转 YUV
 *
 * ## 两个容易做错的地方
 *
 * 1. **SPS/PPS 必须跟着每个关键帧走**（PROTOCOL.md 5.2）。
 *    做错的后果：接收端中途接入黑屏、丢关键帧后永远花屏。
 *    这里同时接住两条来源 —— `INFO_OUTPUT_FORMAT_CHANGED` 里的 csd-0/csd-1，
 *    以及带 `BUFFER_FLAG_CODEC_CONFIG` 标志的 buffer。
 *    不同厂商设备走哪条路并不一致，所以两条都要接。
 *
 * 2. **csd 和 CODEC_CONFIG 的格式不同**：
 *    csd-0/csd-1 是**裸 NAL**（不带起始码），CODEC_CONFIG buffer 里**带**起始码。
 *    所以前者要补起始码，后者直接用。搞混就会在流里插进垃圾字节。
 */
class H264Encoder(
    private val width: Int,
    private val height: Int,
    private val fps: Int,
    private val bitrate: Int,
    private val onFrame: (data: ByteArray, ptsUs: Long) -> Unit,
) {

    companion object {
        const val MIME = "video/avc"
        private const val TAG = "H264Encoder"
    }

    private var codec: MediaCodec? = null
    private var thread: Thread? = null

    @Volatile
    private var running = false

    /** SPS+PPS，含起始码。null 表示还没拿到。 */
    @Volatile
    private var spsPps: ByteArray? = null

    @Volatile
    var lastError: String? = null
        private set

    /**
     * 配置并启动编码器，返回输入 surface。
     * 调用方拿到 surface 后创建 VirtualDisplay，把屏幕画面导进来。
     */
    fun start(): Surface {
        val format = MediaFormat.createVideoFormat(MIME, width, height).apply {
            setInteger(
                MediaFormat.KEY_COLOR_FORMAT,
                MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface
            )
            setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, fps)
            // 每秒一个关键帧：接收端随时接入都能在一秒内恢复画面
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
            // 屏幕内容用 VBR：静态画面时自动降码率，省带宽且不牺牲画质
            setInteger(
                MediaFormat.KEY_BITRATE_MODE,
                MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR
            )
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                // API 30+ 才有。让编码器少缓冲，直接降低延迟。
                setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            }
        }

        val c = MediaCodec.createEncoderByType(MIME)
        c.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        val s = c.createInputSurface()
        c.start()

        codec = c
        running = true
        thread = Thread({ drainLoop(c) }, "h264-encoder").apply { start() }
        return s
    }

    fun stop() {
        running = false
        thread?.join(1000)
        thread = null
        codec?.let {
            try {
                it.stop()
            } catch (_: Throwable) {
            }
            try {
                it.release()
            } catch (_: Throwable) {
            }
        }
        codec = null
    }

    private fun drainLoop(c: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        var firstPtsUs = -1L

        while (running) {
            val index = try {
                c.dequeueOutputBuffer(info, 10_000)
            } catch (t: Throwable) {
                if (running) {
                    lastError = "编码器取帧失败：${t.message}"
                }
                break
            }

            when {
                index == MediaCodec.INFO_TRY_AGAIN_LATER -> continue

                index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                    captureSpsPpsFromFormat(c.outputFormat)
                    continue
                }

                index >= 0 -> {
                    val buf = c.getOutputBuffer(index)
                    if (buf == null || info.size <= 0) {
                        c.releaseOutputBuffer(index, false)
                        continue
                    }

                    buf.position(info.offset)
                    buf.limit(info.offset + info.size)

                    val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0
                    val isKey = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0

                    if (isConfig) {
                        // CODEC_CONFIG buffer 里已经带起始码，原样存下
                        val b = ByteArray(info.size)
                        buf.get(b)
                        spsPps = b
                    } else {
                        if (firstPtsUs < 0) {
                            firstPtsUs = info.presentationTimeUs
                        }
                        var payload = ByteArray(info.size)
                        buf.get(payload)
                        if (isKey) {
                            payload = withSpsPps(payload)
                        }
                        val relPts = (info.presentationTimeUs - firstPtsUs).coerceAtLeast(0L)
                        onFrame(payload, relPts)
                    }

                    c.releaseOutputBuffer(index, false)
                }
            }
        }
    }

    /** 关键帧前面补上 SPS/PPS。已经在开头带了的就不重复加。 */
    private fun withSpsPps(keyPayload: ByteArray): ByteArray {
        val csd = spsPps ?: return keyPayload
        if (keyPayload.size >= csd.size && csd.indices.all { keyPayload[it] == csd[it] }) {
            return keyPayload
        }
        return csd + keyPayload
    }

    private fun captureSpsPpsFromFormat(format: MediaFormat) {
        val sps = format.getByteBuffer("csd-0") ?: return
        val pps = format.getByteBuffer("csd-1")

        val out = ByteArrayOutputStream()
        out.write(Protocol.START_CODE)
        out.write(sps.toBytes())
        if (pps != null) {
            out.write(Protocol.START_CODE)
            out.write(pps.toBytes())
        }
        spsPps = out.toByteArray()
        Log.i(TAG, "已捕获 SPS/PPS，共 ${spsPps?.size} 字节")
    }

    private fun ByteBuffer.toBytes(): ByteArray {
        val dup = duplicate()
        val b = ByteArray(dup.remaining())
        dup.get(b)
        return b
    }
}
