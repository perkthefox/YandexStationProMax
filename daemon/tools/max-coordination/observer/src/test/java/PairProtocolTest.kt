package com.perkthefox.station.caobserver

import java.io.ByteArrayOutputStream
import org.junit.Assert.*
import org.junit.Test

class PairProtocolTest {
    private data class Packet(val id: Int, val bytes: ByteArray, val cancel: Boolean)
    private val lines = mutableListOf<String>()
    private val packets = mutableListOf<Packet>()
    private val client = PairProtocol({ id, bytes, cancel -> packets += Packet(id, bytes.copyOf(), cancel) }, lines::add)
    private val empty = byteArrayOf()
    private val secret = "PRIVATE".toByteArray()
    private val ca = "CounterActivationCapability"
    private val alice = "AliceCapability"
    private val a = "PRIVATE-A"
    private val b = "PRIVATE-B"
    private val c = "PRIVATE-C"
    private val d = "PRIVATE-D"

    private fun number(value: Long): ByteArray {
        var n = value
        val buf = ByteArrayOutputStream()
        do {
            val byte = (n and 127).toInt()
            n = n ushr 7
            buf.write(if (n != 0L) byte or 128 else byte)
        } while (n > 0)
        return buf.toByteArray()
    }
    private fun value(field: Int, n: Long) = number(field * 8L) + number(n)
    private fun wrap(field: Int, body: ByteArray = empty) =
        number(field * 8L + 2) + number(body.size.toLong()) + body
    private fun reply(id: Int, field: Int, data: ByteArray) {
        client.accept(value(1, id.toLong()) + wrap(3, wrap(2, wrap(field, data))), 1_800_000_000_014)
    }
    private fun state(id: Int, data: ByteArray) = reply(id, 1, data)
    private fun event(id: Int, type: Long, raw: ByteArray? = null) {
        val stamp = wrap(1, value(1, 1_800_000_000))
        val wrapper = (raw?.let { wrap(1, it) } ?: empty) + value(2, type)
        reply(id, 2, wrap(1, stamp + wrap(8, wrapper)))
    }
    private fun nameField(name: String, sdk: Boolean) = wrap(1, wrap(if (sdk) 2 else 1, wrap(1, name.toByteArray())))
    private fun subscription(name: String, peer: String = "", events: Boolean = false): Int {
        val cap = nameField(name, name == alice || name == ca)
        val target = if (peer.isEmpty()) empty else wrap(10, peer.toByteArray())
        val action = if (events) wrap(4, value(1, Int.MAX_VALUE.toLong())) else wrap(3)
        val body = wrap(3, wrap(1, cap + target + action))
        return packets.last { !it.cancel && it.bytes.contentEquals(value(1, it.id.toLong()) + body) }.id
    }
    private fun caps(peer: String, vararg names: String) {
        val entries = names.fold(empty) { bytes, name -> bytes + wrap(1, nameField(name, name != "alice")) }
        state(subscription("endpoint", peer), entries)
    }
    private fun group(vararg names: String) {
        state(subscription("host"), names.fold(empty) { bytes, name -> bytes + wrap(1, wrap(1, name.toByteArray())) })
    }
    private fun sdk(phase: ByteArray, peer: String = "", modern: Boolean = true) =
        state(subscription(alice, peer), wrap(50, wrap(3, wrap(if (modern) 7 else 6, phase))))
    private fun assertCancelled(id: Int) {
        assertEquals(1, packets.count { it.cancel && it.bytes.contentEquals(value(1, id.toLong()) + value(2, 1)) })
    }
    private fun privateOutput() {
        assertTrue(lines.none { "PRIVATE" in it || "winner" in it })
    }
    private fun ready() {
        client.start()
        group(a, b)
        for (peer in listOf("", a, b)) caps(peer, ca, alice)
        lines.clear()
    }

