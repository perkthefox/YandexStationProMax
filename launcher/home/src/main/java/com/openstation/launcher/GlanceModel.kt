package com.openstation.launcher

import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Calendar
import java.util.Date
import java.util.Locale
import java.util.TimeZone
import kotlin.math.abs

/** The ordered, enabled set is saved separately from the ephemeral live values. */
internal enum class Glance(val key: String, val title: String, val width: Int, val icon: Int) {
    WEATHER("weather", "Погода", 409, R.drawable.ic_sp_weather_partly),
    ALERT("alert", "Будильник и таймер", 361, R.drawable.ic_sp_alarm),
    PLAYER("player", "Сейчас играет", 451, R.drawable.ic_wave),
    WEEK("week", "Календарь", 433, R.drawable.ic_week)
}

internal data class WidgetLayout(val order: List<Glance>) {
    fun toggle(kind: Glance) = WidgetLayout(if (kind in order) order - kind else order + kind)

    fun replace(kind: Glance, next: Glance) =
        if (kind !in order) this else WidgetLayout(order.map {
            when (it) {
                kind -> next
                next -> kind
                else -> it
            }
        })

    fun encode() = order.joinToString(",") { it.key }

    companion object {
        val supported = Glance.values().toList()
        fun read(raw: String?, legacyWeather: Boolean = true): WidgetLayout {
            val keys = raw?.split(',') ?: return WidgetLayout(supported.filter { legacyWeather || it != Glance.WEATHER })
            return WidgetLayout(keys.mapNotNull { key -> supported.find { it.key == key } }.distinct())
        }
    }
}

internal data class GlanceTrack(val title: String, val artist: String, val paused: Boolean, val radio: Boolean)

/** A relative timer uses elapsed real time, unlike alarms which follow the station's wall clock. */
internal data class GlanceData(val alarmEpoch: Long?, val timerEnd: Long?, val music: GlanceTrack?) {
    fun seconds(elapsed: Long): Int? =
        timerEnd?.let { ((it - elapsed + 999L) / 1000L).toInt().takeIf { n -> n > 0 } }

    fun nextAlarm(wall: Long) = alarmEpoch?.takeIf { it > wall / 1000 }?.times(1000L)

    companion object {
        private fun JSONObject.whole(key: String): Long? {
            val v = opt(key) as? Number ?: return null
            return v.toLong().takeIf { it.toDouble() == v.toDouble() }
        }

        fun read(reply: JSONObject?, elapsed: Long, previous: GlanceData? = null): GlanceData? {
            if (reply?.opt("ok") != true || !reply.success()) return null
            val epoch = reply.whole("alarmEpoch")?.takeIf { it in 1..253402300799L }
            val timer = reply.whole("timerSeconds")?.takeIf { it in 1..86400L }
            val end = timer?.let { elapsed + it * 1000L }?.let { fresh ->
                // Keep the cadence stable if a poll rounds the same timer in the opposite direction.
                previous?.timerEnd?.takeIf { it > elapsed && abs(fresh - it) < 1000 } ?: fresh
            }
            val track = reply.optJSONObject("music")?.let {
                val paused = it.opt("paused") == true
                val name = it.plain("title")
                if (name.isBlank() || (!paused && it.opt("playing") != true)) null else
                    GlanceTrack(name, it.plain("artist"), paused, it.opt("source") in setOf("radio", "Радио"))
            }
            return GlanceData(epoch, end, track)
        }
    }
}

internal data class GlanceContent(
    val kind: Glance,
    val heading: String,
    val caption: String = "",
    val code: String = "",
    val active: Boolean = false,
    val numbers: List<Int> = emptyList(),
    val today: Int = 0
)

