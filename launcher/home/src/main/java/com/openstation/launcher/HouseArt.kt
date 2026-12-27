package com.openstation.launcher

import android.content.Context
import android.graphics.*
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.TextView
import kotlin.math.*

/** A static evening scene, separate from the real device state. Drawn once per visible page. */
internal class HouseSceneView(context: Context) : View(context) {
    private val trees = listOf(Triple(98f,335f,133f), Triple(139f,319f,160f),
        Triple(522f,332f,185f), Triple(567f,341f,103f))
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val path = Path()
    private val side = LinearGradient(150f, 142f, 483f, 431f, 0xFF6587B3.toInt(), 0xFF263145.toInt(), Shader.TileMode.CLAMP)
    private val front = LinearGradient(270f, 118f, 426f, 428f, 0xFFDCE4EB.toInt(), 0xFF7991AB.toInt(), Shader.TileMode.CLAMP)
    private val roof = LinearGradient(88f, 39f, 480f, 204f, 0xFF688DBB.toInt(), 0xFF182A49.toInt(), Shader.TileMode.CLAMP)
    private val glass = LinearGradient(235f, 211f, 307f, 400f, 0xFFFFEFBB.toInt(), 0xFFEB945B.toInt(), Shader.TileMode.CLAMP)
    private val halo = RadialGradient(427f, 283f, 136f, 0xA8FFC87C.toInt(), 0x00FFC87C, Shader.TileMode.CLAMP)

    private fun Canvas.fill(vararg p: Float, color: Int = Color.WHITE, shader: Shader? = null) {
        path.rewind()
        path.moveTo(p[0], p[1])
        for (i in 2 until p.size step 2) path.lineTo(p[i], p[i+1])
        path.close()
        paint.style = Paint.Style.FILL
        paint.color = color
        paint.shader = shader
        drawPath(path, paint)
        paint.shader = null
    }

    override fun onDraw(canvas: Canvas) = with(canvas) {
        save()
        scale(width / 650f, height / 460f)
        // Ground plane and two low, receding tree lines.
        paint.color = 0x4003070F
        drawOval(60f, 343f, 589f, 425f, paint)
        fill(43f,345f,311f,264f,607f,339f,329f,426f,color=0xFF263E59.toInt())
        fill(43f,345f,329f,426f,329f,432f,43f,353f,color=0xFF39516B.toInt())
        fill(329f,426f,607f,339f,607f,348f,329f,432f,color=0xFF152338.toInt())
        for ((x,y,h) in trees) {
            fill(x,y-h,x-29,y,x+29,y,color=0xFF31646A.toInt())
            fill(x,y-h,x,y,x+29,y,color=0xFF163947.toInt())
        }
        // Three-quarter render, based on a single ridge and parallel roof lines.
        fill(145f,174f,329f,227f,329f,392f,145f,338f,shader=side)
        fill(329f,227f,417f,112f,506f,176f,506f,337f,329f,392f,shader=front)
        fill(125f,178f,221f,51f,420f,108f,324f,235f,shader=roof)
        for (i in 1..8) {
            val x = i * 22f
            paint.color = 0x275797BB
            paint.strokeWidth = 2f
            drawLine(125+x,178+x*.287f,221+x,51+x*.287f,paint)
        }
        fill(125f,178f,324f,235f,324f,247f,125f,190f,color=0xFF152337.toInt())
        fill(324f,235f,420f,108f,525f,180f,525f,194f,420f,123f,324f,247f,color=0xFF17273D.toInt())
        fill(221f,51f,420f,108f,525f,180f,507f,177f,417f,116f,221f,59f,color=0xFF789BC6.toInt())
        fill(260f,119f,260f,56f,284f,63f,284f,126f,color=0xFF97AFC6.toInt())
        fill(284f,63f,304f,57f,304f,101f,284f,126f,color=0xFF364E67.toInt())
        fill(260f,56f,281f,50f,304f,57f,284f,63f,color=0xFFDCE0DB.toInt())
        for (i in 0..2) {
            val x = 170f + 48f * i
            val y = 224f + i * 14f
            fill(x-4,y-5,x+39,y+8,x+39,y+99,x-4,y+86,color=0xFF14263A.toInt())
            fill(x,y,x+34,y+10,x+34,y+92,x,y+82,shader=glass)
        }
        fill(354f,241f,477f,203f,477f,321f,354f,360f,color=0xFF304665.toInt())
        for (i in 0..2) {
            val x = 361f + i * 39f
            val y = 246f - i * 12f
            fill(x,y,x+33,y-10,x+33,y+91,x,y+101,shader=glass)
        }
        paint.shader = halo
        drawCircle(426f, 285f, 137f, paint)
        paint.shader = null
        fill(351f,360f,483f,319f,498f,325f,369f,366f,color=0xFF45536B.toInt())
        fill(369f,366f,498f,325f,498f,331f,369f,373f,color=0xFF152337.toInt())
        restore()
    }
}

