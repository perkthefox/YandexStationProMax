package com.openstation.launcher

import android.content.Context
import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.text.Layout
import android.text.StaticLayout
import android.text.TextPaint
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

internal fun buildAssistantCard(context: Context, data: HomeWidget): View = AssistantCard(context, data)

/** A fixed scene in the same 1080p design coordinates as the home screen.
 * Text layout, geometry and shaders are created once per changed card, never per frame. */
private class AssistantCard(context: Context, data: HomeWidget) : View(context) {
    private val regular = Typeface.create("sans-serif", Typeface.NORMAL)
    private val medium = Typeface.create("sans-serif-medium", Typeface.NORMAL)
    private val thin = Typeface.create("sans-serif-light", Typeface.NORMAL)
    private val ink = TvStyle.white
    private val muted = TvStyle.secondary
    private val ice = TvStyle.ice
    private val warm = TvStyle.warm
    private val drawings = ArrayList<(Canvas) -> Unit>()
    private val w = when (data.kind) {
        "metric" -> 1380f
        "trend" -> 1640f
        "forecast" -> (940f + data.items.size * 142f).coerceAtMost(1640f)
        "comparison" -> if (data.items.size == 2) 1390f else 1580f
        else -> 1540f
    }
    private val left = 64f
    private val right = w - left
    private val space = right - left
    private val h: Float
    private val backgroundPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val edge = stroke(0x2AFFFFFF, 2f)
    private val bounds: RectF

    init {
        contentDescription = buildString {
            append(data.title)
            if (data.subtitle.isNotEmpty()) append(". ").append(data.subtitle)
            data.items.forEach {
                append(". ").append(it.label).append(' ').append(it.value)
                if (it.detail.isNotEmpty()) append(", ").append(it.detail)
            }
        }
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_YES
        val title = fit(data.title, space, 57, 43, 2, ink, medium)
        var y = 44f
        put(title, left, y)
        y += title.height
        if (data.subtitle.isNotBlank()) {
            val sub = fit(data.subtitle, space, 36, 32, 2, muted)
            put(sub, left, y + 10f)
            y += 10 + sub.height
        }
        y += 33f
        val items = data.items
        val body = when (data.kind) {
            "metric" -> metric(items.single(), y)
            "trend" -> trend(items, y)
            "comparison" -> columns(items, y, false)
            "forecast" -> {
                // Very long descriptions get the full width of a row instead of
                // being squeezed into one fifth of the card.
                val width = space / items.size - 52f
                if (items.any { measure(it.label, 32) > width * 1.8f ||
                        measure(it.value, 40) > width || measure(it.detail, 30) > width * 2.7f })
                    rows(items, y, false, true)
                else columns(items, y, true)
            }
            else -> rows(items, y, data.kind == "bars", false)
        }
        h = y + body + 44f
        bounds = RectF(1f, 1f, w - 1f, h - 1f)
        backgroundPaint.shader = RadialGradient(
            w * .9f, -h * .25f, w * .9f,
            intArrayOf(0xFF2C415C.toInt(), TvStyle.surface, 0xFF171E2A.toInt()),
            floatArrayOf(0f, .52f, 1f), Shader.TileMode.CLAMP
        )
        val size = TVScale(context)
        layoutParams = FrameLayout.LayoutParams(size.px(w.roundToInt()), size.px(h.roundToInt()), Gravity.CENTER)
    }

    override fun onDraw(canvas: Canvas) {
        canvas.save()
        canvas.scale(width / w, height / h)
        canvas.drawRoundRect(bounds, 46f, 46f, backgroundPaint)
        canvas.drawRoundRect(bounds, 46f, 46f, edge)
        for (i in drawings.indices) drawings[i](canvas)
        canvas.restore()
    }

