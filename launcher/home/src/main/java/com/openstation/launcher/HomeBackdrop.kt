package com.openstation.launcher

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.*
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import java.util.concurrent.Executor

/** Decode at display size on the worker. Only the current photo is retained after a transition. */
internal class HomeBackdrop(context: Context, private val executor: Executor) : FrameLayout(context) {
    private var requested = 0
    private var displayed = 0
    @Volatile private var generation = 0
    private var photo: ImageView? = null

    fun suspendDecoding() {
        generation++
        requested = displayed
        photo?.alpha = 1f
        while (childCount > 1) removeViewAt(0)
    }

    fun show(resource: Int) {
        if (requested == resource) return
        requested = resource
        val ticket = ++generation
        if (displayed == resource) return
        val sample = if (resources.displayMetrics.widthPixels <= 1920) 2 else 1
        executor.execute {
            if (generation != ticket) return@execute
            val bitmap = runCatching {
                BitmapFactory.decodeResource(resources, resource, BitmapFactory.Options().apply {
                    inSampleSize = sample
                    inScaled = false
                })
            }.getOrNull()
            post {
                if (ticket != generation) return@post
                if (bitmap == null) { requested = displayed; return@post }
                val old = photo
                val next = ImageView(context).apply {
                    scaleType = ImageView.ScaleType.CENTER_CROP
                    setImageBitmap(bitmap)
                }
                old?.animate()?.cancel()
                while (childCount > 1) removeViewAt(0)
                addView(next, LayoutParams(-1, -1))
                photo = next
                displayed = resource
                if (old != null && ValueAnimator.areAnimatorsEnabled()) {
                    next.alpha = 0f
                    next.animate().alpha(1f).setDuration(290).withEndAction { removeView(old) }.start()
                } else if (old != null) removeView(old)
            }
        }
    }
}

/** Cache the two photo gradients. No blur pass, timer or background animation. */
internal class Scrim(context: Context) : View(context) {
    private val paint = Paint()
    private lateinit var shading: Shader

    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) {
        shading = LinearGradient(0f, 0f, 0f, h.toFloat(),
            intArrayOf(0x9C070C15.toInt(), 0x37070D16, 0x08070D16, 0x2609111C,
                0xC309101C.toInt(), 0xF3080E19.toInt(), 0xFF080D16.toInt()),
            floatArrayOf(0f, 0.21f, 0.42f, 0.56f, 0.77f, 0.9f, 1f), Shader.TileMode.CLAMP)
    }

    override fun onDraw(canvas: Canvas) {
        paint.shader = shading
        canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), paint)
    }
}

/** Single, non-animated weather glyph. Rounded shapes and a cool edge stay legible on a TV. */
internal class WeatherMark(context: Context, private val code: String, private val daylight: Boolean) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap = Paint.Cap.ROUND }
    private val cloud = Path().apply {
        moveTo(29f, 88f)
        cubicTo(2f, 88f, 2f, 49f, 32f, 48f)
        cubicTo(39f, 12f, 97f, 15f, 99f, 57f)
        cubicTo(121f, 63f, 115f, 88f, 96f, 88f)
        close()
    }
    private val crescent = Path().apply {
        moveTo(80f, 16f)
        cubicTo(27f, 1f, 2f, 71f, 45f, 94f)
        cubicTo(70f, 109f, 98f, 95f, 104f, 69f)
        cubicTo(73f, 85f, 49f, 39f, 80f, 16f)
        close()
    }
    private val frost = LinearGradient(47f, 24f, 71f, 90f, Color.WHITE, 0xFFADD1F8.toInt(), Shader.TileMode.CLAMP)
    private val sky = LinearGradient(40f, 11f, 73f, 91f, 0xFFFFEF8D.toInt(), 0xFFFF9E3D.toInt(), Shader.TileMode.CLAMP)

    override fun onDraw(c: Canvas) {
        c.save()
        c.scale(width / 120f, height / 120f)
        paint.style = Paint.Style.FILL
        paint.shader = if (daylight) sky else frost
        when (code) {
            "clear" -> if (daylight) c.drawCircle(60f, 60f, 43f, paint) else c.drawPath(crescent, paint)
            else -> {
                if (code == "partly_cloudy") {
                    c.drawCircle(39f, 39f, 29f, paint)
                    c.translate(5f, 12f)
                    c.scale(.95f, .95f)
                }
                val precipitation = code in setOf("snow", "storm", "thunder", "drizzle", "rain", "fog")
                if (precipitation) c.translate(0f, -11f)
                paint.shader = frost
                c.drawPath(cloud, paint)
                paint.shader = null
                paint.color = TvStyle.ice
                paint.strokeWidth = 6f
                when (code) {
                    "rain", "drizzle" -> for (x in 32..90 step 26) c.drawLine(x.toFloat(), 99f, x - 5f, 113f, paint)
                    "snow" -> for (x in 32..92 step 28) c.drawCircle(x.toFloat(), if (x == 60) 114f else 104f, 5f, paint)
                    "fog" -> {
                        c.drawLine(18f, 101f, 98f, 101f, paint)
                        c.drawLine(34f, 116f, 83f, 116f, paint)
                    }
                    "storm", "thunder" -> {
                        paint.color = TvStyle.warm
                        c.drawLine(65f, 87f, 51f, 103f, paint)
                        c.drawLine(51f, 103f, 66f, 103f, paint)
                        c.drawLine(66f, 103f, 56f, 119f, paint)
                    }
                }
            }
        }
        c.restore()
    }
}

/** Correlate acknowledgements only with visible data. Activity recreation/resume starts a fresh showing. */
internal class CardVisibility {
    private var shown: Long? = null
    fun background() { shown = null }
    fun alreadyShown(id: Long) = shown == id
    fun shouldShow(id: Long, visible: Boolean): Boolean {
        if (!visible || shown == id) return false
        shown = id
        return true
    }
    fun hide() { shown = null }
}


/** Painted in the surrounding menu row to keep a single D-pad target. */
internal class ChoiceSwitch(context: Context, private val on: Boolean) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private var focused = false
    fun focus(value: Boolean) {
        focused = value
        invalidate()
    }
    override fun onDraw(canvas: Canvas) {
        val radius = height / 2f
        paint.color = when {
            on && focused -> 0xFF185F99.toInt()
            on -> TvStyle.ice
            focused -> 0xFF909CAA.toInt()
            else -> TvStyle.quiet
        }
        canvas.drawRoundRect(0f, 0f, width.toFloat(), height.toFloat(), radius, radius, paint)
        paint.color = if (!focused && on) TvStyle.background else Color.WHITE
        canvas.drawCircle(if (on) width - radius else radius, radius, radius * .76f, paint)
    }
}
