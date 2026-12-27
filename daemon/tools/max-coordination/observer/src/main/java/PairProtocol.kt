package com.perkthefox.station.caobserver

import java.nio.ByteBuffer

/**
 * Read-only subset of the IO SDK 3.367.25 host protocol. Only subscriptions
 * and their cancellation can leave this client. No directive encoder.
 *
 * Alice state carries actual words and IDs. Only presence bits and per-run
 * ordinals cross the parser boundary. A route is not a physical speaker.
 */
internal class PairProtocol(
    private val send: (Int, ByteArray, Boolean) -> Unit,
    private val report: (String) -> Unit,
) {
    private enum class Stream(val nameOnWire: String, val events: Boolean = false) {
        HOST("host"), CAPS("endpoint"),
        CA("CounterActivationCapability"), CA_EVENTS("CounterActivationCapability", true),
        ALICE("AliceCapability"), ALICE_EVENTS("AliceCapability", true);

        val sdk get() = this != HOST && this != CAPS
    }

    private class Route(val label: String, val endpoint: ByteArray) {
        val listeners = mutableMapOf<Stream, Int>()
    }
    private class Subscription(val route: Route, val stream: Stream, var summary: String? = null)

    private val self = Route("self", byteArrayOf())
    private val routes = mutableMapOf<ByteBuffer, Route>()
    private val active = mutableMapOf<Int, Subscription>()
    private var nextRoute = 1
    private var nextMessage = 1
    private var legacyEnvelopes = 0

    // Keep at most one live label per route. Equal tokens can be mirrored
    // across local and remote routes. No token survives its last reference.
    private class Labels {
        private class Label(val ordinal: Int, val token: ByteArray)
        private val live = mutableMapOf<Route, Label>()
        private var next = 1

        fun match(route: Route, id: Proto?) = live[route]?.takeIf { id?.matches(it.token) == true }?.ordinal

        fun update(route: Route, id: Proto?): Int? {
            val current = if (id == null || id.start == id.end) null else {
                require(id.end - id.start <= 128)
                live.values.find { id.matches(it.token) }
                    ?: Label(next++, id.data.copyOfRange(id.start, id.end))
            }
            val old = if (current == null) live.remove(route) else live.put(route, current)
            if (old != null && old !in live.values) old.token.fill(0)
            return current?.ordinal
        }
    }

    private val turns = Labels()
    private val sessions = Labels()

    // Closed names from NAlice.TCapability, IO SDK 3.367.25. A declaration
    // in the SDK payload is not an executable method of the IoCom adapter.
    private val directiveNames = mapOf(
        561 to "stopConversation", 569 to "setActiveDialog", 571 to "completeStreaming",
        596 to "completeTts", 611 to "finishSpeech", 683 to "invalidateAutoListen",
        552 to "startVoice", 494 to "startSpeech", 560 to "startText", 332 to "vocalize",
        302 to "aliceBlock", 303 to "aliceUnblock", 627 to "speechMode",
    )
    private val eventNames = mapOf(65 to "requestError", 78 to "comparisonStart", 95 to "priority")

    private fun metadata(capability: Proto?): String {
        val meta = capability?.message(1) ?: return "meta=absent"
        if (meta.start == meta.end) return "meta=empty"
        val directives = meta.enumSet(1)
        val events = meta.enumSet(4)
        fun names(values: Set<Int>, known: Map<Int, String>, other: String): String {
            val labels = known.filterKeys { it in values }.values
            // Never copy raw numbers, unknown bytes or other capability IDs to a log.
            return labels.joinToString(",").ifEmpty { "none" } + " $other=" + (values.size - labels.size)
        }
        val kind = if (directives.isEmpty() && events.isEmpty()) "fields" else "list"
        return "meta=$kind directives=${names(directives, directiveNames, "otherDirectives")} " +
            "events=${names(events, eventNames, "otherEvents")}"
    }

    private fun listen(route: Route, stream: Stream) {
        if (stream in route.listeners) return
        val id = nextMessage++
        route.listeners[stream] = id
        active[id] = Subscription(route, stream)
        val cap = message(1, message(if (stream.sdk) 2 else 1, message(1, stream.nameOnWire.toByteArray())))
        // Only put endpoint bytes into the final buffer, which we can erase.
        val target = if (route === self) byteArrayOf() else message(10, ByteArray(route.endpoint.size))
        val action = if (stream.events) message(4, byteArrayOf(8) + number(Int.MAX_VALUE)) else message(3, byteArrayOf())
        val wire = byteArrayOf(8) + number(id) + message(3, message(1, cap + target + action))
        route.endpoint.copyInto(wire, wire.size - action.size - route.endpoint.size)
        try { send(id, wire, false) } finally { wire.fill(0) }
    }

    private fun remove(route: Route, stream: Stream, cancel: Boolean = true) {
        val id = route.listeners.remove(stream) ?: return
        active.remove(id)
        if (stream == Stream.ALICE) turns.update(route, null)
        if (stream == Stream.CA_EVENTS) sessions.update(route, null)
        if (cancel) {
            try { send(nextMessage++, byteArrayOf(8) + number(id) + byteArrayOf(16, 1), true) }
            catch (_: Exception) { report("unsubscribe=${route.label}/$stream failed") }
        }
    }

    private fun stop(route: Route) {
        route.listeners.keys.toList().forEach { remove(route, it) }
        route.endpoint.fill(0)
    }

    fun start() = listen(self, Stream.HOST)

    fun close() {
        val peers = routes.values.toList()
        routes.clear()
        peers.forEach(::stop)
        stop(self)
    }

    fun accept(bytes: ByteArray, nowMs: Long) {
        val frame = Proto(bytes)
        val id = frame.scalar(1)
        if (id !in 1..Int.MAX_VALUE.toLong()) return
        val subscription = active[id.toInt()] ?: return // Retired stream, including late replies.
        val route = subscription.route
        val stream = subscription.stream
        val response = frame.message(3)
        if (frame.contains(2) || response == null || response.scalar(1) == 1L) {
            remove(route, stream, cancel = false)
            report("incomplete ${route.label} stream=$stream")
            check(stream != Stream.HOST) { "lost host" }
            if (stream == Stream.CAPS) select(route, ca = false, alice = false)
            return
        }
        val payload = response.message(2) ?: return
        if (stream.events) {
            for (event in payload.message(2)?.messages(1).orEmpty()) {
                event(route, stream, event, nowMs)
            }
            return
        }
        // Some serializers omit a zero-length bytes field on an empty list.
        val state = payload.message(1) ?: payload.takeIf { it.start == it.end } ?: return
        val summary = when (stream) {
            Stream.HOST -> return group(state)
            Stream.CAPS -> capabilities(route, state)
            Stream.CA -> {
                val capability = state.message(141)
                val ca = capability?.message(3)
                val fields = if (ca == null) "state=absent"
                    else "enabled=${ca.scalar(1) == 1L} models=${ca.messages(2).size}"
                "ca $fields ${metadata(capability)}"
            }
            Stream.ALICE -> sdk(route, state.message(50))
            else -> return
        }
        if (subscription.summary != summary) report("${route.label} $summary")
        subscription.summary = summary
    }

    private fun select(route: Route, ca: Boolean, alice: Boolean) {
        for (stream in Stream.entries) {
            val enabled = when (stream) {
                Stream.CA, Stream.CA_EVENTS -> ca
                Stream.ALICE, Stream.ALICE_EVENTS -> alice
                else -> continue
            }
            if (enabled) listen(route, stream) else remove(route, stream)
        }
    }

    private fun capabilities(route: Route, state: Proto): String {
        val caps = state.messages(1).mapNotNull { it.message(1) }
        fun has(name: String, kind: Int = 2) = caps.any {
            it.message(kind)?.message(1)?.matches(name) == true
        }
        val ca = has("CounterActivationCapability")
        val alice = has("AliceCapability")
        select(route, ca, alice)
        return "caps=${caps.size} ca=$ca alice=$alice ui=${has("alice", 1)} hybrid=${has("HybridAsrCapability")} " +
            "responseMode=${has("AssistantResponseModeCapability")} defaultAssistant=${has("DefaultAssistantCapability")}"
    }

    private fun group(state: Proto) {
        // Views over this frame are only used during this call. The retained
        // map is keyed by a separate copy of the endpoint bytes.
        val endpoints = mutableSetOf<ByteBuffer>()
        for (peer in state.messages(1)) {
            val token = requireNotNull(peer.message(1))
            require(token.end - token.start in 1..64)
            require(endpoints.add(ByteBuffer.wrap(token.data, token.start, token.end - token.start)))
        }
        for (key in routes.keys.filterNot { it in endpoints }) {
            val route = routes.remove(key)!!
            stop(route)
            report("${route.label} removed")
        }
        report("endpointCount=${endpoints.size}")
        listen(self, Stream.CAPS)
        for (key in endpoints) {
            val route = routes[key] ?: run {
                val token = ByteArray(key.remaining())
                key.duplicate().get(token)
                Route("route${nextRoute++}", token).also { routes[ByteBuffer.wrap(token)] = it }
            }
            listen(route, Stream.CAPS)
        }
    }

    private fun sdk(route: Route, capability: Proto?): String {
        val meta = metadata(capability)
        val alice = capability?.message(3)
        val tts = when (alice?.scalar(4)) {
            1L -> "inactive"
            2L -> "active"
            else -> "unknown"
        }
        // TSpeechState (6) and TAliceState (7) use different field numbers.
        val current = alice?.message(7)
        val legacy = alice?.message(6)
        val state = current ?: legacy ?: run {
            turns.update(route, null)
            return "sdk=none tts=$tts $meta"
        }
        val tag = when {
            state.contains(if (current != null) 4 else 5) -> "idle"
            state.contains(1) -> "listening"
            state.contains(2) -> "thinking"
            state.contains(3) -> "speaking"
            current != null && state.contains(7) -> "responding"
            else -> "other"
        }
        val active = state.message(if (current != null) 5 else 6)
        val ref = active?.message(if (current != null) 1 else 3)
        val turnLabel = turns.update(route, ref.takeUnless { tag == "idle" })
        val turn = turnLabel?.let { " turn=$it" } ?: ""
        val speaking = current?.message(7)?.contains(1) == true
        val request = active?.message(if (current != null) 3 else 1)
        val response = active?.message(if (current != null) 4 else 2)
        val started = current != null && request?.scalar(2) == 1L
        val canceled = current != null && response?.scalar(2) == 1L
        // RequestRef belongs to the response, unlike ActiveRequest.RequestId.
        // Neither the legacy response nor an idle route can identify a current cancellation.
        val responseId = if (current != null) response?.message(9)?.message(1) else null
        val relation = when {
            responseId == null || responseId.start == responseId.end -> "absent"
            turnLabel == null -> "unbound"
            turns.match(route, responseId) != null -> "match"
            else -> "different"
        }
        val canceledCurrent = canceled && relation == "match"
        val words = request?.nonEmpty(1) == true
        val complete = request?.scalar(3) == 1L
        val power7 = current?.message(1)?.hasFloat(1) == true
        val power6 = legacy?.message(1)?.hasFloat(1) == true
        return "sdk=$tag started=$started textPresent=$words final=$complete " +
            "response=${response != null} canceled=$canceled voicePower7=$power7 voicePower6=$power6 " +
            "speakingMarker=$speaking tts=$tts responseRef=$relation canceledCurrent=$canceledCurrent $meta$turn"
    }

    private fun event(route: Route, stream: Stream, event: Proto, nowMs: Long) {
        val wrap = event.message(8) ?: run {
            if (event.contains(2)) report("${route.label} legacyEnvelope=${++legacyEnvelopes}")
            return
        }
        val type = wrap.scalar(2)
        val raw = wrap.message(1)
        val stamp = event.message(1)
        val seconds = stamp?.scalar(1) ?: 0L
        val nanos = stamp?.scalar(2) ?: 0L
        // Difference includes transport and dispatch. Never infer clock offset or distance from it.
        val age = if (seconds in 1_600_000_000L..4_000_000_000L && nanos in 0..999_999_999L) {
            " ageMs=${nowMs - seconds * 1000 - nanos / 1_000_000}"
        } else ""
        fun session(field: Int) = sessions.update(route, raw?.message(field))?.let { " session=$it" } ?: ""
        val fields = when {
            stream == Stream.ALICE_EVENTS && type == 65L -> {
                val error = (1..9).singleOrNull { raw?.contains(it) == true } ?: 0
                // SpottingRejectedError has no multiactivation flag on this interface.
                val turn = turns.match(route, raw?.message(10))?.let { " turn=$it" } ?: ""
                "requestError=$error requestPresent=${raw?.nonEmpty(10) == true}$turn"
            }
            stream == Stream.ALICE_EVENTS -> "aliceEvent=$type"
            type == 95L -> "priority=${raw?.scalar(1) ?: 0}${session(2)}"
            type == 78L -> {
                val results = raw?.messages(2).orEmpty()
                val scores = results.count { it.nonEmpty(1) && it.hasFloat(2) }
                "start results=${results.size} scoreFields=$scores${session(3)}"
            }
            else -> "caEvent=$type"
        }
        // TCapabilityEvent.SourceInfo is a oneof. Its alternatives are
        // local IoT and a local scenario, not the physical microphone.
        val source = event.message(7)?.let { info ->
            val iot = info.message(1) != null
            val scenario = info.message(2) != null
            when {
                iot && !scenario -> " source=localIoT"
                scenario && !iot -> " source=localScenario"
                else -> " source=unknown"
            }
        }.orEmpty()
        val local = if (event.contains(3)) " isLocal=${event.scalar(3) == 1L}" else ""
        report("${route.label} $fields$age$source$local")
    }

    private fun number(value: Int): ByteArray {
        require(value >= 0)
        var v = value
        val bytes = ByteArray(5)
        var count = 0
        while (v >= 128) {
            bytes[count++] = (v or 128).toByte()
            v = v ushr 7
        }
        bytes[count++] = v.toByte()
        return bytes.copyOf(count)
    }

    private fun message(field: Int, bytes: ByteArray): ByteArray {
        require(field in 1..15)
        return byteArrayOf(((field shl 3) or 2).toByte()) + number(bytes.size) + bytes
    }

    private class Proto(val data: ByteArray, val start: Int = 0, val end: Int = data.size) {
        private inner class Cursor {
            var p = start
            fun number(): Long {
                var n = 0L
                for (shift in 0..63 step 7) {
                    require(p < end)
                    val b = data[p++].toInt() and 255
                    require(shift < 63 || b <= 1)
                    n = n or ((b and 127).toLong() shl shift)
                    if (b < 128) return n
                }
                error("invalid varint")
            }
        }

        // The JVM schema uses repeated enums. The native peer may encode
        // any mix of packed and unpacked segments. Bound duplicate entries too.
        fun enumSet(field: Int): Set<Int> {
            val values = mutableSetOf<Int>()
            var count = 0
            fun add(n: Long) {
                require(++count <= 1024 && n in 0..Int.MAX_VALUE.toLong())
                values.add(n.toInt())
            }
            fields { f, n, packed ->
                if (f == field) {
                    if (packed == null) add(n) else with(packed.Cursor()) {
                        while (p < packed.end) add(number())
                    }
                }
            }
            return values
        }

        fun fields(onFloat: (Int) -> Unit = {}, visit: (Int, Long, Proto?) -> Unit) = with(Cursor()) {
            while (p < end) {
                val tag = number()
                require(tag in 8..0xffffffffL)
                val field = (tag ushr 3).toInt()
                when (tag.toInt() and 7) {
                    0 -> visit(field, number(), null)
                    1 -> p += 8
                    2 -> {
                        val n = number()
                        require(n >= 0 && n <= end - p)
                        val part = Proto(data,p,p+n.toInt())
                        p = part.end
                        visit(field, 0L, part)
                    }
                    5 -> {
                        require(p + 4 <= end)
                        p += 4
                        onFloat(field)
                    }
                    else -> error("unsupported wire")
                }
                require(p <= end)
            }
        }
        fun messages(field: Int): List<Proto> {
            val result = mutableListOf<Proto>()
            fields { f, _, v -> if (f == field && v != null) {
                require(result.size < 1024)
                result.add(v)
            } }
            return result
        }
        fun hasFloat(field: Int): Boolean {
            var found = false
            fields({ if (it == field) found = true }) { _, _, _ -> }
            return found
        }
        fun contains(field: Int): Boolean {
            var found = false
            fields { f, _, _ -> if (f == field) found = true }
            return found
        }
        fun matches(value: ByteArray): Boolean =
            end - start == value.size && value.indices.all { value[it] == data[start + it] }

        fun matches(value: String): Boolean =
            end - start == value.length && value.indices.all { value[it].code == data[start + it].toInt() }

        fun nonEmpty(field: Int): Boolean = message(field)?.let { it.start < it.end } ?: false
        fun message(field: Int): Proto? {
            var result: Proto? = null
            fields { f, _, v -> if (f == field) result = v }
            return result
        }
        fun scalar(field: Int): Long {
            var result = 0L
            fields { f, n, v -> if (f == field && v == null) result = n }
            return result
        }
    }

}
