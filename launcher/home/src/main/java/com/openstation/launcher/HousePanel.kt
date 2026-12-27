package com.openstation.launcher

import android.graphics.Color
import android.view.Gravity
import android.view.View
import android.widget.TextView
import org.json.JSONObject

/** All reads and explicit user actions go through the local authenticated integration. */
internal class HousePanel(private val tv: StationLibraryActivity) {
    private enum class Tab(val title: String) {
        DASHBOARD("Обзор"), ROOMS("Комнаты"), DEVICES("Устройства"), GROUPS("Группы"), SCENES("Сценарии")
    }

    private var tab = Tab.DASHBOARD
    private var data: HouseSnapshot? = null
    private var roomId: String? = null
    private var selectedId: String? = null
    private var selectedGroup = false
    private var child = false
    private var reading = false
    private var writing = false
    private var sequence = 0
    private val poll = Runnable { read(false, true) }
    private val visible get() = tv.foreground && tv.section == "home" && !tv.isDestroyed

    fun enter() {
        tab = Tab.DASHBOARD
        selectedId = null
        roomId = null
        child = false
        data = null
        reading = false
        sequence++
        tv.screen("Дом", listOf(Item("Обновить") { read(true) }), listOf(
            entry("Обновить", "Запрашиваю устройства", "", HouseIcon.REFRESH, "Яндекс",
                "Подключаюсь", "Получаю данные от станции.", "refresh") { read(true) }
        ), "", presentation = Stage.HOUSE)
        read(false)
    }

    fun pause() = tv.ui.removeCallbacks(poll)
    fun resume() { if (visible && !reading && !writing) read(false, true) }

    private fun schedule() {
        pause()
        if (visible && data?.connected == true && data?.native != true) tv.ui.postDelayed(poll, 15_000)
    }

    private fun read(refresh: Boolean, quiet: Boolean = false) {
        if (!visible || reading || writing) return
        if (tv.dialogVisible || child) { schedule(); return }
        pause()
        reading = true
        val ticket = ++sequence
        if (!quiet) tv.notice("Обновляю данные…")
        tv.io.execute {
            if (tv.isDestroyed || tv.sleeping) {
                tv.ui.post { if (ticket == sequence) reading = false }
                return@execute
            }
            val suffix = if (refresh) "?refresh=1" else ""
            val result = runCatching { HouseSnapshot.parse(StationApi.get("yandex-iot/status$suffix", 13000)) }.getOrNull()
            tv.ui.post {
                if (ticket != sequence) return@post
                reading = false
                if (!visible) return@post
                if (tv.dialogVisible || child || writing) { schedule(); return@post }
                if (quiet && result == data && result != null) { schedule(); return@post }
                val first = data == null || data?.connected != true
                data = result
                schedule()
                if (result?.connected != true) {
                    selectedId = null
                    roomId = null
                }
                val previous = tv.houseFocus()
                render(if (first) null else previous.first)
                if (!first && previous.second >= 0) tv.houseTab(previous.second)
            }
        }
    }

    private fun phone() = tv.phone("Яндекс Умный дом", "/#home",
        "Откройте раздел «Дом» на телефоне и подключите аккаунт Яндекса.")

    private fun entry(title: String, subtitle: String, value: String, icon: HouseIcon, category: String,
                      intro: String, hint: String, key: String, on: Boolean? = null,
                      swatch: Int? = null, click: () -> Unit): Item =
        Item(title, subtitle, value, private = true,
            home = HomeCell(icon, category, intro, hint, on, swatch, key), click = click)

    private fun noData(error: Boolean) {
        val headline = if (error) "Дом недоступен" else "Подключите дом"
        val help = if (error) "Проверьте сеть и вход в аккаунт Яндекса." else
            "Откройте панель на телефоне и выберите «Дом»."
        if (error) {
            tv.screen("Дом", listOf(Item("Обновить") { read(true) }), listOf(
                entry("Повторить", "Получить данные", "", HouseIcon.REFRESH, "Яндекс", headline, help, "retry") { read(true) }
            ), "", presentation = Stage.HOUSE)
            return
        }
        val cards = listOf(
            entry("С телефона", "Показать QR-код", "", HouseIcon.PHONE, "Яндекс", headline, help, "phone") { phone() },
            entry("Обновить", "Проверить подключение", "", HouseIcon.REFRESH, "Яндекс", headline, help, "refresh") { read(true) }
        )
        tv.screen("Дом", listOf(Item("Подключение") { phone() }), cards, "",
            presentation = Stage.HOUSE)
    }

    private fun switch(next: Tab) {
        tab = next
        selectedId = null
        roomId = null
        child = false
        render()
    }

