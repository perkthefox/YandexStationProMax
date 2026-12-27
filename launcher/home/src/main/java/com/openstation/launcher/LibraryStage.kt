package com.openstation.launcher

import android.graphics.Color
import android.os.SystemClock
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.TextView
import org.json.JSONObject
import java.util.Locale

internal data class Playback(
    val title: String, val artist: String, val album: String, val service: String, val cover: String,
    val running: Boolean, val position: Long, val duration: Long, val stamp: Long
) {
    val loaded get() = title.isNotBlank()
    fun at(now: Long): Long {
        val delta = if (running) (now - stamp).coerceIn(0L, 5000L) else 0
        return (position + delta).coerceIn(0L, duration.coerceAtLeast(0))
    }
    companion object {
        val empty = Playback("", "", "", "", "", false, 0L, 0L, 0L)

        fun parse(data: JSONObject, now: Long): Playback {
            val playing = data.optBoolean("playing") && !data.optBoolean("paused")
            val title = data.optString("title").trim()
            return Playback(title, data.optString("artist"), data.optString("album"), data.optString("sourceLabel"),
                data.optString("coverUrl"), playing, data.optLong("positionMs").coerceAtLeast(0),
                data.optLong("durationMs").coerceAtLeast(0), now)
        }

        fun clock(millis: Long): String {
            val seconds = millis / 1000
            return String.format(Locale.ROOT, "%d:%02d", seconds / 60, seconds % 60)
        }
    }
}