    @Test fun onlyDiscoveryBeforeMatchingCapabilities() {
        client.start()
        assertEquals(1, packets.size)
        group()
        assertEquals(2, packets.size)
        caps("", "alice", "HybridAsrCapability")
        assertTrue(lines.last().contains("ca=false alice=false ui=true hybrid=true"))
        assertEquals(2, packets.size)
        group(a)
        caps(a)
        assertEquals(3, packets.size)
        caps(a, ca)
        assertEquals(5, packets.size)
        val first = subscription(ca, a)
        val second = subscription(ca, a, true)
        caps(a, ca, ca)
        assertEquals(5, packets.size)
        caps(a, alice)
        assertCancelled(first)
        assertCancelled(second)
        subscription(alice, a)
        subscription(alice, a, true)
        assertEquals(9, packets.size)
        val before = lines.toList()
        event(second, 95)
        assertEquals(before, lines)
        privateOutput()
    }

    @Test fun fourRoutesReorderShrinkReappearAndIgnoreLateEvents() {
        client.start()
        group(a, b, c)
        for (peer in listOf("", a, b, c)) caps(peer, ca, alice)
        assertEquals(21, packets.size)
        group(c, a, b, d)
        caps(d, ca, alice)
        assertEquals(26, packets.size)
        val old = subscription(ca, b, true)
        val oldCaps = subscription("endpoint", b)
        val oldAlice = subscription(alice, b)
        val kept = subscription(ca, d, true)
        group(d, c, b, a)
        assertEquals(26, packets.size)
        event(old, 95)
        assertTrue(lines.last().startsWith("route2 priority=0"))
        group(a, d, c)
        assertCancelled(old)
        assertCancelled(oldCaps)
        assertCancelled(oldAlice)
        assertEquals(31, packets.size)
        event(kept, 95)
        assertTrue(lines.last().startsWith("route4 priority=0"))
        group(b, c, d, a)
        caps(b, ca, alice)
        val fresh = subscription(ca, b, true)
        assertTrue(fresh > old)
        lines.clear()
        event(old, 95)
        state(oldCaps, empty)
        state(oldAlice, wrap(50, wrap(3, wrap(7, wrap(1)))))
        client.accept(value(1, old.toLong()) + wrap(2), 0)
        assertTrue(lines.isEmpty())
        event(fresh, 95)
        assertTrue(lines.single().startsWith("route5 priority=0"))
        group()
        assertEquals("endpointCount=0", lines.last())
        event(subscription(ca, "", true), 95)
        assertTrue(lines.last().startsWith("self priority=0"))
        client.close()
        packets.filterNot { it.cancel }.forEach { assertCancelled(it.id) }
        assertEquals(packets.size, packets.map { it.id }.toSet().size)
        privateOutput()
    }

    @Test fun wireIdsAndOrdinalsDoNotWrapAtTenOr127() {
        client.start()
        val names = (1..30).map { "PRIVATE-$it" }
        group(*names.toTypedArray())
        for (peer in names) caps(peer, ca, alice)
        val last = subscription(alice, names.last(), true)
        assertTrue(last > 127)
        event(last, 65, wrap(9) + wrap(10, secret))
        assertEquals("route30 requestError=9 requestPresent=true ageMs=14", lines.last())
        group()
        assertCancelled(last)
        privateOutput()
    }

    @Test fun onlySubscribeAndCancelNoDuplicateListeners() {
        ready()
        group(b, a)
        assertEquals(16, packets.size)
        for (packet in packets) {
            assertEquals(8, packet.bytes[0].toInt())
            assertTrue(packet.bytes.takeLast(2) == listOf<Byte>(26, 0) ||
                packet.bytes.takeLast(8) == listOf<Byte>(34, 6, 8, -1, -1, -1, -1, 7))
        }
        client.close()
        assertEquals(32, packets.size)
        packets.take(16).forEach { assertCancelled(it.id) }
        privateOutput()
    }

    @Test fun emptyPriorityAndTypedRejectionAreNotWinners() {
        ready()
        event(subscription(ca, a, true), 95)
        event(subscription(alice, a, true), 65, wrap(8) + wrap(10, secret) + wrap(11, secret))
        assertEquals("route1 priority=0 ageMs=14", lines[0])
        assertEquals("route1 requestError=8 requestPresent=true ageMs=14", lines[1])
        privateOutput()
    }

