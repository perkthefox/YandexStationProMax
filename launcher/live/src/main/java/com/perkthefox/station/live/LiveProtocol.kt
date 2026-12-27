package com.perkthefox.station.live

import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.nio.file.Files
import java.nio.file.LinkOption

internal const val DEVICE_URL = "https://auth.openai.com/codex/device"

internal enum class Operation(val arg: String) { STATUS("status"), LOGIN("login") }

internal sealed class Reply {
    object SignedIn : Reply()
    object SignedOut : Reply()
    object Failed : Reply()

    // No generated toString(), Parcelable, Bundle or saved text on the screen.
    class Challenge(val digits: CharArray) : Reply() {
        fun erase() = digits.fill('\u0000')
    }
}

internal object LiveProtocol {
    private val format = Regex("[A-Za-z0-9-]{4,24}")

    fun command(op: Operation, directory: File) = listOf(
        "/data/local/openstation/live/rt-pcm", "--codex", op.arg,
        "--profile", File(directory, "codex").absolutePath
    )

    // Only the status bit and the strictly validated code may leave this parser.
    // Unknown data and backend error descriptions never reach the display or logs.
    private fun parse(text: String, allowChallenge: Boolean): Reply {
        val frame = try { JSONObject(text) } catch (_: Exception) { return Reply.Failed }
        when (frame.opt("type")) {
            "status" -> return when (frame.opt("loggedIn")) {
                true -> Reply.SignedIn
                false -> Reply.SignedOut
                else -> Reply.Failed
            }
            "login" -> {
                if (!allowChallenge || frame.opt("url") != DEVICE_URL) return Reply.Failed
                val code = frame.opt("code") as? String ?: return Reply.Failed
                if (!format.matches(code) || code.none { it.isLetterOrDigit() }) return Reply.Failed
                return Reply.Challenge(code.toCharArray())
            }
            else -> return Reply.Failed
        }
    }

    fun read(input: InputStream, op: Operation, show: (Reply.Challenge) -> Unit): Reply {
        val line = ByteArray(4096)
        var allow = op == Operation.LOGIN
        try {
            var n = 0
            while (true) {
                val b = input.read()
                if (b < 0 || n >= line.size) return Reply.Failed
                if (b != 10) {
                    line[n++] = b.toByte()
                    continue
                }
                val reply = parse(String(line, 0, n, Charsets.UTF_8), allow)
                line.fill(0, 0, n)
                n = 0
                if (reply !is Reply.Challenge) return reply
                allow = false
                show(reply)
            }
        } finally {
            line.fill(0)
        }
    }
}

internal class VoiceTrial(
    private val directory: File,
    private val privateRegularFile: (File) -> Boolean
) {
    enum class Phase { INACTIVE, CONNECTING, READY, SLOW }
    data class Snapshot(val phase: Phase = Phase.INACTIVE, val secondsLeft: Int = 0)

    private val marker = File(directory, "live-once")
    private val primary = File(directory, "live-primary")
    private val profile = File(directory, "codex")
    private val ready = File(profile, "live-ready")
    private val model = "gpt-live-1.2"

    private fun activeStamp(now: Long): Long? {
        if (!matches(marker, model)) return null
        return marker.lastModified().takeIf { it > 0 && now - it in 0L until 60_000L }
    }

    // Only the three fixed markers are opened. Ignore links, malformed files
    // and files with unexpected permissions, without logging raw contents.
    private fun matches(file: File, expected: String): Boolean = try {
        privateRegularFile(file) && file.length() == expected.length.toLong() &&
            Files.newInputStream(file.toPath(), LinkOption.NOFOLLOW_LINKS).use { input ->
                expected.all { input.read() == it.code } && input.read() == -1
            }
    } catch (_: Exception) {
        false
    }

    fun livePrimary(): Boolean = matches(primary, model)

    fun snapshot(now: Long = System.currentTimeMillis()): Snapshot {
        val stamp = activeStamp(now) ?: return Snapshot()
        val connected = now - stamp < 18_000L && !Files.isSymbolicLink(profile.toPath()) &&
            matches(ready, stamp.toString())
        // The daemon may consume the request during this check. A new marker
        // belongs to another request, and must not inherit the previous state.
        val current = activeStamp(now) ?: return Snapshot()
        val age = now - current
        val phase = when {
            connected && current == stamp -> Phase.READY
            age >= 8_000L -> Phase.SLOW
            else -> Phase.CONNECTING
        }
        return Snapshot(phase, 60 - (age / 1000).toInt())
    }

    private fun write(target: File, makePrivate: (File) -> Unit) {
        check(!Files.exists(target.toPath(), LinkOption.NOFOLLOW_LINKS) || privateRegularFile(target))
        val tmp = File.createTempFile(target.name + "-", ".tmp", directory)
        try {
            makePrivate(tmp)
            check(privateRegularFile(tmp))
            FileOutputStream(tmp).use {
                it.write(model.toByteArray(Charsets.US_ASCII))
                it.fd.sync()
            }
            check(tmp.renameTo(target))
        } finally {
            tmp.delete()
        }
    }

    fun create(makePrivate: (File) -> Unit) = write(marker, makePrivate)
    fun cancel(): Boolean = marker.delete() || !marker.exists()

    // Returning to Realtime must also work if Codex cannot verify the account.
    fun choosePrimary(live: Boolean, verified: Boolean, makePrivate: (File) -> Unit) {
        if (live) {
            check(verified)
            write(primary, makePrivate)
            check(livePrimary())
        } else {
            check(!Files.exists(primary.toPath(), LinkOption.NOFOLLOW_LINKS) ||
                (privateRegularFile(primary) && primary.delete()))
        }
    }
}
