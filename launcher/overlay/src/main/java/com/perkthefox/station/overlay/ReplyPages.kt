package com.perkthefox.station.overlay

/** Never carry a response across turns, interrupts, loss of display or disabled captions. */
internal class ReplyState {
    private var sequence = -1L
    private var lastText = 0L
    var turn: Long? = null
        private set
    var body = ""
        private set
    var title = ""
        private set
    var expanded = false
        private set

    fun clear() {
        body = ""
        title = ""
        expanded = false
        turn = null
        // Preserve the ordering barrier even on HDMI loss.
    }

    fun accept(event: Event.Voice, now: Long): Boolean {
        if (event.seq != null) {
            if (event.seq <= sequence) return false
            sequence = event.seq
        } else if (sequence >= 0L) return false
        if (event.phase != Phase.SPEAKING || event.turn != turn) clear()
        if (event.phase == Phase.SPEAKING) {
            turn = event.turn
            if (event.caption == null && now - lastText > 2500L) {
                body = ""
                title = ""
            }
            if (event.caption != null) {
                lastText = now
                body = event.caption
                title = if (body.isEmpty()) "" else event.title.orEmpty()
            }
            if (event.title != null && body.isNotEmpty()) title = event.title
            if (event.expanded != null) expanded = event.expanded
        }
        return true
    }
}

/**
 * The daemon sends overlapping text snapshots and may trim a long prefix.
 * Keep just the unread tail. A model correction replaces the current page.
 * The clock advances only during display, never on a repeated level packet.
 */
internal class ReplyPages {
    private var previous = ""
    private var unread = ""
    private var next = 0
    private var rows = 0
    private var fitting: ((String) -> Int)? = null
    var lines = emptyList<String>()
        private set
    var started = 0L
        private set
    var due = Long.MAX_VALUE
        private set
    val hasNext get() = next < unread.length

    fun clear() {
        previous = ""
        unread = ""
        lines = emptyList()
        fitting = null
        next = 0
        started = 0L
        due = Long.MAX_VALUE
    }

    fun offer(text: String, rowCount: Int, now: Long, fit: (String) -> Int): Boolean {
        if (text.isEmpty()) { clear(); return false }
        if (text == previous && rowCount == rows) return false
        val appended = when {
            previous.isEmpty() -> null
            text.startsWith(previous) -> text.substring(previous.length)
            else -> overlap(previous, text)?.let { text.substring(it) }
        }
        val restart = appended == null || rows != rowCount
        unread = if (appended == null || unread.length + appended.length > 13000) text else unread + appended
        previous = text
        rows = rowCount
        fitting = fit
        layout(now, restart)
        return true
    }

    // Longest prefix of the new snapshot that is a suffix of the previous one.
    // Linear even for a repeated phrase, bounded by the UDP payload.
    private fun overlap(old: String, new: String): Int? {
        if (minOf(old.length, new.length) < 24) return null
        val prefix = IntArray(new.length)
        for (i in 1 until new.length) {
            var j = prefix[i - 1]
            while (j > 0 && new[i] != new[j]) j = prefix[j - 1]
            if (new[i] == new[j]) j++
            prefix[i] = j
        }
        var matched = 0
        for (c in old) {
            while (matched > 0 && (matched == new.length || c != new[matched])) matched = prefix[matched-1]
            if (c == new[matched]) matched++
        }
        return matched.takeIf { it >= 24 && it < new.length }
    }

    private fun layout(now: Long, restart: Boolean) {
        val fit = fitting ?: return
        val result = ArrayList<String>(rows)
        var at = 0
        while (at < unread.length && result.size < rows) {
            val chunk = unread.substring(at, minOf(at + 320, unread.length))
            var end = at + fit(chunk).coerceIn(1, chunk.length)
            if (end < unread.length) {
                if (unread[end].isLowSurrogate()) end = if (end == at + 1) end + 1 else end - 1
                val breakAt = unread.lastIndexOf(' ', end)
                if (breakAt > at) {
                    end = breakAt
                    val lastSpace = unread.lastIndexOf(' ', end - 1)
                    if (lastSpace > at && end - lastSpace <= 3) end = lastSpace
                    // Prefer a complete sentence over a dangling clause on a short final page.
                    val stop = unread.lastIndexOfAny(charArrayOf('.', '!', '?'), end - 1)
                    if (stop > at + (end - at) / 3 && unread.getOrNull(stop + 1) == ' ') {
                        if (result.size + 1 == rows) {
                            // Start the next page with the whole sentence.
                            end = stop + 1
                        } else if (unread.length - at <= 2 * chunk.length) {
                            val rest = unread.substring(stop + 2)
                            if (fit(rest) >= rest.length) end = stop + 1
                        }
                    }
                }
            }
            result += unread.substring(at, end).trim()
            at = end
            while (at < unread.length && unread[at].isWhitespace()) at++
        }
        lines = result
        next = at
        if (restart) started = now
        // Don't keep pushing a scheduled page into the future as more text arrives.
        if (restart || due == Long.MAX_VALUE) {
            due = if (hasNext) maxOf(now + 280L, started + (at * 43L).coerceIn(2150L, 6300L)) else Long.MAX_VALUE
        } else if (!hasNext) due = Long.MAX_VALUE
    }

    fun advance(now: Long): Boolean {
        if (now < due || !hasNext) return false
        unread = unread.substring(next)
        layout(now, true)
        return true
    }
}
