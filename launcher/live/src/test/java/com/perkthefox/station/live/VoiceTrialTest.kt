package com.perkthefox.station.live

import com.perkthefox.station.live.VoiceTrial.Phase
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.attribute.PosixFilePermissions

internal fun newTrial(directory: File) = VoiceTrial(directory) { file ->
    val path = file.toPath()
    Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS) &&
        Files.getPosixFilePermissions(path, LinkOption.NOFOLLOW_LINKS) == PosixFilePermissions.fromString("rw-------") &&
        Files.getAttribute(path, "unix:nlink", LinkOption.NOFOLLOW_LINKS) == 1
}

internal fun VoiceTrial.phase(now: Long = System.currentTimeMillis()) = snapshot(now).phase

class VoiceTrialTest {
    @get:Rule val folder = TemporaryFolder()
    private val request get() = File(folder.root, "live-once")
    private val status get() = File(folder.root, "codex/live-ready")
    private fun reopen() = newTrial(folder.root)
    private fun makePrivate(file: File) {
        Files.setPosixFilePermissions(file.toPath(), PosixFilePermissions.fromString("rw-------"))
    }
    private fun arm(start: Long): VoiceTrial {
        val trial = reopen()
        trial.create { tmp ->
            Files.setPosixFilePermissions(tmp.toPath(), PosixFilePermissions.fromString("rw-------"))
        }
        check(request.setLastModified(start))
        return trial
    }

    private fun ready(text: String) {
        status.parentFile?.mkdirs()
        status.writeText(text, Charsets.US_ASCII)
        makePrivate(status)
    }

    @Test fun connectionTracksOnlyCurrentMarkerAndStopsWhenConsumed() {
        val trial = arm(1_811_222_333_456L)
        val start = request.lastModified()
        assertEquals(Phase.CONNECTING, trial.phase(start))
        ready((start - 1).toString())
        assertEquals(Phase.CONNECTING, trial.phase(start + 350))
        ready(start.toString())
        assertEquals(Phase.READY, trial.phase(start + 700))
        assertEquals(Phase.READY, reopen().phase(start + 1300))
        assertTrue(request.delete())
        assertEquals(Phase.INACTIVE, trial.phase(start + 1600))
        assertEquals(Phase.INACTIVE, reopen().phase(start + 1600))
    }

    @Test fun slowConnectionRetainsTheOriginalDeadlineAcrossReopen() {
        val trial = arm(1_811_222_333_456L)
        val start = request.lastModified()
        assertEquals(Phase.CONNECTING, trial.phase(start + 7999))
        assertEquals(Phase.SLOW, reopen().phase(start + 8000))
        ready((start - 60_000).toString())
        assertEquals(Phase.SLOW, reopen().phase(start + 9000))
        ready(start.toString())
        assertEquals(Phase.READY, reopen().phase(start + 12_000))
        assertEquals(Phase.READY, trial.phase(start + 17_999))
        assertEquals(Phase.SLOW, trial.phase(start + 18_000))
        assertEquals(Phase.SLOW, reopen().phase(start + 59_999))
        assertEquals(Phase.INACTIVE, reopen().phase(start + 60_000))
    }

    @Test fun countdownBelongsToTheGrantEvenAfterLosingReadinessOrReopening() {
        val trial = arm(1_811_222_333_456L)
        val start = request.lastModified()
        assertEquals(0, trial.snapshot(start - 1).secondsLeft)
        assertEquals(60, trial.snapshot(start).secondsLeft)
        assertEquals(60, trial.snapshot(start + 999).secondsLeft)
        ready(start.toString())
        assertEquals(VoiceTrial.Snapshot(Phase.READY, 59), reopen().snapshot(start + 1_000))
        assertTrue(status.delete())
        assertEquals(VoiceTrial.Snapshot(Phase.CONNECTING, 58), trial.snapshot(start + 2_000))
        assertEquals(VoiceTrial.Snapshot(Phase.SLOW, 42), reopen().snapshot(start + 18_000))
        assertEquals(1, reopen().snapshot(start + 59_999).secondsLeft)
        assertEquals(VoiceTrial.Snapshot(), reopen().snapshot(start + 60_000))
        assertTrue(trial.cancel())
        assertEquals(VoiceTrial.Snapshot(), reopen().snapshot(start + 2_001))
    }

    @Test fun cancelAndRearmNeverReuseReadiness() {
        val trial = arm(1_811_222_333_456L)
        val start = request.lastModified()
        ready(start.toString())
        assertEquals(Phase.READY, trial.phase(start + 500))
        assertTrue(trial.cancel())
        assertEquals(Phase.INACTIVE, trial.phase(start + 700))
        val next = arm(start + 2000)
        val newStart = request.lastModified()
        assertNotEquals(start, newStart)
        assertEquals(Phase.CONNECTING, next.phase(newStart + 10))
        ready(newStart.toString())
        assertEquals(Phase.READY, next.phase(newStart + 100))
    }

