package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class ReplySpaceTest {
    @Test fun noAnimationOnRenewalAndTimeoutCoversAMissedHeartbeat() {
        val state = ReplySpace()
        assertFalse(state.signal(false, 0))
        assertTrue(state.signal(true, 10))
        assertFalse(state.signal(true, 3010))
        assertEquals(3000L, state.remaining(7010))
        assertFalse(state.signal(true, 9010))
        assertEquals(1L, state.remaining(16009))
        assertEquals(0L, state.remaining(16010))
        assertTrue(state.signal(false, 16010))
        assertFalse(state.visible)
    }

    @Test fun dismissalClearsDeadlineAndImmediateNewTurnHasItsOwnTimeout() {
        val state = ReplySpace()
        assertTrue(state.signal(true, 100))
        assertTrue(state.signal(false, 120))
        assertEquals(0L, state.remaining(121))
        assertTrue(state.signal(true, 140))
        assertEquals(40L, state.remaining(7100))
    }

    @Test fun buttonsAndWidgetsClearTheReplyAreaAtBothDensities() {
        for (factor in listOf(1, 2)) {
            val reply = 864 * factor
            val start = (704 - ReplySpace.SHELF_LIFT) * factor
            val widgetBottom = (377 - ReplySpace.GLANCE_LIFT + 154) * factor
            for (count in 1..5) {
                val layout = ShelfGeometry(count)
                assertTrue(widgetBottom < start + (layout.top - 16) * factor)
                assertTrue(start + (layout.labelTop + 56 + 5) * factor < reply)
            }
            assertTrue(start + (310 + 10 - ReplySpace.DOT_LIFT) * factor < reply)
        }
    }
}
