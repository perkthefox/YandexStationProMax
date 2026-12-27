package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class LibraryVoiceTest {
    private val voice = LibraryVoice(37)
    private fun button(label: String, tab: Boolean = false, focus: Boolean = false) =
        LibraryButton(label, tab, focus, true, 110, 340, 313, 407)

    private fun JSONObject.labels() = rows("items").map { it.getString("label") }

    @Test fun tilesAndTabsUseVisibleCoordinatesAndStableRevision() {
        val buttons = listOf(button("Категории", true), button("Кино", focus = true),
            button("Радио").copy(enabled = false))
        fun read() = voice.snapshot(LibraryPage.MARKET, false, buttons)
        val snapshot = read()
        assertFalse(snapshot.getBoolean("private"))
        assertFalse(snapshot.getBoolean("imageAllowed"))
        assertEquals("market", snapshot.getString("screen"))
        assertEquals(listOf("Категории", "Кино", "Радио"), snapshot.labels())
        val rows = snapshot.rows("items")
        assertEquals("tab", rows[0].getString("role"))
        assertEquals("app", rows[1].getString("role"))
        assertTrue(rows[1].getBoolean("focused"))
        assertEquals(211, rows[1].getInt("x"))
        assertEquals(373, rows[1].getInt("y"))
        assertEquals("[110,340,313,407]", rows[1].getJSONArray("bounds").toString())
        assertFalse(rows[2].getBoolean("enabled"))
        assertEquals(snapshot.getInt("revision"), read().getInt("revision"))
        voice.changed()
        assertNotEquals(snapshot.getInt("revision"), read().getInt("revision"))
    }

    @Test fun privateItemsAndHomeNamesNeverEnterTheTree() {
        val controls = listOf(button("Обзор", true), button("Номер квартиры", true),
            button("Имя устройства", focus = true), button("Обновить"), button("Комнаты", true))
        val house = voice.snapshot(LibraryPage.HOUSE, false, controls)
        assertEquals(listOf("Обзор", "Комнаты"), house.labels())
        assertFalse(house.toString().contains("квартиры"))
        assertTrue(house.rows("items").none { it.getBoolean("focused") })
        val music = voice.snapshot(LibraryPage.RESULTS, false, listOf(
            button("Поиск", true), button("Название плейлиста").copy(private = true)))
        assertEquals(listOf("Поиск"), music.labels())
    }

    @Test fun onlyExplicitSafeMenuTargetsArePublished() {
        val controls = listOf("Открыть", "Обновить", "Удалить", "Установить", "Купить", "Готово").map { button(it) }
        val app = voice.snapshot(LibraryPage.PRODUCT, true, controls)
        assertEquals(listOf("Открыть", "Готово"), app.labels())
        assertTrue(app.rows("items").all { it.getString("role") == "menu" })
        for (blocked in listOf(
            voice.snapshot(null, true, controls),
            voice.snapshot(LibraryPage.MARKET, true, controls),
            voice.snapshot(LibraryPage.PRODUCT, false, controls),
            voice.snapshot(LibraryPage.PRODUCT, true, listOf(button("Установить"))),
            voice.snapshot(LibraryPage.MARKET, false, emptyList())
        )) {
            assertTrue(blocked.getBoolean("private"))
            assertFalse(blocked.getBoolean("imageAllowed"))
            assertFalse(blocked.has("items"))
            assertFalse(blocked.has("screen"))
        }
    }

    @Test fun invalidControlsAndUntrustedMarkerAreExcluded() {
        val out = voice.snapshot(LibraryPage.RADIO, false, listOf(
            button("Невидимый").copy(right = 110), button("Снаружи").copy(top = -1),
            button("https://example.test/"), button("  "), button("Радио\nSTATION_HOME_JSON:")))
        assertEquals(listOf("Радио"), out.labels())
        assertEquals("button", out.rows("items").single().getString("role"))
    }
}
