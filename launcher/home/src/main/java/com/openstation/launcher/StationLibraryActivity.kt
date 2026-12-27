package com.openstation.launcher

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.graphics.Rect
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.ViewConfiguration
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.TextView
import org.json.JSONObject
import java.io.FileDescriptor
import java.io.PrintWriter
import java.util.concurrent.Executors

internal enum class Sheet { STANDARD, DETAIL, PROGRESS, INSTALLED, ERROR }

internal object TvStyle {
    val background = 0xFF10141C.toInt()
    val surface = 0xFF1C2330.toInt()
    val secondary = 0xFFB7C0CF.toInt()
    val ice = 0xFF91D4FF.toInt()
    val warm = 0xFFF2CA8B.toInt()
    val quiet = 0xFF2A3849.toInt()
    val white = Color.WHITE
}

/** Small vector marks used by all native sections. No web pages or remote SVG. */
internal fun symbol(section: String, item: Item): Int = when (item.label) {
    "Моя волна" -> R.drawable.ic_wave
    "Мне нравится" -> R.drawable.ic_heart_filled
    "Предыдущий" -> R.drawable.ic_prev
    "Следующий" -> R.drawable.ic_next
    "Играть / пауза" -> R.drawable.ic_play
    "Не нравится" -> R.drawable.ic_dislike
    "Перемешать" -> R.drawable.ic_shuffle
    "Радио" -> R.drawable.ic_sp_antenna
    "Выход звука", "Громкость ТВ" -> R.drawable.ic_hw_speaker
    "Эквалайзер" -> R.drawable.ic_hw_eq
    "Подключить", "Bluetooth" -> R.drawable.ic_hw_bluetooth
    "Главный экран" -> R.drawable.ic_home
    "Пульт" -> R.drawable.ic_sp_dpad
    "Найти пульт" -> R.drawable.ic_search
    "Экран ТВ" -> R.drawable.ic_hw_tv
    "Забыть пульт" -> R.drawable.ic_sp_cross
    "Повторный поиск" -> R.drawable.ic_refresh
    "О станции" -> R.drawable.ic_hw_info
    else -> when (section) {
        "music" -> R.drawable.ic_sp_note
        "radio" -> R.drawable.ic_sp_antenna
        "settings" -> R.drawable.ic_hw_eq
        else -> R.drawable.ic_sp_folder
    }
}

internal data class Item(
    val label: String,
    val detail: String = "",
    val meta: String = "",
    val icon: ((ImageView) -> Unit)? = null,
    val private: Boolean = false,
    val alternate: (() -> Unit)? = null,
    val feature: Showcase = Showcase(),
    val home: HomeCell? = null,
    val packageId: String? = null,
    val click: () -> Unit
)

internal fun JSONObject?.success() = this != null && !optBoolean("httpError") &&
    optBoolean("ok", true) && (!has("error") || optString("error").isBlank())
internal fun JSONObject.rows(key: String): List<JSONObject> {
    val values = optJSONArray(key) ?: return emptyList()
    return (0 until values.length()).mapNotNull { values.optJSONObject(it) }
}

/** A native TV browser. Intents may select a screen but never invoke an action. */
class StationLibraryActivity : Activity() {
    internal val ui = Handler(Looper.getMainLooper())
    internal val io = Executors.newFixedThreadPool(3)
    internal val images = ScreenImages(ui, io)
    private val display = DisplayMonitor(ui, ::displayChanged)
    private val visibleResults = ArrayDeque<() -> Unit>()
    private var pendingSection: String? = null
    @Volatile internal var sleeping = false
        private set
    private var wasOnCard = false
    private var focusedAction = -1
    private var focusedTab = 0
    private var focusedCard = 0
    private val scale by lazy { TVScale(this) }
    private val motion by lazy { HomeMotion(scale) }
    private val shop by lazy { AppStore(this) }
    private val player by lazy { StationPlayer(this) }
    private val device by lazy { StationSettings(this) }
    private val house by lazy { HousePanel(this) }
    internal var adjustValue: ((Int) -> Unit)? = null
    private lateinit var root: FrameLayout
    private lateinit var sky: Atmosphere
    private var stage = Stage.LIST
    private var scene: LibraryStage? = null
    private var playback = Playback.empty
    private val tick = object : Runnable {
        override fun run() {
            if (isDestroyed || !foreground || !playback.running || stage != Stage.MUSIC) return
            scene?.tick(playback)
            ui.postDelayed(this, 500L)
        }
    }