    @Test fun finalTextMayBeFollowedByRejection() {
        ready()
        val request = wrap(1, secret) + value(2, 1) + value(3, 1)
        val active = wrap(5, wrap(1, secret) + wrap(3, request))
        sdk(wrap(2) + active)
        sdk(wrap(2) + active)
        event(subscription(alice, "", true), 65, wrap(8) + wrap(10, secret))
        sdk(wrap(4))
        assertEquals(3, lines.size)
        assertTrue(lines[0].contains("thinking started=true textPresent=true final=true"))
        assertTrue(lines[1].contains("requestError=8"))
        assertTrue(lines[2].contains("sdk=idle"))
        privateOutput()
    }

    @Test fun voicePowerPresenceIsSeparateInModernAndLegacyStates() {
        ready()
        sdk(wrap(5), modern = false)
        sdk(wrap(4), modern = false)
        sdk(wrap(1) + wrap(5, wrap(4, value(2, 1) + wrap(3, secret))))
        assertTrue(lines.first().contains("sdk=idle"))
        assertTrue(lines[1].contains("sdk=other"))
        assertTrue(lines[2].contains("sdk=listening") && lines[2].contains("canceled=true"))
        val power = wrap(1, byteArrayOf(13, 0, 0, -128, 63)) // float 1
        val silent = wrap(1)
        for ((current, legacy) in listOf(power to silent, silent to power, power to power)) {
            state(subscription(alice), wrap(50, wrap(3, wrap(7, current) + wrap(6, legacy))))
            assertTrue(lines.last().contains("voicePower7=${current === power} voicePower6=${legacy === power}"))
        }
        privateOutput()
    }

    @Test fun scoresArePresenceOnlyAndSessionsAreLocalOrdinals() {
        ready()
        state(subscription(ca), wrap(141, wrap(3, value(1, 1) + wrap(2, secret) + wrap(2, secret))))
        val model = wrap(1, secret) + byteArrayOf(21, 0, 0, 0, 0)
        event(subscription(ca, "", true), 78, wrap(1, secret) + wrap(2, model) + wrap(3, secret))
        assertEquals("self ca enabled=true models=2 meta=absent", lines.first())
        assertEquals("self start results=1 scoreFields=1 session=1 ageMs=14", lines.last())
        event(subscription(ca, a, true), 95, value(1, 1) + wrap(2, secret))
        assertEquals("route1 priority=1 session=1 ageMs=14", lines.last())
        group()
        caps("")
        caps("", ca)
        event(subscription(ca, "", true), 78, wrap(3, secret))
        assertTrue(lines.last().contains("session=2"))
        privateOutput()
    }

    @Test fun oldEnvelopesAreCountedOnce() {
        ready()
        val sub = subscription(ca, b, true)
        reply(sub, 2, wrap(1, wrap(2, wrap(1, secret))))
        assertEquals("route2 legacyEnvelope=1", lines.single())
        reply(sub, 2, wrap(1, wrap(2, wrap(1, secret)) + wrap(8, value(2, 95))))
        assertEquals("route2 priority=0", lines.last())
        assertEquals(2, lines.size)
        privateOutput()
    }

    @Test fun mirroredStateAndRejectionAreCorrelatedOnlyWithinOneTurn() {
        ready()
        val r = wrap(1) + wrap(5, wrap(1, secret))
        sdk(r)
        sdk(r, a)
        assertTrue(lines.takeLast(2).all { it.endsWith("turn=1") })
        val error = subscription(alice, a, true)
        event(error, 65, wrap(8) + wrap(10, "earlier".toByteArray()))
        assertFalse(lines.last().contains("turn="))
        event(error, 65, wrap(8) + wrap(10, secret))
        assertTrue(lines.last().contains("turn=1"))
        sdk(wrap(4))
        sdk(wrap(4), a)
        sdk(r)
        assertTrue(lines.last().endsWith("turn=2"))
        privateOutput()
    }

    @Test fun isolatedLossDoesNotSilenceOtherRoutes() {
        ready()
        val caps = subscription("endpoint", b)
        client.accept(value(1, caps.toLong()) + wrap(2), 0)
        assertTrue(lines.last().startsWith("incomplete route2 stream=CAPS"))
        assertCancelled(subscription(ca, b))
        assertCancelled(subscription(alice, b, true))
        event(subscription(ca, a, true), 95)
        assertTrue(lines.last().startsWith("route1 priority=0"))
        privateOutput()
    }

