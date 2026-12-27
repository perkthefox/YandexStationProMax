package com.openstation.launcher

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Binder
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Parcel
import java.io.ByteArrayOutputStream
import java.security.MessageDigest
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/** Read the current household over the exported IoCom service. No account
 * details are requested. The SDK refreshes its own cache on demand.
 */
internal object HouseScheme {
    private const val PKG = "com.yandex.io.sdk"
    private const val HOST = "$PKG.iocom.IoSdkIoComHostService"
    private const val CONTRACT = "ru.yandex.quasar.iocom.contract."
    private const val SERVER = CONTRACT + "IIoComServer"
    private const val CLIENT = CONTRACT + "IIoComClient"
    private const val CHANNEL = CONTRACT + "IIoComServerChannel"
    private const val LIMIT = 1024 * 1024

    class Result(val status: String, val payload: JSONObject? = null)

    fun get(context: Context, callback: (Result) -> Unit) {
        val app = context.applicationContext
        val main = Handler(Looper.getMainLooper())
        main.post { Session(app, main, callback).start() }
    }

    private class Session(
        val app: Context, val main: Handler, val callback: (Result) -> Unit
    ) : ServiceConnection {
        val worker = Executors.newSingleThreadExecutor()
        val finished = AtomicBoolean()
        val timeout = Runnable { finish(Result("timeout")) }
        var uid = -1
        var bound = false
        var channel: IBinder? = null
        var chunkId: Long? = null
        val chunks = object : ByteArrayOutputStream() {
            override fun reset() { buf.fill(0, 0, count); super.reset() }
        }
        var sawEmpty = false
        var refreshStatus = "not_requested"
        var refreshPending = false
        var latest: Result? = null
        private var initial: Result? = null
        // StateFlow can suppress an identical second snapshot. An initial
        // snapshot alone is insufficient if the refresh itself was rejected.
        private val unchanged = Runnable {
            dispatch {
                if (refreshStatus == "completed" && latest == null) initial?.let { finish(it) }
            }
        }
        private val delayedRefresh = Runnable { dispatch { requestRefresh() } }

        private fun requestRefresh() {
            if (finished.get() || refreshStatus != "not_requested") return
            val ch = channel ?: return
            refreshStatus = "sent"
            refreshPending = true
            send(ch, 2, refresh())
        }

        private fun readReply(response: ByteArray) {
            val reply = Proto(response)
            when (reply.scalar(1)) {
                2L -> {
                    if (!refreshPending) return
                    if (reply.message(2) != null) {
                        refreshStatus = "rejected"
                        refreshPending = false
                        return finish(Result("refresh_error"))
                    }
                    val success = reply.message(3) ?: return finish(Result("invalid_refresh"))
                    refreshStatus = "accepted"
                    if (success.scalar(1) == 1L) {
                        refreshStatus = "completed"
                        refreshPending = false
                        if (initial != null && latest == null) main.postDelayed(unchanged, 1200)
                    }
                    // Receipt alone is not a scheme. Wait for state delivery.
                    latest?.let { finish(it) }
                }
                1L -> {
                    val state = parse(response) ?: return
                    when (state.status) {
                        "empty", "ok" -> {
                            if (state.status == "empty") sawEmpty = true
                            if (refreshStatus == "not_requested") {
                                if (state.status == "ok") initial = state
                                requestRefresh()
                            } else if (state.status == "ok") {
                                latest = state
                                if (refreshStatus == "completed" || refreshStatus == "accepted") finish(state)
                            }
                        }
                        else -> finish(state)
                    }
                }
            }
        }

        fun start() {
            try {
                val intent = Intent("ru.yandex.quasar.services.iocom.HOST")
                    .setPackage(PKG).addCategory("com.yandex.devices.iocom.category.iocom.IotDevices")
                val service = app.packageManager.resolveService(intent, 0)?.serviceInfo
                if (service == null || !service.exported || !service.enabled || service.permission != null ||
                    service.name != HOST || service.packageName != PKG) return finish(Result("host_unavailable"))
                uid = service.applicationInfo.uid
                intent.setClassName(PKG, HOST)
                bound = app.bindService(intent, this, Context.BIND_AUTO_CREATE)
                if (!bound) return finish(Result("bind_failed"))
                main.postDelayed(timeout, 5500)
            } catch (_: SecurityException) { finish(Result("denied")) }
              catch (_: RuntimeException) { finish(Result("bind_error")) }
        }

        private fun dispatch(task: () -> Unit) {
            if (finished.get()) return
            try {
                worker.execute {
                    if (!finished.get()) try { task() }
                    catch (_: SecurityException) { finish(Result("denied")) }
                    catch (_: Exception) { finish(Result("protocol_error")) }
                }
            } catch (_: java.util.concurrent.RejectedExecutionException) { /* closed */ }
        }

        override fun onServiceConnected(name: ComponentName, binder: IBinder) = dispatch {
            require(name.packageName == PKG && name.className == HOST)
            require(binder.interfaceDescriptor == SERVER)
            transact(binder, SERVER) { writeStrongBinder(listener) }
        }
        override fun onServiceDisconnected(name: ComponentName) = finish(Result("disconnected"))
        override fun onNullBinding(name: ComponentName) = finish(Result("null_binding"))
        override fun onBindingDied(name: ComponentName) = finish(Result("binding_died"))

        private val listener = object : Binder() {
            override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
                if (code == INTERFACE_TRANSACTION) { reply?.writeString(CLIENT); return true }
                if (code != 2 && code != 3) return super.onTransact(code, data, reply, flags)
                if (getCallingUid() != uid || reply == null) return false
                data.enforceInterface(CLIENT)
                if (finished.get()) { reply.writeNoException(); return true }
                try {
                    if (code == 2) {
                        val ch = requireNotNull(data.readStrongBinder())
                        dispatch {
                            require(channel == null && ch.interfaceDescriptor == CHANNEL)
                            channel = ch
                            send(ch, 1, subscribe())
                            main.postDelayed(delayedRefresh, 450)
                        }
                    } else {
                        val id = data.readLong()
                        val complete = data.readInt() != 0
                        val payload = requireNotNull(data.createByteArray())
                        dispatch {
                            require(chunkId == null || id == chunkId)
                            require(payload.size <= LIMIT - chunks.size())
                            chunkId = id
                            chunks.write(payload)
                            payload.fill(0)
                            if (complete) {
                                val response = chunks.toByteArray()
                                chunks.reset()
                                chunkId = null
                                try { readReply(response) } finally { response.fill(0) }
                            }
                        }
                    }
                } catch (_: RuntimeException) { finish(Result("bad_frame")) }
                reply.writeNoException()
                return true
            }
        }

