package com.openstation.launcher

import android.content.Intent
import android.content.pm.ApplicationInfo
import android.graphics.Color
import android.net.Uri
import android.provider.OpenableColumns
import android.view.View
import android.widget.ImageView
import android.widget.TextView
import com.openstation.launcher.market.MarketImageLoader
import org.json.JSONObject

internal data class Product(
    val id: String, val name: String, val group: String, val version: String, val code: Long,
    val installed: String, val state: String, val size: String, val description: String,
    val changes: String, val hash: String, val present: Boolean
) {
    val installable get() = state in setOf("install", "update") && code > 0 && hash.matches(Regex("[a-fA-F0-9]{64}"))
    val badge get() = when (state) {
        "update" -> "Обновление"
        "install" -> size
        "current" -> "Установлено"
        else -> "Недоступно"
    }
    fun request() = JSONObject().put("action", "install").put("id", id).put("code", code).put("sha", hash)
    companion object {
        fun read(row: JSONObject) = Product(
            row.optString("id"), row.optString("name"), row.optString("group"), row.optString("version"),
            row.optLong("code"), row.optString("installed"), row.optString("state"), row.optString("size"),
            row.optString("description"), row.optString("changes"), row.optString("sha"), row.optLong("current", -1) >= 0
        )
    }
}

private data class StorePage(
    val products: List<Product>, val installed: List<Product>, val source: String, val task: JSONObject?
)
private data class Badge(val url: String, val color: Int)

internal class AppStore(private val tv: StationLibraryActivity) {
    companion object { const val PICK_APK = 83 }
    private val protected = setOf(tv.packageName, LiveEntry.PACKAGE, "com.openstation.launcher", "com.openstation.ime")
    private val pm = tv.packageManager
    private var data = StorePage(emptyList(), emptyList(), "", null)
    private var badges = emptyMap<String, Badge>()
    private var filter = "Все"
    private var query = ""
    private var group = ""
    private var busy = false
    private var ticket = 0
    private var installedApp: Product? = null
    private val pending = ArrayDeque<Product>()
    private var stageTitle: TextView? = null
    private var stageValue: TextView? = null
    private var progressFill: View? = null
    private var progressVersion = -1
    private var progress = 0
    private val updates get() = data.products.filter { it.state == "update" && it.installable }
    private val categories get() = data.products.map { it.group }.filter { it.isNotBlank() }.distinct()

    private class DisplayHidden : Exception()

    private fun page(refresh: Boolean): StorePage {
        if (badges.isEmpty()) {
            val bundled = tv.assets.open("market_catalog.json").bufferedReader().use { JSONObject(it.readText()) }
            badges = bundled.rows("apps").associate {
                val url = it.optString("iconUrl").takeIf { uri -> uri.startsWith("https://") }.orEmpty()
                val tint = runCatching { Color.parseColor(it.optString("accentColor")) }.getOrDefault(TvStyle.ice)
                it.optString("package") to Badge(url, tint)
            }
        }
        val list = linkedMapOf<String, Product>()
        var index = 0
        var checking = 0
        var reply: JSONObject
        do {
            if (tv.sleeping) throw DisplayHidden()
            val body = JSONObject().put("action", "catalog").put("page", index)
                .put("refresh", refresh && index == 0 && checking == 0)
            reply = StationApi.post("panel", body) ?: error("catalog")
            check(reply.success())
            if (reply.optBoolean("checking")) {
                check(++checking <= 75)
                Thread.sleep(700)
                continue
            }
            reply.rows("items").forEach { row ->
                val item = Product.read(row)
                if (item.id.isNotBlank() && item.name.isNotBlank() && item.id !in protected)
                    list[item.id] = item
            }
            check(++index <= 128)
        } while (reply.optBoolean("checking") || reply.optBoolean("more"))

        val local = linkedMapOf<String, Product>()
        for (item in list.values) if (item.present) local[item.id] = item
        for (category in listOf(Intent.CATEGORY_LEANBACK_LAUNCHER, Intent.CATEGORY_LAUNCHER)) {
            for (info in pm.queryIntentActivities(Intent(Intent.ACTION_MAIN).addCategory(category), 0)) {
                val p = info.activityInfo ?: continue
                val id = p.packageName
                if (id in protected || id in local || !p.exported ||
                    p.applicationInfo.flags and ApplicationInfo.FLAG_SYSTEM != 0) continue
                val version = runCatching { pm.getPackageInfo(id, 0).versionName }.getOrNull().orEmpty()
                local[id] = Product(id, info.loadLabel(pm).toString(), "На устройстве", version, 0,
                    version, "current", "", "", "", "", true)
            }
        }
        val source = when (reply.optString("source")) {
            "CACHE" -> "Сохранённый каталог"
            "BUNDLED" -> "Встроенный каталог"
            else -> "Каталог"
        }
        return StorePage(list.values.toList(), local.values.sortedBy { it.name.lowercase() },
            source, reply.optJSONObject("task"))
    }

