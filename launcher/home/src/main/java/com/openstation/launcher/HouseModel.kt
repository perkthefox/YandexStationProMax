package com.openstation.launcher

import org.json.JSONObject
import java.math.BigDecimal
import kotlin.math.*

internal enum class HouseIcon { HOUSE, ROOM, LIGHT, TEMPERATURE, HUMIDITY, SWITCH, SENSOR, GROUP, SCENE, LOCK, CLIMATE, REFRESH, PHONE, COLOR }
internal data class HomeCell(
    val icon: HouseIcon, val eyebrow: String, val intro: String, val hint: String,
    val on: Boolean? = null, val swatch: Int? = null, val identity: String = ""
)

private val identifier = Regex("[a-zA-Z0-9._-]{1,128}")
private val junk = Regex("[\\p{Cc}\\p{Cf}]+")
internal fun JSONObject.plain(name: String): String =
    (opt(name) as? String).orEmpty().replace(junk, " ").trim().take(105)
private fun JSONObject.number(name: String): Double? = (opt(name) as? Number)?.toDouble()?.takeIf { it.isFinite() }
private fun JSONObject.strings(name: String): List<String> {
    val array = optJSONArray(name) ?: return emptyList()
    return (0 until array.length()).mapNotNull { (array.opt(it) as? String)?.takeIf(String::isNotBlank) }.distinct()
}

internal fun decimal(value: Double): String =
    BigDecimal.valueOf(value).stripTrailingZeros().toPlainString().replace('.', ',').replace('-', '−')

internal data class Adjustment(val min: Double, val max: Double, val step: Double) {
    fun shift(start: Double, direction: Int): Double {
        val n = (start - min) / step
        val slot = if (direction > 0) floor(n + 1e-8) + 1 else ceil(n - 1e-8) - 1
        return BigDecimal.valueOf(min).add(BigDecimal.valueOf(step).multiply(BigDecimal.valueOf(slot)))
            .toDouble().coerceIn(min, max)
    }
    fun accepts(value: Double) = value.isFinite() && value in min..max &&
        abs((value - min) / step - round((value - min) / step)) < 1e-6
}

