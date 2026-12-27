package com.perkthefox.station.overlay

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Shader
import android.graphics.Typeface
import android.os.SystemClock
import android.text.TextPaint
import android.text.TextUtils
import android.view.View
import kotlin.math.max
import kotlin.math.sin
import kotlin.math.sqrt

/** Geometry in 1920 × 1080 reference pixels. No bitmaps or full-screen surfaces. */
internal class IndicatorCard(context: Context, private val scale: Float) : View(context) {
    private val ice = 0xff91d4ff.toInt()
    private val honey = 0xfff2ca8b.toInt()
    private val secondary = 0xffb7c0cf.toInt()
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val text = TextPaint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        textSize = 31f
        color = Color.WHITE
    }
    private val answer = ReplyPaint()
    private val redraw = Runnable { invalidate() }
    val expanded get() = answer.expanded
    val hasText get() = answer.visible
    private var lastTurn: Long? = null
    private var lastTitle = ""
    private val fill = LinearGradient(
        94f, 0f, 441f, 0f, ice, 0xffe6f6ff.toInt(), Shader.TileMode.CLAMP
    )
    private val surface = LinearGradient(0f, 0f, 0f, 90f, 0xfa253141.toInt(), 0xfa10141c.toInt(), Shader.TileMode.CLAMP)
    private val triangle = Path().apply {
        moveTo(-20f, -7f); lineTo(-12f, -7f); lineTo(-1f, -16f)
        lineTo(-1f, 16f); lineTo(-12f, 7f); lineTo(-20f, 7f); close()
    }
    private val bluetooth = Path().apply {
        moveTo(-12f, -10f); lineTo(10f, 9f); lineTo(0f, 18f)
        lineTo(0f, -18f); lineTo(10f, -9f); lineTo(-12f, 10f)
    }
    private val amplitude = floatArrayOf(.35f, .74f, 1f, .74f, .35f)
    private var phase = Phase.IDLE
    private var notice: Announcement? = null
    private var stateAt = 0L
    private var level = 0f
    private var energy = 0f
    private var caption = ""
    private var pillWidth = 0f
    private var title = ""
    private var volumeText = ""
    private var target = -1f
    private var from = 0f
    private var changedAt = 0L
    private var muted = false
    var logicalWidth = 1f
        private set
    var logicalHeight = 1f
        private set

    fun reset() {
        target = -1f
        notice = null
        phase = Phase.IDLE
        caption = ""
        lastTitle = ""
        lastTurn = null
        answer.clear()
        removeCallbacks(redraw)
        level = 0f
        energy = 0f
    }

    private fun progress(now: Long): Float {
        val remaining = 1f - ((now - changedAt) / 135f).coerceIn(0f, 1f)
        return target + (from - target) * remaining * remaining
    }

    fun volume(event: Event.Volume, now: Long) {
        logicalWidth = 562f
        logicalHeight = 130f
        val newValue = if (event.muted) 0f else event.percent.toFloat()
        if (target == newValue && muted == event.muted) return
        from = if (target < 0f) newValue else progress(now)
        target = newValue
        volumeText = newValue.toInt().toString()
        changedAt = now
        muted = event.muted
        invalidate()
    }

    fun voice(next: Phase, rms: Float?, state: ReplyState, now: Long) {
        if (rms != null) level = sqrt(rms)
        val changed = next != phase || notice != null
        if (!changed && state.body == caption && state.title == lastTitle && state.turn == lastTurn &&
            (caption.isEmpty() || expanded == state.expanded)) return
        notice = null
        if (changed) {
            stateAt = now
            phase = next
            if (rms == null) level = 0f
        }
        title = next.title
        lastTurn = state.turn
        caption = state.body
        lastTitle = state.title
        removeCallbacks(redraw)
        answer.set(state, now)
        if (answer.visible) {
            logicalWidth = answer.width
            logicalHeight = answer.height
        } else sizeStatus()
        invalidate()
    }

    fun notice(next: Announcement, now: Long) {
        reset()
        notice = next
        title = next.title
        stateAt = now
        sizeStatus()
        invalidate()
    }

    private fun sizeStatus() {
        pillWidth = if (title.isEmpty()) 106f else max(if (notice == null) 254f else 270f, 124f + text.measureText(title))
        logicalWidth = pillWidth + 40f
        logicalHeight = 124f
    }

    override fun onDraw(canvas: Canvas) {
        val now = SystemClock.uptimeMillis()
        canvas.save()
        canvas.scale(scale, scale)
        if (target >= 0f) {
            drawVolume(canvas, now)
            if (now - changedAt < 135) postInvalidateOnAnimation()
        } else if (answer.visible) {
            removeCallbacks(redraw)
            val delay = answer.draw(canvas, now)
            if (delay > 0) postDelayed(redraw, delay)
        } else {
            drawStatus(canvas, now)
            if (phase != Phase.IDLE && phase != Phase.ERROR)
                postInvalidateDelayed(33)
        }
        canvas.restore()
    }

    private fun capsule(c: Canvas, width: Float, height: Float) {
        val r = height / 2f
        paint.style = Paint.Style.FILL
        paint.color = 0x12000000
        c.drawRoundRect(-6f, -1f, width + 6f, height + 12f, r + 6, r + 6, paint)
        paint.color = 0x20000000
        c.drawRoundRect(-2f, 2f, width + 2f, height + 7f, r + 2, r + 2, paint)
        paint.color = Color.WHITE
        paint.shader = surface
        c.drawRoundRect(0f, 0f, width, height, r, r, paint)
        paint.shader = null
        paint.style = Paint.Style.STROKE
        paint.color = 0x32ffffff
        paint.strokeWidth = 1.4f
        c.drawRoundRect(.7f, .7f, width - .7f, height - .7f, r, r, paint)
        paint.style = Paint.Style.FILL
    }

    private fun stroke(color: Int, width: Float) {
        paint.color = color
        paint.strokeCap = Paint.Cap.ROUND
        paint.strokeJoin = Paint.Join.ROUND
        paint.strokeWidth = width
        paint.style = Paint.Style.STROKE
    }

    private fun drawVolume(c: Canvas, now: Long) {
        c.translate(20f, 16f)
        capsule(c, 522f, 90f)
        c.save()
        c.translate(52f, 45f)
        val color = if (muted) secondary else ice
        paint.color = color
        c.drawPath(triangle, paint)
        stroke(color, 3.2f)
        if (muted) {
            c.drawLine(7f, -6f, 19f, 6f, paint)
            c.drawLine(7f, 6f, 19f, -6f, paint)
        } else {
            c.drawArc(-6f, -10f, 11f, 10f, -50f, 100f, false, paint)
            if (target >= 33) c.drawArc(-13f, -17f, 19f, 17f, -48f, 96f, false, paint)
        }
        c.restore()

        val amount = progress(now)
        paint.style = Paint.Style.FILL
        paint.color = 0x66000000
        c.drawRoundRect(94f, 36f, 414f, 54f, 9f, 9f, paint)
        paint.color = 0xff455266.toInt()
        c.drawRoundRect(94f, 38f, 414f, 54f, 8f, 8f, paint)
        if (amount > 0) {
            val end = 94f + 3.2f * amount
            paint.color = Color.WHITE
            paint.shader = fill
            c.drawRoundRect(94f, 37f, end, 54f, 8.5f, 8.5f, paint)
            paint.shader = null
            if (amount > 4f) {
                paint.color = 0x38ffffff
                c.drawRoundRect(97f, 38.5f, end - 3f, 41f, 1.25f, 1.25f, paint)
            }
        }
        text.textAlign = Paint.Align.CENTER
        c.drawText(volumeText, 463f, 45f - (text.ascent() + text.descent()) / 2f, text)
    }

    private fun drawStatus(c: Canvas, now: Long) {
        c.translate((logicalWidth - pillWidth) / 2f, 16f)
        capsule(c, pillWidth, 84f)
        val labelWidth = text.measureText(title)
        val start = (pillWidth - labelWidth - 68f) / 2f
        c.save()
        c.translate(if (title.isEmpty()) pillWidth * .5f else start + 23f, 42f)
        val n = notice
        if (n != null) drawSymbol(c, n)
        else drawWave(c, now)
        c.restore()
        text.textAlign = Paint.Align.LEFT
        c.drawText(title, start + 68f, 42f - (text.ascent() + text.descent()) / 2f, text)
    }

    private fun drawWave(c: Canvas, now: Long) {
        val color = when (phase) {
            Phase.THINKING, Phase.ERROR -> honey
            Phase.CONNECTING -> secondary
            else -> ice
        }
        val time = (now - stateAt) * .001f
        energy += (level - energy) * (if (level > energy) .52f else .20f)
        val dots = phase == Phase.THINKING || phase == Phase.CONNECTING
        stroke(color, 5.7f)
        for (i in amplitude.indices) {
            val x = (i - 2) * 10f
            val wave = .5f + .5f * sin(time * (if (dots) 6f else 9f) - i * 1.35f)
            val h = when {
                phase == Phase.ERROR -> if (i == 2) 12f else 1f
                dots -> 1f + 6f * wave
                else -> 2f + amplitude[i] * ((4f + 10f * energy) * (.5f + wave) + 2f)
            }
            c.drawLine(x, -h, x, h, paint)
        }
    }

    private fun drawSymbol(c: Canvas, notice: Announcement) {
        stroke(if (notice.warm) honey else ice, 3.4f)
        when (notice.symbol) {
            Symbol.BLUETOOTH -> c.drawPath(bluetooth, paint)
            Symbol.REMOTE -> {
                c.drawRoundRect(-9f, -18f, 9f, 18f, 6f, 6f, paint)
                c.drawCircle(0f, -7f, 3.4f, paint)
                c.drawLine(-2f, 6f, 2f, 6f, paint)
            }
            Symbol.MIC -> {
                c.drawRoundRect(-6f, -17f, 6f, 3f, 6f, 6f, paint)
                c.drawArc(-13f, -17f, 13f, 10f, 0f, 180f, false, paint)
                c.drawLine(0f, 11f, 0f, 17f, paint)
                if (notice.warm) c.drawLine(-16f, -16f, 16f, 16f, paint)
            }
            Symbol.CLOCK, Symbol.TIMER -> {
                c.drawCircle(0f, 2f, 14f, paint)
                c.drawLine(0f, 2f, 0f, -6f, paint)
                c.drawLine(0f, 2f, 5f, 5f, paint)
                if (notice.symbol == Symbol.TIMER) c.drawLine(-4f, -17f, 4f, -17f, paint)
                else {
                    c.drawLine(-17f, -9f, -11f, -15f, paint)
                    c.drawLine(17f, -9f, 11f, -15f, paint)
                }
            }
            Symbol.CONNECTION -> {
                for (radius in 12..30 step 9) {
                    val r = radius.toFloat()
                    c.drawArc(-r, 13f - r, r, 13f + r, 230f, 80f, false, paint)
                }
                c.drawPoint(0f, 11f, paint)
            }
        }
    }
}
