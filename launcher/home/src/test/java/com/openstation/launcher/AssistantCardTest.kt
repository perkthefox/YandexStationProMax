package com.openstation.launcher

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class AssistantCardTest {
    private fun sample(kind: String, n: Int): JSONObject {
        val rows = JSONArray()
        repeat(n) { i ->
            rows.put(JSONObject().put("label", "День $i").put("value", (i - 4).toString() + "°").put("number", i - 4)
                .put("detail", "Днём и ночью").put("icon", "partly_cloudy"))
        }
        return JSONObject().put("active", true).put("id", 10000000001L)
            .put("title", "Температура").put("kind", kind).put("items", rows)
    }

    @Test fun newCardShapes() {
        for ((kind, range) in mapOf("forecast" to 1..5, "comparison" to 2..3, "trend" to 2..12, "metric" to 1..1)) {
            for (n in 0..13) {
                val card = HomeWidget.read(sample(kind, n), -1)
                if (n in range) {
                    assertEquals(n, card!!.items.size)
                    assertEquals(kind, card.kind)
                } else assertNull("$kind $n", card)
            }
        }
        val payload = sample("comparison", 2)
        assertNull(HomeWidget.read(payload, 10000000001L))
        assertNull(HomeWidget.read(payload.put("active", false), -1))
        assertEquals("list", HomeWidget.read(sample("unknown", 2), -1)!!.kind)
    }

    @Test fun noSilentGapsOrInventedValues() {
        val data = sample("trend", 12)
        val middle = data.getJSONArray("items").getJSONObject(6)
        assertEquals(-4.0, HomeWidget.read(data, -1)!!.items[0].number!!, 0.0)
        middle.remove("number")
        assertNull(HomeWidget.read(data, -1))
        for (invalid in listOf(JSONObject.NULL, "-7", "NaN", "Infinity", false)) {
            middle.put("number", invalid)
            assertNull(HomeWidget.read(data, -1))
        }
        middle.put("number", 0.25)
        assertEquals(0.25, HomeWidget.read(data, -1)!!.items[6].number!!, 0.0)
        middle.put("label", "  ")
        assertNull(HomeWidget.read(data, -1))
    }

    @Test fun weatherAllowsOnlyPackagedIcons() {
        val data = sample("forecast", 1)
        val item = data.getJSONArray("items").getJSONObject(0)
        for (name in listOf("sunny", "cloudy", "partly_cloudy", "rain", "snow", "storm", "fog")) {
            item.put("icon", name)
            assertEquals(name, HomeWidget.read(data, -1)!!.items[0].icon)
        }
        item.put("icon", "https://example.invalid/icon")
        assertNull(HomeWidget.read(data, -1)!!.items[0].icon)
        item.remove("icon")
        assertNull(HomeWidget.read(data, -1)!!.items[0].icon)
    }

    @Test fun fullCodePointsAndControlCharacters() {
        val symbol = "🎵"
        val data = sample("list", 1).put("title", symbol.repeat(48)).put("subtitle", "я".repeat(90))
        val row = data.getJSONArray("items").getJSONObject(0)
        row.put("label", symbol.repeat(39)).put("value", symbol.repeat(24))
            .put("detail", "Первая\nвторая\u202eстрока")
        val card = HomeWidget.read(data, -1)!!
        assertEquals(symbol.repeat(48), card.title)
        assertEquals("я".repeat(71) + "…", card.subtitle)
        assertEquals(symbol.repeat(37) + "…", card.items[0].label)
        assertEquals(symbol.repeat(24), card.items[0].value)
        assertEquals("Первая вторая строка", card.items[0].detail)
    }

    @Test fun graphIsLinearWithSignedAndFlatData() {
        val scale = TrendScale(listOf(-3.0, -1.0, 0.0, 1.0))
        assertEquals(listOf(1f, 0.5f, 0.25f, 0f), scale.positions)
        assertEquals(.25f, scale.zero!!, .00001f)
        assertEquals(0, scale.lowIndex)
        assertEquals(3, scale.highIndex)
        assertNull(TrendScale(listOf(-1.5, -2.0)).zero)
        assertNull(TrendScale(listOf(21.3, 21.4)).zero)
        val steady = TrendScale(listOf(3.0, 3.0, 3.0))
        assertTrue(steady.flat)
        assertEquals(listOf(.5f, .5f, .5f), steady.positions)
        val zero = TrendScale(listOf(0.0, 0.0))
        assertEquals(.5f, zero.zero!!, 0f)
        val extreme = TrendScale(listOf(-Double.MAX_VALUE, 0.0, Double.MAX_VALUE))
        assertEquals(listOf(1f, .5f, 0f), extreme.positions)
    }
}