        private var released = false
        private fun release(result: Result) {
            if (released) return
            released = true
            if (bound) runCatching { app.unbindService(this) }
            bound = false
            callback(result)
        }

        private fun finish(result: Result) {
            if (!finished.compareAndSet(false, true)) return
            main.removeCallbacks(timeout)
            main.removeCallbacks(delayedRefresh)
            main.removeCallbacks(unchanged)
            // Even a blocked Binder transaction must not retain the Android binding.
            val failSafe = Runnable { release(Result("cancel_timeout")) }
            main.postDelayed(failSafe, 1000)
            // Serialized with subscribe so an early timeout cannot race cancellation.
            worker.execute {
                var cancelFailed = false
                try {
                    // Cancel the state subscription and any uncompleted refresh call.
                    channel?.let {
                        send(it, 3, byteArrayOf(8,1,16,1))
                        if (refreshPending) send(it, 4, byteArrayOf(8,2,16,1))
                    }
                } catch (_: Exception) { cancelFailed = true }
                finally {
                    channel = null
                    chunks.reset()
                    main.post {
                        main.removeCallbacks(failSafe)
                        release(when {
                            cancelFailed -> Result("cancel_failed")
                            result.status == "timeout" && latest != null -> Result("state_without_ack")
                            sawEmpty && (result.status == "timeout" || result.status == "completed") -> Result("empty")
                            else -> result
                        })
                    }
                }
            }
            worker.shutdown()
        }
    }

    private fun transact(b: IBinder, descriptor: String, data: Parcel.() -> Unit) {
        val input = Parcel.obtain()
        val reply = Parcel.obtain()
        try {
            input.writeInterfaceToken(descriptor)
            input.data()
            check(b.transact(2, input, reply, 0))
            reply.readException()
        } finally { input.recycle(); reply.recycle() }
    }

    private fun send(channel: IBinder, chunk: Long, bytes: ByteArray) {
        transact(channel, CHANNEL) { writeLong(chunk); writeInt(1); writeByteArray(bytes) }
    }

    // The only non-subscription request is the fixed, empty TUpdateScheme
    // message. Neither the name nor the body accepts data from the caller.
    private fun message(field: Int, bytes: ByteArray): ByteArray {
        require(bytes.size < 128)
        return byteArrayOf(((field shl 3) or 2).toByte(), bytes.size.toByte()) + bytes
    }
    private fun capability() = message(1, message(1, message(1, "IotDevices".toByteArray())))
    internal fun subscribe() = byteArrayOf(8,1) +
        message(3, message(1, capability() + message(3, byteArrayOf())))
    internal fun refresh(): ByteArray {
        val emptyUpdate = message(1, byteArrayOf())
        val execute = message(1, "UPDATE_SCHEME".toByteArray()) + message(2, emptyUpdate)
        return byteArrayOf(8,2) + message(3, message(1, capability() + message(5, execute)))
    }

    // Decode only the allowlisted display fields, ignoring aliases, service
    // errors and opaque capability payloads.
    private class Proto(val data: ByteArray, val start: Int = 0, val end: Int = data.size) {
        fun fields(visit: (Int, Long, Proto?) -> Unit) {
            var p = start
            fun number(): Long {
                var n = 0L
                for (shift in 0..63 step 7) {
                    require(p < end)
                    val b = data[p++].toInt() and 255
                    require(shift < 63 || b <= 1)
                    n = n or ((b and 127).toLong() shl shift)
                    if (b < 128) return n
                }
                error("invalid varint")
            }
            while (p < end) {
                val tag = number()
                require(tag in 8..0xffffffffL)
                val field = (tag ushr 3).toInt()
                when (tag.toInt() and 7) {
                    0 -> visit(field, number(), null)
                    1 -> p += 8
                    2 -> {
                        val n = number()
                        require(n >= 0 && n <= end - p)
                        val part = Proto(data,p,p+n.toInt())
                        p = part.end
                        visit(field, 0L, part)
                    }
                    5 -> {
                        require(p + 4 <= end)
                        var raw = 0L
                        for (shift in 0..24 step 8) raw = raw or ((data[p++].toLong() and 255L) shl shift)
                        visit(field, raw, null)
                    }
                    else -> error("unsupported wire")
                }
                require(p <= end)
            }
        }
        fun messages(field: Int): List<Proto> {
            val result = mutableListOf<Proto>()
            fields { f, _, v -> if (f == field && v != null) {
                require(result.size < 1024)
                result.add(v)
            } }
            return result
        }
        fun contains(field: Int): Boolean {
            var found = false
            fields { f, _, _ -> if (f == field) found = true }
            return found
        }
        fun float(field: Int): Float = Float.fromBits(scalar(field).toInt())
        fun message(field: Int): Proto? {
            var result: Proto? = null
            fields { f, _, v -> if (f == field) result = v }
            return result
        }
        fun scalar(field: Int): Long {
            var result = 0L
            fields { f, n, v -> if (f == field && v == null) result = n }
            return result
        }
    }

    internal fun parse(data: ByteArray): Result? {
        require(data.size <= LIMIT)
        val reply = Proto(data)
        if (reply.scalar(1) != 1L) return null
        if (reply.message(2) != null) return Result("request_error")
        val success = reply.message(3) ?: return Result("invalid_response")
        val state = success.message(2) ?: return if (success.scalar(1) == 1L) Result("completed") else Result("empty")
        val scheme = state.message(1) ?: return Result("empty")
        if (scheme.message(2) != null) return Result("scheme_error")
        val homes = scheme.messages(1)
        if (homes.isEmpty()) return Result("empty")
        val house = homes.singleOrNull { it.scalar(4) == 1L } ?: homes.singleOrNull()
            ?: return Result("ambiguous_home")
        val devices = JSONArray()
        val seen = hashSetOf<String>()
        for (device in house.messages(3)) {
            val name = device.message(2)?.label() ?: continue
            val key = device.message(7)?.takeIf { it.end > it.start } ?: device.message(1) ?: continue
            if (key.end == key.start) continue
            val id = localId(key)
            if (!seen.add(id)) continue
            val availability = when (device.scalar(5)) {
                0L -> "online"
                1L, 5L -> "offline"
                else -> "unknown"
            }
            val props = JSONArray()
            // Field 6 contains typed state. Never inspect the opaque Any or
            // handler/skill metadata in field 10, or return cached offline values.
            if (availability == "online") {
                for (cap in device.messages(6)) {
                    if (cap.contains(6) || cap.contains(5)) continue
                    val reading = cap.message(4) ?: continue
                    val instance = instances.getOrNull(reading.scalar(2).toInt()) ?: continue
                    val unit = units.getOrNull(reading.scalar(3).toInt()) ?: continue
                    val value = reading.float(1)
                    if (!value.isFinite()) continue
                    props.put(JSONObject().put("instance",instance).put("value",value.toString().toDouble()).put("unit",unit))
                }
            }
            devices.put(JSONObject().put("id",id).put("name",name)
                .put("room",device.message(4)?.label().orEmpty())
                .put("state",availability).put("properties",props))
        }
        if (devices.length() == 0) return Result("empty")
        return Result("ok", JSONObject().put("devices",devices))
    }

    private fun localId(key: Proto): String {
        val digest = MessageDigest.getInstance("SHA-256")
        digest.update("station-home/v1/".toByteArray())
        digest.update(key.data, key.start, key.end - key.start)
        val bytes = digest.digest()
        val hex = "0123456789abcdef"
        return buildString {
            append("local_")
            for (i in 0 until 12) {
                val n = bytes[i].toInt() and 255
                append(hex[n ushr 4]); append(hex[n and 15])
            }
        }
    }

    private val unsafe = Regex("""(?i)(?:[a-z][a-z0-9+.-]*://|www\.|@|[<>\p{C}]|[a-z0-9_-]{24,}|[0-9]{7,}|bearer |token[=:]|password[=:])""")
    private fun Proto.label(): String? {
        if (end - start !in 1..384) return null
        val s = String(data,start,end-start,Charsets.UTF_8).trim()
        return s.takeIf { it.isNotBlank() && it.length <= 96 && '\ufffd' !in it && !unsafe.containsMatchIn(it) }
    }

    // TFloatState enums, IO SDK 3.367.25. Proto3 omits default zeros.
    private val instances = listOf("humidity","temperature","amperage","voltage","power","pressure","timer",
        "illumination","smoke_concentration","gas_concentration","pm1_density","pm2.5_density","pm10_density",
        "tvoc","electricity_meter","heat_meter","meter","water_meter","gas_meter","battery_level",
        "food_level","co2_level","water_level","fuel_level",null,"nox")
    private val units = listOf("unit.percent","unit.temperature.celsius","unit.temperature.kelvin","unit.ppm",
        "unit.ppb","unit.ampere","unit.volt","unit.watt","unit.pressure.atm","unit.pressure.pascal",
        "unit.pressure.bar","unit.pressure.mmhg","unit.density.microgram_per_cubic_meter",
        "unit.density.milligram_per_cubic_meter","unit.illumination.lux","unit.cubic_meter",
        "unit.kilowatt_hour","unit.gigacalorie","")
}
