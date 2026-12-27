package com.perkthefox.station.overlay

import org.junit.Assert.*
import org.junit.Test

class ReplyFactTest {
    @Test fun onlyShowCurrentConditionsFromTool() {
        val forecast = "Сейчас минус два, завтра -6°."
        val f = ReplyFact.read("Сейчас -2° · Снег", forecast)
        assertEquals(ReplyFact.Kind.WEATHER, f.kind)
        assertEquals("−2°", f.value)
        assertEquals("Снег", f.label)
        assertEquals(ReplyFact.Kind.VOICE, ReplyFact.read("Погода", forecast).kind)
    }
    @Test fun clockAndPercentReflectSpokenValues() {
        assertEquals(98, ReplyFact.read("", "Сейчас 01:38.").minute)
        assertEquals(ReplyFact.Kind.VOICE, ReplyFact.read("", "Это 24:80").kind)
        assertEquals(70, ReplyFact.read("", "Заряд 70 %.").percent)
        assertEquals(ReplyFact.Kind.VOICE, ReplyFact.read("", "На 170%").kind)
        assertEquals(ReplyFact.Kind.TIMER, ReplyFact.read("", "Таймер на десять минут").kind)
    }
    @Test fun valuesCanBeEmphasizedInRunningText() {
        assertEquals(listOf("Сегодня", "−3°", "10:15", "85%"),
            ReplyFact.emphasis.findAll("Сегодня −3°, к 10:15 влажность 85%.").map { it.value }.toList())
    }
}