    @Test fun malformedOrLinkedMarkersNeverReportReady() {
        val trial = arm(1_811_222_333_456L)
        val start = request.lastModified()
        for (text in listOf("", "not-a-time", " $start", "$start\n", "${start}5", "1".repeat(8192))) {
            ready(text)
            assertEquals(Phase.CONNECTING, trial.phase(start + 100))
        }
        val link = File(folder.root, "decoy").also { it.writeText(start.toString()) }
        assertTrue(status.delete())
        Files.createSymbolicLink(status.toPath(), link.toPath())
        assertEquals(Phase.CONNECTING, trial.phase(start + 200))
        assertTrue(status.delete())
        assertTrue(status.parentFile!!.delete())
        val linkedProfile = folder.newFolder("test-profile")
        File(linkedProfile, "live-ready").writeText(start.toString())
        Files.createSymbolicLink(status.parentFile!!.toPath(), linkedProfile.toPath())
        assertEquals(Phase.CONNECTING, trial.phase(start + 300))
        Files.delete(status.parentFile!!.toPath())
    }

    @Test fun liveRequiresVerifiedSignInAndNeverChangesTheAccount() {
        val primary = File(folder.root, "live-primary")
        val profile = folder.newFolder("codex")
        val ignored = File(profile, "fake-profile").also { it.writeText("fake") }
        val trial = reopen()
        assertFalse(trial.livePrimary())
        assertThrows(IllegalStateException::class.java) {
            trial.choosePrimary(live = true, verified = false, ::makePrivate)
        }
        assertFalse(primary.exists())
        trial.choosePrimary(live = true, verified = true, ::makePrivate)
        assertTrue(reopen().livePrimary())
        assertArrayEquals("gpt-live-1.2".toByteArray(), primary.readBytes())
        assertEquals(PosixFilePermissions.fromString("rw-------"), Files.getPosixFilePermissions(primary.toPath()))
        assertTrue(primary.setLastModified(1_000_000L))
        assertTrue(reopen().livePrimary())
        assertFalse(request.exists())
        reopen().choosePrimary(live = false, verified = false, ::makePrivate)
        assertFalse(primary.exists())
        assertFalse(reopen().livePrimary())
        assertEquals("fake", ignored.readText())
        assertEquals(listOf("codex"), folder.root.listFiles()?.map { it.name })
    }

    @Test fun singleQuestionIsIndependentOfTheDefault() {
        val trial = reopen()
        trial.choosePrimary(true, true, ::makePrivate)
        trial.create(::makePrivate)
        val stamp = request.lastModified()
        ready(stamp.toString())
        assertEquals(Phase.READY, trial.phase(stamp + 200))
        assertTrue(trial.livePrimary())
        assertTrue(trial.cancel())
        assertTrue(trial.livePrimary())
        assertEquals(Phase.INACTIVE, trial.phase(stamp + 500))
        trial.create(::makePrivate)
        val nextStamp = request.lastModified()
        assertTrue(request.delete())
        assertEquals(Phase.INACTIVE, reopen().phase(nextStamp + 500))
        assertTrue(reopen().livePrimary())
    }

    @Test fun insecureOrMalformedPrimaryIsNeverActive() {
        val trial = reopen()
        val primary = File(folder.root, "live-primary")
        primary.writeText("gpt-live-1.2")
        Files.setPosixFilePermissions(primary.toPath(), PosixFilePermissions.fromString("rw-r--r--"))
        assertFalse(trial.livePrimary())
        assertThrows(IllegalStateException::class.java) { trial.choosePrimary(true, true, ::makePrivate) }
        makePrivate(primary)
        for (invalid in listOf("gpt-live-1.2\n", "gpt-live-1.1", "GPT-LIVE-1.2", "")) {
            primary.writeText(invalid)
            assertFalse(trial.livePrimary())
        }
        assertTrue(primary.delete())
        val decoy = File(folder.root, "test-target").also { it.writeText("gpt-live-1.2"); makePrivate(it) }
        Files.createSymbolicLink(primary.toPath(), decoy.toPath())
        assertFalse(trial.livePrimary())
        assertThrows(IllegalStateException::class.java) { trial.choosePrimary(true, true, ::makePrivate) }
        assertThrows(IllegalStateException::class.java) { trial.choosePrimary(false, false, ::makePrivate) }
        assertTrue(Files.isSymbolicLink(primary.toPath()))
        Files.delete(primary.toPath())
        Files.createLink(primary.toPath(), decoy.toPath())
        assertFalse(trial.livePrimary())
    }

    @Test fun invalidMarkerModesAndWrongModelAreRejected() {
        val trial = arm(1_811_222_333_456L)
        val start = request.lastModified()
        ready(start.toString())
        val wrongMode = PosixFilePermissions.fromString("rw-r--r--")
        Files.setPosixFilePermissions(status.toPath(), wrongMode)
        assertEquals(Phase.CONNECTING, trial.phase(start + 200))
        makePrivate(status)
        assertEquals(Phase.READY, trial.phase(start + 200))
        Files.setPosixFilePermissions(request.toPath(), wrongMode)
        assertEquals(Phase.INACTIVE, trial.phase(start + 200))
        makePrivate(request)
        request.writeText("gpt-live-1.1")
        assertEquals(Phase.INACTIVE, trial.phase(request.lastModified() + 200))
    }

    @Test fun failedPrimaryUpdateDoesNotEnableLiveOrLeaveTemporaryFiles() {
        val trial = reopen()
        assertThrows(IllegalStateException::class.java) {
            trial.choosePrimary(true, true) { error("simulated failure") }
        }
        assertFalse(trial.livePrimary())
        assertEquals(0, folder.root.listFiles()?.size)
    }
}