    private fun render(focus: String? = null) {
        val info = data ?: return noData(true)
        if (!info.connected) return noData(false)
        val sections = Tab.values().filterNot {
            info.native && ((it == Tab.SCENES && info.scenes.isEmpty()) ||
                (it == Tab.GROUPS && info.groups.isEmpty()) || (it == Tab.ROOMS && info.rooms.isEmpty()))
        }
        if (tab !in sections) tab = Tab.DASHBOARD
        val tabs = sections.map { section -> Item(section.title) { switch(section) } } +
            Item("Обновить") { read(true) }
        val room = roomId
        val device = (if (selectedGroup) info.groups else info.devices).firstOrNull { it.id == selectedId }
        if (selectedId != null && device == null) selectedId = null
        val roomName = if (room == "") "Без комнаты" else info.rooms[room].orEmpty()
        val cards = when {
            device != null -> controls(device)
            room != null -> (info.devices + info.groups).filter { it.room == room }.map { device(it) }
            tab == Tab.DEVICES -> info.devices.map { device(it) }
            tab == Tab.ROOMS -> rooms(info)
            tab == Tab.GROUPS -> info.groups.map { device(it) }
            tab == Tab.SCENES -> info.scenes.map { scene(it) }
            else -> overview(info)
        }
        val hint = when {
            device?.offline == true -> "Устройство не в сети. Доступны последние известные показания."
            device != null -> device.roomName
            room != null -> roomName
            else -> ""
        }
        val fallback = when {
            device != null -> "Нет доступных показаний"
            room != null -> "В комнате нет устройств"
            tab == Tab.ROOMS -> "Нет комнат"
            tab == Tab.GROUPS -> "Нет групп"
            tab == Tab.SCENES -> "Нет доступных сценариев"
            else -> "Нет устройств"
        }
        val visibleCards = cards.ifEmpty { listOf(
            entry("Обновить", "Получить данные", "", HouseIcon.REFRESH, "Яндекс", fallback,
                "Проверьте настройки в приложении Яндекса.", "refresh") { read(true) }) }
        val preferred = visibleCards.firstOrNull { it.home?.identity == focus }?.home?.identity
        val back: (() -> Unit)? = when {
            device != null -> ({ selectedId = null; render(id(device)) })
            room != null -> ({ roomId = null; render("room:$room") })
            tab != Tab.DASHBOARD -> ({ switch(Tab.DASHBOARD) })
            else -> null
        }
        val footer = listOf(if (info.native) "Через станцию" else "", hint).filter { it.isNotBlank() }.joinToString("   ·   ")
        tv.screen("Дом", tabs, visibleCards, footer, sections.indexOf(tab), preferred, back, Stage.HOUSE)
    }

    private fun id(device: HouseDevice) = (if (device.group) "group:" else "device:") + device.id

    private fun rooms(info: HouseSnapshot): List<Item> {
        val rooms = info.rooms.toMutableMap()
        if ((info.devices + info.groups).any { it.room.isEmpty() }) rooms[""] = "Без комнаты"
        return rooms.map { (id, name) ->
            val devices = info.devices.filter { it.room == id }
            val temp = devices.filterNot { it.offline }.flatMap { it.sensors }
                .firstOrNull { it.instance == "temperature" && it.value is Number }?.describe()
            val count = houseCount(devices.size, "устройство", "устройства", "устройств")
            val lights = devices.count { !it.offline && it.isLight && it.power == true }
            val offline = devices.count { it.offline }
            val detail = listOfNotNull(if (lights > 0) "Свет включён" else count,
                if (offline > 0) "Не в сети ($offline)" else null).joinToString("   ·   ")
            entry(name, count, temp.orEmpty(), HouseIcon.ROOM, "Комната", name, detail,
                "room:$id", on = lights > 0) { roomId = id; render() }
        }
    }

    private fun overview(info: HouseSnapshot): List<Item> {
        val allRooms = rooms(info)
        val scenes = info.scenes.take(2).map { scene(it) }
        val groups = info.groups.take(2).map { device(it) }
        val devices = info.devices.sortedByDescending { !it.offline && (it.power == true || it.sensors.isNotEmpty()) }
            .take(if (allRooms.isEmpty()) 6 else 3).map { device(it) }
        return allRooms.take(3) + devices + groups + scenes
    }

