package com.openstation.launcher

import android.graphics.Color
import android.net.Uri
import android.widget.ImageView
import org.json.JSONObject

internal class StationPlayer(private val tv: StationLibraryActivity) {
    private var provider = "yandex"
    private var providers = emptyList<JSONObject>()
    private var trackLoaded = false
    private var position = 0L
    private var duration = 0L
    private var like = false
    private var radioStations = emptyList<JSONObject>()
    private var radioFilter = "Все"
    private var pollToken = 0

    private fun updateNow(data: JSONObject?) {
        val state = data?.optJSONObject("music") ?: return
        trackLoaded = state.optString("title").isNotBlank()
        position = state.optLong("positionMs")
        duration = state.optLong("durationMs")
        like = state.optBoolean("liked")
        tv.now(Playback.parse(state, android.os.SystemClock.elapsedRealtime()))
    }

    private var scheduledPoll: Runnable? = null

    fun resume(delay: Long = 0L) {
        pause()
        val token = pollToken
        fun next() {
            if (token != pollToken || tv.isDestroyed || !tv.foreground ||
                tv.section !in setOf("music", "radio")) return
            tv.io.execute {
                val status = StationApi.get("radio/state")
                tv.ui.post {
                    if (token == pollToken && !tv.isDestroyed) {
                        updateNow(status)
                        scheduledPoll?.let { tv.ui.postDelayed(it, 3500) }
                    }
                }
            }
        }
        scheduledPoll = Runnable { next() }.also { tv.ui.postDelayed(it, delay) }
    }
    fun pause() {
        pollToken++
        scheduledPoll?.let { tv.ui.removeCallbacks(it) }
        scheduledPoll = null
    }

    fun music() {
        val label = providers.firstOrNull { it.optString("id") == provider }?.optString("name") ?: "Музыка"
        tv.screen("Музыка", listOf(
            Item("Плеер") { music() }, Item("Поиск") { search() },
            Item("Коллекция") { collection() }, Item("Сервисы") { services() },
            Item("Подключить") { login() }, Item("Действия") { controls() }
        ), listOf(
            Item("Предыдущий", "Вернуться к треку", "Назад") { control("prev") },
            Item("Играть / пауза", "Управление треком", label, alternate = { controls() }) {
                control(if (trackLoaded) "play_pause" else "play_my_wave")
            },
            Item("Следующий", "Перейти вперёд", "Дальше") { control("next") },
            Item("Моя волна") { control("play_my_wave") },
            Item("Мне нравится") { control("play_liked") },
            Item("Радио") { tv.openSection("radio", true) }
        ), "", preferred = "Играть / пауза", presentation = Stage.MUSIC)
        tv.load({ StationApi.get("music/provider") }) { reply ->
            if (reply.success()) {
                providers = reply!!.rows("services").filter { it.optString("id") != "radio" }
                provider = reply.optString("provider", provider).takeUnless { it == "radio" } ?: "yandex"
            } else tv.notice("Сервис музыки пока недоступен")
        }
        if (tv.foreground) resume()
    }

    private fun control(action: String, query: String? = null, offset: Long? = null) {
        val body = JSONObject().put("action", action).put("service", provider).put("fromUi", true).put("open_ui", false)
        if (!query.isNullOrBlank()) body.put("query", query)
        if (offset != null) body.put("seconds", (position + offset).coerceIn(0, duration) / 1000).put("relative", false)
        tv.runAction("music/control", body, "Команда передана плееру")
    }

    private fun controls() {
        val list = mutableListOf(
            Item("Мне нравится", if (like) "Уже в коллекции" else "Добавить трек", "Коллекция") { control("like") },
            Item("Не нравится", "Изменить рекомендации", "Коллекция") { control("dislike") },
            Item("Остановить", "Завершить воспроизведение", "Плеер") { control("stop") }
        )
        if (duration > 0) {
            list += Item("Назад на 30 с", "Перемотка", "Плеер") { control("seek", offset = -30000) }
            list += Item("Вперёд на 30 с", "Перемотка", "Плеер") { control("seek", offset = 30000) }
        }
        if (provider == "yandex") list += Item("Перемешать", "Изменить порядок", "Очередь") { control("shuffle") }
        tv.screen("Сейчас играет", listOf(Item("К плееру") { music() }), list, "", back = { music() },
            publishedPage = LibraryPage.ACTIONS)
    }

