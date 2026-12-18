package com.touping.sender

import android.Manifest
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.media.projection.MediaProjectionManager
import android.os.Build
import android.os.Bundle
import android.widget.Button
import android.widget.EditText
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat

/**
 * 界面：填地址 -> 请求录屏授权 -> 启动前台服务。
 *
 * 这里刻意不持有任何采集/编码状态 —— 那些全在 [ScreenCaptureService] 里。
 * 界面只是控制面板，可以被系统随时回收而不影响投屏。
 */
class MainActivity : AppCompatActivity() {

    private lateinit var editHost: EditText
    private lateinit var editPort: EditText
    private lateinit var btnToggle: Button
    private lateinit var textStatus: TextView

    private var casting = false

    private val prefs by lazy {
        getSharedPreferences("touping", Context.MODE_PRIVATE)
    }

    /** 录屏授权结果。授权令牌是一次性的，每次开始都要重新走这里。 */
    private val projectionLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        val data = result.data
        if (result.resultCode == RESULT_OK && data != null) {
            startCaptureService(result.resultCode, data)
        } else {
            setStatus(getString(R.string.status_idle), false)
            Toast.makeText(this, "未授权录屏，无法开始投屏", Toast.LENGTH_SHORT).show()
        }
    }

    private val notifPermissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { granted ->
        // 没有通知权限不影响画面，只是状态栏不显示提示 —— 不阻塞流程
        if (!granted) {
            Toast.makeText(this, "没有通知权限，投屏时状态栏不会显示提示（不影响画面）",
                Toast.LENGTH_LONG).show()
        }
    }

    private val statusReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val text = intent?.getStringExtra(ScreenCaptureService.EXTRA_STATUS_TEXT)
            val running = intent?.getBooleanExtra(ScreenCaptureService.EXTRA_RUNNING, false) ?: false
            if (text != null) {
                setStatus(text, running)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        editHost = findViewById(R.id.editHost)
        editPort = findViewById(R.id.editPort)
        btnToggle = findViewById(R.id.btnToggle)
        textStatus = findViewById(R.id.textStatus)

        editHost.setText(prefs.getString(KEY_HOST, ""))
        editPort.setText(prefs.getInt(KEY_PORT, Protocol.DEFAULT_PORT).toString())

        btnToggle.setOnClickListener { onToggleClicked() }

        askNotificationPermissionIfNeeded()
    }

    override fun onStart() {
        super.onStart()
        val filter = IntentFilter(ScreenCaptureService.ACTION_STATUS)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            // Android 13+ 必须显式声明是否允许其他应用发送该广播
            registerReceiver(statusReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
        } else {
            @Suppress("UnspecifiedRegisterReceiverFlag")
            registerReceiver(statusReceiver, filter)
        }
    }

    override fun onStop() {
        try {
            unregisterReceiver(statusReceiver)
        } catch (_: IllegalArgumentException) {
            // 未注册时忽略
        }
        super.onStop()
    }

    private fun onToggleClicked() {
        if (casting) {
            stopCaptureService()
            return
        }

        val host = editHost.text.toString().trim()
        if (host.isBlank()) {
            Toast.makeText(this, "请先填写接收端地址", Toast.LENGTH_SHORT).show()
            editHost.requestFocus()
            return
        }
        val port = editPort.text.toString().trim().toIntOrNull()
        if (port == null || port !in 1..65535) {
            Toast.makeText(this, "端口不合法", Toast.LENGTH_SHORT).show()
            editPort.requestFocus()
            return
        }

        prefs.edit().putString(KEY_HOST, host).putInt(KEY_PORT, port).apply()
        setStatus(getString(R.string.status_connecting), true)

        // 每次开始都重新申请 —— 授权令牌一次性，无法复用
        val mpm = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        projectionLauncher.launch(mpm.createScreenCaptureIntent())
    }

    private fun startCaptureService(resultCode: Int, data: Intent) {
        val intent = Intent(this, ScreenCaptureService::class.java).apply {
            action = ScreenCaptureService.ACTION_START
            putExtra(ScreenCaptureService.EXTRA_RESULT_CODE, resultCode)
            putExtra(ScreenCaptureService.EXTRA_RESULT_DATA, data)
            putExtra(ScreenCaptureService.EXTRA_HOST, editHost.text.toString().trim())
            putExtra(
                ScreenCaptureService.EXTRA_PORT,
                editPort.text.toString().trim().toIntOrNull() ?: Protocol.DEFAULT_PORT
            )
        }
        ContextCompat.startForegroundService(this, intent)
        setStatus(getString(R.string.status_connecting), true)
    }

    private fun stopCaptureService() {
        val intent = Intent(this, ScreenCaptureService::class.java).apply {
            action = ScreenCaptureService.ACTION_STOP
        }
        startService(intent)
        setStatus(getString(R.string.status_idle), false)
    }

    private fun setStatus(text: String, running: Boolean) {
        casting = running
        textStatus.text = text
        btnToggle.text = if (running) {
            getString(R.string.btn_stop)
        } else {
            getString(R.string.btn_start)
        }
    }

    private fun askNotificationPermissionIfNeeded() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) {
            return
        }
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS)
            != PackageManager.PERMISSION_GRANTED
        ) {
            notifPermissionLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
    }

    private companion object {
        const val KEY_HOST = "host"
        const val KEY_PORT = "port"
    }
}
