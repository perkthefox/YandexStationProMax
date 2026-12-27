# YandexStationProMax

Независимый форк [Olegu621/OPENSTATION](https://github.com/Olegu621/OPENSTATION) для Яндекс Станции Макс. Основа — [OpenStation 2.0.33](https://github.com/Olegu621/OPENSTATION/tree/v2.0.33).

## Что изменено в этом форке

Служба `openstationd` использует модели из установленного системного приложения `ServicesIosdk` для пробуждения, определения начала и конца речи и распознавания коротких команд. Во время ответа можно изменить громкость или прервать диалог. При воспроизведении музыки короткие команды управляют плеером без запроса к языковой модели.

Разговор ведёт GPT Realtime через имеющуюся в OpenStation интеграцию ChatGPT. Для диалога нужна сеть. Веса заводских моделей читаются на самой колонке. [Устройство голосового тракта, результаты тестов и ограничения](daemon/tests/REPLY_STOP.md).

Новая оболочка состоит из [главного экрана и приложений](launcher/home/README.md), [индикаторов ТВ](launcher/overlay/README.md) и веб-панели в демоне. [Управление будильниками](docs/NATIVE_ALARMS.md) и [проверка сборки на Макс](docs/STATION_MAX.md).

> **Важно для установки.** Для нового интерфейса нужны сборка `openstationd` из этого форка и два APK из модулей `:home` и `:overlay`. Прежний пакет OpenStation обеспечивает фоновые службы. Ссылки на готовые установщики ниже относятся к исходному OpenStation.

---

## Документация исходного проекта

> **Ветка Pulsar** · [Выбор между Миди и Макс для Home Assistant](PULSAR.md). Функция выключена по умолчанию. Нужна сборка службы из этой ветки. Установщики исходного проекта ниже её не включают.

<div align="center">

<img src="assets/openstation-avatar-256.png" alt="OpenStation Max" width="112" />

# OpenStation Max

### Свободная прошивка для Яндекс Станции Макс

Превращает колонку в **открытый умный центр и 4K ТВ-приставку без обязательных подписок**:<br/>
живой разговор с **Gemini, ChatGPT и любыми нейросетями**, музыка из любых сервисов,<br/>
**YouTube и кино на телевизоре**, умный дом **Zigbee / Home Assistant** и удобный пульт на телефон.

<p>
  <a href="https://t.me/openstation_max"><img src="docs/images/btn_telegram_channel.svg" alt="Telegram-канал @openstation_max" height="48" /></a>
  &nbsp;
  <a href="https://t.me/YaStationHackNew"><img src="docs/images/btn_telegram_chat.svg" alt="Чат помощи в Telegram @YaStationHackNew" height="48" /></a>
  &nbsp;
  <a href="https://t.tb.ru/pm_short/57J4piiwt3D"><img src="docs/images/btn_donate_tbank.svg" alt="Поддержать проект в Т-Банк" height="48" /></a>
</p>

[![Актуальная версия](https://img.shields.io/github/v/release/Olegu621/OPENSTATION?label=%D0%90%D0%BA%D1%82%D1%83%D0%B0%D0%BB%D1%8C%D0%BD%D0%B0%D1%8F%20%D0%B2%D0%B5%D1%80%D1%81%D0%B8%D1%8F&color=7c3aed&style=flat-square)](https://github.com/Olegu621/OPENSTATION/releases/latest)
[![Совместимость](https://img.shields.io/badge/%D0%9F%D0%BE%D0%B4%D1%85%D0%BE%D0%B4%D0%B8%D1%82_%D0%B4%D0%BB%D1%8F_%D0%B2%D1%81%D0%B5%D1%85_%D1%80%D0%B5%D0%B2%D0%B8%D0%B7%D0%B8%D0%B9-0008_%7C_00052_%7C_00053-10b981?style=flat-square)](#)

</div>

---

## ⬇️ Скачать — выберите нужный файл

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>📱 1. Прошить колонку с телефона (без ПК)</h3>
      <p><b>Самый простой способ — рекомендуется большинству.</b><br/>Позволяет установить прошивку прямо с Android-смартфона за несколько минут. Компьютер, провода и разборка колонки не нужны.</p>
      <p>
        <a href="https://github.com/Olegu621/OPENSTATION/releases/latest/download/OpenStationInstaller-2.0.32.apk"><img src="docs/images/btn_download_phone_installer.svg" alt="Скачать установщик прошивки на телефон (APK)" height="58" /></a><br/>
        <a href="https://telegra.ph/Ustanovka-OpenStation-Max-2010-s-telefona-12-19"><img src="docs/images/btn_open_phone_guide.svg" alt="Открыть пошаговую инструкцию с фото" height="58" /></a>
      </p>
      <p><sub>💡 <i>Если на станции уже открыт root ADB: <a href="https://github.com/Olegu621/OPENSTATION/releases/latest/download/OpenStationInstaller-2.0.32-direct.apk"><b>OpenStationInstaller-2.0.32-direct.apk</b></a></i></sub></p>
    </td>
    <td width="50%" valign="top">
      <h3>📲 2. Пульт управления на телефон</h3>
      <p><b>Установите на Android-телефон после прошивки!</b><br/>Приложение <b>само находит колонку по Bluetooth</b> без ввода IP-адресов — работает даже сразу после прошивки без интернета. Через него вы подключите колонку к домашнему Wi-Fi и сможете управлять всеми функциями.</p>
      <p>
        <a href="https://github.com/Olegu621/OPENSTATION/releases/latest/download/OpenStationMobile-1.0.6.apk"><img src="docs/images/btn_download_mobile_remote.svg" alt="Скачать мобильный пульт OpenStation Mobile (APK)" height="58" /></a>
      </p>
      <p><sub>💡 <i>Обновляется прямо из приложения (с проверкой SHA-256). Если у вас iPhone или ПК: после подключения к Wi-Fi пульт также открывается в любом браузере по адресу <code>http://station-max.local:8080</code></i></sub></p>
    </td>
  </tr>
  <tr>
    <td colspan="2" valign="top">
      <h3>💻 3. Установка или восстановление с компьютера (Windows 10 / 11)</h3>
      <p>Если вы хотите прошить колонку с компьютера: используйте программу <b>OpenStationFlasher.exe</b> (для чистой прошивки и восстановления через USB-разъём) либо готовый скрипт <b>FLASH_OPENSTATION.bat</b> из ZIP-архива (если на колонке уже открыт доступ по ADB).</p>
      <p>
        <a href="https://github.com/Olegu621/OPENSTATION/releases/latest/download/OpenStationFlasher.exe"><img src="docs/images/btn_download_pc_flasher.svg" alt="Скачать программу прошивки для Windows (.exe)" height="58" /></a>
        &nbsp;
        <a href="https://github.com/Olegu621/OPENSTATION/archive/refs/heads/main.zip"><img src="docs/images/btn_download_adb_zip.svg" alt="Скачать ZIP-архив со скриптом FLASH_OPENSTATION.bat" height="58" /></a>
      </p>
      <p><sub>Все версии прошивок и список изменений доступны на <a href="https://github.com/Olegu621/OPENSTATION/releases/latest"><b>странице релизов GitHub (v2.0.32)</b></a>.</sub></p>
    </td>
  </tr>
</table>

---

## 🚀 Как начать пользоваться за 3 простых шага

1. **Прошейте станцию удобным способом**
   Откройте **[пошаговую инструкцию с фото](https://telegra.ph/Ustanovka-OpenStation-Max-2010-s-telefona-12-19)** и установите прошивку с телефона через **`OpenStationInstaller-2.0.32.apk`** *(нужен Android 11+ с root или Shizuku на Android 13+, arm64; для станций с уже открытым ADB — `OpenStationInstaller-2.0.32-direct.apk`; либо ставьте с компьютера через **`OpenStationFlasher.exe`**)*.
2. **Подключитесь по Bluetooth и настройте домашний Wi-Fi**
   Установите на смартфон пульт **`OpenStationMobile-1.0.6.apk`** и включите Bluetooth. Приложение само обнаружит станцию рядом и предложит выбрать вашу сеть Wi-Fi (2.4 или 5 ГГц) и ввести пароль.
3. **Обновитесь по воздуху и выберите голосового помощника**
   В мобильном пульте (или на экране ТВ) зайдите в раздел **«Система» → «Проверить обновления»**, чтобы в один клик обновиться до свежей версии **`v2.0.32`**. Затем выберите часовой пояс, подключите нейросеть (Gemini, вход в аккаунт ChatGPT или свой сервис) и войдите в музыку.

<div align="center">
  <img src="docs/images/08_web_remote_leds.png" alt="Панель управления OpenStation Max" width="96%" />
</div>

---

## ✨ Что умеет колонка после прошивки

### 🗣 Живое общение с умными нейросетями вместо шаблонных ответов
- **Чётко слышит «Алиса» даже сквозь громкую музыку:** используются все 7 микрофонов колонки с заводским шумоподавлением и офлайн-распознаванием русской речи **Sber GigaAM v4** (с откатом на облако). При желании имя отклика можно сменить на любое своё (*«Джарвис»*, *«Макс»*, *«Пятница»* и др.).
- **Любой искусственный интеллект на выбор:**
  - **Google Gemini Live** — мгновенный живой голосовой диалог (30 голосов, режим шёпота, умеет смотреть на экран вашего ТВ и отвечать по картинке, работает без сторонних VPN/прокси благодаря встроенному Smart DNS).
  - **ChatGPT** — живой голос и умные модели OpenAI; можно войти просто через свою подписку **ChatGPT Plus / Pro** без покупки отдельных ключей.
  - **Любая другая нейросеть** — готовые кнопки для **DeepSeek, Groq, OpenRouter, Qwen, локальной Ollama / LM Studio** или любого своего сервиса.
- **Персонажи с характером:** можно переключать и создавать своих голосовых персонажей с разным голосом, манерой общения, цветом кольца и пиксельными эмоциями на переднем экранчике.

### 🎵 Музыка без ограничений и быстрые команды
- **Все популярные сервисы:** встроенная **Яндекс Музыка** (вход по QR-коду, «Моя волна», лайки и коллекция), **SoundCloud**, **Spotify Connect**, **Интернет-радио**, вывод звука с iPhone и Mac по **AirPlay**, передача звука с ПК и режим **Bluetooth-колонки**.
- **Команды без слова «Алиса»:** когда играет музыка или звонит будильник, достаточно просто сказать *«тише»*, *«громче»*, *«пауза»*, *«стоп»* или *«дальше»*.

### 📺 Полноценная 4K ТВ-приставка и магазин приложений
- **Встроенный Маркет ТВ-приложений:** установка в один клик **SmartTube (YouTube без рекламы)**, **Кинопоиск**, **VK Видео**, **RuStore TV**, онлайн-кинотеатров и медиаплееров, а также загрузка любых своих `.apk` файлов прямо с телефона.
- **Включение видео голосом:** скажите *«Алиса, включи видео про космос»* — колонка сама включит телевизор и сразу запустит нужный ролик на весь экран.
- **Красивое меню и живой камин:** удобная ТВ-оболочка с обложками треков в 4K, управлением с комплектного пульта или сенсорного тачпада на телефоне и реалистичной заставкой **камина в 4K 60 кадров/с**.

### 🔊 Отличный звук, экранчик и Умный дом
- **Работает на всех версиях Станции Макс:** полная поддержка всех ревизий колонки (`0008`, `00052`, `00053`), 10-полосный эквалайзер, настройка баса, студийное улучшение звука, автоподстройка под комнату и режим одновременного звука **«Колонка + Телевизор»**.
- **Настройка подсветки и экрана:** плавная регулировка яркости в процентах, ночной режим, свои рисунки и анимации на переднем экранчике (включая свет, пылесос, питание ПК и песочные часы), эффекты верхнего светового кольца и отключаемый плагин **«Новый год»** (снег и гирлянда в вебе и на ТВ).
- **Умный дом и ПК:** встроенный **Zigbee-хаб** (лампы, розетки, датчики почвы `TS0601`, 4-кнопочные пульты `TS0044` с мгновенными локальными сценариями), нативный **Яндекс Умный дом**, установка **Home Assistant** в один клик и встроенный плагин **«Питание ПК (WOL + shutdown)»** с отложенными командами (агент для Windows: [tools/pc-power-agent](tools/pc-power-agent/README.md)).

---

## 📸 Скриншоты интерфейса

### Пульт управления (на телефоне и в браузере)

<table>
  <tr>
    <td width="50%" align="center"><img src="docs/images/09_web_remote_alice.png" alt="Голосовой помощник" /><br/><sub><b>Голосовой помощник:</b> выбор нейросети, голоса, имени отклика и чувствительности микрофонов</sub></td>
    <td width="50%" align="center"><img src="docs/images/09b_web_custom_ai.png" alt="Подключение любого ИИ" /><br/><sub><b>Любой ИИ на выбор:</b> быстрые пресеты OpenAI, Gemini, Groq, OpenRouter, DeepSeek, Ollama</sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><img src="docs/images/11_web_remote_audio_dsp.png" alt="Звук и подсветка" /><br/><sub><b>Звук и подсветка:</b> 10-полосный эквалайзер, бас, яркость экрана и световое кольцо</sub></td>
    <td width="50%" align="center"><img src="docs/images/12_web_remote_mics.png" alt="Плагины и улучшение звука" /><br/><sub><b>Дополнения:</b> студийное улучшение звука, живые ИИ-персонажи и цифры громкости 1–10</sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><img src="docs/images/10_web_remote_music_tv.png" alt="Музыка и будильники" /><br/><sub><b>Музыка и будильники:</b> Моя волна, Яндекс Музыка, Spotify, SoundCloud, Радио и таймеры</sub></td>
    <td width="50%" align="center"><img src="docs/images/13_web_remote_smart_home.png" alt="Умный дом" /><br/><sub><b>Умный дом:</b> голосовые сценарии, Zigbee-устройства и Home Assistant прямо на колонке</sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><img src="docs/images/16_web_remote_system.png" alt="Система и обновления" /><br/><sub><b>Система:</b> обновление по воздуху в 1 клик, часовой пояс, резервная копия и удобный сброс по разделам</sub></td>
    <td width="50%" align="center">
      <img src="docs/images/14_web_remote_mobile_leds.png" alt="Мобильный пульт: Звук" width="47%" />
      <img src="docs/images/15_web_remote_mobile_pad.png" alt="Мобильный пульт: Тачпад ТВ" width="47%" /><br/>
      <sub><b>На экране смартфона:</b> удобное мобильное меню, мини-плеер и сенсорный пульт для ТВ</sub>
    </td>
  </tr>
</table>

### Меню на телевизоре (4K ТВ-лаунчер)

<table>
  <tr>
    <td width="50%" align="center"><img src="docs/images/01_home_orb_ready.png" alt="Главный экран Сфера" /><br/><sub><b>Главный экран:</b> голосовая сфера, часы, погода и быстрый запуск</sub></td>
    <td width="50%" align="center"><img src="docs/images/04_screen_media_dock.png" alt="Музыка и ТВ-приложения" /><br/><sub><b>Музыка и ТВ:</b> единый плеер слева и ваши установленные ТВ-приложения</sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><img src="docs/images/05_screen_station_settings.png" alt="Настройки станции на ТВ" /><br/><sub><b>Экран «Станция»:</b> QR-код для телефона, быстрые настройки звука и проверка обновлений</sub></td>
    <td width="50%" align="center"><img src="docs/images/06_yandex_music_player.png" alt="Музыкальный плеер на ТВ" /><br/><sub><b>Музыкальный плеер:</b> Моя волна, плейлисты и яркие обложки на экране телевизора</sub></td>
  </tr>
</table>

---

## 💬 Помощь, Telegram и поддержка проекта

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>📢 Наш Telegram — новости и помощь</h3>
      <ul>
        <li><b>Официальный канал (обновления, гайды, новости):</b><br/><a href="https://t.me/openstation_max"><b>t.me/openstation_max</b></a> (<code>@openstation_max</code>)</li>
        <li><b>Чат сообщества (помогут с прошивкой и настройкой):</b><br/><a href="https://t.me/YaStationHackNew"><b>t.me/YaStationHackNew</b></a> (<code>@YaStationHackNew</code>)</li>
        <li><b>Сообщить о баге или предложить идею:</b><br/><a href="https://github.com/Olegu621/OPENSTATION/issues"><b>GitHub Issues</b></a></li>
      </ul>
    </td>
    <td width="50%" valign="top">
      <h3>❤️ Поддержать разработку (Донат)</h3>
      <p>Прошивка развивается открыто и полностью бесплатно. Если проект вам полезен, поддержать автора можно переводом на карту <b>Т-Банк (Тинькофф)</b>:</p>
      <pre><code>2200 3961 2394 9584</code></pre>
      <p><a href="https://t.tb.ru/pm_short/57J4piiwt3D"><img src="docs/images/btn_donate_tbank.svg" alt="Перевести в Т-Банк" height="46" /></a></p>
    </td>
  </tr>
</table>

---

## 📖 Частые вопросы и дополнительные инструкции

<details>
<summary><b>❓ Частые вопросы новичков (нажмите, чтобы раскрыть)</b></summary>

<br/>

- **Подойдёт ли прошивка к моей Яндекс Станции Макс?**
  Да. Поддерживаются все существующие ревизии Яндекс Станции Макс (`0008`, `00052`, `00053`), звук и микрофоны настраиваются автоматически под вашу плату.
- **Нужно ли разбирать колонку или паять провода?**
  Нет! Если устанавливать прошивку с телефона по [фото-инструкции](https://telegra.ph/Ustanovka-OpenStation-Max-2010-s-telefona-12-19) через `OpenStationInstaller-2.0.32.apk`, разбирать колонку не требуется.
- **Как подключить прошитую станцию к новому Wi-Fi (например, сразу после прошивки или после переезда)?**
  Откройте приложение **`OpenStation Mobile`** (`OpenStationMobile-1.0.6.apk`) на Android-смартфоне рядом с колонкой. Оно само подключится к станции напрямую по Bluetooth без интернета и откроет список доступных Wi-Fi сетей.
- **Нужно ли при выходе новых версий снова прошивать колонку вручную?**
  Нет. Все обновления приходят «по воздуху» (OTA): просто нажмите **«Система» → «Проверить обновления»** в мобильном пульте, браузере или на экране ТВ.
- **Что делать, если я изменил много настроек и хочу вернуть стандартные?**
  В разделе **«Система» → «Сброс настроек»** можно сбросить любой отдельный раздел (например, только *Звук* или только *Голосового помощника*), не теряя подключение к Wi-Fi и сохранённые пароли.

</details>

<details>
<summary><b>💻 Подробная инструкция по прошивке с компьютера (ADB и сервисный USB-разъём)</b></summary>

<br/>

### Способ А — По сети Wi-Fi или USB через ADB (`FLASH_OPENSTATION.bat`)
Подходит, если на станции уже открыт root ADB:
1. Скачайте и распакуйте [ZIP-архив репозитория](https://github.com/Olegu621/OPENSTATION/archive/refs/heads/main.zip), затем запустите `FLASH_OPENSTATION.bat` (при необходимости скрипт сам докачает `adb`).
2. Выберите `[1]` (USB) или `[2]` (Wi-Fi `IP:5555`). Скрипт проверит контрольные суммы файлов, сохранит резервную копию в папку `backup/`, установит систему и перезагрузит станцию.
3. При необходимости вернуть файлы штатной оболочки из `backup/` можно скриптом `ROLLBACK_STOCK.bat`.

### Способ Б — Чистая прошивка или восстановление через сервисный USB-порт (`OpenStationFlasher.exe`)
Подходит для полной прошивки системных разделов через 7-контактный сервисный разъём под нижней резиновой накладкой (на устройствах с открытым USB Boot `1B8E:C003`):
1. Скачайте **[`OpenStationFlasher.exe`](https://github.com/Olegu621/OPENSTATION/releases/latest/download/OpenStationFlasher.exe)** и запустите от имени администратора *(программа Amlogic USB Burning Tool должна быть закрыта)*.
2. Замкните контакт `6` (`BOOT`) на `3` (`GND`) сервисного разъёма (питание `+5V` от USB подключать не нужно):
   ```text
   [AUX]   1     2     3     4     5     6     7
           DATA+ DATA- GND   ─     ─     BOOT  ─
                       └─────────────────┘ замкнуть 6 на 3 (GND), +5V USB НЕ подключать
   ```
3. Нажмите **«Проверить подключение и установить»** — программа проверит драйвер, скачает образ с проверкой целостности и запишет прошивку. Подробная документация: [docs/INSTALLER.md](docs/INSTALLER.md).

</details>

<details>
<summary><b>⚠️ Важная информация перед установкой</b></summary>

<br/>

- **Независимый проект:** OpenStation Max создан энтузиастами для владельцев устройств, желающих свободно выбирать голосового помощника и приложения. Упоминание модели указывает только на аппаратную совместимость; проект никак не связан с компанией Яндекс.
- **Право собственности и гарантия:** убедитесь, что колонка полностью принадлежит вам (для устройств по подписке действуют условия вашего договора). Любая модификация системного ПО выполняется на ваш страх и риск и может повлечь потерю официальной гарантии.
- **Безопасность в домашней сети:** веб-пульт управления работает внутри вашей домашней сети на порту `:8080`. Используйте его только в защищённой домашней Wi-Fi сети и не открывайте порт `8080` наружу в интернет в настройках роутера. Все ваши ключи нейросетей хранятся локально на самой колонке.
- **Открытый код и лицензии:** перечень используемых сторонних библиотек приведён в [THIRD_PARTY.md](THIRD_PARTY.md), руководство для участников разработки — в [CONTRIBUTING.md](CONTRIBUTING.md).

</details>

<details>
<summary><b>🛠 Для разработчиков: технические детали и сборка из исходников</b></summary>

<br/>

- **Целевая платформа:** `yandexstation_2` (Amlogic S905X2, Android 9, ревизии `0008` с усилителями `TI TAS5825M` + `PCM1774`, а также `00052` / `00053` с `SY6045S` + `ES8156`), 7 PDM-микрофонов (`stock_vqe` / `AAudio VQE + WebRTC AEC3` / `sherpa-onnx`), 64-битный аудио-тракт `IEEE-754 f64`, экран `25×16` (`fb5`), кольцо 24 RGB LED (`fb4`), Zigbee 3.0 UART координатор, Bluetooth BLE GATT + Classic RFCOMM сервер (`BluetoothRemoteServer`).
- **Сборка прошивки (`JDK 17`, `Android SDK 34`, `NDK 26.3.11579264`, `CMake 3.22+`, `Ninja`, `Python 3`, `Node.js 18+`):**
  ```powershell
  # Полная сборка openstationd, bootlogod, OpenStationLauncher.apk и firmware/manifest.json
  powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_firmware.ps1

  # Сборка мобильного Android-приложения OpenStation Mobile
  Set-Location mobile; ..\launcher\gradlew.bat assembleRelease

  # Запуск автотестов веб-панели и локального Home Assistant
  node --test daemon/tests/web_controls_test.js daemon/tests/local_ha_test.js
  ```
- **Структура репозитория:**
  - `daemon/` — системный C++17 сервис `openstationd`, `bootlogod` и встроенный веб-интерфейс (`:8080`)
  - `launcher/` — 4K Android TV оболочка `OpenStationLauncher`, Маркет ТВ-приложений, плееры и Bluetooth-сервер
  - `mobile/` — мобильное приложение-пульт `OpenStation Mobile` (автоподключение по Bluetooth + настройка Wi-Fi)
  - `ime/` — экранная ТВ-клавиатура `OpenStationIME` с голосовым вводом
  - `plugins/` и `tools/pc-power-agent/` — плагины (`DSP f64`, живые персонажи, «Новый год», «Питание ПК», громкость `1–10`, Music Assistant) и Windows-скрипты агента ПК
  - `.github/workflows/sign-launcher.yml` — ручная подпись официального `OpenStationLauncher.apk` через GitHub Actions Secrets (`release-signing`) без передачи keystore
  - `service_flash/` и `src_flasher/` — движок USB-прошивки и исходники программы `OpenStationFlasher.exe`

</details>

---

<div align="center">

**Telegram-канал:** [t.me/openstation_max](https://t.me/openstation_max) · **Чат помощи:** [@YaStationHackNew](https://t.me/YaStationHackNew) · **Поддержать (Т-Банк):** `2200 3961 2394 9584`

</div>