    private fun icon(app: Product): (ImageView) -> Unit = { image ->
        val badge = badges[app.id]
        val local = if (app.present) runCatching { pm.getApplicationIcon(app.id) }.getOrNull() else null
        if (local != null) image.setImageDrawable(local) else {
            val glyph = MarketImageLoader.createMonogramDrawable(app.name, badge?.color ?: TvStyle.ice,
                tv.px(100).toFloat() / 64f)
            image.setImageDrawable(glyph)
            tv.images.bind(image, badge?.url.orEmpty())
        }
    }

    fun enter(refresh: Boolean = false, focus: String? = null) {
        val batch = ++ticket
        if (data.products.isEmpty()) {
            tv.screen("Маркет", listOf(Item("Обновить") { enter(true) }, Item("Установка APK", private = true) { localApk() }),
                emptyList(), "Загружаю приложения…", publishedPage = LibraryPage.MARKET)
        } else tv.notice("Проверяю обновления…")
        tv.load({ runCatching { page(refresh) } }) { attempt ->
            if (batch != ticket || tv.section != "market") return@load
            // Resume only the read-only catalogue lookup. An installation or
            // refresh already submitted to the service must not be repeated.
            if (attempt.exceptionOrNull() is DisplayHidden) return@load enter(false, focus)
            val result = attempt.getOrNull()
            if (result == null) {
                tv.notice("Служба каталога недоступна")
                tv.problem("Проверьте соединение со станцией и работу службы OpenStation.") { enter(refresh) }
            } else {
                data = result
                show(focus)
                val task = result.task
                if (!busy && task != null && task.optString("stage") in listOf("download", "verify", "install")) {
                    installedApp = result.products.singleOrNull { it.name == task.optString("name") }
                    busy = true
                    track(task)
                }
            }
        }
    }

    private fun select(name: String) {
        filter = name
        query = ""
        group = ""
        show()
    }

    private fun show(focus: String? = null) {
        val source = if (filter == "На станции") data.installed else if (filter == "Обновления") updates else data.products
        val visible = source.filter { app ->
            (group.isEmpty() || group == app.group) && (query.isBlank() ||
                listOf(app.name, app.group, app.id).any { it.contains(query, true) })
        }
        val actions = listOf(Item("Все") { select("Все") }, Item("На станции") { select("На станции") },
            Item("Обновления · " + updates.size) { select("Обновления") },
            Item("Категории") { groups() }, Item("Поиск") { search() }, Item("Ещё") { options() })
        val entries = visible.map { record ->
            Item(record.name, listOf(record.group, record.version).filter { it.isNotBlank() }.joinToString("  ·  "),
                record.badge, icon(record), packageId = record.id, feature = Showcase(
                    record.description, badges[record.id]?.color ?: TvStyle.ice,
                    record.version.takeIf { it.isNotBlank() }?.let { "Версия $it" }.orEmpty(),
                    if (record.present) record.size else ""
                )) { details(record) }
        }
        val subtitle = when {
            visible.isEmpty() -> if (filter == "Обновления") "Все приложения обновлены" else "Ничего не найдено"
            query.isNotBlank() -> "Поиск «$query»  ·  " + visible.size
            group.isNotBlank() -> group + "  ·  " + visible.size
            else -> data.source + "  ·  " + visible.size
        }
        tv.screen("Маркет", actions, entries, subtitle,
            when { group.isNotEmpty() -> 3; query.isNotEmpty() -> 4; filter == "На станции" -> 1; filter == "Обновления" -> 2; else -> 0 },
            focus, if (query.isNotBlank() || group.isNotBlank() || filter != "Все") ({ select("Все") }) else null,
            if (entries.isEmpty()) Stage.LIST else Stage.SHOP, publishedPage = LibraryPage.MARKET)
    }

