package com.perkthefox.station.overlay

import org.json.JSONObject

/** The renderer accepts only short, inert display data from the local daemon. */
internal sealed interface Event {
    data class Volume(val percent: Int, val muted: Boolean) : Event
    data class Voice(
        val phase: Phase, val energy: Float? = null,
        // null leaves the current caption alone, an empty string clears it.
        val caption: String? = null,
        val turn: Long? = null, val seq: Long? = null,
        val expanded: Boolean? = null, val title: String? = null
    ) : Event
    data class Notice(val kind: Announcement) : Event
    data object Clear : Event
    data object Ping : Event
}

internal enum class Phase(val wire: String, val title: String) {
    IDLE("idle", ""),
    CONNECTING("connecting", "Подключаюсь"),
    LISTENING("listening", "Слушаю"),
    THINKING("thinking", "Думаю"),
    SPEAKING("speaking", ""),
    ERROR("error", "Нет связи")
}

internal enum class Symbol { BLUETOOTH, REMOTE, MIC, CLOCK, TIMER, CONNECTION }
internal enum class Announcement(val wire: String, val title: String, val symbol: Symbol, val warm: Boolean = false) {
    BT_CONNECTED("bt_connected", "Bluetooth подключён", Symbol.BLUETOOTH),
    BT_DISCONNECTED("bt_disconnected", "Bluetooth отключён", Symbol.BLUETOOTH),
    BT_DISCOVERABLE("bt_discoverable", "Bluetooth доступен", Symbol.BLUETOOTH),
    REMOTE_SEARCH("find_remote", "Ищу пульт", Symbol.REMOTE),
    REMOTE_CONNECTED("remote_connected", "Пульт подключён", Symbol.REMOTE),
    REMOTE_MISSING("remote_missing", "Пульт не найден", Symbol.REMOTE, true),
    MIC_MUTED("mic_muted", "Микрофон выключен", Symbol.MIC, true),
    MIC_READY("mic_unmuted", "Микрофон включён", Symbol.MIC),
    TIMER("timer", "Таймер", Symbol.TIMER, true),
    ALARM("alarm", "Будильник", Symbol.CLOCK, true),
    OFFLINE("offline", "Нет подключения", Symbol.CONNECTION, true),
    ONLINE("online", "Сеть подключена", Symbol.CONNECTION)
}

internal object OverlayProtocol {
    const val PORT = 8096
    const val MAX_BYTES = 12 * 1024
    const val PONG = """{"ok":true,"overlay":1}"""
    private val unsafe = Regex(
        """(?:https?://|www\.|@|[0-9][\s\-()0-9]{3,}|[A-Za-z0-9_-]{24,}|[<>]|парол|пин-код|код подтверждения|bearer |token|api[_ -]?key|password)""", RegexOption.IGNORE_CASE
    )
    private val spaces = Regex("""[\s\p{C}]+""")

    private fun safeText(text: String): String {
        if (text.isBlank() || text.contains('\uFFFD') || unsafe.containsMatchIn(text)) return ""
        val plain = spaces.replace(text, " ").trim()
        return if (unsafe.containsMatchIn(plain)) "" else plain
    }

    private fun stamp(data: JSONObject, field: String): Long? {
        val n = data.opt(field) as? Number ?: return null
        return n.toLong().takeIf { it >= 0L && it.toDouble() == n.toDouble() }
    }

    private fun voice(data: JSONObject, legacy: Boolean): Event.Voice? {
        val phase = Phase.entries.firstOrNull { it.wire == data.opt("state") } ?: return null
        val seq = stamp(data, "seq")
        val turn = stamp(data, "turn")
        if ((data.has("seq") && seq == null) || (data.has("turn") && turn == null)) return null
        val energy = if (legacy) null else when (phase) {
            Phase.LISTENING -> data.energy("micRms")
            Phase.SPEAKING -> data.energy("ttsRms")
            else -> null
        }
        val allowed = phase == Phase.SPEAKING && data.opt("captions") == true
        val text = when {
            allowed && data.has("liveModel") -> {
                val clean = safeText((data.opt("liveModel") as? String).orEmpty())
                if (legacy) clean.takeLast(240).trimStart { it.isLowSurrogate() }
                else clean.takeLast(6500).trimStart { it.isLowSurrogate() }
            }
            legacy || data.has("captions") && !allowed || data.has("liveModel") -> ""
            else -> null
        }
        val header = if (allowed && data.has("title")) {
            safeText((data.opt("title") as? String).orEmpty()).take(64).trimEnd { it.isHighSurrogate() }
                .takeUnless { it.equals("Ответ", true) || it.equals("Отвечаю", true) }.orEmpty()
        } else null
        return Event.Voice(phase, energy, text, turn, seq, data.opt("expanded") as? Boolean, header)
    }

    // Brackets inside strings are ordinary spoken text. Nested protocol objects are never accepted.
    private fun flat(packet: String): Boolean {
        var quote = false
        var escape = false
        for (i in 1 until packet.lastIndex) {
            val ch = packet[i]
            when {
                escape -> escape = false
                quote && ch == '\\' -> escape = true
                ch == '"' -> quote = !quote
                !quote && (ch == '{' || ch == '[' || ch == '}' || ch == ']') -> return false
            }
        }
        return !quote && !escape
    }

    private fun JSONObject.energy(field: String): Float? =
        (opt(field) as? Number)?.toFloat()?.takeIf { it.isFinite() }?.coerceIn(0f, 1f)

    fun decode(raw: String): Event? {
        if (raw.length > MAX_BYTES || raw.isEmpty()) return null
        // Every supported datagram is a flat object. Reject nesting before
        // invoking Android's recursive parser, even on a localhost socket.
        val packet = raw.trim()
        if (packet.isEmpty() || packet.first() != '{' || packet.last() != '}' || !flat(packet)) return null
        val data = try { JSONObject(packet) } catch (_: Exception) { return null }
        return when (val cmd = data.opt("cmd")) {
            "ping" -> Event.Ping
            "clear" -> Event.Clear
            "volume" -> {
                val n = data.opt("percent") as? Number ?: return null
                val value = n.toInt()
                if (value !in 0..100 || n.toDouble() != value.toDouble()) return null
                Event.Volume(value, value == 0 || data.opt("muted") == true)
            }
            "voice_level", "assistant_event" -> voice(data, cmd == "assistant_event")
            "notice" -> Announcement.entries.firstOrNull { it.wire == data.opt("kind") }?.let { Event.Notice(it) }
            else -> null
        }
    }
}
