package com.openstation.launcher

import android.content.Context
import android.content.Intent
import android.graphics.*
import android.graphics.drawable.Drawable
import android.view.View
import kotlin.math.*

internal data class HomeApp(
    val id: String,
    val title: String,
    val icon: Drawable? = null,
    val launch: Intent? = null,
    val banner: Drawable? = null,
    val accent: Int = 0xff526990.toInt()
)

/** A single coordinate system for text, icons, line weights and margins, from HD to UHD. */
internal class TVScale(context: Context) {
    private val metrics = context.resources.displayMetrics
    private val scale = minOf(metrics.widthPixels / 1920f, metrics.heightPixels / 1080f)
    fun px(n: Int) = (n * scale).roundToInt()
}

/** Sample a tiny copy on the package worker, never on a frame or key repeat. */
internal fun appTone(icon: Drawable?): Int {
    val fallback = 0xFF586D88.toInt()
    if (icon == null) return fallback
    val swatch = Bitmap.createBitmap(20, 20, Bitmap.Config.ARGB_8888)
    val old = Rect(icon.bounds)
    return try {
        icon.setBounds(0, 0, 20, 20)
        icon.draw(Canvas(swatch))
        var weight = 0
        var red = 0
        var green = 0
        var blue = 0
        for (x in 0..19) for (y in 0..19) {
            val p = swatch.getPixel(x, y)
            val r = Color.red(p)
            val g = Color.green(p)
            val b = Color.blue(p)
            val d = maxOf(r, g, b) - minOf(r, g, b)
            if (d < 32 || Color.alpha(p) < 190) continue
            weight += d
            red += d * r
            green += d * g
            blue += d * b
        }
        if (weight < 500) fallback else Color.rgb(red / weight, green / weight, blue / weight)
    } catch (_: RuntimeException) {
        fallback
    } finally {
        icon.bounds = old
    }
}

/** Avoid white poster backgrounds that erase the white selection border. */
internal fun isUsefulBanner(banner: Drawable): Boolean {
    val sample = Bitmap.createBitmap(24, 14, Bitmap.Config.ARGB_8888)
    val old = Rect(banner.bounds)
    return try {
        banner.setBounds(0, 0, 24, 14)
        banner.draw(Canvas(sample))
        var blank = 0
        for (x in 0..23) for (y in 0..13) {
            val p = sample.getPixel(x, y)
            if (Color.alpha(p) < 70 || minOf(Color.red(p), Color.green(p), Color.blue(p)) > 224) blank++
        }
        blank < 24 * 14 * .72
    } catch (_: RuntimeException) {
        false
    } finally {
        banner.bounds = old
    }
}

