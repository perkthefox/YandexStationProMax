package com.perkthefox.station.live

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.TextView
import com.openstation.launcher.QrGenerator
import kotlin.math.roundToInt
import kotlin.math.sin

private val ink = Color.rgb(16, 20, 28)
private val surface = Color.rgb(28, 35, 48)
private val ice = Color.rgb(145, 212, 255)
private val secondary = Color.rgb(183, 192, 207)

// Never use a TextView or content description to expose the challenge.
// It cannot be selected, copied, restored, or returned by a UI tree dump.
private class PrivateCode(context: Context) : View(context) {
    private var challenge: Reply.Challenge? = null
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create(Typeface.MONOSPACE, Typeface.BOLD)
        color = Color.WHITE
    }

    init {
        isSaveEnabled = false
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    fun bind(value: Reply.Challenge?) {
        challenge?.erase()
        challenge = value
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        val token = challenge?.digits ?: return
        paint.textSize = height * .78f
        val required = paint.measureText(token, 0, token.size)
        val available = width * .96f
        if (required > available) paint.textSize *= available / required
        canvas.drawText(token, 0, token.size, 0f, (height - paint.ascent() - paint.descent()) / 2, paint)
    }

    override fun onDetachedFromWindow() {
        bind(null)
        super.onDetachedFromWindow()
    }
}

// TV-safe 1920 × 1080 design space, scaled once at the physical display size.
@SuppressLint("ViewConstructor")
internal class LiveScreen(context: Context) : FrameLayout(context) {
    private val scale = resources.displayMetrics.run { minOf(widthPixels / 1920f, heightPixels / 1080f) }
    private fun px(v: Int) = (v * scale).roundToInt()
    private fun <T : View> place(v: T, x: Int, y: Int, w: Int, h: Int): T {
        val layout = LayoutParams(px(w), px(h))
        layout.leftMargin = px(x)
        layout.topMargin = px(y)
        v.isSaveEnabled = false
        addView(v, layout)
        return v
    }