    private fun device(d: HouseDevice): Item {
        val count = if (d.group) houseCount(d.members.size, "устройство", "устройства", "устройств") else ""
        val caption = listOf(d.roomName, count).filter { it.isNotBlank() }.joinToString("   ·   ")
        val measurements = d.sensors.filter { it.value != null }.take(2)
            .joinToString("   ·   ") { it.label + "  " + it.describe() }
        val sub = caption.ifBlank { if (d.group) "Группа" else if (d.controls.isEmpty()) "Датчик" else "Устройство" }
        return entry(d.name, sub, d.summary, d.icon, sub, d.name,
            if (d.offline) "Не в сети" else measurements.ifBlank { d.summary }, id(d),
            if (d.offline) null else d.power) {
            selectedId = d.id
            selectedGroup = d.group
            render()
        }
    }

    private fun scene(scene: HouseScene): Item = entry(scene.name, "Запуск с подтверждением", "",
        HouseIcon.SCENE, "Сценарий", scene.name, "Перед запуском появится подтверждение.", "scene:" + scene.id) {
        tv.confirm("Запустить сценарий?", "«" + scene.name + "» может изменить состояние сразу нескольких устройств.", "Запустить") {
            send(JSONObject().put("scenarioId", scene.id))
        }
    }

    private fun controls(device: HouseDevice): List<Item> {
        val members = if (!device.group) "" else data?.devices.orEmpty().filter { it.id in device.members }
            .joinToString(", ") { it.name }
        val entries = (device.controls + device.sensors).map { field ->
            val controllable = !field.readOnly && !device.readOnly && !device.offline && (
                field.permits(true) || field.range != null && field.permits(field.range.min) ||
                    field.modes.any { field.permits(it) } || field.permits(0))
            val isPower = field.instance == "on"
            val label = when {
                !controllable || !isPower -> field.label
                field.value == true -> "Выключить"
                field.value == false -> "Включить"
                else -> "Питание"
            }
            val hint = if (device.offline) "Последнее показание" else if (controllable) "Изменить" else "Показание"
            val key = field.type + ":" + field.instance
            entry(label, hint, field.describe(), field.icon, if (device.group) "Группа" else device.roomName,
                device.name, field.label + "   ·   " + field.describe(), key, field.value as? Boolean) {
                if (controllable) change(device, field)
                else tv.dialog(field.label, device.name + "\n" + hint + "   ·   " + field.describe(),
                    listOf(tv.doneButton()), private = true)
            }
        }
        device.reading?.let { reading ->
            return entries + entry(reading.button, "Запросить у станции", "", reading.icon, device.roomName,
                device.name, "Нажмите ОК, чтобы получить показание.", "reading:" + reading.instance) {
                readValue(device)
            }
        }
        if (members.isBlank()) return entries
        return entries + entry("Состав группы", "Посмотреть устройства", "", HouseIcon.GROUP, "Группа",
            device.name, members, "members") {
            tv.dialog(device.name, members, listOf(tv.doneButton()), private = true)
        }
    }

    private fun readValue(device: HouseDevice): Unit = with(tv) {
        if (!visible || writing || dialogVisible || selectedId != device.id || selectedGroup) return@with
        val reading = device.reading ?: return@with
        val body = device.readingRequest() ?: return@with
        dialog("Запрашиваю показание…", device.name, listOf(Item("Закрыть") { dismiss() }), private = true)
        val stamp = modalVersion
        // Only a button press enters this path. Never cache this response as a target temperature.
        load({
            if (sleeping || isDestroyed) null else runCatching {
                reading.describe(StationApi.post("yandex-iot/reading", body, 16000))
            }.getOrNull()
        }) { value ->
            if (!visible || stamp != modalVersion || selectedId != device.id) return@load
            if (value == null) {
                dialog("Показание недоступно", "Не удалось получить ответ от устройства.",
                    listOf(doneButton(), Item("Повторить") { dismiss(); readValue(device) }),
                    private = true, sheet = Sheet.ERROR)
            } else {
                dialog(reading.label, device.name, listOf(doneButton()), private = true) {
                    place(text(value, 106, TvStyle.ice, true).apply {
                        gravity = Gravity.CENTER
                    }, 70, 260, 1220, 205)
                }
            }
        }
    }

    private fun change(device: HouseDevice, field: HouseField) {
        val known = field.value as? Boolean
        when {
            field.permits(true) && known != null -> applyValue(device, field, !known)
            field.permits(true) -> tv.dialog(device.name, "Текущее состояние неизвестно. Выберите действие.",
                listOf(Item("Отмена") { tv.dismiss() }, Item("Включить") { applyValue(device, field, true) },
                    Item("Выключить") { applyValue(device, field, false) }), private = true)
            field.instance == "rgb" -> {
                val choices = linkedMapOf("Белый" to 0xFFFFFF, "Тёплый" to 0xFFCA80, "Рассвет" to 0xFF7351,
                    "Мята" to 0x51FFC5, "Голубой" to 0x63B6FF, "Лавандовый" to 0xBD8BFF)
                options(device, field, choices.map { it.key to it.value })
            }
            field.modes.isNotEmpty() -> options(device, field, field.modes.map { field.describe(it) to it })
            field.range != null -> range(device, field, field.range)
        }
    }

