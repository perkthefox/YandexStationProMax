package com.openstation.launcher

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.*
import android.text.TextPaint
import android.text.TextUtils
import android.view.MotionEvent
import android.view.View
import android.view.animation.PathInterpolator
import android.widget.FrameLayout
import kotlin.math.min

/** TV tap should activate the visible target in one step, just like D-pad OK. */
@SuppressLint("ClickableViewAccessibility") // Returning false preserves View's native performClick and long press.
internal fun View.focusOnTouch() {
    setOnTouchListener { v, event ->
        if (event.actionMasked == MotionEvent.ACTION_DOWN) v.requestFocus()
        false
    }
}

/** One cached layer per widget. No blur, shadow bitmap or idle animation. */
@SuppressLint("ViewConstructor") // Created only in code with an immutable widget kind and screen scale.
internal class GlanceTile(context: Context, initial: GlanceContent, private val scale: TVScale) : FrameLayout(context) {
    var content = initial
        private set
    private val widthUnits = initial.kind.width.toFloat()
    private val curve = PathInterpolator(.20f, .8f, .2f, 1f)
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
    }
    private val ink = TextPaint(Paint.ANTI_ALIAS_FLAG).apply { fontFeatureSettings = "tnum" }
    private val medium = Typeface.create("sans-serif-medium", Typeface.NORMAL)
    private val regular = Typeface.create("sans-serif", Typeface.NORMAL)
    private val box = RectF(3f, 3f, widthUnits - 3f, 151f)
    private val tint = when (initial.kind) {
        Glance.WEATHER -> 0xD12F516E.toInt()
        Glance.ALERT -> 0xCC53443F.toInt()
        Glance.PLAYER -> 0xCF423348.toInt()
        Glance.WEEK -> 0xCB253B50.toInt()
    }
    private val plate = LinearGradient(0f, 0f, widthUnits, 170f, tint, 0xAF0A1220.toInt(), Shader.TileMode.CLAMP)
    private val rim = LinearGradient(0f, 0f, 100f, 155f, 0x5DFFFFFF, 0x18FFFFFF, Shader.TileMode.CLAMP)
    private val disc = SweepGradient(85f, 77f, intArrayOf(0xFF171622.toInt(), 0xFF866580.toInt(),
        0xFF3B2945.toInt(), 0xFF191823.toInt(), 0xFF54617D.toInt(), 0xFF171622.toInt()), null)
    private val marker = LinearGradient(45f, 32f, 102f, 116f, 0xFFFFE6B9.toInt(), 0xFFFBA55C.toInt(), Shader.TileMode.CLAMP)
    private val dial = RectF(34f, 34f, 120f, 120f)
    private val weekdays = listOf("ПН", "ВТ", "СР", "ЧТ", "ПТ", "СБ", "ВС")
    private val secondary = 0xFFDEE6EF.toInt()
    private var heading = ""
    private var detail = ""
    private var size = 0f
    private var left = 0f
    private var detailSize = 30f

    init {
        isFocusableInTouchMode = true
        focusOnTouch()
        contentDescription = "Виджет «" + initial.kind.title + "»"
        setWillNotDraw(false)
        setOnFocusChangeListener { _, focused ->
            invalidate()
            val factor = if (focused) 1.035f else 1f
            animate().cancel()
            animate().translationX(0f).alpha(1f).scaleX(factor).scaleY(factor).translationY(if (focused) -scale.px(5).toFloat() else 0f)
                .setDuration(if (focused) 165 else 130).setInterpolator(curve).start()
        }
        prepare()
    }

    fun bind(value: GlanceContent) {
        if (content == value) return
        content = value
        prepare()
        invalidate()
    }

    private fun prepare() {
        val w = content
        if (w.kind == Glance.WEEK) return
        if (w.kind == Glance.WEATHER) {
            removeAllViews()
            addView(WeatherMark(context, w.code, w.active),
                LayoutParams(scale.px(110), scale.px(110)).apply {
                    leftMargin = scale.px(20)
                    topMargin = scale.px(22)
                })
        }
        left = if (w.kind == Glance.PLAYER) 146f else 145f
        val available = widthUnits - left - 23f
        size = when {
            w.kind == Glance.PLAYER -> 38f
            !w.active && w.kind == Glance.ALERT -> 38f
            w.code == "timer" && w.heading.length > 5 -> 47f
            else -> 62f
        }
        ink.typeface = medium
        ink.textSize = size
        size = min(size, size * available / ink.measureText(w.heading).coerceAtLeast(1f))
            .coerceAtLeast(if (w.kind == Glance.PLAYER) 29f else 32f)
        ink.textSize = size
        heading = TextUtils.ellipsize(w.heading, ink, available, TextUtils.TruncateAt.END).toString()
        ink.typeface = regular
        ink.textSize = 30f
        ink.textSize = min(30f, 30f * available / ink.measureText(w.caption).coerceAtLeast(1f)).coerceAtLeast(26f)
        detail = TextUtils.ellipsize(w.caption, ink, available, TextUtils.TruncateAt.END).toString()
        detailSize = ink.textSize
    }


    override fun onDraw(canvas: Canvas) {
        canvas.save()
        canvas.scale(width / widthUnits, height / 154f)
        paint.style = Paint.Style.FILL
        paint.shader = plate
        canvas.drawRoundRect(box, 37f, 37f, paint)
        paint.shader = if (isFocused) null else rim
        paint.color = Color.WHITE
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = if (isFocused) 5f else 1.5f
        canvas.drawRoundRect(box, 37f, 37f, paint)
        paint.shader = null
        if (content.kind == Glance.WEEK) {
            ink.textAlign = Paint.Align.CENTER
            ink.typeface = medium
            for (i in 0..6) {
                val x = 48f + 56f * i
                ink.textSize = 23f
                ink.color = if (i > 4) TvStyle.warm else secondary
                canvas.drawText(weekdays[i], x, 54f, ink)
                if (i == content.today) {
                    paint.style = Paint.Style.FILL
                    paint.color = TvStyle.ice
                    canvas.drawCircle(x, 100f, 26f, paint)
                }
                ink.textSize = 32f
                ink.color = if (i == content.today) TvStyle.background else Color.WHITE
                canvas.drawText(content.numbers[i].toString(), x, 111f, ink)
            }
        } else {
            if (content.kind == Glance.ALERT) clock(canvas)
            if (content.kind == Glance.PLAYER) vinyl(canvas)
            ink.textAlign = Paint.Align.LEFT
            ink.typeface = medium
            ink.textSize = size
            ink.color = Color.WHITE
            canvas.drawText(heading, left, 57f - (ink.ascent() + ink.descent()) / 2f, ink)
            ink.typeface = regular
            ink.textSize = detailSize
            ink.color = secondary
            canvas.drawText(detail, left, 109f - (ink.ascent() + ink.descent()) / 2f, ink)
        }
        canvas.restore()
    }

    private fun clock(c: Canvas) {
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = 6f
        paint.shader = marker
        if (content.code == "timer") {
            c.drawArc(dial, -55f, 325f, false, paint)
            c.drawLine(68f, 20f, 86f, 20f, paint)
            c.drawLine(77f, 77f, 93f, 56f, paint)
        } else {
            c.drawCircle(77f, 79f, 38f, paint)
            c.drawLine(77f, 79f, 77f, 57f, paint)
            c.drawLine(77f, 79f, 94f, 89f, paint)
            c.drawLine(48f, 32f, 35f, 44f, paint)
            c.drawLine(106f, 32f, 119f, 44f, paint)
            c.drawLine(51f, 109f, 45f, 117f, paint)
            c.drawLine(103f, 109f, 109f, 117f, paint)
        }
        paint.shader = null
    }

    private fun vinyl(c: Canvas) {
        paint.style = Paint.Style.FILL
        c.save()
        c.translate(-8f, 0f)
        c.scale(.94f, .94f, 85f, 77f)
        paint.shader = disc
        c.drawCircle(85f, 77f, 55f, paint)
        paint.shader = null
        paint.style = Paint.Style.STROKE
        paint.color = 0x38FFFFFF
        paint.strokeWidth = 1.5f
        for (r in 30..55 step 5) c.drawCircle(85f, 77f, r.toFloat(), paint)
        paint.style = Paint.Style.FILL
        paint.color = 0xFFFFAE89.toInt()
        c.drawCircle(85f, 77f, 24f, paint)
        paint.color = TvStyle.background
        if (content.active) {
            for ((i, h) in intArrayOf(5, 11, 6, 9, 4).withIndex()) {
                val x = 73f + 6f * i
                c.drawRoundRect(x - 1.8f, 77f - h, x + 1.8f, 77f + h, 2f, 2f, paint)
            }
        } else c.drawCircle(85f, 77f, 5f, paint)
        c.restore()
    }
}
