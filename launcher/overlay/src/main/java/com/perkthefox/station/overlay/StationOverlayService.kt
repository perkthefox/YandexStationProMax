package com.perkthefox.station.overlay

import android.app.AppOpsManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Intent
import android.content.res.Configuration
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.Settings
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import kotlin.concurrent.thread

/** Supervised by openstationd. No audio focus, microphone, activity, receiver or accessibility service. */
class StationOverlayService : Service() {
    private val ui = Handler(Looper.getMainLooper())
    @Volatile private var running = false
    @Volatile private var listener: DatagramSocket? = null
    private var display: Indicators? = null
    private val permissionWatcher = AppOpsManager.OnOpChangedListener { _, _ ->
        ui.post { if (running && !Settings.canDrawOverlays(this)) finish() }
    }

    override fun onBind(intent: Intent?) = null
    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int) = START_NOT_STICKY

    override fun onCreate() {
        super.onCreate()
        val channel = "tv_indicators"
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(channel, "Индикаторы ТВ", NotificationManager.IMPORTANCE_LOW).apply {
                setSound(null, null)
                setShowBadge(false)
            }
        )
        startForeground(61, Notification.Builder(this, channel)
            .setSmallIcon(R.drawable.ic_status)
            .setContentTitle("Индикаторы Станции")
            .setContentText("Громкость и голосовое управление")
            .setLocalOnly(true).setOngoing(true).setOnlyAlertOnce(true).build())
        if (!Settings.canDrawOverlays(this)) {
            stopSelf()
            return
        }
        try {
            display = Indicators(this)
            display?.probe()
            getSystemService(AppOpsManager::class.java).startWatchingMode(
                AppOpsManager.OPSTR_SYSTEM_ALERT_WINDOW, packageName, permissionWatcher
            )
        } catch (_: RuntimeException) {
            stopSelf()
            return
        }
        running = true
        thread(name = "TV indicators", isDaemon = true) { receive() }
    }

    private fun receive() {
        try {
            val loopback = InetAddress.getByName("127.0.0.1")
            DatagramSocket(InetSocketAddress(loopback, OverlayProtocol.PORT)).use { socket ->
                listener = socket
                val buffer = ByteArray(OverlayProtocol.MAX_BYTES + 1)
                val packet = DatagramPacket(buffer, buffer.size)
                val pong = OverlayProtocol.PONG.toByteArray()
                while (running) {
                    packet.length = buffer.size
                    socket.receive(packet)
                    if (!running || packet.address != loopback || packet.length > OverlayProtocol.MAX_BYTES) continue
                    val event = OverlayProtocol.decode(String(buffer, 0, packet.length, Charsets.UTF_8)) ?: continue
                    if (event === Event.Ping) {
                        if (!Settings.canDrawOverlays(this)) break
                        socket.send(DatagramPacket(pong, pong.size, packet.address, packet.port))
                        continue
                    }
                    val received = SystemClock.uptimeMillis()
                    ui.post {
                        if (running && SystemClock.uptimeMillis() - received < 1500) {
                            try { display?.accept(event) } catch (_: RuntimeException) { finish() }
                        }
                    }
                }
            }
        } catch (_: Exception) {
            // Expected on close or port contention. Never log transcripts or datagrams.
        } finally {
            listener = null
            ui.post { if (running) finish() }
        }
    }

    private fun finish() {
        running = false
        listener?.close()
        display?.close()
        stopSelf()
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        display?.close()
        if (running) display = Indicators(this)
    }

    override fun onDestroy() {
        running = false
        getSystemService(AppOpsManager::class.java).stopWatchingMode(permissionWatcher)
        listener?.close()
        ui.removeCallbacksAndMessages(null)
        display?.close()
        display = null
        stopForeground(STOP_FOREGROUND_REMOVE)
        super.onDestroy()
    }
}
