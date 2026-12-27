"use strict";

(() => {
  const $ = id => document.getElementById(id);
  const el = (tag, cls, text) => {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text) node.textContent = text;
    return node;
  };
  const basics = () => document.body.classList.contains("simple-panel");
  const row = id => $(id).closest(".form-row");
  const menu = $("quickMenu");

  // Keep the original controls, including their input values and event listeners.
  // The headings collapse secondary controls only in the basic view.
  function fold(title, ...nodes) {
    const group = el("details", "settings-fold");
    nodes[0].before(group);
    group.append(el("summary", "", title), ...nodes);
    return group;
  }

  const music = $("tab-music");
  const services = music.querySelector(".tv-tools");
  music.append(services, $("mediaReceivers"));
  fold("Музыка по сети и AirPlay", services, $("mediaReceivers"));
  fold("Войти по токену", $("musicLoginOAuthInput").parentElement);

  // The directional pad is the first control in the phone layout, including
  // keyboard navigation. Applications and TV layout live together below it.
  const remote = $("tab-remote");
  const remoteGrid = remote.querySelector(".grid-2");
  remote.querySelector('[data-open="tvLayout"]').id = "settingsTVLayout";
  remote.querySelector('[data-open="tvMarket"]').id = "settingsTVMarket";
  remoteGrid.prepend($("remoteInputMode").closest(".card"));
  remoteGrid.querySelector(".stack").prepend(remote.querySelector(".tv-tools"));
  const pair = $("btnPairBleRemote").parentElement;
  const tv = remote.querySelector("[data-cec]").parentElement;
  for (const [label, actions] of [["Поиск пульта и Bluetooth", pair], ["Управление ТВ по HDMI", tv]]) {
    const heading = actions.previousElementSibling;
    heading.classList.add("settings-secondary");
    fold(label, heading, actions);
  }

  const alice = $("tab-alice");
  const voice = $("astName").closest(".card");
  const route = $("assistantRoute");
  route.before(voice);
  const chat = $("aliceCardTitle").closest(".card");
  // Keep the conversation and voice preferences adjacent on wide displays.
  const stack = el("div", "stack settings-chat");
  chat.before(stack);
  stack.append(chat, route);
  fold("Проверить микрофон", alice.querySelector(".mic-diag-box"));
  const [serviceHeading, familyHeading] = route.querySelectorAll("h2");
  const controls = Array.from(route.children);
  const separator = controls.indexOf(familyHeading);
  fold("Семейные профили", ...controls.slice(separator));
  fold("Модель и способ подключения", ...controls.slice(0, separator));
  serviceHeading.classList.add("settings-secondary");
  familyHeading.classList.add("settings-secondary");

  const response = fold("Отклик и команды без имени", $("astWakeEn").closest(".grid-2-tight"),
    row("astQuickMusic"), row("astWakeGuard"), row("astQuietWhisper"));
  row("micSensitivity").after(response);
  const connection = fold("Подключение ассистента", row("astEnabled"), row("astApiKey"));
  $("btnSaveAlice").parentElement.before(connection);
  fold("Шумоподавление и эхо", row("captureMode"),
    $("nsEnable").closest(".grid-2-tight"), $("pdmGain").closest(".grid-2-tight"));
  fold("Город и погода", row("locCity"));
  fold("Память и заметки", row("newMemoryNote"));
  row("astAgentMode").classList.add("advanced-only");
  const agents=$("agentOrchestratorBox");
  if (agents) {
    // Surface active tasks even with the configuration collapsed.
    const live=$("agentLiveBanner");
    if (live) agents.before(live);
    fold("Выполнение сложных команд", agents);
  }

  fold("Громкость при включении", row("startupVolume"), row("startupMaxVolume"));
  fold("Проверить экран", $("fb5StatusBanner").parentElement);
  fold("Предпросмотр и персонажи", $("faceStudio"));
  fold("Часы, музыка и таймер", $("clockStyle").closest(".grid-2-tight"),
    row("autoMusicVisualizer"), row("scrSleepClock"), row("scrTimerCountdown"));
  if ($("nightScheduleBox")) fold("Ночной режим (не беспокоить)", $("nightScheduleBox"));
  fold("Бегущая строка", row("scrText"), row("scrDisableReplyMarquee"));
  const scrRows = [$("scrBri").closest(".form-row"), $("scrAutoBri").closest(".form-row")];
  if ($("scrAutoBriSens")) scrRows.push($("scrAutoBriSens").closest(".form-row"));
  $("scrMode").closest(".form-row").after(...scrRows);
  $("houseXiaomi").before(fold("Устройства Zigbee", $("zigbeeCard")));
  fold("Резервная копия", $("settingsDownload").closest(".settings-copy"));
  fold("Время и часовой пояс", $("stationTimeCard"));
  fold("Настройки DNS", row("sysDnsChoice"));
  const stationActions = $("btnSaveAll").parentElement;
  const extra = el("div", "btn-row");
  stationActions.after(extra);
  extra.append($("btnActivateIme"), $("btnStartupShow"), $("btnRebootStation"));
  fold("Клавиатура, заставка и перезапуск", extra);

  let lastLevel;
  function applyLevel() {
    const simple = basics();
    if (lastLevel === simple) return;
    lastLevel = simple;
    document.querySelectorAll(".settings-fold").forEach(group => { group.open = !simple; });
  }
  applyLevel();
  document.querySelectorAll("[data-level]").forEach(b => b.addEventListener("click", applyLevel));

  function closeMenu() {
    if (!menu?.open) return;
    const restore = menu.contains(document.activeElement);
    menu.open = false;
    if (restore) menu.querySelector("summary").focus({preventScroll: true});
  }
  document.addEventListener("click", event => {
    if (!menu?.contains(event.target) || event.target.closest("button,a")) closeMenu();
  });
  document.addEventListener("focusin", event => {
    if (!menu?.contains(event.target)) closeMenu();
  });
  document.addEventListener("keydown", event => {
    if (event.key === "Escape" && menu?.open) {
      event.preventDefault();
      closeMenu();
    }
  });

  // Search entries refer only to controls, never to the values of text fields,
  // history, tokens, service descriptions or uploaded files.
  const entries = [
    ["sysVol", "Громкость", "звук сделать громче тише прибавить убавить динамик"],
    ["btnQuickMute", "Включить или выключить микрофон", "микрофоны отключить включить заглушить микрофон mute"],
    ["btnQuickBt", "Подключить телефон по Bluetooth", "телефон колонка блютуз блютус bluetooth bt сопряжение айфон смартфон подключение"],
    ["tmKind", "Таймер", "поставить создать запустить добавить время отсчет"],
    ["tmKind", "Будильник", "поставить завести добавить создать пробуждение разбуди утро расписание", "alarm"],
    ["astName", "Имя ассистента", "алиса имя поменять изменить сменить переименовать слово активации джарвис пятница макс"],
    ["btnOtaCheck", "Обновление прошивки", "проверить обновления обновить скачать версию ota установить переустановка"],
    ["logDownload", "Скачать лог · 1 МБ", "лог логи загрузить выгрузить журнал событий сохранить файл log поддержка"],
    ["healthDownload", "Скачать отчёт о станции", "диагностика проверить состояние поддержка отчет"],
    ["settingsDownload", "Копия настроек", "резервная копия восстановить перенос сохранить файл бэкап backup"],
    ["stationTimeCard", "Время и часовой пояс", "часы настроить изменить время синхронизация дата ntp часовой пояс timezone"],
    ["devHost", "Адрес и имя станции в сети", "wi-fi wifi вай фай вайфай адрес ip телефон подключение ethernet интернет локальная сеть имя станции сетью"],
    ["sysDnsChoice", "Настройки DNS", "защищенный dns днс сеть интернет автоподбор"],
    ["btnSmartOpenWizard", "Мастер настройки", "первая настройка начать сначала как настроить колонку пошагово"],
    ["btnRebootStation", "Перезагрузить станцию", "рестарт перезагрузка перезапуск"],
    ["wifiAdbEnabled", "Отладка по сети", "wifi adb вайфай команды"],
    ["actShort", "Кнопки на станции и пульте", "назначение управление колесо поворот нажатие переназначить"],
    ["actLong", "Удержание Алисы на станции", "мастер установки долгое нажатие зажатие кнопки сверху алиса"],
    ["remoteLong", "Удержание Алисы на пульте", "мастер установки долгое нажатие зажатие кнопки пульта алиса рация"],
    ["bootanimCard", "Заставка при включении", "загрузка анимация логотип bootanimation"],
    ["btnStartupShow", "Стартовое шоу", "включение приветствие заставка"],
    ["dashEdit", "Настроить главную", "виджеты порядок плитки экран"],
    ["musicProvider", "Выбрать единый плеер станции", "музыка радио spotify спотифай яндекс музыка soundcloud qobuz tidal кобуз тайдал flac hi-res lossless моя волна плеер подключить вход трек песня слушать"],
    ["mediaReceivers", "AirPlay и музыка по сети", "айфон iphone apple air play телефон передать музыку прием"],
    ["yandexAlarmCard", "Будильники Яндекса", "будильник яндекс расписание дом алиса штатные облако"],
    ["settingsTVLayout", "Главный экран телевизора", "настройка тв обои виджеты рабочий стол лаунчер launcher переключить экран"],
    ["settingsTVMarket", "Магазин приложений", "установить приложение программы скачать"],
    ["remoteInputMode", "Пульт для телевизора", "управление смарт тв тачпад джойстик кнопки tv мышь"],
    ["btnPairBleRemote", "Подключить пульт", "сопряжение bluetooth ble пульта настроить пульт"],
    ["btnFindBleRemote", "Найти пульт", "зуммер потерял поиск сигнал"],
    ["remoteTextInput", "Ввести текст на ТВ", "написать строка поиск отправить клавиатура телевизор"],
    ["btnActivateIme", "Клавиатура ТВ", "настроить ввод телевизор"],
    ["btnChooseApk", "Установить приложение из APK", "apk апк загрузить скачать установить приложение файл айфон ios андроид"],
    ["btnRefreshApps", "Установленные приложения", "список открыть удалить приложение софт программы"],
    ["astVoice", "Голос ассистента", "алиса изменить сменить женский мужской голос ответа"],
    ["aliceTextPrompt", "Написать ассистенту", "текстом спросить алиса сообщение вопрос"],
    ["aliceHistory", "История общения", "разговор переписка ответы диалог алиса"],
    ["micSensitivity", "Чувствительность микрофонов", "голос плохо слышит меня речь микрофон микрофоны дальность чувствительность настройка микрофонов"],
    ["astWakeEn", "Отклик на имя", "голос пробуждение вызов алиса активация"],
    ["astQuickMusic", "Команды без имени", "быстрые стоп следующая следующее музыка алиса"],
    ["astWakeGuard", "Защита от ложных срабатываний", "ложное пробуждение включается сама kws защита"],
    ["astQuietWhisper", "Тихий ответ на шёпот", "шепотом тихо алиса"],
    ["badgeMicDsp", "Проверить микрофон", "диагностика захват rms уровень сигнала vad"],
    ["nsEnable", "Шумоподавление", "шум фильтр фон помехи webrtc подавление шума"],
    ["aecEnable", "Подавление эха", "эхоподавление эхо слышит себя aec"],
    ["locCity", "Город и погода", "местоположение город прогноз погоды"],
    ["newMemoryNote", "Память и заметки", "личные факты запомнить алиса память"],
    ["listenerPick", "Семейные профили", "пользователь профиль семья создать собеседник"],
    ["astFastRealtimeFollowup", "Быстрый старт Realtime", "прогрев скорость чатгпт chatgpt realtime быстрый старт ожидание повторный запрос соединение"],
    ["astRouting", "Подключение модели (Gemini, ChatGPT, DeepSeek)", "искусственный интеллект ии модель провайдер сервер локальный пк облако gemini openai chatgpt deepseek дипсик qwen подписка oauth распознавание речи"],
    ["astApiKey", "Ключ API ассистента", "gemini openai api key ключ токен"],
    ["astPrompt", "Характер ассистента", "промпт инструкция стиль ответа общение"],
    ["astAgentMode", "Режим агента", "управление adb агент система"],
    ["astAgentOrchestrator", "Оркестратор агентов (Gemini 3.6 Flash)", "оркестратор субагенты агенты 3.6 flash gemini 4 live яндекс музыка сказки новости экран adb web home media"],
  ["astGeminiFallbackKeys", "Ротация API-ключей Gemini", "ротация резервный ключ gemini квота лимит бесплатный платный автовозврат"],
    ["audioRoutes", "Куда выводить звук", "hdmi телевизор проектор наушники динамики выход звука"],
    ["eqPreset", "Эквалайзер", "профиль звук музыка баланс ночной режим"],
    ["bassBoost", "Усиление баса", "бас низкие частоты басы"],
    ["startupVolume", "Громкость при включении", "ограничение громкости старт максимум"],
    ["detailsEq10", "10-полосный эквалайзер", "полосы частоты эквалайзер ручной"],
    ["detailsSpeakerTest", "Проверка динамиков", "тест звук тоны диагностика"],
    ["detailsSoundMic", "Микрофоны и чувствительность (Звук)", "микрофоны микрофон чувствительность шумоподавление эхоподавление звук"],
    ["ringModes", "Подсветка кольца", "режим подсветки подсветку лампочки свет включить выключить радуга цветомузыка"],
    ["ringBrightness", "Яркость подсветки", "кольцо светодиоды индикатор свет яркость подсветка отключить"],
    ["ringColor", "Цвет кольца", "индикатор подсветка цвет поменять радуга"],
    ["scrMode", "Экран станции", "индикатор дисплей матрица часы экранчик погасить"],
    ["nightScheduleBox", "Ночной режим (не беспокоить)", "ночной ночь не беспокоить выключить часы расписание экран тихие часы"],
    ["scrBri", "Яркость экрана", "дисплей матрица индикатор яркость часов"],
    ["scrAutoBriSens", "Чувствительность автояркости", "датчик света автояркость темно экран"],
    ["assistantVolume", "Громкость голоса ассистента", "громкость алисы голоса ответов ассистент chatgpt"],
    ["clockStyle", "Стиль часов", "цифры время формат часы матрица"],
    ["visualizerStyle", "Анимация под музыку", "спектр визуализация визуализатор музыка экран"],
    ["faceStudio", "Лицо на экране", "персонаж аватар предпросмотр эмоции матрица"],
    ["scrText", "Бегущая строка", "текст надпись экран показать"],
    ["scrDisableReplyMarquee", "Отключить бегущую строку при ответах", "бегущая строка ответы ассистент алиса экран матрица отключить выключить текст"],
    ["housePresets", "Сценарии дома", "кино спокойной ночи я дома запустить сценарий избранное"],
    ["houseXiaomi", "Xiaomi и Aqara", "сяоми аккара акара ксяоми"],
    ["yaHome", "Дом с Яндексом", "комнаты лампочки умный дом климат свет группы устройства"],
    ["yandexIotCard", "Подключить Яндекс Умный дом", "iot токен oauth client id дом с алисой ключ доступа"],
    ["houseDevices", "Устройства дома", "подключить устройство умный дом розетки лампы датчики"],
    ["ruleNew", "Автоматизация дома", "умный дом правило расписание сценарий"],
    ["houseRange", "Датчики", "показания история график умный дом"],
    ["houseHA", "Устройства Home Assistant", "умный дом home assistant подключить автоматизации ха"],
    ["haLocalCard", "Home Assistant на колонке", "установить переустановить обновить удалить home assistant ха ha"],
    ["zigbeeCard", "Устройства Zigbee", "подключить zigbee зигби датчик лампа лента rgb цвет подсветка розетка умный дом"],
    ["btnPluginImportOpen", "Добавить плагин", "установить расширения плагины модули"],
    ["resetCard", "Сброс настроек", "сброс сбросить настройки по умолчанию заводские ассистент звук подсветка экран музыка пульт умный дом плагины"]
  ];

  // Navigate without firing the destination button or changing device state.
  function revealSetting(target, kind) {
    const node = typeof target === "string" ? $(target) : target;
    if (!node) return;
    if (basics() && node.closest(".adv-details, .advanced-only")) {
      document.querySelector('[data-level="full"]').click();
      window.showToast?.("Открыты все настройки. Вернуться к основным можно через «Управление».");
    }
    const panel = node.closest(".panel");
    if (panel && !panel.classList.contains("active")) {
      document.querySelector('#tabNav [data-tab="' + panel.id.slice(4) + '"]').click();
    }
    window.stationUi?.reveal(node);
    // Select the right form, including when returning from a different one.
    if (node.id === "tmKind") node.querySelector(kind === "alarm" ? '[data-kind="alarm"]' : '[data-kind="timer"]').click();
    const reveal = () => {
      for (let parent = node; parent; parent = parent.parentElement) {
        if (parent.tagName === "DETAILS") parent.open = true;
      }
    };
    reveal();
    requestAnimationFrame(() => {
      reveal();
      const visible = n => n && n.getClientRects().length && !n.disabled;
      // An OTA check or a radio source may temporarily disable an input.
      const focus = visible(node) ? node : node.closest(".card") || panel;
      if (!visible(focus)) {
        window.showToast?.("Настройка сейчас недоступна", true);
        return;
      }
      const anchor = focus.matches("details") ? focus.querySelector("summary") : focus;
      if (!anchor.matches("input,select,textarea,button,summary,a[href],[tabindex]")) {
        anchor.tabIndex = -1;
        anchor.addEventListener("blur", () => anchor.removeAttribute("tabindex"), {once: true});
      }
      anchor.focus({preventScroll: true});
      const box = anchor.closest(".form-row") || anchor;
      box.classList.add("setting-match");
      box.scrollIntoView({block: box.offsetHeight > window.innerHeight * .55 ? "start" : "center"});
      setTimeout(() => box.classList.remove("setting-match"), 2200);
    });
  }
  window.revealSetting = revealSetting;

  $("goToVoiceKey").addEventListener("click", () => revealSetting($("goToVoiceKey").dataset.target || "astApiKey"));
  const launcher = $("findSettings");
  const dialog = el("dialog");
  dialog.id = "settingsFinder";
  dialog.setAttribute("aria-labelledby", "settingsTitle");
  launcher.setAttribute("aria-controls", dialog.id);
  const title = el("h2", "", "Найти настройку");
  title.id = "settingsTitle";
  const close = el("button", "", "×");
  close.type = "button";
  close.setAttribute("aria-label", "Закрыть");
  const head = el("header");
  head.append(title, close);
  const query = el("input");
  query.id = "settingsQuery";
  query.type = "search";
  query.placeholder = "Например, будильник или Bluetooth";
  query.autocomplete = "off";
  query.spellcheck = false;
  query.autofocus = true;
  query.setAttribute("aria-label", "Что хотите настроить?");
  const results = el("div");
  results.id = "settingsResults";
  const status = el("p", "hint");
  status.setAttribute("role", "status");
  dialog.append(head, query, status, results);
  document.body.append(dialog);

  function normalize(value) {
    return value.toLowerCase().replace(/ё/g, "е").replace(/wi[\s-]*fi/g, "wifi")
      .replace(/[^a-zа-я0-9]+/g, " ").trim();
  }
  function matches(terms, title, words, section) {
    let score = 0;
    for (const word of terms) {
      if (title.startsWith(word)) score += 4;
      else if (title.includes(word)) score += 3;
      else if (words.includes(word)) score += 2;
      else if (section.includes(word)) score += 1;
      else return 0;
    }
    return score;
  }
  function findSettings(q) {
    const terms = q.split(" ").filter(word => !["как", "у", "на", "и", "для", "с", "в", "где", "по"].includes(word));
    const hits = [];
    for (const [id, label, aliases, kind] of entries) {
      const target = $(id);
      if (!target || (id !== "haLocalCard" && target.closest("[hidden]"))) continue;
      const panel = target.closest(".panel");
      const section = panel ? document.querySelector('#tabNav [data-tab="' + panel.id.slice(4) + '"]')?.dataset.title : "Управление";
      const rank = q ? matches(terms, normalize(label), normalize(aliases), normalize(section || "")) : 1;
      if (rank) hits.push({id, label, kind, section, rank});
    }
    if (!q) hits.splice(8);
    else hits.sort((a, b) => b.rank - a.rank);
    return hits;
  }
  function render() {
    const q = normalize(query.value);
    const hits = findSettings(q);
    status.textContent = !q ? "Часто ищут" : hits.length ? "Найдено " + hits.length :
      "Ничего не найдено. Попробуйте другое слово, например «звук».";
    results.replaceChildren();
    for (const {id, label, kind, section} of hits) {
      const item = el("button");
      item.type = "button";
      item.dataset.setting = id;
      const caption = el("span", "", label);
      caption.append(el("small", "", section));
      item.append(caption);
      item.addEventListener("click", () => {
        dialog.close();
        requestAnimationFrame(() => revealSetting(id, kind));
      });
      results.append(item);
    }
    results.scrollTop = 0;
  }
  function fitKeyboard() {
    if (!window.visualViewport) return;
    dialog.style.setProperty("--finder-space", Math.max(200, window.visualViewport.height - 24) + "px");
  }
  dialog.addEventListener("close", () => window.visualViewport?.removeEventListener("resize", fitKeyboard));
  launcher.addEventListener("click", () => {
    fitKeyboard();
    window.visualViewport?.addEventListener("resize", fitKeyboard);
    closeMenu();
    query.value = "";
    render();
    dialog.showModal();
    query.focus();
  });
  query.addEventListener("input", render);
  close.addEventListener("click", () => dialog.close());
  dialog.addEventListener("click", event => {
    if (event.target !== dialog) return;
    const rect = dialog.getBoundingClientRect();
    if (event.clientX < rect.left || event.clientX > rect.right ||
        event.clientY < rect.top || event.clientY > rect.bottom) dialog.close();
  });
  dialog.addEventListener("keydown", event => {
    if (event.isComposing) return;
    const current = event.target;
    if (event.key === "Escape") {
      event.preventDefault();
      dialog.close();
    } else if (event.key === "Enter" && current === query) {
      event.preventDefault();
      results.firstElementChild?.click();
    } else if (event.key === "ArrowDown" || event.key === "ArrowUp") {
      event.preventDefault();
      const down = event.key === "ArrowDown";
      const next = current === query ? (down ? results.firstElementChild : results.lastElementChild) :
        (down ? current.nextElementSibling : current.previousElementSibling);
      (next || query).focus();
    }
  });
})();
