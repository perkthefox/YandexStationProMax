package com.perkthefox.station.overlay

import android.animation.ValueAnimator
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.RadialGradient
import android.graphics.Shader
import android.graphics.Typeface
import android.text.TextPaint
import android.text.TextUtils

/** A bounded lower-third. All layout, selection of accents, gradients and
 * glyph metrics are cached. Audio levels alone do not cause a redraw. */
internal class ReplyPaint {
    private val page = ReplyPages()
    private val panel = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap=Paint.Cap.ROUND }
    private val ink = TextPaint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create("sans-serif", Typeface.NORMAL)
        color = Color.WHITE
        fontFeatureSettings = "tnum"
    }
    private val value = TextPaint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        textAlign = Paint.Align.CENTER
        color = Color.WHITE
    }
    private val tint = 0xff9edbff.toInt()
    private val mint = 0xffa6ecd8.toInt()
    private val gold = 0xffffce8c.toInt()
    private val background = LinearGradient(0f,0f,510f,185f,
        0xff172c40.toInt(),0xff101923.toInt(),Shader.TileMode.CLAMP)
    private val glow = RadialGradient(57f,0f,245f,0x443882cc,0x00132639,Shader.TileMode.CLAMP)
    private val edge = LinearGradient(0f,0f,640f,200f,0x579fdfff,0x1fffffff,Shader.TileMode.CLAMP)
    private val wave = floatArrayOf(.32f,.74f,1f,.49f,.65f)
    private var fact=ReplyFact(ReplyFact.Kind.VOICE)
    private var turn:Long? = null
    private var home=false
    private var lines=emptyList<Line>()
    private var words=0
    private var reveal=0L
    private var move=0L
    private var startX=0f
    private var startY=0f
    private var targetX=0f
    private var targetY=0f
    private var label=""
    private var weatherSize=55f
    private var animated=true
    private val spacing get()=if (home) 43f else 40f
    private val left get()=when {
        !home -> 86f
        fact.kind==ReplyFact.Kind.WEATHER -> 228f
        fact.kind==ReplyFact.Kind.VOICE -> 110f
        else -> 132f
    }
    // Keep a single small surface; don't resize WindowManager for each word.
    val width get() = if (home) 1060f else 900f
    val height get() = if (home) 186f else 144f
    val visible get() = lines.isNotEmpty()
    val expanded get() = visible && home
    private class Highlight(val start: Int, val end: Int, val offset: Float, val after: Float)
    private class Line(val text: String, val starts: IntArray, val offsets: FloatArray,
                       val accents: List<Highlight>)

    fun clear() {
        page.clear()
        lines=emptyList()
        turn=null
        words=0
        label=""
        targetX=0f
    }

    private fun transition(now:Long):Float {
        val x=if (animated) 1f-((now-move)/210f).coerceIn(0f,1f) else 0f
        return x*x*x
    }

    fun set(state:ReplyState,now:Long) {
        if (state.body.isEmpty()) { clear(); return }
        if (state.turn!=turn || state.expanded!=home) {
            clear()
            animated=ValueAnimator.areAnimatorsEnabled()
        }
        turn=state.turn
        home=state.expanded
        val chosen=if (home) ReplyFact.read(state.title,state.body) else ReplyFact(ReplyFact.Kind.VOICE)
        val newFact=chosen!=fact
        if (newFact && chosen.kind==ReplyFact.Kind.WEATHER) {
            value.textSize=26f
            label=TextUtils.ellipsize(chosen.label,value,158f,TextUtils.TruncateAt.END).toString()
            value.textSize=56f
            weatherSize=minOf(56f,56f*114f/value.measureText(chosen.value).coerceAtLeast(1f))
        }
        fact=chosen
        ink.textSize=if (home) 35f else 32f
        if (page.offer(state.body,if(home) 3 else 2,now) {
            ink.breakText(it,true,width-left-44f,null)
        } || newFact) prepare(now)
    }

    private fun prepare(now:Long) {
        val previous=words
        val wasVisible=visible
        words=0
        var maxLength=0f
        lines=page.lines.map { text ->
            val starts=mutableListOf(0)
            for (i in 1 until text.length) if (text[i-1]==' ') starts.add(i)
            words+=starts.size
            maxLength=maxOf(maxLength,ink.measureText(text))
            Line(text,starts.toIntArray(),FloatArray(starts.size){ ink.measureText(text,0,starts[it]) },
                ReplyFact.emphasis.findAll(text).map {
                    Highlight(it.range.first, it.range.last + 1, ink.measureText(text, 0, it.range.first),
                        ink.measureText(text, 0, it.range.last + 1))
                }.toList())
        }
        if (page.started==now || !wasVisible) reveal=now
        else if (words>previous) reveal=maxOf(reveal,now-previous*68L)
        val x=(left+maxLength+32f).coerceIn(310f,width-10f)
        val y=height-14f-maxOf(if(home && fact.kind==ReplyFact.Kind.WEATHER) 159f else 116f,
            lines.size*spacing+35f)
        val factor=transition(now)
        startX=if (wasVisible) targetX+(startX-targetX)*factor else x
        startY=if (wasVisible) targetY+(startY-targetY)*factor else y
        targetX=maxOf(x, targetX) // don't contract on a line wrap
        targetY=y
        move=now
    }

    private fun icon(c:Canvas,mid:Float,fade:Int) {
        val kind=fact.kind
        panel.style=Paint.Style.FILL
        panel.color=tint
        panel.alpha=fade
        if (kind==ReplyFact.Kind.WEATHER) {
            c.save()
            c.translate(62f,mid-15f)
            if (label=="Ясно") {
                panel.color=gold
                panel.alpha=fade
                c.drawCircle(0f,0f,15f,panel)
                panel.strokeWidth=3.5f
                repeat(8) { c.drawLine(20f,0f,25f,0f,panel);c.rotate(45f) }
            } else {
                val dy=if (label=="Снег" || label=="Дождь" || label=="Туман") -7f else 0f
                c.drawCircle(-10f,dy+2f,10f,panel)
                c.drawCircle(2f,dy-4f,14f,panel)
                c.drawCircle(14f,dy+3f,9f,panel)
                c.drawRect(-10f,dy+1f,14f,dy+12f,panel)
                if (dy<0) {
                    panel.strokeWidth=3.5f
                    if (label=="Туман") {
                        c.drawLine(-16f,13f,12f,13f,panel)
                        c.drawLine(-6f,20f,17f,20f,panel)
                    } else for (i in -1..1) {
                        val x=i*12f
                        if (label=="Снег") c.drawCircle(x,if (i==0) 20f else 14f,3.3f,panel)
                        else c.drawLine(x,13f,x-3f,20f,panel)
                    }
                }
            }
            c.restore()
            value.color=Color.WHITE
            value.alpha=fade
            value.textSize=weatherSize
            c.drawText(fact.value,142f,mid-16f-(value.ascent()+value.descent())*.5f,value)
            value.textSize=26f
            value.color=tint
            value.alpha=fade
            c.drawText(label,113f,mid+48f,value)
            panel.color=0x40b8ddff
            panel.strokeWidth=1.5f
            c.drawLine(203f,mid-48f,203f,mid+48f,panel)
        } else if (kind==ReplyFact.Kind.VOICE) {
            for (i in wave.indices) {
                val x=if (home) 39f+i*10f else 30f+i*8f
                val h=wave[i]*if (home) 24f else 18f
                c.drawRoundRect(x,mid-h,x+5.5f,mid+h,4f,4f,panel)
            }
        } else {
            c.save()
            c.translate(74f,mid)
            val color=when(kind) {
                ReplyFact.Kind.CLOCK -> tint
                ReplyFact.Kind.TIMER -> gold
                else -> mint
            }
            panel.style=Paint.Style.STROKE
            panel.strokeWidth=4.5f
            panel.color=color
            panel.alpha=if(kind==ReplyFact.Kind.PERCENT) fade/5 else fade
            c.drawCircle(0f,0f,32f,panel)
            panel.alpha=fade
            when(kind) {
                ReplyFact.Kind.CLOCK -> {
                    c.rotate(fact.minute*.5f)
                    c.drawLine(0f,0f,0f,-15f,panel)
                    c.rotate(fact.minute*6f-fact.minute*.5f)
                    c.drawLine(0f,0f,0f,-23f,panel)
                }
                ReplyFact.Kind.TIMER -> {
                    c.drawLine(-7f,-41f,7f,-41f,panel)
                    c.drawLine(0f,0f,14f,-15f,panel)
                }
                else -> {
                    c.drawArc(-32f,-32f,32f,32f,-90f,fact.percent*3.6f,false,panel)
                    value.textSize=28f
                    value.color=color
                    value.alpha=fade
                    c.drawText("%",0f,-(value.ascent()+value.descent())*.5f,value)
                }
            }
            c.restore()
        }
    }

    fun draw(c:Canvas,now:Long):Long {
        if (page.advance(now)) prepare(now)
        val remaining=transition(now)
        val y=targetY+(startY-targetY)*remaining
        val x=targetX+(startX-targetX)*remaining
        val radius=32f
        val bottom=height-14f
        val mid=(bottom+y)*.5f
        val intro=if (animated) ((now-page.started)/180f).coerceIn(0f,1f) else 1f
        val fade=(255*intro).toInt()
        panel.style=Paint.Style.FILL
        panel.color=0x24000000
        c.drawRoundRect(7f,y+4f,x+4f,bottom+9f,radius+4f,radius+4f,panel)
        panel.color=Color.WHITE
        panel.shader=background
        c.drawRoundRect(10f,y,x,bottom,radius,radius,panel)
        panel.shader=glow
        c.drawRoundRect(10f,y,x,bottom,radius,radius,panel)
        panel.shader=edge
        panel.strokeWidth=1.4f
        panel.style=Paint.Style.STROKE
        c.drawRoundRect(10f,y,x,bottom,radius,radius,panel)
        panel.shader=null
        c.save()
        c.clipRect(12f,y+5f,x-12f,bottom-5f)
        icon(c,mid,fade)
        val age=now-reveal
        var baseline=mid-(lines.size-1)*spacing*.5f-(ink.ascent()+ink.descent())*.5f+7f*(1f-intro)
        var at=0
        val emphasis=if (fact.kind==ReplyFact.Kind.TIMER) gold else mint
        for(line in lines) {
            val count=if (animated) (age/68L+1-at).toInt().coerceIn(0,line.starts.size) else line.starts.size
            if (count>0) {
                val last=count-1
                val visible=line.starts.getOrNull(count) ?: line.text.length
                val a=if (animated) ((age-(at+last)*68L)/68f).coerceIn(0f,1f) else 1f
                // Lay out each line only once and reveal it as the response arrives.
                val upto=if (a>=1f) visible else line.starts[last]
                var runStart = 0
                var runOffset = 0f
                for (highlight in line.accents) {
                    if (highlight.start >= upto) break
                    if (runStart < highlight.start) {
                        ink.color = Color.WHITE
                        ink.alpha = fade
                        c.drawText(line.text, runStart, highlight.start, left + runOffset, baseline, ink)
                    }
                    ink.color = emphasis
                    ink.alpha = fade
                    runStart = minOf(upto, highlight.end)
                    c.drawText(line.text, highlight.start, runStart, left + highlight.offset, baseline, ink)
                    runOffset = highlight.after
                }
                ink.color = Color.WHITE
                ink.alpha = fade
                if (runStart < upto) c.drawText(line.text, runStart, upto, left + runOffset, baseline, ink)
                if (upto < visible) {
                    ink.alpha = (fade * (.32f + .68f * a)).toInt()
                    c.drawText(line.text, upto, visible, left + line.offsets[last], baseline, ink)
                }
            }
            at+=line.starts.size
            baseline+=spacing
        }
        c.restore()
        return when {
            animated && (age<words*68L || remaining>0f || intro<1f) -> 32L
            page.hasNext -> (page.due-now).coerceAtLeast(1L)
            else -> 0L
        }
    }
}
