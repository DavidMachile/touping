package com.touping.sender

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.util.DisplayMetrics
import android.util.Log
import android.view.WindowManager
import androidx.core.app.ServiceCompat

/**
 * 前台服务：屏幕采集 + 编码 + 发送。
 *
 * ## 为什么必须是前台服务
 *
 * Android 10 起，没有前台服务的 MediaProjection 会被系统直接终止。
 * 而且投屏时用户会切到别的 App —— 采集必须活过本应用退到后台。
 *
 * ## ⚠ 授权令牌是一次性的
 *
 * MediaProjection 的授权在 [MediaProjection.stop] 之后即失效，**不能复用**。
 * 每次「开始投屏」都必须重新向系统申请一次，这是 Android 的设计，无法绕过。
 * 所以本服务的生命周期是「一次投屏 = 一次服务实例」。
 */
class ScreenCaptureService : Service() {

    companion object {
        private const val TAG = "ScreenCaptureService"

        const val ACTION_START = "com.touping.sender.START"
        const val ACTION_STOP = "com.touping.sender.STOP"

        const val EXTRA_RESULT_CODE = "result_code"
        const val EXTRA_RESULT_DATA = "result_data"
        const val EXTRA_HOST = "host"
        const val EXTRA_PORT = "port"

        /** 服务向界面广播状态变化。 */
        const val ACTION_STATUS = "com.touping.sender.STATUS"
        const val EXTRA_STATUS_TEXT = "status_text"
        const val EXTRA_RUNNING = "running"

        private const val CHANNEL_ID = "touping_capture"
        private const val NOTIFICATION_ID = 1

        /** 8 Mbps。协议没规定码率，这是 1080p 屏幕内容的一个经验值。 */
        private const val BITRATE = 8_000_000

        /** 长边上限。手机屏幕可能是 1440p，缩到 1080p 能省带宽和解码压力。 */
        private const val MAX_LONG_SIDE = 1920
    }

    private var projection: MediaProjection? = null
    private var virtualDisplay: VirtualDisplay? = null
    private var encoder: H264Encoder? = null
    private var client: TopLinkClient? = null

    private val mainHandler = Handler(Looper.getMainLooper())

    /** 系统在用户从状态栏停止投屏、或授权失效时回调这里。 */
    private val projectionCallback = object : MediaProjection.Callback() {
        override fun onStop() {
            Log.i(TAG, "系统停止了投屏（用户从状态栏停止，或授权失效）")
            broadcastStatus("已停止", false)
            stopSelf()
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_START -> {
                val resultCode = intent.getIntExtra(EXTRA_RESULT_CODE, 0)
                @Suppress("DEPRECATION")
                val resultData: Intent? = intent.getParcelableExtra(EXTRA_RESULT_DATA)
                val host = intent.getStringExtra(EXTRA_HOST).orEmpty()
                val port = intent.getIntExtra(EXTRA_PORT, Protocol.DEFAULT_PORT)

                if (resultData == null || host.isBlank()) {
                    broadcastStatus("启动失败：缺少授权数据或地址", false)
                    stopSelf()
                    return START_NOT_STICKY
                }

                // Android 14 起，startForeground 的 mediaProjection 类型是有前置条件的：
                // 必须已经拿到用户的录屏授权。正常流程下满足（MainActivity 是先弹授权、
                // 拿到结果才启动本服务的），但不满足时会抛异常 ——
                // 抛出去就是整个应用崩溃，而这里完全可以退化成一句人话提示。
                val foregroundOk = try {
                    startForegroundCompat()
                    true
                } catch (t: Throwable) {
                    Log.e(TAG, "启动前台服务失败", t)
                    broadcastStatus("启动前台服务失败：${t.message}", false)
                    false
                }
                if (!foregroundOk) {
                    stopSelf()
                    return START_NOT_STICKY
                }

                begin(host, port, resultCode, resultData)
                return START_NOT_STICKY
            }
            else -> {
                // 系统重启服务时 intent 为空。没有授权数据就无事可做。
                stopSelf()
                return START_NOT_STICKY
            }
        }
    }

    private fun begin(host: String, port: Int, resultCode: Int, resultData: Intent) {
        broadcastStatus("连接中…", true)

        val (screenW, screenH) = realScreenSize()
        val (encW, encH) = encodeSize(screenW, screenH)
        val fps = 60

        // ── 1. TCP 连接 + 握手（先连，连不上就别启动了）──────────────
        //
        // ⚠ 必须在后台线程做：onStartCommand 跑在主线程上，而 Socket.connect
        // 在 Android 上会直接抛 NetworkOnMainThreadException。
        // 更阴的是它会被 connectAndHandshake 里的 catch (Throwable) 吃掉，
        // 变成一句「连接失败」然后服务自己停掉 —— 从日志里只看得到
        // tagSocket 之后 50ms 服务就 stop 了，很难往这个方向想。
        Thread({
            val c = TopLinkClient(host, port)
            val ok = c.connectAndHandshake("Android", encW, encH, fps)
            mainHandler.post {
                if (!ok) {
                    broadcastStatus(c.lastError ?: "连接失败", false)
                    stopSelf()
                    return@post
                }
                startCapture(c, encW, encH, fps, resultCode, resultData, host, port)
            }
        }, "toplink-connect").start()
    }