    private fun search() = tv.ask("Найти приложение") { query = it; group = ""; filter = "Все"; show() }

    private fun groups() {
        tv.screen("Категории", listOf(Item("Все приложения") { select("Все") }), categories.map { category ->
            Item(category, "", data.products.count { it.group == category }.toString() + " в каталоге") {
                group = category; query = ""; filter = "Все"; show()
            }
        }, "", back = { show() }, publishedPage = LibraryPage.CATEGORIES)
    }

    fun options() {
        if (busy) {
            progressDialog()
            return
        }
        val actions = mutableListOf(Item("Обновить каталог") { tv.dismiss(); enter(true) }, Item("Установка APK") {
            tv.dismiss(); localApk()
        })
        if (updates.isNotEmpty()) actions += Item("Обновить все") {
            tv.confirm("Обновить приложения?", updates.joinToString(", ") { it.name }, "Обновить") {
                install(updates)
            }
        }
        tv.dialog("Маркет", "Проверьте новые версии или установите свой APK с телефона или накопителя.",
            actions + tv.doneButton(), publishedMenu = LibraryPage.MARKET_MENU)
    }

    private fun launcher(id: String) = pm.getLeanbackLaunchIntentForPackage(id) ?: pm.getLaunchIntentForPackage(id)

    private fun launch(app: Product) {
        val intent = launcher(app.id)
        if (intent != null) runCatching { tv.startActivity(intent) }.onFailure { tv.problem("Приложение недоступно.") }
        else tv.runAction("apps/launch", JSONObject().put("package", app.id), "Команда запуска отправлена")
    }

    private fun details(item: Product) {
        val actions = mutableListOf<Item>()
        if (busy && installedApp?.id == item.id) {
            progressDialog()
            return
        }
        if (item.present && launcher(item.id) != null) actions += Item("Открыть") { tv.dismiss(); launch(item) }
        if (item.installable) {
            val action = if (item.state == "update") "Обновить" else "Установить"
            actions += Item(action) {
                tv.confirm("$action «" + item.name + "»?", listOf(item.version, item.size, item.id)
                    .filter { it.isNotBlank() }.joinToString("  ·  "), action) { install(listOf(item)) }
            }
        }
        if (item.present && item.state != "blocked" && item.id !in protected &&
            runCatching { pm.getApplicationInfo(item.id, 0).flags and ApplicationInfo.FLAG_SYSTEM == 0 }.getOrDefault(false)) {
            actions += Item("Удалить") {
                tv.confirm("Удалить «" + item.name + "»?", "Локальные данные приложения будут удалены.", "Удалить") {
                    tv.notice("Удаляю…")
                    tv.load({ StationApi.post("apps/uninstall", JSONObject().put("package", item.id), 46000) }) { reply ->
                        if (reply.success()) enter() else tv.problem("Станция не подтвердила удаление.")
                    }
                }
            }
        }
        val version = if (item.state == "update") item.installed + "  →  " + item.version else item.version
        val info = listOf(item.group, version, item.size).filter { it.isNotBlank() }.joinToString("  ·  ")
        val description = listOf(info, if (item.state == "blocked") "Недоступно для этой станции" else "",
            item.description, item.changes.takeIf { item.state == "update" }.orEmpty()).filter { it.isNotBlank() }.joinToString("\n\n")
        tv.dialog(item.name, description, actions + tv.doneButton(), image = icon(item),
            sheet = Sheet.DETAIL, tint = badges[item.id]?.color ?: TvStyle.ice,
            publishedMenu = LibraryPage.PRODUCT)
    }

