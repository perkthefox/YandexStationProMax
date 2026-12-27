package com.openstation.launcher

import android.content.Context
import android.graphics.*
import android.view.View
import kotlin.math.*

/** Positions and colors are in the same 1920-wide space as TVScale. No periodic GPU work at rest. */
internal enum class Stage { SHOP, MUSIC, RADIO, STATION, REMOTE, HOUSE, LIST }

internal data class Showcase(val description: String = "", val tint: Int = TvStyle.ice,
                             val version: String = "", val action: String = "", val favorite: Boolean = false)

internal class Atmosphere(context: Context) : View(context) {
    private val brush = Paint(Paint.ANTI_ALIAS_FLAG)
    private var mode = Stage.LIST
    private var accent = TvStyle.ice
    private val glows = mutableListOf<Shader>()

    init { configure(Stage.LIST) }

    fun configure(stage: Stage, color: Int = TvStyle.ice) {
        if (mode == stage && accent == color && glows.isNotEmpty()) return
        mode = stage
        accent = color
        glows.clear()
        fun glow(x: Float, y: Float, radius: Float, tint: Int, alpha: Int) {
            glows += RadialGradient(x, y, radius, (tint and 0xffffff) or (alpha shl 24), tint and 0xffffff, Shader.TileMode.CLAMP)
        }
        when (stage) {
            Stage.MUSIC -> {
                glow(1390f, 150f, 1060f, 0x3866CD, 160)
                glow(1460f, 777f, 1000f, 0xCF5335, 151)
                glow(530f, 870f, 950f, 0x773957, 103)
            }
            Stage.SHOP -> {
                glow(1570f, 313f, 900f, color, 134)
                glow(1050f, -300f, 1060f, 0x575FBA, 79)
            }
            Stage.RADIO -> {
                glow(480f, 570f, 820f, 0x296AD6, 116)
                glow(30f, 160f, 725f, 0x934BA8, 113)
            }
            Stage.REMOTE -> {
                glow(437f, 375f, 705f, 0x346071, 130)
                glow(540f, 799f, 666f, 0x6749C1, 81)
            }
            Stage.STATION -> {
                glow(1360f, 447f, 765f, 0x705CB1, 104)
                glow(1630f, 657f, 660f, 0xCE997C, 57)
            }
            Stage.HOUSE -> {
                glow(435f, 550f, 840f, 0x2F6BA3, 119)
                glow(120f, 187f, 648f, 0x906486, 80)
            }
            Stage.LIST -> glow(1700f, 80f, 1100f, 0x435A85, 100)
        }
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.save()
        canvas.scale(width / 1920f, height / 1080f)
        canvas.drawColor(TvStyle.background)
        for (glow in glows) {
            brush.shader = glow
            canvas.drawRect(0f, 0f, 1920f, 1080f, brush)
        }
        canvas.restore()
    }
}

/** An unnumbered scale and a moving pointer identify the selected preset without inventing a frequency. */
internal class TuningScale(context: Context) : View(context) {
    private val brush = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap = Paint.Cap.ROUND }
    private val field = LinearGradient(0f, 0f, 808f, 0f, intArrayOf(
        0x12FFFFFF, 0xFFA8CCFF.toInt(), 0xFFCEADFF.toInt(), 0xFF95CEE8.toInt(), 0x10FFFFFF
    ), null, Shader.TileMode.CLAMP)
    private var selected = 0
    fun tuneTo(index: Int) {
        selected = index
        invalidate()
    }
    override fun onDraw(canvas: Canvas) {
        canvas.save()
        canvas.scale(width / 808f, height / 215f)
        brush.shader = field
        brush.strokeWidth = 5.2f
        for (i in 0..79) {
            val x = 8f + i * 10f
            val h = (6 + 59 * abs(sin(i * .15 + selected * .69)) * abs(cos(i * .033 - selected)) +
                31 * abs(sin(i * .76)) * abs(sin(i * .17 + selected))).toFloat()
            canvas.drawLine(x, 88 - h * .85f, x, 88 + h * .85f, brush)
        }
        brush.strokeWidth = 2f
        for (i in 0..96) {
            val x = 4f + i * (800f / 96f)
            canvas.drawLine(x, 186f, x, if (i % 8 == 0) 211f else 197f, brush)
        }
        brush.shader = null
        brush.strokeWidth = 6f
        brush.color = TvStyle.warm
        val x = 106f + (selected * 89 % 586)
        canvas.drawLine(x, 169f, x, 212f, brush)
        canvas.restore()
    }
}