    /** 连接成功后，在主线程完成编码器与虚拟显示器的初始化。 */
    private fun startCapture(
        c: TopLinkClient,
        encW: Int,
        encH: Int,
        fps: Int,
        resultCode: Int,
        resultData: Intent,
        host: String,
        port: Int,
    ) {
        client = c

        // ── 2. 编码器 ────────────────────────────────────────────────
        val enc = H264Encoder(encW, encH, fps, BITRATE) { data, ptsUs ->
            c.offerFrame(data, ptsUs)
        }
        val inputSurface = try {
            enc.start()
        } catch (t: Throwable) {
            broadcastStatus("编码器启动失败：${t.message}", false)
            c.close()
            stopSelf()
            return
        }
        encoder = enc

        // ── 3. 采集：把屏幕镜像到编码器的输入 surface ─────────────────
        val mpm = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        val proj = mpm.getMediaProjection(resultCode, resultData)
        if (proj == null) {
            broadcastStatus("获取录屏授权失败（授权可能已过期，请重试）", false)
            enc.stop()
            c.close()
            stopSelf()
            return
        }
        proj.registerCallback(projectionCallback, mainHandler)
        projection = proj

        virtualDisplay = proj.createVirtualDisplay(
            "touping-capture",
            encW,
            encH,
            resources.displayMetrics.densityDpi,
            DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
            inputSurface,
            null,
            null
        )

        c.startSending()
        broadcastStatus("投屏中（${encW}x${encH}）", true)
        Log.i(TAG, "已启动：${encW}x${encH} @${fps}fps -> $host:$port")
    }

    override fun onDestroy() {
        broadcastStatus("已停止", false)

        virtualDisplay?.release()
        virtualDisplay = null

        // 先停采集，再停编码，最后断连接 —— 反过来会有帧送进已关闭的 socket
        projection?.unregisterCallback(projectionCallback)
        projection?.stop()
        projection = null

        encoder?.stop()
        encoder = null

        client?.close()
        client = null

        ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
        super.onDestroy()
    }

    // ── 辅助 ────────────────────────────────────────────────────────

    /**
     * 屏幕的真实像素尺寸。
     * 注意不能用 resources.displayMetrics —— 那拿到的是本应用窗口的尺寸，
     * 在有分屏、挖孔、手势条的情况下和整屏不一致。
     */
    private fun realScreenSize(): Pair<Int, Int> {
        val wm = getSystemService(Context.WINDOW_SERVICE) as WindowManager
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val bounds = wm.currentWindowMetrics.bounds
            bounds.width() to bounds.height()
        } else {
            val dm = DisplayMetrics()
            @Suppress("DEPRECATION")
            wm.defaultDisplay.getRealMetrics(dm)
            dm.widthPixels to dm.heightPixels
        }
    }

    /**
     * 把屏幕尺寸缩到长边不超过 [MAX_LONG_SIDE]，并保证宽高都是偶数。
     *
     * **偶数这一条是硬要求**：H.264 用 4:2:0 色度下采样，宽高为奇数时
     * 编码器会因为色度平面尺寸算不出来而初始化失败或输出花屏。
     */
    private fun encodeSize(screenW: Int, screenH: Int): Pair<Int, Int> {
        val longSide = maxOf(screenW, screenH)
        val scale = if (longSide > MAX_LONG_SIDE) MAX_LONG_SIDE.toDouble() / longSide else 1.0
        var w = (screenW * scale).toInt()
        var h = (screenH * scale).toInt()
        w -= w % 2
        h -= h % 2
        return w.coerceAtLeast(2) to h.coerceAtLeast(2)
    }

    private fun startForegroundCompat() {
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val channel = NotificationChannel(
                CHANNEL_ID,
                getString(R.string.notif_channel_name),
                NotificationManager.IMPORTANCE_LOW   // LOW：不响不震，符合持续运行类通知的预期
            )
            nm.createNotificationChannel(channel)
        }

        val contentIntent = PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )

        // 通知栏上的「停止」。
        // 用 PendingIntent.getService 直接给本服务发 ACTION_STOP，不需要额外的广播接收器。
        // 服务已经在前台运行，所以不受 Android 12+ 后台启动服务的限制。
        val stopIntent = PendingIntent.getService(
            this,
            1,
            Intent(this, ScreenCaptureService::class.java).apply { action = ACTION_STOP },
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )

        val builder = Notification.Builder(this, CHANNEL_ID)
            .setContentTitle(getString(R.string.notif_title))
            .setContentText(getString(R.string.notif_text))
            .setSmallIcon(android.R.drawable.ic_menu_view)
            .setContentIntent(contentIntent)
            .setOngoing(true)
        // addAction 在 API 34 上被标记为 deprecated（推荐用 Notification.Action 版本），
        // 但那个版本在低版本系统上不存在。这里要兼容 minSdk 26，所以用旧 API。
        // 注意：@Suppress 不能直接插在链式调用中间，必须单起一条语句。
        @Suppress("DEPRECATION")
        builder.addAction(
            android.R.drawable.ic_menu_close_clear_cancel,
            getString(R.string.btn_stop),
            stopIntent
        )
        val notification: Notification = builder.build()

        ServiceCompat.startForeground(
            this,
            NOTIFICATION_ID,
            notification,
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION
            } else {
                0
            }
        )
    }

    private fun broadcastStatus(text: String, running: Boolean) {
        val i = Intent(ACTION_STATUS).apply {
            setPackage(packageName)
            putExtra(EXTRA_STATUS_TEXT, text)
            putExtra(EXTRA_RUNNING, running)
        }
        sendBroadcast(i)
    }
}