internal class HouseSymbol(context: Context, private val kind: HouseIcon) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
        strokeWidth = 2.4f
        style = Paint.Style.STROKE
    }
    private val path = Path()
    var tone = TvStyle.ice
        set(value) { field = value; invalidate() }

    override fun onDraw(c: Canvas) {
        c.save()
        c.scale(width / 32f, height / 32f)
        paint.color = tone
        fun line(x: Int,y: Int,u: Int,v: Int) = c.drawLine(x.toFloat(),y.toFloat(),u.toFloat(),v.toFloat(),paint)
        fun circle(x: Int,y: Int,r: Int) = c.drawCircle(x.toFloat(),y.toFloat(),r.toFloat(),paint)
        fun box(x: Int, y: Int, w: Int, h: Int) = c.drawRoundRect(x.toFloat(),y.toFloat(),x+w.toFloat(),y+h.toFloat(),2f,2f,paint)
        when (kind) {
            HouseIcon.HOUSE -> {
                line(3,14,16,3); line(16,3,29,14); line(6,12,6,27); line(26,12,26,27)
                line(6,27,13,27); line(19,27,26,27); box(13,17,6,10)
            }
            HouseIcon.ROOM -> { box(8,4,16,24);line(4,28,28,28);line(18,16,19,16) }
            HouseIcon.LIGHT -> {
                path.rewind();path.moveTo(12f,22f)
                path.cubicTo(12f,18f,6f,17f,6f,12f);path.cubicTo(6f,-.5f,26f,-.5f,26f,12f)
                path.cubicTo(26f,17f,20f,18f,20f,22f);path.close()
                c.drawPath(path,paint);line(12,26,20,26);line(14,29,18,29)
            }
            HouseIcon.SWITCH -> {line(16,2,16,14);c.drawArc(4f,5f,28f,29f,-59f,298f,false,paint)}
            HouseIcon.TEMPERATURE -> {box(12,3,8,18);circle(16,23,6);line(16,11,16,24);line(24,7,27,7);line(24,13,27,13)}
            HouseIcon.HUMIDITY -> {
                path.rewind();path.moveTo(16f,3f)
                path.cubicTo(13f,9f,6f,14f,6f,19f);path.cubicTo(6f,32f,26f,32f,26f,19f)
                path.cubicTo(26f,14f,19f,9f,16f,3f);c.drawPath(path,paint)
            }
            HouseIcon.GROUP -> for (x in listOf(4,18)) for (y in listOf(4,18)) box(x,y,10,10)
            HouseIcon.SCENE -> {
                path.rewind(); path.moveTo(10f,5f);path.lineTo(27f,16f);path.lineTo(10f,27f)
                path.close();c.drawPath(path,paint)
            }
            HouseIcon.LOCK -> {box(6,13,20,15);c.drawArc(10f,3f,22f,23f,180f,180f,false,paint);line(16,19,16,22)}
            HouseIcon.SENSOR -> {
                circle(16,16,3)
                for (i in 0..1) for (a in listOf(-40f,140f)) {
                    val b = 3f + i*5
                    c.drawArc(b,b,32f-b,32f-b,a,80f,false,paint)
                }
            }
            HouseIcon.CLIMATE -> {for(i in 0..2){line(4,16,28,16);c.rotate(60f,16f,16f)}}
            HouseIcon.REFRESH -> {c.drawArc(5f,5f,27f,27f,35f,269f,false,paint);line(23,3,23,10);line(16,10,23,10)}
            HouseIcon.PHONE -> {box(8,3,16,26);line(14,25,18,25)}
            HouseIcon.COLOR -> {circle(16,11,8);circle(11,20,8);circle(21,20,8)}
        }
        c.restore()
    }
}

