package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import java.time.ZonedDateTime
import java.util.TimeZone

class GlanceTest {
    private val now = ZonedDateTime.parse("2026-03-29T00:05:00+01:00[Europe/Berlin]")
    private val wall = now.toInstant().toEpochMilli()
    private val berlin = TimeZone.getTimeZone("Europe/Berlin")

    @Test fun oldPreferencesAndEmptyOrderSurviveRecreation() {
        assertFalse(Glance.WEATHER in WidgetLayout.read(null, false).order)
        assertTrue(WidgetLayout.read("").order.isEmpty())
        val old = WidgetLayout.read("player,week,invalid,week,alert")
        assertEquals(listOf(Glance.PLAYER, Glance.WEEK, Glance.ALERT), old.order)
        val moved = old.replace(Glance.PLAYER, Glance.ALERT)
        assertEquals(listOf(Glance.ALERT, Glance.WEEK, Glance.PLAYER), moved.order)
        val replaced = moved.replace(Glance.WEEK, Glance.WEATHER)
        assertEquals(listOf(Glance.ALERT, Glance.WEATHER, Glance.PLAYER), replaced.order)
        assertEquals(replaced, WidgetLayout.read(replaced.encode()))
        assertEquals(moved, moved.replace(Glance.WEATHER, Glance.WEEK))
        val hidden = moved.order.fold(moved) { config, kind -> config.toggle(kind) }
        assertEquals(hidden, WidgetLayout.read(hidden.encode()))
        assertEquals(listOf(Glance.PLAYER), hidden.toggle(Glance.PLAYER).order)
    }

    @Test fun allCardsFitWithoutClipping() {
        assertEquals(1720, WidgetLayout.supported.sumOf { it.width } + 22 * (WidgetLayout.supported.size - 1))
        assertEquals(4, WidgetLayout.supported.map { it.key }.distinct().size)
    }

    @Test fun missingOrBrokenReplyCannotInventActivity() {
        for (bad in listOf(null, "{}", """{"ok":false}""", """{"ok":true,"httpError":true}""")) {
            assertNull(GlanceData.read(bad?.let { JSONObject(it) }, 1000))
        }
        val invalid = JSONObject("""{"ok":true,"timerSeconds":-2,"alarmEpoch":"12345","music":{"title":"тест"}}""")
        val glance = GlanceData.read(invalid, 1500)
        assertEquals(GlanceData(null, null, null), glance)
        val quiet = glanceContents(WidgetLayout.read(null), null, glance, true, wall, 4000, berlin)
        assertEquals(listOf(Glance.WEEK), quiet.map { it.kind })
        assertEquals(4, glanceContents(WidgetLayout.read(null), null, null, false, wall, 4000, berlin).size)
        assertNull(GlanceData.read(invalid.put("timerSeconds", 0.1), 0)?.timerEnd)
        assertNull(GlanceData.read(invalid.put("timerSeconds", 86401), 0)?.timerEnd)
    }

    @Test fun countdownExpiresLocallyAndRevealsNextAlarm() {
        val raw = JSONObject().put("ok", true).put("alarmEpoch", now.plusDays(1).toEpochSecond()).put("timerSeconds", 32)
        val data = GlanceData.read(raw, 1000)!!
        assertEquals(32, data.seconds(1000))
        assertEquals(31, data.seconds(2001))
        assertNull(data.seconds(33000))
        assertEquals(data.timerEnd, GlanceData.read(raw.put("timerSeconds", 31), 2020, data)?.timerEnd)
        val options = WidgetLayout.read("alert")
        assertEquals("00:32", glanceContents(options, null, data, true, wall, 1000, berlin).single().heading)
        val alarm = glanceContents(options, null, data, true, wall, 33000, berlin).single()
        assertEquals("Завтра", alarm.caption)
        assertEquals("00:05", alarm.heading)
        assertTrue(glanceContents(options, null, data, true, wall + 86400000L, 33000, berlin).isEmpty())
        assertEquals("1:00:01", timerText(3601))
        assertEquals("24:00:00", timerText(86400))
    }

    @Test fun calendarUsesRussianMondayAndLocalBoundaries() {
        val week = GlanceDate(berlin, wall).week()
        assertEquals(6, week.today)
        assertEquals((23..29).toList(), week.numbers)
        val january = ZonedDateTime.parse("2027-01-01T12:15:00+01:00[Europe/Berlin]").toInstant().toEpochMilli()
        val newYear = GlanceDate(berlin, january).week()
        assertEquals(4, newYear.today)
        assertEquals(listOf(28, 29, 30, 31, 1, 2, 3), newYear.numbers)
    }

    @Test fun screenshotsExcludePersonalValuesEvenWhenPaused() {
        val ordinary = Weather(-3, "Город", "Облачно", "cloudy")
        fun allowed(data: GlanceData?, weather: Weather = ordinary, compact: Boolean = true) =
            shareableGlances(glanceContents(WidgetLayout.read(null), weather, data, compact, wall, 0, berlin), weather)
        assertTrue(allowed(null))
        assertTrue(allowed(null, compact = false))
        assertFalse(allowed(null, ordinary.copy(description = "")))
        assertFalse(allowed(null, ordinary.copy(description = "http://example.test")))
        assertFalse(allowed(GlanceData(wall / 1000 + 300, null, null)))
        assertFalse(allowed(GlanceData(null, 3000, null)))
        for (paused in listOf(false, true)) {
            assertFalse(allowed(GlanceData(null, null, GlanceTrack("Название", "Автор", paused, false))))
        }
    }

    @Test fun onlyExplicitlyActivePlaybackAppears() {
        val raw = JSONObject("""{"ok":true,"music":{"title":"Январь","artist":"Лес","source":"radio","playing":true}}""")
        val order = WidgetLayout.read("player,weather")
        fun render() = glanceContents(order, Weather(-3, "Город", "Снег", "snow"), GlanceData.read(raw, 0), true, wall, 0, berlin)
        assertEquals("Лес", render().first().caption)
        assertEquals("radio", render().first().code)
        raw.getJSONObject("music").put("source", "Радио")
        assertEquals("radio", render().first().code)
        raw.getJSONObject("music").put("playing", false)
        assertEquals("−3°", render().single().heading)
        raw.getJSONObject("music").put("paused", true)
        assertEquals("Пауза", render().first().caption)
    }
}
