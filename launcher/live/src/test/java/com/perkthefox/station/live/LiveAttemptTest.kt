package com.perkthefox.station.live

import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import org.junit.Assert.*
import org.junit.Test

class LiveAttemptTest {
    // No OS process is started. Simulate a child waiting for confirmation
    // after publishing a fake challenge, with its stdout blocked in read().
    private class WaitingChild : Process() {
        val sent = CountDownLatch(1)
        val stopped = CountDownLatch(1)
        val closed = CountDownLatch(1)
        val stdinClosed = AtomicBoolean()
        private val fixture = """{"type":"login","url":"$DEVICE_URL","code":"TEST-1234"}""" + "\n"
        private val pipe = object : InputStream() {
            private val bytes = ByteArrayInputStream(fixture.toByteArray())
            override fun read(): Int {
                val n = bytes.read()
                if (n >= 0) return n
                sent.countDown()
                check(stopped.await(3, TimeUnit.SECONDS))
                return -1
            }
            override fun close() { closed.countDown() }
        }
        private val stdin = object : ByteArrayOutputStream() {
            override fun close() { stdinClosed.set(true); super.close() }
        }
        override fun getInputStream(): InputStream = pipe
        override fun getErrorStream() = ByteArrayInputStream(byteArrayOf())
        override fun getOutputStream() = stdin
        override fun destroy() { stopped.countDown() }
        override fun waitFor(): Int { stopped.await(); return 0 }
        override fun exitValue() = if (stopped.count == 0L) 0 else throw IllegalThreadStateException()
    }

    @Test fun cancelStopsLoginAndClosesBothPipes() {
        val fake = WaitingChild()
        val attempt = LiveAttempt(Operation.LOGIN, File("/private")) { builder ->
            assertEquals("login", builder.command()[2])
            assertEquals(ProcessBuilder.Redirect.PIPE, builder.redirectOutput())
            assertEquals(File("/dev/null"), builder.redirectError().file())
            fake
        }
        val count = AtomicInteger()
        val job = Thread {
            attempt.run { reply ->
                assertTrue(reply is Reply.Challenge)
                (reply as Reply.Challenge).erase()
                count.incrementAndGet()
            }
        }
        job.start()
        assertTrue(fake.sent.await(2, TimeUnit.SECONDS))
        attempt.cancel()
        attempt.cancel()
        assertTrue(fake.stopped.await(2, TimeUnit.SECONDS))
        assertTrue(fake.closed.await(2, TimeUnit.SECONDS))
        job.join(2000)
        assertFalse(job.isAlive)
        assertTrue(fake.stdinClosed.get())
        assertEquals(1, count.get())
    }

    @Test fun cancelBeforeOrDuringStartupCannotLeakAChallenge() {
        val fake = WaitingChild()
        val early = LiveAttempt(Operation.LOGIN, File("/private")) { fail("Unexpected launch"); fake }
        early.cancel()
        early.run { fail("Unexpected reply") }
        lateinit var during: LiveAttempt
        during = LiveAttempt(Operation.LOGIN, File("/private")) { during.cancel(); fake }
        during.run { fail("Unexpected reply") }
        assertTrue(fake.closed.await(2, TimeUnit.SECONDS))
        assertTrue(fake.stdinClosed.get())
    }
}
