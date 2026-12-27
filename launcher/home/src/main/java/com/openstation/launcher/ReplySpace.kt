package com.openstation.launcher

/** Heartbeats renew a single deadline. They must not restart a transition or touch focus. */
internal class ReplySpace {
    private var until = 0L
    val visible get() = until != 0L

    fun signal(shown: Boolean, uptime: Long): Boolean {
        val changed = shown != visible
        until = if (shown) uptime + TIMEOUT_MS else 0L
        return changed
    }

    fun remaining(uptime: Long) = (until - uptime).coerceAtLeast(0L)

    companion object {
        const val ACTION = "com.perkthefox.station.REPLY_VISIBILITY"
        const val PERMISSION = "com.perkthefox.station.permission.REPLY_VISIBILITY"
        const val TIMEOUT_MS = 7000L
        const val SHELF_LIFT = 148
        const val GLANCE_LIFT = 18
        const val DOT_LIFT = 18
    }
}