    private fun install(items: List<Product>) {
        if (busy) {
            progressDialog()
            return
        }
        tv.dismiss()
        busy = true
        pending.clear()
        progressVersion = -1
        pending.addAll(items)
        nextInstall()
    }

    private fun nextInstall() {
        val minimized = busy && progressVersion != -1 && tv.modalVersion != progressVersion
        val item = pending.removeFirst()
        installedApp = item
        progress = 0
        if (!minimized && tv.section == "market" && tv.foreground) progressDialog()
        tv.io.execute {
            val start = StationApi.post("panel", item.request())
            tv.ui.post {
                if (tv.isDestroyed) return@post
                if (!start.success()) finish(false, "Станция не подтвердила начало установки. Проверьте каталог.")
                else track(start!!)
            }
        }
    }

    private fun progressDialog() = with(tv) {
        dialog(installedApp?.name ?: "Установка приложения", "", listOf(Item("Свернуть") { dismiss() }), private = true,
            image = installedApp?.let { icon(it) }, sheet = Sheet.PROGRESS,
            tint = installedApp?.let { badges[it.id]?.color } ?: TvStyle.ice) {
            stageTitle = place(text("Подготовка", 44, medium = true), 465, 242, 615, 72)
            stageValue = place(text("$progress%", 53, TvStyle.ice, true).apply {
                gravity = android.view.Gravity.END or android.view.Gravity.CENTER_VERTICAL
            }, 1080, 237, 284, 80)
            place(View(tv).apply { background = surface(TvStyle.quiet, 10) }, 465, 341, 895, 18)
            progressFill = place(View(tv).apply {
                background = surface(TvStyle.ice, 10)
                pivotX = 0f
                scaleX = progress / 100f
            }, 465, 341, 895, 18)
            val note = if (pending.isEmpty()) "Можно закрыть окно. Установка продолжится." else
                "В очереди ещё " + pending.size
            place(text(note, 32, TvStyle.secondary), 465, 386, 905, 72)
        }
        progressVersion = modalVersion
    }

    private fun update(label: String, percent: Int) {
        progress = percent.coerceIn(0, 100)
        if (!tv.foreground) return
        if (tv.modalVersion == progressVersion) {
            stageTitle?.text = label
            stageValue?.text = if (label == "Загрузка" || label == "Чтение APK") "$progress%" else ""
            progressFill?.animate()?.scaleX(progress / 100f)?.setDuration(280)?.start()
        } else if (tv.section == "market") tv.notice("$label  ·  $progress%")
    }

    private fun track(state: JSONObject) {
        val target = installedApp
        if (target != null && state.optString("name") != target.name)
            return finish(false, "Задача изменилась. Проверьте список приложений.")
        val percent = state.optInt("percent").coerceIn(0, 100)
        when (state.optString("stage")) {
            "download" -> update("Загрузка", percent)
            "verify" -> update("Проверка файла", 100)
            "install" -> update("Установка", 100)
            "done" -> return finish(true)
            "failed" -> return finish(false, state.optString("message").take(230))
            else -> return finish(false, "Статус установки недоступен.")
        }
        tv.ui.postDelayed({
            if (!tv.isDestroyed && busy) tv.io.execute {
                val next = StationApi.post("panel", JSONObject().put("action", "progress"))
                tv.ui.post {
                    if (!tv.isDestroyed && busy) {
                        if (next.success()) track(next!!) else finish(false, "Не удалось получить состояние установки.")
                    }
                }
            }
        }, 650)
    }

    private fun finish(ok: Boolean, reason: String = "") {
        val app = installedApp
        if (ok && pending.isNotEmpty()) return nextInstall()
        pending.clear()
        busy = false
        if (tv.section != "market" || tv.isDestroyed) return
        tv.whenVisible {
            if (tv.section == "market") showCompletion(ok, reason, app)
        }
    }