internal data class HouseField(
    val type: String, val instance: String, val value: Any?, val unit: String = "",
    val range: Adjustment? = null, val modes: List<String> = emptyList(), val restricted: Boolean = false
) {
    val readOnly get() = restricted || type.startsWith("devices.properties.")
    val label get() = when (instance) {
        "on" -> "Питание"
        "brightness" -> "Яркость"
        "temperature" -> if (readOnly) "Температура" else "Заданная температура"
        "temperature_k" -> "Цветовая температура"
        "rgb" -> "Цвет"
        "scene" -> "Световой режим"
        "humidity" -> "Влажность"
        "pressure" -> "Давление"
        "illumination" -> "Освещённость"
        "co2_level" -> "Уровень CO₂"
        "pm2.5_density" -> "Частицы PM2,5"
        "pm10_density" -> "Частицы PM10"
        "tvoc" -> "Летучие вещества"
        "power" -> "Мощность"
        "voltage" -> "Напряжение"
        "amperage" -> "Сила тока"
        "battery_level" -> "Заряд"
        "open" -> "Открытие"
        "motion" -> "Движение"
        "water_leak" -> "Протечка"
        "smoke" -> "Дым"
        "gas" -> "Газ"
        "vibration" -> "Вибрация"
        "button" -> "Кнопка"
        "fan_speed" -> "Скорость"
        "thermostat" -> "Режим работы"
        "work_speed" -> "Скорость работы"
        "volume" -> "Громкость"
        "mute" -> "Без звука"
        "oscillation" -> "Поворот"
        "backlight" -> "Подсветка"
        "controls_locked" -> "Блокировка"
        "pause" -> "Пауза"
        "input_source" -> "Источник сигнала"
        "channel" -> "Канал"
        "cleanup_mode" -> "Режим уборки"
        else -> instance.replace('_', ' ').replaceFirstChar { it.uppercase() }
    }
    val suffix get() = when (unit.substringAfterLast('.')) {
        "celsius" -> " °C"
        "fahrenheit" -> " °F"
        "kelvin" -> " К"
        "percent" -> " %"
        "volt" -> " В"
        "ampere" -> " А"
        "watt" -> " Вт"
        "kilowatt_hour" -> " кВт·ч"
        "lux" -> " лк"
        "ppm" -> " ppm"
        "mmhg" -> " мм рт. ст."
        "pascal" -> " Па"
        "atm" -> " атм"
        "microgram_per_cubic_meter" -> " мкг/м³"
        else -> when (instance) {
            "temperature" -> " °C"
            "temperature_k" -> " К"
            "brightness", "humidity", "battery_level" -> " %"
            "illumination" -> " лк"
            "co2_level" -> " ppm"
            else -> ""
        }
    }

    val icon get() = when (instance) {
        "temperature", "temperature_k" -> HouseIcon.TEMPERATURE
        "brightness", "illumination", "backlight" -> HouseIcon.LIGHT
        "humidity", "water_leak" -> HouseIcon.HUMIDITY
        "on" -> HouseIcon.SWITCH
        "rgb" -> HouseIcon.COLOR
        "open", "controls_locked" -> HouseIcon.LOCK
        "thermostat", "fan_speed" -> HouseIcon.CLIMATE
        else -> HouseIcon.SENSOR
    }

    fun describe(v: Any? = value): String = when (v) {
        is Number -> if (instance == "rgb") String.format("#%06X", v.toInt() and 0xffffff) else decimal(v.toDouble()) + suffix
        is Boolean -> if (v) "Включено" else "Выключено"
        is String -> when (v) {
            "opened", "open" -> "Открыто"
            "closed" -> "Закрыто"
            "detected" -> "Обнаружено"
            "not_detected" -> "Не обнаружено"
            "normal" -> "В норме"
            "low" -> "Низкий"
            "medium" -> "Средний"
            "high" -> "Высокий"
            "dry" -> if (instance == "water_leak") "Сухо" else "Осушение"
            "leak" -> "Обнаружена протечка"
            "click" -> "Нажатие"
            "double_click" -> "Двойное нажатие"
            "long_press" -> "Удержание"
            "auto" -> "Автоматически"
            "heat" -> "Обогрев"
            "cool" -> "Охлаждение"
            "fan_only" -> "Вентиляция"
            "turbo" -> "Турбо"
            "eco" -> "Экономичный"
            "quiet" -> "Тихий"
            "sleep" -> "Ночной"
            "on" -> "Включено"
            "off" -> "Выключено"
            else -> v.take(65).ifBlank { "Нет данных" }
        }
        else -> "Нет данных"
    }

    fun permits(v: Any): Boolean = !readOnly && when (type) {
        "devices.capabilities.on_off" -> instance == "on" && v is Boolean
        "devices.capabilities.toggle" -> v is Boolean
        "devices.capabilities.range" -> v is Number && range?.accepts(v.toDouble()) == true &&
            (instance != "brightness" || v.toDouble() in 1.0..100.0)
        "devices.capabilities.mode" -> v is String && v in modes
        "devices.capabilities.color_setting" -> when (instance) {
            "rgb" -> v is Int && v in 0..0xffffff
            "scene" -> v is String && v in modes
            "temperature_k" -> v is Number && range?.accepts(v.toDouble()) == true
            else -> false
        }
        else -> false
    }

    companion object {
        fun parse(row: JSONObject, device: JSONObject, property: Boolean): HouseField? {
            val type = row.plain("type")
            val instance = row.plain("instance").ifBlank { if (type == "devices.capabilities.on_off") "on" else "" }
            if (!identifier.matches(instance) || !type.startsWith(if (property) "devices.properties." else "devices.capabilities."))
                return null
            val v = row.opt("value")
            val value = when (v) {
                is Boolean -> v
                is String -> row.plain("value")
                is Number -> v.takeIf { it.toDouble().isFinite() }
                else -> null
            }
            val min = row.number("min") ?: when (instance) {
                "temperature" -> device.number("tempMin")
                "brightness" -> 1.0
                else -> null
            }
            val max = row.number("max") ?: when (instance) {
                "temperature" -> device.number("tempMax")
                "brightness" -> 100.0
                else -> null
            }
            val step = row.number("precision") ?: 1.0
            val adjust = if (min != null && max != null && min < max && step > 0 && step <= max - min &&
                (max - min) / step <= 1_000_000) Adjustment(min, max, step) else null
            return HouseField(type, instance, value, row.plain("unit"), adjust, row.strings("modes"),
                row.opt("readOnly") == true || row.opt("randomAccess") == false)
        }
    }
}

