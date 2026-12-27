package com.openstation.launcher

import android.app.ActivityOptions
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.app.Activity
import android.content.*
import android.content.pm.ApplicationInfo
import android.graphics.Color
import android.graphics.Rect
import java.io.FileDescriptor
import java.io.PrintWriter
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.*
import android.text.TextUtils
import android.util.TypedValue
import android.view.*
import android.widget.*
import org.json.JSONArray
import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.*
import java.util.concurrent.Executors

class StationHomeActivity : Activity() {
    private val ui = Handler(Looper.getMainLooper())
    private val io = Executors.newFixedThreadPool(3)
    private val prefs by lazy { getSharedPreferences("station_home", MODE_PRIVATE) }
    private val scale by lazy { TVScale(this) }
    private val shelf = Shelf()
    private val motion by lazy { HomeMotion(scale) }
    private val replySpace = ReplySpace()
    private var replyReceiverActive = false
    private var shifting = false
    private val pageMarkers = mutableListOf<View>()
    private var renderedPage = 0
    private var suppressFocus = false
    private val tiles = mutableListOf<ShelfArtwork>()
    private var apps: Map<String, HomeApp> = emptyMap()
    private var generation = 0
    private var catalogueVersion = 0
    private var daemonOffline = false
    @Volatile private var active = false
    private val display = DisplayMonitor(ui, ::displayChanged)
    private var sleeping = false
    private var restoreGear = false
    private var restoreHouse = false
    private var returnHouse = false
    private var restorePackage: String? = null
    private var pendingHome = true
    private val widgetCheck = Runnable { pollWidget(generation) }
    private var arranging = false
    private var holdFired = false
    private var pendingKey = 0
    private var weather: Weather? = null
    private var currentWidget: HomeWidget? = null
    private var widgetDeadline = 0L
    private val cardVisibility = CardVisibility()
    private var checkedWidget = false
    private var pendingShown = false
    private var glanceLayout = WidgetLayout(emptyList())
    private var compact = true
    private var glance: GlanceData? = null
    private var glanceToken = 0
    private var restoreGlance: Glance? = null
    private var restoreEditor = false
    private var editing: Glance? = null
    private var widgetParent = ""
    private var widgetsFromMain = false
    private val glanceTiles = linkedMapOf<Glance, GlanceTile>()
    private lateinit var editor: ImageView
    private var menuLabels = emptyList<String>()
    private var voiceRevision = (SystemClock.elapsedRealtime() % Int.MAX_VALUE).toInt()
    private fun changed() {
        voiceRevision = if (voiceRevision == Int.MAX_VALUE) 1 else voiceRevision + 1
    }
    private val focusedGlance get() = glanceTiles.entries.firstOrNull { it.value.hasFocus() }?.key
    private val controls get() = listOf(editor, houseButton, settings)
    private val surfaces get() = listOf(clock, date, conditions, row, heading, editor, houseButton, settings)
    private var cover: Bitmap? = null
    private var leaving = false
    private var artworkChanged = true
    private val clockFormat = SimpleDateFormat("HH:mm", Locale("ru"))
    private val dateFormat = SimpleDateFormat("EEEE, d MMMM", Locale("ru"))
    private lateinit var root: FrameLayout
    private lateinit var backdrop: HomeBackdrop
    private lateinit var clock: TextView
    private lateinit var date: TextView
    private lateinit var conditions: FrameLayout
    private lateinit var settings: ImageView
    private lateinit var houseButton: ImageView
    private lateinit var heading: TextView
    private lateinit var row: FrameLayout
    private lateinit var panel: FrameLayout
    private lateinit var widget: FrameLayout
    private var menu = ""
    private var menuIndex = 0
    private var menuRows = listOf<View>()
    private var message: Toast? = null
    private val ru = Locale("ru", "RU")
    private val wallNames = listOf("Сумерки", "Альпы", "Северное сияние")
    private val walls = listOf(R.drawable.wall_desert_dusk, R.drawable.wall_alpine_twilight, R.drawable.wall_aurora_lagoon)
    private val wall get() = prefs.getInt("wall", 0).coerceIn(walls.indices)
    private val classic = "com.openstation.launcher"
    private val light = 0xFFE9EFF4.toInt()
    private val muted = TvStyle.secondary
    private val accent = TvStyle.warm

    private fun px(n: Int) = scale.px(n)
    private fun <T : View> FrameLayout.place(view: T, x: Int, y: Int, w: Int, h: Int): T {
        addView(view, FrameLayout.LayoutParams(px(w), px(h)).apply { leftMargin = px(x); topMargin = px(y) })
        return view
    }

    private fun rounded(color: Int, radius: Int) = GradientDrawable().apply {
        cornerRadius = px(radius).toFloat()
        setColor(color)
    }

    private fun label(value: String, size: Int, face: String = "sans-serif", tint: Int = Color.WHITE) =
        TextView(this).apply {
            text = value
            setTextColor(tint)
            setTextSize(TypedValue.COMPLEX_UNIT_PX, px(size).toFloat())
            typeface = Typeface.create(face, Typeface.NORMAL)
            includeFontPadding = false
            gravity = Gravity.CENTER_VERTICAL
            isSingleLine = true
            ellipsize = TextUtils.TruncateAt.END
        }

    private fun notifyUser(text: String) {
        message?.cancel()
        message = Toast.makeText(this, text, Toast.LENGTH_SHORT).also { it.show() }
    }

