package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class DisplayPolicyTest {
    private val off = JSONObject().put("active", false)
    private val on = JSONObject().put("active", true)

    @Test fun noApiOrInvalidReplyNeverHidesActiveHome() {
        val policy = DisplayPolicy()
        assertTrue(policy.sample(null))
        assertTrue(policy.sample(JSONObject()))
        assertTrue(policy.sample(JSONObject().put("active", "false")))
        assertTrue(policy.sample(JSONObject().put("active", 0)))
        assertTrue(policy.sample(JSONObject().put("active", false).put("httpError", true)))
        assertTrue(policy.sample(JSONObject().put("active", false).put("ok", false)))
    }

    @Test fun confirmedOffIgnoresASingleNetworkFailure() {
        val policy = DisplayPolicy()
        assertFalse(policy.sample(off))
        assertFalse(policy.sample(null))
        assertFalse(policy.sample(off))
        assertFalse(policy.sample(null))
        assertTrue(policy.sample(on))
        assertTrue(policy.sample(null))
    }

    @Test fun daemonOutageFailsOpenAndRecoveryIsImmediate() {
        val policy = DisplayPolicy()
        assertFalse(policy.sample(off))
        assertFalse(policy.sample(JSONObject().put("error", "not_found")))
        assertTrue(policy.sample(null))
        assertTrue(policy.sample(null))
        assertFalse(policy.sample(off))
        assertTrue(policy.sample(on))
    }

    @Test fun stableSamplesDoNotOscillate() {
        val policy = DisplayPolicy()
        repeat(50) { assertFalse(policy.sample(off)) }
        repeat(50) { assertTrue(policy.sample(on)) }
    }
}