/** One-shot native measurements are independent of the writable capability values. */
internal enum class HouseReading(val instance: String, private val unit: String, val button: String) {
    LIGHT("brightness", "unit.percent", "Узнать яркость"),
    AC("temperature", "unit.temperature.celsius", "Узнать температуру");

    private val field = HouseField("devices.properties.float", instance, null, unit)
    val label get() = field.label
    val icon get() = field.icon

    fun describe(reply: JSONObject?): String? {
        if (reply?.opt("ok") != true || !reply.success() || reply.opt("unit") != unit) return null
        val value = reply.number("value") ?: return null
        if (this == LIGHT && value !in 0.0..100.0) return null
        return field.describe(value)
    }
}

internal data class HouseDevice(
    val id: String, val name: String, val type: String, val room: String, val roomName: String,
    val state: String, val group: Boolean, val members: List<String>, val controls: List<HouseField>,
    val sensors: List<HouseField>, val readOnly: Boolean, private val nativeOnOff: Boolean
) {
    val reading: HouseReading? get() = when {
        !nativeOnOff || readOnly || group || state != "online" || !identifier.matches(id) -> null
        type == "devices.types.light" -> HouseReading.LIGHT
        type == "devices.types.thermostat.ac" -> HouseReading.AC
        else -> null
    }

    fun readingRequest(): JSONObject? = reading?.let {
        JSONObject().put("device_id", id).put("instance", it.instance)
    }

    val offline get() = state == "offline"
    val power get() = controls.firstOrNull { it.instance == "on" }?.value as? Boolean
    val isLight get() = type == "devices.types.light" || type.startsWith("devices.types.light.")
    val icon get() = when {
        group -> HouseIcon.GROUP
        isLight -> HouseIcon.LIGHT
        type.contains("thermostat") || type.contains("air_conditioner") -> HouseIcon.CLIMATE
        type.contains("lock") -> HouseIcon.LOCK
        sensors.isNotEmpty() && controls.isEmpty() -> sensors.first().icon
        controls.isNotEmpty() -> HouseIcon.SWITCH
        else -> HouseIcon.SENSOR
    }

    val summary: String get() {
        if (offline) return "Не в сети"
        val state = mutableListOf<String>()
        power?.let { state.add(if (it) "Включено" else "Выключено") }
        val mode = controls.firstOrNull { it.value != null &&
            (it.instance == "temperature" || it.instance == "brightness" && power != false) }
        mode?.let { state.add(it.describe()) }
        if (state.size < 2) sensors.filter { it.value != null }.take(2 - state.size).forEach {
            state.add(if (it.value is String) it.label + " · " + it.describe() else it.describe())
        }
        return state.joinToString("   ·   ").ifBlank { if (this.state == "online") "В сети" else "Нет данных" }
    }

    fun action(field: HouseField, value: Any): JSONObject? {
        if (offline || readOnly || !identifier.matches(id) || field !in controls || !field.permits(value)) return null
        return JSONObject().put(if (group) "groupId" else "deviceId", id)
            .put("type", field.type).put("instance", field.instance).put("value", value)
    }

    fun requiresConfirmation(field: HouseField) = group || !isLight ||
        field.type !in setOf("devices.capabilities.on_off", "devices.capabilities.range", "devices.capabilities.color_setting") ||
        field.instance !in setOf("on", "brightness", "rgb", "temperature_k")

    companion object {
        fun read(row: JSONObject, rooms: Map<String, String>, group: Boolean, native: Boolean): HouseDevice? {
            val id = row.plain("id")
            val name = row.plain("name")
            if (!identifier.matches(id) || name.isEmpty()) return null
            val room = row.plain("roomId")
            val type = row.plain("type")
            if (type.contains("camera", true) || type.contains("video_stream", true)) return null
            val caps = row.rows("capabilities").mapNotNull { HouseField.parse(it, row, false) }.toMutableList()
            // Older daemons can expose summary fields without a capability value.
            fun include(type: String, instance: String, value: Any?) {
                val index = caps.indexOfFirst { it.instance == instance && it.type == type }
                if (index >= 0) {
                    if (value != null && caps[index].value == null) caps[index] = caps[index].copy(value = value)
                } else {
                    val raw = JSONObject().put("type", type).put("instance", instance).put("value", value)
                    HouseField.parse(raw, row, false)?.let { caps += it }
                }
            }
            if (row.optBoolean("supportsOnOff")) include("devices.capabilities.on_off", "on",
                if (row.optBoolean("hasOn")) row.opt("on") as? Boolean else null)
            if (row.optBoolean("supportsBrightness")) include("devices.capabilities.range", "brightness", row.number("brightness"))
            if (row.optBoolean("supportsTemp")) include("devices.capabilities.range", "temperature", row.number("targetTemp"))
            val fields = caps.distinctBy { it.type to it.instance }.map {
                val disabled = when (it.instance) {
                    "on" -> row.opt("supportsOnOff") == false || native && row.opt("supportsOnOff") != true
                    "brightness" -> row.opt("supportsBrightness") == false
                    "temperature" -> row.opt("supportsTemp") == false
                    else -> false
                }
                if (disabled) it.copy(restricted = true) else it
            }
            return HouseDevice(id, name, type, room, rooms[room] ?: row.plain("room"), row.plain("state"),
                group, row.strings("deviceIds"), fields,
                row.rows("properties").mapNotNull { HouseField.parse(it, row, true) }, row.opt("readOnly") == true,
                native && row.opt("supportsOnOff") == true && (row.opt("readOnly") ?: false) == false)
        }
    }
}