    private fun services() {
        val entries = providers.map { service ->
            val id = service.optString("id")
            val title = service.optString("name")
            val active = provider == id
            Item(title, if (active) "Основной сервис" else "Сделать основным", if (active) "Выбран" else "Сервис") {
                tv.confirm("Выбрать $title?", "Сервис станет основным для пульта и голосовых команд.", "Выбрать") {
                    tv.runAction("music/provider", JSONObject().put("provider", id), "Сервис выбран") {
                        provider = id
                        music()
                    }
                }
            }
        }
        tv.screen("Музыкальные сервисы", listOf(Item("К плееру") { music() }, Item("Подключить") { login() }),
            entries, if (entries.isEmpty()) "Список пока недоступен. Вернитесь к плееру для обновления." else "",
            back = { music() }, publishedPage = LibraryPage.SERVICES)
    }

    private fun search() = tv.ask("Трек, альбом или исполнитель") { query ->
        if (provider != "yandex") {
            tv.dialog("Поиск", query, listOf(Item("Включить") { control("play_query", query) },
                Item("Отмена") { tv.dismiss() }), private = true)
        } else results("Результаты", "ym_search", JSONObject().put("query", query).put("type", "all"))
    }

    private fun collection() {
        if (provider != "yandex") {
            tv.dialog("Моя коллекция", "Включить избранное подключённого сервиса?",
                listOf(Item("Слушать") { control("play_liked") }, tv.doneButton()))
            return
        }
        val sections = mapOf("Мне нравится" to "liked", "Плейлисты" to "my_playlists",
            "Исполнители" to "my_artists", "Альбомы" to "my_albums")
        tv.screen("Коллекция", listOf(Item("К плееру") { music() }, Item("Поиск") { search() }),
            sections.map { (name, kind) -> Item(name, "Показать список", "Моя музыка") {
                results(name, "ym_collection", JSONObject().put("kind", kind))
            } } + Item("Плейлист дня", "Начать воспроизведение", "Для вас") {
                tv.runAction("music/ym_play_exact", JSONObject().put("kind", "playlist_of_the_day"), "Команда передана плееру")
            }, "", back = { music() }, publishedPage = LibraryPage.COLLECTION)
    }

    private fun results(title: String, endpoint: String, args: JSONObject) {
        tv.notice("Загружаю…")
        tv.load({ StationApi.post("music/$endpoint", args.put("limit", 24), 15000) }) { reply ->
            if (!reply.success()) {
                if (reply?.optBoolean("authRequired") == true) login()
                else tv.problem("Сервис не ответил. Проверьте подключение и вход в аккаунт.")
                return@load
            }
            val items = mutableListOf<Item>()
            fun read(key: String, kind: String, heading: String) {
                for (entry in reply!!.rows(key)) {
                    val id = entry.optString("id").ifBlank { entry.optString("kind") }
                    val name = entry.optString("title").ifBlank { entry.optString("name") }
                    if (name.isBlank() || id.isBlank()) continue
                    val artist = entry.optString("artist").ifBlank { entry.optString("owner") }
                    items += Item(name, artist, heading, private = true) {
                        val command = JSONObject().put("kind", kind).put("id", id).put("label", name)
                        if (entry.has("uid")) command.put("uid", entry.optString("uid"))
                        tv.runAction("music/ym_play_exact", command, "Команда передана плееру")
                    }
                }
            }
            read("tracks", "track", "Трек")
            read("items", "track", "Трек")
            read("artists", "artist", "Исполнитель")
            read("albums", "album", "Альбом")
            read("playlists", "playlist", "Плейлист")
            read("podcasts", "podcast", "Подкаст")
            tv.screen(title, listOf(Item("К плееру") { music() }, Item("Поиск") { search() },
                Item("Коллекция") { collection() }), items, if (items.isEmpty()) "Ничего не найдено" else "",
                back = { if (endpoint == "ym_search") music() else collection() },
                publishedPage = LibraryPage.RESULTS)
        }
    }

