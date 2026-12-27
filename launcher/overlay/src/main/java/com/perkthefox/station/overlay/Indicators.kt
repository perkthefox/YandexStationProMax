package com.perkthefox.station.overlay

import android.content.Context
import android.content.Intent
import android.graphics.PixelFormat
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.Settings
import android.view.Gravity
import android.view.View
import android.view.WindowManager
import android.view.animation.DecelerateInterpolator
import kotlin.math.min
import kotlin.math.roundToInt

internal class Indicators(private val context: Context) {
    private val wm = context.getSystemService(WindowManager::class.java)
    private val scale = context.resources.displayMetrics.let { min(it.widthPixels / 1920f, it.heightPixels / 1080f) }
    private val main = Handler(Looper.getMainLooper())
    private val volume = IndicatorWindow(true)
    private val voice = IndicatorWindow(false)
    private val animation = DecelerateInterpolator(1.6f)
    private var phase = Phase.IDLE
    private val reply = ReplyState()
    private var expiry = 0L
    private var noticeUntil = 0L
    private val forgetVolume = Runnable { volume.hide() }
    private val forgetVoice = object : Runnable {
        override fun run() {
            val delay = expiry - SystemClock.uptimeMillis()
            if (delay > 0) main.postDelayed(this, delay) else {
                phase = Phase.IDLE
                reply.clear()
                noticeUntil = 0
                voice.hide()
            }
        }
    }

    private fun layout(top: Boolean) = WindowManager.LayoutParams(
        1, 1, WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
        WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE or
            WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED,
        PixelFormat.TRANSLUCENT
    ).apply {
        gravity = Gravity.CENTER_HORIZONTAL or Gravity.TOP
        y = (54 * scale).roundToInt()
        title = if (top) "StationVolume" else "StationVoice"
        // Android 12+ permits touch passthrough for a single translucent
        // overlay up to the maximum obscuring opacity. The windows never overlap.
        if (Build.VERSION.SDK_INT >= 31) alpha = 0.8f
    }

    // Do not announce readiness until Android actually permits an overlay
    // window. No visible frame or focus change during a HOME switch.
    fun probe() {
        val probe = View(context)
        wm.addView(probe, layout(true).apply { alpha = 0f })
        wm.removeViewImmediate(probe)
    }

    private var reserved = false
    private var pulseAt = 0L

    // No answer text crosses the process boundary. The receiver is active
    // only on HOME, accepts a signed sender and expires a missing lease.
    private fun reserveSpace(show: Boolean, now: Long) {
        if (show == reserved && (!show || now < pulseAt)) return
        reserved = show
        pulseAt = now + 3000L
        context.sendBroadcast(Intent("com.perkthefox.station.REPLY_VISIBILITY")
            .setPackage("com.perkthefox.station.home").putExtra("visible", show))
    }

    private inner class IndicatorWindow(private val top: Boolean) {
        val card = IndicatorCard(context, scale)
        private val params = layout(top)
        private var attached = false
        private var fading = false

        private var docked = false
        private var textShown = false

        fun show() {
            val bottom = !top && phase != Phase.IDLE
            val bubble = bottom && card.hasText
            val w = (card.logicalWidth * scale).roundToInt()
            val h = (card.logicalHeight * scale).roundToInt()
            val x = if (bottom) ((if (bubble) 90 else 80) * scale).roundToInt() else 0
            val y = when {
                bubble -> (36 * scale).roundToInt()
                bottom -> (7 * scale).roundToInt()
                else -> (54 * scale).roundToInt()
            }
            val change = bottom != docked || textShown != bubble
            val changed = change || params.width != w || params.height != h || params.x != x || params.y != y
            params.width = w
            params.height = h
            params.x = x
            params.y = y
            params.gravity = if (bottom) Gravity.START or Gravity.BOTTOM else Gravity.CENTER_HORIZONTAL or Gravity.TOP
            docked = bottom
            textShown = bubble
            if (attached && changed) wm.updateViewLayout(card, params)
            if (attached && !fading && !change) return
            fading = false
            card.animate().cancel()
            if (!attached || change) {
                if (!attached && !Settings.canDrawOverlays(context)) throw SecurityException()
                card.alpha = 0f
                card.translationY = (if (bottom) 16 else -12) * scale
                if (!attached) wm.addView(card, params)
                attached = true
            }
            card.animate().alpha(1f).translationY(0f).setDuration(if (bubble) 225 else 155)
                .setInterpolator(animation).start()
        }

        fun hide() {
            if (!top) reserveSpace(false, SystemClock.uptimeMillis())
            if (!attached || fading) return
            fading = true
            card.animate().cancel()
            card.animate().alpha(0f).translationY((if (docked) 10 else -7) * scale)
                .setDuration(145).withEndAction { if (fading) remove() }.start()
        }

        fun remove() {
            fading = false
            if (!attached) return
            attached = false
            card.animate().cancel()
            runCatching { wm.removeViewImmediate(card) }
            card.reset()
        }
    }

    fun accept(event: Event) {
        val now = SystemClock.uptimeMillis()
        when (event) {
            Event.Ping -> Unit
            Event.Clear -> close()
            is Event.Volume -> {
                volume.card.volume(event, now)
                volume.show()
                main.removeCallbacks(forgetVolume)
                main.postDelayed(forgetVolume, 1500)
            }
            is Event.Notice -> {
                if (phase != Phase.IDLE && event.kind !in important) return
                phase = Phase.IDLE
                reply.clear()
                noticeUntil = now + 2400
                expiry = noticeUntil
                reserveSpace(false, now)
                voice.card.notice(event.kind, now)
                voice.show()
                main.removeCallbacks(forgetVoice)
                main.postDelayed(forgetVoice, 2400)
            }
            is Event.Voice -> {
                if (!reply.accept(event, now)) return
                if (event.phase == Phase.IDLE) {
                    if (noticeUntil > now) return
                    phase = Phase.IDLE
                    reply.clear()
                    main.removeCallbacks(forgetVoice)
                    voice.hide()
                    return
                }
                val change = phase != event.phase
                phase = event.phase
                noticeUntil = 0
                expiry = now + if (phase == Phase.ERROR) 2300 else 5000
                if (change) {
                    main.removeCallbacks(forgetVoice)
                    main.postDelayed(forgetVoice, expiry - now)
                }
                voice.card.voice(phase, event.energy, reply, now)
                reserveSpace(voice.card.expanded || (reserved && phase == Phase.THINKING), now)
                voice.show()
            }
        }
    }

    fun close() {
        reserveSpace(false, SystemClock.uptimeMillis())
        main.removeCallbacksAndMessages(null)
        volume.remove()
        voice.remove()
        phase = Phase.IDLE
        noticeUntil = 0
        reply.clear()
    }

    private companion object {
        val important = setOf(Announcement.MIC_MUTED, Announcement.TIMER, Announcement.ALARM)
    }
}
