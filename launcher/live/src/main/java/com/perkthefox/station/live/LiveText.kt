package com.perkthefox.station.live

import com.perkthefox.station.live.VoiceTrial.Phase

// The primary marker is a preference. Only a matching live-ready stamp
// confirms a connection, and only while a one-question trial is pending.
internal data class LiveText(
    val title: Int, val body: Int, val hint: Int = 0,
    val header: Int = R.string.app_name, val secondsLeft: Int = 0
) {
    companion object {
        fun selection(live: Boolean) = LiveText(
            if (live) R.string.live_title else R.string.realtime_title,
            if (live) R.string.live_text else R.string.ready_text,
            R.string.requirements, R.string.signed_in
        )

        fun question(state: VoiceTrial.Snapshot, cancelFailed: Boolean): LiveText {
            val (title, body) = when (state.phase) {
                Phase.READY -> R.string.armed_title to R.string.armed_text
                Phase.CONNECTING -> R.string.connecting_title to R.string.connecting_text
                Phase.SLOW -> R.string.slow_title to R.string.slow_text
                Phase.INACTIVE -> error("No pending question")
            }
            return LiveText(
                title, body,
                if (cancelFailed) R.string.cancel_failed_text else R.string.trial_hint,
                R.string.trial_status, state.secondsLeft
            )
        }
    }
}
