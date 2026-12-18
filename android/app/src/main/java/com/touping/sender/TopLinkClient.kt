package com.touping.sender

import android.util.Log
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * TCP 客户端 + 协议收发。
 *
 * ## 发送策略：有界队列 + 主动丢帧
 *
 * 实时投屏的核心原则是「宁可丢帧，绝不排队」。
 * 排队不会提高吞吐，只会把延迟越堆越高 —— 而且越晚的帧越没有意义。
 *
 * 队列容量是 2：允许 1 帧正在写 socket + 1 帧在排队。
 * 满了就丢弃新帧并计数，这个数字会打印出来，用来判断网络是不是跟不上编码速度。
 *
 * ## 为什么要单独一个发送线程
 *
 * 编码器的回调线程不能被 socket 写阻塞。写 socket 可能因为网络拥塞而卡住，
 * 那会直接拖慢编码器。所以编码线程只负责投递，实际写由本类的线程做。
 */
class TopLinkClient(private val host: String, private val port: Int) {

    private class Frame(val data: ByteArray, val ptsUs: Long)

    private val running = AtomicBoolean(false)
    private val queue = ArrayBlockingQueue<Frame>(2)

    private var socket: Socket? = null
    private var senderThread: Thread? = null

    @Volatile
    var droppedFrames: Long = 0
        private set

    @Volatile
    var lastError: String? = null
        private set

    /** 连接并完成握手。返回 false 时 lastError 里有原因。 */
    fun connectAndHandshake(name: String, width: Int, height: Int, fps: Int): Boolean {
        return try {
            val s = Socket()
            // 必须开：投屏是高频小包，Nagle 算法会攒包再发，直接增加延迟。
            s.tcpNoDelay = true
            s.connect(InetSocketAddress(host, port), CONNECT_TIMEOUT_MS)

            val out = s.getOutputStream()
            out.write(Protocol.buildHandshake(name, width, height, fps))
            out.flush()

            // 等应答。接收端可能在解码器初始化上花一点时间，给足超时。
            s.soTimeout = HANDSHAKE_TIMEOUT_MS
            val ack = s.getInputStream().read()
            s.soTimeout = 0

            if (ack != Protocol.ACK_ACCEPT.toInt()) {
                lastError = when (ack) {
                    Protocol.ACK_BAD_MAGIC.toInt() -> "接收端拒绝了连接：协议不匹配（版本或魔数）"
                    Protocol.ACK_BAD_CODEC.toInt() -> "接收端拒绝了连接：不支持 H.264"
                    -1 -> "接收端在握手阶段断开了连接"
                    else -> "接收端拒绝了连接（应答码 $ack）"
                }
                s.close()
                return false
            }

            socket = s
            true
        } catch (t: Throwable) {
            lastError = "连接失败：${t.message}"
            false
        }
    }

    /** 启动发送线程。必须先成功 connectAndHandshake。 */
    fun startSending() {
        val s = socket ?: return
        if (!running.compareAndSet(false, true)) {
            return
        }
        senderThread = Thread({
            try {
                val out = s.getOutputStream()
                while (running.get()) {
                    val frame = queue.poll(200, TimeUnit.MILLISECONDS) ?: continue
                    out.write(Protocol.buildFrameHeader(frame.data.size, frame.ptsUs))
                    out.write(frame.data)
                    out.flush()
                }
            } catch (t: Throwable) {
                if (running.get()) {
                    lastError = "发送中断：${t.message}"
                }
            } finally {
                running.set(false)
            }
        }, "toplink-sender").apply { start() }
    }

    /**
     * 非阻塞投递一帧。队列满时丢弃并返回 false。
     * 由编码线程调用，绝不能阻塞。
     */
    fun offerFrame(data: ByteArray, ptsUs: Long): Boolean {
        if (!running.get()) {
            return false
        }
        val accepted = queue.offer(Frame(data, ptsUs))
        if (!accepted) {
            droppedFrames++
            // 每丢 60 帧提示一次，避免刷屏
            if (droppedFrames % 60 == 1L) {
                Log.w(TAG, "发送队列已满，累计丢帧 $droppedFrames（网络跟不上编码速度）")
            }
        }
        return accepted
    }

    val isRunning: Boolean
        get() = running.get()

    fun close() {
        running.set(false)
        senderThread?.join(500)
        senderThread = null
        try {
            socket?.close()
        } catch (_: Throwable) {
            // 关闭时的异常没有处理价值
        }
        socket = null
        queue.clear()
    }

    private companion object {
        const val TAG = "TopLinkClient"
        const val CONNECT_TIMEOUT_MS = 5000
        const val HANDSHAKE_TIMEOUT_MS = 5000
    }
}