internal data class HouseScene(val id: String, val name: String)

internal data class HouseSnapshot(
    val connected: Boolean,
    val rooms: Map<String, String> = emptyMap(),
    val devices: List<HouseDevice> = emptyList(),
    val groups: List<HouseDevice> = emptyList(),
    val scenes: List<HouseScene> = emptyList(),
    val native: Boolean = false
) {
    companion object {
        fun parse(reply: JSONObject?): HouseSnapshot? {
            if (reply == null) return null
            val native = reply.plain("source") == "native"
            if (!native && (reply.opt("configured") == false || reply.opt("enabled") == false)) return HouseSnapshot(false)
            if (!reply.success() || reply.opt("ok") != true || reply.optJSONArray("devices") == null) return null
            val rooms = linkedMapOf<String, String>()
            for (room in reply.rows("rooms")) {
                val id = room.plain("id")
                val name = room.plain("name")
                if (identifier.matches(id) && name.isNotEmpty()) rooms[id] = name
            }
            val devices = reply.rows("devices").mapNotNull { HouseDevice.read(it, rooms, false, native) }.distinctBy { it.id }
            val groups = reply.rows("groups").mapNotNull { HouseDevice.read(it, rooms, true, native) }.distinctBy { it.id }
            for (device in devices + groups) {
                if (device.room.isNotEmpty() && device.roomName.isNotBlank()) rooms.putIfAbsent(device.room, device.roomName)
            }
            val scenes = reply.rows("scenarios").mapNotNull {
                val id = it.plain("id")
                val name = it.plain("name")
                if (!identifier.matches(id) || name.isBlank() || it.opt("is_active") == false || it.opt("readOnly") == true) null else HouseScene(id, name)
            }.distinctBy { it.id }
            return HouseSnapshot(true, rooms, devices, groups, scenes, native)
        }
    }
}

internal fun houseCount(n: Int, one: String, few: String, many: String) = n.toString() + " " + when {
    n % 100 in 11..14 -> many
    n % 10 == 1 -> one
    n % 10 in 2..4 -> few
    else -> many
}
