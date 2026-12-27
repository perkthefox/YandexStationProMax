package com.perkthefox.station.live

import com.perkthefox.station.live.VoiceTrial.Phase
import org.junit.Assert.*
import org.junit.Test

class LiveTextTest {
    @Test fun signingInAndSelectingAModeNeverPromiseAConnection() {
        val ordinary = LiveText.selection(false)
        val live = LiveText.selection(true)
        assertEquals(R.string.realtime_title, ordinary.title)
        assertEquals(R.string.live_title, live.title)
        for (text in listOf(ordinary, live)) {
            assertEquals(R.string.signed_in, text.header)
            assertEquals(R.string.requirements, text.hint)
            assertNotEquals(R.string.armed_title, text.title)
            assertEquals(0, text.secondsLeft)
        }
    }

    @Test fun onlyPreparedTrialReportsConnectionAndPreservesTimeOnCancelError() {
        for (phase in listOf(Phase.CONNECTING, Phase.READY, Phase.SLOW)) {
            val trial = VoiceTrial.Snapshot(phase, 54)
            val text = LiveText.question(trial, false)
            assertEquals(phase == Phase.READY, text.title == R.string.armed_title)
            assertEquals(R.string.trial_status, text.header)
            assertEquals(R.string.trial_hint, text.hint)
            assertEquals(54, text.secondsLeft)
            assertEquals(text.copy(hint = R.string.cancel_failed_text), LiveText.question(trial, true))
        }
        assertThrows(IllegalStateException::class.java) {
            LiveText.question(VoiceTrial.Snapshot(), false)
        }
    }
}