    @Test fun lostHostAndPartialUnsubscribeAreNotSilent() {
        var attempts = 0
        val observer = PairProtocol({ _, _, cancel ->
            if (cancel && attempts++ == 0) error("test")
        }, lines::add)
        observer.start()
        val routes = wrap(1, wrap(1, secret)) + wrap(1, wrap(1, byteArrayOf(8)))
        observer.accept(value(1, 1) + wrap(3, wrap(2, wrap(1, routes))), 0)
        assertThrows(IllegalStateException::class.java) {
            observer.accept(value(1, 1) + wrap(2), 0)
        }
        observer.close()
        assertTrue(lines.any { it.startsWith("incomplete") })
        assertTrue(lines.any { it.startsWith("unsubscribe") })
        assertEquals(3, attempts)
        privateOutput()
    }

    @Test fun invalidGroupsAndFramesFailClosed() {
        ready()
        val n = packets.size
        assertThrows(IllegalArgumentException::class.java) { group("a", "a") }
        assertThrows(IllegalArgumentException::class.java) { group("a".repeat(65), "b") }
        assertThrows(IllegalArgumentException::class.java) { state(1, wrap(1)) }
        assertThrows(IllegalArgumentException::class.java) { client.accept(byteArrayOf(8, 1, 26, 65), 0) }
        assertThrows(IllegalArgumentException::class.java) { client.accept(byteArrayOf(8, -1), 0) }
        assertThrows(IllegalArgumentException::class.java) { sdk(wrap(1, byteArrayOf(13, 42))) }
        assertEquals(n, packets.size)
        privateOutput()
    }

    @Test fun missingEmptyFlagsOnlyAndEnumeratedMetaAreDistinct() {
        ready()
        val initial = packets.size
        val sub = subscription(alice, a)
        val idle = wrap(3, wrap(7, wrap(4)))
        for (fields in listOf(empty, wrap(1), wrap(1, value(2, 1)), wrap(1, value(1, 561)))) {
            state(sub, wrap(50, fields + idle))
        }
        assertEquals(4, lines.size)
        assertTrue(lines[0].contains("meta=absent"))
        assertTrue(lines[1].contains("meta=empty"))
        assertTrue(lines[2].contains("meta=fields directives=none"))
        assertTrue(lines[3].contains("meta=list directives=stopConversation otherDirectives=0"))
        state(subscription(ca, b), wrap(141, wrap(1, wrap(4, number(78) + number(95)))))
        assertEquals("route2 ca state=absent meta=list directives=none otherDirectives=0 " +
            "events=comparisonStart,priority otherEvents=0", lines.last())
        assertEquals(initial, packets.size)
        privateOutput()
    }

    @Test fun packedAndUnpackedEnumsUseOnlyKnownLabelsAndNoDirectiveEncoder() {
        ready()
        val before = packets.size
        val meta = value(1, 561) + wrap(1, number(561) + number(569) + number(571) + number(596)) +
            wrap(1, number(611) + number(683) + number(552)) + value(1, 494) + value(1, 560) +
            value(1, 332) + value(1, 302) + value(1, 303) + value(1, 627) +
            value(1, 99123) + wrap(4, number(65) + number(65)) + value(4, 181) + wrap(9, secret)
        state(subscription(alice), wrap(50, wrap(1, meta) + wrap(2, secret) + wrap(3, value(4, 2))))
        assertEquals("self sdk=none tts=active meta=list " +
            "directives=stopConversation,setActiveDialog,completeStreaming,completeTts,finishSpeech," +
            "invalidateAutoListen,startVoice,startSpeech,startText,vocalize,aliceBlock,aliceUnblock,speechMode " +
            "otherDirectives=1 events=requestError otherEvents=1", lines.single())
        assertEquals(before, packets.size)
        privateOutput()
    }