    private fun showCompletion(ok: Boolean, reason: String, app: Product?) {
        val title = app?.name ?: "Приложение"
        if (tv.modalVersion == progressVersion && tv.dialogVisible) {
            if (ok) {
                val actions = mutableListOf<Item>()
                if (app != null && launcher(app.id) != null) actions += Item("Открыть") { tv.dismiss(); launch(app) }
                tv.dialog(title, "Приложение готово к работе.", actions + tv.doneButton(), image = app?.let(::icon),
                    sheet = Sheet.INSTALLED, tint = app?.let { badges[it.id]?.color } ?: TvStyle.ice)
            } else {
                tv.dialog("Установка не подтверждена", reason.ifEmpty { "Проверьте свободное место и подключение к сети." },
                    listOf(Item("Проверить каталог") { tv.dismiss(); enter(true) }, tv.doneButton()), private = true,
                    sheet = Sheet.ERROR)
            }
        }
        if (ok) enter(focus = title) else tv.notice(reason.ifBlank { "Установка не завершена" })
    }

    @Suppress("DEPRECATION")
    private fun localApk() {
        val pick = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("application/vnd.android.package-archive")
        fun phone() = tv.phone("Установка APK", caption = "Откройте «Приложения» и выберите APK на телефоне.")
        val choices = mutableListOf(Item("С телефона") { phone() })
        if (pick.resolveActivity(pm) != null) choices += Item("Выбрать файл") {
            tv.dismiss()
            runCatching { tv.startActivityForResult(pick, PICK_APK) }.onFailure { phone() }
        }
        tv.dialog("Установка APK", "Устанавливайте приложения только из источников, которым доверяете.",
            choices + tv.doneButton(), private = true)
    }

    fun document(uri: Uri) {
        if (busy || uri.scheme != "content") return
        tv.load({
            tv.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)
                ?.use { cursor ->
                    if (cursor.moveToFirst()) cursor.getString(0).orEmpty() to cursor.getLong(1) else null
                }
        }) { meta ->
            if (meta == null || !meta.first.endsWith(".apk", true) || meta.second !in 256..160L * 1024 * 1024)
                return@load tv.problem("Нужен APK размером до 160 МБ.")
            tv.confirm("Установить APK?", meta.first + "\n" + meta.second / 1024 + " КБ", "Установить") {
                if (busy) return@confirm
                installedApp = null
                busy = true
                progress = 0
                progressDialog()
                tv.io.execute {
                    val ok = runCatching { upload(uri, meta.first, meta.second) }.getOrDefault(false)
                    tv.ui.post { finish(ok, if (ok) "" else "Проверьте файл и статус приложения на станции.") }
                }
            }
        }
    }

    private fun upload(uri: Uri, name: String, size: Long): Boolean {
        val start = StationApi.post("apps/upload/init", JSONObject().put("name", name).put("size", size)) ?: return false
        val id = start.getString("uploadId")
        val params = JSONObject().put("uploadId", id)
        var finished = false
        try {
            val buffer = ByteArray(start.getInt("chunkSize").coerceIn(1024, 786432))
            requireNotNull(tv.contentResolver.openInputStream(uri)).buffered().use { input ->
                var offset = 0L
                while (offset < size) {
                    if (Thread.currentThread().isInterrupted) return false
                    val n = input.read(buffer, 0, minOf(size - offset, buffer.size.toLong()).toInt())
                    if (n <= 0) return false
                    val ack = StationApi.chunk("apps/upload/chunk?id=" + Uri.encode(id) + "&offset=$offset", buffer.copyOf(n))
                    offset += n
                    if (ack == null || !ack.success() || ack.optLong("received") != offset) return false
                    val pct = (offset * 100 / size).toInt()
                    tv.ui.post { update("Чтение APK", pct) }
                }
                check(input.read() == -1)
            }
            val task = StationApi.post("apps/upload/finish", params) ?: return false
            if (!task.success()) return false
            finished = true
            tv.ui.post { update("Установка", 100) }
            val job = Uri.encode(task.getString("jobId"))
            repeat(90) {
                Thread.sleep(1000)
                val result = StationApi.get("apps/upload/status?id=$job") ?: return false
                if (result.optString("state") != "installing") return result.success() && result.optString("state") == "done"
            }
            return false
        } finally {
            if (!finished) StationApi.post("apps/upload/abort", params)
        }
    }
}
