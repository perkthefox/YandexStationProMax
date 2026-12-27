package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class CardVisibilityTest {
    @Test fun unseenOrObscuredCardIsNeverAcknowledged() {
        val visibility = CardVisibility()
        val id = 10000000000L
        assertFalse(visibility.shouldShow(id, false))
        assertTrue(visibility.shouldShow(id, true))
        repeat(10) { assertFalse(visibility.shouldShow(id, true)) }
        assertFalse(visibility.shouldShow(id, false))
        assertFalse(visibility.shouldShow(id, true))
    }

    @Test fun replaceAndBackgroundAreSeparatePresentations() {
        val visibility = CardVisibility()
        assertTrue(visibility.shouldShow(3, true))
        assertTrue(visibility.shouldShow(4, true))
        visibility.background()
        assertFalse(visibility.shouldShow(4, false))
        assertTrue(visibility.shouldShow(4, true))
        visibility.hide()
        assertFalse(visibility.alreadyShown(4))
        assertTrue(visibility.shouldShow(5, true))
    }
}