    internal fun now(frame: Playback) {
        if (playback.running != frame.running || playback.title != frame.title ||
            playback.artist != frame.artist || playback.service != frame.service) voice.changed()
        playback = frame
        ui.removeCallbacks(tick)
        if (stage == Stage.MUSIC) {
            scene?.media(frame)
            if (foreground && frame.running) ui.postDelayed(tick, 500L)
        } else if (frame.loaded && section in setOf("radio", "music")) {
            notice(listOf(if (frame.running) "Сейчас играет" else "На паузе",
                frame.title, frame.artist).filter { it.isNotBlank() }.joinToString("   ·   "))
        }
    }
    private lateinit var title: TextView
    private lateinit var pageNo: TextView
    private lateinit var strip: FrameLayout
    private lateinit var grid: FrameLayout
    private lateinit var footer: TextView
    private lateinit var modal: FrameLayout
    private var tabs = emptyList<Item>()
    private var cards = emptyList<Item>()
    private val buttons = linkedMapOf<View, Item>()
    private val dialogButtons = linkedMapOf<View, Item>()
    private val voice = LibraryVoice((SystemClock.elapsedRealtime() % Int.MAX_VALUE).toInt() + 1)
    private var voicePage: LibraryPage? = null
    private var voiceMenu: LibraryPage? = null
    private var editor: EditText? = null
    private var showing = false
    private var liveReturnCard: Int? = null
    private var current = 0
    private var selected = 0
    private var tab = 0
    private var page = 0
    private var itemMode = false
    private var userBack: (() -> Unit)? = null
    private var afterDialog: (() -> Unit)? = null
    private var pressedButton: View? = null
    private var longPress = false
    private val hold = Runnable {
        val alternate = buttons[pressedButton]?.alternate
        if (!showing && pressedButton != null && currentFocus == pressedButton && alternate != null) {
            longPress = true
            alternate()
        }
    }

    private fun releaseKey() {
        ui.removeCallbacks(hold)
        pressedButton = null
    }
    private var previousSection: String? = null
    internal var section = ""
        private set
    internal var revision = 0
        private set
    internal var modalVersion = 0
        private set
    internal val dialogVisible get() = showing
    internal var foreground = false
        private set

    internal fun px(n: Int) = scale.px(n)
    internal fun <T : View> FrameLayout.place(view: T, x: Int, y: Int, w: Int, h: Int): T {
        addView(view, FrameLayout.LayoutParams(px(w), px(h)).apply { leftMargin = px(x); topMargin = px(y) })
        return view
    }

    internal fun surface(color: Int, radius: Int = 32) = GradientDrawable().apply {
        cornerRadius = px(radius).toFloat()
        setColor(color)
    }

    internal fun text(value: String, size: Int, color: Int = Color.WHITE, medium: Boolean = false, lines: Int = 1) =
        TextView(this).apply {
            text = value
            setTextColor(color)
            setTextSize(TypedValue.COMPLEX_UNIT_PX, px(size).toFloat())
            typeface = Typeface.create(if (medium) "sans-serif-medium" else "sans-serif", Typeface.NORMAL)
            includeFontPadding = false
            gravity = Gravity.CENTER_VERTICAL
            maxLines = lines
            ellipsize = TextUtils.TruncateAt.END
        }