    @Suppress("DEPRECATION")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
        root = FrameLayout(this).apply { clipChildren = false; setBackgroundColor(0xFF0A0D14.toInt()) }
        backdrop = root.place(HomeBackdrop(this, io), 0, 0, 1920, 1080)
        root.place(Scrim(this), 0, 0, 1920, 1080)
        clock = root.place(label("", 182, "sans-serif-light").apply {
            fontFeatureSettings = "tnum"
            letterSpacing = -0.035f
            setShadowLayer(px(14).toFloat(), 0f, px(3).toFloat(), 0x48000000)
        }, 92, 63, 675, 201)
        date = root.place(label("", 41, tint = light), 110, 269, 876, 64)
        glanceLayout = WidgetLayout.read(prefs.getString("glanceOrder", null), prefs.getBoolean("weather", true))
        compact = prefs.getBoolean("hideInactive", true)
        conditions = root.place(FrameLayout(this).apply { clipChildren = false }, 100, 377, 1720, 154)
        heading = root.place(label("", 39, "sans-serif-medium").apply {
            visibility = View.GONE
        }, 110, 603, 1450, 72)
        row = root.place(FrameLayout(this).apply { clipChildren = false }, 100, 704, 1720, 355)
        fun action(id: Int, name: String, x: Int, click: () -> Unit) = root.place(ImageView(this).apply {
            setImageResource(id)
            setPadding(px(21), px(21), px(21), px(21))
            contentDescription = name
            isFocusableInTouchMode = true
            focusOnTouch()
            setColorFilter(Color.WHITE)
            background = rounded(0x44111B2B, 46)
            setOnClickListener { click() }
            setOnFocusChangeListener { _, focused ->
                setColorFilter(if (focused) TvStyle.background else Color.WHITE)
                background = rounded(if (focused) Color.WHITE else 0x44111B2B, 46)
                if (active) {
                    val size = if (focused) 1.08f else 1f
                    animate().cancel()
                    animate().scaleX(size).scaleY(size).rotation(if (focused && id == R.drawable.ic_settings) 26f else 0f)
                        .setDuration(150).start()
                }
            }
        }, x, 93, 91, 91)
        editor = action(R.drawable.ic_widgets, "Виджеты", 1510) { showWidgets() }
        houseButton = action(R.drawable.ic_home, "Дом", 1619) {
            returnHouse = true
            openSection("home")
        }
        settings = action(R.drawable.ic_settings, "Настройки", 1728) { showMenuForGear() }
        root.viewTreeObserver.addOnGlobalFocusChangeListener { _, _ -> changed() }
        widget = root.place(FrameLayout(this).apply { visibility = View.GONE }, 0, 0, 1920, 1080)
        panel = root.place(FrameLayout(this).apply { visibility = View.GONE }, 0, 0, 1920, 1080)
        setContentView(root)
    }

    /** Scoped voice navigation. Do not traverse or serialize arbitrary view hierarchies. */
    override fun dump(prefix: String, fd: FileDescriptor?, writer: PrintWriter, args: Array<String>?) {
        if (args?.contains("--station-home-json") != true) {
            super.dump(prefix, fd, writer, args)
            return
        }
        val restricted = JSONObject().put("private", true).put("imageAllowed", false)
        val displayed = currentWidget
        val safeMenu = menu in listOf("main", "widgets", "widgetEdit", "widgetReplace")
        val result = when {
            !active || !hasWindowFocus() || isFinishing || isDestroyed || arranging || suppressFocus ||
                (menu.isNotEmpty() && !safeMenu) -> restricted
            safeMenu -> snapshot(if (menu == "main") "settings" else "widgets", true)
            panel.visibility == View.VISIBLE -> restricted
            displayed != null || widget.visibility == View.VISIBLE -> {
                if (displayed != null && isVisibleCard(displayed.id)) restricted.put("widgetId", displayed.id)
                restricted
            }
            else -> snapshot("home", false)
        }
        writer.println("STATION_HOME_JSON:$result")
    }

    private fun snapshot(screen: String, drawer: Boolean): JSONObject {
        // Preserve the HOME identity while moving. The daemon uses it to select the
        // reply surface, so reporting a private screen here could toggle the reply.
        if (!drawer && shifting) return JSONObject().put("private", false).put("imageAllowed", false)
            .put("screen", screen).put("revision", voiceRevision).put("items", JSONArray())
        // Never publish tap targets mid-transition. Both the outgoing and
        // incoming page can briefly be drawn on the same part of the screen.
        val host = if (drawer) panel else row
        val page = host.getChildAt(0)
        if (host.childCount != 1 || page == null || page.translationX != 0f || page.alpha < 1f ||
            (!drawer && glanceTiles.values.any { it.translationX != 0f })) {
            return JSONObject().put("private", true).put("imageAllowed", false)
        }
        val buttons = JSONArray()
        val bounds = Rect()
        fun append(view: View, title: String, role: String, available: Boolean = true) {
            if (!view.isShown || view.alpha <= 0f || !view.isClickable ||
                !view.getGlobalVisibleRect(bounds) || bounds.isEmpty || bounds.height() < view.height / 2) return
            val name = actionLabel(title)
            if (name.isBlank() || "://" in name || "@" in name) return
            buttons.put(JSONObject().put("label", name).put("role", role)
                .put("focused", view.isFocused).put("enabled", available && view.isEnabled)
                .put("x", bounds.centerX()).put("y", bounds.centerY())
                .put("bounds", JSONArray().put(bounds.left).put(bounds.top).put(bounds.right).put(bounds.bottom)))
        }
        if (drawer) {
            for ((i, view) in menuRows.withIndex()) append(view, menuLabels.getOrNull(i).orEmpty(), "menu")
        } else {
            val hiddenApps = hidden()
            val currentPage = shelf.visible
            if (row.alpha > 0f && row.isShown) {
                for ((i, tile) in tiles.withIndex()) {
                    val id = currentPage.getOrNull(i) ?: continue
                    if (id in hiddenApps) continue
                    val app = apps[id] ?: continue
                    if (app.title == tile.contentDescription?.toString())
                        append(tile, app.title, "app", !commandBusy || id !in setOf("music", "radio", "market"))
                }
            }
            // Only static, app-owned names. Never export alarm times, music, weather or calendar data.
            for ((kind, tile) in glanceTiles) append(tile, "Виджет «" + kind.title + "»", "widget")
            for (button in controls) append(button, button.contentDescription.toString(), "button")
        }
        // A public action tree can still be on top of personal data. Only a stable, clean HOME
        // or the switch list may enter an explicitly requested screenshot. Detail sheets stay private.
        val safePanel = if (drawer) {
            menu == "widgets" && panel.childCount == 1 && panel.alpha == 1f && panel.getChildAt(0).alpha == 1f
        } else menu.isEmpty() && panel.visibility == View.GONE
        val imageAllowed = !shifting && !replySpace.visible && safePanel &&
            currentWidget == null && widget.visibility == View.GONE &&
            row.childCount == 1 && tiles.size == shelf.visible.size &&
            shelf.visible.all { id ->
                val label = apps[id]?.title.orEmpty()
                id !in hidden() && label.isNotBlank() && "@" !in label && "://" !in label
            } && shareableGlances(glanceTiles.values.map { it.content }, weather)
        return JSONObject().put("private", false).put("imageAllowed", imageAllowed).put("screen", screen)
            .put("revision", voiceRevision).put("items", buttons)
    }

    private val clockTick = object : Runnable {
        override fun run() {
            if (!active) return
            renderClock()
            renderGlances()
            ui.postDelayed(this, 60_100 - System.currentTimeMillis() % 60_000)
        }
    }

    private fun renderClock() {
        val now = Date()
        clock.visibility = if (prefs.getBoolean("clock", true)) View.VISIBLE else View.GONE
        date.visibility = clock.visibility
        val top = px(if (clock.visibility == View.VISIBLE) 377 else 244)
        val params = conditions.layoutParams as FrameLayout.LayoutParams
        if (params.topMargin != top) {
            params.topMargin = top
            conditions.layoutParams = params
        }
        val zone = TimeZone.getDefault()
        clockFormat.timeZone = zone
        dateFormat.timeZone = zone
        val time = clockFormat.format(now)
        val day = dateFormat.format(now).replaceFirstChar { it.uppercase() }
        if (clock.text != time) {
            val animate = clock.text.isNotEmpty() && currentWidget == null && menu.isEmpty()
            clock.text = time
            if (animate) motion.minute(clock)
        }
        if (date.text != day) date.text = day
    }

    private val countdown = Runnable { renderGlances() }
    private val refreshGlance = Runnable { pollGlance() }

    private fun renderGlances() {
        ui.removeCallbacks(countdown)
        if (!active || currentWidget != null) return
        val elapsed = SystemClock.elapsedRealtime()
        val values = glanceContents(glanceLayout, weather, glance, compact, System.currentTimeMillis(), elapsed)
        val previouslyFocused = focusedGlance
        val prior = glanceTiles.toMutableMap()
        if (prior.keys.toList() != values.map { it.kind }) changed()
        glanceTiles.clear()
        var x = 0
        for (value in values) {
            val kind = value.kind
            val tile = prior.remove(kind) ?: GlanceTile(this, value, scale).also { view ->
                view.setOnClickListener { editGlance(kind) }
                conditions.place(view, x, 0, kind.width, 154)
                if (conditions.isLaidOut) motion.returnHome(view)
            }
            if (tile.content != value && !(tile.content.code == "timer" && value.code == "timer")) changed()
            tile.bind(value)
            val layout = tile.layoutParams as FrameLayout.LayoutParams
            if (layout.leftMargin != px(x)) {
                val difference = layout.leftMargin - px(x)
                layout.leftMargin = px(x)
                tile.layoutParams = layout
                if (tile.isLaidOut) {
                    tile.translationX += difference
                    tile.animate().translationX(0f).setDuration(215L).start()
                }
            }
            glanceTiles[kind] = tile
            x += kind.width + 22
        }
        prior.values.forEach { conditions.removeView(it) }
        if (previouslyFocused != null && previouslyFocused !in glanceTiles && menu.isEmpty()) editor.requestFocus()
        if (values.any { it.code == "timer" }) {
            val remaining = (glance?.timerEnd ?: elapsed) - elapsed
            ui.postDelayed(countdown, (remaining - 1).coerceAtLeast(0L) % 1000L + 10L)
        }
    }

    private fun pollGlance() {
        ui.removeCallbacks(refreshGlance)
        val token = ++glanceToken
        if (!active || currentWidget != null || glanceLayout.order.none { it == Glance.PLAYER || it == Glance.ALERT }) return
        io.execute {
            if (!active) return@execute
            val raw = runCatching { StationApi.get("tv/glance", 2500) }.getOrNull()
            ui.post {
                if (!active || token != glanceToken || isDestroyed || currentWidget != null) return@post
                val next = GlanceData.read(raw, SystemClock.elapsedRealtime(), glance)
                if (next != glance) {
                    glance = next
                    renderGlances()
                }
                ui.postDelayed(refreshGlance, if (next == null) 30_000L else 8_000L)
            }
        }
    }

    private fun stopGlance() {
        ++glanceToken
        ui.removeCallbacks(refreshGlance)
        ui.removeCallbacks(countdown)
    }

    private val weatherTick = object : Runnable {
        override fun run() {
            if (!active || Glance.WEATHER !in glanceLayout.order) return
            val now = System.currentTimeMillis()
            val interval = 30 * 60_000L
            val age = now - prefs.getLong("weatherRequest", 0)
            if (age in 0 until interval) {
                ui.postDelayed(this, interval - age + 500)
                return
            }
            prefs.edit().putLong("weatherRequest", now).apply()
            io.execute {
                val result = StationApi.weather()
                val reported = result?.let(Weather::read)
                if (reported != null) prefs.edit().putString("weatherData", result.toString())
                    .putLong("weatherStamp", now).apply()
                ui.post {
                    if (!isDestroyed && active) {
                        if (reported != null || now - prefs.getLong("weatherStamp", 0) > interval * 3)
                            weather = reported
                        renderGlances()
                    }
                }
            }
            ui.postDelayed(this, interval)
        }
    }

    private fun refreshWeather() {
        ui.removeCallbacks(weatherTick)
        val last = prefs.getLong("weatherStamp", 0L)
        weather = if (System.currentTimeMillis() - last in 0L..5_400_000L) {
            runCatching { Weather.read(JSONObject(prefs.getString("weatherData", "") ?: "")) }.getOrNull()
        } else null
        renderGlances()
        ui.post(weatherTick)
    }

    override fun onResume() {
        super.onResume()
        val filter = IntentFilter().apply {
            addAction(Intent.ACTION_PACKAGE_ADDED)
            addAction(Intent.ACTION_PACKAGE_REMOVED)
            addAction(Intent.ACTION_PACKAGE_CHANGED)
            addDataScheme("package")
        }
        // These are protected system broadcasts on the station.
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(packagesChanged, filter, RECEIVER_NOT_EXPORTED)
        else registerReceiver(packagesChanged, filter)
        display.resume()
    }

    private val expireReply = object : Runnable {
        override fun run() {
            if (!active || !replySpace.visible) return
            val delay = replySpace.remaining(SystemClock.uptimeMillis())
            if (delay > 0) ui.postDelayed(this, delay) else reserveReply(false)
        }
    }

    private val replyReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (!active || !replyReceiverActive || intent.action != ReplySpace.ACTION ||
                intent.getPackage() != packageName || !intent.hasExtra("visible")) return
            val show = intent.getBooleanExtra("visible", false)
            if (show && (currentWidget != null || menu.isNotEmpty() || arranging)) return
            reserveReply(show)
        }
    }

    private fun listenForReply() {
        if (replyReceiverActive) return
        val filter = IntentFilter(ReplySpace.ACTION)
        // The overlay runs under a different UID. Require our signature permission
        // on Android 9 as well as on releases requiring an explicit export flag.
        val flags = if (Build.VERSION.SDK_INT >= 33) RECEIVER_EXPORTED else 0
        registerReceiver(replyReceiver, filter, ReplySpace.PERMISSION, ui, flags)
        replyReceiverActive = true
    }

    private fun reserveReply(show: Boolean, smooth: Boolean = true) {
        val changedState = replySpace.signal(show, SystemClock.uptimeMillis())
        if (!changedState && (smooth || !shifting)) return
        ui.removeCallbacks(expireReply)
        if (show) ui.postDelayed(expireReply, ReplySpace.TIMEOUT_MS)
        val animate = smooth && active && row.isLaidOut
        shifting = animate
        changed()
        motion.liftForReply(conditions, if (show) ReplySpace.GLANCE_LIFT else 0, animate)
        for (marker in pageMarkers) spaceMarker(marker, show, animate)
        motion.liftForReply(row, if (show) ReplySpace.SHELF_LIFT else 0, animate) {
            if (shifting && replySpace.visible == show) {
                shifting = false
                changed()
            }
        }
    }

    private fun spaceMarker(marker: View, show: Boolean, animate: Boolean) {
        if (marker is TextView) marker.alpha = if (show) 0f else 1f
        else motion.liftForReply(marker, if (show) ReplySpace.DOT_LIFT else 0, animate)
    }

    private fun displayChanged(visible: Boolean) {
        if (!visible) {
            if (sleeping) return
            sleeping = true
            restoreGear = settings.hasFocus()
            restoreHouse = houseButton.hasFocus()
            restoreGlance = focusedGlance
            restoreEditor = editor.hasFocus()
            restorePackage = shelf.current
            pauseUi()
            // Never replay the last panel, QR code or card when the television returns.
            currentWidget?.let { prefs.edit().putLong("dismissed", it.id).apply() }
            currentWidget = null
            pendingShown = false
            cardVisibility.hide()
            previewVersion++
            message?.cancel()
            root.visibility = View.INVISIBLE
            root.descendantFocusability = ViewGroup.FOCUS_BLOCK_DESCENDANTS
            root.clearFocus()
            freezeTransitions(root)
            backdrop.suspendDecoding()
            for (host in listOf(panel, widget)) {
                host.visibility = View.GONE
                host.removeAllViews()
            }
            menuRows = emptyList()
            menu = ""
            arranging = false
            return
        }
        if (active) return
        changed()
        active = true
        listenForReply()
        generation++
        checkedWidget = false
        backdrop.show(walls[wall])
        if (sleeping) {
            sleeping = false
            for (view in surfaces) view.resetTransition()
            settings.rotation = 0f
            for (tile in glanceTiles.values) tile.resetTransition()
            suppressFocus = true
            root.descendantFocusability = ViewGroup.FOCUS_AFTER_DESCENDANTS
            root.visibility = View.VISIBLE
            restorePackage?.let { shelf.focus(it) }
            if (apps.isNotEmpty()) reloadShelf()
            suppressFocus = false
            if (restoreGear && !pendingHome && apps.isNotEmpty()) settings.requestFocus()
            if (restoreHouse && !pendingHome) houseButton.requestFocus()
        }
        if (pendingHome) {
            restoreGlance = null
            restoreEditor = false
            handleHomeIntent()
        }
        if (leaving && menu.isEmpty() && currentWidget == null) motion.returnHome(row)
        leaving = false
        clockTick.run()
        pollGlance()
        refreshWeather()
        if (!pendingHome && menu.isEmpty()) {
            if (restoreEditor) editor.requestFocus()
            restoreGlance?.let { glanceTiles[it]?.requestFocus() }
        }
        restoreEditor = false
        restoreGlance = null
        refreshApps()
        pollWidget(generation)
    }

    private fun pauseUi() {
        active = false
        if (replyReceiverActive) {
            replyReceiverActive = false
            unregisterReceiver(replyReceiver)
        }
        reserveReply(false, smooth = false)
        stopGlance()
        generation++
        checkedWidget = false
        clearHold()
        ui.removeCallbacks(widgetCheck)
        ui.removeCallbacks(clockTick)
        ui.removeCallbacks(weatherTick)
    }

    private fun handleHomeIntent() {
        pendingHome = false
        if (menu.isNotEmpty()) closeMenu()
        if (arranging) finishReorder(false)
        if (returnHouse) houseButton.requestFocus() else if (tiles.isNotEmpty()) focusShelf()
        returnHouse = false
        handleShortcut(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        pendingHome = true
        if (active) {
            handleHomeIntent()
            generation++
            ui.removeCallbacks(widgetCheck)
            refreshApps()
            pollWidget(generation)
        }
    }

    override fun onPause() {
        display.pause()
        pauseUi()
        unregisterReceiver(packagesChanged)
        super.onPause()
    }

    override fun onStop() {
        // Delivery of a new HOME Intent also pauses/resumes the foreground activity.
        // Count a new presentation only after the previous window actually left the screen.
        cardVisibility.background()
        // The daemon may invalidate a card while another app owns HDMI. Never
        // reveal a cached one until the next successful foreground poll.
        if (currentWidget != null || widget.visibility == View.VISIBLE) {
            currentWidget = null
            pendingShown = false
            widget.animate().cancel()
            widget.removeAllViews()
            widget.visibility = View.GONE
            for (view in surfaces) {
                view.animate().cancel()
                view.resetTransition()
            }
        }
        super.onStop()
    }

    override fun onDestroy() {
        display.close()
        io.shutdownNow()
        ui.removeCallbacksAndMessages(null)
        super.onDestroy()
    }

    private val packagesChanged = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            artworkChanged = true
            if (active) refreshApps()
        }
    }

    private fun refreshApps() {
        val token = generation
        val version = ++catalogueVersion
        val previous = if (artworkChanged) emptyMap() else apps
        val previousCover = cover
        io.execute {
            val pm = packageManager
            val result = mutableMapOf<String, HomeApp>()
            for (category in listOf(Intent.CATEGORY_LEANBACK_LAUNCHER, Intent.CATEGORY_LAUNCHER)) {
                val query = Intent(Intent.ACTION_MAIN).addCategory(category)
                for (entry in pm.queryIntentActivities(query, 0)) {
                    if (!active) return@execute
                    val info = entry.activityInfo ?: continue
                    val pkg = info.packageName
                    val system = info.applicationInfo.flags and ApplicationInfo.FLAG_SYSTEM != 0
                    if (!info.exported || pkg == classic || pkg == LiveEntry.PACKAGE || pkg in result ||
                        StationAppsPolicy.shouldSkipDiscoveredPackage(pkg, packageName, system)) continue
                    if (system && pkg in setOf("com.android.tv.settings", "com.android.settings", "com.android.tv.launcher",
                            "com.google.android.tvlauncher", "com.google.android.apps.tv.launcherx")) continue
                    runCatching {
                        val intent = Intent(query).setClassName(pkg, info.name).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        val title = entry.loadLabel(pm).toString()
                        val existing = previous[pkg]?.takeIf {
                            it.title == title && it.launch?.component == intent.component
                        }
                        result[pkg] = existing ?: run {
                            val icon = entry.loadIcon(pm)
                            val banner = runCatching { info.loadBanner(pm) }.getOrNull()?.takeIf {
                                it.intrinsicWidth >= 240 && it.intrinsicHeight > 0 &&
                                    it.intrinsicWidth.toFloat() / it.intrinsicHeight in 1.62f..1.94f && isUsefulBanner(it)
                            }
                            HomeApp(pkg, title, icon, intent, banner, appTone(icon))
                        }
                    }
                }
            }
            val list = result.values.sortedBy { it.title.lowercase(ru) }.toMutableList()
            val available = runCatching { pm.getApplicationInfo(classic, 0).enabled }.getOrDefault(false)
            // Native sections can also be hosted by a compatible daemon without a visible legacy activity.
            if (available || StationApi.home()?.optBoolean("newInstalled") == true) {
                list += HomeApp("music", "Музыка")
                list += HomeApp("radio", "Радио")
                list += HomeApp("market", "Маркет")
            }
            if (!active) return@execute
            val musicArt = previousCover ?: if (list.any { it.id == "music" })
                BitmapFactory.decodeResource(resources, R.drawable.station_music_cover, BitmapFactory.Options().apply {
                    inSampleSize = 2
                    inScaled = false
                }) else null
            ui.post {
                if (!active || token != generation || version != catalogueVersion) return@post
                // The voice cache contains real launcher activities only, never the built-in shortcuts.
                io.execute { StationApi.cache(result.values) }
                if (arranging) return@post
                if (!artworkChanged && apps.values.toList() == list) return@post
                cover = musicArt
                artworkChanged = false
                val before = if (apps.isEmpty()) null else
                    focusedGlance?.let { glanceTiles[it] } ?: editor.takeIf { it.hasFocus() }
                val returnToGear = settings.hasFocus() && apps.isNotEmpty()
                val returnToHouse = houseButton.hasFocus() && apps.isNotEmpty()
                apps = list.associateBy { it.id }
                reloadShelf()
                if (menu.isEmpty()) before?.requestFocus()
                if (returnToGear && menu.isEmpty()) settings.requestFocus()
                if (returnToHouse && menu.isEmpty()) houseButton.requestFocus()
                if (menu == "apps" || menu == "main") showMenu(menu, menuIndex)
            }
        }
    }

    private fun hidden() = prefs.getStringSet("hidden", emptySet()).orEmpty()

    private fun reloadShelf() {
        val ordered = runCatching { JSONArray(prefs.getString("order", "[]")) }.getOrDefault(JSONArray())
        val pinned = (0 until ordered.length()).map { ordered.optString(it) }
        val visible = (pinned + apps.keys).distinct().filter { it in apps && it !in hidden() }
        shelf.replace(visible.ifEmpty { apps.keys.take(1) }, shelf.current ?: prefs.getString("last", null))
        renderShelf()
    }

    private fun renderShelf(swappedFrom: Int? = null) {
        suppressFocus = true
        val direction = shelf.page.compareTo(renderedPage)
        changed()
        renderedPage = shelf.page
        val page = motion.page(row, direction)
        tiles.clear()
        val visible = shelf.visible
        val layout = ShelfGeometry(visible.size)
        val outline = View(this).apply {
            alpha = 0f
            background = rounded(Color.TRANSPARENT, if (visible.size == 5) 32 else 38).apply {
                setStroke(px(6), if (arranging) accent else Color.WHITE)
            }
        }
        // One outline glides between positions. A new page starts at its selected slot.
        page.place(outline, -11, layout.top - 16, layout.width + 22, layout.height + 14)
        heading.text = when {
            shelf.packages.isEmpty() -> "Приложения не установлены"
            arranging -> "Переместить    ←   →      OK — сохранить"
            else -> ""
        }
        heading.visibility = if (heading.text.isEmpty()) View.GONE else View.VISIBLE
        val titles = mutableListOf<TextView>()
        visible.forEachIndexed { i, id ->
            val left = layout.x(i)
            val app = apps.getValue(id)
            val title = label(app.title, layout.labelSize + 2, "sans-serif-medium", Color.WHITE).apply {
                gravity = Gravity.CENTER
                setAutoSizeTextTypeUniformWithConfiguration(px(27), px(layout.labelSize + 2), px(1), TypedValue.COMPLEX_UNIT_PX)
                alpha = .78f
            }
            titles += title
            page.place(title, left, layout.labelTop, layout.width, 56)
            val tile = ShelfArtwork(this, app, cover).apply {
                focusOnTouch()
                setOnClickListener {
                    shelf.focus(id)
                    if (this@StationHomeActivity.arranging) finishReorder(true) else launch(app)
                }
                setOnLongClickListener { shelf.focus(id); showMenu(); true }
                setOnFocusChangeListener { v, focused ->
                    // Android may focus the first tile while a submenu is being replaced.
                    if (focused && !suppressFocus && menu.isEmpty()) shelf.focus(id)
                    val immediate = !page.isLaidOut || suppressFocus
                    motion.tile(v, title, focused, immediate)
                    motion.outline(outline, left, focused, immediate)
                }
            }
            tiles += tile
            page.place(tile, left, layout.top, layout.width, layout.height)
        }
        pageMarkers.clear()
        if (shelf.pages > 1) {
            val pages = shelf.pages
            if (pages <= 10) {
                for (i in 0 until pages) {
                    val selected = i == shelf.page
                    val color = if (selected) light else 0x55FFFFFF
                    pageMarkers += page.place(View(this).apply { background = rounded(color, 6) },
                        860 + (2 * i - pages + 1) * 17 - (if (selected) 12 else 5), 310,
                        if (selected) 24 else 10, 10)
                }
            } else {
                pageMarkers += page.place(label((shelf.page + 1).toString() + " / " + pages, 28, tint = muted)
                    .apply { gravity = Gravity.CENTER }, 750, 292, 220, 48)
            }
        }
        if (replySpace.visible) for (marker in pageMarkers) spaceMarker(marker, true, false)
        suppressFocus = false
        if (menu.isEmpty()) focusShelf()
        if (direction == 0 && swappedFrom != null && swappedFrom in tiles.indices) {
            val to = shelf.slot
            val offset = px(layout.x(swappedFrom) - layout.x(to)).toFloat()
            motion.swap(tiles[to], titles[to], offset)
            motion.swap(tiles[swappedFrom], titles[swappedFrom], -offset)
            motion.swapOutline(outline, px(layout.x(to)).toFloat(), offset)
        }
    }

    private fun focusShelf() {
        (tiles.getOrNull(shelf.slot) ?: settings).requestFocus()
    }

    private fun finishReorder(save: Boolean) {
        arranging = false
        if (save) prefs.edit().putString("order", JSONArray(shelf.packages).toString()).apply()
        reloadShelf()
    }

    private fun handleShortcut(request: Intent?) {
        if (request?.getStringExtra("section") == "widgets") {
            request.removeExtra("section")
            showWidgets()
        } else if (request?.getStringExtra("section") == "settings") {
            request.removeExtra("section")
            showMenu()
        }
    }

    private fun openSection(section: String) {
        launchIntent(Intent(this, StationLibraryActivity::class.java).putExtra("section", section))
    }

    private fun launch(app: HomeApp) {
        prefs.edit().putString("last", app.id).apply()
        if (app.launch != null) {
            launchIntent(app.launch)
        } else {
            openSection(app.id)
        }
    }

    private fun launchIntent(intent: Intent) {
        try {
            leaving = true
            val transition = ActivityOptions.makeCustomAnimation(this, R.anim.station_enter, R.anim.station_exit)
            startActivity(intent, transition.toBundle())
        } catch (_: Exception) {
            leaving = false
            notifyUser("Приложение недоступно")
            refreshApps()
        }
    }

    private var commandBusy = false
    private fun command(request: () -> JSONObject?) {
        if (commandBusy) return
        commandBusy = true
        io.execute {
            val ok = request()?.optBoolean("ok") == true
            ui.post {
                commandBusy = false
                if (!isDestroyed && active && !ok) notifyUser("Команда недоступна. Проверьте подключение к станции")
            }
        }
    }

    private data class Choice(val text: String, val state: String = "", val icon: Int? = null, val select: () -> Unit)

    private fun showWidgets(fromMenu: Boolean = false) {
        widgetsFromMain = fromMenu
        widgetParent = if (fromMenu) "main" else "direct"
        editing = null
        showMenu("widgets")
    }

    private fun editGlance(kind: Glance) {
        widgetParent = if (menu == "widgets") "widgets" else "direct"
        editing = kind
        showMenu("widgetEdit")
    }

    private fun saveLayout(next: WidgetLayout) {
        val old = glanceLayout
        glanceLayout = next
        prefs.edit().putString("glanceOrder", next.encode()).apply()
        if (Glance.WEATHER in next.order && Glance.WEATHER !in old.order) refreshWeather()
        else {
            if (Glance.WEATHER !in next.order) ui.removeCallbacks(weatherTick)
            renderGlances()
        }
        if (old.order.toSet() != next.order.toSet()) pollGlance()
        changed()
    }

    private fun editorItems(entries: MutableList<Choice>, replacing: Boolean): String {
        val kind = checkNotNull(editing)
        if (replacing) {
            for (candidate in WidgetLayout.supported.filter { it != kind }) {
                entries += Choice(candidate.title, icon = candidate.icon) {
                    saveLayout(glanceLayout.replace(kind, candidate))
                    editing = candidate
                    closeMenu()
                }
            }
            return "Заменить виджет"
        }
        if (kind == Glance.PLAYER) entries += Choice("Открыть плеер", icon = R.drawable.ic_play) {
            closeMenu()
            openSection(if (glance?.music?.radio == true) "radio" else "music")
        }
        // An inactive timer can sit between two visible tiles. Move by what the viewer sees.
        val currentOrder = if (widgetParent == "widgets") glanceLayout.order else glanceTiles.keys.toList()
        val position = currentOrder.indexOf(kind)
        if (position > 0) entries += Choice("Переместить влево", "left", R.drawable.ic_sp_arrow_right) {
            saveLayout(glanceLayout.replace(kind, currentOrder[position - 1]))
            closeMenu()
        }
        if (position in 0 until currentOrder.lastIndex)
            entries += Choice("Переместить вправо", icon = R.drawable.ic_sp_arrow_right) {
                saveLayout(glanceLayout.replace(kind, currentOrder[position + 1]))
                closeMenu()
            }
        entries += Choice("Заменить виджет", icon = R.drawable.ic_refresh) { showMenu("widgetReplace") }
        entries += Choice("Убрать с экрана", icon = R.drawable.ic_sp_cross) {
            saveLayout(glanceLayout.toggle(kind))
            closeMenu()
        }
        entries += Choice("Все виджеты", icon = R.drawable.ic_widgets) { showWidgets() }
        return kind.title
    }

    private fun showMenuForGear() {
        // Gear starts on the station controls, long OK on a tile starts on reordering.
        showMenu(position = Int.MAX_VALUE)
    }

    private fun showMenu(section: String = "main", position: Int = 0, refresh: Boolean = true) {
        val entries = mutableListOf<Choice>()
        val changingSection = menu != section
        if (menu == "layout" && changingSection) backdrop.show(walls[wall])
        menu = section
        reserveReply(false)
        fun next(label: String, section: String, value: String = "") {
            entries += Choice(label, value) { showMenu(section, if (section == "layout") wall else 0) }
        }
        val title = when (section) {
            "layout" -> {
                for ((i, name) in wallNames.withIndex()) entries += Choice(name, if (i == wall) "selected" else "") {
                    prefs.edit().putInt("wall", i).apply()
                    backdrop.show(walls[i])
                    closeMenu()
                }
                "Фон экрана"
            }
            "widgets" -> {
                fun toggle(title: String, on: Boolean, icon: Int, click: () -> Unit) {
                    entries += Choice(title, if (on) "Вкл" else "Выкл", icon) {
                        click()
                        showMenu("widgets", menuIndex)
                    }
                }
                toggle("Часы и дата", prefs.getBoolean("clock", true), R.drawable.ic_sp_alarm) {
                    prefs.edit().putBoolean("clock", !prefs.getBoolean("clock", true)).apply()
                    renderClock()
                }
                for (kind in WidgetLayout.supported)
                    toggle(kind.title, kind in glanceLayout.order, kind.icon) { saveLayout(glanceLayout.toggle(kind)) }
                toggle("Скрывать пустые", compact, R.drawable.ic_hw_display) {
                    compact = !compact
                    prefs.edit().putBoolean("hideInactive", compact).apply()
                    renderGlances()
                }
                "Виджеты"
            }
            "widgetEdit", "widgetReplace" -> editorItems(entries, section == "widgetReplace")
            "apps" -> {
                for (app in apps.values) {
                    val enabled = app.id in shelf.packages
                    entries += Choice(app.title, if (enabled) "Вкл" else "Скрыто") {
                        if (enabled && shelf.packages.size == 1) {
                            notifyUser("Оставьте хотя бы одно приложение")
                        } else {
                            val hidden = hidden().toMutableSet()
                            if (enabled) hidden.add(app.id) else hidden.remove(app.id)
                            prefs.edit().putStringSet("hidden", hidden).apply()
                            reloadShelf()
                            showMenu(section, menuIndex)
                        }
                    }
                }
                "На главном экране"
            }
            "home" -> {
                val selected = launcherChoice
                for ((key, name) in listOf("new" to "Станция", "classic" to "OpenStation")) {
                    entries += Choice(name, if (selected == key) "selected" else "") {
                        command { StationApi.select(key) }
                    }
                }
                if (refresh) io.execute {
                    val mode = StationApi.home()?.optString("launcher")
                    ui.post {
                        if (!isDestroyed && active && menu == section && mode != null && launcherChoice != mode) {
                            launcherChoice = mode
                            showMenu(section, menuIndex, false)
                        }
                    }
                }
                "Выбор лаунчера"
            }
            else -> {
                if (shelf.packages.size > 1) {
                    val name = apps[shelf.current]?.title.orEmpty()
                    entries += Choice("Переместить «$name»", "move") {
                        arranging = true
                        closeMenu()
                        renderShelf()
                    }
                }
                if (apps.isNotEmpty()) next("Мои приложения", "apps")
                entries += Choice("Виджеты") { showWidgets(true) }
                next("Фон экрана", "layout", wallNames[wall])
                next("Выбор лаунчера", "home")
                entries += Choice("Управление с телефона") { showAddress() }
                entries += Choice("Пульт") { openSection("remote") }
                entries += Choice("Настройки станции") { openSection("settings") }
                "Настройки"
            }
        }
        if (section == "main") mainIndex = position.coerceIn(entries.indices)
        changed()
        val tray = openTray(title, changingSection, section == "main")
        menuLabels = entries.map {
            when {
                it.state == "move" -> "Переместить приложение"
                section == "widgets" -> it.text + " · " + it.state
                else -> it.text
            }
        }
        val guidance = if (section == "widgets") {
            tray.place(label("", 31, tint = muted).apply {
                isSingleLine = false
                maxLines = 3
                gravity = Gravity.TOP
                setLineSpacing(px(7).toFloat(), 1f)
            }, 69, 832, 702, 150)
        } else null
        if (section == "widgetEdit") {
            val current = editing?.let { glanceTiles[it]?.content }
            val extra = when (current?.kind) {
                Glance.WEATHER -> listOfNotNull(weather?.city, current.heading, current.caption)
                Glance.PLAYER -> listOf(current.heading, current.caption)
                Glance.ALERT -> listOfNotNull(glance?.nextAlarm(System.currentTimeMillis())?.let {
                    val alarm = GlanceDate(TimeZone.getDefault(), System.currentTimeMillis()).alarm(it)
                    "Будильник   " + alarm.heading + "   ·   " + alarm.caption
                })
                Glance.WEEK -> listOf(current.heading.replaceFirstChar { it.uppercase() })
                null -> emptyList()
            }
            if (extra.isNotEmpty()) tray.place(label(extra.filter { it.isNotBlank() }.joinToString("   ·   "),
                34, tint = light).apply {
                    isSingleLine = false
                    maxLines = 3
                }, 70, 790, 710, 173)
        }
        val scroll = tray.place(ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            isFocusable = false
            overScrollMode = View.OVER_SCROLL_NEVER
        }, 42, 168, 756, if (section == "widgets") 638 else 821)
        val stack = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        scroll.addView(stack)
        menuRows = entries.mapIndexed { i, entry ->
            val root = FrameLayout(this)
            val h = if (section == "layout") 171 else 96
            val showThumb = section == "layout"
            val toggle = section == "widgets" || section == "apps"
            val nextLevel = section == "main" && entry.state != "move"
            val imageWidth = if (showThumb) 212 else 54
            val imageHeight = if (showThumb) 121 else 54
            val icon = root.place(ImageView(this).apply {
                scaleType = if (showThumb) ImageView.ScaleType.CENTER_CROP else ImageView.ScaleType.FIT_CENTER
                if (showThumb) {
                    background = rounded(TvStyle.quiet, 20)
                    clipToOutline = true
                }
            }, 26, (h - imageHeight) / 2, imageWidth, imageHeight)
            val app = if (section == "apps") apps.values.elementAtOrNull(i) else null
            val resource = entry.icon ?: when (section) {
                "apps" -> when (app?.id) {
                    "music" -> R.drawable.ic_wave
                    "radio" -> R.drawable.ic_sp_antenna
                    else -> R.drawable.ic_hw_apps
                }
                "widgets" -> if (i == 0) R.drawable.ic_sp_alarm else R.drawable.ic_sp_weather_partly
                "home" -> if (i == 0) R.drawable.home_mark else R.drawable.ic_hw_apps
                else -> when (entry.text) {
                    "Мои приложения" -> R.drawable.ic_hw_apps
                    "Виджеты" -> R.drawable.ic_hw_display
                    "Фон экрана" -> R.drawable.ic_sp_folder
                    "Выбор лаунчера" -> R.drawable.ic_home
                    "Управление с телефона" -> R.drawable.ic_sp_phone
                    "Пульт" -> R.drawable.ic_sp_dpad
                    "Настройки станции" -> R.drawable.ic_settings
                    else -> R.drawable.ic_sp_edit
                }
            }
            if (showThumb) {
                io.execute {
                    if (!active) return@execute
                    val thumb = BitmapFactory.decodeResource(resources, walls[i], BitmapFactory.Options().apply {
                        inSampleSize = if (resources.displayMetrics.widthPixels > 1920) 8 else 16
                    })
                    ui.post { if (!isDestroyed && active && menu == section) icon.setImageBitmap(thumb) }
                }
            } else if (app?.icon != null) {
                icon.setImageDrawable(app.icon.constantState?.newDrawable(resources) ?: app.icon)
            } else icon.setImageResource(resource)
            if (entry.state == "left") icon.rotation = 180f
            if (!showThumb && app?.icon == null && resource != R.drawable.ic_sp_weather_partly && resource != R.drawable.home_mark)
                icon.setColorFilter(TvStyle.ice)
            val left = imageWidth + 53
            val right = when {
                entry.text == "Фон экрана" -> 369
                toggle -> 140
                else -> 80
            }
            val caption = root.place(label(entry.text, 37, "sans-serif-medium").apply {
                setAutoSizeTextTypeUniformWithConfiguration(px(30), px(37), px(1), TypedValue.COMPLEX_UNIT_PX)
            }, left, 0, 756 - left - right, h)
            val detail = if (entry.text == "Фон экрана") root.place(label(entry.state, 30, tint = muted).apply {
                gravity = Gravity.END or Gravity.CENTER_VERTICAL
                setAutoSizeTextTypeUniformWithConfiguration(px(24), px(30), px(1), TypedValue.COMPLEX_UNIT_PX)
            }, 389, 0, 289, h) else null
            val sign = if (nextLevel || entry.state == "selected") root.place(ImageView(this).apply {
                setImageResource(if (nextLevel) R.drawable.ic_sp_arrow_right else R.drawable.ic_sp_check)
            }, 687, (h - 42) / 2, 42, 42) else null
            val switch = if (toggle) root.place(ChoiceSwitch(this, entry.state == "Вкл"),
                640, (h - 51) / 2, 88, 51) else null
            root.contentDescription = if (toggle) entry.text + ", " + entry.state else entry.text
            root.isFocusableInTouchMode = true
            root.focusOnTouch()
            root.setOnFocusChangeListener { _, focused ->
                if (focused) {
                    menuIndex = i
                    if (guidance != null) guidance.text = when {
                        i == 0 -> "ОК показывает или скрывает часы и дату."
                        i == entries.lastIndex -> "Будильник, таймер и плеер появляются, когда есть что показать."
                        entry.state == "Выкл" -> "Нажмите ОК, чтобы добавить виджет."
                        else -> "ОК скрывает виджет. Вправо открывает настройки и перемещение."
                    }
                    if (section == "main") mainIndex = i
                    if (section == "layout") previewWall(i)
                }
                val ink = if (focused) TvStyle.background else Color.WHITE
                caption.setTextColor(ink)
                detail?.setTextColor(if (focused) TvStyle.quiet else muted)
                if (!showThumb && app?.icon == null && resource != R.drawable.ic_sp_weather_partly && resource != R.drawable.home_mark)
                    icon.setColorFilter(if (focused) 0xFF294863.toInt() else TvStyle.ice)
                sign?.setColorFilter(if (focused) TvStyle.background else if (nextLevel) muted else TvStyle.ice)
                switch?.focus(focused)
                root.background = if (focused) rounded(Color.WHITE, 24) else null
                motion.menuFocus(root, focused)
            }
            root.setOnClickListener { entry.select() }
            stack.addView(root, LinearLayout.LayoutParams(px(756), px(h)).apply { bottomMargin = px(6) })
            root
        }
        menuIndex = position.coerceIn(0, maxOf(0, entries.lastIndex))
        menuRows.getOrNull(menuIndex)?.requestFocus()
    }

    private var previewVersion = 0

    private fun previewWall(position: Int) {
        val token = ++previewVersion
        ui.postDelayed({
            if (!isDestroyed && active && token == previewVersion && menu == "layout" && menuIndex == position)
                backdrop.show(walls[position])
        }, 145L)
    }

    private var mainIndex = 0
    private var launcherChoice: String? = null

    private fun openTray(title: String, changed: Boolean = true, backwards: Boolean = false): FrameLayout {
        panel.setBackgroundColor(if (menu == "layout") 0x21040810 else 0x7F030812)
        panel.setOnClickListener { closeMenu() }
        val tray = FrameLayout(this).apply {
            isClickable = true
            background = GradientDrawable(GradientDrawable.Orientation.TL_BR,
                intArrayOf(0xFF1F2D40.toInt(), TvStyle.background, 0xFF101722.toInt())).apply {
                cornerRadius = px(48).toFloat()
                setStroke(px(1), 0x28FFFFFF)
            }
        }
        motion.showPanel(panel, tray, changed, backwards)
        panel.place(tray, 1018, 24, 840, 1032)
        tray.place(label(title, 52, "sans-serif-medium").apply {
            setAutoSizeTextTypeUniformWithConfiguration(px(36), px(52), px(1), TypedValue.COMPLEX_UNIT_PX)
        }, 68, 44, 714, 89)
        tray.place(View(this).apply { setBackgroundColor(0x24FFFFFF) }, 63, 144, 714, 2)
        return tray
    }

    private fun showAddress() {
        menu = "qr"
        menuRows = emptyList()
        val tray = openTray("Управление с телефона")
        val caption = tray.place(label("Подключаемся…", 37, tint = light)
            .apply { gravity = Gravity.CENTER }, 30, 765, 780, 70)
        io.execute {
            val url = StationApi.address()
            val image = url?.let { QrGenerator.generateBitmap(it, px(470)) }
            ui.post {
                if (isDestroyed || !active || menu != "qr") return@post
                caption.text = url ?: "Станция недоступна"
                if (image != null) {
                    tray.place(ImageView(this).apply {
                        setImageBitmap(image)
                        contentDescription = "QR-код веб-панели"
                        background = rounded(Color.WHITE, 24)
                        setPadding(px(24), px(24), px(24), px(24))
                    }, 160, 192, 520, 520)
                    tray.place(label("Телефон и станция должны быть в одной сети", 29, tint = muted)
                        .apply { gravity = Gravity.CENTER }, 36, 842, 768, 60)
                }
            }
        }
    }

    private fun closeMenu() {
        previewVersion++
        if (menu == "layout") backdrop.show(walls[wall])
        menuRows = emptyList()
        motion.close(panel, drawer = true)
        val returning = editing?.let { glanceTiles[it] }
        val widgetEditor = menu == "widgets" || menu == "widgetEdit" || menu == "widgetReplace"
        menu = ""
        menuLabels = emptyList()
        editing = null
        changed()
        if (widgetEditor) (returning ?: editor).requestFocus() else focusShelf()
        ui.postDelayed({ reportVisibleCard() }, 205L)
    }

    private fun pollWidget(token: Int) {
        if (!active || token != generation) return
        io.execute {
            val data = StationApi.widget()
            ui.post {
                if (!active || generation != token) return@post
                if (daemonOffline && data != null) refreshApps()
                daemonOffline = data == null
                val next = data?.let { HomeWidget.read(it, prefs.getLong("dismissed", -1)) }
                if (data != null || SystemClock.elapsedRealtime() >= widgetDeadline) {
                    checkedWidget = data != null
                    val previous = currentWidget
                    if (next != previous) {
                        displayWidget(next)
                        if (next == null && previous != null && data?.optBoolean("active", true) == false)
                            widgetEvent(previous.id, "dismissed")
                    }
                    reportVisibleCard()
                }
                ui.postDelayed(widgetCheck, if (data == null) 3500L else 1000L)
            }
        }
    }

    private fun displayWidget(next: HomeWidget?) {
        if (next != null) reserveReply(false, smooth = false)
        currentWidget = next
        changed()
        if (next != null) stopGlance()
        else { renderGlances(); pollGlance() }
        motion.revealHome(surfaces, next == null)
        if (next == null) {
            cardVisibility.hide()
            motion.close(widget, drawer = false)
            return
        }
        widgetDeadline = SystemClock.elapsedRealtime() + 90_000
        widget.setBackgroundColor(0x9503070C.toInt())
        widget.setOnClickListener { dismissWidget() }
        val card = buildAssistantCard(this, next)
        card.tag = next.id
        motion.showWidget(widget, card)
        widget.addView(card)
    }

    private fun isVisibleCard(id: Long): Boolean {
        if (!active || isDestroyed || isFinishing || !hasWindowFocus() || menu.isNotEmpty() ||
            arranging || panel.visibility == View.VISIBLE || currentWidget?.id != id ||
            SystemClock.elapsedRealtime() >= widgetDeadline || widget.windowVisibility != View.VISIBLE ||
            !widget.isShown || widget.alpha <= 0f) return false
        val card = widget.getChildAt(widget.childCount - 1) ?: return false
        return card.tag == id && card.isShown && card.alpha > 0 && card.getGlobalVisibleRect(Rect())
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus && active) reportVisibleCard()
    }

    private fun reportVisibleCard(attempt: Int = 0) {
        val id = currentWidget?.id ?: return
        if (!checkedWidget || !active || pendingShown || cardVisibility.alreadyShown(id) ||
            !hasWindowFocus() || menu.isNotEmpty() || arranging) return
        pendingShown = true
        // Wait until after traversal. The first frame may still be fully transparent.
        widget.postOnAnimation {
            widget.post {
                pendingShown = false
                if (checkedWidget && cardVisibility.shouldShow(id, isVisibleCard(id))) {
                    widgetEvent(id, "shown")
                } else if (active && currentWidget?.id == id && attempt < 4) {
                    // A translucent entrance or panel closing can span several traversals.
                    ui.postDelayed({ reportVisibleCard(attempt + 1) }, 55L)
                }
            }
        }
    }

    private fun widgetEvent(id: Long, event: String) {
        if (!isDestroyed) io.execute {
            StationApi.post("tv/widget/event", JSONObject().put("id", id).put("event", event))
        }
    }

    private fun dismissWidget() {
        val id = currentWidget?.id ?: return
        prefs.edit().putLong("dismissed", id).apply()
        displayWidget(null)
        widgetEvent(id, "dismissed")
    }

    private fun back() {
        when {
            menu == "widgetReplace" -> showMenu("widgetEdit")
            menu == "widgetEdit" && widgetParent == "widgets" -> {
                val position = WidgetLayout.supported.indexOf(editing) + 1
                showWidgets(widgetsFromMain)
                menuRows.getOrNull(position)?.requestFocus()
            }
            menu == "widgetEdit" || menu == "widgets" && widgetParent != "main" -> closeMenu()
            menu == "main" -> closeMenu()
            menu.isNotEmpty() -> showMenu("main", mainIndex)
            currentWidget != null -> dismissWidget()
            arranging -> finishReorder(false)
            focusedGlance != null || controls.any { it.hasFocus() } -> focusShelf()
            shelf.index > 0 -> { shelf.shift(-shelf.index); renderShelf() }
        }
    }

    private val hold = Runnable {
        holdFired = true
        val kind = focusedGlance
        if (kind != null) editGlance(kind) else if (editor.hasFocus()) showWidgets() else showMenu()
    }
    private fun clearHold() {
        ui.removeCallbacks(hold)
        pendingKey = 0
        holdFired = false
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val key = event.keyCode
        val ok = key == KeyEvent.KEYCODE_DPAD_CENTER || key == KeyEvent.KEYCODE_ENTER ||
            key == KeyEvent.KEYCODE_NUMPAD_ENTER || key == KeyEvent.KEYCODE_BUTTON_A
        val back = key == KeyEvent.KEYCODE_BACK || key == KeyEvent.KEYCODE_ESCAPE
        val toggle = key == KeyEvent.KEYCODE_MENU || key == KeyEvent.KEYCODE_SETTINGS
        val up = key == KeyEvent.KEYCODE_DPAD_UP
        val down = key == KeyEvent.KEYCODE_DPAD_DOWN
        val left = key == KeyEvent.KEYCODE_DPAD_LEFT
        val right = key == KeyEvent.KEYCODE_DPAD_RIGHT
        if (!ok && !back && !toggle && !up && !down && !left && !right) return super.dispatchKeyEvent(event)
        if (!active) return true
        if (event.action == KeyEvent.ACTION_UP) {
            if (ok && pendingKey == key) {
                if (event.eventTime - event.downTime >= ViewConfiguration.getLongPressTimeout() &&
                    !holdFired && menu.isEmpty() && !arranging && currentWidget == null && !event.isCanceled)
                    hold.run()
                val click = !holdFired && !event.isCanceled
                clearHold()
                if (click) when {
                    menu == "qr" -> back()
                    menu.isNotEmpty() -> menuRows.getOrNull(menuIndex)?.performClick()
                    currentWidget != null -> dismissWidget()
                    arranging -> finishReorder(true)
                    focusedGlance != null -> glanceTiles[focusedGlance]?.performClick()
                    editor.hasFocus() -> showWidgets()
                    settings.hasFocus() -> showMenuForGear()
                    houseButton.hasFocus() -> houseButton.performClick()
                    else -> shelf.current?.let { apps[it] }?.let(::launch)
                }
            }
            return true
        }
        if (event.action != KeyEvent.ACTION_DOWN) return true
        if (ok) {
            if (event.isLongPress && pendingKey == key && !holdFired && menu.isEmpty() && !arranging && currentWidget == null) {
                ui.removeCallbacks(hold)
                hold.run()
            } else if (event.repeatCount == 0) {
                pendingKey = key
                if (menu.isEmpty() && !arranging && currentWidget == null) ui.postDelayed(hold, ViewConfiguration.getLongPressTimeout().toLong())
            }
            return true
        }
        clearHold()
        if ((toggle || back) && event.repeatCount != 0) return true
        when {
            back -> back()
            key == KeyEvent.KEYCODE_SETTINGS && !arranging -> {
                if (menu.isNotEmpty()) closeMenu()
                openSection("settings")
            }
            toggle -> if (menu.isNotEmpty()) closeMenu() else if (!arranging) showMenu()
            menu.isNotEmpty() -> {
                if (left) back()
                else if (right && menu == "widgets") {
                    WidgetLayout.supported.getOrNull(menuIndex - 1)?.let {
                        if (it in glanceLayout.order) editGlance(it)
                    }
                } else if (up || down) menuRows.getOrNull(menuIndex + if (down) 1 else -1)?.requestFocus()
            }
            currentWidget != null -> dismissWidget()
            up && !arranging && focusedGlance != null -> editor.requestFocus()
            up && !arranging && controls.none { it.hasFocus() } -> {
                val layout = ShelfGeometry(shelf.visible.size)
                val center = px(layout.x(shelf.slot) + layout.width / 2)
                val nearest = glanceTiles.values.minByOrNull { kotlin.math.abs(it.left + it.width / 2 - center) }
                (nearest ?: editor).requestFocus()
            }
            down && (focusedGlance != null || controls.any { it.hasFocus() }) -> focusShelf()
            (left || right) && (focusedGlance != null || controls.any { it.hasFocus() }) -> {
                val group = glanceTiles.values.toList() + controls
                val at = group.indexOfFirst { it.hasFocus() }
                group.getOrNull(at + if (left) -1 else 1)?.requestFocus()
            }
            left || right -> {
                val oldPage = shelf.page
                val oldSlot = shelf.slot
                if (shelf.shift(if (left) -1 else 1, arranging)) {
                    if (arranging || oldPage != shelf.page)
                        renderShelf(if (arranging) oldSlot else null)
                    else focusShelf()
                }
            }
        }
        return true
    }
}
