package com.openstation.launcher

import android.content.Intent
import android.provider.Settings
import org.json.JSONObject

internal class StationSettings(private val tv: StationLibraryActivity) {
    fun remote() {
        tv.screen("Пульт", listOf(Item("К настройкам") { settings() }, Item("С телефона") {
            tv.phone("Пульт на телефоне", caption = "Подключите телефон к сети станции и откройте «Пульт».")
        }), listOf(
            Item("Найти пульт", "Подать звуковой сигнал", "Поиск") {
                tv.runAction("remote/find", done = "Команда поиска отправлена")
            },
            Item("Подключить", "Новый Bluetooth-пульт", "Сопряжение",
                feature = Showcase(description = "Удерживайте «Домой» и «Громкость −» пять секунд, пока не замигает индикатор.")) {
                tv.dialog("Подключить пульт", "Удерживайте «Домой» и «Громкость −» около пяти секунд, пока не замигает индикатор. Затем начните поиск.",
                    listOf(Item("Начать поиск") {
                        tv.runAction("remote/pair", JSONObject().put("force", false), "Поиск запущен. Проверьте кнопки после подключения.")
                    }, Item("Отмена") { tv.dismiss() }))
            },
            Item("Забыть пульт", "Отключить сопряжение", "Bluetooth") {
                tv.confirm("Забыть пульт?", "Сначала подготовьте управление с телефона. Для возврата потребуется повторное сопряжение.", "Забыть") {
                    tv.runAction("remote/forget", done = "Запрос на отключение отправлен")
                }
            },
            Item("Громкость ТВ", "Управление по HDMI", "CEC") {
                tv.dialog("Громкость телевизора", "Управление доступно на телевизорах с HDMI-CEC.",
                    listOf("Тише" to "vol_down", "Громче" to "vol_up", "Без звука" to "mute").map { (title, cmd) ->
                        Item(title) { tv.runAction("remote/cec", JSONObject().put("cmd", cmd)) }
                    }, publishedMenu = LibraryPage.TV_VOLUME)
            },
            Item("Экран ТВ", "Включить или усыпить", "CEC") {
                tv.dialog("Экран телевизора", "Управление по HDMI-CEC.", listOf(Item("Включить") {
                    tv.runAction("remote/cec", JSONObject().put("cmd", "wake"))
                }, Item("Режим сна") {
                    tv.runAction("remote/cec", JSONObject().put("cmd", "standby"))
                }, tv.doneButton()))
            },
            Item("Повторный поиск", "Привязать пульт заново", "Bluetooth") {
                tv.confirm("Заново подключить пульт?", "Старое сопряжение может быть сброшено. Удерживайте «Домой» и «Громкость −» до мигания индикатора.", "Начать поиск") {
                    tv.runAction("remote/pair", JSONObject().put("force", true), "Запрос на повторное сопряжение отправлен")
                }
            }
        ), "Для подключения удерживайте «Домой» и «Громкость −» около пяти секунд", presentation = Stage.REMOTE)
    }

    private fun system(action: String) {
        runCatching { tv.startActivity(Intent(action)) }.onFailure { tv.problem("Этот раздел Android недоступен.") }
    }

    fun settings() {
        val actions = LiveEntry.actions(
            phone = { tv.phone("Настройки станции") },
            live = if (LiveEntry.resolve(tv) != null) tv::openLive else null,
            android = if (Intent(Settings.ACTION_SETTINGS).resolveActivity(tv.packageManager) != null)
                ({ system(Settings.ACTION_SETTINGS) }) else null
        )
        tv.screen("Настройки станции", actions, listOf(
            Item("Выход звука", "Динамики, HDMI и наушники", "Аудио") { routes() },
            Item("Эквалайзер", "Профили воспроизведения", "Аудио") { equalizer() },
            Item("Пульт", "Поиск и подключение", "Устройства") { remote() },
            Item("Bluetooth", "Настройки подключения", "Устройства") {
                tv.dialog("Bluetooth", "Включите режим обнаружения, чтобы найти станцию на телефоне.",
                    listOf(Item("Обнаружение") {
                        tv.runAction("bluetooth/discoverable", JSONObject().put("durationSec", 120), "Команда отправлена")
                    }, Item("Отключить") {
                        tv.confirm("Отключить Bluetooth?", "Подключённые устройства могут потерять связь.", "Отключить") {
                            tv.runAction("bluetooth/disable", done = "Команда отправлена")
                        }
                    }, tv.doneButton()))
            },
            Item("Главный экран", "Виджеты, приложения и фон", "Оформление") {
                tv.startActivity(Intent(tv, StationHomeActivity::class.java).putExtra("section", "settings"))
                tv.finish()
            },
            Item("О станции", "Версия и состояние", "Устройство") {
                tv.load({ StationApi.get("status") }) { data ->
                    if (data == null) return@load tv.problem("Нет ответа от станции")
                    val version = data.optString("firmwareVersion")
                    val volume = data.optJSONObject("audio")?.optInt("volumePercent")
                    val zone = data.optJSONObject("time")?.optString("tz")
                    tv.dialog("О станции", "Версия станции  " + version + "\nГромкость  " + volume + "%\nЧасовой пояс  " + zone,
                        listOf(tv.doneButton()), private = true)
                }
            }
        ), "Дополнительные параметры доступны в панели телефона", presentation = Stage.STATION)
        tv.load({ StationApi.get("status") }) { data ->
            val current = data?.optJSONObject("audio")
            if (current != null) tv.notice("Громкость  " + current.optInt("volumePercent") + "%")
        }
    }

    private fun routes() {
        val options = listOf("Автоматически" to "auto", "Динамики" to "speakers",
            "Телевизор" to "hdmi", "Наушники" to "headphones", "Оба выхода" to "both")
        tv.screen("Выход звука", listOf(Item("К настройкам") { settings() }), options.map { (name, value) ->
            Item(name, "Использовать для звука", "Выход") {
                tv.runAction("audio/route", JSONObject().put("route", value), "Выбрано  ·  $name")
            }
        }, "Выберите основной выход", back = { settings() }, publishedPage = LibraryPage.ROUTES)
    }

    private fun equalizer() {
        val options = mapOf("Баланс" to "balanced", "Нейтральный" to "flat", "Бас" to "bass_boost",
            "Вокал" to "vocal", "Ночной" to "night", "Рок" to "rock", "Электроника" to "electronic")
        tv.screen("Эквалайзер", listOf(Item("К настройкам") { settings() }), options.map { (name, preset) ->
            Item(name, "Применить профиль", "Звучание") {
                tv.runAction("audio/eq", JSONObject().put("preset", preset), "Выбрано  ·  $name")
            }
        }, "Выберите профиль", back = { settings() }, publishedPage = LibraryPage.EQ)
    }
}