    private fun login() {
        tv.dialog("Подключить музыку", "Подключите сервис с телефона или войдите в Яндекс по коду.",
            listOf(Item("Вход в Яндекс") { yandexCode() }, Item("С телефона") {
                tv.phone("Музыка", caption = "На телефоне откройте «Музыка» и выберите нужный сервис.")
            }, tv.doneButton()), private = true)
    }

    private fun yandexCode() {
        tv.dialog("Вход в Яндекс", "Запрашиваю код…", listOf(tv.doneButton()), private = true)
        val stamp = tv.modalVersion
        tv.load({ StationApi.post("music/yandex/oauth/start", JSONObject(), 12500) }) { reply ->
            if (tv.modalVersion != stamp) return@load
            val code = reply?.optString("user_code").orEmpty()
            val device = reply?.optString("device_code").orEmpty()
            if (!reply.success() || code.isEmpty() || device.isEmpty()) return@load tv.problem("Не удалось получить код входа.")
            val verify = "https://ya.ru/device"
            with(tv) {
                dialog("Вход в Яндекс", "", listOf(Item("Отмена") { dismiss() }), private = true) {
                    place(ImageView(tv).apply {
                        setImageBitmap(QrGenerator.generateBitmap(verify, px(310)))
                        background = surface(Color.WHITE, 28)
                        setPadding(px(24), px(24), px(24), px(24))
                    }, 72, 179, 366, 366)
                    place(text("Откройте ya.ru/device и введите код", 40, lines = 2), 500, 198, 740, 128)
                    place(text(code, 77, TvStyle.ice, true), 500, 345, 740, 126)
                }
            }
            pollLogin(device, tv.modalVersion, reply!!.optInt("interval", 5).coerceIn(5, 30), 60)
        }
    }

    private fun pollLogin(code: String, stamp: Int, delaySeconds: Int, remaining: Int) {
        tv.ui.postDelayed({
            if (stamp != tv.modalVersion || tv.isDestroyed) return@postDelayed
            tv.load({ StationApi.post("music/yandex/oauth/poll", JSONObject().put("device_code", code), 12000) }) {
                if (stamp != tv.modalVersion) return@load
                when {
                    it?.optString("status") == "authorized" -> { tv.dismiss(); tv.notice("Сервис подключён") }
                    it?.optString("status") == "pending" && remaining > 1 ->
                        pollLogin(code, stamp, delaySeconds, remaining - 1)
                    else -> tv.problem("Код входа недействителен. Запросите новый.")
                }
            }
        }, delaySeconds * 1000L)
    }

    fun radio() {
        radioBrowser()
        if (tv.foreground) resume(3500)
        tv.load({ StationApi.get("radio/state") }) { reply ->
            if (!reply.success()) return@load tv.problem("Список радиостанций недоступен.") { radio() }
            radioStations = reply!!.rows("stations")
            radioBrowser()
            updateNow(reply)
        }
    }

    private fun radioBrowser() {
        val actions = listOf(
            Item("Все") { radioFilter = "Все"; radioBrowser() },
            Item("Избранное") { radioFilter = "Избранное"; radioBrowser() },
            Item("Жанры") { genres() }, Item("Поиск") { findStation() },
            Item("Плеер") { radioControls() },
            Item("Добавить") { addStation() }
        )
        val list = radioStations.filter { when (radioFilter) {
            "Все" -> true
            "Избранное" -> it.optBoolean("favorite")
            else -> it.optString("genre") == radioFilter
        } }
        tv.screen("Радио", actions, list.map { station(it, false) }, when {
            list.isEmpty() -> "Нет станций в этом разделе"
            else -> "Удерживайте OK, чтобы изменить избранное"
        }, when (radioFilter) { "Все" -> 0; "Избранное" -> 1; else -> 2 },
            back = if (radioFilter != "Все") ({ radioFilter = "Все"; radioBrowser() }) else null,
            presentation = if (list.isNotEmpty()) Stage.RADIO else Stage.LIST, publishedPage = LibraryPage.RADIO)
    }