    private fun fill(tint: Int) = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = tint }
    private fun stroke(tint: Int, line: Float) = fill(tint).apply {
        style = Paint.Style.STROKE
        strokeWidth = line
        strokeJoin = Paint.Join.ROUND
        strokeCap = Paint.Cap.ROUND
    }

    private fun font(size: Int, face: Typeface, tint: Int) = TextPaint(Paint.ANTI_ALIAS_FLAG).apply {
        textSize = size.toFloat()
        typeface = face
        color = tint
    }

    private fun measure(text: String, size: Int) = font(size, medium, ink).measureText(text)

    // Prefer a complete single line, then a readable wrap. Ellipsize only when
    // even the minimum type size can't fit the available lines.
    private fun fit(
        text: String, width: Float, preferred: Int, minSize: Int, lines: Int,
        tint: Int, face: Typeface = regular, align: Layout.Alignment = Layout.Alignment.ALIGN_NORMAL
    ): StaticLayout {
        val widthPx = width.toInt().coerceAtLeast(1)
        val paint = font(preferred, face, tint)
        val measured = paint.measureText(text)
        val ideal = if (measured <= widthPx) preferred else (preferred * widthPx / measured).toInt()
        fun layout(size: Int, limit: Int): StaticLayout {
            val p = font(size, face, tint)
            return StaticLayout.Builder.obtain(text, 0, text.length, p, widthPx)
                .setIncludePad(false)
                .setAlignment(align)
                .setMaxLines(limit)
                .setEllipsize(TextUtils.TruncateAt.END)
                .build()
        }
        if (lines == 1 || ideal >= minSize) return layout(ideal.coerceAtLeast(minSize), 1)
        var lo = minSize
        var hi = preferred
        var best = layout(lo, lines)
        while (lo < hi) {
            val size = (lo + hi + 1) / 2
            val candidate = layout(size, lines)
            if (candidate.getEllipsisCount(candidate.lineCount - 1) == 0 &&
                candidate.getLineEnd(candidate.lineCount - 1) == text.length) {
                best = candidate
                lo = size
            } else hi = size - 1
        }
        return best
    }

    private fun put(block: StaticLayout, x: Float, y: Float) {
        drawings.add { c ->
            c.save()
            c.translate(x, y)
            block.draw(c)
            c.restore()
        }
    }

    private fun center(text: String, x: Float, y: Float, width: Float, size: Int, floor: Int,
                       lines: Int, tint: Int, face: Typeface = regular) {
        if (text.isBlank()) return
        val block = fit(text, width, size, floor, lines, tint, face, Layout.Alignment.ALIGN_CENTER)
        put(block, x - width / 2f, y - block.height / 2f)
    }

    private fun line(x1: Float, y1: Float, x2: Float, y2: Float, tint: Int = 0x24FFFFFF) {
        val paint = stroke(tint, 2f)
        drawings.add { c -> c.drawLine(x1, y1, x2, y2, paint) }
    }

    private fun metric(item: WidgetItem, top: Float): Float {
        line(left, top, right, top)
        val value = item.value.ifBlank { item.label }
        val hasLabel = item.label.isNotBlank() && item.value.isNotBlank()
        val pct = item.percent
        val fieldWidth = if (pct != null) space - 386f else space
        val valueBlock = fit(value, fieldWidth, 154, 52, 2, ice, thin)
        val label = if (hasLabel) fit(item.label, fieldWidth, 44, 35, 2, ink, medium) else null
        val detail = if (item.detail.isNotBlank()) fit(item.detail, fieldWidth, 34, 30, 2, muted) else null
        val total = valueBlock.height + (label?.let { it.height + 16 } ?: 0) +
            (detail?.let { it.height + 20 } ?: 0)
        val height = max(374f, total + 66f)
        var y = top + (height - total) / 2f + 8
        if (label != null) {
            put(label, left, y)
            y += label.height + 16
        }
        put(valueBlock, left, y)
        if (detail != null) put(detail, left, y + valueBlock.height + 20)
        if (pct != null) {
            val x = right - 169
            val cy = top + height / 2f + 6
            val ring = RectF(x - 137, cy - 137, x + 137, cy + 137)
            val track = stroke(0x23FFFFFF, 23f)
            val progress = stroke(ice, 23f).apply {
                strokeCap = Paint.Cap.BUTT
                shader = LinearGradient(x - 144, cy, x + 144, cy, 0xFF77ABC5.toInt(), ice, Shader.TileMode.CLAMP)
            }
            drawings.add { c ->
                c.drawArc(ring, -90f, 360f, false, track)
                if (pct > 0) c.drawArc(ring, -90f, 3.6f * pct, false, progress)
            }
            center("$pct%", x, cy, 225f, 68, 51, 1, ink, medium)
        }
        return height
    }

    private fun rows(items: List<WidgetItem>, top: Float, bars: Boolean, weather: Boolean): Float {
        val hasIcons = weather && items.any { it.icon != null }
        val rowHeight = min(
            (936f - top - 44f) / items.size,
            (if (bars) 142f else 122f) + (5 - items.size) * 13f
        )
        val valueWidth = (items.maxOf { measure(it.value, 43) } + 38f).coerceIn(208f, space * .45f)
        val start = left + if (hasIcons) 112f else 0f
        val labelWidth = right - start - valueWidth - 28
        for ((i, item) in items.withIndex()) {
            val y = top + rowHeight * i
            if (i == 0 || !bars) line(left, y, right, y)
            val chart = if (bars) item.percent else null
            val bodyH = rowHeight - if (chart != null) 21f else 0f
            val cy = y + bodyH * .5f
            val value = item.value.ifBlank { chart?.let { "$it%" }.orEmpty() }
            val labelSpace = if (value.isBlank()) right - start else labelWidth
            val title = fit(item.label, labelSpace, 41, 32, if (item.detail.isBlank()) 2 else 1, ink, medium)
            val detail = if (item.detail.isNotBlank()) fit(item.detail, labelSpace, 31, 28, 1, muted) else null
            val groupHeight = title.height + (detail?.let { it.height + 6 } ?: 0)
            if (hasIcons) weatherIcon(item.icon, left + 40f, cy, 82)
            if (item.label.isNotBlank()) put(title, start, cy - groupHeight / 2f)
            if (detail != null) put(detail, start, cy + groupHeight / 2f - detail.height)
            if (value.isNotEmpty()) {
                val block = fit(value, if (item.label.isBlank()) space else valueWidth, 44, 32, 2,
                    ice, medium, Layout.Alignment.ALIGN_OPPOSITE)
                put(block, right - block.width, cy - block.height / 2f)
            }
            if (chart != null) {
                val base = y + rowHeight - 22f
                val track = fill(0x20FFFFFF)
                val color = fill(ice).apply {
                    shader = LinearGradient(left, base, right, base, 0xFF71ACE6.toInt(), 0xFF94E4DF.toInt(), Shader.TileMode.CLAMP)
                }
                drawings.add { c ->
                    c.drawRoundRect(left, base, right, base + 13, 6.5f, 6.5f, track)
                    if (chart > 0) c.drawRoundRect(left, base, left + space * chart / 100f, base + 13, 6.5f, 6.5f, color)
                }
            }
        }
        return rowHeight * items.size
    }

    private fun columns(items: List<WidgetItem>, top: Float, weather: Boolean): Float {
        val n = items.size
        val gutter = 16f
        val width = (space - gutter * (n - 1)) / n
        val usable = width - 38
        val hasIcons = weather && items.any { it.icon != null }
        val hasDetail = items.any { it.detail.isNotBlank() }
        val height = if (weather) (if (hasIcons) 426f else 314f) else 418f
        val valueSize = if (weather) 78 else 82
        val maxWidth = items.maxOf { measure(it.value, valueSize) }
        val size = min(valueSize, (valueSize * usable / maxWidth).toInt().coerceAtLeast(38))
        val background = fill(0x0CFFFFFF)
        val rim = stroke(0x19FFFFFF, 1.5f)
        for ((i, item) in items.withIndex()) {
            val x = left + (width + gutter) * i
            val cx = x + width / 2f
            val panel = RectF(x, top, x + width, top + height)
            drawings.add { c ->
                c.drawRoundRect(panel, 30f, 30f, background)
                c.drawRoundRect(panel, 30f, 30f, rim)
            }
            center(item.label, cx, top + if (weather) 65 else 86, usable,
                   if (weather) 39 else 43, 32, 2, ink, medium)
            if (hasIcons) weatherIcon(item.icon, cx, top + 175, 118)
            val valueY = if (weather) (if (hasIcons) 279 else 167) else (if (hasDetail) 207 else 251)
            center(item.value, cx, top + valueY, usable, size, 32, if (weather) 1 else 2, ice, medium)
            center(item.detail, cx, top + height - if (weather) 58 else 86, usable,
                   33, 28, if (weather) 3 else 4, muted)
        }
        return height
    }

    private fun weatherIcon(icon: String?, x: Float, y: Float, size: Int) {
        val res = when (icon) {
            "sunny" -> R.drawable.ic_sp_weather_sun
            "cloudy" -> R.drawable.ic_sp_weather_cloud
            "partly_cloudy" -> R.drawable.ic_sp_weather_partly
            "rain" -> R.drawable.ic_sp_weather_rain
            "snow" -> R.drawable.ic_sp_weather_snow
            "storm" -> R.drawable.ic_sp_weather_thunder
            "fog" -> R.drawable.ic_sp_weather_fog
            else -> return
        }
        val iconDrawable = context.getDrawable(res)?.mutate() ?: return
        val x0 = (x - size / 2f).roundToInt()
        val y0 = (y - size / 2f).roundToInt()
        iconDrawable.setBounds(x0, y0, x0 + size, y0 + size)
        drawings.add { c -> iconDrawable.draw(c) }
    }

    private fun trend(items: List<WidgetItem>, top: Float): Float {
        val scale = TrendScale(items.map { requireNotNull(it.number) })
        val normalCell = min(320f, space / items.size)
        val short = items.all { measure(it.label, 28) < normalCell - 10 && measure(it.value, 31) < normalCell - 10 }
        // Reserve half a label at both edges before placing the data. Moving
        // just the text inwards can put the first tick on top of its neighbour.
        val cell = if (short) normalCell else 362f
        val firstX = left + cell * .5f
        val lastX = right - cell * .5f
        val step = (lastX - firstX) / items.lastIndex
        val plotTop = top + 92f
        val bottom = plotTop + 321f
        val xs = items.indices.map { firstX + step * it }
        val ys = scale.positions.map { plotTop + it * (bottom - plotTop) }
        val path = Path().apply {
            moveTo(xs.first(), ys.first())
            for (i in 1 until xs.size) lineTo(xs[i], ys[i])
        }
        // Straight segments through the actual points, no overshoot or invented samples.
        val stroke = stroke(ice, 7f).apply {
            shader = LinearGradient(firstX, plotTop, lastX, bottom, 0xFF77AECF.toInt(), 0xFF96E4FF.toInt(), Shader.TileMode.CLAMP)
        }
        val shade = Path(path).apply {
            lineTo(lastX, bottom + 32)
            lineTo(firstX, bottom + 32)
            close()
        }
        val gradient = fill(ice).apply {
            shader = LinearGradient(0f, plotTop, 0f, bottom + 32, 0x2E91D4FF, 0x0091D4FF, Shader.TileMode.CLAMP)
        }
        // Zero gets its own true baseline even if it is close to an extreme.
        val zero = scale.zero?.let { plotTop + it * (bottom - plotTop) }
        for (i in 0..4) {
            val y = plotTop + (bottom - plotTop) * i / 4
            if (zero == null || kotlin.math.abs(zero - y) > 16f) line(firstX, y, lastX, y, 0x1DFFFFFF)
        }
        if (zero != null) {
            line(firstX, zero, lastX, zero, 0x70FFFFFF)
            center("0", firstX - 37f, zero, 48f, 27, 27, 1, muted)
        }
        val inner = fill(TvStyle.surface)
        val normal = fill(ice)
        val last = fill(warm)
        val glow = fill(0x2FF2CA8B)
        drawings.add { c ->
            c.drawPath(shade, gradient)
            c.drawPath(path, stroke)
            for (i in xs.indices) {
                val end = i == xs.lastIndex
                if (end) c.drawCircle(xs[i], ys[i], 26f, glow)
                c.drawCircle(xs[i], ys[i], if (end) 15f else 11f, if (end) last else normal)
                c.drawCircle(xs[i], ys[i], if (end) 7f else 5f, inner)
            }
        }
        // Long period labels get fewer ticks, not tiny type. Anchor both ends;
        // every sample is retained in the path and accessibility description.
        val ticks = if (short) items.indices.toList() else {
            val count = min(items.size, 4)
            (0 until count).map { (it * items.lastIndex.toFloat() / (count - 1)).roundToInt() }
        }
        val minGap = ticks.zipWithNext { a, b -> xs[b] - xs[a] }.minOrNull() ?: cell
        val labelWidth = min(cell, minGap - 8f)
        for (i in ticks) {
            val x = xs[i]
            val color = if (i == items.lastIndex) warm else ink
            center(items[i].value, x, ys[i] - (if (short) 48 else 60), labelWidth, 37, 29,
                if (short) 1 else 2, color, medium)
            center(items[i].label, x, bottom + 88f, labelWidth, 31, 28, 2, muted)
        }
        return 550f
    }
}
