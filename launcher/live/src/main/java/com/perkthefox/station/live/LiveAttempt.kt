package com.perkthefox.station.live

import java.io.File
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/** One private child, under the calling application's UID. Never invoke a shell. */
internal class LiveAttempt(
    val operation: Operation,
    private val directory: File,
    private val launch: (ProcessBuilder) -> Process = { it.start() }
) {
    private val cancelled = AtomicBoolean()
    private val process = AtomicReference<Process?>()

    // Runs on the serial I/O worker. A cancellation concurrent with start()
    // is checked again after the Process handle becomes visible.
    fun run(deliver: (Reply) -> Unit) {
        if (cancelled.get()) return
        val reply = try {
            val builder = ProcessBuilder(LiveProtocol.command(operation, directory))
                .directory(directory)
                .redirectError(ProcessBuilder.Redirect.to(File("/dev/null")))
            val p = launch(builder)
            process.set(p)
            if (cancelled.get()) return
            val result = LiveProtocol.read(p.inputStream, operation, deliver)
            if (result === Reply.Failed || !p.waitFor(2, TimeUnit.SECONDS) || p.exitValue() != 0)
                Reply.Failed else result
        } catch (_: Exception) {
            Reply.Failed
        } finally {
            process.getAndSet(null)?.let(::terminate)
        }
        if (!cancelled.get()) deliver(reply)
    }

    fun cancel() {
        cancelled.set(true)
        val p = process.getAndSet(null) ?: return
        // Process input may be blocked in read(). Never join it on the UI thread.
        Thread({ terminate(p) }, "LiveLoginStop").start()
    }

    private fun terminate(p: Process) {
        runCatching { p.outputStream.close() }
        runCatching { p.destroy() }
        if (!runCatching { p.waitFor(1200, TimeUnit.MILLISECONDS) }.getOrDefault(false))
            runCatching { p.destroyForcibly() }
        runCatching { p.inputStream.close() }
        runCatching { p.errorStream.close() }
    }
}