internal class HouseTiles(private val tv: StationLibraryActivity, private val host: FrameLayout) {
    private val eyebrow: TextView
    private val heading: TextView
    private val body: TextView

    init {
        with(tv) {
            host.place(HouseSceneView(tv), -12, 14, 640, 449)
            eyebrow = host.place(text("", 29, TvStyle.warm, true).apply { letterSpacing = .055f },
                10, 493, 604, 54)
            heading = host.place(text("", 61, medium = true, lines = 2).apply {
                setAutoSizeTextTypeUniformWithConfiguration(px(38), px(61), px(2), TypedValue.COMPLEX_UNIT_PX)
                letterSpacing = -.025f
                gravity = Gravity.TOP
            }, 6, 565, 615, 132)
            body = host.place(text("", 33, TvStyle.secondary, lines = 3).apply { gravity = Gravity.TOP },
                10, 688, 602, 122)
        }
    }

    fun select(item: Item) {
        val cell = item.home ?: return
        eyebrow.text = cell.eyebrow.uppercase()
        heading.text = cell.intro
        body.text = cell.hint
        body.animate().cancel()
        body.translationY = tv.px(8).toFloat()
        body.alpha = .55f
        body.animate().translationY(0f).alpha(1f).setDuration(150).start()
    }

    fun tile(tile: FrameLayout, item: Item, index: Int): (Boolean) -> Unit = with(tv) {
        val cell = requireNotNull(item.home)
        host.place(tile, 655 + (index % 2) * 535, 35 + (index / 2) * 256, 511, 233)
        val accent = when {
            cell.on == true || cell.icon == HouseIcon.SCENE -> TvStyle.warm
            cell.on == false -> TvStyle.secondary
            else -> TvStyle.ice
        }
        val mark = tile.place(HouseSymbol(tv, cell.icon), 32, 32, 53, 53)
        val value = tile.place(text(item.meta, 34, accent, true).apply {
            gravity = Gravity.CENTER_VERTICAL or Gravity.END
            setAutoSizeTextTypeUniformWithConfiguration(px(26), px(34), px(1), TypedValue.COMPLEX_UNIT_PX)
        }, 105, 28, 366, 59)
        val label = tile.place(text(item.label, 41, medium = true).apply {
            setAutoSizeTextTypeUniformWithConfiguration(px(29), px(41), px(1), TypedValue.COMPLEX_UNIT_PX)
        }, 34, 101, 443, 61)
        val detail = tile.place(text(item.detail, 31, TvStyle.secondary).apply {
            setAutoSizeTextTypeUniformWithConfiguration(px(26), px(31), px(1), TypedValue.COMPLEX_UNIT_PX)
        }, 35, 162, 442, 52)
        val dot = cell.swatch?.let { color ->
            tile.place(View(tv).apply {
                background = surface(color, 27).apply { setStroke(px(2), 0x55B1C3DD) }
            }, 32, 32, 54, 54)
        }
        if (dot != null) mark.visibility = View.INVISIBLE
        val paint: (Boolean) -> Unit = { focus ->
            val fill = when {
                focus -> Color.WHITE
                cell.on == true -> 0xFF373136.toInt()
                else -> 0xEB1F2938.toInt()
            }
            tile.background = surface(fill, 34).apply {
                setStroke(maxOf(px(1), 1), if (focus) Color.WHITE else 0x18FFFFFF)
            }
            val selectedTone = if (cell.on == true) 0xFF9B5615.toInt() else 0xFF254E77.toInt()
            mark.tone = if (focus) selectedTone else accent
            value.setTextColor(if (focus) selectedTone else accent)
            label.setTextColor(if (focus) TvStyle.background else Color.WHITE)
            detail.setTextColor(if (focus) TvStyle.quiet else TvStyle.secondary)
            val factor = if (focus) 1.014f else .99f
            tile.animate().cancel()
            tile.animate().scaleX(factor).scaleY(factor).setDuration(150).start()
        }
        paint(false)
        paint
    }
}
