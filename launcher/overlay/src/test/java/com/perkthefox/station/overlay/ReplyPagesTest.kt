package com.perkthefox.station.overlay

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class ReplyPagesTest {
    private fun voice(seq: Long, turn: Long = 1, body: String? = null, allowed: Boolean = true,
                      phase: String = "speaking", expanded: Boolean = true, title: String? = null): Event.Voice {
        val raw = JSONObject().put("cmd", "voice_level").put("state", phase).put("turn", turn)
            .put("seq", seq).put("captions", allowed).put("expanded", expanded)
        if (body != null) raw.put("liveModel", body)
        if (title != null) raw.put("title", title)
        return OverlayProtocol.decode(raw.toString()) as Event.Voice
    }

    @Test fun onlyExplicitModelTextWithPermission() {
        assertEquals("", voice(1, body = "Фраза", allowed = false).caption)
        assertEquals("", voice(1, body = "Фраза", phase = "thinking").caption)
        assertNull(voice(2).caption)
        assertEquals("Проверка [x] и {y}", voice(2, body = "Проверка [x] и {y}").caption)
        assertEquals("", voice(3, body = "Ответ", title = "Ответ").title)
        assertEquals("", voice(3, body = "Номер 123456").caption)
        assertEquals("", voice(3, body = "https://example.test/").caption)
        assertEquals("", voice(3, body = "Пароль").caption)
        assertEquals("", voice(3, title = "user@example.test", body = "Текст").title)
        assertEquals(3200, voice(3, body = "я".repeat(3200)).caption!!.length)
        assertNull(OverlayProtocol.decode("""{"cmd":"voice_level","state":"speaking","turn":"3"}"""))
        assertNull(OverlayProtocol.decode("""{"cmd":"voice_level","state":"speaking","seq":0.5}"""))
        assertNull(OverlayProtocol.decode("""{"cmd":"voice_level","state":"speaking","liveModel":[1]}"""))
    }

    @Test fun repeatedLevelsNeverRestoreOldText() {
        val state = ReplyState()
        assertTrue(state.accept(voice(5, body = "Текущий ответ", title = "Заголовок"), 0))
        assertTrue(state.accept(voice(6), 300))
        assertEquals("Текущий ответ", state.body)
        assertEquals("Заголовок", state.title)
        assertFalse(state.accept(voice(5, body = "Вчерашний ответ"), 300))
        assertTrue(state.accept(voice(7, phase = "listening"), 370))
        assertEquals("", state.body)
        assertFalse(state.accept(voice(6, body = "Текущий ответ"), 410))
        assertTrue(state.accept(voice(8, turn = 2, body = "Новый"), 470))
        assertTrue(state.accept(voice(9, turn = 3), 480))
        assertEquals("", state.body)
        assertTrue(state.accept(voice(10, turn = 3, body = "Реплика"), 500))
        assertTrue(state.accept(voice(11, turn = 3, allowed = false), 600))
        assertEquals("", state.body)
        state.clear()
        assertFalse(state.accept(voice(9, body = "Запоздалый текст"), 650))
    }

    @Test fun explicitClearAndMissingHeartbeat() {
        val state = ReplyState()
        state.accept(voice(1, body = "Здесь"), 1)
        state.accept(voice(2, body = ""), 50)
        assertTrue(state.body.isEmpty())
        state.accept(voice(3, body = "Там"), 80)
        state.accept(voice(4), 5000)
        assertTrue(state.body.isEmpty())
    }

    @Test fun pagesPreserveWordsAndDoNotRestartOnHeartbeat() {
        val page = ReplyPages()
        val words = "Один два три четыре пять шесть семь восемь девять десять"
        page.offer(words, 2, 0) { minOf(it.length, 13) }
        val due = page.due
        assertTrue(page.hasNext)
        assertFalse(page.offer(words, 2, 800) { 13 })
        assertEquals(0L, page.started)
        assertEquals(due, page.due)
        assertFalse(page.advance(due - 1))
        val seen = page.lines.toMutableList()
        while (page.hasNext) {
            assertTrue(page.advance(page.due))
            seen += page.lines
        }
        assertEquals(words, seen.joinToString(" "))
    }

    @Test fun pageBreakPrefersSentenceAndKeepsItsEnding() {
        val page = ReplyPages()
        page.offer("Сейчас тепло. Завтра может выпасть снег.", 1, 0) { minOf(it.length, 22) }
        assertEquals(listOf("Сейчас тепло."), page.lines)
        assertTrue(page.advance(page.due))
        assertTrue(page.lines.first().startsWith("Завтра"))
    }

    @Test fun overlappingLongTailAndIncomingCorrection() {
        val page = ReplyPages()
        val overlap = "на этом примере можно проверить"
        page.offer("Сначала " + overlap, 2, 0) { it.length }
        page.offer(overlap + " результат", 2, 600) { it.length }
        assertEquals("Сначала " + overlap + " результат", page.lines.single())
        assertEquals(0L, page.started)
        page.offer("Другой ответ", 2, 1200) { it.length }
        assertEquals("Другой ответ", page.lines.single())
        assertEquals(1200L, page.started)
    }

    @Test fun longWordsAreSplitWithoutBreakingSurrogates() {
        val page = ReplyPages()
        val body = "🌓".repeat(42)
        page.offer(body, 3, 10) { 5 }
        val visible = page.lines.toMutableList()
        while (page.hasNext) {
            page.advance(page.due)
            visible += page.lines
        }
        assertEquals(body, visible.joinToString(""))
        assertTrue(visible.none { it.first().isLowSurrogate() || it.last().isHighSurrogate() })
        page.clear()
        assertTrue(page.lines.isEmpty())
        assertFalse(page.hasNext)
    }
}