/** Record the tile once. During navigation only RenderNode properties change. */
internal class ShelfArtwork(context: Context, private val app: HomeApp, private val musicCover: Bitmap?) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private val rect = RectF(8f, 4f, 392f, 220f)
    private val clip = Path().apply { addRoundRect(rect, 33f, 33f, Path.Direction.CW) }
    private val gradient: Shader
    private val glass = LinearGradient(0f, 0f, 0f, 224f, 0x65FFFFFF, 0x16FFFFFF, Shader.TileMode.CLAMP)
    private val wave = Path()
    private val iconMask = Path()
    private val musicSrc = musicCover?.let {
        val slice = it.width * 9 / 16
        val top = (it.height - slice) / 2
        Rect(0, top, it.width, top + slice)
    }

    init {
        isFocusableInTouchMode = true
        isClickable = true
        contentDescription = app.title
        val tones = when (app.id) {
            "music" -> intArrayOf(0xFF4F215E.toInt(), 0xFFBC3A51.toInt(), 0xFFFFAD6B.toInt())
            "radio" -> intArrayOf(0xFF1E295D.toInt(), 0xFF3B5DC5.toInt(), 0xFF9D9EFD.toInt())
            "market" -> intArrayOf(0xFF063948.toInt(), 0xFF117C7F.toInt(), 0xFF42C6AD.toInt())
            else -> intArrayOf(0xFF111827.toInt(), mix(app.accent, 0xFF1B2333.toInt(), .61f),
                mix(app.accent, 0xFFC7C6EB.toInt(), .24f))
        }
        gradient = LinearGradient(30f, 217f, 344f, -70f, tones, floatArrayOf(0f, .56f, 1f), Shader.TileMode.CLAMP)
    }

    private fun mix(a: Int, b: Int, t: Float): Int {
        fun channel(k: Int) = (((a shr k) and 255) * (1f - t) + ((b shr k) and 255) * t).roundToInt()
        return Color.rgb(channel(16), channel(8), channel(0))
    }

    override fun onDraw(canvas: Canvas) {
        canvas.save()
        canvas.scale(width / 400f, height / 224f)
        canvas.clipPath(clip)
        paint.style = Paint.Style.FILL
        paint.alpha = 255
        paint.shader = gradient
        canvas.drawRect(rect, paint)
        paint.shader = null
        when (app.id) {
            "music" -> {
                musicCover?.let { canvas.drawBitmap(it, musicSrc, rect, paint) }
                canvas.drawColor(0x44090815)
                paint.color = Color.WHITE
                for (i in 0..6) {
                    val x = 200f + (i - 3) * 23
                    val h = when (i) { 0 -> 19; 1 -> 38; 2 -> 65; 3 -> 34; 4 -> 53; 5 -> 30; else -> 15 }
                    canvas.drawRoundRect(x - 7, 112f - h, x + 7, 112f + h, 7f, 7f, paint)
                }
            }
            "radio" -> {
                paint.style = Paint.Style.STROKE
                paint.strokeWidth = 2.1f
                for (i in 0..13) {
                    val r = 104 + i * 13f
                    paint.color = Color.argb(63 - i * 3, 224, 240, 255)
                    canvas.drawCircle(200f, 112f, r, paint)
                }
                paint.strokeCap = Paint.Cap.ROUND
                paint.color = Color.WHITE
                paint.strokeWidth = 13f
                for (i in 0..1) {
                    val r = 44f + i * 32f
                    canvas.drawArc(200-r, 112-r, 200+r, 112+r, -44f, 88f, false, paint)
                    canvas.drawArc(200-r, 112-r, 200+r, 112+r, 136f, 88f, false, paint)
                }
                paint.style = Paint.Style.FILL
                canvas.drawCircle(200f, 112f, 17f, paint)
            }
            "market" -> {
                for (i in 0..2) {
                    val y = 93f + 32 * i
                    wave.rewind()
                    wave.moveTo(0f, y)
                    wave.cubicTo(134f, y + 134f, 213f, y - 146f, 425f, y - 73f)
                    wave.lineTo(420f, 230f)
                    wave.lineTo(0f, 230f)
                    paint.color = Color.argb(30, 157, 255, 247)
                    canvas.drawPath(wave, paint)
                }
                paint.color = Color.WHITE
                for (x in 0..1) for (y in 0..1) {
                    val dx = 138f + x * 69
                    val dy = 50f + y * 69
                    canvas.drawRoundRect(dx, dy, dx + 55f, dy + 55f, 15f, 15f, paint)
                }
            }
            else -> {
                if (app.banner != null) {
                    app.banner.setBounds(8, 4, 392, 220)
                    app.banner.draw(canvas)
                } else {
                    paint.color = 0x10FFFFFF
                    canvas.drawCircle(361f, 242f, 222f, paint)
                    canvas.drawCircle(47f, -122f, 288f, paint)
                    app.icon?.apply {
                        val ratio = (intrinsicWidth.toFloat() / intrinsicHeight.coerceAtLeast(1)).coerceIn(.6f, 2f)
                        val halfWidth = minOf(147f, 86 * ratio)
                        val halfHeight = minOf(86f, halfWidth / ratio)
                        setBounds((200 - halfWidth).roundToInt(), (112 - halfHeight).roundToInt(),
                            (200 + halfWidth).roundToInt(), (112 + halfHeight).roundToInt())
                        iconMask.rewind()
                        iconMask.addRoundRect(200f - halfWidth, 112f - halfHeight, 200f + halfWidth, 112f + halfHeight,
                            31f, 31f, Path.Direction.CW)
                        canvas.save()
                        canvas.clipPath(iconMask)
                        draw(canvas)
                        canvas.restore()
                    }
                }
            }
        }
        paint.alpha = 255
        paint.shader = glass
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = 2.5f
        canvas.drawPath(clip, paint)
        canvas.restore()
    }
}