    private fun options(device: HouseDevice, field: HouseField, choices: List<Pair<String, Any>>) {
        child = true
        fun close() { child = false; render(field.type + ":" + field.instance) }
        val entries = choices.map { (name, value) ->
            val selected = value.toString() == field.value.toString()
            entry(name, if (selected) "Выбрано" else field.label, "", field.icon, field.label, device.name, name,
                "mode:$name", selected, if (value is Int) value or Color.BLACK else null) {
                close()
                applyValue(device, field, value, name)
            }
        }
        tv.screen("Дом", listOf(Item("К устройству") { close() }), entries,
            "Выберите значение", back = { close() }, presentation = Stage.HOUSE)
    }

    private fun range(device: HouseDevice, field: HouseField, range: Adjustment) = with(tv) {
        var value = ((field.value as? Number)?.toDouble() ?: range.min).coerceIn(range.min, range.max)
        val current = value
        var output: TextView? = null
        var fill: View? = null
        val adjust: (Int) -> Unit = { sign ->
            value = range.shift(value, sign)
            output?.text = field.describe(value)
            fill?.animate()?.scaleX(((value - range.min) / (range.max - range.min)).toFloat())?.setDuration(105)?.start()
        }
        dialog(field.label, device.name + "   ·   Сейчас " + field.describe().replaceFirstChar { it.lowercase() },
            listOf(Item("Применить") {
                if (field.value != null && value == current) dismiss() else applyValue(device, field, value)
            }), private = true) {
            output = place(text(field.describe(value), 70, TvStyle.ice, true).apply {
                gravity = Gravity.CENTER
            }, 108, 281, 1144, 97)
            place(View(tv).apply { background = surface(TvStyle.quiet, 8) }, 100, 403, 1160, 15)
            fill = place(View(tv).apply {
                background = surface(TvStyle.ice, 8)
                pivotX = 0f
                scaleX = ((value - range.min) / (range.max - range.min)).toFloat()
            }, 100, 403, 1160, 15)
            place(text(field.describe(range.min), 33, TvStyle.secondary), 100, 433, 300, 58)
            place(text(field.describe(range.max), 33, TvStyle.secondary).apply {
                gravity = Gravity.CENTER_VERTICAL or Gravity.END
            }, 960, 433, 300, 58)
            place(text("Влево и вправо для изменения", 31, TvStyle.secondary).apply {
                gravity = Gravity.CENTER
            }, 207, 473, 946, 62)
        }
        adjustValue = adjust
    }

    private fun applyValue(device: HouseDevice, field: HouseField, value: Any, title: String = field.describe(value)) {
        val body = device.action(field, value)
        if (body == null || writing) return
        tv.dismiss()
        if (device.requiresConfirmation(field)) {
            val label = if (device.group) "Изменить всю группу?" else "Изменить устройство?"
            val change = if (field.instance == "on") (if (value == true) "Включить" else "Выключить")
                else field.label + "   ·   " + title
            tv.confirm(label, device.name + "\n" + change, "Подтвердить") { send(body) }
        } else send(body)
    }

    private fun send(body: JSONObject) {
        if (writing || !visible) return
        tv.dismiss()
        pause()
        writing = true
        val ticket = ++sequence
        reading = false
        tv.notice("Жду ответа от Яндекса…")
        // A mutation is submitted exactly once. Never infer success from a transport acknowledgement.
        tv.io.execute {
            val reply = runCatching { StationApi.post("yandex-iot/action", body, 16000) }.getOrNull()
            tv.ui.post {
                writing = false
                if (tv.isDestroyed || tv.isFinishing) return@post
                tv.whenVisible {
                    if (ticket != sequence || !visible) return@whenVisible
                    val partial = reply?.optBoolean("partial") == true
                    if (reply?.opt("ok") == true && reply.success() && !partial) {
                        tv.notice("Команда принята")
                        read(true, true)
                    } else {
                        val reason = if (partial) "Команда выполнена частично. Проверьте устройства." else
                            "Результат не подтверждён. Проверьте состояние устройства в приложении Яндекса."
                        tv.notice(reason)
                        tv.dialog("Проверьте дом", reason, listOf(Item("Обновить") {
                            tv.dismiss()
                            read(true)
                        }, tv.doneButton()), private = true, sheet = Sheet.ERROR)
                        schedule()
                    }
                }
            }
        }
    }
}