    private fun station(st: JSONObject, online: Boolean): Item {
        val title = st.optString("name")
        val tag = st.optString("genre").ifBlank { "Радио" }
        val rate = st.optInt("bitrate")
        val format = listOf(st.optString("codec"), if (rate > 0) "$rate кбит/с" else "")
            .filter { it.isNotBlank() }.joinToString("  ·  ")
        return Item(title, format.ifEmpty { "Прямой эфир" },
            tag, private = !online && st.optBoolean("custom", true), alternate = { editStation(st, online) },
            feature = Showcase(favorite = st.optBoolean("favorite"))) {
            val payload = JSONObject().put("name", title).put("genre", st.optString("genre"))
                .put("id", st.optString("id")).put("url", st.optString("url")).put("openUi", false)
            tv.runAction("radio/play", payload, "Подключаюсь к станции")
        }
    }

    private fun editStation(st: JSONObject, online: Boolean) {
        val title = st.optString("name")
        val favorite = st.optBoolean("favorite")
        val actions = mutableListOf(Item(if (favorite && !online) "Убрать из избранного" else "В избранное") {
            val body = if (online) JSONObject().put("action", "add").put("url", st.optString("url"))
                .put("name", title).put("genre", st.optString("genre")).put("favorite", true)
            else JSONObject().put("action", "favorite").put("id", st.optString("id")).put("favorite", !favorite)
            tv.runAction("radio/stations", body, "Избранное обновлено") { radio() }
        })
        if (!online) actions += Item("Удалить") {
            tv.confirm("Удалить станцию?", title, "Удалить") {
                tv.runAction("radio/stations", JSONObject().put("action", "delete").put("id", st.optString("id"))) { radio() }
            }
        }
        tv.dialog(title, st.optString("genre"), actions + tv.doneButton())
    }

    private fun radioControls() {
        val choices = mapOf("Предыдущая" to "prev", "Играть / пауза" to "toggle", "Следующая" to "next", "Остановить" to "stop")
        tv.dialog("Прямой эфир", "Переключайте станции и управляйте воспроизведением.", choices.map { (label, action) ->
            Item(label) {
                tv.runAction("radio/command", JSONObject().put("action", action).put("favoritesOnly", radioFilter == "Избранное"))
            }
        }, publishedMenu = LibraryPage.RADIO_MENU)
    }

    private fun genres() {
        val all = radioStations.map { it.optString("genre") }.filter { it.isNotBlank() }.distinct()
        val publicGenres = radioStations.filterNot { it.optBoolean("custom", true) }.map { it.optString("genre") }
        tv.screen("Жанры", listOf(Item("К радио") { radioBrowser() }), all.map { name ->
            Item(name, "", "Радио", private = name !in publicGenres) { radioFilter = name; radioBrowser() }
        }, "", back = { radioBrowser() }, publishedPage = LibraryPage.GENRES)
    }

    private fun addStation() {
        tv.ask("Название радиостанции", "Далее") { name ->
            tv.ask("Адрес потока", "Сохранить") { url ->
                if (Uri.parse(url).scheme !in setOf("https", "http")) tv.problem("Укажите адрес HTTP или HTTPS.")
                else tv.runAction("radio/stations", JSONObject().put("action", "add")
                    .put("name", name).put("url", url).put("favorite", true)) { radio() }
            }
        }
    }

    private fun findStation() {
        tv.ask("Название радиостанции") { query ->
            tv.notice("Ищу в интернете…")
            tv.load({ StationApi.get("radio/search?q=" + Uri.encode(query) + "&limit=36", 15000) }) { reply ->
                val found = reply?.rows("stations").orEmpty().filter { it.optString("name").isNotBlank() }
                tv.screen("Радиостанции", listOf(Item("К радио") { radioBrowser() },
                    Item("Новый поиск") { findStation() }), found.map { station(it, true) },
                    if (found.isEmpty()) "Ничего не найдено" else "Удерживайте OK, чтобы добавить в избранное",
                    back = { radioBrowser() }, publishedPage = LibraryPage.STATIONS)
            }
        }
    }
}