    private fun label(x: Int, y: Int, w: Int, h: Int, size: Int, tint: Int, medium: Boolean = false) =
        place(TextView(context).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_PX, size * scale)
            typeface = Typeface.create(if (medium) "sans-serif-medium" else "sans-serif", Typeface.NORMAL)
            includeFontPadding = false
            gravity = Gravity.START or Gravity.CENTER_VERTICAL
            setTextColor(tint)
            setLineSpacing(7 * scale, 1f)
        }, x, y, w, h)

    private fun button(x: Int, w: Int): TextView =
        label(x, 800, w, 98, 34, Color.WHITE, true).apply {
            id = generateViewId()
            isFocusable = true
            isClickable = true
            filterTouchesWhenObscured = true
            gravity = Gravity.CENTER
            setOnFocusChangeListener { _, active ->
                decorate(this, active)
                val size = if (active) 1.035f else 1f
                animate().scaleX(size).scaleY(size).setDuration(150L).start()
            }
            decorate(this, false)
        }

    private fun decorate(button: TextView, active: Boolean) {
        button.setTextColor(if (active) ink else Color.WHITE)
        button.background = GradientDrawable().apply {
            cornerRadius = 56f * scale
            setColor(if (active) Color.WHITE else surface)
        }
    }

    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val glow = RadialGradient(1510f, 520f, 910f, 0xff23394f.toInt(), ink, Shader.TileMode.CLAMP)
    private val band = LinearGradient(
        1000f, 520f, 1940f, 520f,
        intArrayOf(0x0010141c, 0x6867aee8, 0xcbacf2ff.toInt(), 0x987f8fed.toInt(), 0xbff2ca8b.toInt()),
        floatArrayOf(0f, .22f, .51f, .77f, 1f), Shader.TileMode.CLAMP
    )
    private val waves = List(46) { i ->
        val v = i / 45f
        Path().apply {
            moveTo(996f, 585f + 150f * v)
            cubicTo(1290f, 705f - v * 170f, 1285f + 210f * v, 90f + 505f * v, 1540f, 265f + v * 513f)
            cubicTo(1745f, 360f + v * 690f, 1705f + 90f * v, 960f - 560f * v, 2000f, 420f - 205f * v)
        }
    }
    private val logoHeights = intArrayOf(11, 25, 38, 21, 12)
    private val strokeWidths = FloatArray(waves.size) { i ->
        2.4f + 2f * sin(i * Math.PI / waves.size).toFloat()
    }
    private var lastText: LiveText? = null
    private val header = label(220, 135, 960, 70, 38, ice, true)
    private val title = label(144, 268, 1180, 115, 78, Color.WHITE, true).apply {
        maxLines = 1
        setAutoSizeTextTypeUniformWithConfiguration(px(54), px(78), maxOf(1, px(1)), TypedValue.COMPLEX_UNIT_PX)
    }
    private val body = label(148, 410, 904, 193, 40, secondary).apply {
        gravity = Gravity.START or Gravity.TOP
    }
    private val hint = label(148, 615, 878, 150, 33, secondary).apply {
        gravity = Gravity.START or Gravity.TOP
    }
    private val url = label(148, 532, 938, 60, 39, ice, true).apply {
        text = DEVICE_URL.removePrefix("https://")
    }
    private val instruction = label(148, 638, 970, 48, 31, secondary)
    private val secret = place(PrivateCode(context), 144, 680, 972, 112)
    private val primary = button(148, 392)
    private val secondaryButton = button(576, 380)
    private val closeButton = button(992, 232).apply { setText(R.string.close) }
    private var showQr = false
    private val qr by lazy { QrGenerator.encodeMatrix(DEVICE_URL) }

    init {
        setWillNotDraw(false)
        isSaveEnabled = false
        isSaveFromParentEnabled = false
        importantForAutofill = IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
        if (Build.VERSION.SDK_INT >= 30) importantForContentCapture = IMPORTANT_FOR_CONTENT_CAPTURE_NO_EXCLUDE_DESCENDANTS
        instruction.setText(R.string.code_label)
        primary.nextFocusRightId = secondaryButton.id
        primary.nextFocusLeftId = primary.id
        secondaryButton.nextFocusLeftId = primary.id
        closeButton.nextFocusLeftId = secondaryButton.id
        closeButton.nextFocusRightId = closeButton.id
    }

    fun erase() = secret.bind(null)

    fun updateText(text: LiveText) {
        val previous = lastText
        lastText = text
        if (text.header == R.string.trial_status) {
            header.text = context.getString(R.string.trial_status, text.secondsLeft)
        } else if (text.header != previous?.header) {
            header.setText(text.header)
        }
        // Countdown ticks should only relayout the header.
        if (text.title != previous?.title) title.setText(text.title)
        if (text.body != previous?.body) body.setText(text.body)
        if (text.hint != previous?.hint) {
            hint.visibility = if (text.hint == 0) GONE else VISIBLE
            if (text.hint != 0) hint.setText(text.hint)
        }
    }

    fun render(
        text: LiveText, action: Int, onAction: () -> Unit,
        other: Int = 0, onOther: (() -> Unit)? = null, code: Reply.Challenge? = null,
        close: (() -> Unit)? = null, focusChoice: Boolean = false
    ) {
        updateText(text)
        showQr = code != null
        url.visibility = if (showQr) VISIBLE else GONE
        instruction.visibility = url.visibility
        secret.bind(code)
        secret.visibility = url.visibility
        primary.setText(action)
        primary.setOnClickListener { onAction() }
        secondaryButton.visibility = if (other != 0) VISIBLE else GONE
        if (other != 0) secondaryButton.setText(other)
        secondaryButton.setOnClickListener { onOther?.invoke() }
        primary.nextFocusRightId = if (other != 0) secondaryButton.id else primary.id
        closeButton.visibility = if (close != null) VISIBLE else GONE
        closeButton.setOnClickListener { close?.invoke() }
        secondaryButton.nextFocusRightId = if (close != null) closeButton.id else secondaryButton.id
        if (focusChoice && other != 0) secondaryButton.requestFocus() else primary.requestFocus()
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(ink)
        canvas.save()
        canvas.scale(scale, scale)
        paint.style = Paint.Style.FILL
        paint.alpha = 255
        paint.shader = glow
        canvas.drawRect(0f, 0f, 1920f, 1080f, paint)
        paint.shader = null
        paint.color = ice
        logoHeights.forEachIndexed { index, h ->
            val x = 150f + index * 12f
            canvas.drawRoundRect(x, 170f - h * .7f, x + 7f, 170f + h * .7f, 4f, 4f, paint)
        }
        paint.style = Paint.Style.STROKE
        paint.shader = band
        paint.alpha = if (showQr) 48 else 223
        waves.forEachIndexed { i, path ->
            paint.strokeWidth = strokeWidths[i]
            canvas.drawPath(path, paint)
        }
        paint.style = Paint.Style.FILL
        paint.shader = null
        if (showQr) qr?.let { grid ->
            paint.color = Color.WHITE
            canvas.drawRoundRect(1230f, 280f, 1750f, 800f, 46f, 46f, paint)
            paint.color = ink
            paint.isAntiAlias = false
            val cell = 520f / (grid.size + 8)
            grid.forEachIndexed { row, cells ->
                cells.forEachIndexed { col, bit ->
                    if (bit == 1) {
                        val x = 1230f + (col + 4) * cell
                        val y = 280f + (row + 4) * cell
                        canvas.drawRect(x, y, x + cell, y + cell, paint)
                    }
                }
            }
            paint.isAntiAlias = true
        }
        canvas.restore()
    }
}
