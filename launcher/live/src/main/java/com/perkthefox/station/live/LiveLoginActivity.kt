package com.perkthefox.station.live

import android.app.Activity
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.system.Os
import android.system.OsConstants
import android.os.Process
import android.view.KeyEvent
import android.view.View
import android.view.WindowManager
import com.perkthefox.station.live.VoiceTrial.Phase
import java.util.concurrent.Executors

class LiveLoginActivity : Activity() {
    private lateinit var screen: LiveScreen
    private lateinit var trial: VoiceTrial
    private val worker = Executors.newSingleThreadExecutor()
    private val ui = Handler(Looper.getMainLooper())
    private var current: LiveAttempt? = null
    private var generation = 0
    private var signedIn = false
    private var livePrimary = false
    private var confirming = false
    private var displayed = VoiceTrial.Snapshot()
    private var cancelFailed = false

    @Suppress("DEPRECATION")
    override fun onCreate(savedInstanceState: Bundle?) {
        window.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        super.onCreate(null)
        if (Build.VERSION.SDK_INT >= 33) setRecentsScreenshotEnabled(false)
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_FULLSCREEN or
            View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        trial = VoiceTrial(noBackupFilesDir) { file ->
            val info = Os.lstat(file.absolutePath)
            OsConstants.S_ISREG(info.st_mode) && info.st_mode and 0xfff == 0x180 &&
                info.st_uid == Process.myUid() && info.st_nlink == 1L
        }
        screen = LiveScreen(this)
        setContentView(screen)
    }

    override fun onResume() {
        super.onResume()
        begin(Operation.STATUS)
    }

    private fun reset() {
        generation++
        confirming = false
        displayed = VoiceTrial.Snapshot()
        cancelFailed = false
        screen.erase()
        ui.removeCallbacks(timeout)
        ui.removeCallbacks(checkTrial)
        current?.cancel()
        current = null
    }

    private fun leave() {
        reset()
        finish()
    }

    private val timeout = Runnable {
        val op = current?.operation ?: return@Runnable
        reset()
        showFailure(op)
    }

    private fun begin(op: Operation, enableAfterCheck: Boolean = false) {
        signedIn = false
        reset()
        val login = op == Operation.LOGIN
        screen.render(
            if (login) LiveText(R.string.starting_title, R.string.starting_text)
            else LiveText(R.string.check_title, R.string.check_text),
            R.string.cancel, ::leave
        )
        val attempt = LiveAttempt(op, noBackupFilesDir)
        current = attempt
        ui.postDelayed(timeout, if (login) 905_000L else 25_000L)
        worker.execute {
            // The local switch is independent of the account. Even a failed
            // status check must leave an explicit route back to Realtime.
            val preferred = trial.livePrimary()
            ui.post { if (current === attempt) livePrimary = preferred }
            attempt.run { reply ->
                val state = if (reply === Reply.SignedIn) trial.snapshot() else VoiceTrial.Snapshot()
                val posted = ui.post {
                    if (current !== attempt || isFinishing || isDestroyed) {
                        (reply as? Reply.Challenge)?.erase()
                        return@post
                    }
                    if (reply is Reply.Challenge) {
                        screen.render(LiveText(R.string.code_title, R.string.code_text), R.string.cancel, ::leave, code = reply)
                        return@post
                    }
                    current = null
                    signedIn = reply === Reply.SignedIn
                    ui.removeCallbacks(timeout)
                    when (reply) {
                        Reply.SignedIn -> if (enableAfterCheck) changePrimary(true) else showTrial(state)
                        Reply.SignedOut -> if (login) showFailure(op) else showSignIn()
                        else -> showFailure(op)
                    }
                }
                if (!posted) (reply as? Reply.Challenge)?.erase()
            }
        }
    }

    private fun showSignIn() = accountActions(R.string.welcome_title, R.string.welcome_text, Operation.LOGIN)

    private fun showFailure(op: Operation) = if (op == Operation.LOGIN) {
        accountActions(R.string.failed_title, R.string.failed_text, op)
    } else {
        accountActions(R.string.check_failed_title, R.string.check_failed_text, op)
    }

    private fun accountActions(title: Int, message: Int, op: Operation) {
        val label = if (op == Operation.LOGIN) R.string.sign_in else R.string.retry
        if (livePrimary) {
            screen.render(LiveText(title, R.string.recover_text), label, { begin(op) },
                R.string.use_realtime, { changePrimary(false) }, close = ::leave)
        } else {
            screen.render(LiveText(title, message), label, { begin(op) }, R.string.close, ::leave)
        }
    }

