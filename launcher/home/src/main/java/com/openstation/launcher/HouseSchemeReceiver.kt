package com.openstation.launcher

import android.app.Activity
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import java.io.File
import java.io.FileOutputStream
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/** Private one-shot exchange with the local daemon. Only DUMP callers may request it. */
class HouseSchemeReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action != ACTION || intent.component != ComponentName(context, javaClass)) return
        val request = intent.getStringExtra("request") ?: return
        if (!REQUEST.matches(request)) return
        if (!busy.compareAndSet(false,true)) {
            if (isOrderedBroadcast) setResult(Activity.RESULT_CANCELED,"busy",null)
            return
        }
        val ordered = isOrderedBroadcast
        val pending = goAsync()
        val target = File(context.filesDir, "house-$request.json")
        fun complete(status: String) {
            try {
                if (ordered) pending.setResult(
                    if (status == "ok") Activity.RESULT_OK else Activity.RESULT_CANCELED, status, null
                )
            } finally {
                busy.set(false)
                pending.finish()
            }
        }
        try {
            if (target.exists() && !target.delete()) return complete("file_error")
            HouseScheme.get(context) { result ->
                val data = result.payload
                if (result.status != "ok" || data == null) return@get complete(result.status)
                thread(name = "HouseSnapshot") {
                    val ok = runCatching {
                        val bytes = data.toString().toByteArray(Charsets.UTF_8)
                        require(bytes.size in 1..(1024 * 1024))
                        val tmp = File.createTempFile(".house-", ".part", context.filesDir)
                        try {
                            FileOutputStream(tmp).use { it.write(bytes); it.fd.sync() }
                            check(tmp.renameTo(target))
                        } finally {
                            bytes.fill(0)
                            tmp.delete()
                        }
                    }.isSuccess
                    complete(if (ok) "ok" else "file_error")
                }
            }
        } catch (_: RuntimeException) { complete("client_error") }
    }

    internal companion object {
        const val ACTION = "com.perkthefox.station.home.SCHEME"
        val REQUEST = Regex("[0-9]{1,20}")
        private val busy = AtomicBoolean()
    }
}
