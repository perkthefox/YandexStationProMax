package com.openstation.launcher

import android.os.Handler
import android.view.View
import android.view.ViewGroup
import org.json.JSONObject
import java.util.concurrent.Executors

/** Only a real boolean is authoritative. Older daemons, 404 pages and outages must never lock out TV. */
internal class DisplayPolicy {
    var active = true
        private set
    private var missed = 0

    fun sample(reply: JSONObject?): Boolean {
        val value = reply?.takeIf { it.success() }?.opt("active") as? Boolean
        if (value != null) {
            active = value
            missed = 0
        } else if (!active && ++missed >= 2) {
            active = true
        }
        return active
    }
}

/**
 * One check at a time, only in the resumed activity. No dependency on a frame
 * callback: Android may stop dispatching vsync altogether without an HDMI sink.
 * A slow market request must not delay wakeup, so this uses a separate worker.
 */
internal class DisplayMonitor(private val ui: Handler, private val changed: (Boolean) -> Unit) {
    private val worker = Executors.newSingleThreadExecutor()
    private val policy = DisplayPolicy()
    @Volatile private var session = 0
    private var active = false
    private var delivered: Boolean? = null
    private val poll = Runnable { check() }

    fun resume() {
        if (active) return
        active = true
        delivered = null
        check()
    }

    private fun check() {
        if (!active) return
        val ticket = session
        worker.execute {
            if (ticket != session) return@execute
            val reply = runCatching { StationApi.get("tv/display", 600) }.getOrNull()
            ui.post {
                if (!active || ticket != session) return@post
                val next = policy.sample(reply)
                if (delivered != next) {
                    delivered = next
                    changed(next)
                }
                if (active && ticket == session) {
                    val delay = when {
                        !next && reply?.opt("active") !is Boolean -> 450L
                        next && reply?.opt("active") !is Boolean -> 6000L
                        else -> 1000L
                    }
                    ui.postDelayed(poll, delay)
                }
            }
        }
    }

    fun pause() {
        active = false
        session++
        ui.removeCallbacks(poll)
    }

    fun close() {
        pause()
        worker.shutdownNow()
    }
}

/** Cancel just view transitions. Never disable Android animations globally or stop a media service. */
internal fun freezeTransitions(view: View) {
    view.animate().cancel()
    view.clearAnimation()
    if (view is ViewGroup)
        for (i in 0 until view.childCount) freezeTransitions(view.getChildAt(i))
}

internal fun View.resetTransition() {
    alpha = 1f
    translationX = 0f
    translationY = 0f
    scaleX = 1f
    scaleY = 1f
}