/** Render-only screen compositions. Input, navigation state and the action whitelist belong to the Activity. */
internal class LibraryStage(
    private val tv: StationLibraryActivity,
    private val host: FrameLayout,
    private val kind: Stage,
    private val sky: Atmosphere
) {
    private val house by lazy { HouseTiles(tv, host) }
    private var lastItem: Item? = null
    private var lastImage: String? = null
    private var showChoice: (Item, Int) -> Unit = { _, _ -> }
    private var renderTrack: (Playback) -> Unit = {}
    private var updateTime: (Playback) -> Unit = {}
    private var transport: ImageView? = null
    private var playing = false

    private fun TextView.centered() = apply { gravity = Gravity.CENTER }
    private fun TextView.fit(base: Int, minimum: Int) = apply {
        setAutoSizeTextTypeUniformWithConfiguration(tv.px(minimum), tv.px(base), maxOf(1, tv.px(2)), TypedValue.COMPLEX_UNIT_PX)
    }
    private fun View.arrive(shift: Int = 10) {
        animate().cancel()
        alpha = .5f
        translationY = tv.px(shift).toFloat()
        animate().translationY(0f).alpha(1f).setDuration(185).start()
    }

    private fun iconBox(radius: Int = 36) = ImageView(tv).apply {
        background = tv.surface(0xFF202839.toInt(), radius)
        clipToOutline = true
        scaleType = ImageView.ScaleType.FIT_CENTER
    }
    private fun glyph(id: Int, tint: Int = TvStyle.ice) = ImageView(tv).apply {
        setImageResource(id)
        setColorFilter(tint)
    }

    init {
        when (kind) {
            Stage.SHOP -> showcase()
            Stage.MUSIC -> record()
            Stage.RADIO -> tuner()
            Stage.REMOTE, Stage.STATION -> hardware()
            Stage.HOUSE -> showChoice = { item, _ -> house.select(item) }
            Stage.LIST -> Unit
        }
    }

    fun select(item: Item, index: Int) {
        if (lastItem === item) return
        lastItem = item
        showChoice(item, index)
    }

    fun media(track: Playback) {
        playing = track.running
        renderTrack(track)
        tick(track)
        transport?.setImageResource(if (playing) R.drawable.ic_pause else R.drawable.ic_play)
    }
    fun tick(track: Playback) = updateTime(track)

    private fun showcase() = with(tv) {
        // The large image and small shelf icons use the actual package art from the same catalogue.
        host.place(LightField(tv), 888, -68, 950, 640)
        val badge = host.place(FrameLayout(tv), 1123, 2, 480, 480)
        val plate = badge.place(LogoPlate(tv), 0, 0, 480, 480)
        val artwork = BoundedLogo(tv)
        badge.addView(artwork)
        val category = host.place(text("", 33, TvStyle.ice, true), 6, 48, 1010, 55)
        val name = host.place(text("", 94, medium = true).fit(94, 53), 0, 112, 1040, 126)
        val summary = host.place(text("", 38, TvStyle.secondary, lines = 3).apply {
            gravity = Gravity.TOP
            setLineSpacing(px(5).toFloat(), 1f)
        }, 6, 259, 956, 151)
        val info = host.place(text("", 32, TvStyle.white, true), 6, 417, 1020, 55)
        val rule = View(tv).apply { setBackgroundColor(0x28FFFFFF) }
        host.place(rule, 0, 513, 1708, 2)
        showChoice = { item, _ ->
            val feature = item.feature
            sky.configure(Stage.SHOP, feature.tint)
            category.text = item.detail.substringBefore("  ·  ")
            name.text = item.label
            summary.text = feature.description.ifBlank { item.detail }
            info.text = listOf(feature.version, item.meta, feature.action).filter { it.isNotBlank() }.joinToString("    ·    ")
            plate.tone(feature.tint)
            artwork.setImageDrawable(null)
            item.icon?.invoke(artwork)
            badge.arrive(18)
            name.arrive()
            summary.arrive()
        }
    }

    private fun record() = with(tv) {
        val artwork = host.place(iconBox(50).apply {
            setImageResource(R.drawable.station_music_cover)
            scaleType = ImageView.ScaleType.CENTER_CROP
            elevation = px(24).toFloat()
        }, 984, 52, 716, 716)
        val backup = artwork.drawable
        val source = host.place(text("", 31, TvStyle.warm, true).apply { letterSpacing = .055f },
            6, 91, 870, 52)
        val title = host.place(text("", 91, medium = true, lines = 2).fit(91, 51).apply {
            gravity = Gravity.BOTTOM
            letterSpacing = -.025f
        }, 0, 122, 875, 220)
        val artist = host.place(text("", 40, TvStyle.secondary).fit(40, 30), 5, 359, 850, 71)
        val timeline = host.place(Playhead(tv), 0, 477, 864, 30)
        val elapsed = host.place(text("", 29, TvStyle.secondary), 5, 513, 310, 50)
        val length = host.place(text("", 29, TvStyle.secondary).apply {
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
        }, 543, 513, 312, 50)
        val still = host.place(text("Выберите музыку или включите свою волну", 32, TvStyle.secondary), 5, 475, 875, 64)
        renderTrack = { frame ->
            val sourceName = frame.service.takeIf { frame.loaded && it.isNotBlank() }
            source.text = listOf(if (!frame.loaded) "ДЛЯ ВАС" else if (frame.running) "СЕЙЧАС ИГРАЕТ" else "НА ПАУЗЕ",
                sourceName?.uppercase(Locale("ru"))).filterNotNull().joinToString("   /   ")
            val trackName = frame.title.ifBlank { "Моя волна" }
            if (title.text.toString() != trackName) {
                title.text = trackName
                title.arrive()
            }
            artist.text = if (frame.loaded) listOf(frame.artist, frame.album).filter { it.isNotBlank() }.distinct().joinToString("  ·  ")
                else "Персональная подборка"
            val durationKnown = frame.loaded && frame.duration > 0
            for (view in listOf(timeline, elapsed, length))
                view.visibility = if (durationKnown) View.VISIBLE else View.INVISIBLE
            still.visibility = if (!frame.loaded) View.VISIBLE else View.INVISIBLE
            val url = frame.cover.takeIf { frame.loaded && it.startsWith("https://") }.orEmpty().replace("%%", "600x600")
            if (url != lastImage) {
                lastImage = url
                artwork.tag = url
                artwork.setImageDrawable(backup)
                if (url.isNotBlank()) tv.images.bind(artwork, url, cover = true)
                artwork.arrive(16)
            }
        }
        updateTime = { frame ->
            if (frame.duration > 0 && frame.loaded) {
                val pos = frame.at(SystemClock.elapsedRealtime())
                timeline.played = pos.toFloat() / frame.duration
                elapsed.text = Playback.clock(pos)
                length.text = Playback.clock(frame.duration)
            }
        }
    }

    private fun tuner() = with(tv) {
        val genre = host.place(text("", 33, TvStyle.warm, true), 12, 118, 804, 50)
        val station = host.place(text("", 85, medium = true, lines = 2).fit(85, 52).apply {
            letterSpacing = -.025f
            gravity = Gravity.BOTTOM
        }, 6, 157, 808, 210)
        val info = host.place(text("", 34, TvStyle.secondary), 12, 385, 794, 63)
        val scale = host.place(TuningScale(tv), 0, 495, 808, 215)
        showChoice = { item, index ->
            genre.text = item.meta.uppercase(Locale("ru"))
            station.text = item.label
            station.arrive()
            info.text = item.detail
            scale.tuneTo(index)
            scale.arrive(5)
        }
    }

    private fun hardware() = with(tv) {
        val remote = kind == Stage.REMOTE
        val base = if (remote) 10 else 895
        val device = if (remote) R.drawable.sprite_remote_hero else R.drawable.sprite_station_hero
        host.place(ImageView(tv).apply {
            setImageResource(device)
            scaleType = ImageView.ScaleType.FIT_CENTER
            rotation = if (remote) 11f else 0f
        }, base + 118, 14, 559, 518)
        val caption = host.place(text("", 48, medium = true).centered().fit(48, 37), base, 559, 804, 79)
        val summary = host.place(text("", 35, TvStyle.secondary, lines = 3).centered().apply {
            gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
            setLineSpacing(tv.px(4).toFloat(), 1f)
        }, base + 20, 650, 764, 158)
        showChoice = { item, _ ->
            caption.text = item.label
            summary.text = item.feature.description.ifEmpty { item.detail }
            summary.arrive()
        }
    }

    /** Place a real focusable Android view, then bind just the visual response. */
    fun placeButton(tile: FrameLayout, item: Item, index: Int): (Boolean) -> Unit = when (kind) {
        Stage.SHOP -> appTile(tile, item, index)
        Stage.HOUSE -> house.tile(tile, item, index)
        Stage.MUSIC -> transport(tile, item, index)
        Stage.STATION, Stage.REMOTE, Stage.RADIO, Stage.LIST -> settingsRow(tile, item, index)
    }

    private fun appTile(tile: FrameLayout, item: Item, index: Int): (Boolean) -> Unit = with(tv) {
        val x = index * 286
        host.place(tile, x, 550, 274, 266)
        val frame = tile.place(View(tv), 42, 0, 190, 190)
        val picture = tile.place(iconBox(37), 53, 11, 168, 168)
        item.icon?.invoke(picture)
        val caption = tile.place(text(item.label, 32, TvStyle.secondary, true).centered().fit(32, 25), 0, 201, 274, 53)
        val focus: (Boolean) -> Unit = { active ->
            frame.background = if (active) surface(Color.TRANSPARENT, 46).apply {
                setStroke(px(5), Color.WHITE)
            } else null
            caption.setTextColor(if (active) Color.WHITE else TvStyle.secondary)
            val factor = if (active) 1.075f else 1f
            tile.animate().cancel()
            tile.animate().translationY(if (active) -px(5).toFloat() else 0f)
                .scaleX(factor).scaleY(factor).setDuration(if (active) 175 else 135).start()
        }
        focus
    }

    private fun transport(tile: FrameLayout, item: Item, index: Int): (Boolean) -> Unit = with(tv) {
        val primary = index < 3
        val middle = index == 1
        val w = if (middle) 118 else if (primary) 103 else 276
        val h = if (primary) w else 87
        val x = if (primary) listOf(172, 371, 584)[index] else (index - 3) * 292
        val y = if (primary) 626 - h / 2 else 728
        host.place(tile, x, y, w, h)
        val size = if (primary) 57 else 42
        val image = tile.place(glyph(symbol(tv.section, item)), if (primary) (w - size) / 2 else 24,
            (h - size) / 2, size, size)
        if (middle) transport = image
        val title = if (primary) null else tile.place(text(item.label, 31, medium = true)
            .centered().fit(31, 25), 72, 0, w - 86, h)
        val focus: (Boolean) -> Unit = { active ->
            val fill = when {
                active -> Color.WHITE
                middle -> 0x4DFFFFFF
                primary -> Color.TRANSPARENT
                else -> 0x18FFFFFF
            }
            tile.background = surface(fill, h / 2)
            image.setColorFilter(if (active) TvStyle.background else if (index == 4) TvStyle.warm else Color.WHITE)
            title?.setTextColor(if (active) TvStyle.background else TvStyle.white)
            val factor = if (active) 1.05f else 1f
            tile.animate().cancel()
            tile.animate().scaleX(factor).scaleY(factor).setDuration(155).start()
        }
        focus(false)
        focus
    }

    private fun settingsRow(tile: FrameLayout, item: Item, index: Int): (Boolean) -> Unit = with(tv) {
        val list = kind == Stage.LIST
        val radio = kind == Stage.RADIO
        val x = when (kind) {
            Stage.STATION -> 5
            Stage.LIST -> (index % 2) * 872
            else -> 898
        }
        val y = if (list) 70 + index / 2 * 219 else 35 + index * 127
        val width = if (list) 815 else 808
        val h = if (list) 192 else 114
        host.place(tile, x, y, width, h)
        val iconRes = if (radio && item.feature.favorite) R.drawable.ic_heart_filled else symbol(tv.section, item)
        val glyph = tile.place(glyph(iconRes), 31, (h - 54) / 2, 54, 54)
        val title = tile.place(text(item.label, 39, medium = true).fit(39, 31), 114, if (list) 24 else 0, width - 179, if (list) 75 else h)
        val detail = if (list) tile.place(text(item.detail.ifBlank { item.meta }, 30, TvStyle.secondary), 114, 100, width - 169, 57) else null
        val arrow = tile.place(glyph(if (radio) R.drawable.ic_play else R.drawable.ic_sp_arrow_right), width - 62, (h - 36) / 2, 36, 36)
        val focus: (Boolean) -> Unit = { active ->
            tile.background = surface(if (active) Color.WHITE else if (list) 0x27FFFFFF else Color.TRANSPARENT, 27)
            title.setTextColor(if (active) TvStyle.background else TvStyle.white)
            detail?.setTextColor(if (active) 0xFF435161.toInt() else TvStyle.secondary)
            glyph.setColorFilter(if (active) 0xFF285076.toInt() else if (item.feature.favorite) TvStyle.warm else TvStyle.ice)
            arrow.setColorFilter(if (active) TvStyle.background else 0x70FFFFFF)
            arrow.alpha = if (!active && radio) 0f else 1f
            val factor = if (active) 1f else .975f
            tile.animate().cancel()
            tile.animate().scaleX(factor).scaleY(factor).setDuration(145).start()
        }
        focus(false)
        focus
    }
}