    private fun showReady(failed: Boolean = false, focusChoice: Boolean = false) {
        confirming = false
        val text = if (failed) LiveText(R.string.request_failed_title, R.string.request_failed_text)
            else LiveText.selection(livePrimary)
        screen.render(text, R.string.check_voice, { updateTrial(true) },
            if (livePrimary) R.string.use_realtime else R.string.choose_live,
            { if (livePrimary) changePrimary(false) else confirmLive() },
            close = ::leave, focusChoice = focusChoice)
    }

    private fun confirmLive() {
        if (!signedIn || isFinishing || isDestroyed) return
        confirming = true
        screen.render(LiveText(R.string.confirm_title, R.string.confirm_text,
            R.string.requirements, R.string.signed_in), R.string.use_live,
            { begin(Operation.STATUS, enableAfterCheck = true) },
            R.string.back, { showReady(focusChoice = true) })
    }

    private fun changePrimary(enable: Boolean) {
        if ((enable && !signedIn) || isFinishing || isDestroyed) return
        reset()
        val ticket = generation
        val verified = signedIn
        screen.render(LiveText(R.string.saving_title, R.string.check_text), R.string.close, ::leave)
        worker.execute {
            val ok = runCatching {
                trial.choosePrimary(enable, verified) { Os.chmod(it.absolutePath, 0x180) }
            }.isSuccess
            val selected = trial.livePrimary()
            ui.post {
                if (ticket != generation || isFinishing || isDestroyed) return@post
                livePrimary = selected
                if (!ok || selected != enable) {
                    screen.render(LiveText(R.string.switch_failed_title, R.string.switch_failed_text),
                        R.string.retry, { begin(Operation.STATUS) }, R.string.close, ::leave)
                } else if (signedIn) {
                    showReady(focusChoice = true)
                } else {
                    screen.render(LiveText(R.string.realtime_title, R.string.restored_text), R.string.close, ::leave,
                        R.string.sign_in, { begin(Operation.LOGIN) })
                }
            }
        }
    }

    @Suppress("DEPRECATION")
    @Deprecated("Compatibility callback for the Android TV remote")
    override fun onBackPressed() {
        if (confirming) showReady(focusChoice = true) else super.onBackPressed()
    }

    private fun showTrial(state: VoiceTrial.Snapshot) {
        if (state.phase == Phase.INACTIVE) {
            displayed = state
            showReady()
            return
        }
        if (state != displayed) {
            val text = LiveText.question(state, cancelFailed)
            if (displayed.phase == Phase.INACTIVE) {
                screen.render(text, R.string.close, ::leave, R.string.cancel, { updateTrial(false) })
            } else {
                // Keep focus on Cancel while updating the countdown and connection.
                screen.updateText(text)
            }
            displayed = state
        }
        ui.postDelayed(checkTrial, 300L)
    }

    // At most one read in flight, only on the visible one-question screen.
    private val checkTrial: Runnable = Runnable {
        val ticket = generation
        worker.execute {
            val state = trial.snapshot()
            ui.post {
                if (ticket != generation || !signedIn || isFinishing || isDestroyed) return@post
                showTrial(state)
            }
        }
    }

    private fun updateTrial(arm: Boolean) {
        if (!signedIn || isFinishing || isDestroyed) return
        reset()
        val ticket = generation
        screen.render(
            LiveText(if (arm) R.string.request_title else R.string.cancel_title, R.string.check_text),
            R.string.close, ::leave
        )
        // Closing the activity does not revoke a deliberate single-use request.
        worker.execute {
            val ok = try {
                if (arm) {
                    trial.create { Os.chmod(it.absolutePath, 0x180) } // 0600
                    true
                } else trial.cancel()
            } catch (_: Exception) {
                false
            }
            val state = if (arm || !ok) trial.snapshot() else VoiceTrial.Snapshot()
            ui.post {
                if (ticket != generation || !signedIn || isFinishing || isDestroyed) return@post
                cancelFailed = !arm && !ok
                if (arm && !ok) showReady(failed = true) else showTrial(state)
            }
        }
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount > 0 &&
            event.keyCode in intArrayOf(KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_BUTTON_A))
            return true
        return super.dispatchKeyEvent(event)
    }

    override fun onPause() {
        signedIn = false
        reset()
        super.onPause()
    }

    override fun onDestroy() {
        reset()
        worker.shutdown()
        super.onDestroy()
    }
}
