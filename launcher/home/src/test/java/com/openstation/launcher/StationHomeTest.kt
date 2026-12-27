package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class StationHomeTest {
    @Test fun reorderAndRestoreAcrossPages() {
        val shelf = Shelf()
        shelf.replace(listOf("a", "b", "c", "d", "e", "b", "f"), "c")
        assertEquals(2, shelf.pages)
        assertTrue(shelf.shift(1, reorder = true))
        assertEquals("c", shelf.current)
        assertEquals(1, shelf.page)
        assertEquals(listOf("a", "b", "d", "c", "e", "f"), shelf.packages)
        assertEquals(listOf("c", "e", "f"), shelf.visible)
        assertEquals(0, shelf.slot)
        assertTrue(shelf.shift(2))
        assertFalse(shelf.shift(1))
        shelf.focus("d")
        shelf.replace(listOf("d", "e", "c"))
        assertEquals(0, shelf.index)
        assertFalse(shelf.shift(-1))
        shelf.replace(emptyList())
        assertNull(shelf.current)
        assertFalse(shelf.shift(1, reorder = true))
    }

    @Test fun allFiveFitAndKeepFocusWhenAnAppIsHidden() {
        val shelf = Shelf()
        val ids = listOf("video", "cinema", "music", "radio", "market")
        shelf.replace(ids, "market")
        assertEquals(1, shelf.pages)
        assertEquals(4, shelf.slot)
        assertEquals(ids, shelf.visible)
        val geometry = ShelfGeometry(shelf.visible.size)
        assertEquals(1720, geometry.x(4) + geometry.width)
        shelf.replace(ids.drop(1))
        assertEquals("market", shelf.current)
        assertEquals(3, shelf.slot)
        for (size in 1..4) {
            val small = ShelfGeometry(size)
            assertEquals(400, small.width)
            assertEquals(224, small.height)
            assertEquals(440 * (size - 1), small.x(size - 1))
        }
    }

    @Test fun balancedPagesPreserveEveryTileAndNoSingletonTail() {
        for (n in 1..500) {
            val layout = ShelfLayout(n)
            val counts = (0 until layout.pages).map { layout.count(it) }
            assertEquals(n, counts.sum())
            assertTrue(counts.maxOrNull()!! - counts.minOrNull()!! <= 1)
            assertTrue(counts.all { it in 1..5 && (n == 1 || it > 1) })
            for (index in 0 until n) {
                val page = layout.pageOf(index)
                assertTrue(index - layout.start(page) in 0 until layout.count(page))
            }
        }
        assertEquals(0, ShelfLayout(0).pages)
    }

    @Test fun widgetDismissalSurvivesPoll() {
        val response = JSONObject("""{"active":true,"id":8822446699,"title":"Погода","kind":"metric","items":[{"value":"−3 °C"}]}""")
        val item = HomeWidget.read(response, -1)!!
        assertEquals("−3 °C", item.items.single().value)
        assertNull(HomeWidget.read(response, item.id))
        response.put("id", item.id + 1)
        assertNotNull(HomeWidget.read(response, item.id))
        assertNull(HomeWidget.read(response.put("active", false), -1))
    }

    @Test fun widgetLimitsAndTextOnly() {
        val response = JSONObject("""{"active":true,"id":1,"title":"<b>Сводка</b>","kind":"bars","items":[
           {"label":"Строка","percent":-5},{"label":"Больше","percent":120},
           {"label":"Строка 3"},{"label":"4"},{"label":"5"},{"label":"6"}]}""")
        val card = HomeWidget.read(response, -1)!!
        assertEquals("<b>Сводка</b>", card.title)
        assertEquals(5, card.items.size)
        assertEquals(0, card.items[0].percent)
        assertEquals(100, card.items[1].percent)
        assertNull(card.items[2].percent)
        assertNull(HomeWidget.read(response.put("title", " "), -1))
        assertNull(HomeWidget.read(JSONObject("""{"active":true,"title":"Нет id"}"""), -1))
    }

    @Test fun offlineWeatherDoesNotInventTemperature() {
        assertNull(Weather.read(JSONObject("""{"ok":false}""")))
        assertNull(Weather.read(JSONObject("""{"tempC":"нет данных"}""")))
        assertEquals(-3, Weather.read(JSONObject("""{"city":"Москва","current":{"tempNum":-3}}"""))?.temperature)
        assertEquals(0, Weather.read(JSONObject("""{"tempC":"0"}"""))?.temperature)
    }
    @Test fun diagnosticsHaveOneLineAndBoundedLabels() {
        assertEquals("Мои приложения", actionLabel("  Мои\n\tприложения\u2028"))
        assertEquals("Музыка", actionLabel("STATION_HOME_JSON:Музыка"))
        assertTrue(actionLabel("字".repeat(90)).toByteArray().size <= 150)
        assertFalse(actionLabel("x".repeat(45) + "📺").last().isHighSurrogate())
    }
    @Test fun installationUsesExactCatalogIdentity() {
        val hash = "2b".repeat(32)
        val record = JSONObject().put("id", "org.example.tv").put("state", "update")
            .put("name", "TV").put("code", 3000000000L).put("current", 42).put("sha", hash)
        val app = Product.read(record)
        assertTrue(app.present && app.installable)
        val request = app.request()
        assertEquals("install", request.getString("action"))
        assertEquals("org.example.tv", request.getString("id"))
        assertEquals(3000000000L, request.getLong("code"))
        assertEquals(hash, request.getString("sha"))
        assertFalse(Product.read(record.put("state", "current")).installable)
        assertFalse(Product.read(record.put("state", "blocked")).installable)
        assertFalse(Product.read(record.put("state", "install").put("sha", "")).installable)
    }

    @Test fun failedRequestsDoNotMasqueradeAsEmptyCatalogues() {
        assertTrue(JSONObject().put("items", org.json.JSONArray()).success())
        assertFalse(JSONObject().put("ok", false).success())
        assertFalse(JSONObject().put("httpError", true).success())
        assertFalse(JSONObject().put("error", "ошибка").success())
        assertFalse((null as JSONObject?).success())
    }
    @Test fun playerTimelineUsesRealStateAndStopsAtTheEnd() {
        val track = JSONObject().put("title", "Запись").put("positionMs", 93500)
            .put("durationMs", 97000).put("playing", true)
        val frame = Playback.parse(track, 500L)
        assertTrue(frame.loaded && frame.running)
        assertEquals(94500L, frame.at(1500L))
        assertEquals(97000L, frame.at(8500L))
        assertEquals("1:37", Playback.clock(frame.duration))
        val pause = Playback.parse(track.put("paused", true), 500L)
        assertFalse(pause.running)
        assertEquals(93500L, pause.at(6500L))
        assertFalse(Playback.parse(JSONObject(), 0L).loaded)
    }

    @Test fun albumFallbackIgnoresUnencryptedArtwork() {
        assertNull(AlbumCover.load("http://example.invalid/art.jpg"))
    }
}