internal fun timerText(seconds: Int): String =
    if (seconds >= 3600) String.format(Locale.ROOT, "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60)
    else String.format(Locale.ROOT, "%02d:%02d", seconds / 60, seconds % 60)

/** Use local calendar boundaries, including the night of a daylight-saving transition. */
internal class GlanceDate(private val zone: TimeZone, wall: Long) {
    private val locale = Locale("ru")
    private val day = Calendar.getInstance(zone, locale).apply {
        timeInMillis = wall
        set(Calendar.HOUR_OF_DAY, 0)
        set(Calendar.MINUTE, 0)
        set(Calendar.SECOND, 0)
        set(Calendar.MILLISECOND, 0)
    }
    private fun format(value: Long, pattern: String) =
        SimpleDateFormat(pattern, locale).apply { timeZone = zone }.format(Date(value))

    fun alarm(at: Long): GlanceContent {
        val tomorrow = (day.clone() as Calendar).apply { add(Calendar.DATE, 1) }
        val date = when {
            at < tomorrow.timeInMillis -> "Сегодня"
            at < tomorrow.apply { add(Calendar.DATE, 1) }.timeInMillis -> "Завтра"
            else -> format(at, "d MMMM")
        }
        return GlanceContent(Glance.ALERT, format(at, "HH:mm"), date, "alarm", true)
    }

    fun week(): GlanceContent {
        val position = (day.get(Calendar.DAY_OF_WEEK) + 5) % 7
        val first = (day.clone() as Calendar).apply { add(Calendar.DAY_OF_MONTH, -position) }
        val numbers = List(7) { first.get(Calendar.DAY_OF_MONTH).also { first.add(Calendar.DATE, 1) } }
        return GlanceContent(Glance.WEEK, format(day.timeInMillis, "LLLL yyyy"), numbers = numbers, today = position)
    }
}

internal fun glanceContents(layout: WidgetLayout, weather: Weather?, data: GlanceData?, compact: Boolean,
                            wall: Long, elapsed: Long, zone: TimeZone = TimeZone.getDefault()): List<GlanceContent> {
    val dates by lazy { GlanceDate(zone, wall) }
    return layout.order.mapNotNull { kind ->
        when (kind) {
            Glance.WEATHER -> weather?.let {
                val daylight = Calendar.getInstance(zone).apply { timeInMillis = wall }.get(Calendar.HOUR_OF_DAY) in 7..19
                GlanceContent(kind, (it.temperature.toString() + "°").replace('-', '−'),
                    it.description.ifBlank { it.city }, it.code, daylight)
            } ?: if (compact) null else GlanceContent(kind, "Погода", "Нет данных")
            Glance.ALERT -> {
                val alarm = data?.nextAlarm(wall)
                val timer = data?.seconds(elapsed)
                when {
                    timer != null -> GlanceContent(kind, timerText(timer), "Таймер", "timer", true)
                    alarm != null -> dates.alarm(alarm)
                    compact -> null
                    else -> GlanceContent(kind, "Будильник", if (data == null) "Нет данных" else "Не установлен")
                }
            }
            Glance.PLAYER -> data?.music?.let {
                val mode = if (it.paused) "Пауза" else if (it.radio) "Радио" else "Сейчас играет"
                GlanceContent(kind, it.title, if (it.paused) mode else it.artist.ifBlank { mode },
                    if (it.radio) "radio" else "music", !it.paused)
            } ?: if (compact) null else GlanceContent(kind, "Музыка", "Открыть плеер")
            Glance.WEEK -> dates.week()
        }
    }
}


/** Screen sharing is opt-in. Test the content currently drawn, including paused playback. */
internal fun shareableGlances(content: Collection<GlanceContent>, weather: Weather?): Boolean = content.all {
    when (it.kind) {
        Glance.ALERT, Glance.PLAYER -> it.code.isEmpty() && !it.active
        Glance.WEATHER -> {
            val city = weather?.city.orEmpty()
            (city.isBlank() || !it.caption.contains(city, ignoreCase = true)) &&
                !it.caption.contains('@') && "://" !in it.caption
        }
        Glance.WEEK -> true
    }
}
