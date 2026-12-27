package com.openstation.launcher

import android.animation.ValueAnimator
import android.view.View
import android.view.ViewGroup
import android.view.animation.PathInterpolator
import android.widget.FrameLayout

/** All movement is interruptible. The D-pad operates on live views immediately. */
internal class HomeMotion(private val scale: TVScale) {
    private val glide = PathInterpolator(0.20f, 0.78f, 0.20f, 1f)
    private val leave = PathInterpolator(0.38f, 0f, 0.80f, 0.68f)
    private fun px(value: Int) = scale.px(value).toFloat()

    private fun View.towards(
        duration: Long, x: Float = 0f, y: Float = 0f, size: Float = 1f, opacity: Float = 1f,
        exiting: Boolean = false, finish: (() -> Unit)? = null
    ) {
        // Start from the interpolated position if another key arrives mid-flight.
        animate().cancel()
        if (duration == 0L || !ValueAnimator.areAnimatorsEnabled()) {
            translationX = x
            translationY = y
            scaleX = size
            scaleY = size
            alpha = opacity
            finish?.invoke()
            return
        }
        val transition = animate().setStartDelay(0).setDuration(duration)
            .setInterpolator(if (exiting) leave else glide)
            .translationX(x).translationY(y).scaleX(size).scaleY(size).alpha(opacity)
        if (finish != null) transition.withEndAction { finish() }
        transition.start()
    }

    fun returnHome(shelf: View) {
        if (!shelf.isLaidOut || !ValueAnimator.areAnimatorsEnabled()) return
        shelf.translationY = px(21)
        shelf.alpha = .75f
        shelf.towards(200)
    }

    fun liftForReply(view: View, offset: Int, smooth: Boolean, finish: (() -> Unit)? = null) {
        view.animate().cancel()
        view.alpha = 1f
        val y = -px(offset)
        if (!smooth || !ValueAnimator.areAnimatorsEnabled() || view.translationY == y) {
            view.translationY = y
            finish?.invoke()
            return
        }
        val transition = view.animate().setStartDelay(0).setDuration(if (offset > 0) 190L else 215L)
            .setInterpolator(glide).translationY(y)
        if (finish != null) transition.withEndAction { finish() }
        transition.start()
    }

    fun minute(time: View) {
        if (!ValueAnimator.areAnimatorsEnabled()) return
        time.alpha = .84f
        time.translationY = px(5)
        time.towards(165)
    }

    fun tile(tile: View, caption: View, focused: Boolean, immediate: Boolean = false) {
        val duration = if (immediate) 0L else if (focused) 190L else 155L
        tile.towards(duration, y = if (focused) -px(9) else 0f, size = if (focused) 1.055f else 1f)
        caption.towards(duration, y = if (focused) px(3) else 0f,
            size = if (focused) 1.035f else 1f, opacity = if (focused) 1f else 0.78f)
    }

    fun outline(view: View, left: Int, visible: Boolean, immediate: Boolean = false) {
        val x = px(left)
        val animate = !immediate && view.alpha != 0f
        if (!animate) view.translationX = x
        view.towards(if (immediate) 0 else if (!visible) 85 else 165, x = x,
            opacity = if (visible) 1f else 0f)
    }

    fun swap(tile: View, caption: View, offset: Float) {
        if (!ValueAnimator.areAnimatorsEnabled()) return
        for (view in listOf(tile, caption)) {
            view.translationX = offset
            view.animate().translationX(0f).setDuration(175).setInterpolator(glide).start()
        }
    }

    fun swapOutline(outline: View, target: Float, offset: Float) {
        if (!ValueAnimator.areAnimatorsEnabled()) return
        outline.translationX = target + offset
        outline.towards(175, x = target)
    }

    fun menuFocus(view: View, focused: Boolean) {
        view.towards(if (focused) 150 else 110, size = if (focused) 1f else 0.975f)
    }

    private fun disableTree(view: View) {
        view.isClickable = false
        view.isLongClickable = false
        if (view is ViewGroup) {
            view.descendantFocusability = ViewGroup.FOCUS_BLOCK_DESCENDANTS
            for (i in 0 until view.childCount) disableTree(view.getChildAt(i))
        }
    }

    // Keep at most one retiring child. It never receives focus or pointer events.
    private fun retire(host: FrameLayout, dx: Int, dy: Int) {
        while (host.childCount > 1) {
            host.getChildAt(0).animate().cancel()
            host.removeViewAt(0)
        }
        val previous = host.getChildAt(0) ?: return
        previous.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        disableTree(previous)
        previous.towards(120, x = px(dx), y = px(dy), opacity = 0f, size = 0.985f) {
            host.removeView(previous)
        }
    }

    fun page(host: FrameLayout, direction: Int): FrameLayout {
        if (direction == 0) host.removeAllViews() else retire(host, -direction * 96, 0)
        val page = FrameLayout(host.context).apply { clipChildren = false }
        host.addView(page, FrameLayout.LayoutParams(-1, -1))
        if (direction != 0) {
            page.alpha = .08f
            page.translationX = px(direction * 172)
            page.scaleX = .975f
            page.scaleY = .975f
            page.towards(225)
        }
        return page
    }

    fun showPanel(host: FrameLayout, newPanel: View, sectionChanged: Boolean, backwards: Boolean) {
        val opening = host.visibility != View.VISIBLE || host.alpha < 1f
        val direction = if (backwards) -1 else 1
        if (opening || !sectionChanged) host.removeAllViews() else retire(host, -36 * direction, 0)
        if (host.visibility != View.VISIBLE) host.alpha = 0f
        host.visibility = View.VISIBLE
        host.towards(if (opening) 170 else 0)
        if (opening || sectionChanged) {
            newPanel.translationX = if (opening) px(150) else px(62 * direction)
            newPanel.alpha = if (opening) 1f else 0f
            newPanel.towards(if (opening) 260 else 195)
        }
    }

    fun showWidget(host: FrameLayout, card: View) {
        val replacing = host.childCount > 0
        retire(host, 0, -26)
        if (host.visibility != View.VISIBLE) host.alpha = 0f
        host.visibility = View.VISIBLE
        host.towards(185)
        card.alpha = 0f
        card.scaleX = if (replacing) 0.99f else 0.952f
        card.scaleY = card.scaleX
        card.translationY = px(if (replacing) 35 else 58)
        card.towards(275)
    }

    fun revealBar(bar: View) {
        bar.pivotX = 0f
        bar.scaleX = 0f
        bar.towards(375)
    }

    fun revealHome(views: List<View>, visible: Boolean) {
        for (view in views) view.towards(if (visible) 215 else 135,
            opacity = if (visible) 1f else 0f, y = if (visible) 0f else px(10))
    }

    fun close(host: FrameLayout, drawer: Boolean) {
        val outgoing = host.getChildAt(host.childCount - 1)
        outgoing?.let(::disableTree)
        outgoing?.towards(160, x = if (drawer) px(94) else 0f, y = if (drawer) 0f else px(28),
            size = if (drawer) 1f else 0.975f, exiting = true)
        // Opening again cancels this callback, including on very fast Back → Menu.
        host.towards(150, opacity = 0f) {
            host.visibility = View.GONE
            host.removeAllViews()
        }
    }
}