    @Suppress("DEPRECATION")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
        root = FrameLayout(this).apply { clipChildren = false }
        sky = root.place(Atmosphere(this), 0, 0, 1920, 1080)
        title = root.place(text("", 51, medium = true).apply {
            letterSpacing = -.025f
            setAutoSizeTextTypeUniformWithConfiguration(px(32), px(51), px(2), TypedValue.COMPLEX_UNIT_PX)
        }, 105, 50, 474, 90)
        strip = root.place(FrameLayout(this).apply { clipChildren = false }, 584, 55, 1230, 83)
        grid = root.place(FrameLayout(this).apply { clipChildren = false }, 106, 170, 1708, 820)
        footer = root.place(text("", 29, TvStyle.secondary), 112, 988, 1496, 50)
        pageNo = root.place(text("", 29, TvStyle.secondary).apply {
            gravity = Gravity.CENTER_VERTICAL or Gravity.END
        }, 1610, 988, 204, 50)
        modal = root.place(FrameLayout(this).apply { visibility = View.GONE }, 0, 0, 1920, 1080)
        setContentView(root)
        liveReturnCard = savedInstanceState?.getInt("liveReturnCard", -1)?.takeIf { it >= 0 }
        pendingSection = if (liveReturnCard != null) "settings" else intent.getStringExtra("section") ?: "market"
    }

    override fun onSaveInstanceState(outState: Bundle) {
        liveReturnCard?.let { outState.putInt("liveReturnCard", it) }
        super.onSaveInstanceState(outState)
    }

    internal fun openLive() {
        if (!foreground || stage != Stage.STATION || showing || liveReturnCard != null) return
        // The package may have changed since the settings page was built.
        val target = LiveEntry.resolve(this)
        if (target == null) {
            restoreStationSettings()
            notice("GPT Live недоступен")
            return
        }
        liveReturnCard = selected
        runCatching { startActivity(target) }.onFailure {
            liveReturnCard = null
            notice("Не удалось открыть GPT Live")
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        liveReturnCard = null
        pendingSection = intent.getStringExtra("section") ?: "market"
        if (foreground) showRequestedSection()
    }

    private fun showRequestedSection() {
        val requested = pendingSection ?: return
        pendingSection = null
        openSection(requested)
    }

    override fun onResume() {
        super.onResume()
        display.resume()
    }

    private fun pauseUi() {
        voice.changed()
        foreground = false
        ui.removeCallbacks(tick)
        releaseKey()
        player.pause()
        if (section == "home") house.pause()
    }

    private fun displayChanged(on: Boolean) {
        if (!on) {
            if (sleeping) return
            sleeping = true
            // A sensitive action must be selected afresh after an HDMI interruption.
            if (section == "home" && showing) dismiss()
            pauseUi()
            images.pause()
            wasOnCard = itemMode
            focusedTab = current
            focusedCard = selected
            focusedAction = dialogButtons.keys.indexOf(currentFocus)
            root.visibility = View.INVISIBLE
            root.descendantFocusability = ViewGroup.FOCUS_BLOCK_DESCENDANTS
            root.clearFocus()
            freezeTransitions(root)
            // Cancellation can leave a retiring modal or a half-transparent incoming one.
            if (showing) {
                while (modal.childCount > 1) modal.removeViewAt(0)
                modal.resetTransition()
                modal.getChildAt(0)?.resetTransition()
            } else {
                modal.visibility = View.GONE
                modal.removeAllViews()
            }
            return
        }
        if (foreground) return
        foreground = true
        images.resume()
        val restore = sleeping
        sleeping = false
        if (restore) {
            root.descendantFocusability = ViewGroup.FOCUS_AFTER_DESCENDANTS
            root.visibility = View.VISIBLE
        }
        if (pendingSection != null) {
            showRequestedSection()
        } else {
            if (restore && tabs.isNotEmpty()) {
                // Recreate only the visible page, without restarting playback or the install.
                current = focusedTab.coerceIn(tabs.indices)
                selected = focusedCard.coerceIn(0, maxOf(0, cards.lastIndex))
                renderGrid(0)
                if (showing) (editor ?: dialogButtons.keys.elementAtOrNull(focusedAction.coerceAtLeast(0)))?.requestFocus()
                else if (!wasOnCard) {
                    itemMode = false
                    restoreFocus()
                }
            }
            if (section == "radio" || section == "music") player.resume()
            if (section == "home") house.resume()
        }
        restoreStationSettings()
        while (visibleResults.isNotEmpty()) visibleResults.removeFirst().invoke()
    }

    private fun restoreStationSettings() {
        val returning = liveReturnCard
        liveReturnCard = null
        if (stage != Stage.STATION || showing) return
        val changed = tabs.any { it.label == LiveEntry.LABEL } != (LiveEntry.resolve(this) != null)
        if (!changed && returning == null) return
        // Preserve the card beneath the header. Package installation or removal
        // while in Android settings can change the order of the buttons.
        val card = returning ?: selected
        val label = if (returning != null) LiveEntry.LABEL else tabs.getOrNull(current)?.label
        val onCard = returning == null && itemMode
        if (changed) device.settings()
        selected = card.coerceIn(0, cards.lastIndex.coerceAtLeast(0))
        cards.getOrNull(selected)?.let { scene?.select(it, selected) }
        current = tabs.indexOfFirst { it.label == label }.coerceAtLeast(0)
        itemMode = onCard
        restoreFocus()
    }

    internal fun whenVisible(action: () -> Unit) {
        if (isDestroyed || isFinishing) return
        if (foreground) action() else visibleResults.addLast(action)
    }

    override fun onPause() {
        display.pause()
        pauseUi()
        super.onPause()
    }

    override fun onDestroy() {
        display.close()
        visibleResults.clear()
        images.close()
        revision++
        modalVersion++
        ui.removeCallbacksAndMessages(null)
        io.shutdownNow()
        super.onDestroy()
    }

    internal fun openSection(name: String, remember: Boolean = false) {
        voicePage = null
        dismiss()
        if (section == "home") house.pause()
        previousSection = if (remember) section else null
        section = name
        cards = emptyList()
        page = 0
        when (name) {
            "market" -> shop.enter()
            "music" -> player.music()
            "radio" -> player.radio()
            "remote" -> device.remote()
            "home" -> house.enter()
            "settings" -> device.settings()
            else -> finish()
        }
    }

    /** Ignore stale background responses after moving to another collection. */
    internal fun <T> load(work: () -> T, done: (T) -> Unit) {
        val token = revision
        io.execute {
            val result = runCatching { work() }
            ui.post {
                if (token != revision || isDestroyed || isFinishing) return@post
                whenVisible {
                    if (token == revision) result.onSuccess(done).onFailure {
                        notice("Не удалось получить данные. Повторите попытку.")
                    }
                }
            }
        }
    }

    internal fun notice(message: String) {
        footer.text = message
    }

    internal fun houseFocus() =
        cards.getOrNull(selected)?.home?.identity to if (itemMode) -1 else current

    internal fun houseTab(index: Int) {
        current = index.coerceIn(tabs.indices)
        itemMode = false
        restoreFocus()
    }

    internal fun screen(
        header: String, actions: List<Item>, entries: List<Item>, hint: String,
        active: Int = 0, preferred: String? = null, back: (() -> Unit)? = null,
        presentation: Stage = Stage.LIST, publishedPage: LibraryPage? = null
    ) {
        require(actions.size in 1..6)
        stage = presentation
        voicePage = publishedPage ?: when (presentation) {
            Stage.SHOP -> LibraryPage.MARKET
            Stage.MUSIC -> LibraryPage.MUSIC
            Stage.STATION -> LibraryPage.SETTINGS
            Stage.REMOTE -> LibraryPage.REMOTE
            Stage.HOUSE -> LibraryPage.HOUSE
            Stage.RADIO -> LibraryPage.RADIO
            Stage.LIST -> null
        }
        sky.configure(stage)
        ui.removeCallbacks(tick)
        revision++
        title.text = header
        notice(hint)
        tabs = actions
        cards = entries
        tab = active.coerceIn(tabs.indices)
        selected = entries.indexOfFirst {
            (if (presentation == Stage.HOUSE) it.home?.identity else it.label) == preferred
        }.coerceAtLeast(0)
        page = selected / 6
        userBack = back
        buttons.clear()
        strip.removeAllViews()
        val controls = tabs.mapIndexed { i, item -> pill(item, i == tab, false) }
        val widths = controls.map { (it.paint.measureText(it.text.toString()) * 1920f /
            resources.displayMetrics.widthPixels).toInt() + 57 }
        val gap = 10
        val available = 1230 - (tabs.size - 1) * gap
        val factor = minOf(1f, available.toFloat() / widths.sum())
        var x = 1230 - widths.sumOf { (it * factor).toInt() } - (tabs.size - 1) * gap
        controls.forEachIndexed { index, control ->
            val w = (widths[index] * factor).toInt()
            buttons[control] = tabs[index]
            strip.place(control, x, 0, w, 82)
            x += w + gap
        }
        current = tab
        itemMode = entries.isNotEmpty()
        renderGrid(0)
        if (presentation == Stage.HOUSE) current = tab
    }

    // On touch-focusable TV controls Android can otherwise consume the first
    // tap to move focus. Keep click, long-press and cancellation with View.
    @Suppress("ClickableViewAccessibility")
    private fun View.focusOnDown() {
        setOnTouchListener { target, event ->
            if (event.actionMasked == MotionEvent.ACTION_DOWN && target.isEnabled && !target.isFocused)
                target.requestFocus()
            false
        }
    }

    private fun renderGrid(direction: Int) {
        voice.changed()
        buttons.keys.toList().drop(tabs.size).forEach { buttons.remove(it) }
        val host = motion.page(grid, direction)
        val preferred = selected
        val display = LibraryStage(this, host, stage, sky)
        scene = display
        cards.drop(page * 6).take(6).forEachIndexed { i, item ->
            val tile = FrameLayout(this).apply {
                isFocusableInTouchMode = true
                contentDescription = item.label
                setOnClickListener { item.click() }
                if (!item.private && item.home == null) focusOnDown()
                item.alternate?.let { alt -> setOnLongClickListener { alt(); true } }
            }
            buttons[tile] = item
            val paintFocus = display.placeButton(tile, item, i)
            tile.setOnFocusChangeListener { _, focused ->
                if (focused) voice.changed()
                if (focused && !showing) {
                    selected = page * 6 + i
                    itemMode = true
                    display.select(item, selected)
                }
                paintFocus(focused)
            }
        }
        cards.getOrNull(preferred)?.let { display.select(it, preferred) }
        if (stage == Stage.MUSIC) now(playback)
        val total = (cards.size + 5) / 6
        pageNo.text = if (total > 1) (page + 1).toString() + "  /  " + total else ""
        if (!showing) {
            selected = preferred
            itemMode = cards.isNotEmpty()
            restoreFocus()
        }
    }

    private fun pill(item: Item, marked: Boolean, dialog: Boolean): TextView {
        val base = if (dialog) TvStyle.quiet else if (marked) 0x18FFFFFF else Color.TRANSPARENT
        return text(item.label, if (dialog) 33 else 32, if (marked) TvStyle.white else TvStyle.secondary, true).apply {
            gravity = Gravity.CENTER
            setPadding(px(11), 0, px(11), 0)
            setAutoSizeTextTypeUniformWithConfiguration(px(26), px(33), px(1), TypedValue.COMPLEX_UNIT_PX)
            background = surface(base, 42)
            isFocusableInTouchMode = true
            setOnClickListener { item.click() }
            if (!item.private && (!dialog || voiceMenu?.menu?.contains(item.label) == true)) focusOnDown()
            setOnFocusChangeListener { v, focused ->
                if (focused) voice.changed()
                background = surface(if (focused) Color.WHITE else base, 42)
                setTextColor(if (focused) TvStyle.background else if (marked) TvStyle.white else TvStyle.secondary)
                if (focused && !dialog && !showing) {
                    current = buttons.keys.indexOf(v).coerceIn(tabs.indices)
                    itemMode = false
                }
                motion.menuFocus(v, focused)
            }
        }
    }

    private fun restoreFocus() {
        val i = if (itemMode && cards.isNotEmpty()) tabs.size + selected % 6 else current
        buttons.keys.elementAtOrNull(i)?.requestFocus()
    }

    internal fun dialog(
        heading: String, description: String, choices: List<Item>, private: Boolean = false,
        image: ((ImageView) -> Unit)? = null, onBack: (() -> Unit)? = null,
        sheet: Sheet = Sheet.STANDARD, tint: Int = TvStyle.ice,
        publishedMenu: LibraryPage? = null,
        custom: (FrameLayout.() -> Unit)? = null
    ) {
        require(choices.size in 1..4)
        modalVersion++
        showing = true
        voice.changed()
        voiceMenu = publishedMenu.takeUnless { private }
        adjustValue = null
        afterDialog = onBack
        editor = null
        dialogButtons.clear()
        val branded = sheet == Sheet.PROGRESS || sheet == Sheet.DETAIL || sheet == Sheet.INSTALLED
        val alert = sheet == Sheet.ERROR
        val compact = !branded && custom == null && description.length < 190
        val cardWidth = if (branded) 1450 else 1360
        val cardHeight = if (branded) 688 else if (compact) 536 else 736
        val card = FrameLayout(this).apply {
            isClickable = true
            clipToOutline = true
            background = GradientDrawable(GradientDrawable.Orientation.TL_BR, intArrayOf(
                if (alert) 0xFF432C2B.toInt() else if (branded) 0xFF253345.toInt() else 0xFF202C3E.toInt(),
                TvStyle.surface, 0xFF171D29.toInt()
            )).apply {
                cornerRadius = px(54).toFloat()
                setStroke(maxOf(1, px(1)), 0x30FFFFFF)
            }
        }
        modal.setBackgroundColor(0xD0070A12.toInt())
        motion.showWidget(modal, card)
        modal.place(card, (1920 - cardWidth) / 2, (1080 - cardHeight) / 2, cardWidth, cardHeight)
        if (branded) {
            val icon = card.place(FrameLayout(this), 20, 43, 416, 416)
            icon.place(LogoPlate(this).apply { tone(tint) }, 0, 0, 416, 416)
            if (image != null) {
                val logo = BoundedLogo(this)
                icon.addView(logo)
                image(logo)
            } else {
                icon.place(ImageView(this).apply {
                    setImageResource(R.drawable.ic_sp_download)
                    setColorFilter(Color.WHITE)
                }, 151, 151, 114, 114)
            }
            if (sheet == Sheet.INSTALLED) {
                card.place(ImageView(this).apply {
                    setImageResource(R.drawable.ic_sp_check)
                    background = surface(0xFF99F0CD.toInt(), 42)
                    setColorFilter(TvStyle.background)
                    setPadding(px(15), px(15), px(15), px(15))
                }, 311, 318, 84, 84)
            }
            val action = when (sheet) {
                Sheet.PROGRESS -> "УСТАНОВКА"
                Sheet.INSTALLED -> "УСТАНОВЛЕНО"
                else -> "О ПРИЛОЖЕНИИ"
            }
            card.place(text(action, 27, TvStyle.ice, true).apply { letterSpacing = .06f }, 465, 62, 880, 51)
            card.place(text(heading, 62, medium = true).apply {
                setAutoSizeTextTypeUniformWithConfiguration(px(38), px(62), px(2), TypedValue.COMPLEX_UNIT_PX)
            }, 462, 119, 923, 90)
            if (description.isNotBlank()) card.place(text(description, 34, TvStyle.secondary, lines = 6).apply {
                gravity = Gravity.TOP
                setLineSpacing(px(5).toFloat(), 1f)
            }, 465, 230, 900, 274)
        } else {
            if (alert) card.place(ImageView(this).apply {
                setImageResource(R.drawable.ic_sp_warn)
                setColorFilter(TvStyle.warm)
            }, 71, 66, 75, 75)
            val left = if (alert) 174 else 72
            card.place(text(heading, 55, medium = true).apply {
                setAutoSizeTextTypeUniformWithConfiguration(px(37), px(55), px(2), TypedValue.COMPLEX_UNIT_PX)
            }, left, 53, cardWidth - left - 72, 103)
            card.place(text(description, 36, TvStyle.secondary, lines = if (compact) 4 else 7).apply {
                gravity = Gravity.TOP
                setLineSpacing(px(7).toFloat(), 1f)
            }, 72, 170, cardWidth - 144, cardHeight - 328)
        }
        val gap = 20
        val width = minOf(460, (cardWidth - 144 - gap * (choices.size - 1)) / choices.size)
        val start = (cardWidth - width * choices.size - gap * (choices.size - 1)) / 2
        choices.forEachIndexed { index, choice ->
            val pill = pill(choice, true, true)
            card.place(pill, start + index * (width + gap), cardHeight - 147, width, 88)
            dialogButtons[pill] = choice
        }
        custom?.invoke(card)
        (editor ?: dialogButtons.keys.first()).requestFocus()
    }

    internal fun dismiss() {
        if (!showing) return
        voice.changed()
        voiceMenu = null
        modalVersion++
        val input = editor
        if (input != null) getSystemService(InputMethodManager::class.java).hideSoftInputFromWindow(input.windowToken, 0)
        editor = null
        adjustValue = null
        dialogButtons.clear()
        afterDialog = null
        motion.close(modal, false)
        showing = false
        restoreFocus()
    }

    internal fun doneButton() = Item("Готово") { dismiss() }

    internal fun problem(message: String, retry: (() -> Unit)? = null) {
        val actions = mutableListOf<Item>()
        if (retry != null) actions.add(Item("Повторить") { dismiss(); retry() })
        actions += doneButton()
        dialog("Не получилось", message, actions, sheet = Sheet.ERROR)
    }

    internal fun confirm(heading: String, body: String, action: String, onAccept: () -> Unit) {
        dialog(heading, body, listOf(Item("Отмена") { dismiss() }, Item(action) {
            dismiss()
            onAccept()
        }), private = true)
    }

    internal fun ask(heading: String, submit: String = "Найти", action: (String) -> Unit) {
        val field = EditText(this).apply {
            isSingleLine = true
            imeOptions = EditorInfo.IME_ACTION_DONE
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_PX, px(46).toFloat())
            setPadding(px(24), 0, px(24), 0)
            background = surface(TvStyle.quiet, 26)
        }
        val finishInput = {
            val value = field.text.toString().trim().take(240)
            if (value.isNotEmpty()) { dismiss(); action(value) } else field.requestFocus()
            Unit
        }
        field.setOnEditorActionListener { _, _, _ -> finishInput(); true }
        dialog(heading, "", listOf(Item(submit, click = finishInput), Item("Отмена") { dismiss() }), private = true) {
            place(field, 72, 258, 1216, 125)
            editor = field
            field.post { if (editor == field) getSystemService(InputMethodManager::class.java).showSoftInput(field, 0) }
        }
    }

    internal fun phone(heading: String, suffix: String = "", caption: String = "Откройте панель на телефоне") {
        dialog(heading, "Получаю адрес…", listOf(doneButton()), private = true)
        val stamp = modalVersion
        load({ StationApi.address() }) { address ->
            if (stamp != modalVersion) return@load
            if (address == null) return@load problem("Проверьте подключение станции к сети.")
            val url = address + suffix
            val bitmap = QrGenerator.generateBitmap(url, px(325))
            dialog(heading, "", listOf(doneButton()), private = true) {
                place(ImageView(this@StationLibraryActivity).apply {
                    background = surface(Color.WHITE, 28)
                    setImageBitmap(bitmap)
                    setPadding(px(22), px(22), px(22), px(22))
                }, 72, 179, 366, 366)
                place(text(caption, 39, lines = 3), 492, 208, 770, 170)
                place(text(url, 32, TvStyle.ice, lines = 2), 492, 393, 770, 126)
            }
        }
    }

    internal fun runAction(
        path: String, data: JSONObject = JSONObject(), done: String = "Готово", then: (() -> Unit)? = null
    ) {
        dismiss()
        notice("Выполняю…")
        load({ StationApi.post(path, data, 18000) }) { reply ->
            if (reply.success()) {
                notice(done)
                then?.invoke()
            } else {
                notice("Команда не выполнена")
                problem(when {
                    reply?.optBoolean("authRequired") == true -> "Войдите в сервис через панель управления на телефоне."
                    else -> "Станция не подтвердила команду. Проверьте подключение и доступ к сервису."
                })
            }
        }
    }

    private fun back() {
        when {
            showing -> {
                val callback = afterDialog
                dismiss()
                callback?.invoke()
            }
            userBack != null -> userBack?.invoke()
            previousSection != null -> openSection(previousSection!!)
            else -> {
                // Voice/ADB can start this activity in a task with no HOME below it.
                // Return to our explicit singleTask HOME, never the legacy task.
                startActivity(Intent(this, StationHomeActivity::class.java)
                    .setAction(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME)
                    .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP))
                finish()
            }
        }
    }

    private fun navigate(key: Int) {
        val left = key == KeyEvent.KEYCODE_DPAD_LEFT
        val right = key == KeyEvent.KEYCODE_DPAD_RIGHT
        val up = key == KeyEvent.KEYCODE_DPAD_UP
        val step = if (left || up) -1 else 1
        if (showing) {
            if (left || right) adjustValue?.let { it(step); return }
            if (currentFocus == editor) dialogButtons.keys.firstOrNull()?.requestFocus()
            else if (up && editor != null) editor?.requestFocus()
            else dialogButtons.keys.elementAtOrNull(dialogButtons.keys.indexOf(currentFocus) + step)?.requestFocus()
            return
        }
        if (!itemMode) {
            if (left || right) buttons.keys.elementAtOrNull((current + step).coerceIn(tabs.indices))?.requestFocus()
            else if (!up && cards.isNotEmpty()) { itemMode = true; restoreFocus() }
            return
        }
        val columns = when (stage) {
            Stage.SHOP -> 6
            Stage.MUSIC -> 3
            Stage.LIST, Stage.HOUSE -> 2
            else -> 1
        }
        if (up && selected % 6 < columns && (page == 0 || stage == Stage.SHOP || stage == Stage.HOUSE)) {
            itemMode = false
            restoreFocus()
            return
        }
        val distance = when {
            columns == 1 && (left || right) -> 6
            left || right -> 1
            else -> columns
        }
        val next = (selected + distance * step).coerceIn(cards.indices)
        if (next == selected) return
        selected = next
        val previous = page
        page = selected / 6
        if (previous != page) renderGrid(page.compareTo(previous)) else restoreFocus()
    }

    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        if (foreground) back()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val key = event.keyCode
        if (!foreground && (key in KeyEvent.KEYCODE_DPAD_UP..KeyEvent.KEYCODE_DPAD_CENTER ||
            key == KeyEvent.KEYCODE_ENTER || key == KeyEvent.KEYCODE_MENU || key == KeyEvent.KEYCODE_BACK)) return true
        if (key == KeyEvent.KEYCODE_BACK || key == KeyEvent.KEYCODE_ESCAPE) {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                releaseKey()
                back()
            }
            return true
        }
        if (editor != null && currentFocus == editor && key != KeyEvent.KEYCODE_DPAD_DOWN)
            return super.dispatchKeyEvent(event)
        if (key in KeyEvent.KEYCODE_DPAD_UP..KeyEvent.KEYCODE_DPAD_RIGHT) {
            if (event.action == KeyEvent.ACTION_DOWN) {
                releaseKey()
                navigate(key)
            }
            return true
        }
        if (key == KeyEvent.KEYCODE_DPAD_CENTER || key == KeyEvent.KEYCODE_ENTER ||
            key == KeyEvent.KEYCODE_NUMPAD_ENTER || key == KeyEvent.KEYCODE_BUTTON_A) {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                releaseKey()
                pressedButton = currentFocus
                longPress = false
                if (!showing && buttons[pressedButton]?.alternate != null)
                    ui.postDelayed(hold, ViewConfiguration.getLongPressTimeout().toLong())
            } else if (event.action == KeyEvent.ACTION_UP) {
                val target = pressedButton
                releaseKey()
                if (!event.isCanceled && !longPress && currentFocus == target)
                    (if (showing) dialogButtons else buttons)[target]?.click?.invoke()
            }
            return true
        }
        if (key == KeyEvent.KEYCODE_MENU && section == "market") {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0 && !showing) shop.options()
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dump(prefix: String, fd: FileDescriptor?, writer: PrintWriter, args: Array<String>?) {
        if (args?.contains("--station-home-json") != true) {
            super.dump(prefix, fd, writer, args)
            return
        }
        writer.println("STATION_HOME_JSON:" + voiceSnapshot())
    }

    /** Publish only current registered controls. A focusable retiring page, an
     * input sheet or an unfocused activity must never expose the views below. */
    private fun voiceSnapshot(): JSONObject {
        val restricted = voice.snapshot(null, showing, emptyList())
        if (!foreground || sleeping || !hasWindowFocus() || isFinishing || isDestroyed ||
            !::root.isInitialized || !root.isShown || editor != null || pendingSection != null ||
            showing != (modal.visibility == View.VISIBLE)) return restricted
        val destination = (if (showing) voiceMenu else voicePage) ?: return restricted
        val controls = if (showing) dialogButtons else buttons
        val hiddenApps = if (destination == LibraryPage.MARKET)
            getSharedPreferences("station_home", MODE_PRIVATE).getStringSet("hidden", emptySet()).orEmpty()
        else emptySet()
        val bounds = Rect()
        val rows = mutableListOf<LibraryButton>()
        for ((view, item) in controls) {
            if (item.private || item.home != null || item.packageId in hiddenApps ||
                !view.isShown || !view.isClickable || !view.isLaidOut || view.alpha <= 0f) continue
            // Page transitions move controls until the incoming container settles.
            var parent = view.parent as? View
            while (parent != null && parent !== root) {
                if (parent.alpha < 1f || parent.translationX != 0f || parent.translationY != 0f)
                    return restricted
                parent = parent.parent as? View
            }
            if (parent !== root || !view.getGlobalVisibleRect(bounds) || bounds.isEmpty) continue
            val isTab = view.parent === strip
            val displayed = if (view is TextView) view.text else view.contentDescription
            if (displayed?.toString() != item.label) continue
            rows.add(LibraryButton(item.label, isTab, view.isFocused, view.isEnabled,
                bounds.left, bounds.top, bounds.right, bounds.bottom))
        }
        return voice.snapshot(destination, showing, rows)
    }

    @Deprecated("Legacy picker supported on the station")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (requestCode == AppStore.PICK_APK && resultCode == RESULT_OK) data?.data?.let { shop.document(it) }
        else super.onActivityResult(requestCode, resultCode, data)
    }
}
