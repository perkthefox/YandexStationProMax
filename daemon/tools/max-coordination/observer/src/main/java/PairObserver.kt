package com.perkthefox.station.caobserver

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Binder
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Parcel
import android.os.SystemClock
import android.util.Log
import java.io.ByteArrayOutputStream
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.Semaphore
import java.util.concurrent.atomic.AtomicBoolean

/** Manually started by ADB. No microphone, network or file access. */
class PairObserver : Service(), ServiceConnection {
    private companion object {
        const val PKG = "com.yandex.io.sdk"
        const val HOST = "$PKG.iocom.IoSdkIoComHostService"
        const val CONTRACT = "ru.yandex.quasar.iocom.contract."
        const val SERVER = CONTRACT + "IIoComServer"
        const val CLIENT = CONTRACT + "IIoComClient"
        const val CHANNEL = CONTRACT + "IIoComServerChannel"
        const val TAG = "StationPair"
        const val LIMIT = 1_048_576
    }

    // Each admitted frame charges at least 16 KiB, so neither the bytes nor
    // the number of pending Binder callbacks can grow without a bound.
    private val capacity = Semaphore(LIMIT)
    private val worker = Executors.newSingleThreadExecutor()
    private var receivedAtMs = 0L
    private var wallOffsetMs: Long? = null
    private val main = Handler(Looper.getMainLooper())
    private val closed = AtomicBoolean()
    private var bound = false
    private var uid = -1
    private var channel: IBinder? = null
    private var chunkId: Long? = null
    private val chunks = object : ByteArrayOutputStream() {
        override fun reset() { buf.fill(0, 0, count); super.reset() }
    }
    private val protocol = PairProtocol({ id, bytes, cancel ->
        check(!closed.get() || cancel)
        transact(requireNotNull(channel), CHANNEL) {
            writeLong(id.toLong())
            writeInt(1)
            writeByteArray(bytes)
        }
    }, { Log.i(TAG, "monoMs=$receivedAtMs $it") })

    override fun onBind(intent: Intent?): IBinder? = null
    override fun onStartCommand(i: Intent?, flags: Int, id: Int) = START_NOT_STICKY

    override fun onCreate() {
        super.onCreate()
        val key = "pair"
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(key, "Проверка пары", NotificationManager.IMPORTANCE_MIN).apply {
                setSound(null, null)
                setShowBadge(false)
            })
        startForeground(61, Notification.Builder(this, key).setSmallIcon(android.R.drawable.ic_menu_info_details)
            .setContentTitle("Проверка выбора колонки").setLocalOnly(true).setOngoing(true).build())
        try {
            val intent = Intent("ru.yandex.quasar.services.iocom.HOST").setPackage(PKG)
            val host = packageManager.resolveService(intent, 0)?.serviceInfo
            if (host == null || !host.exported || !host.enabled || host.permission != null ||
                host.packageName != PKG || host.name != HOST) return finish("host_unavailable")
            uid = host.applicationInfo.uid
            bound = bindService(intent.setClassName(PKG, HOST), this, Context.BIND_AUTO_CREATE)
            if (!bound) return finish("bind_failed")
            main.postDelayed({ finish("timeout") }, 120_000L)
        } catch (_: RuntimeException) { finish("bind_error") }
    }

    private fun dispatch(frame: ByteArray? = null, task: () -> Unit) {
        val cost = maxOf(16 * 1024, frame?.size ?: 0)
        if (closed.get() || !capacity.tryAcquire(cost)) {
            frame?.fill(0)
            finish("incomplete_queue")
            return
        }
        try {
            worker.execute {
                try {
                    if (!closed.get()) task()
                } catch (_: Exception) {
                    finish("incomplete_protocol")
                } finally {
                    frame?.fill(0)
                    capacity.release(cost)
                }
            }
        } catch (_: RejectedExecutionException) {
            frame?.fill(0)
            capacity.release(cost)
        }
    }

    override fun onServiceConnected(name: ComponentName, binder: IBinder) {
        dispatch {
            require(name.packageName == PKG && name.className == HOST)
            require(binder.interfaceDescriptor == SERVER)
            transact(binder, SERVER) { writeStrongBinder(listener) }
        }
    }

    override fun onServiceDisconnected(name: ComponentName) = finish("disconnected")
    override fun onNullBinding(name: ComponentName) = finish("null_binding")
    override fun onBindingDied(name: ComponentName) = finish("binding_died")

    private val listener = object : Binder() {
        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            if (code == INTERFACE_TRANSACTION) { reply?.writeString(CLIENT); return true }
            if (code != 2 && code != 3) return super.onTransact(code, data, reply, flags)
            if (getCallingUid() != uid || reply == null) return false
            data.enforceInterface(CLIENT)
            if (closed.get()) { reply.writeNoException(); return true }
            try {
                if (code == 2) {
                    val ch = requireNotNull(data.readStrongBinder())
                    dispatch {
                        require(channel == null && ch.interfaceDescriptor == CHANNEL)
                        channel = ch
                        protocol.start()
                    }
                } else {
                    val monoMs = SystemClock.elapsedRealtime()
                    val now = System.currentTimeMillis()
                    val id = data.readLong()
                    val complete = data.readInt() != 0
                    require(data.dataAvail() in 4..(LIMIT + 4))
                    val payload = requireNotNull(data.createByteArray())
                    dispatch(payload) {
                        receivedAtMs = monoMs
                        val offset = now - monoMs
                        wallOffsetMs?.let {
                            if (kotlin.math.abs(it - offset) > 10L) Log.i(TAG, "monoMs=$monoMs wallClockChanged")
                        }
                        wallOffsetMs = offset
                        process(id, complete, payload, now)
                    }
                }
            } catch (_: RuntimeException) { finish("bad_frame") }
            reply.writeNoException()
            return true
        }
    }

    private fun process(id: Long, complete: Boolean, payload: ByteArray, now: Long) {
        require(chunkId == null || id == chunkId)
        require(payload.size <= LIMIT - chunks.size())
        chunkId = id
        chunks.write(payload)
        if (complete) {
            val response = chunks.toByteArray()
            chunks.reset()
            chunkId = null
            try { protocol.accept(response, now) } finally { response.fill(0) }
        }
    }

    private fun transact(binder: IBinder, descriptor: String, data: Parcel.() -> Unit) {
        val input = Parcel.obtain()
        val reply = Parcel.obtain()
        try {
            input.writeInterfaceToken(descriptor)
            input.data()
            check(binder.transact(2, input, reply, 0))
            reply.readException()
        } finally { input.recycle(); reply.recycle() }
    }

    private fun finish(reason: String) {
        if (!closed.compareAndSet(false, true)) return
        Log.i(TAG, "monoMs=${SystemClock.elapsedRealtime()} end=$reason")
        main.removeCallbacksAndMessages(null)
        main.postDelayed({ stopSelf() }, 1_000L)
        worker.execute {
            chunks.reset()
            runCatching { protocol.close() }
            channel = null
            main.post { stopSelf() }
        }
        worker.shutdown()
    }

    override fun onDestroy() {
        finish("stopped")
        if (bound) unbindService(this)
        super.onDestroy()
    }
}
