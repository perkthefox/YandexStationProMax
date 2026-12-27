package com.perkthefox.station.overlay

/** Only format information actually supplied by a tool or present in the
 * spoken answer. A temperature in a forecast never becomes "now" by guessing. */
internal data class ReplyFact(
    val kind: Kind, val value: String = "", val label: String = "", val minute: Int = 0, val percent: Int = 0
) {
    enum class Kind { WEATHER, CLOCK, TIMER, PERCENT, VOICE }

    companion object {
        private val weather = Regex("""^Сейчас\s+([+\-−]?\d{1,2}°)(?:\s*·\s*(.{1,24}))?$""")
        private val clock = Regex("""(?<![\d:])([01]?\d|2[0-3]):([0-5]\d)(?![\d:])""")
        private val percent = Regex("""(?<![\d.,−-])(100|\d{1,2})\s*%(?!\d)""")
        private val timer = Regex("""\d{1,3}\s*(?:секунд|минут|час)|таймер|будильник""", RegexOption.IGNORE_CASE)
        val emphasis = Regex("""(?<![\p{L}\d])(?:[+\-−]?\d{1,3}(?:[.,:]\d+)?(?:\s?(?:°[СC]?|%|км/ч|м/с|км|минут[ыау]?|час(?:а|ов)?|секунд[ыау]?))?|сегодня|завтра|утром|вечером|днём)(?![\p{L}\d])""", RegexOption.IGNORE_CASE)

        fun read(title: String, text: String): ReplyFact {
            weather.matchEntire(title)?.let {
                val temp = it.groupValues[1].replace('-', '−')
                val short = when (val label = it.groupValues[2]) {
                    "" -> "Сейчас"
                    "Переменная облачность" -> "Облачно"
                    else -> label
                }
                return ReplyFact(Kind.WEATHER, temp, short)
            }
            val first = text.take(220)
            clock.find(first)?.let {
                val minute = it.groupValues[1].toInt() * 60 + it.groupValues[2].toInt()
                return ReplyFact(Kind.CLOCK, minute=minute)
            }
            percent.find(first)?.let { return ReplyFact(Kind.PERCENT, percent=it.groupValues[1].toInt()) }
            if (timer.containsMatchIn(first)) return ReplyFact(Kind.TIMER)
            return ReplyFact(Kind.VOICE)
        }
    }
}
