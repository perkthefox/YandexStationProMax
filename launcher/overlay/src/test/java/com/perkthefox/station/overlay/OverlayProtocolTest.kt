package com.perkthefox.station.overlay

import org.junit.Assert.*
import org.junit.Test

class OverlayProtocolTest {
    private fun packet(raw: String) = OverlayProtocol.decode(raw)

    @Test fun loopbackControl() {
        assertEquals(Event.Ping, packet("{\"cmd\":\"ping\"}\n"))
        assertEquals(Event.Clear, packet("""{"cmd":"clear"}"""))
        assertNull(packet("""{"cmd":"run"}"""))
        assertNull(packet("""{"cmd":"ping","extra":{"cmd":"clear"}}"""))
        assertNull(packet(" ".repeat(4097)))
        assertNull(packet(""))
        assertNull(packet("bad json"))
    }

    @Test fun exactPercentAndMute() {
        assertEquals(Event.Volume(0,true), packet("""{"cmd":"volume","percent":0}"""))
        assertEquals(Event.Volume(3,false), packet("""{"cmd":"volume","percent":3}"""))
        assertEquals(Event.Volume(100,false), packet("""{"cmd":"volume","percent":100}"""))
        assertEquals(Event.Volume(58,true), packet("""{"cmd":"volume","percent":58,"muted":true}"""))
        for (invalid in listOf("-1", "101", "null", "0.5", "\"61\""))
            assertNull(packet("""{"cmd":"volume","percent":$invalid}"""))
    }

    @Test fun onlyLiveModelWhenEnabled() {
        fun caption(fields: String, phase: String = "speaking"): String? {
            val voice = packet("""{"cmd":"assistant_event","state":"$phase",$fields}""")
            return (voice as Event.Voice).caption
        }
        assertEquals("", caption(""""liveModel":"Раз" """))
        assertEquals("", caption(""""captions":true,"liveUser":"Запрос","lastModel":"Ранее","lastError":"error" """))
        assertEquals("", caption(""""captions":true,"liveModel":"Старый ответ" ""","listening"))
        assertEquals("Готово", caption(""""captions":true,"liveModel":" Готово " """))
        for (privateText in listOf("https://test", "user@example.test","код 3456","мой пароль")) {
            assertEquals("", caption(""""captions":true,"liveModel":"$privateText" """))
        }
        assertTrue(caption(""""captions":true,"liveModel":"${"я".repeat(900)}" """)!!.length <= 240)
    }

    @Test fun levelsAndNotices() {
        for (phase in Phase.entries)
            assertEquals(phase, (packet("""{"cmd":"voice_level","state":"${phase.wire}"}""") as Event.Voice).phase)
        assertEquals(Event.Voice(Phase.LISTENING, .4f),
            packet("""{"cmd":"voice_level","state":"listening","micRms":0.4,"ttsRms":0.9}"""))
        assertEquals(Event.Voice(Phase.SPEAKING, 1f),
            packet("""{"cmd":"voice_level","state":"speaking","ttsRms":2}"""))
        assertNull(packet("""{"cmd":"voice_level","state":"unknown"}"""))
        for (kind in Announcement.entries)
            assertEquals(Event.Notice(kind), packet("""{"cmd":"notice","kind":"${kind.wire}","text":"ignored"}"""))
        assertNull(packet("""{"cmd":"notice","kind":"unknown"}"""))
    }
}