/** The two components of a static stereo graphic move only when the app is changed. */
internal class LightField(context: Context) : View(context) {
    private val brush = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val ring = RectF()
    override fun onDraw(canvas: Canvas) {
        canvas.save()
        canvas.scale(width / 950f, height / 640f)
        canvas.rotate(-24f, 475f, 320f)
        for (i in 0..24) {
            brush.color = Color.argb(26 - i, 255, 255, 255)
            brush.strokeWidth = 1.8f
            val rx = 279 + i * 17f
            val ry = 205 + i * 10f
            ring.set(475 - rx, 320 - ry, 475 + rx, 320 + ry)
            canvas.drawOval(ring, brush)
        }
        canvas.restore()
    }
}

internal class Playhead(context: Context) : View(context) {
    private val brush = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap = Paint.Cap.ROUND }
    var played = 0f
        set(value) { field = value.coerceIn(0f, 1f); invalidate() }
    override fun onDraw(c: Canvas) {
        val cy = height / 2f
        val radius = height * 0.32f
        val stop = radius + played * (width - 2 * radius)
        brush.strokeWidth = radius
        brush.color = 0x38FFFFFF
        c.drawLine(radius, cy, width - radius, cy, brush)
        brush.color = TvStyle.warm
        c.drawLine(radius, cy, stop, cy, brush)
        brush.color = Color.WHITE
        c.drawCircle(stop, cy, radius * 1.1f, brush)
    }
}


/** A small publisher icon stays sharp at the centre of a larger, tint-matched layered panel. */
internal class LogoPlate(context: Context) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private var face: Shader? = null
    private var edge: Shader? = null
    private var flare: Shader? = null

    fun tone(color: Int) {
        fun alpha(a: Int) = (a shl 24) or (color and 0xffffff)
        face = LinearGradient(65f, 65f, 396f, 399f, intArrayOf(0xFF3F485B.toInt(),
            0xFF1F2637.toInt(), 0xFF111827.toInt()), null, Shader.TileMode.CLAMP)
        edge = LinearGradient(0f, 0f, 352f, 423f, intArrayOf(0xBDFFFFFF.toInt(),
            alpha(144), 0x22FFFFFF, alpha(235)), null, Shader.TileMode.CLAMP)
        flare = RadialGradient(159f, 84f, 364f, alpha(151), alpha(0), Shader.TileMode.CLAMP)
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.save()
        canvas.scale(width / 480f, height / 480f)
        for (i in 2 downTo 0) {
            canvas.save()
            canvas.rotate(8f * i, 240f, 240f)
            canvas.translate(i * 16f, -i * 13f)
            paint.style = Paint.Style.FILL
            paint.shader = if (i == 0) face else edge
            paint.alpha = if (i == 0) 255 else 123
            canvas.drawRoundRect(67f, 67f, 413f, 413f, 85f, 85f, paint)
            paint.shader = flare
            paint.alpha = 255
            canvas.drawRoundRect(67f, 67f, 413f, 413f, 85f, 85f, paint)
            paint.shader = edge
            paint.style = Paint.Style.STROKE
            paint.strokeWidth = 2f
            canvas.drawRoundRect(67f, 67f, 413f, 413f, 85f, 85f, paint)
            canvas.restore()
        }
        canvas.restore()
    }
}

internal class BoundedLogo(context: Context) : android.widget.ImageView(context) {
    override fun setImageDrawable(drawable: android.graphics.drawable.Drawable?) {
        super.setImageDrawable(drawable)
        if (drawable == null) return
        val bitmap = (drawable as? android.graphics.drawable.BitmapDrawable)?.bitmap
        val side = if (bitmap == null) 230 else
            (minOf(bitmap.width, bitmap.height) * 1.55f).roundToInt().coerceIn(108, 230)
        val px = TVScale(context).px(side)
        layoutParams = android.widget.FrameLayout.LayoutParams(px, px, android.view.Gravity.CENTER)
        background = android.graphics.drawable.GradientDrawable().apply {
            cornerRadius = px * .21f
            setColor(0x24000000)
        }
        clipToOutline = true
    }
}