    @Test fun responseRefCorrelatesOnlyAgainstTheSameActiveRequest() {
        ready()
        val sub = subscription(alice, a)
        val secretB = b.toByteArray()
        fun incoming(id: ByteArray, responseId: ByteArray?, cancelled: Boolean, idle: Boolean = false) {
            val response = value(2, if (cancelled) 1 else 0) + wrap(3, secret) +
                (responseId?.let { wrap(9, wrap(1, it)) } ?: empty)
            val active = wrap(5, wrap(1, id) + wrap(2, secret) + wrap(4, response))
            val current = (if (idle) wrap(4) else wrap(7, wrap(1))) + active
            state(sub, wrap(50, wrap(3, value(4, 1) + wrap(7, current))))
        }
        incoming(secret, secret, true)
        assertTrue(lines.last().contains("tts=inactive responseRef=match canceledCurrent=true"))
        incoming(secret, secret, false)
        assertTrue(lines.last().contains("responseRef=match canceledCurrent=false"))
        incoming(secretB, secret, true)
        assertTrue(lines.last().contains("responseRef=different canceledCurrent=false"))
        assertTrue(lines.last().endsWith("turn=2"))
        incoming(secretB, null, true)
        assertTrue(lines.last().contains("responseRef=absent canceledCurrent=false"))
        incoming(secretB, secretB, true, idle = true)
        assertTrue(lines.last().contains("responseRef=unbound canceledCurrent=false"))
        assertFalse(lines.last().contains("turn="))
        incoming(empty, secret, true)
        assertTrue(lines.last().contains("responseRef=unbound canceledCurrent=false"))
        // Legacy ResponseState field 2 contains text, never a cancellation flag.
        sdk(wrap(3) + wrap(6, wrap(3, secret) + wrap(2, wrap(2, secret))), a, modern = false)
        assertTrue(lines.last().contains("canceled=false") && lines.last().contains("responseRef=absent"))
        privateOutput()
    }

    @Test fun completeSdkEnvelopeWithBothStreamsAndPrivateSourceFields() {
        ready()
        val before = packets.size
        // Build complete IPC responses, including nested SDK bytes. Reuse no IDs from a device.
        val peer = b.toByteArray()
        val current = wrap(2) + wrap(5, wrap(1, peer) + wrap(3, wrap(1, secret) + value(3, 1)) +
            wrap(4, value(2, 1) + wrap(3, secret) + wrap(9, wrap(1, peer))))
        val state = wrap(1, value(1, 561) + value(4, 65)) +
            wrap(3, wrap(2, secret) + value(4, 2) + wrap(7, current))
        state(subscription(alice, b), wrap(50, state))
        assertTrue(lines.last().contains("responseRef=match canceledCurrent=true"))
        assertTrue(lines.last().endsWith("turn=1"))
        fun envelope(type: Long, raw: ByteArray, source: ByteArray, local: Long): ByteArray =
            wrap(1, value(3, local) + wrap(7, source) + wrap(8, wrap(1, raw) + value(2, type)))
        val iot = wrap(1, wrap(1, secret))
        val scenario = wrap(2, wrap(1, secret))
        val err = wrap(7) + wrap(10, peer) + wrap(11, secret)
        reply(subscription(alice, b, true), 2, envelope(65, err, scenario, 0))
        assertEquals("route2 requestError=7 requestPresent=true turn=1 source=localScenario isLocal=false", lines.last())
        val start = envelope(78, wrap(1, secret) + wrap(3, secret), iot, 1)
        val priority = envelope(95, value(1, 1) + wrap(2, secret), scenario + iot, 1)
        reply(subscription(ca, b, true), 2, start + priority)
        assertEquals("route2 start results=0 scoreFields=0 session=1 source=localIoT isLocal=true", lines[2])
        assertEquals("route2 priority=1 session=1 source=unknown isLocal=true", lines[3])
        assertEquals(before, packets.size)
        privateOutput()
    }

    @Test fun malformedOrExcessivePackedMetadataCannotAuthorizeAnything() {
        ready()
        val before = packets.size
        for (bad in listOf(byteArrayOf(-128), ByteArray(11) { -1 }, ByteArray(1025) { 1 })) {
            assertThrows(IllegalArgumentException::class.java) {
                state(subscription(alice), wrap(50, wrap(1, wrap(1, bad))))
            }
        }
        assertTrue(lines.isEmpty())
        assertEquals(before, packets.size)
    }
}
