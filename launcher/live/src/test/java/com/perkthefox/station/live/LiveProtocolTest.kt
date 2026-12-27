package com.perkthefox.station.live

import com.openstation.launcher.QrGenerator
import java.io.ByteArrayInputStream
import java.io.File
import java.nio.file.Files
import java.nio.file.attribute.PosixFilePermissions
import org.junit.Assert.*
import org.junit.Test

class LiveProtocolTest {
    private val fake = "TEST-1234"
    private val signedOut = """{"type":"status","loggedIn":false}"""
    private val signedIn = """{"type":"status","loggedIn":true}"""
    private fun challenge(url: String = DEVICE_URL, code: String = fake) =
        """{"type":"login","url":"$url","code":"$code"}"""

    private fun read(
        input: String, op: Operation = Operation.STATUS,
        show: (Reply.Challenge) -> Unit = { fail("Unexpected challenge") }
    ) = LiveProtocol.read(ByteArrayInputStream((input + "\n").toByteArray()), op, show)

    @Test fun onlyExactBooleanStatusProvesSignIn() {
        for (op in Operation.entries) {
            assertSame(Reply.SignedIn, read(signedIn, op))
            assertSame(Reply.SignedOut, read(signedOut, op))
            assertSame(Reply.Failed, read("""{"type":"status","loggedIn":"true"}""", op))
            assertSame(Reply.Failed, read("""{"type":"error","code":"anything"}""", op))
        }
        assertSame(Reply.Failed, read(challenge()))
    }

    @Test fun callerChoosesOnlyStatusOrLoginAndThePrivateProfile() {
        for (op in Operation.entries) {
            assertEquals(
                listOf("/data/local/openstation/live/rt-pcm", "--codex", op.arg, "--profile", "/test data/codex"),
                LiveProtocol.command(op, File("/test data"))
            )
        }
    }

    @Test fun challengeIsTemporaryAndFollowedByVerifiedStatus() {
        for (status in listOf(signedIn, signedOut)) {
            var count = 0
            val result = read(challenge() + "\n" + status, Operation.LOGIN) {
                ++count
                assertArrayEquals(fake.toCharArray(), it.digits)
                assertFalse(it.toString().contains(fake))
                it.erase()
                assertTrue(it.digits.all { ch -> ch == '\u0000' })
            }
            assertEquals(1, count)
            assertSame(if (status == signedIn) Reply.SignedIn else Reply.SignedOut, result)
        }
    }

    @Test fun unknownUrlMalformedCodeAndOversizedFramesAreRejected() {
        for (address in listOf("$DEVICE_URL?key=X", "$DEVICE_URL/", "$DEVICE_URL#fragment",
                "https://auth.openai.com.invalid/codex/device", "http://auth.openai.com/codex/device")) {
            assertSame(Reply.Failed, read(challenge(address), Operation.LOGIN))
        }
        for (code in listOf("abc", "------", "abc xyz", "X".repeat(25), "TEST\\n1234", "<test>")) {
            assertSame(Reply.Failed, read(challenge(code = code), Operation.LOGIN))
        }
        assertSame(Reply.Failed, read("junk"))
        assertSame(Reply.Failed, read("X".repeat(5000)))
        assertSame(Reply.Failed, LiveProtocol.read(signedIn.byteInputStream(), Operation.STATUS) { fail() })
    }

    @Test fun duplicateChallengeOrUnexpectedEofNeverProveLogin() {
        for (input in listOf(challenge(), challenge() + "\n" + challenge() + "\n" + signedIn)) {
            var count = 0
            val result = read(input, Operation.LOGIN) { ++count; it.erase() }
            assertSame(Reply.Failed, result)
            assertEquals(1, count)
        }
    }

    @Test fun publicQrContainsNoDeviceCode() {
        assertEquals("https://auth.openai.com/codex/device", DEVICE_URL)
        val grid = requireNotNull(QrGenerator.encodeMatrix(DEVICE_URL))
        assertEquals(29, grid.size)
        assertTrue(grid.all { it.size == grid.size && it.all { bit -> bit in 0..1 } })
    }

    @Test fun singleUseFileIsPrivateAtomicExactAndExpires() {
        val dir = Files.createTempDirectory("live-private-test").toFile()
        try {
            val request = newTrial(dir)
            val marker = File(dir, "live-once")
            val mode = PosixFilePermissions.fromString("rw-------")
            assertEquals(VoiceTrial.Phase.INACTIVE, request.phase())
            request.create { tmp ->
                assertFalse(marker.exists())
                Files.setPosixFilePermissions(tmp.toPath(), mode)
            }
            assertEquals(mode, Files.getPosixFilePermissions(marker.toPath()))
            assertArrayEquals("gpt-live-1.2".toByteArray(), marker.readBytes())
            assertEquals(VoiceTrial.Phase.SLOW, request.phase(marker.lastModified() + 59_999))
            assertEquals(VoiceTrial.Phase.INACTIVE, request.phase(marker.lastModified() + 60_000))
            assertEquals(VoiceTrial.Phase.INACTIVE, request.phase(marker.lastModified() - 1))
            assertTrue(request.cancel())
            assertTrue(request.cancel())
            assertEquals(0, dir.listFiles()?.size)
        } finally { dir.deleteRecursively() }
    }

    @Test fun failedPreparationLeavesNoTemporaryFile() {
        val dir = Files.createTempDirectory("live-io-test").toFile()
        try {
            assertThrows(IllegalStateException::class.java) {
                newTrial(dir).create { error("simulated failure") }
            }
            assertEquals(0, dir.listFiles()?.size)
        } finally { dir.deleteRecursively() }
    }
}
