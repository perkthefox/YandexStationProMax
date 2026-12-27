package com.openstation.launcher

import android.content.pm.PackageManager
import org.junit.Assert.*
import org.junit.Test

class LiveEntryTest {
    @Test fun onlyTheSignedEnabledAndExportedLoginActivityQualifies() {
        fun accepts(
            result: Int = PackageManager.SIGNATURE_MATCH,
            pkg: String = LiveEntry.PACKAGE,
            activity: String = LiveEntry.ACTIVITY,
            enabled: Boolean = true,
            exported: Boolean = true
        ) = LiveEntry.eligible(result, pkg, activity, enabled, exported)

        assertTrue(accepts())
        for (error in listOf(
            PackageManager.SIGNATURE_UNKNOWN_PACKAGE, PackageManager.SIGNATURE_NO_MATCH,
            PackageManager.SIGNATURE_NEITHER_SIGNED, PackageManager.SIGNATURE_FIRST_NOT_SIGNED,
            PackageManager.SIGNATURE_SECOND_NOT_SIGNED
        )) assertFalse(accepts(error))
        assertFalse(accepts(pkg = "com.other.example"))
        assertFalse(accepts(activity = LiveEntry.ACTIVITY + "Alias"))
        assertFalse(accepts(enabled = false))
        assertFalse(accepts(exported = false))
    }

    @Test fun headerKeepsExistingDestinationsAndOnlyAddsInstalledLive() {
        val visits = mutableListOf<String>()
        val phone: () -> Unit = { visits.add("phone") }
        val android: () -> Unit = { visits.add("android") }
        val live: () -> Unit = { visits.add("live") }
        val normal = LiveEntry.actions(phone, null, android)
        assertEquals(listOf("Управление с телефона", "Настройки Android"), normal.map { it.label })
        val extended = LiveEntry.actions(phone, live, android)
        assertEquals(listOf("Управление с телефона", "GPT Live", "Настройки Android"), extended.map { it.label })
        assertEquals(listOf(false, true, false), extended.map { it.private })
        assertTrue(visits.isEmpty())
        extended.forEach { it.click() }
        assertEquals(listOf("phone", "live", "android"), visits)
        assertEquals(listOf("Управление с телефона", "GPT Live"),
            LiveEntry.actions(phone, live, null).map { it.label })
        assertEquals(1, LiveEntry.actions(phone, null, null).size)
    }
}
