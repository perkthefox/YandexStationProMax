package com.openstation.launcher

import org.json.JSONArray
import org.json.JSONObject

/** Only explicitly published destinations can appear in the voice navigation tree. */
internal enum class LibraryPage(val key: String, val menu: Set<String> = emptySet()) {
    MARKET("market"), CATEGORIES("market_categories"),
    MUSIC("music"), COLLECTION("music_collection"), SERVICES("music_services"),
    ACTIONS("music_actions"), RESULTS("music_results"),
    RADIO("radio"), GENRES("radio_genres"), STATIONS("radio_results"),
    SETTINGS("station_settings"), REMOTE("remote"), ROUTES("audio_output"), EQ("equalizer"),
    HOUSE("house"),
    // An opt-in dialog publishes only the listed controls. Its heading/body,
    // a purchase, an installation or a destructive action never become targets.
    PRODUCT("market_details", setOf("Открыть", "Готово")),
    MARKET_MENU("market_menu", setOf("Обновить каталог", "Готово")),
    RADIO_MENU("radio_controls", setOf("Предыдущая", "Играть / пауза", "Следующая", "Остановить")),
    TV_VOLUME("tv_volume", setOf("Тише", "Громче", "Без звука"))
}

internal data class LibraryButton(
    val label: String, val tab: Boolean, val focused: Boolean, val enabled: Boolean,
    val left: Int, val top: Int, val right: Int, val bottom: Int,
    val private: Boolean = false
)

/** Separate from the async loader's revision: moving focus must not cancel a load. */
internal class LibraryVoice(private var revision: Int) {
    fun changed() {
        revision = if (revision == Int.MAX_VALUE) 1 else revision + 1
    }

    private val houseTabs = setOf("Обзор", "Комнаты", "Устройства", "Группы", "Сценарии", "Обновить")

    fun snapshot(page: LibraryPage?, dialog: Boolean, buttons: List<LibraryButton>): JSONObject {
        val out = JSONObject().put("private", true).put("imageAllowed", false)
        if (page == null || page.menu.isNotEmpty() != dialog || buttons.size > 30) return out
        val items = JSONArray()
        for (button in buttons) {
            if (button.private || (dialog && button.label !in page.menu)) continue
            if (page == LibraryPage.HOUSE && (!button.tab || button.label !in houseTabs)) continue
            if (button.left !in 0 until button.right || button.top !in 0 until button.bottom ||
                button.right >= 8192 || button.bottom >= 8192) continue
            val label = actionLabel(button.label)
            if (label.isBlank() || "://" in label || "@" in label) continue
            val role = when {
                dialog -> "menu"
                button.tab -> "tab"
                page == LibraryPage.MARKET -> "app"
                else -> "button"
            }
            items.put(JSONObject().put("label", label).put("role", role)
                .put("focused", button.focused).put("enabled", button.enabled)
                .put("x", (button.left + button.right) / 2).put("y", (button.top + button.bottom) / 2)
                .put("bounds", JSONArray().put(button.left).put(button.top).put(button.right).put(button.bottom)))
        }
        if (items.length() == 0) return out
        return out.put("private", false).put("items", items).put("screen", page.key).put("revision", revision)
    }
}
