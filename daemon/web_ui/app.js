(function () {
  const $ = (id) => document.getElementById(id);
  const safeMediaUrl = (u) => {
    if (typeof u !== "string") return "";
    const t = u.trim();
    return /^(https?:\/\/|\/)/i.test(t) ? t : "";
  };
  const isPostOtaValid = (d) => {
    if (!d || !d.postOtaWizardPending) return false;
    const pv = String(d.postOtaWizardVersion || "").replace(/^v/i, "").trim();
    const fv = String(d.firmwareVersion || "").replace(/^v/i, "").trim();
    return Boolean(pv && fv && pv === fv);
  };
  let state = null;
  let ws = null;
  let wsReconnectTimer = null;
  let httpPollTimer = null;
  let wsWatchdogTimer = null;
  let lastWsMsgAt = 0;
  let saveTimer = null;
  let configPushInFlight = 0;
  const dirtySections = new Set();
  let volTimer = null;
  let volumeSending = false;
  let desiredVolume = null;
  let appliedVolume = null;
  let lastAudible = 10;
  try {
    const saved = Number(localStorage.getItem("os_last_audible"));
    if (Number.isInteger(saved) && saved > 0 && saved <= 100) lastAudible = saved;
  } catch {}
  let ampVolTimer = null;
  const ampVolTimers = {};
  let ampVolPendingUntil = 0;
  let toastTimer = null;
  let lastHistSig = "";
  let wizStep = 1;
  let wizPrevStep = 1;
  let wizPopulatedOnce = false;
  let wizAnimRaf = null;
  let wizConfetti = [];
  let otaPendingRestart = false;
  let bootanimBusy = false;
  let wifiAdbBusy = false;
  let isMidi = false;

  // Station Midi (Yandex Station Midi / cucumber) has no Android runtime and no stock
  // Yandex cloud. Prune Android/Yandex-only DOM surfaces and lock the music tab to the
  // local radio + plugin providers once /api/status reports platform="midi".
  function applyMidiUi() {
    if (isMidi) return;
    isMidi = true;
    if ($("factoryWheel")) $("factoryWheel").hidden = true;
    if ($("rotaryOptions")) $("rotaryOptions").hidden = false;
    document.body.classList.add("platform-midi");
    document.title = "OpenStation Midi — Панель управления";
    const brand = document.querySelector(".brand span");
    if (brand) brand.innerHTML = "OpenStation <strong>Midi</strong>";
    const hide = (id) => { const el = $(id); if (el) el.classList.add("midi-hide"); };
    const hideClosest = (id, sel) => {
      const el = $(id);
      if (el) { const t = el.closest(sel); if (t) t.classList.add("midi-hide"); }
    };
    // Header / overview / navigation
    hide("btnQuickBt");
    hide("btnOpenWizard");
    hide("btnSmartOpenWizard");
    hide("badgeOtaUpdate");
    // Music: drop the hardcoded Yandex provider buttons immediately; syncMusicProvider()
    // will then fill the real filtered service list from /api/music/provider.
    const group = $("musicProvider");
    if (group) {
      group.replaceChildren();
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "seg active";
      btn.dataset.provider = "radio";
      btn.textContent = "Интернет-радио";
      btn.setAttribute("aria-pressed", "true");
      group.append(btn);
    }
    hide("musicYandexLogin");
    hide("fkPanel");
    hide("musicLoginCard");
    hide("mediaReceivers");
    hide("musicSpotify");
    hide("musicSoundCloud");
    hide("musicQobuz");
    hide("musicTidal");
    hide("musicMain");
    hide("btnRadioTv");
    // Sound tab: Max-only routing, channel trims and 25x16 screen studio
    hideClosest("audioRoutes", ".form-row");
    const thinTrim = [...document.querySelectorAll("details.adv-details > summary")]
      .find((s) => s.textContent.includes("Тонкий баланс громкости"));
    if (thinTrim) thinTrim.closest("details")?.classList.add("midi-hide");
    const screenCard = [...document.querySelectorAll("#tab-sound .card > h2")]
      .find((h) => h.textContent.trim() === "Экран станции");
    if (screenCard) screenCard.closest(".card")?.classList.add("midi-hide");
    // Home tab: Android / Home Assistant / Yandex IoT blocks
    hide("haLocalCard");
    hide("haSetupCard");
    hide("haScenesCard");
    hide("yandexIotCard");
    hide("yaHome");
    // System tab: OTA/bootanimation/IME/startup show/Wi-Fi ADB/Private DNS/Pulsar
    hide("otaCard");
    hide("btnActivateIme");
    hide("btnStartupShow");
    hide("btnRestartWifiAdb");
    hide("wifiAdbStatusBanner");
    hide("wifiAdbCmdRow");
    hideClosest("wifiAdbBadge", ".row-between");
    hideClosest("wifiAdbEnabled", ".form-row");
    hideClosest("wyoUseLocalKws", ".form-row");
    hideClosest("wyoPulsarNearest", ".form-row");
    const dnsLabel = [...document.querySelectorAll("#tab-system label")]
      .find((l) => l.textContent.trim() === "Защищённый DNS");
    if (dnsLabel) dnsLabel.closest(".form-row")?.classList.add("midi-hide");
    // Assistant tab: local wake word / GigaAM / GigaEzh (no dlopen in static musl build)
    hide("astWakePhraseRow");
    hideClosest("astWakeEn", ".form-row");
    hideClosest("astWakeGuard", ".form-row");
    hideClosest("astGigaEzhEn", ".form-row");
    hide("astGigaEzhThrRow");
    hideClosest("astGigaAmAsrEn", ".form-row");
    hideClosest("captureMode", ".form-row");
    hideClosest("pdmGain", ".grid-2-tight");
    // Lock music defaults to the local radio provider
    currentMusicProvider = "radio";
    voiceMusicProvider = "radio";
    renderVoiceMusicConfig("radio", Boolean(voiceMusicLocked));
    renderMusicProvider("radio");
  }

  const COMPONENT_RU = {
    daemon: "Система",
    launcher: "ТВ-экран",
    ime: "Клавиатура",
    bootanimation: "Заставка"
  };

  const ISO_FREQS = [31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000];
  const ISO_LABELS = ["31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"];
  const EQ_PRESETS = {
    balanced: [2.0, 1.5, 0.5, 0.0, 0.0, 0.5, 1.0, 1.5, 1.5, 1.0],
    flat: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
    bass_boost: [7.5, 6.0, 4.0, 1.5, 0.0, 0.0, 0.5, 1.5, 2.0, 1.5],
    vocal: [-3.0, -2.0, 0.0, 1.5, 3.0, 4.5, 4.0, 2.0, 0.5, -1.0],
    night: [-6.0, -4.5, -1.5, 0.5, 1.5, 2.0, 1.5, 0.5, -1.0, -2.0],
    rock: [4.5, 3.5, 1.5, -1.0, -1.5, 0.5, 2.5, 3.5, 4.0, 3.5],
    electronic: [5.5, 4.5, 2.0, 0.0, -1.0, 1.0, 2.5, 4.0, 5.0, 4.5],
    custom: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
  };
  let currentEqBands = [2.0, 1.5, 0.5, 0.0, 0.0, 0.5, 1.0, 1.5, 1.5, 1.0];
  let currentMemoryNotes = [];
  let switchingListener = false;
  let stationClockMeta = { offsetMs: 0, utcOffsetSec: null, tz: "", autoTimeZone: true, synced: false, source: "" };
  let browserClockFallbackSent = false;

  function normalizeUiTimezone(tz) {
    const z = String(tz || "").trim();
    if (z === "Asia/Almaty" || z === "Asia/Qostanay") return "Etc/GMT-5";
    if (z === "Europe/Kyiv") return "Europe/Kiev";
    return z;
  }

  function applyStationTimeMeta(t) {
    if (!t || typeof t.epochMs !== "number") return;
    stationClockMeta.offsetMs = t.epochMs - Date.now();
    stationClockMeta.utcOffsetSec = (typeof t.utcOffsetSec === "number") ? t.utcOffsetSec : null;
    stationClockMeta.tz = t.tz || "";
    if (typeof t.autoTimeZone === "boolean") stationClockMeta.autoTimeZone = t.autoTimeZone;
    stationClockMeta.synced = !!t.synced;
    stationClockMeta.source = t.source || "system";
    renderStationTimeWidget();
    syncTimezoneControls();
  }

  function syncTimezoneControls() {
    const normTz = normalizeUiTimezone(stationClockMeta.tz);
    const desired = stationClockMeta.autoTimeZone ? "auto" : (normTz || "auto");
    ["wizTimezone", "sysTimezone"].forEach((id) => {
      const sel = $(id);
      if (!sel || document.activeElement === sel) return;
      if (desired !== "auto" && ![...sel.options].some((o) => o.value === desired)) {
        const opt = document.createElement("option");
        opt.value = desired;
        opt.textContent = desired;
        sel.appendChild(opt);
      }
      if ([...sel.options].some((o) => o.value === desired)) {
        sel.value = desired;
      }
    });
    const wizHint = $("wizTzHint");
    if (wizHint && stationClockMeta.tz) {
      const hhmm = formatStationHMS(false);
      const modeTxt = stationClockMeta.autoTimeZone ? "авто по IP" : "выбран вручную";
      wizHint.textContent = `Сейчас на станции: ${hhmm} · ${stationClockMeta.tz} (${modeTxt})`;
    }
  }

  function formatStationHMS(withSec = true, baseMs = Date.now()) {
    const ms = baseMs + (stationClockMeta.offsetMs || 0);
    let d;
    let useUtc = false;
    if (typeof stationClockMeta.utcOffsetSec === "number" && Number.isFinite(stationClockMeta.utcOffsetSec)) {
      d = new Date(ms + stationClockMeta.utcOffsetSec * 1000);
      useUtc = true;
    } else {
      d = new Date(ms);
    }
    const p2 = (n) => String(n).padStart(2, "0");
    const h = p2(useUtc ? d.getUTCHours() : d.getHours());
    const m = p2(useUtc ? d.getUTCMinutes() : d.getMinutes());
    const s = p2(useUtc ? d.getUTCSeconds() : d.getSeconds());
    return withSec ? `${h}:${m}:${s}` : `${h}:${m}`;
  }

  function renderStationTimeWidget() {
    const badge = $("stationTimeBadge");
    const banner = $("stationTimeBanner");
    if (!badge && !banner) return;
    const hms = formatStationHMS(true);
    const ms = Date.now() + (stationClockMeta.offsetMs || 0);
    const useUtc = typeof stationClockMeta.utcOffsetSec === "number" && Number.isFinite(stationClockMeta.utcOffsetSec);
    const d = useUtc ? new Date(ms + stationClockMeta.utcOffsetSec * 1000) : new Date(ms);
    const p2 = (n) => String(n).padStart(2, "0");
    const dStr = `${useUtc ? d.getUTCFullYear() : d.getFullYear()}-${p2((useUtc ? d.getUTCMonth() : d.getMonth()) + 1)}-${p2(useUtc ? d.getUTCDate() : d.getDate())}`;
    const srcLabel = ({ sntp: "SNTP", http: "HTTP", browser: "Браузер", system: "Системные" })[stationClockMeta.source] || "Локальные";
    if (badge) {
      badge.textContent = formatStationHMS(false);
      badge.className = "badge " + (stationClockMeta.synced ? "ok" : "warn");
    }
    if (banner) {
      const tzTxt = stationClockMeta.tz || "часовой пояс не задан";
      banner.textContent = `${dStr} ${hms} · ${tzTxt} · ${srcLabel}`;
      banner.className = "status-banner " + (stationClockMeta.synced ? "ok" : "warn");
    }
    const wizHint = $("wizTzHint");
    if (wizHint && stationClockMeta.tz) {
      const modeTxt = stationClockMeta.autoTimeZone ? "авто по IP" : "выбран вручную";
      wizHint.textContent = `Сейчас на станции: ${formatStationHMS(false)} · ${stationClockMeta.tz} (${modeTxt})`;
    }
  }
  function showRouting() {
    const mode = $("astRouting").value;
    $("astPcFields").hidden = mode !== "pc";
    $("astCloudFields").hidden = mode !== "cloud";
    if ($("astChatGptOAuthFields")) $("astChatGptOAuthFields").hidden = mode !== "chatgpt_oauth";
    $("astRouteHint").textContent = ({
      pc: "Быстрые команды и вопросы на домашнем ПК (голосовой ввод через облачное распознавание Gemini).",
      cloud: "Выберите модель для ответов и сохраните её ключ. Для голосовых запросов используйте Gemini или включите распознавание речи DeepSeek.",
      chatgpt_oauth: "Экспериментальный режим Realtime. Для входа используйте аккаунт ChatGPT Plus или Pro.",
      live: "Прямой голосовой диалог с Gemini Live без промежуточной оффлайн-модели: быстрее отклик, выше точность речи и распознавание экрана ТВ."
    })[mode] || "";
  }
  async function refreshStatus(populateInputs = false) {
    const s = await api("/api/status");
    applyTelemetry(s, populateInputs);
    return s;
  }
  let cgOauthPollTimer = null;
  let cgOauthPollSeq = 0;
  let cgOauthPollInFlight = false;
  function stopCgOauthPoll() {
    cgOauthPollSeq++;
    if (cgOauthPollTimer) { clearInterval(cgOauthPollTimer); cgOauthPollTimer = null; }
  }
  function renderChatGptOAuth(o) {
    const st = $("cgOauthStatus");
    const box = $("cgOauthDeviceBox");
    const btnIn = $("btnCgOauthLogin");
    const btnOut = $("btnCgOauthLogout");
    if (!st) return;
    const info = o || {};
    const logged = !!info.loggedIn;
    const pending = !!info.pending;
    if (pending) {
      st.textContent = logged
        ? "Переподключение ChatGPT — подтвердите вход в браузере…"
        : "Ожидание подтверждения входа в браузере…";
      st.className = "status-banner live";
    } else if (logged) {
      const who = [info.email, info.plan ? String(info.plan).toUpperCase() : ""].filter(Boolean).join(" · ");
      const rtSuffix = info.realtimeState === "ready"
        ? " · Голос: Realtime"
        : (info.realtimeState === "fallback" ? " · Режим: Codex + TTS" : "");
      const errSuffix = info.error ? ` · Ошибка: ${info.error}` : "";
      st.textContent = `Вход выполнен${who ? ": " + who : ""}${rtSuffix}${errSuffix}`;
      st.className = info.error ? "status-banner warn" : "status-banner ok";
    } else if (info.error) {
      st.textContent = `Ошибка входа: ${info.error}`;
      st.className = "status-banner err";
    } else {
      st.textContent = "Аккаунт ChatGPT не подключён";
      st.className = "status-banner";
    }
    if (box) box.hidden = !pending;
    if (pending && info.userCode && $("cgOauthCode")) {
      $("cgOauthCode").textContent = info.userCode;
    }
    if (info.verificationUrl && $("cgOauthLink")) {
      const vUrl = String(info.verificationUrl).trim();
      if (/^https?:\/\//i.test(vUrl)) {
        $("cgOauthLink").href = vUrl;
        $("cgOauthLink").textContent = vUrl;
      } else {
        $("cgOauthLink").removeAttribute("href");
        $("cgOauthLink").textContent = "";
      }
    }
    if (btnIn) {
      btnIn.textContent = logged ? "Переподключить ChatGPT" : "Войти через ChatGPT";
      btnIn.disabled = pending;
    }
    if (btnOut) btnOut.hidden = !logged;
    if (pending && !cgOauthPollTimer) {
      const pollSeq = ++cgOauthPollSeq;
      cgOauthPollTimer = setInterval(async () => {
        if (document.hidden || cgOauthPollInFlight) return;
        cgOauthPollInFlight = true;
        try {
          const cur = await api("/api/assistant/chatgpt_oauth/status");
          if (pollSeq !== cgOauthPollSeq) return;
          renderChatGptOAuth(cur);
          if (!cur?.pending) {
            stopCgOauthPoll();
            if (cur?.loggedIn && !cur?.error) {
              showToast("Вход в ChatGPT выполнен!");
              refreshStatus().catch(() => {});
            } else if (cur?.error) {
              showToast("Ошибка входа ChatGPT: " + cur.error, true);
              refreshStatus().catch(() => {});
            }
          }
        } catch {} finally {
          cgOauthPollInFlight = false;
        }
      }, 3000);
    } else if (!pending) {
      stopCgOauthPoll();
    }
  }
  let cloudEditing = false;
  const deepSeekDefaultModel = "deepseek-flash";
  const CLOUD_PRESETS_META = {
    openai: { label: "OpenAI", baseUrl: "https://api.openai.com/v1", modelHint: "gpt-4o" },
    openrouter: { label: "OpenRouter", baseUrl: "https://openrouter.ai/api/v1", modelHint: "openai/gpt-4o-mini" },
    groq: { label: "Groq", baseUrl: "https://api.groq.com/openai/v1", modelHint: "llama-3.3-70b-versatile" },
    gemini_openai: { label: "Google Gemini", baseUrl: "https://generativelanguage.googleapis.com/v1beta/openai", modelHint: "gemini-2.5-flash" },
    deepseek: { label: "DeepSeek", baseUrl: "https://api.deepseek.com", modelHint: deepSeekDefaultModel },
    glm: { label: "GLM (Z.ai)", baseUrl: "https://api.z.ai/api/paas/v4", modelHint: "glm-4.5-air" },
    qwen: { label: "Qwen", baseUrl: "", modelHint: "qwen-plus" },
    ollama: { label: "Ollama", baseUrl: "http://192.168.1.20:11434/v1", modelHint: "qwen2.5:7b", keyless: true },
    lmstudio: { label: "LM Studio", baseUrl: "http://192.168.1.20:1234/v1", modelHint: "local-model", keyless: true },
    custom: { label: "Своё", baseUrl: "", modelHint: "gpt-4o", keyless: true }
  };
  function customPresetsList(c) {
    return Array.isArray(c?.cloudCustomPresets) ? c.cloudCustomPresets : [];
  }
  function findCustomPreset(c, provider) {
    return customPresetsList(c).find((p) => p && p.id === provider) || null;
  }
  function defaultCloudBaseUrl(provider, workspace, c) {
    const cp = findCustomPreset(c, provider);
    if (cp && cp.baseUrl) return cp.baseUrl;
    if (provider === "qwen") {
      const ws = (workspace || "").trim();
      return ws ? `https://${ws}.maas.aliyuncs.com/compatible-mode/v1` : "";
    }
    return CLOUD_PRESETS_META[provider]?.baseUrl || "";
  }
  function hasSavedKeyForProvider(c, provider, workspace, customBase) {
    const savedList = Array.isArray(c?.cloudSavedKeyProviders) ? c.cloudSavedKeyProviders : [];
    const sameActive = (c?.cloudProvider || "deepseek") === provider &&
      (provider !== "qwen" || (workspace || "") === (c?.cloudWorkspace || "")) &&
      (customBase || "") === (c?.cloudBaseUrl || "");
    if (sameActive && c?.cloudKeySet) return true;
    if ((c?.cloudProvider || "") !== provider && savedList.includes(provider)) return true;
    return false;
  }
  function isKeylessCloudProvider(provider, effBaseUrl) {
    if (CLOUD_PRESETS_META[provider]?.keyless) {
      if (provider === "ollama" || provider === "lmstudio") return true;
    }
    if (/^http:\/\//i.test(effBaseUrl || "")) return true;
    if ((provider === "custom" || String(provider).startsWith("custom_")) && effBaseUrl) return true;
    return false;
  }
  function ensureCloudSelectOption(provider, label) {
    const sel = $("astCloudProvider");
    if (!sel || typeof document === "undefined" || !Array.isArray(sel.options || null) && !sel.options) return;
    const opts = Array.from(sel.options || []);
    if (!opts.some((o) => o.value === provider)) {
      const opt = document.createElement("option");
      opt.value = provider;
      opt.textContent = label || provider;
      sel.appendChild(opt);
    }
  }
  function renderCloudPresetControls(c, activeProvider) {
    if (typeof document === "undefined") return;
    const savedKeys = new Set(Array.isArray(c?.cloudSavedKeyProviders) ? c.cloudSavedKeyProviders : []);
    if (c?.cloudKeySet && c?.cloudProvider) savedKeys.add(c.cloudProvider);
    const grid = $("astCloudPresetGrid");
    if (grid && typeof grid.querySelectorAll === "function") {
      grid.querySelectorAll("[data-cprov]").forEach((btn) => {
        const pid = btn.dataset.cprov;
        btn.classList.toggle("active", pid === activeProvider);
        btn.classList.toggle("has-key", savedKeys.has(pid));
      });
    }
    const tabs = $("astCloudCustomTabs");
    if (tabs && typeof tabs.replaceChildren === "function") {
      tabs.replaceChildren();
      const presets = customPresetsList(c);
      presets.forEach((p) => {
        if (!p || !p.id) return;
        ensureCloudSelectOption(p.id, p.label || p.id);
        const pill = document.createElement("button");
        pill.type = "button";
        pill.className = "cloud-tab-pill" + (p.id === activeProvider ? " active" : "");
        const titleSpan = document.createElement("span");
        titleSpan.textContent = p.label || p.id;
        pill.appendChild(titleSpan);
        const delSpan = document.createElement("span");
        delSpan.className = "cloud-tab-del";
        delSpan.textContent = "×";
        delSpan.title = "Удалить пресет";
        delSpan.onclick = (ev) => {
          ev.stopPropagation();
          deleteCustomCloudPreset(p.id, p.label || p.id);
        };
        pill.appendChild(delSpan);
        pill.onclick = () => selectCloudProviderUI(p.id);
        tabs.appendChild(pill);
      });
    }
  }
  function deepSeekStatus(c) {
    if (c?.mode !== "gemini" || c.routing !== "cloud" || c.cloudProvider !== "deepseek") return null;
    if (!c.cloudKeySet) return { text: "Укажите ключ DeepSeek.", target: "astCloudKey" };
    if (!c.deepseekVoice && !c.geminiApiKeySet)
      return { text: "Чат DeepSeek настроен. Для голоса включите распознавание речи DeepSeek или добавьте ключ Gemini.", target: "astDeepSeekVoice" };
    return { text: c.deepseekVoice ? "Распознавание речи и ответы через DeepSeek" : "Ответы через DeepSeek, распознавание речи через Gemini" };
  }
  function showCloudProvider() {
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider").value || "deepseek";
    const qwen = provider === "qwen";
    const wsVal = $("astWorkspaceRow") ? ($("astCloudWorkspace")?.value || "").trim() : "";
    const defBase = defaultCloudBaseUrl(provider, wsVal, current);
    const rawBase = ($("astCloudBaseUrl")?.value || "").trim();
    const customBase = (rawBase && rawBase !== defBase) ? rawBase : "";
    $("astDeepSeekVoiceRow").hidden = !(provider === "deepseek" && !customBase);
    $("astCloudModel").placeholder = provider === "deepseek"
      ? deepSeekDefaultModel
      : (CLOUD_PRESETS_META[provider]?.modelHint || "Из кабинета провайдера");
    if ($("astCloudBaseUrl")) {
      $("astCloudBaseUrl").placeholder = defBase || "https://api.example.com/v1";
    }
    $("astWorkspaceRow").hidden = !qwen;
    if ($("astCloudOAuthTip")) $("astCloudOAuthTip").hidden = provider !== "openai";
    const keySaved = hasSavedKeyForProvider(current, provider, wsVal, customBase);
    $("astCloudKey").placeholder = keySaved ? "Ключ сохранён (пусто — оставить)" : "не задан";
    $("astCloudClear").disabled = !keySaved;
    renderCloudPresetControls(current, provider);
  }
  function fillCloudProvider(c, provider) {
    const same = provider === (c.cloudProvider || "deepseek");
    const cp = findCustomPreset(c, provider);
    $("astCloudModel").value = (same && c.cloudModel)
      || (cp && cp.model)
      || (provider === "deepseek" ? deepSeekDefaultModel : "");
    $("astDeepSeekVoice").checked = same && provider === "deepseek" && !!c.deepseekVoice;
    if ($("astCloudBaseUrl")) {
      const ws = same ? (c.cloudWorkspace || "") : ($("astCloudWorkspace")?.value || "");
      $("astCloudBaseUrl").value = (same && c.cloudBaseUrl)
        || (cp && cp.baseUrl)
        || defaultCloudBaseUrl(provider, ws, c);
    }
    if ($("astCloudModelsBox")) $("astCloudModelsBox").hidden = true;
  }
  function selectCloudProviderUI(provider) {
    if (!provider || !$("astCloudProvider")) return;
    const c = state?.config?.assistant || {};
    const cp = findCustomPreset(c, provider);
    ensureCloudSelectOption(provider, cp?.label || CLOUD_PRESETS_META[provider]?.label || provider);
    cloudEditing = true;
    $("astCloudProvider").value = provider;
    if ($("astCloudKey")) $("astCloudKey").value = "";
    fillCloudProvider(c, provider);
    showCloudProvider();
  }
  function syncCloud(c) {
    if (cloudEditing) return;
    const prov = c.cloudProvider || "deepseek";
    const cp = findCustomPreset(c, prov);
    ensureCloudSelectOption(prov, cp?.label || CLOUD_PRESETS_META[prov]?.label || prov);
    $("astCloudProvider").value = prov;
    $("astCloudWorkspace").value = c.cloudWorkspace || "";
    fillCloudProvider(c, $("astCloudProvider").value);
    showCloudProvider();
  }
  async function fetchCloudModelsList() {
    const btn = $("btnAstCloudModels");
    const box = $("astCloudModelsBox");
    const dl = $("astCloudModelDatalist");
    const hint = $("astCloudModelsHint");
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider")?.value || "deepseek";
    const workspace = provider === "qwen" ? ($("astCloudWorkspace")?.value || "").trim() : "";
    const defBase = defaultCloudBaseUrl(provider, workspace, current);
    const rawBase = ($("astCloudBaseUrl")?.value || "").trim();
    const baseUrl = (rawBase && rawBase !== defBase) ? rawBase : (cpBaseOverride(current, provider) || "");
    const apiKey = ($("astCloudKey")?.value || "").trim();
    if (btn) { btn.disabled = true; btn.textContent = "Загрузка…"; }
    try {
      const r = await api("/api/assistant/cloud_models", "POST", { provider, workspace, baseUrl, apiKey });
      const models = Array.isArray(r?.models) ? r.models : [];
      if (!models.length) {
        showToast("Сервер не вернул список моделей — введите ID вручную", true);
        return;
      }
      if (dl && typeof document !== "undefined") {
        dl.replaceChildren(...models.map((m) => {
          const o = document.createElement("option");
          o.value = m;
          return o;
        }));
      }
      if (box && typeof document !== "undefined") {
        const curModel = ($("astCloudModel")?.value || "").trim();
        box.replaceChildren(...models.map((m) => {
          const b = document.createElement("button");
          b.type = "button";
          b.className = "cloud-model-item" + (m === curModel ? " active" : "");
          b.textContent = m;
          b.onclick = () => {
            cloudEditing = true;
            if ($("astCloudModel")) $("astCloudModel").value = m;
            box.querySelectorAll(".cloud-model-item").forEach((el) => el.classList.toggle("active", el === b));
          };
          return b;
        }));
        box.hidden = false;
      }
      if ($("astCloudModel") && !$("astCloudModel").value.trim()) {
        $("astCloudModel").value = models[0];
      }
      if (hint) hint.textContent = `Найдено моделей: ${models.length}. Нажмите на нужную модель выше или введите свою.`;
      showToast(`Загружено моделей: ${models.length}`);
    } catch (e) {
      showToast(e.message || "Не удалось получить список моделей", true);
    } finally {
      if (btn) { btn.disabled = false; btn.textContent = "Список"; }
    }
  }
  function cpBaseOverride(c, provider) {
    const cp = findCustomPreset(c, provider);
    return cp?.baseUrl || "";
  }
  async function addCustomCloudPreset() {
    if (typeof prompt !== "function") return;
    const current = state?.config?.assistant || {};
    const list = customPresetsList(current).slice();
    if (list.length >= 12) return showToast("Максимум 12 пользовательских пресетов", true);
    const labelRaw = prompt("Название вашего провайдера (например: Groq, Proxy, vLLM):", "");
    if (!labelRaw || !labelRaw.trim()) return;
    const label = labelRaw.trim().slice(0, 32);
    const id = "custom_" + Date.now().toString(36).slice(-7);
    const baseUrl = ($("astCloudBaseUrl")?.value || "").trim() || "https://api.openai.com/v1";
    const model = ($("astCloudModel")?.value || "").trim();
    list.push({ id, label, baseUrl, model });
    try {
      const next = await api("/api/config", "POST", { assistant: { cloudCustomPresets: list } });
      cloudEditing = false;
      applyTelemetry(next, false);
      selectCloudProviderUI(id);
      showToast(`Добавлен пресет «${label}»`);
    } catch (e) {
      showToast(e.message || "Не удалось сохранить пресет", true);
    }
  }
  async function deleteCustomCloudPreset(id, label) {
    if (typeof confirm === "function" && !confirm(`Удалить пресет «${label}»?`)) return;
    const current = state?.config?.assistant || {};
    const list = customPresetsList(current).filter((p) => p && p.id !== id);
    const patch = { cloudCustomPresets: list };
    if (current.cloudProvider === id) {
      patch.cloudProvider = "openai";
      patch.cloudBaseUrl = "";
    }
    try {
      const next = await api("/api/config", "POST", { assistant: patch });
      cloudEditing = false;
      applyTelemetry(next, false);
      showToast(`Пресет «${label}» удалён`);
    } catch (e) {
      showToast(e.message || "Ошибка удаления пресета", true);
    }
  }
  async function saveCloud(clear) {
    if (configPushInFlight || saveTimer || dirtySections.size) return showToast("Дождитесь сохранения настроек",true);
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider").value || "deepseek";
    const model = $("astCloudModel").value.trim() || (provider === "deepseek" ? deepSeekDefaultModel : "");
    const workspace = provider === "qwen" ? $("astCloudWorkspace").value.trim() : "";
    const defBase = defaultCloudBaseUrl(provider, workspace, current);
    const rawBase = ($("astCloudBaseUrl")?.value || "").trim();
    const cp = findCustomPreset(current, provider);
    const customBase = cp
      ? (rawBase || cp.baseUrl || "")
      : ((rawBase && rawBase !== defBase) ? rawBase : (provider === "ollama" || provider === "lmstudio" ? (rawBase || defBase) : ""));
    const effBase = customBase || defBase;
    const key = $("astCloudKey").value.trim();
    const needKey = !isKeylessCloudProvider(provider, effBase);
    const patch = {};
    if (clear) {
      if (typeof confirm === "function" && !confirm("Удалить сохранённый ключ выбранного провайдера?")) return;
      patch.cloudProvider = provider;
      patch.clearCloudKey = true;
    } else {
      if (!model) return showToast("Введите ID модели (или нажмите «Список»)",true);
      if (provider === "qwen" && !customBase &&
          !/^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.(?:ap-southeast-1|cn-beijing|cn-hongkong|us-east-1|ap-northeast-1)$/.test(workspace))
        return showToast("Проверьте ID пространства и регион Qwen (или укажите полный Адрес API)",true);
      if (!effBase) return showToast("Укажите Адрес API (http:// или https://)",true);
      if (customBase && !/^https?:\/\/[^\s/$.?#].[^\s]*$/i.test(customBase))
        return showToast("Проверьте Адрес API (должен начинаться с https:// или http://)",true);
      const alreadyHasKey = hasSavedKeyForProvider(current, provider, workspace, customBase);
      if (needKey && !key && !alreadyHasKey)
        return showToast("Введите ключ выбранного провайдера",true);
      if (key && !/^[!-~]+$/.test(key.replace(/^Bearer\s+/i, "")))
        return showToast("Проверьте ключ API",true);
      Object.assign(patch, {
        mode: "gemini",
        routing: "cloud",
        cloudProvider: provider,
        cloudWorkspace: workspace,
        cloudBaseUrl: customBase,
        cloudModel: model,
        deepseekVoice: provider === "deepseek" && !customBase && $("astDeepSeekVoice").checked
      });
      if (cp && (cp.baseUrl !== customBase || cp.model !== model)) {
        patch.cloudCustomPresets = customPresetsList(current).map((item) =>
          item && item.id === cp.id ? { ...item, baseUrl: customBase, model } : item
        );
      }
      if (key) patch.cloudApiKey = key;
    }
    $("astCloudSave").disabled = $("astCloudClear").disabled = true;
    try {
      const next = await api("/api/config","POST",{assistant:patch});
      const saved = next.config.assistant;
      if (clear && saved.cloudKeySet) throw Error("Не удалось удалить ключ");
      if (!clear && needKey && !saved.cloudKeySet) throw Error("Проверьте реквизиты модели и ключ API");
      if (!clear && (saved.mode !== patch.mode || saved.routing !== patch.routing || saved.cloudProvider !== provider ||
          !!saved.deepseekVoice !== patch.deepseekVoice)) throw Error("Станция не подтвердила выбор модели или распознавания речи.");
      $("astCloudKey").value = "";
      cloudEditing = false;
      applyTelemetry(next,false);
      showToast(clear ? "Ключ удалён" : deepSeekStatus(saved)?.text || "Настройки модели сохранены");
    } catch (e) { showToast(e.message,true); }
    finally { $("astCloudSave").disabled = false; showCloudProvider(); }
  }
  function syncProfiles(cfg) {
    const pick = $("listenerPick");
    const current = cfg.listener || "Общий";
    const names = cfg.listeners || [current];
    const signature = JSON.stringify([current,names]);
    if (pick.dataset.signature !== signature) {
      if (pick.value !== current || !pick.dataset.signature) {
        $("newMemoryNote").value = "";
        $("aliceTextPrompt").value = "";
        if (cfg.mode !== "openai" && cfg.routing !== "chatgpt_oauth") $("astVoice").value = cfg.voiceName || "Aoede";
      }
      pick.dataset.signature = signature;
      pick.replaceChildren(...names.map(name => new Option(name,name)));
      pick.value = current;
      $("listenerAdd").disabled = names.length >= 6;
      $("listenerDelete").replaceChildren();
      for (const name of names.filter(n => n !== current && n !== "Общий")) {
        const button = document.createElement("button");
        button.className = "btn btn-sm";
        button.type = "button";
        button.textContent = "Удалить профиль «" + name + "»";
        button.onclick = () => {
          if (confirm("Удалить профиль «" + name + "» и его заметки?")) changeListener("delete",name);
        };
        $("listenerDelete").appendChild(button);
      }
    }
    const notes = cfg.memoryNotes || [];
    if (JSON.stringify(notes) !== JSON.stringify(currentMemoryNotes)) {
      currentMemoryNotes = notes.slice();
      renderMemoryNotes();
    }
  }
  async function changeListener(action,name) {
    const current = state?.config?.assistant?.listener || "Общий";
    $("listenerPick").value = current;
    if (!name || switchingListener) return;
    if (dirtySections.size || saveTimer || configPushInFlight) return showToast("Дождитесь сохранения настроек",true);
    switchingListener = true;
    $("assistantRoute").inert = true;
    try {
      const next = await api("/api/assistant/listener","POST",{action,name,current});
      applyTelemetry(next,true);
    } catch (e) { showToast(e.message,true); }
    finally { switchingListener = false; $("assistantRoute").inert = false; }
  }
  let eqPushTimer = null;

  const INPUT_ACTION_OPTIONS = [
    ["assistant", "Запустить / остановить Алису"],
    ["wyoming", "Home Assistant (Wyoming)"],
    ["play_pause", "Пауза / Воспроизведение"],
    ["next", "Следующий трек"],
    ["prev", "Предыдущий трек"],
    ["mic_mute", "Микрофон вкл / выкл"],
    ["stop_alarm", "Стоп таймера / будильника"],
    ["led_cycle", "Сменить режим подсветки"],
    ["bt_toggle", "Bluetooth колонка вкл / выкл"],
    ["vol_up", "Громче"],
    ["vol_down", "Тише"],
    ["launcher", "Домой (ТВ-экран)"],
    ["setup_wizard", "Мастер установки"],
    ["none", "Ничего"]
  ];
  document.querySelectorAll(".js-input-act").forEach((sel) => {
    const allowPtt = sel.dataset.allowPtt === "1";
    const list = INPUT_ACTION_OPTIONS.slice();
    if (allowPtt) list.splice(list.length - 1, 0, ["push_to_talk", "Рация — говорить, пока держат"]);
    sel.innerHTML = "";
    list.forEach(([val, lbl]) => {
      const opt = document.createElement("option");
      opt.value = val;
      opt.textContent = lbl;
      sel.appendChild(opt);
    });
  });

  function createSpriteImg(name, cls = "sp-ico") {
    const img = document.createElement("img");
    img.className = cls;
    img.alt = "";
    img.setAttribute("aria-hidden", "true");
    img.src = (typeof name === "string" && name.startsWith("/")) ? name : `/sprites/${name}.svg`;
    return img;
  }
  function setSpriteText(el, spriteName, text, cls = "sp-ico") {
    if (!el) return;
    const nodes = [];
    if (spriteName) {
      nodes.push(createSpriteImg(spriteName, cls));
      if (text) nodes.push(document.createTextNode(" " + text));
    } else if (text) {
      nodes.push(document.createTextNode(text));
    }
    el.replaceChildren(...nodes);
  }
  window.osCreateSpriteImg = createSpriteImg;
  window.osSetSpriteText = setSpriteText;

  window.showToast = showToast;
  function showToast(msg, isErr = false, spriteName = "") {
    const t = $("toast");
    if (!t) return;
    if (spriteName) setSpriteText(t, spriteName, msg);
    else t.textContent = msg;
    t.className = "toast show" + (isErr ? " err" : "");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { t.classList.remove("show"); }, 2600);
  }

  // Build 24 SVG LED circles in a ring
  const svg = $("ringSvg");
  const dots = [];
  if (svg) {
    for (let i = 0; i < 24; i++) {
      const ang = ((i / 24) * Math.PI * 2) - Math.PI / 2;
      const cx = 110 + 88 * Math.cos(ang);
      const cy = 110 + 88 * Math.sin(ang);
      const c = document.createElementNS("http://www.w3.org/2000/svg", "circle");
      c.setAttribute("cx", cx.toFixed(1));
      c.setAttribute("cy", cy.toFixed(1));
      c.setAttribute("r", "7");
      c.setAttribute("fill", "#161b22");
      svg.appendChild(c);
      dots.push(c);
    }
  }

  function switchTab(tabName) {
    if (isMidi && tabName === "remote") tabName = "overview";
    if (!$("tab-" + tabName)) tabName = "music";
    document.querySelectorAll(".tab").forEach((b) => {
      b.classList.toggle("active", b.dataset.tab === tabName);
      if (b.dataset.tab === tabName) b.setAttribute("aria-current", "page");
      else b.removeAttribute("aria-current");
    });
    document.querySelectorAll(".panel").forEach((p) => {
      p.classList.toggle("active", p.id === "tab-" + tabName);
    });
    const src = document.querySelector('.tab[data-tab="' + tabName + '"]');
    if ($("pageTitle") && src) {
      $("pageTitle").textContent = tabName === "alice"
        ? (state?.config?.assistant?.name?.trim() || "Алиса")
        : (src.dataset.title || "");
    }
    [...document.body.classList].filter((c) => c.startsWith("tab-")).forEach((c) => document.body.classList.remove(c));
    document.body.classList.add("tab-" + tabName);
    try { localStorage.setItem("os_tab", tabName); } catch {}
    if (location.hash === "#home" && tabName !== "home") {
      history.replaceState(null, "", location.pathname + location.search);
    } else if (tabName === "home" && !location.hash) {
      history.replaceState(null, "", "#home");
    }
    panel.tab(tabName);
    window.scrollTo(0,0);
    house.tab(tabName);
    if (tabName === "home") loadHome();
    if (tabName === "system") refreshHealth();
    if (tabName === "plugins" && window.osPlugins) window.osPlugins.refresh(false);
    if (tabName === "music") {
      if (!isMidi) refreshMediaReceivers();
      syncMusicProvider();
    }
    setSpotifyFrameVisibility();
  }

  document.querySelectorAll(".tab").forEach((btn) => {
    btn.addEventListener("click", () => switchTab(btn.dataset.tab));
  });

  async function api(path, method = "GET", body = null) {
    const opts = { method, headers: {} };
    if (body !== null) {
      opts.headers["Content-Type"] = "application/json";
      opts.body = JSON.stringify(body);
    }
    let res;
    try {
      res = await fetch(path, opts);
    } catch (e) {
      // fetch() only throws when no HTTP answer came back at all ("Failed to fetch"): the phone
      // is not on the station's network (VPN, mobile data) or the connection dropped.
      throw new Error("станция не ответила. Проверьте, что телефон в той же Wi‑Fi сети и VPN выключен, затем обновите страницу");
    }
    let data = null;
    try { data = await res.json(); } catch {}
    if (!res.ok) {
      // Never pass token or provider error text through to the UI.
      if (path.startsWith("/api/yandex-iot/")) return {
        ok:false, status:res.status, partial:data?.partial===true,
        tokenSet:data?.tokenSet, enabled:data?.enabled,
        nativeEnabled:data?.nativeEnabled, source:data?.source
      };
      if (path === "/api/ha/states" || path === "/api/ha/service") {
        if (data?.error === "unauthorized") throw new Error("Сервер отклонил токен. Проверьте адрес и введите новый токен.");
        if (data?.error === "network") throw new Error("Нет связи с Home Assistant. Проверьте адрес и дождитесь запуска сервера.");
      }
      throw new Error((data && (data.message || data.error)) || `HTTP ${res.status}`);
    }
    if (path === "/api/config" && method === "POST" && (!data?.config || data.ok === false))
      throw new Error("Станция не подтвердила сохранение настроек.");
    if (path.startsWith("/api/zigbee/") && (!data || data.ok === false ||
        (path.endsWith("/interview") ? data.ok !== true : typeof data.hardwarePresent !== "boolean"))) {
      throw new Error(data?.error || "Нет подтверждения от модуля.");
    }
    return data || {};
  }

  function saveJson(prefix, data, directUrl) {
    if (typeof window !== "undefined" && window.__OPENSTATION_MOBILE__ && directUrl) {
      const a = document.createElement("a");
      a.href = directUrl + (directUrl.includes("?") ? "&" : "?") + "download=1";
      a.download = (isMidi ? "OpenStation-Midi-" : "OpenStation-Max-") + prefix + "-" + new Date().toISOString().slice(0, 10) + ".json";
      document.body.appendChild(a);
      a.click();
      a.remove();
      return;
    }
    const url = URL.createObjectURL(new Blob([JSON.stringify(data, null, 2)], {type: "application/json"}));
    const a = document.createElement("a");
    a.href = url;
    a.download = "OpenStation-Max-" + prefix + "-" + new Date().toISOString().slice(0, 10) + ".json";
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
  }

  function renderHealth(report) {
    const names = {amplifiers: "Усилители", microphone: "Микрофон", zigbee: "Zigbee",
      bluetooth: "Bluetooth", light: "Датчик света", screen: "Матрица", ring: "Кольцо",
      launcher: "Служба ТВ", ota: "Обновление"};
    const labels = {ok: "В норме", conflict: "Профиль не совпадает с платой", no_card: "Нет аппаратной звуковой карты",
      ti_controls: "Нет части регуляторов TI", partial: "Не все усилители доступны", unknown: "Нет подтверждения", muted: "Выключен", idle: "Захват не нужен",
      no_frames: "Нет аудиокадров", off: "Отключено", waiting: "Нет ответа", starting: "Запуск",
      missing: "Не обнаружено", trial: "Ждём проверки загрузки", ota_error: "Ошибка последнего обновления"};
    const board = report.revision > 0 ? "Ревизия " + report.revision : (isMidi ? "OpenStation Midi" : "Станция Макс");
    $("healthBoard").textContent = [board, report.family === "unknown" ? "Усилитель не определён" :
      report.family === "conflict" ? "Проверьте ревизию" : report.family, "v" + report.firmware].join(" · ");
    const rows = $("healthRows");
    rows.textContent = "";
    let warnings = 0, healthy = 0;
    for (const [key, name] of Object.entries(names)) {
      const code = report.checks[key] || "unknown";
      const neutral = ["muted", "off", "idle", "starting", "trial"].includes(code);
      const line = document.createElement("div");
      line.className = "health-line";
      if (code === "ok") ++healthy;
      else if (neutral) line.classList.add("idle");
      else { ++warnings; line.classList.add("warn"); }
      for (const text of [name, labels[code] || labels.unknown]) {
        const part = document.createElement("span");
        part.textContent = text;
        line.appendChild(part);
      }
      rows.appendChild(line);
    }
    const ti = report.ti;
    if (ti) {
      const details = document.createElement("div");
      details.className = "hint";
      const names = ["НЧ аналог", "ВЧ аналог", "НЧ цифра", "ВЧ цифра", "НЧ DSP", "ВЧ DSP", "наушники"];
      const missing = names.filter((_, i) => !(ti.alsaMask & (1 << i)));
      const chips = ti.detected ? "Драйверы TAS5825M " + ti.bound + " из " + ti.detected : "TAS5825M не обнаружены на I²C";
      details.textContent = [chips, ti.card ? "ALSA доступна" : "Нет звуковой карты AML",
        ti.profile ? "Выбран профиль TI" : "Профиль TI не подтверждён",
        ti.card && missing.length ? "Нет доступа к регуляторам — " + missing.join(", ") : "",
        !ti.card ? "Проверьте ревизию платы и совместимость образа с ранним Максом." : ""].filter(Boolean).join(" · ");
      rows.appendChild(details);
    }
    const summary = $("healthSummary");
    summary.classList.toggle("warn", warnings > 0);
    summary.textContent = warnings ? "Требуют внимания · " + warnings : "Без замечаний · в норме " + healthy;
    if (warnings) $("healthDetails").open = true;
    const r = report.retries;
    $("healthRetries").textContent = "Восстановления за сеанс · микрофон " + r.microphone +
      " · служба ТВ " + r.launcher + " · матрица " + r.screen;
  }

  async function refreshHealth(download = false) {
    if (!$("healthCard")) return;
    $("healthRefresh").disabled = $("healthDownload").disabled = true;
    try {
      const report = await api("/api/system/health");
      if (report.format !== "openstation-max-health-v1") throw new Error("Нет данных диагностики");
      renderHealth(report);
      if (download) saveJson("report", report, "/api/system/health");
    } catch (e) {
      $("healthSummary").textContent = "Проверка не удалась. Повторите позже.";
      $("healthSummary").classList.add("warn");
      $("healthBoard").textContent = e.message;
      $("healthRows").textContent = $("healthRetries").textContent = "";
    } finally {
      $("healthRefresh").disabled = $("healthDownload").disabled = false;
    }
  }

  let undoSettings = null;
  async function settingsAction(action, file) {
    const buttons = ["settingsDownload", "settingsChoose", "settingsUndoBtn"].map($);
    if (configPushInFlight || saveTimer || dirtySections.size) {
      showToast("Дождитесь сохранения текущих изменений", true);
      return;
    }
    buttons.forEach(b => b.disabled = true);
    try {
      if (action === "download") {
        const current = await api("/api/settings/backup");
        if (current.format !== "openstation-max-settings-v1") throw new Error("Копия недоступна");
        saveJson("settings", current, "/api/settings/backup");
        return;
      }
      let data = undoSettings;
      if (action === "restore") {
        if (!file || file.size > 131072) throw new Error("Выберите копию настроек до 128 КБ");
        try { data = JSON.parse(await file.text()); } catch { throw new Error("Не удалось прочитать файл"); }
      }
      const expectedDevice = isMidi ? "cucumber" : "yandexstation_2";
      if (data?.format !== "openstation-max-settings-v1" || data.device !== expectedDevice || !data.settings) {
        throw new Error(isMidi ? "Нужна копия настроек OpenStation Midi" : "Нужна копия настроек Станции Макс");
      }
      if (!confirm(action === "restore"
          ? "Заменить настройки звука, экрана, подсветки, кнопок, голоса и будильники из файла?"
          : "Вернуть настройки, которые были до восстановления?")) return;
      const previous = action === "restore" ? await api("/api/settings/backup") : null;
      const result = await api("/api/settings/restore", "POST", data);
      undoSettings = previous;
      $("settingsUndo").hidden = !undoSettings;
      applyTelemetry(result, true);
      showToast(previous ? "Настройки восстановлены" : "Прежние настройки возвращены");
    } catch (e) { showToast(e.message, true); }
    finally { buttons.forEach(b => b.disabled = false); }
  }
  $("healthRefresh")?.addEventListener("click", () => refreshHealth());
  $("healthDownload")?.addEventListener("click", () => refreshHealth(true));
  $("settingsDownload")?.addEventListener("click", () => settingsAction("download"));
  $("settingsChoose")?.addEventListener("click", () => $("settingsFile").click());
  $("settingsFile")?.addEventListener("change", e => {
    const file = e.target.files[0];
    e.target.value = "";
    if (file) settingsAction("restore", file);
  });
  $("settingsUndoBtn")?.addEventListener("click", () => settingsAction("undo"));

  const PULSAR_NAME = /^[a-z0-9_-]{1,31}$/;
  const PULSAR_STATUS = {
    off: ["Выбор станции выключен", ""],
    waiting_ha: ["Ожидание подключения Home Assistant", "warn"],
    starting: ["Запуск локального распознавания…", ""],
    ready: ["Готово. Скажите «Алиса».", "ok"],
    voting: ["Станции сравнивают уровень голоса…", "live"],
    network_error: ["Ошибка сети. Проверьте доступность UDP 6054.", "err"],
    kws_error: ["Не удалось запустить локальное распознавание «Алисы».", "err"],
    wake_disabled: ["В настройках ассистента включите отклик на имя и выберите слово «Алиса».", "warn"],
    inactive: ["Выберите режим Home Assistant (Wyoming) и включите голосовой сателлит.", "warn"],
    muted: ["Микрофон выключен", "warn"]
  };

  function pulsarOffsetDb(value) {
    const n = Number(value);
    return Number.isFinite(n) ? Math.min(24, Math.max(-24, Math.trunc(n))) : 0;
  }

  function syncPulsarMode() {
    const nearest = !!$("wyoPulsarNearest")?.checked;
    if ($("wyoPulsarOptions")) $("wyoPulsarOptions").hidden = !nearest;
    if ($("wyoAlways")) {
      if (nearest) $("wyoAlways").checked = false;
      $("wyoAlways").disabled = nearest;
    }
    if ($("wyoUseLocalKws")) {
      if (nearest) $("wyoUseLocalKws").checked = false;
      $("wyoUseLocalKws").disabled = nearest;
    }
    if ($("wyoVad")) {
      if (nearest) $("wyoVad").value = "0";
      $("wyoVad").disabled = nearest;
    }
  }

  function loadWyomingControls(cfg) {
    if ($("wyoEn")) $("wyoEn").checked = !!cfg.enabled;
    if ($("wyoName")) $("wyoName").value = cfg.deviceName || "Station Max";
    if ($("wyoVad")) $("wyoVad").value = cfg.vadThreshold ?? 450;
    if ($("wyoAlways")) $("wyoAlways").checked = !!cfg.alwaysStream;
    if ($("wyoUseLocalKws")) $("wyoUseLocalKws").checked = !!cfg.useLocalKws;
    if ($("wyoPulsarNearest")) $("wyoPulsarNearest").checked = cfg.pulsarNearest === true;
    const name = $("wyoPulsarName");
    if (name) {
      name.value = PULSAR_NAME.test(cfg.pulsarName || "") ? cfg.pulsarName : "station-max";
      name.defaultValue = name.value;
    }
    if ($("wyoPulsarOffsetDb")) $("wyoPulsarOffsetDb").value = pulsarOffsetDb(cfg.pulsarOffsetDb);
    syncPulsarMode();
  }

  function readWyomingControls() {
    const nearest = !!$("wyoPulsarNearest")?.checked;
    const vad = parseInt($("wyoVad")?.value ?? "450", 10);
    const name = $("wyoPulsarName");
    const value = name?.value.trim() || "";
    return {
      enabled: $("wyoEn").checked,
      deviceName: $("wyoName")?.value.trim() || "Station Max",
      vadThreshold: nearest ? 0 : Number.isFinite(vad) ? Math.max(0, Math.min(32767, vad)) : 450,
      alwaysStream: !nearest && !!$("wyoAlways")?.checked,
      useLocalKws: !nearest && !!$("wyoUseLocalKws")?.checked,
      pulsarNearest: nearest,
      pulsarName: PULSAR_NAME.test(value) ? value : name?.defaultValue || "station-max",
      pulsarOffsetDb: pulsarOffsetDb($("wyoPulsarOffsetDb")?.value)
    };
  }

  function showPulsarStatus(report) {
    const status = $("wyoPulsarStatus");
    const stats = $("wyoPulsarStats");
    if (!status || !stats) return;
    const [label, tone] = Object.prototype.hasOwnProperty.call(PULSAR_STATUS, report?.state)
      ? PULSAR_STATUS[report.state] : ["Ожидание состояния Pulsar…", ""];
    if ($("wyoPulsarWakeRow")) $("wyoPulsarWakeRow").hidden = report?.state !== "wake_disabled";
    if (status.textContent !== label) status.textContent = label;
    status.className = "status-banner " + tone;
    const { wins, losses, lastWinner, lastLevelDb, lastWinnerDb } = report || {};
    const decided = report?.state !== "off" && typeof lastWinner === "string" && lastWinner.trim()
      && Number.isSafeInteger(wins) && wins >= 0 && Number.isSafeInteger(losses) && losses >= 0
      && wins + losses > 0;
    const parts = [];
    if (decided) {
      parts.push("Последний выбор — " + lastWinner);
      if (Number.isFinite(lastLevelDb) && Number.isFinite(lastWinnerDb)) {
        parts.push(`Макс ${lastLevelDb} дБ, выбранная станция ${lastWinnerDb} дБ`);
      }
      parts.push(`Всего выборов Макс ${wins}, других станций ${losses}`);
    }
    stats.hidden = !decided;
    stats.textContent = parts.join(" · ");
  }

  // The built-in assistant may not enumerate wake models in Wyoming mode.
  // Only enable local detection on an explicit request, without changing persona or provider.
  $("wyoPulsarWake")?.addEventListener("click", async () => {
    if (saveTimer || configPushInFlight || dirtySections.size) {
      showToast("Дождитесь сохранения настроек", true);
      return;
    }
    const button = $("wyoPulsarWake");
    button.disabled = true;
    try {
      const next = await pushPartialConfig({ assistant: { wakeWordEnabled: true, wakePhrase: "alisa" } });
      if (!next || dirtySections.has("assistant")) return;
      const cfg = next.config?.assistant;
      if (cfg?.wakeWordEnabled && cfg.wakePhrase === "alisa") {
        if ($("astWakeEn")) $("astWakeEn").checked = true;
        syncWakePhraseUI("alisa");
      } else {
        showToast("Станция не подтвердила отклик на «Алиса».", true);
      }
    } finally {
      button.disabled = false;
    }
  });

  ["wyoEn", "wyoName", "wyoVad", "wyoAlways", "wyoUseLocalKws", "wyoPulsarNearest", "wyoPulsarName", "wyoPulsarOffsetDb"].forEach(id => {
    const field = $(id);
    field?.addEventListener("change", () => {
      if (id === "wyoPulsarName") {
        const name = field.value.trim();
        if (!PULSAR_NAME.test(name)) {
          field.value = field.defaultValue;
          showToast("Имя Pulsar не сохранено. Используйте 1–31 символ из a–z, 0–9, «-» и «_».", true);
          return;
        }
        field.defaultValue = field.value = name;
      }
      if (id === "wyoPulsarOffsetDb") field.value = pulsarOffsetDb(field.value);
      syncPulsarMode();
      scheduleConfigPush("wyoming");
    });
  });

  function scheduleConfigPush(section = null) {
    if (section) dirtySections.add(section);
    clearTimeout(saveTimer);
    saveTimer = setTimeout(() => pushConfig(false), 120);
  }

  let configPushPending = false;
  let configPushPendingNotify = false;

  async function pushConfig(notify = false) {
    if (saveTimer) {
      clearTimeout(saveTimer);
      saveTimer = null;
    }
    if (!notify && dirtySections.size === 0) return;
    if (configPushInFlight > 0) {
      configPushPending = true;
      configPushPendingNotify = configPushPendingNotify || notify;
      return;
    }
    const onlyDirty = !notify && dirtySections.size > 0;
    const activeDirty = onlyDirty ? new Set(dirtySections) : null;
    const want = (sec) => !onlyDirty || activeDirty.has(sec);
    const sentSections = Array.from(activeDirty || []);
    dirtySections.clear();
    const payload = {};
    let sentAssistantKey = "";
    let sentAssistantProvider = "";
    if (want("device") && $("devHost")) payload.deviceHostname = $("devHost").value.trim() || "station-max";

    if (want("ledRing") && $("ringColor")) {
      const pctToRaw = (val, defPct) => {
        const n = parseInt(val, 10);
        const pct = Number.isFinite(n) ? Math.max(0, Math.min(100, n)) : defPct;
        return Math.max(0, Math.min(255, Math.round((pct * 255) / 100)));
      };
      const lr = {
        mode: document.querySelector("#ringModes .seg.active")?.dataset.mode || "rainbow",
        color: $("ringColor").value,
        secondaryColor: $("ringSecColor")?.value || "#7c3aed",
        brightness: pctToRaw($("ringBrightness")?.value ?? "63", 63),
        autoBrightness: $("ringAutoBrightness") ? $("ringAutoBrightness").checked : true,
        sleepOff: $("ringSleepOff") ? $("ringSleepOff").checked : false
      };
      if ($("ringMinAuto")) lr.minAutoBrightness = pctToRaw($("ringMinAuto").value, 7);
      if ($("ringMaxAuto")) lr.maxAutoBrightness = pctToRaw($("ringMaxAuto").value, 100);
      if ($("ringSpeed")) lr.speed = parseInt($("ringSpeed").value, 10);
      payload.ledRing = lr;
    }

    if (want("ledScreen") && $("scrMode")) {
      const ls = {
        mode: $("scrMode").value,
        faceStyle: $("scrFace").value,
        faceBackground: $("scrBackground").checked,
        faceGlitches: $("scrGlitches").checked,
        faceEmotions: $("scrEmotions").checked,
        faceEffects: $("scrEffects").checked,
        text: $("scrText")?.value || "",
        color: "#ffffff",
        brightness: parseInt($("scrBri")?.value ?? "100", 10),
        clockStyle: $("clockStyle")?.value || "classic",
        visualizerStyle: $("visualizerStyle")?.value || "pulse_bars",
        autoMusicVisualizer: $("autoMusicVisualizer") ? $("autoMusicVisualizer").checked : true,
        sleepShowClock: $("scrSleepClock") ? $("scrSleepClock").checked : true,
        timerCountdown: $("scrTimerCountdown") ? $("scrTimerCountdown").checked : true,
        disableReplyMarquee: $("scrDisableReplyMarquee") ? $("scrDisableReplyMarquee").checked : false
      };
      if ($("scrAutoBri")) ls.autoBrightness = $("scrAutoBri").checked;
      if ($("scrAutoBriSens")) ls.autoBrightnessSensitivity = Math.max(25, Math.min(300, parseInt($("scrAutoBriSens").value, 10) || 100));
      if ($("scrSpeed")) ls.scrollSpeed = parseInt($("scrSpeed").value, 10);
      payload.ledScreen = ls;
    }

    if (want("audio") && $("eqPreset")) {
      payload.audio = {
        outputRoute: document.querySelector("#audioRoutes .seg.active")?.dataset.route || "speakers",
        eqPreset: $("eqPreset").value,
        bassBoost: parseInt($("bassBoost")?.value || "20", 10),
        eqBands: currentEqBands,
        micSensitivity: parseInt($("micSensitivity")?.value || "85", 10),
        captureMode: $("captureMode")?.value || state?.config?.audio?.captureMode || "aaudio",
        nativeVqeEnabled: ($("captureMode")?.value || state?.config?.audio?.captureMode) === "stock_vqe",
        aecEnable: $("aecEnable") ? $("aecEnable").checked : true,
        nsEnable: $("nsEnable") ? $("nsEnable").checked : true,
        pdmGain: (() => { const v = parseInt($("pdmGain")?.value ?? "3", 10); return Number.isFinite(v) ? Math.max(0, Math.min(6, v)) : 3; })(),
        pdmFilter: (() => { const v = parseInt($("pdmFilter")?.value ?? "1", 10); return Number.isFinite(v) ? Math.max(0, Math.min(4, v)) : 1; })(),
        startupVolume: Math.max(0, Math.min(100, parseInt($("startupVolume")?.value ?? "2", 10) || 0)),
        startupMaxVolume: Math.max(1, Math.min(100, parseInt($("startupMaxVolume")?.value ?? "30", 10) || 30)),
        alarmVolume: Math.max(0, Math.min(100, parseInt($("alarmVolume")?.value ?? "0", 10) || 0)),
        timerVolume: Math.max(0, Math.min(100, parseInt($("timerVolume")?.value ?? "0", 10) || 0)),
        assistantVolume: Math.max(0, Math.min(100, parseInt($("assistantVolume")?.value ?? "0", 10) || 0))
      };
    }

    if (want("location") && $("locCity")) {
      payload.location = {
        city: $("locCity").value.trim()
      };
    }

    if (want("night") && $("nightEnabled")) {
      const parseHHMM = (val, fallback) => {
        const m = /^(\d{1,2}):(\d{2})$/.exec((val || "").trim());
        if (!m) return fallback;
        const hh = Math.max(0, Math.min(23, parseInt(m[1], 10)));
        const mm = Math.max(0, Math.min(59, parseInt(m[2], 10)));
        return hh * 60 + mm;
      };
      const start = parseHHMM($("nightStart")?.value, 23 * 60);
      const end = parseHHMM($("nightEnd")?.value, 6 * 60);
      const lightVal = parseInt($("nightLight")?.value ?? "0", 10);
      const volVal = parseInt($("nightVolume")?.value ?? "25", 10);
      payload.night = {
        enabled: $("nightEnabled").checked,
        start,
        end: (end === start) ? ((start + 60) % 1440) : end,
        light: Number.isFinite(lightVal) ? Math.max(0, Math.min(100, lightVal)) : 0,
        volume: Number.isFinite(volVal) ? Math.max(1, Math.min(100, volVal)) : 25
      };
    }

    if (want("input") && ($("actShort") || $("rotaryInvert"))) {
      const inp = {};
      if (isMidi && $("rotaryInvert")) inp.rotaryInvert = $("rotaryInvert").checked;
      if (isMidi && $("rotaryStep")) inp.rotaryStep = parseInt($("rotaryStep").value, 10) || 1;
      ["actShort", "actLong", "remoteShort", "remoteLong", "remoteDouble",
       "remoteLeftLong", "remoteRightLong", "remoteBackLong", "remotePlayDouble"].forEach((id) => {
        if ($(id)) {
          const cfgKey = id === "actShort" ? "actionShort" : (id === "actLong" ? "actionLong" : id);
          inp[cfgKey] = $(id).value;
        }
      });
      payload.input = inp;
    }

    if (want("assistant") && $("astEnabled")) {
      // Backend-dependent keys: the voice/model/key/proxy fields belong to the
      // active provider only (voiceName for Gemini, openaiVoice for OpenAI, ...).
      const mode = $("astMode")?.value || "gemini";
      const pid = providerOf({ mode });
      const isOpenAi = pid === "openai";
      const prov = providerEntry(pid);
      const ast = {
        enabled: $("astEnabled").checked,
        name: ($("astName")?.value.trim()) || "Алиса",
        wakePhrase: getWakePhrase(),
        systemPrompt: $("astPrompt")?.value || "",
        kwsIdleGuard: $("astWakeGuard") ? $("astWakeGuard").checked : true,
        gigaEzhEnabled: $("astGigaEzhEn") ? $("astGigaEzhEn").checked : false,
        gigaEzhThreshold: parseFloat($("astGigaEzhThr")?.value ?? "0.518") || 0.518,
        gigaAmAsrEnabled: $("astGigaAmAsrEn") ? $("astGigaAmAsrEn").checked : true,
        wakeWordEnabled: $("astWakeEn") ? $("astWakeEn").checked : true,
        quickMusicCommands: $("astQuickMusic")?.checked ?? true,
        quickLightCommands: $("astQuickLight")?.checked ?? false,
        fastRealtimeFollowup: $("astFastRealtimeFollowup")?.checked ?? true,
        voiceVolumeStep: Math.max(1, Math.min(30, parseInt($("astVoiceVolStep")?.value ?? "10", 10) || 10)),
        chimeEnabled: $("astChime") ? $("astChime").checked : true
      };
      if ($("astMode")) ast.mode = mode;
      ast.routing = $("astRouting").value;
      ast.pcAddress = $("astPcAddress").value.trim();
      ast.pcModel = $("astPcModel").value.trim();
      const savedAst = state?.config?.assistant || {};
      const validVoiceFor = (v, vpid) => !!v && voicesForProvider(vpid).some((x) => x.id === v);
      const pickedMainVoice = $("astVoice")?.value || "";
      const pickedOauthVoice = $("astOauthVoice")?.value || "";
      if ($("astOauthRealtimeModel")) ast.openaiOauthRealtimeModel = $("astOauthRealtimeModel").value;
      if ($("astOauthVoice") && ast.routing !== "chatgpt_oauth") {
        ast.openaiOauthVoice = validVoiceFor(pickedOauthVoice, "openai")
          ? pickedOauthVoice
          : (savedAst.openaiOauthVoice || "marin");
      }
      if ($("astOauthModel")) ast.openaiOauthModel = $("astOauthModel").value;
      if ($("astOauthProxy")) ast.openaiOauthProxy = $("astOauthProxy").value.trim() || "smart-auto";
      ast.listener = $("listenerPick").value || "Общий";
      const newKey = $("astApiKey")?.value.trim() || "";
      if (newKey) { sentAssistantKey = newKey; sentAssistantProvider = pid; }
      if (isOpenAi) {
        if (newKey) ast.openaiApiKey = newKey;
        ast.openaiModel = ($("astModel")?.value.trim()) || $("astOpenAiModel")?.value || prov.defaultModel || "gpt-realtime-2.1-mini";
        ast.openaiVoice = validVoiceFor(pickedMainVoice, "openai")
          ? pickedMainVoice
          : (savedAst.openaiVoice || prov.defaultVoice || "marin");
        if ($("astOpenAiProxyHost") && prov.routeSupported === true) ast.openaiProxyHost = $("astOpenAiProxyHost").value.trim();
        if ($("astOpenAiTranscription")) ast.openaiTranscription = $("astOpenAiTranscription").checked;
      } else {
        if (ast.routing === "chatgpt_oauth") {
          const oaCandidate = (document.activeElement === $("astVoice") && validVoiceFor(pickedMainVoice, "openai"))
            ? pickedMainVoice
            : (validVoiceFor(pickedOauthVoice, "openai") ? pickedOauthVoice
              : (validVoiceFor(pickedMainVoice, "openai") ? pickedMainVoice : ""));
          ast.openaiOauthVoice = oaCandidate || savedAst.openaiOauthVoice || "marin";
        } else {
          ast.voiceName = validVoiceFor(pickedMainVoice, "gemini")
            ? pickedMainVoice
            : (savedAst.voiceName || "Aoede");
        }
        if (newKey) ast.geminiApiKey = newKey;
        const rawFb = $("astGeminiFallbackKeys")?.value.trim() || "";
        if (rawFb) {
          ast.geminiFallbackKeys = rawFb.split(/[\r\n,;]+/).map((s) => s.trim()).filter(Boolean);
        }
        ast.geminiModel = ($("astModel")?.value.trim()) || state?.config?.assistant?.geminiModel || GEMINI_MODEL;
        if ($("astProxyHost")) ast.geminiProxyHost = $("astProxyHost").value.trim();
        if ($("astSearch")) ast.googleSearch = $("astSearch").checked;
      }
      if ($("astFollowUp")) ast.followUpSec = Number.isFinite(parseInt($("astFollowUp").value, 10)) ? parseInt($("astFollowUp").value, 10) : 4;
      if ($("astMaxSess")) ast.maxSessionSec = parseInt($("astMaxSess").value, 10) || 120;
      if ($("astEchoGuard")) ast.echoGuard = $("astEchoGuard").checked;
      if ($("astVoiceBargeIn")) ast.voiceBargeInMode = $("astVoiceBargeIn").value;
      if ($("astQuietWhisper")) ast.quietWhisperReply = $("astQuietWhisper").checked;
      if ($("astSpeakerRecognition")) ast.speakerRecognition = $("astSpeakerRecognition").checked;
      if ($("astAgentMode")) ast.agentMode = $("astAgentMode").checked;
      if ($("astAgentOrchestrator")) ast.agentOrchestrator = $("astAgentOrchestrator").checked;
      if ($("astAgentModel")) ast.agentModel = $("astAgentModel").value.trim() || "gemini-3.6-flash";
      ast.memoryNotes = currentMemoryNotes;
      payload.assistant = ast;
    }

    if (want("wyoming") && $("wyoEn")) payload.wyoming = readWyomingControls();

    if (want("mqtt") && $("mqttEn")) {
      payload.mqtt = {
        enabled: $("mqttEn").checked,
        zigbeeMirror: !!$("mqttZbMirror")?.checked,
        zigbeePairing: !!$("mqttZbPairing")?.checked,
        host: $("mqttHost")?.value.trim() || "",
        port: parseInt($("mqttPort")?.value ?? "1883", 10) || 1883,
        username: $("mqttUser")?.value || "",
        baseTopic: $("mqttTopic")?.value.trim() || "openstation/station_max"
      };
      const newMqttPassword = $("mqttPass")?.value || "";
      if (newMqttPassword) payload.mqtt.password = newMqttPassword;
    }

    if (want("ota") && ($("otaAutoCheck") || $("otaSyncBootanim"))) {
      const ota = {};
      if ($("otaAutoCheck")) ota.autoCheck = $("otaAutoCheck").checked;
      if ($("otaSyncBootanim")) ota.syncBootanimation = $("otaSyncBootanim").checked;
      if ($("otaRepo")) ota.repo = $("otaRepo").value.trim() || "Olegu621/OPENSTATION";
      if ($("otaBranch")) ota.branch = $("otaBranch").value.trim() || "main";
      payload.ota = ota;
    }

    if (want("network") && ($("wifiAdbEnabled") || $("sysAutoDns"))) {
      const nw = {};
      if ($("wifiAdbEnabled")) nw.wifiAdbEnabled = $("wifiAdbEnabled").checked;
      if ($("sysAutoDns")) nw.autoDns = $("sysAutoDns").checked;
      payload.network = nw;
    }

    if (!Object.keys(payload).length) return;

    try {
      configPushInFlight++;
      const next = await api("/api/config", "POST", payload);
      applyTelemetry(next, false);
      if (sentAssistantKey && $("astApiKey")?.value.trim() === sentAssistantKey &&
          providerOf({ mode: uiProviderMode() }) === sentAssistantProvider) {
        $("astApiKey").value = "";
        $("astApiKey").placeholder = KEY_SAVED_PLACEHOLDER;
      }
      if (payload.assistant?.geminiFallbackKeys && $("astGeminiFallbackKeys")) {
        $("astGeminiFallbackKeys").value = "";
      }
      if (notify) showToast("Настройки сохранены");
    } catch (e) {
      sentSections.forEach((s) => dirtySections.add(s));
      showToast("Ошибка сохранения: " + e.message, true);
    } finally {
      configPushInFlight--;
      if (configPushInFlight === 0 && typeof configPushPending !== "undefined" && configPushPending && typeof pushConfig === "function") {
        const nextNotify = typeof configPushPendingNotify !== "undefined" && configPushPendingNotify;
        configPushPending = false;
        if (typeof configPushPendingNotify !== "undefined") configPushPendingNotify = false;
        pushConfig(nextNotify);
      }
    }
  }

  const ALICE_STATE_RU = {
    idle: "Спит",
    connecting: "Подключение...",
    listening: "Слушает",
    thinking: "Думает...",
    speaking: "Говорит",
    error: "Ошибка"
  };

  function updateAliceLiveBox(liveU, liveM) {
    const box = $("aliceLiveBox");
    if (!box) return;
    if (liveU || liveM) {
      box.style.display = "block";
      if ($("aliceLiveUser")) $("aliceLiveUser").textContent = liveU ? ("Вы: " + liveU) : "";
      if ($("aliceLiveModel")) $("aliceLiveModel").textContent = liveM ? ("Алиса: " + liveM) : "";
    } else {
      box.style.display = "none";
      if ($("aliceLiveUser")) $("aliceLiveUser").textContent = "";
      if ($("aliceLiveModel")) $("aliceLiveModel").textContent = "";
    }
  }

  function renderAliceHistory(hist) {
    const box = $("aliceHistory");
    if (!box) return;
    const sig = JSON.stringify(hist || []);
    if (sig === lastHistSig) return;
    lastHistSig = sig;
    box.innerHTML = "";
    if (!hist || !hist.length) {
      const h = document.createElement("div");
      h.className = "hint";
      h.textContent = "Здесь появятся ваши сообщения и ответы.";
      box.appendChild(h);
      return;
    }
    hist.forEach((item) => {
      const div = document.createElement("div");
      div.className = "dialog-item " + (item.role || "model");
      const meta = document.createElement("div");
      meta.className = "dialog-meta";
      const rSpan = document.createElement("span");
      rSpan.textContent = item.role === "user" ? "Вы" : (item.role === "tool" ? "Действие" : "Алиса");
      const tSpan = document.createElement("span");
      tSpan.textContent = item.ts || "";
      meta.appendChild(rSpan);
      meta.appendChild(tSpan);
      const body = document.createElement("div");
      body.textContent = item.text || "";
      div.appendChild(meta);
      div.appendChild(body);
      box.appendChild(div);
    });
    box.scrollTop = box.scrollHeight;
  }

  function appendAliceHistoryItem(role, text) {
    const box = $("aliceHistory");
    if (!box || !text) return;
    if (box.querySelector(".hint")) box.innerHTML = "";
    const ts = formatStationHMS(true);
    const div = document.createElement("div");
    div.className = "dialog-item " + (role || "model");
    const meta = document.createElement("div");
    meta.className = "dialog-meta";
    const rSpan = document.createElement("span");
    rSpan.textContent = role === "user" ? "Вы" : (role === "tool" ? "Действие" : "Алиса");
    const tSpan = document.createElement("span");
    tSpan.textContent = ts;
    meta.appendChild(rSpan);
    meta.appendChild(tSpan);
    const body = document.createElement("div");
    body.textContent = text;
    div.appendChild(meta);
    div.appendChild(body);
    box.appendChild(div);
    box.scrollTop = box.scrollHeight;
  }

  function applyMusicState(m) {
    m = m || {};
    const defaultProv = (typeof isMidi !== "undefined" && isMidi) ? "radio" : "yandex";
    const voicePref = typeof voiceMusicProvider !== "undefined" ? voiceMusicProvider : defaultProv;
    const servicesList = (typeof musicServices !== "undefined" && Array.isArray(musicServices)) ? musicServices : [];
    const pref = m.preferredProvider || voicePref || defaultProv;
    const prefLabel = (id) => {
      const svc = servicesList.find((s) => s.id === id);
      if (svc && svc.name) return svc.name;
      if (id === "spotify") return "Spotify";
      if (id === "soundcloud") return "SoundCloud";
      if (id === "radio") return "Интернет-радио";
      return (typeof isMidi !== "undefined" && isMidi) ? "Интернет-радио" : "Яндекс Музыка";
    };
    const prefTitle = (id) => {
      if (id === "spotify") return "Spotify";
      if (id === "soundcloud") return "SoundCloud";
      if (id === "radio") return "Интернет-радио";
      if (id === "yandex") return "Моя волна";
      return prefLabel(id);
    };
    const src = m.sourceType || "idle";
    const isRadio = src === "radio";
    const isSpotify = src === "spotify";
    const isSoundCloud = src === "soundcloud";
    const isExternal = src === "external";
    const hasActive = Boolean(m.playing || m.paused || m.buffering || m.title);
    const qb = $("btnQuickMusic");
    if (qb) {
      if (isRadio && (m.playing || m.buffering)) {
        const lbl = m.sourceLabel || m.title || "Радио";
        const shortT = lbl.length > 22 ? lbl.slice(0, 21) + "…" : lbl;
        setSpriteText(qb, "antenna", shortT);
        qb.classList.add("btn-accent");
      } else if (isRadio && m.paused) {
        const lbl = m.sourceLabel || "Радио";
        const shortT = lbl.length > 20 ? lbl.slice(0, 19) + "…" : lbl;
        setSpriteText(qb, "pause", shortT);
        qb.classList.remove("btn-accent");
      } else if (m.playing && (m.title || m.sourceLabel)) {
        const rawT = m.title || m.sourceLabel;
        const shortT = rawT.length > 22 ? rawT.slice(0, 21) + "…" : rawT;
        setSpriteText(qb, "note", shortT);
        qb.classList.add("btn-accent");
      } else if (m.paused && (m.title || m.sourceLabel)) {
        const rawT = m.title || m.sourceLabel;
        const shortT = rawT.length > 20 ? rawT.slice(0, 19) + "…" : rawT;
        setSpriteText(qb, "pause", shortT);
        qb.classList.remove("btn-accent");
      } else {
        setSpriteText(qb, pref === "radio" ? "antenna" : "wave", prefTitle(pref));
        qb.classList.remove("btn-accent");
      }
    }
    const ban = $("musicStatusBanner");
    if (ban) {
      const errRaw = m.error || "";
      const errClean = errRaw.replace(/^AUTH_REQUIRED:\s*/i, "");
      const acctStr = isMidi ? "эфир" : (m.hasAuth ? `@${m.userLogin || "OK"}${m.hasPlus ? " · Плюс" : ""}` : "без входа");
      const trackStr = m.title ? `${m.artist || "?"} — ${m.title}` : "Нет активного трека";
      if (errClean) {
        setSpriteText(ban, "warn", `${errClean} (${acctStr})`);
        ban.className = "status-banner warn";
      } else if (m.buffering) {
        setSpriteText(ban, "hourglass", `Загрузка: ${trackStr}`);
        ban.className = "status-banner warn";
      } else if (m.playing) {
        const unlinkedSpotifyConnect = isSpotify && m.spotifyLinked === false &&
          !(typeof m.trackId === "string" && (m.trackId.startsWith("spotify_tv:") || m.trackId.startsWith("spotify_app:")));
        const rightMeta = unlinkedSpotifyConnect
          ? `${m.title || "Играет"} · для переключения подключите Spotify во вкладке Spotify`
          : ((isSpotify || isExternal) ? (m.title || "Играет") : acctStr);
        setSpriteText(ban, "play", `${m.sourceLabel || (isMidi ? "Интернет-радио" : "Моя волна")} · ${rightMeta}`);
        ban.className = "status-banner ok optional-playing-info";
      } else if (m.paused && m.title) {
        setSpriteText(ban, "pause", `Пауза: ${trackStr} · ${(isSpotify || isExternal) ? (m.sourceLabel || "") : acctStr}`);
        ban.className = "status-banner";
      } else {
        ban.textContent = isMidi
          ? "Выберите радиостанцию или скажите: «включи радио»"
          : `Готово (${acctStr}) · Нажмите «Моя волна» или введите запрос`;
        ban.className = "status-banner " + (m.hasAuth ? "ok" : "");
      }
    }
    const tt = $("playerTrackTitle");
    if (tt) tt.textContent = (m.codecLabel === "F_ckCensor" && m.title && !m.title.startsWith("★ ") ? "★ " : "") + (m.title || (isMidi ? "Интернет-радио" : "Моя волна"));
    const ta = $("playerTrackArtist");
    if (ta) ta.textContent = m.artist || (m.sourceLabel || (isMidi ? "Радио" : "Яндекс Музыка"));
    const cov = $("playerCoverImg");
    const safeCov = safeMediaUrl(m.coverUrl) || ((isRadio || (!hasActive && pref === "radio")) ? "/sprites/antenna.svg" : "/sprites/vinyl.png");
    if (cov && cov.getAttribute("src") !== safeCov) cov.src = safeCov;
    const playPath = m.playing ? "M6.5 5h4v14h-4zM13.5 5h4v14h-4z" : "M8 5.14v13.72L19 12z";
    const pi = $("playerPlayIcon");
    if (pi) {
      pi.innerHTML = `<path d="${playPath}"/>`;
    }
    const noLike = isExternal;
    const lk = $("btnMusicLike");
    if (lk) {
      lk.disabled = noLike;
      lk.classList.toggle("liked", !noLike && !!m.liked);
    }
    const noShuffle = isRadio || isSoundCloud || isSpotify || isExternal || (!hasActive && pref !== "yandex");
    const shOn = !noShuffle && !!m.shuffle;
    const shuf = $("btnMusicShuffle");
    if (shuf) {
      shuf.disabled = noShuffle;
      shuf.classList.toggle("active", shOn);
      shuf.setAttribute("aria-pressed", shOn ? "true" : "false");
    }
    document.querySelectorAll('[data-mini="shuffle"]').forEach((e) => {
      e.disabled = noShuffle;
      e.classList.toggle("active", shOn);
      e.setAttribute("aria-pressed", shOn ? "true" : "false");
    });
    document.querySelectorAll('[data-mini="like"]').forEach((e) => {
      e.disabled = noLike;
      e.classList.toggle("liked", !noLike && !!m.liked);
    });

    const miniTitle = hasActive
      ? (m.title || m.sourceLabel || prefTitle(pref))
      : prefTitle(pref);
    const miniArtist = hasActive
      ? (m.artist || m.sourceLabel || prefLabel(pref))
      : prefLabel(pref);
    if ($("dashSource")) {
      $("dashSource").textContent = !hasActive ? "Музыка" :
        isRadio ? "Интернет-радио" : (m.sourceLabel || prefLabel(pref));
    }
    document.querySelectorAll('[data-mini="title"]').forEach((e) => {
      e.textContent = miniTitle;
    });
    document.querySelectorAll('[data-mini="artist"]').forEach((e) => {
      e.textContent = miniArtist;
    });
    document.querySelectorAll('[data-mini="cover"]').forEach((e) => {
      if (e.getAttribute("src") !== safeCov) e.src = safeCov;
    });
    document.querySelectorAll('[data-mini="play"] path').forEach((e) => e.setAttribute("d", playPath));
    const fmtMs = (ms) => {
      const sec = Math.max(0, Math.floor((Number(ms) || 0) / 1000));
      const m = Math.floor(sec / 60);
      const s = sec % 60;
      return `${m}:${String(s).padStart(2, "0")}`;
    };
    const posMs = Math.max(0, Number(m.positionMs) || 0);
    const durMs = Math.max(0, Number(m.durationMs) || 0);
    const canSeek = !isRadio && !isExternal && durMs > 0;
    const pct = isRadio ? (m.playing ? 100 : 0) : (durMs > 0 ? Math.min(100, (100 * posMs) / durMs) : 0);
    document.querySelectorAll('[data-mini="progress"]').forEach((e) => { e.style.width = pct.toFixed(1) + "%"; });
    document.querySelectorAll('[data-mini="pos"]').forEach((e) => { e.textContent = isRadio ? "LIVE" : fmtMs(posMs); });
    document.querySelectorAll('[data-mini="dur"]').forEach((e) => { e.textContent = isRadio ? "Радио" : (durMs > 0 ? fmtMs(durMs) : (isSpotify ? "—" : "0:00")); });
    document.querySelectorAll('[data-mini="seek"]').forEach((e) => {
      e.disabled = !canSeek;
      if (document.activeElement !== e && e.dataset.dragging !== "1") {
        e.value = canSeek ? String(Math.round((posMs / durMs) * 1000)) : "0";
      }
      e.dataset.durationMs = String(durMs);
    });
    document.body.classList.toggle("no-track", !m.title && !(isRadio && m.playing) && !((isSpotify || isExternal) && (m.playing || m.paused)));

    const isYandex = !(typeof isMidi !== "undefined" && isMidi) && !isRadio && !isSoundCloud && !isSpotify && !isExternal;
    if (isYandex && "hasAuth" in m) {
      if ($("musicLoginCard")) $("musicLoginCard").hidden = !!m.hasAuth;
      if ($("musicMain")) $("musicMain").hidden = !m.hasAuth;
      if (m.hasAuth && typeof ensureYmLibraryLoaded === "function") {
        ensureYmLibraryLoaded();
      }
    }
    if (typeof applyRadioPlaybackState === "function") {
      applyRadioPlaybackState(m);
    }
  }

  function applyBootanimState(ba) {
    if (isMidi) return;
    ba = ba || {};
    const mode = ba.mode || "missing";
    const modeBadge = $("bootanimModeBadge");
    if (modeBadge) {
      const labels = {
        openstation: ["OpenStation Max", "badge ok"],
        stock: ["Оригинал Яндекс", "badge"],
        custom: ["Своя заставка", "badge warn"],
        missing: ["Не установлена", "badge warn"]
      };
      const [txt, cls] = labels[mode] || ["Неизвестно", "badge"];
      modeBadge.textContent = txt;
      modeBadge.className = cls;
    }

    const ban = $("bootanimStatusBanner");
    if (ban) {
      const mb = typeof ba.size === "number" && ba.size > 0
        ? ` · ${(ba.size / (1024 * 1024)).toFixed(1)} МБ`
        : "";
      const syncNote = ba.syncWithOta
        ? " · обновляется вместе с OTA"
        : " · защищена от перезаписи при OTA";
      if (mode === "openstation") {
        ban.textContent = `Активна фирменная заставка OpenStation Max${mb}${syncNote}`;
        ban.className = "status-banner ok";
      } else if (mode === "stock") {
        ban.textContent = `Активна оригинальная заставка Яндекс${mb}${syncNote}`;
        ban.className = "status-banner";
      } else if (mode === "custom") {
        ban.textContent = `Установлена ваша заставка${mb}${syncNote}`;
        ban.className = "status-banner";
      } else {
        ban.textContent = "Файл заставки отсутствует на устройстве";
        ban.className = "status-banner warn";
      }
    }

    if ($("otaSyncBootanim") && document.activeElement !== $("otaSyncBootanim") &&
        !saveTimer && !configPushInFlight && !dirtySections.has("ota") &&
        typeof ba.syncWithOta === "boolean") {
      $("otaSyncBootanim").checked = ba.syncWithOta;
    }

    const dis = bootanimBusy;
    if ($("btnBootanimOta")) $("btnBootanimOta").disabled = dis;
    if ($("btnBootanimUpload")) $("btnBootanimUpload").disabled = dis;
    if ($("btnBootanimRestore")) {
      $("btnBootanimRestore").disabled = dis || (!ba.hasStockBackup && mode !== "stock");
    }
    if ($("btnBootanimPreview")) $("btnBootanimPreview").disabled = dis || mode === "missing";
  }

  function applyWifiAdbState(wa, d) {
    if (isMidi) return;
    wa = wa || {};
    const netCfg = d?.config?.network || {};
    const enabled = (wa.enabled !== undefined) ? !!wa.enabled : (netCfg.wifiAdbEnabled !== false);
    const port = wa.port || netCfg.wifiAdbPort || 5555;
    const listening = !!wa.listening;
    const busy = !!(wifiAdbBusy || wa.busy);
    const ipStr = d?.ip && d.ip !== "127.0.0.1" ? d.ip : "";
    const hostStr = d?.hostname || "station-max";
    const cmd = wa.connectCommand || (ipStr ? `adb connect ${ipStr}:${port}` : (wa.mdnsCommand || `adb connect ${hostStr}.local:${port}`));

    const bdg = $("wifiAdbBadge");
    if (bdg) {
      if (busy) {
        bdg.textContent = "Обновление...";
        bdg.className = "badge warn";
      } else if (!enabled) {
        bdg.textContent = "Выключен (USB)";
        bdg.className = "badge";
      } else if (listening) {
        bdg.textContent = `Активен :${port}`;
        bdg.className = "badge ok";
      } else {
        bdg.textContent = "Перезапуск...";
        bdg.className = "badge warn";
      }
    }

    const ban = $("wifiAdbStatusBanner");
    if (ban) {
      if (busy) {
        setSpriteText(ban, "hourglass", "Выполняется настройка службы Wi-Fi ADB...");
        ban.className = "status-banner warn";
      } else if (!enabled) {
        ban.textContent = "Wi-Fi ADB выключен (отладка работает только по USB)";
        ban.className = "status-banner";
      } else if (listening) {
        const pwNote = wa.wifiPowerSaveState === "off"
          ? " · Wi-Fi энергосбережение: выкл"
          : (wa.wifiPowerSaveState === "on" ? " · Wi-Fi энергосбережение: вкл" : "");
        setSpriteText(ban, "check", `Готов: ${cmd}${pwNote}`);
        ban.className = "status-banner ok";
      } else {
        const r = wa.lastRepairReason ? ` (${wa.lastRepairReason})` : "";
        setSpriteText(ban, "hourglass", `Запуск порта :${port}${r}...`);
        ban.className = "status-banner warn";
      }
    }

    if ($("wifiAdbCmd") && document.activeElement !== $("wifiAdbCmd")) {
      $("wifiAdbCmd").value = cmd;
    }
    if ($("wifiAdbCmdRow")) {
      $("wifiAdbCmdRow").style.display = enabled ? "" : "none";
    }
    if ($("wifiAdbEnabled")) {
      if (!busy && document.activeElement !== $("wifiAdbEnabled")) {
        $("wifiAdbEnabled").checked = enabled;
      }
      $("wifiAdbEnabled").disabled = busy;
    }
    if ($("btnRestartWifiAdb")) $("btnRestartWifiAdb").disabled = busy;
  }

  function applyOtaState(ota, fwVer) {
    if (isMidi) return;
    ota = ota || {};
    const instVer = ota.installedVersion || fwVer || "—";
    if ($("otaVersionBadge")) {
      $("otaVersionBadge").textContent = `v${instVer}`;
    }
    const hdrBtn = $("badgeOtaUpdate");
    if (hdrBtn) {
      if (ota.updateAvailable && ota.latestVersion) {
        hdrBtn.style.display = "inline-flex";
        setSpriteText(hdrBtn, "download", `v${ota.latestVersion}`);
      } else {
        hdrBtn.style.display = "none";
      }
    }
    const ban = $("otaStatusBanner");
    if (ban) {
      const st = ota.state || "idle";
      const changedRu = Array.isArray(ota.changedComponents)
        ? ota.changedComponents.map((c) => COMPONENT_RU[c] || c)
        : [];
      const changedList = changedRu.length ? ` (${changedRu.join(", ")})` : "";
      if (st === "checking") {
        setSpriteText(ban, "hourglass", ota.progressText || "Проверка обновлений...");
        ban.className = "status-banner warn";
      } else if (st === "downloading" || st === "verifying" || st === "installing" || st === "restarting") {
        setSpriteText(ban, "download", ota.progressText || "Обновление прошивки...");
        ban.className = "status-banner live";
      } else if (st === "error") {
        setSpriteText(ban, "cross", ota.error || ota.lastError || ota.progressText || "Ошибка обновления");
        ban.className = "status-banner err";
      } else if (ota.awaitingBoot) {
        ban.textContent = "Предыдущая версия сохранена до проверки после перезагрузки.";
        ban.className = "status-banner live";
      } else if (st === "available" || ota.updateAvailable) {
        setSpriteText(ban, "sparkle", `Доступно обновление v${ota.latestVersion || "?"}${changedList}`);
        ban.className = "status-banner warn";
      } else if (st === "up_to_date") {
        setSpriteText(ban, "check", ota.progressText || ("Установлена последняя версия v" + instVer));
        ban.className = "status-banner ok";
      } else {
        ban.textContent = `Установлена версия v${instVer}`;
        ban.className = "status-banner";
      }
    }
    const pw = $("otaProgressWrap");
    const pf = $("otaProgressFill");
    const pl = $("otaProgressLabel");
    const inProg = !!(ota.busy || ["checking", "downloading", "verifying", "installing", "restarting"].includes(ota.state));
    if (pw) {
      pw.style.display = inProg ? "block" : "none";
      if (pf) pf.style.width = `${Math.max(4, Math.min(100, ota.progressPct || 0))}%`;
      if (pl) pl.textContent = `${ota.progressPct || 0}% · ${ota.progressText || ""}`;
    }
    const cl = $("otaChangelogBox");
    if (cl) {
      if (ota.changelog) {
        cl.style.display = "block";
        cl.textContent = `Что нового (v${ota.latestVersion || instVer}): ${ota.changelog}`;
      } else {
        cl.style.display = "none";
      }
    }
    if ($("btnOtaCheck")) $("btnOtaCheck").disabled = !!ota.busy;
    if ($("btnOtaInstall")) {
      $("btnOtaInstall").disabled = !!ota.busy || !!ota.awaitingBoot;
      $("btnOtaInstall").style.display = (ota.updateAvailable && !ota.busy) ? "inline-flex" : "none";
      if (ota.latestVersion) setSpriteText($("btnOtaInstall"), "download", `Установить v${ota.latestVersion}`);
    }
    if ($("btnOtaReinstall")) {
      $("btnOtaReinstall").disabled = !!ota.busy || !!ota.awaitingBoot;
      $("btnOtaReinstall").style.display = (!ota.updateAvailable && !ota.busy) ? "inline-flex" : "none";
    }
  }

  let lastWakeWordStatus = {};

  function getWakePhrase() {
    const active = document.querySelector("#astWakePhrasePresets .seg.active")
      || document.querySelector("#wizWakePhrasePresets .seg.active");
    return (active && active.dataset.wphrase === "yandex") ? "yandex" : "alisa";
  }

  function syncWakePhraseUI(phrase) {
    const p = phrase === "yandex" ? "yandex" : "alisa";
    document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.wphrase || "alisa") === p);
    });
  }

  function syncWakePhraseVisibility(showRow) {
    const show = showRow ? "" : "none";
    if ($("astWakePhraseRow")) $("astWakePhraseRow").style.display = show;
    if ($("wizWakePhraseRow")) $("wizWakePhraseRow").style.display = show;
  }

  function syncAssistantNameLabels(name, ww) {
    const clean = (name || "").trim() || "Алиса";
    const wwState = ww || lastWakeWordStatus || {};
    const isAlisa = clean.toLowerCase() === "алиса" || clean.toLowerCase() === "alisa";
    const avail = Array.isArray(wwState.availablePhrases) ? wwState.availablePhrases : [];
    const hasStock = isAlisa && avail.length > 0;
    const stockActive = isAlisa && wwState.engine === "stock";
    const stockFallback = isAlisa && !!wwState.stockFallback;
    const phraseName = (stockActive && getWakePhrase() === "yandex") ? "Яндекс" : clean;
    syncWakePhraseVisibility(hasStock);
    document.querySelectorAll(".js-ast-name").forEach((el) => { el.textContent = clean; });
    if ($("sideTabAlice")) $("sideTabAlice").dataset.title = clean;
    if ($("mobTabAlice")) $("mobTabAlice").dataset.title = clean;
    if ($("aliceCardTitle")) $("aliceCardTitle").textContent = "Диалог";
    if ($("astSettingsTitle")) $("astSettingsTitle").textContent = "Голос и обращение";
    if ($("btnAliceTrigger")) $("btnAliceTrigger").textContent = "Начать диалог";
    if ($("btnWizTestSay")) setSpriteText($("btnWizTestSay"), "mic", `Разбудить (${clean})`);
    if ($("aliceTextPrompt")) $("aliceTextPrompt").placeholder = "Введите сообщение";
    if ($("aliceEmptyHint")) $("aliceEmptyHint").textContent = "Здесь появятся ваши сообщения и ответы.";
    if ($("wizWakeLabel")) {
      $("wizWakeLabel").textContent = stockActive
        ? `Откликаться на «${phraseName}» (штатный Yandex-споттер)`
        : (stockFallback
          ? `Откликаться на слово «${clean}» (резерв OpenStation KWS)`
          : `Откликаться на слово «${clean}»`);
    }
    if ($("tmVoiceHint")) $("tmVoiceHint").textContent = `Или голосом: «${phraseName}, разбуди меня в 7:30 по будням».`;
    if ($("haVoiceHint")) $("haVoiceHint").textContent = `Устройства синхронизируются с Home Assistant. Можно сказать: «${phraseName}, выключи свет в гостиной».`;
    if ($("astNameHint")) {
      const engNote = stockActive
        ? `Используется штатный Yandex-споттер («${phraseName}»).`
        : (stockFallback
          ? "Штатный споттер недоступен — включён резервный OpenStation KWS."
          : "Используется OpenStation KWS.");
      $("astNameHint").textContent = `Ассистент откликается на имя «${clean}» и автоматически подбирает стиль и голос. ${engNote}`;
    }
    document.querySelectorAll("#astNamePresets .seg, #wizNamePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.aname || "").toLowerCase() === clean.toLowerCase());
    });
    if ($("pageTitle") && document.body.classList.contains("tab-alice")) {
      $("pageTitle").textContent = clean;
    }
  }

  function micInputLabel(engine) {
    const backend = engine?.backend || "";
    if (backend === "paused_muted") return "Микрофон выключен";
    if (backend === "paused_for_app") return "Захват приостановлен";
    if (backend === "alsa_unavailable" || backend === "unavailable") return "Микрофон недоступен";
    if (!(engine?.channels > 0)) return "Ожидание аудиовхода";
    const rate = engine.sampleRate ? " · " + (engine.sampleRate / 1000) + " кГц" : "";
    if (backend === "stock_yandex_vqe_7mic_hwref")
      return "Заводская Yandex VQE · 7 микрофонов · обратная связь динамиков" + rate;
    const parts = [];
    if (backend.endsWith("_vqe")) parts.push("Yandex VQE");
    if (engine.aecEngine === "WebRTC AEC3") {
      const ref = engine.aecReference === "playback"
        ? (engine.aecAligned ? "звук станции, синхронизирован" : "звук станции")
        : "loopback";
      parts.push("AEC3 (" + (engine.aecActive === false ? "ожидание" : ref) + ")");
    }
    if (!parts.length) parts.push(backend.startsWith("alsa") ? "ALSA" : "AAudio");
    if (engine.nsEngine === "WebRTC NS2") parts.push(engine.nsLevel === "adaptive" ? "WebRTC NS2 (адаптивный)" : "WebRTC NS2");
    const erle = engine.aecActive && engine.erleDb >= 1 ? " · ERLE " + engine.erleDb.toFixed(1) + " дБ" : "";
    const delay = engine.aecActive && engine.aecDelayMs > 0 ? " · " + engine.aecDelayMs + " мс" : "";
    const errors = engine.apmErrors > 0 ? " · Ошибок обработки " + engine.apmErrors : "";
    return parts.join(" + ") + erle + delay + rate + errors;
  }

  // ===================== Бэкенд ассистента: Gemini Live / ChatGPT (OpenAI) =====================
  const FALLBACK_PROVIDERS = {
    gemini: {
      id: "gemini", label: "Gemini Live",
      models: ["gemini-4-live", "gemini-3.8-live", "gemini-2.5-flash-native-audio-preview"], defaultModel: "gemini-4-live", defaultVoice: "Aoede",
      keyLabel: "Gemini API Key", keyPlaceholder: "AIza... или AQ.Ab8...", keySet: false,
      routeLabel: "Соединение с Gemini", routeSupported: true, routeHint: "", warning: "",
      voices: [
        { id: "Aoede", label: "Aoede (женский, мягкий)", gender: "female", default: true },
        { id: "Kore", label: "Kore (женский, яркий)", gender: "female" },
        { id: "Leda", label: "Leda (женский, живой)", gender: "female" },
        { id: "Zephyr", label: "Zephyr (лёгкий)", gender: "female" },
        { id: "Puck", label: "Puck (мужской, бодрый)", gender: "male" },
        { id: "Charon", label: "Charon (мужской, глубокий)", gender: "male" },
        { id: "Fenrir", label: "Fenrir (мужской, энергичный)", gender: "male" },
        { id: "Orus", label: "Orus (мужской, ровный)", gender: "male" }
      ]
    },
    openai: {
      id: "openai", label: "ChatGPT (OpenAI Realtime)",
      models: ["gpt-realtime-2.1-mini", "gpt-realtime-2.1"], defaultModel: "gpt-realtime-2.1-mini", defaultVoice: "marin",
      keyLabel: "OpenAI API Key", keyPlaceholder: "sk-proj-...", keySet: false,
      routeLabel: "Соединение с OpenAI (свой SNI-прокси)", routeSupported: false, routeHint: "",
      warning: "Доступ к OpenAI через VPN формально нарушает его условия — в августе 2026 массово блокировали аккаунты. Продолжайте на свой риск.",
      voices: [
        { id: "alloy", label: "Alloy (мужской, нейтральный)", gender: "male" },
        { id: "ash", label: "Ash (мужской, сбалансированный)", gender: "male" },
        { id: "ballad", label: "Ballad (мужской, эмоциональный)", gender: "male" },
        { id: "coral", label: "Coral (женский, яркий)", gender: "female" },
        { id: "echo", label: "Echo (мужской, спокойный)", gender: "male" },
        { id: "sage", label: "Sage (женский, мудрый)", gender: "female" },
        { id: "shimmer", label: "Shimmer (женский, мягкий)", gender: "female" },
        { id: "verse", label: "Verse (мужской, харизматичный)", gender: "male" },
        { id: "marin", label: "Marin (женский, плавный)", gender: "female", default: true },
        { id: "cedar", label: "Cedar (мужской, тёплый)", gender: "male" }
      ]
    }
  };
  const VOICE_GENDER_PREFERENCE = {
    gemini: ["Charon", "Fenrir", "Puck", "Orus", "Aoede", "Kore", "Leda", "Zephyr"],
    openai: ["marin", "cedar", "coral", "sage", "shimmer", "ash", "echo", "verse", "ballad", "alloy"]
  };
  const KEY_SAVED_PLACEHOLDER = "Ключ уже сохранён; пустое поле оставляет его без изменений";
  const GEMINI_MODEL = "gemini-4-live";
  let appliedProvider = "";
  let astVoiceListSig = "";
  let wizVoiceListSig = "";
  let providersSig = "";
  let wizBannerSig = "";
  let wizProviderTouched = false;

  function providerOf(cfgAst) {
    return cfgAst?.mode === "openai" ? "openai" : "gemini";
  }
  function effectiveAssistantConfig(d) {
    const c = { ...(d?.config?.assistant || {}) };
    const p = d?.assistant?.profileOverride;
    if (p?.active) {
      // This field is the activation name, which a persona may intentionally keep.
      c.followUpSec = p.followUpSec ?? c.followUpSec;
      const key = c.mode === "openai" ? "openaiVoice" : c.routing === "chatgpt_oauth" ? "openaiOauthVoice" : "voiceName";
      c[key] = p.effectiveVoiceName || c[key];
    }
    return c;
  }
  function providersFromStatus() {
    const list = state?.assistant?.providers;
    if (Array.isArray(list)) {
      const clean = list.filter((p) => p && typeof p.id === "string");
      if (clean.length) return clean;
    }
    return [FALLBACK_PROVIDERS.gemini];
  }
  function providerEntry(pid) {
    const id = pid === "openai" ? "openai" : "gemini";
    return providersFromStatus().find((p) => p.id === id) || FALLBACK_PROVIDERS[id];
  }
  function activeProvider() {
    return providerEntry(providerOf(state?.config?.assistant));
  }
  function uiProviderMode() {
    const sel = $("astMode");
    if (sel && sel.value) return sel.value;
    return state?.config?.assistant?.mode || "gemini";
  }
  function isChatGptOAuthActive(rawMode, rawRouting) {
    const m = rawMode === undefined ? uiProviderMode() : rawMode;
    const r = rawRouting === undefined ? ($("astRouting")?.value || state?.config?.assistant?.routing || "live") : rawRouting;
    return m === "gemini" && r === "chatgpt_oauth";
  }
  function voicesForProvider(pid) {
    const id = pid === "openai" ? "openai" : "gemini";
    const a = state?.assistant || {};
    const clean = (list) => (Array.isArray(list) ? list.filter((v) => v && typeof v.id === "string") : []);
    const voiceProv = a.voiceProvider || a.provider;
    if (voiceProv === id && clean(a.voices).length) return clean(a.voices);
    const own = clean(providerEntry(id).voices);
    return own.length ? own : FALLBACK_PROVIDERS[id].voices;
  }
  function requiresVoiceKey(pid, cfgAst) {
    return pid === "openai" || (cfgAst?.routing || "live") === "live";
  }
  function providerKeySet(pid, cfgAst) {
    const c = cfgAst || {};
    const fromCfg = pid === "openai" ? !!c.openaiApiKeySet : !!(c.geminiApiKeySet || c.geminiApiKey);
    return providerEntry(pid).keySet === true || fromCfg;
  }
  function voiceGender(pid, voiceId) {
    const v = voicesForProvider(pid).find((x) => x.id === voiceId);
    if (v && (v.gender === "male" || v.gender === "female")) return v.gender;
    if (MALE_VOICES.has(voiceId)) return "male";
    if (FEMALE_VOICES.has(voiceId)) return "female";
    return "";
  }
  function isMaleVoice(voiceId, pid) {
    return voiceGender(pid || activeProvider().id, voiceId) === "male";
  }
  function isFemaleVoice(voiceId, pid) {
    return voiceGender(pid || activeProvider().id, voiceId) === "female";
  }
  function defaultVoiceFor(pid, gender) {
    const id = pid === "openai" ? "openai" : "gemini";
    const ofGender = voicesForProvider(id).filter((v) => v.gender === gender);
    if (!ofGender.length) return gender === "male" ? "Charon" : "Aoede";
    for (const want of (VOICE_GENDER_PREFERENCE[id] || [])) {
      if (ofGender.some((v) => v.id === want)) return want;
    }
    return (ofGender.find((v) => v.default) || ofGender[0]).id;
  }
  function setBlockVisible(el, show) {
    if (el) el.style.display = show ? "" : "none";
  }
  function fillModelSelect(sel, models, current) {
    if (!sel) return;
    const list = Array.isArray(models) ? models.filter((m) => typeof m === "string" && m) : [];
    const cur = (current || "").trim();
    const opts = list.slice();
    if (cur && !opts.includes(cur)) opts.unshift(cur);
    const sig = opts.join("\n");
    if (sel.dataset.sig !== sig) {
      sel.innerHTML = "";
      opts.forEach((m) => {
        const o = document.createElement("option");
        o.value = m;
        o.textContent = list.includes(m) ? m : `${m} (своя)`;
        sel.appendChild(o);
      });
      sel.dataset.sig = sig;
    }
    if (cur && sel.value !== cur) sel.value = cur;
  }
  function rebuildVoiceSelect(sel, voices, preferred) {
    if (!sel) return;
    const prev = sel.value;
    sel.innerHTML = "";
    voices.forEach((v) => {
      const o = document.createElement("option");
      o.value = v.id;
      o.textContent = v.label || v.id;
      sel.appendChild(o);
    });
    const ids = voices.map((v) => v.id);
    const def = (voices.find((v) => v.default) || voices[0] || {}).id || "";
    sel.value = (preferred && ids.includes(preferred)) ? preferred
      : (prev && ids.includes(prev)) ? prev : def;
  }
  function syncProviderOptions() {
    const list = providersFromStatus();
    const sig = list.map((p) => p.id).join(",");
    if (sig === providersSig) return;
    providersSig = sig;
    const allow = list.some((p) => p.id === "openai");
    ["astMode", "wizProvider"].forEach((id) => {
      const sel = $(id);
      const opt = sel ? Array.from(sel.options).find((x) => x.value === "openai") : null;
      if (!opt) return;
      const hide = !allow && sel.value !== "openai";
      opt.hidden = hide;
      opt.disabled = hide;
    });
  }
  function applyProviderFields(rawMode, opts) {
    const o = opts || {};
    const pid = providerOf({ mode: rawMode === undefined ? uiProviderMode() : rawMode });
    const prov = providerEntry(pid);
    const isOpenAi = pid === "openai";
    const cfgAst = effectiveAssistantConfig(state);
    const changed = appliedProvider !== pid;
    if (changed && appliedProvider) {
      if ($("astApiKey")) $("astApiKey").value = "";
      if ($("wizApiKey")) $("wizApiKey").value = "";
    }
    appliedProvider = pid;

    document.querySelectorAll("#tab-alice [data-provider], #wizStep4 [data-provider]").forEach((el) => {
      setBlockVisible(el, el.dataset.provider === pid);
    });

    const keyLabel = prov.keyLabel || (isOpenAi ? "OpenAI API Key" : "Gemini API Key");
    const keyPlaceholder = providerKeySet(pid, cfgAst) ? KEY_SAVED_PLACEHOLDER
      : (isOpenAi ? (prov.keyPlaceholder || "sk-proj-...") : "Вставьте Gemini API key");
    if ($("astApiKeyLabel")) $("astApiKeyLabel").textContent = keyLabel;
    if ($("astApiKey")) $("astApiKey").placeholder = keyPlaceholder;
    if ($("wizApiKeyLabel")) $("wizApiKeyLabel").textContent = keyLabel;
    if ($("wizApiKey")) $("wizApiKey").placeholder = keyPlaceholder;

    const routeOn = isOpenAi && prov.routeSupported === true;
    setBlockVisible($("astOpenAiProxyRow"), routeOn);
    if ($("astOpenAiProxyLabel") && prov.routeLabel) $("astOpenAiProxyLabel").textContent = prov.routeLabel;
    if ($("astOpenAiProxyHint")) $("astOpenAiProxyHint").textContent = prov.routeHint || "";

    const warning = isOpenAi ? (prov.warning || "") : "";
    ["astOpenAiWarning", "wizOpenAiWarning"].forEach((id) => {
      const el = $(id);
      if (!el) return;
      el.textContent = warning;
      el.hidden = !warning;
    });
    if ($("astModeHint")) $("astModeHint").hidden = !isOpenAi;
    const isWyoming = (rawMode ?? uiProviderMode()) === "wyoming";
    if ($("goToWyoming")) $("goToWyoming").hidden = !isWyoming;
    if ($("wyoPulsarMode")) $("wyoPulsarMode").hidden = isWyoming;
    if ($("btnModeToChatGptOAuth")) $("btnModeToChatGptOAuth").hidden = !isOpenAi;
    if ($("wizProviderHint")) $("wizProviderHint").hidden = !isOpenAi;

    if ($("astModelLabel")) {
      $("astModelLabel").textContent = isOpenAi ? "Модель OpenAI Realtime" : "Модель Gemini Live";
    }
    if ($("astModelHint")) {
      $("astModelHint").textContent = isOpenAi
        ? "Подставляется из списка ниже; свою модель можно ввести вручную."
        : "Идентификатор модели Gemini Live; доступность зависит от выбранного API.";
    }
    const modelNow = isOpenAi ? (cfgAst.openaiModel || prov.defaultModel || "") : (cfgAst.geminiModel || GEMINI_MODEL);
    if ($("astModel") && (changed || (o.populate && !saveTimer)) && document.activeElement !== $("astModel")) {
      $("astModel").value = modelNow;
    }
    if (isOpenAi) fillModelSelect($("astOpenAiModel"), prov.models, $("astModel")?.value.trim() || modelNow);
    if ($("astModel")) $("astModel").readOnly = false;

    const oauthActive = isChatGptOAuthActive(rawMode === undefined ? uiProviderMode() : rawMode);
    const astVoicePid = (isOpenAi || oauthActive) ? "openai" : "gemini";
    const astVoices = voicesForProvider(astVoicePid);
    const astSig = astVoicePid + ":" + astVoices.map((v) => v.id).join(",");
    if (astSig !== astVoiceListSig) {
      astVoiceListSig = astSig;
      const astPreferred = oauthActive
        ? ($("astOauthVoice")?.value || cfgAst.openaiOauthVoice || "marin")
        : (isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice) : (cfgAst.voiceName || prov.defaultVoice));
      rebuildVoiceSelect($("astVoice"), astVoices, astPreferred);
    }

    const wizVoices = voicesForProvider(pid);
    const wizSig = pid + ":" + wizVoices.map((v) => v.id).join(",");
    if (wizSig !== wizVoiceListSig) {
      wizVoiceListSig = wizSig;
      const wizPreferred = isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice) : (cfgAst.voiceName || prov.defaultVoice);
      rebuildVoiceSelect($("wizVoice"), wizVoices, wizPreferred);
    }

    syncProviderOptions();
  }

  function applyAliceBanner(astState, ast, cfgAst) {
    const cleanName = (cfgAst?.name || "").trim() || "Алиса";
    const ww = ast?.wakeWord || {};
    lastWakeWordStatus = ww;
    syncWakePhraseUI(cfgAst?.wakePhrase || "alisa");
    syncAssistantNameLabels(cleanName, ww);
    const isAlisa = cleanName.toLowerCase() === "алиса" || cleanName.toLowerCase() === "alisa";
    const stockActive = isAlisa && ww.engine === "stock";
    const phraseName = (stockActive && (ww.phrase === "яндекс" || getWakePhrase() === "yandex")) ? "Яндекс" : cleanName;
    const stRu = ALICE_STATE_RU[astState] || astState;
    const qb = $("btnQuickAlice");
    if (qb) {
      qb.textContent = `${cleanName}: ${stRu}`;
      qb.classList.toggle("active", !!(ast?.active));
    }
    const avail = Array.isArray(ww.availablePhrases) ? ww.availablePhrases : null;
    document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
      const key = (b.dataset.wphrase === "yandex") ? "яндекс" : "алиса";
      const ok = !avail || avail.includes(key);
      b.disabled = !ok;
      b.style.opacity = ok ? "" : "0.45";
      b.title = ok ? "" : "Модель этого слова не установлена";
    });
    const wakeStats = $("astWakeStats");
    if (wakeStats) {
      wakeStats.textContent = ww.ready && ww.idleGuard
        ? `С запуска отфильтровано упоминаний — ${ww.ignoredMentions || 0}, шумов — ${ww.ignoredNoise || 0}, повторов из динамика — ${ww.ignoredPlayback || 0}.`
        : "";
    }
    const ezhStats = $("astGigaEzhStats");
    if (ezhStats && ww.gigaEzh) {
      const gz = ww.gigaEzh;
      if (!gz.installed) {
        ezhStats.textContent = "Модель или библиотека TFLite не установлена (/data/local/openstation/models/gigaedge/).";
      } else if (gz.loaded) {
        const ms = Number(gz.avgInvokeMs || 0).toFixed(1);
        const sc = Number(gz.lastScore || 0).toFixed(3);
        const mx = Number(gz.maxScore || 0).toFixed(3);
        ezhStats.textContent = `Активна · ${ms} мс/шаг · score ${sc} (пик ${mx}) · срабатываний: ${gz.detections || 0}`;
      } else if (gz.lastError) {
        ezhStats.textContent = `Ошибка: ${gz.lastError}`;
      } else {
        ezhStats.textContent = "Установлена (выключена).";
      }
    }
    const bww = $("badgeWakeWord");
    if (bww) {
      bww.textContent = ww.ready
        ? (ww.stockFallback ? "Резервный отклик" : "Отклик на имя включён")
        : "Отклик на имя выключен";
      bww.className = "badge " + (ww.ready ? (ww.stockFallback ? "warn" : "ok") : "warn");
    }
    const agentOn = (ast && typeof ast.agentMode === "boolean") ? ast.agentMode : !!cfgAst?.agentMode;
    const bag = $("badgeAgentMode");
    if (bag) {
      bag.textContent = agentOn ? "Агент ADB: ВКЛ" : "Агент ADB: выкл";
      bag.className = "badge " + (agentOn ? "live" : "");
    }
    const bsp = $("badgeSpeakerProfile");
    if (bsp) {
      const sp = ast?.speakerProfile || {};
      if (sp.enabled === false) {
        bsp.textContent = "Собеседник: выкл";
        bsp.className = "badge";
      } else if (sp.category === "male") {
        bsp.textContent = `Собеседник: Мужчина (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge ok";
      } else if (sp.category === "female") {
        bsp.textContent = `Собеседник: Женщина (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge ok";
      } else if (sp.category === "child") {
        bsp.textContent = `Собеседник: Ребёнок (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge live";
      } else {
        bsp.textContent = "Собеседник: --";
        bsp.className = "badge";
      }
    }
    const ban = $("aliceStatusBanner");
    if (ban) {
      const pid = providerOf(cfgAst);
      const prov = providerEntry(pid);
      const isVoiceMode = !!cfgAst && (cfgAst.mode === "gemini" || cfgAst.mode === "openai");
      const isOauthRoute = !!cfgAst && cfgAst.mode === "gemini" && cfgAst.routing === "chatgpt_oauth";
      const oauthLogged = !!ast?.chatgptOAuth?.loggedIn;
      const needsOauth = isOauthRoute && !oauthLogged;
      const deepSeek = deepSeekStatus(cfgAst);
      const needsDeepSeek = !!deepSeek?.target;
      const needsKey = !isOauthRoute && isVoiceMode && requiresVoiceKey(pid, cfgAst) && !providerKeySet(pid, cfgAst);
      const goBtn = $("goToVoiceKey");
      if (goBtn) {
        goBtn.hidden = !(needsKey || needsOauth || needsDeepSeek);
        goBtn.textContent = needsOauth ? "Войти в ChatGPT" : needsDeepSeek ? "Настроить DeepSeek" : "Ввести ключ";
        goBtn.dataset.target = needsOauth ? "btnCgOauthLogin" : deepSeek?.target || "astApiKey";
      }
      $("btnAliceTrigger").classList.toggle("btn-accent", !needsKey && !needsOauth && !needsDeepSeek);
      $("btnAliceStop").classList.toggle("inactive", !ast?.active);
      if (ast?.lastError) {
        ban.textContent = `Ошибка: ${ast.lastError}`;
        ban.className = "status-banner err";
      } else if (needsOauth) {
        ban.textContent = "Для режима ChatGPT (OAuth) выполните вход в блоке «Модель и способ подключения».";
        ban.className = "status-banner warn";
      } else if (needsDeepSeek) {
        ban.textContent = deepSeek.text;
        ban.className = "status-banner warn";
      } else if (needsKey) {
        ban.textContent = `Для голосового диалога нужен ${prov.keyLabel || "ключ API"}.`;
        ban.className = "status-banner warn";
      } else if (ast?.active) {
        ban.textContent = `${cleanName}: ${stRu}`;
        ban.className = "status-banner live";
      } else {
        ban.textContent = ww.ready
          ? `Скажите «${phraseName}» или нажмите «Начать диалог».`
          : "Чтобы поговорить, нажмите «Начать диалог».";
        ban.className = "status-banner " + (ww.ready ? "ok" : "");
      }
    }
  }

  function formatTrimLabel(trimSteps) {
    const t = Number.isFinite(trimSteps) ? trimSteps : 0;
    const db = (t * 0.5).toFixed(1);
    const sign = t >= 0 ? "+" : "";
    return `${sign}${db} дБ`;
  }

  function applyTelemetry(d, populateInputs) {
    if (!d) return;
    state = d;
    if (!isMidi && (d.platform === "midi" || d.hasAndroid === false)) applyMidiUi();
    const hw = d.hardware || {};
    const cfg = d.config || {};
    const au = d.audio || {};
    const ast = d.assistant || {};
    const wyo = d.wyoming || {};
    const mq = d.mqtt || {};

    if ($("sysSubtitle")) {
      $("sysSubtitle").textContent = `${d.ip || "local"} · ${d.hostname || "station-max"}.local`;
    }
    if (typeof au.volumePercent === "number" && desiredVolume === null && !volumeSending) {
      confirmVolume(au.volumePercent);
    }

    if ($("ringBrightnessVal")) {
      const briPct = typeof hw.effectiveBrightness === "number"
        ? Math.round((hw.effectiveBrightness / 255) * 100) + "%"
        : "--%";
      $("ringBrightnessVal").textContent = briPct;
    }

    if ($("fb5StatusBanner")) {
      const rec = typeof hw.fb5Recoveries === "number" ? hw.fb5Recoveries : 0;
      if (hw.fb5Present) {
        $("fb5StatusBanner").textContent = rec > 0
          ? `Экранчик часов активен · автовосстановлений: ${rec}`
          : "Экранчик часов активен";
        $("fb5StatusBanner").className = "status-banner ok";
      } else {
        $("fb5StatusBanner").textContent = rec > 0
          ? `Передний экранчик восстанавливается (${rec})...`
          : "Передний экранчик отключён";
        $("fb5StatusBanner").className = "status-banner warn";
      }
    }

    const muted = au.micHardwareMuted || cfg.audio?.micMuted;
    if ($("btnQuickMute")) {
      $("btnQuickMute").textContent = au.micHardwareMuted ? "Микрофон выключен кнопкой" :
        muted ? "Включить микрофон" : "Выключить микрофон";
      $("btnQuickMute").className = "btn btn-sm btn-danger" + (muted ? " active" : "");
    }

    const bt = d.bluetooth || {};
    if ($("btnQuickBt")) {
      const btOn = !!(bt.enabled);
      const btDisc = !!(bt.discoverable);
      if (btDisc) {
        const rem = bt.discoverableRemainingSec ?? 0;
        setSpriteText($("btnQuickBt"), "bluetooth", rem > 0 ? `Виден по Bluetooth · ${rem} с` : "Виден по Bluetooth");
        $("btnQuickBt").className = "btn btn-sm btn-accent active";
      } else if (btOn) {
        setSpriteText($("btnQuickBt"), "bluetooth", "Выключить Bluetooth");
        $("btnQuickBt").className = "btn btn-sm btn-accent";
      } else {
        setSpriteText($("btnQuickBt"), "bluetooth", "Включить Bluetooth");
        $("btnQuickBt").className = "btn btn-sm";
      }
    }
    if ($("btnRemoteBtToggle")) {
      const btOn = !!(bt.enabled);
      const btDisc = !!(bt.discoverable);
      setSpriteText($("btnRemoteBtToggle"), "bluetooth", btDisc
        ? "BT-колонка: Видна"
        : (btOn ? "BT-колонка: ВКЛ" : "BT-колонка: ВЫКЛ"));
      $("btnRemoteBtToggle").className = "btn btn-sm" + (btOn ? " btn-accent" : "");
    }

    // Mic & VQE DSP monitor
    const eng = au.engine || {};
    const monoRms = typeof eng.monoRms === "number" ? eng.monoRms : 0;
    const noiseFloor = typeof eng.noiseFloor === "number" ? eng.noiseFloor : 0;
    const vadActive = !!(ast.wakeWord?.vadSpeech);

    if ($("badgeMicDsp")) {
      $("badgeMicDsp").textContent = micInputLabel(eng);
    }
    if ($("metricMonoRms")) {
      $("metricMonoRms").textContent = `${Math.round(monoRms)} RMS`;
    }
    if ($("metricNoiseFloor")) {
      $("metricNoiseFloor").textContent = `${Math.round(noiseFloor)} RMS`;
    }
    if ($("metricVad")) {
      if (vadActive) setSpriteText($("metricVad"), "mic", "Слышу голос");
      else $("metricVad").textContent = "Тишина";
      $("metricVad").style.color = vadActive ? "#10b981" : "#94a3b8";
    }
    if ($("vuMeterFill")) {
      let pct = 0;
      if (monoRms > 0) {
        pct = Math.min(100, Math.max(2, Math.round((Math.log10(monoRms + 1) / Math.log10(30000)) * 100)));
      }
      $("vuMeterFill").style.width = `${pct}%`;
      if ($("vuMeterPeak")) {
        $("vuMeterPeak").style.left = `${pct}%`;
      }
    }
    if ($("micDiagHint")) {
      const mixer = au.mixer || {};
      const diag = au.diag || {};
      const capErr = eng.captureError || "";
      const playErr = eng.playbackError || "";
      const capDetail = eng.captureErrorDetail || eng.aaudioCaptureError || "";
      const playDetail = eng.playbackErrorDetail || eng.aaudioPlaybackError || "";
      const cardsSummary = diag.cardsSummary || mixer.cardsSummary || eng.cardsSummary || "";
      const hwMissing =
        mixer.hwCardPresent === false ||
        mixer.cardReady === false ||
        eng.pcmCardPresent === false ||
        capErr === "no_pcm_device" ||
        playErr === "no_pcm_device";
      const onlyLoopback =
        hwMissing &&
        /loopback/i.test(cardsSummary) &&
        !/augesound|meson/i.test(cardsSummary);
      let diagMsg = "";
      if (onlyLoopback) {
        const dtLoaded = diag.loadedDtId && diag.loadedDtId !== diag.dtId ? ` (загружен ${diag.loadedDtId})` : "";
        const dtNow = (diag.dtId || "неизвестно") + dtLoaded;
        const revNow = diag.hwRevision || "?";
        const i2cNow = diag.i2cAudio || "кодеки не обнаружены";
        const noDrv = i2cNow.includes("(no-drv)");
        const jtagSyHint = /2-002a:sy6045s\(no-drv\)/i.test(i2cNow) && /2-002b:sy6045s(?!\(no-drv\))/i.test(i2cNow);
        diagMsg = `Звуковая карта AML-AUGESOUND не найдена — в ALSA активна только заглушка Loopback (${cardsSummary}). ` +
          (jtagSyHint
            ? `Усилитель SY6045S 2-002a не получил reset GPIO (I2C: ${i2cNow}; DTB: ${dtNow}, rev=${revNow}) — возможен конфликт драйвера JTAG (gpio-503) или неисправность шлейфа/питания платы звука; перезагрузите станцию.`
            : (noDrv
                ? `Кодеки текущего DTB не привязались на шине I2C (I2C: ${i2cNow}; DTB: ${dtNow}, rev=${revNow}) — возможен конфликт JTAG, несовпадение DTB или отсутствие питания платы звука.`
                : `Проверьте DTB (сейчас: ${dtNow}, rev=${revNow}; I2C: ${i2cNow}) или шлейф/питание платы звука.`));
        if (playDetail || capDetail) diagMsg += ` [${capDetail || playDetail}]`;
      } else if (hwMissing) {
        const dtNow = diag.dtId ? ` · DTB: ${diag.dtId}` : "";
        const cs = cardsSummary ? ` · карты ALSA: ${cardsSummary}` : "";
        const i2cNow = diag.i2cAudio ? ` · I2C: ${diag.i2cAudio}` : "";
        diagMsg = `Нет звуковой карты AML-AUGESOUND (/dev/snd/pcmC* отсутствует${dtNow}${cs}${i2cNow}): проверьте шлейф или питание платы микрофонов и усилителей.`;
      } else {
        const parts = [];
        const curCaptureMode = cfg.audio?.captureMode || $("captureMode")?.value || "aaudio";
        if (eng.backend === "alsa_unavailable" && capErr) {
          if (capErr === "device_busy") {
            const holder = eng.captureBusyHolder ? `, устройство держит ${eng.captureBusyHolder}` : "";
            if (eng.halRecoveryExhausted || eng.halRecoveryGaveUp) {
              const maxAtt = eng.halRecoveryMaxAttempts || 3;
              const actionHint = curCaptureMode === "aaudio"
                ? "Нажмите «Перезапустить аудиослужбу Android» или переключитесь на прямой ALSA."
                : "Нажмите «Перезапустить аудиослужбу Android» или перезагрузите станцию, если служба не освобождает устройство.";
              const retryNote = eng.halRecoveryGaveUp
                ? "Автоматические попытки исчерпаны — дальше только вручную."
                : `Быстрый автоперезапуск (${maxAtt}/${maxAtt}) не освободил устройство — повтор через 10 мин.`;
              parts.push(
                `Микрофон занят зависшей аудиослужбой Android (EBUSY)${holder}. ${retryNote} ${actionHint}`
              );
            } else {
              parts.push(
                `Микрофон занят зависшей аудиослужбой Android (EBUSY)${holder}. Выполняется автовосстановление audio-hal/audioserver...`
              );
            }
          } else if (capErr === "permission_denied") {
            parts.push(`Нет прав на захват микрофона (${capErr}): ${capDetail || "проверьте SELinux/доступ к /dev/snd"}`);
          } else {
            parts.push(`Ошибка микрофона (${capErr}): ${capDetail || "AAudio и резервный ALSA-вход недоступны."}`);
          }
        }
        if (playErr) {
          parts.push(`Ошибка аудиовыхода (${playErr}): ${playDetail || "AAudio и резервный ALSA-выход недоступны."}`);
        }
        diagMsg = parts.join(" | ");
      }
      $("micDiagHint").textContent = diagMsg;
      $("micDiagHint").style.display = diagMsg ? "" : "none";
      if ($("micDiagActions")) {
        const showActions = !!diagMsg && (
          (eng.backend === "alsa_unavailable" && capErr && capErr !== "permission_denied") ||
          !!eng.halRecoveryExhausted || !!eng.halRecoveryGaveUp
        );
        $("micDiagActions").style.display = showActions ? "flex" : "none";
        if ($("btnSwitchDirectAlsa")) {
          const curMode = cfg.audio?.captureMode || $("captureMode")?.value || "aaudio";
          $("btnSwitchDirectAlsa").style.display = (curMode === "aaudio") ? "" : "none";
        }
      }
    }

    // Update 24 SVG LEDs
    const px = hw.ringPixels || [];
    for (let i = 0; i < dots.length && i < px.length; i++) {
      const [r, g, b] = px[i];
      dots[i].setAttribute("fill", `rgb(${r},${g},${b})`);
    }

    if ($("wyoStatusBanner")) {
      $("wyoStatusBanner").textContent = wyo.clientConnected
        ? `Home Assistant подключён (${wyo.peerIp})${wyo.streaming ? " · идёт речь" : ""}`
        : "Ожидание подключения Home Assistant";
      $("wyoStatusBanner").className = "status-banner " + (wyo.clientConnected ? "ok" : "warn");
    }
    showPulsarStatus(wyo.pulsar);
    if (cfg.wyoming && !saveTimer && !configPushInFlight && !dirtySections.has("wyoming")
        && !document.activeElement?.id?.startsWith("wyo")) {
      loadWyomingControls(cfg.wyoming);
    }

    if ($("mqttStatusBanner")) {
      $("mqttStatusBanner").textContent = mq.enabled
        ? (mq.connected ? `Подключено к ${mq.host}:${mq.port}` : `Подключение к ${mq.host}:${mq.port}...`)
        : "MQTT отключён";
      $("mqttStatusBanner").className = "status-banner " + (mq.connected ? "ok" : "");
    }

    applyAliceBanner(ast.state || "idle", ast, cfg.assistant);
    const nyOn = !!(d.newYearMode ?? hw.newYearMode);
    if ($("btnQuickNewYear")) {
      $("btnQuickNewYear").classList.toggle("active", nyOn);
      $("btnQuickNewYear").textContent = nyOn ? "❄ Новый год: ВКЛ" : "❄ Новый год";
    }
    if ($("btnNewYearMood")) {
      $("btnNewYearMood").classList.toggle("active", nyOn);
      $("btnNewYearMood").textContent = nyOn ? "❄ Выключить снег" : "❄ Новогоднее настроение";
    }
    if (cfg.assistant) {
      const c = cfg.assistant;
      if (populateInputs || (!saveTimer && !configPushInFlight && !dirtySections.size && !switchingListener)) {
        syncProfiles(c);
        syncCloud(c);
        if (populateInputs || !["astPcAddress", "astPcModel", "astOauthProxy"].includes(document.activeElement?.id)) {
          const effRouting = (c.routing === "pc" || c.routing === "cloud" || c.routing === "chatgpt_oauth") ? c.routing : "live";
          $("astRouting").value = effRouting;
          $("astPcAddress").value = c.pcAddress || "";
          $("astPcModel").value = c.pcModel || "";
          if ($("astOauthRealtimeModel")) $("astOauthRealtimeModel").value = c.openaiOauthRealtimeModel || "gpt-realtime-1.5";
          if ($("astFastRealtimeFollowup")) $("astFastRealtimeFollowup").checked = c.fastRealtimeFollowup !== false;
          if ($("astOauthVoice")) $("astOauthVoice").value = c.openaiOauthVoice || "marin";
          if ($("astOauthModel")) {
            const m = c.openaiOauthModel || "gpt-6.2-sol";
            if (!Array.from($("astOauthModel").options || []).some((o) => o.value === m)) {
              const opt = document.createElement("option");
              opt.value = m;
              opt.textContent = m;
              $("astOauthModel").appendChild(opt);
            }
            $("astOauthModel").value = m;
          }
          if ($("astOauthProxy")) $("astOauthProxy").value = c.openaiOauthProxy || "smart-auto";
          showRouting();
          if (effRouting === "chatgpt_oauth" && $("astVoice") && document.activeElement !== $("astVoice")) {
            const ov = c.openaiOauthVoice || "marin";
            if (Array.from($("astVoice").options || []).some((o) => o.value === ov)) $("astVoice").value = ov;
          }
        }
      }
      renderChatGptOAuth(ast.chatgptOAuth);
      const last = ({
        local:"станция",
        pc:"домашний ПК",
        cloud:"облачная модель",
        chatgpt_oauth_realtime:"ChatGPT Realtime (OAuth)",
        chatgpt_oauth_codex:"ChatGPT Codex + TTS (OAuth)",
        gemini_text:"текст в Gemini",
        live:(c.mode === "openai" ? "OpenAI Realtime" : "Gemini Live")
      })[ast.lastRoute];
      const info = [];
      if (c.mode === "openai") {
        if (!c.openaiApiKeySet) info.push("Нужен ключ OpenAI");
        else info.push("OpenAI Realtime");
      } else if (c.mode && c.mode !== "gemini") {
        info.push("Встроенный ассистент отключён");
      } else if (c.routing === "chatgpt_oauth") {
        const oa = ast.chatgptOAuth || {};
        if (!oa.loggedIn) info.push("Выполните вход в ChatGPT");
        else info.push("ChatGPT OAuth (" + (c.openaiOauthRealtimeModel || "gpt-realtime-1.5") + ")");
      } else if (c.routing !== "live") {
        const deepSeek = deepSeekStatus(c);
        if (deepSeek) info.push(deepSeek.text);
        else if (!c.geminiApiKeySet) info.push("Добавьте ключ Gemini для распознавания голоса");
        if (c.routing === "cloud") info.push(c.cloudKeySet && c.cloudModel ? "Сохранена модель " + c.cloudModel : "Укажите модель и ключ API");
        if (c.routing === "pc" && !ast.pcConfigured) info.push("Укажите частный IPv4, порт и модель");
      } else if (!c.geminiApiKeySet) {
        info.push("Нужен ключ Gemini");
      }
      if (last) info.push("Последний запрос — " + last);
      $("astRouteStatus").textContent = info.join(" · ");
    }
    applyMusicState(d.music || {});
    if (typeof handleRadioRevision === "function") handleRadioRevision(d.radioRevision);
    renderTimers(d);
    if (!isMidi) {
      applyBootanimState(d.bootanim || {});
      applyOtaState(d.ota || {}, d.firmwareVersion);
      applyWifiAdbState(d.wifiAdb || {}, d);
    }

    if (!isMidi && otaPendingRestart && !d.ota?.busy && d.ota?.state !== "restarting") {
      otaPendingRestart = false;
      if (d.ota?.state === "error") {
        showToast("Откат OTA: " + (d.ota.error || d.ota.lastError || "ошибка обновления"), true);
      } else {
        showToast("Прошивка OpenStation Max v" + (d.firmwareVersion || "2.0.21") + " активна!");
        if (isPostOtaValid(d) && $("wizardModal")?.style.display !== "flex") {
          openWizard(1);
        }
      }
    }
    updateAliceLiveBox(ast.liveUserText || "", ast.liveModelText || "");
    if (Array.isArray(ast.history)) {
      renderAliceHistory(ast.history);
    }
    if (!isMidi) syncWizardTelemetry(d, populateInputs);

    if (populateInputs && cfg.ledRing) {
      document.querySelectorAll("#ringModes .seg").forEach((b) => {
        b.classList.toggle("active", b.dataset.mode === cfg.ledRing.mode);
      });
      const rawToPct = (raw, defRaw) => {
        const n = Number(raw);
        const r = Number.isFinite(n) ? Math.max(0, Math.min(255, n)) : defRaw;
        return Math.max(0, Math.min(100, Math.round((r * 100) / 255)));
      };
      if ($("ringColor")) $("ringColor").value = cfg.ledRing.color || "#00d4ff";
      if ($("ringSecColor")) $("ringSecColor").value = cfg.ledRing.secondaryColor || "#7c3aed";
      if ($("ringBrightness")) {
        const pct = rawToPct(cfg.ledRing.brightness, 160);
        $("ringBrightness").value = String(pct);
        if ($("lblBrightness")) $("lblBrightness").textContent = `${pct}%`;
      }
      if ($("ringAutoBrightness")) $("ringAutoBrightness").checked = !!cfg.ledRing.autoBrightness;
      if ($("ringSleepOff")) $("ringSleepOff").checked = !!cfg.ledRing.sleepOff;
      if ($("ringMinAuto")) {
        const pct = rawToPct(cfg.ledRing.minAutoBrightness, 18);
        $("ringMinAuto").value = String(pct);
        if ($("lblMinAuto")) $("lblMinAuto").textContent = `${pct}%`;
      }
      if ($("ringMaxAuto")) {
        const pct = rawToPct(cfg.ledRing.maxAutoBrightness, 255);
        $("ringMaxAuto").value = String(pct);
        if ($("lblMaxAuto")) $("lblMaxAuto").textContent = `${pct}%`;
      }
      if ($("ringSpeed")) {
        $("ringSpeed").value = cfg.ledRing.speed ?? 55;
        if ($("lblSpeed")) $("lblSpeed").textContent = $("ringSpeed").value;
      }

      if ($("scrMode")) $("scrMode").value = cfg.ledScreen?.mode || "clock";
      if ($("scrText")) $("scrText").value = cfg.ledScreen?.text || "OPEN STATION MAX";
      if ($("scrColor")) $("scrColor").value = "#ffffff";
      if ($("clockStyle") && cfg.ledScreen?.clockStyle) $("clockStyle").value = cfg.ledScreen.clockStyle;
      if ($("visualizerStyle")) {
        const vs = cfg.ledScreen?.visualizerStyle || "pulse_bars";
        const sel = $("visualizerStyle");
        sel.value = Array.from(sel.options).some((o) => o.value === vs) ? vs : "pulse_bars";
      }
      if ($("autoMusicVisualizer")) $("autoMusicVisualizer").checked = cfg.ledScreen?.autoMusicVisualizer !== false;
      if ($("scrSleepClock")) $("scrSleepClock").checked = cfg.ledScreen?.sleepShowClock !== false;
      if ($("scrTimerCountdown")) $("scrTimerCountdown").checked = cfg.ledScreen?.timerCountdown !== false;
      if ($("scrDisableReplyMarquee")) $("scrDisableReplyMarquee").checked = !!cfg.ledScreen?.disableReplyMarquee;
      if (cfg.night && $("nightEnabled")) {
        const fmtMin = (m) => `${String(Math.floor((m || 0) / 60)).padStart(2, "0")}:${String((m || 0) % 60).padStart(2, "0")}`;
        $("nightEnabled").checked = cfg.night.enabled === true;
        if ($("nightStart")) $("nightStart").value = fmtMin(cfg.night.start ?? 23 * 60);
        if ($("nightEnd")) $("nightEnd").value = fmtMin(cfg.night.end ?? 6 * 60);
        if ($("nightLight")) $("nightLight").value = String(cfg.night.light ?? 0);
        if ($("nightVolume")) $("nightVolume").value = String(cfg.night.volume ?? 25);
      }
      if ($("scrBri")) {
        $("scrBri").value = cfg.ledScreen?.brightness ?? 100;
        if ($("lblScrBri")) $("lblScrBri").textContent = $("scrBri").value;
      }
      if ($("scrAutoBri")) $("scrAutoBri").checked = !!cfg.ledScreen?.autoBrightness;
      if ($("scrAutoBriSens")) {
        const sv = Math.max(25, Math.min(300, Number(cfg.ledScreen?.autoBrightnessSensitivity ?? 100) || 100));
        $("scrAutoBriSens").value = String(sv);
        if ($("lblScrAutoBriSens")) $("lblScrAutoBriSens").textContent = `${sv}%`;
      }
      if ($("scrSpeed")) {
        $("scrSpeed").value = cfg.ledScreen?.scrollSpeed ?? 45;
        if ($("lblScrSpeed")) $("lblScrSpeed").textContent = $("scrSpeed").value;
      }

      document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
        b.classList.toggle("active", b.dataset.route === cfg.audio?.outputRoute);
      });
      const wTrim = cfg.audio?.wooferTrim ?? 0;
      const tTrim = cfg.audio?.tweetersTrim ?? 0;
      const hTrim = cfg.audio?.headphoneTrim ?? 0;
      if ($("wooferVol")) $("wooferVol").value = wTrim;
      if ($("lblWooferVol")) $("lblWooferVol").textContent = formatTrimLabel(wTrim);
      if ($("tweetersVol")) $("tweetersVol").value = tTrim;
      if ($("lblTweetersVol")) $("lblTweetersVol").textContent = formatTrimLabel(tTrim);
      if ($("hpVol")) $("hpVol").value = hTrim;
      if ($("lblHpVol")) $("lblHpVol").textContent = formatTrimLabel(hTrim);
      if ($("eqPreset")) $("eqPreset").value = cfg.audio?.eqPreset || "balanced";

      if ($("bassBoost")) {
        $("bassBoost").value = cfg.audio?.bassBoost ?? 20;
        if ($("lblBassBoost")) $("lblBassBoost").textContent = $("bassBoost").value + "%";
      }
      if ($("micSensitivity")) {
        $("micSensitivity").value = cfg.audio?.micSensitivity ?? 85;
        if ($("lblMicSens")) $("lblMicSens").textContent = $("micSensitivity").value + "%";
      }
      if ($("soundMicSensitivity")) {
        $("soundMicSensitivity").value = cfg.audio?.micSensitivity ?? 85;
        if ($("lblSoundMicSens")) $("lblSoundMicSens").textContent = $("soundMicSensitivity").value + "%";
      }
      if ($("captureMode")) $("captureMode").value = cfg.audio?.captureMode || "aaudio";
      if ($("aecEnable")) $("aecEnable").checked = cfg.audio?.aecEnable !== false;
      if ($("soundAecEnable")) $("soundAecEnable").checked = cfg.audio?.aecEnable !== false;
      if ($("nsEnable")) $("nsEnable").checked = cfg.audio?.nsEnable !== false;
      if ($("soundNsEnable")) $("soundNsEnable").checked = cfg.audio?.nsEnable !== false;
      if ($("nsEnable")) $("nsEnable").checked = cfg.audio?.nsEnable !== false;
      if ($("pdmGain")) $("pdmGain").value = String(cfg.audio?.pdmGain ?? 3);
      if ($("pdmFilter")) $("pdmFilter").value = String(cfg.audio?.pdmFilter ?? 1);
      if ($("startupVolume")) $("startupVolume").value = cfg.audio?.startupVolume ?? 2;
      if ($("startupMaxVolume")) $("startupMaxVolume").value = cfg.audio?.startupMaxVolume ?? 30;
      if ($("alarmVolume")) {
        const av = Math.max(0, Math.min(100, Number(cfg.audio?.alarmVolume ?? 0) || 0));
        $("alarmVolume").value = String(av);
        if ($("lblAlarmVolume")) $("lblAlarmVolume").textContent = av > 0 ? `${av}%` : "Общая";
      }
      if ($("timerVolume")) {
        const tv = Math.max(0, Math.min(100, Number(cfg.audio?.timerVolume ?? 0) || 0));
        $("timerVolume").value = String(tv);
        if ($("lblTimerVolume")) $("lblTimerVolume").textContent = tv > 0 ? `${tv}%` : "Общая";
      }
      if ($("assistantVolume")) {
        const asv = Math.max(0, Math.min(100, Number(cfg.audio?.assistantVolume ?? 0) || 0));
        $("assistantVolume").value = String(asv);
        if ($("lblAssistantVolume")) $("lblAssistantVolume").textContent = asv > 0 ? `${asv}%` : "Общая";
      }
      if (Array.isArray(cfg.audio?.eqBands) && cfg.audio.eqBands.length >= 10) {
        currentEqBands = cfg.audio.eqBands.slice(0, 10);
        updateEqSliders();
        renderEqCurve();
      }

      if ($("locCity")) {
        $("locCity").value = cfg.location?.city || "";
        $("locCity").placeholder = cfg.location?.resolvedCity
          ? `Автоматически: ${cfg.location.resolvedCity}` : "Автоопределение по IP...";
      }

      if ($("actShort")) $("actShort").value = cfg.input?.actionShort || "assistant";
      if ($("actLong")) $("actLong").value = cfg.input?.actionLong || "setup_wizard";
      if ($("remoteShort")) $("remoteShort").value = cfg.input?.remoteShort || "assistant";
      if ($("remoteLong")) $("remoteLong").value = cfg.input?.remoteLong || "setup_wizard";
      if ($("remoteDouble")) $("remoteDouble").value = cfg.input?.remoteDouble || "play_pause";
      if ($("remoteLeftLong")) $("remoteLeftLong").value = cfg.input?.remoteLeftLong || "prev";
      if ($("remoteRightLong")) $("remoteRightLong").value = cfg.input?.remoteRightLong || "next";
      if ($("remoteBackLong")) $("remoteBackLong").value = cfg.input?.remoteBackLong || "stop_alarm";
      if ($("remotePlayDouble")) $("remotePlayDouble").value = cfg.input?.remotePlayDouble || "next";
      if ($("rotaryInvert")) $("rotaryInvert").checked = !!cfg.input?.rotaryInvert;
      if ($("rotaryStep")) $("rotaryStep").value = cfg.input?.rotaryStep ?? 1;
      if ($("devHost")) $("devHost").value = cfg.deviceHostname || "station-max";

      if (cfg.assistant) {
        const cfgAst = effectiveAssistantConfig(d);
        if ($("astMode") && !saveTimer && !configPushInFlight) $("astMode").value = cfgAst.mode || "gemini";
        const pid = providerOf({ mode: uiProviderMode() });
        const isOpenAi = pid === "openai";
        const oauthActive = isChatGptOAuthActive(uiProviderMode(), cfgAst.routing);
        const prov = providerEntry(pid);
        applyProviderFields(undefined, { populate: true });
        if ($("astEnabled")) $("astEnabled").checked = !!cfgAst.enabled;
        if ($("astName") && document.activeElement !== $("astName")) {
          $("astName").value = cfgAst.name || "Алиса";
        }
        if ($("astApiKey")) $("astApiKey").value = "";
        if ($("astProxyHost")) {
          $("astProxyHost").value =
            cfgAst.geminiProxyHost !== undefined ? cfgAst.geminiProxyHost : "smart-auto";
        }
        if ($("astOpenAiProxyHost")) $("astOpenAiProxyHost").value = cfgAst.openaiProxyHost || "";
        if ($("astOpenAiTranscription")) $("astOpenAiTranscription").checked = cfgAst.openaiTranscription !== false;
        if ($("astVoice")) {
          $("astVoice").value = oauthActive
            ? (cfgAst.openaiOauthVoice || "marin")
            : (isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice || "marin") : (cfgAst.voiceName || "Aoede"));
        }
        if ($("astPrompt")) $("astPrompt").value = cfgAst.systemPrompt || "";
        syncPromptPresetButtons(cfgAst.systemPrompt || "");
        if ($("astWakeGuard")) $("astWakeGuard").checked = cfgAst.kwsIdleGuard !== false;
        if ($("astGigaEzhEn")) $("astGigaEzhEn").checked = !!cfgAst.gigaEzhEnabled;
        if ($("astGigaAmAsrEn")) $("astGigaAmAsrEn").checked = cfgAst.gigaAmAsrEnabled !== false;
        if ($("astGigaEzhThr")) {
          const thr = Number(cfgAst.gigaEzhThreshold ?? 0.518);
          $("astGigaEzhThr").value = String(Number.isFinite(thr) ? thr.toFixed(2) : "0.52");
          if ($("lblAstGigaEzhThr")) $("lblAstGigaEzhThr").textContent = $("astGigaEzhThr").value;
        }
        if ($("astGigaEzhThrRow")) $("astGigaEzhThrRow").style.display = cfgAst.gigaEzhEnabled ? "" : "none";
        if ($("astWakeEn")) $("astWakeEn").checked = cfgAst.wakeWordEnabled !== false;
        if ($("astQuickMusic")) $("astQuickMusic").checked = cfgAst.quickMusicCommands !== false;
        if ($("astQuickLight")) $("astQuickLight").checked = cfgAst.quickLightCommands === true;
        if ($("astVoiceVolStep")) {
          const vs = Math.max(1, Math.min(30, Number(cfgAst.voiceVolumeStep ?? 10) || 10));
          $("astVoiceVolStep").value = String(vs);
          if ($("lblAstVoiceVolStep")) $("lblAstVoiceVolStep").textContent = `${vs}%`;
        }
        syncWakePhraseUI(cfgAst.wakePhrase || "alisa");
        if ($("astChime")) $("astChime").checked = cfgAst.chimeEnabled !== false;
        if ($("astSearch")) $("astSearch").checked = cfgAst.googleSearch === true;
        if ($("astEchoGuard")) $("astEchoGuard").checked = cfgAst.echoGuard !== false;
        if ($("astVoiceBargeIn")) {
          const mode = cfgAst.voiceBargeInMode;
          $("astVoiceBargeIn").value = ["full", "commands", "off"].includes(mode)
            ? mode : (cfgAst.voiceBargeIn === false ? "off" : "commands");
          updateVoiceBargeInHint();
        }
        if ($("astQuietWhisper")) $("astQuietWhisper").checked = cfgAst.quietWhisperReply === true;
        if ($("astSpeakerRecognition")) $("astSpeakerRecognition").checked = cfgAst.speakerRecognition !== false;
        if ($("astAgentMode")) $("astAgentMode").checked = cfgAst.agentMode !== false;
        if ($("astAgentOrchestrator")) $("astAgentOrchestrator").checked = cfgAst.agentOrchestrator !== false;
        if ($("astAgentModel") && document.activeElement !== $("astAgentModel")) {
          $("astAgentModel").value = cfgAst.agentModel || "gemini-3.6-flash";
        }
        if ($("astGeminiFallbackKeys")) {
          const fbCount = Number(cfgAst.geminiFallbackKeyCount || 0);
          const pool = cfgAst.geminiKeyPool || {};
          if (document.activeElement !== $("astGeminiFallbackKeys")) {
            $("astGeminiFallbackKeys").placeholder = fbCount > 0
              ? `Сохранено резервных ключей: ${fbCount}. Введите новые для замены или оставьте пустым.`
              : "По одному ключу на строку (например, платный ключ в резерв).";
          }
          if ($("btnClearGeminiFallbackKeys")) {
            $("btnClearGeminiFallbackKeys").hidden = fbCount <= 0;
          }
          if ($("geminiKeyPoolHint")) {
            if (fbCount > 0 && pool.usingFallback) {
              const mins = Math.max(1, Math.ceil((Number(pool.primaryCooldownSec || 0)) / 60));
              $("geminiKeyPoolHint").textContent = `Активен резервный ключ #${pool.activeIndex} (автовозврат на основной через ~${mins} мин).`;
            } else if (fbCount > 0) {
              $("geminiKeyPoolHint").textContent = `Активен основной ключ · резервных в пуле: ${fbCount} (автопереключение при лимите и автовозврат).`;
            } else {
              $("geminiKeyPoolHint").textContent = "При лимите основного (бесплатного) ключа станция автоматически переключится на резервный и сама вернётся на основной после восстановления квоты.";
            }
          }
        }
        if ($("astFollowUp")) $("astFollowUp").value = cfgAst.followUpSec ?? 4;
        if ($("astMaxSess")) $("astMaxSess").value = cfgAst.maxSessionSec ?? 120;
        if (Array.isArray(cfgAst.memoryNotes)) {
          currentMemoryNotes = cfgAst.memoryNotes.slice();
          renderMemoryNotes();
        }
      }

      if (cfg.homeAssistant && !haDraft) {
        if ($("haUrl") && document.activeElement !== $("haUrl")) {
          $("haUrl").value = cfg.homeAssistant.url || "";
        }
        if ($("haToken")) {
          $("haToken").value = "";
          $("haToken").placeholder = cfg.homeAssistant.tokenSet
            ? "Токен сохранён. Оставьте поле пустым, чтобы использовать его снова"
            : "eyJ…";
        }
      }

      if ($("mqttEn")) $("mqttEn").checked = !!cfg.mqtt?.enabled;
      if ($("mqttZbMirror")) $("mqttZbMirror").checked = !!cfg.mqtt?.zigbeeMirror;
      if ($("mqttZbPairing")) $("mqttZbPairing").checked = !!cfg.mqtt?.zigbeePairing;
      if ($("mqttHost")) $("mqttHost").value = cfg.mqtt?.host || "";
      if ($("mqttPort")) $("mqttPort").value = cfg.mqtt?.port ?? 1883;
      if ($("mqttUser")) $("mqttUser").value = cfg.mqtt?.username || "";
      if ($("mqttPass")) {
        $("mqttPass").value = "";
        $("mqttPass").placeholder = cfg.mqtt?.passwordConfigured ? "Пароль сохранён; пустое поле оставляет его без изменений" : "Пароль MQTT";
      }
      if ($("mqttTopic")) $("mqttTopic").value = cfg.mqtt?.baseTopic || "openstation/station_max";
      if ($("otaRepo")) $("otaRepo").value = cfg.ota?.repo || "Olegu621/OPENSTATION";
      if ($("otaBranch")) $("otaBranch").value = cfg.ota?.branch || "main";
      if ($("otaAutoCheck")) $("otaAutoCheck").checked = cfg.ota?.autoCheck !== false;
      if ($("otaSyncBootanim")) $("otaSyncBootanim").checked = cfg.ota?.syncBootanimation !== false;
    } else if (!saveTimer && !configPushInFlight && !dirtySections.size) {
      if (cfg.ledRing?.mode) {
        document.querySelectorAll("#ringModes .seg").forEach((b) => {
          b.classList.toggle("active", b.dataset.mode === cfg.ledRing.mode);
        });
      }
      if (cfg.audio?.outputRoute) {
        document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
          b.classList.toggle("active", b.dataset.route === cfg.audio.outputRoute);
        });
      }
      if (cfg.audio?.eqPreset && $("eqPreset") && document.activeElement !== $("eqPreset")) {
        $("eqPreset").value = cfg.audio.eqPreset;
      }
      const wTrim = cfg.audio?.wooferTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("wooferVol") && document.activeElement !== $("wooferVol")) {
        $("wooferVol").value = wTrim;
        if ($("lblWooferVol")) $("lblWooferVol").textContent = formatTrimLabel(wTrim);
      }
      const tTrim = cfg.audio?.tweetersTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("tweetersVol") && document.activeElement !== $("tweetersVol")) {
        $("tweetersVol").value = tTrim;
        if ($("lblTweetersVol")) $("lblTweetersVol").textContent = formatTrimLabel(tTrim);
      }
      const hTrim = cfg.audio?.headphoneTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("hpVol") && document.activeElement !== $("hpVol")) {
        $("hpVol").value = hTrim;
        if ($("lblHpVol")) $("lblHpVol").textContent = formatTrimLabel(hTrim);
      }
    }
    panel.sync(d,populateInputs);
    if (d && d.time && typeof d.time.epochMs === "number") {
      applyStationTimeMeta(d.time);
      // If station clock was not synced yet (>5 min drift or pre-2025) and browser has valid time,
      // push browser time + TZ once automatically as fallback.
      if (!browserClockFallbackSent && Date.now() > 1735689600000 &&
          (!d.time.synced || Math.abs(stationClockMeta.offsetMs) > 300000)) {
        browserClockFallbackSent = true;
        let tz = "";
        if (d.time.autoTimeZone !== false) {
          try { tz = Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch {}
        }
        api("/api/system/time/sync", "POST", { epochMs: Date.now(), timeZone: tz, useBrowser: !d.time.synced })
          .then((res) => { if (res && res.time) applyStationTimeMeta(res.time); })
          .catch(() => {});
      }
    }
    const display = d?.hardware?.tvDisplay;
    const tvStatus = $("tvDisplayStatus");
    if (tvStatus && display) {
      const states = {
        checking: "Проверяем HDMI…",
        disconnected: "Кабель HDMI отключён",
        no_signal: "Нет сигнала HDMI",
        standby: "Телевизор в режиме ожидания",
        other_input: "На телевизоре выбран другой источник",
        no_reply: "Телевизор не отвечает по HDMI-CEC",
        cec_on: "Макс выводит изображение на телевизор",
        signal: "Сигнал HDMI активен, питание ТВ не подтверждено"
      };
      const label = states[display.reason] || (display.active ? "HDMI активен" : "Экран не активен");
      if (tvStatus.textContent !== label) tvStatus.textContent = label;
      tvStatus.hidden = false;
    }
    if (d?.audio && $("routeNow")) {
      const current = {speakers:"колонка", headphones:"джек 3,5 мм", hdmi:"телевизор по HDMI", both:"вместе"};
      const label = current[d.audio.effectiveRoute];
      $("routeNow").textContent = d.audio.hdmiRouteState === "error" ? "Не удалось переключить HDMI" :
        d.audio.hdmiRouteState === "pending" ? "Переключение звука…" : label ? "Сейчас играет " + label : "";
    }
    if (d && d.zigbee) applyZigbeeState(d.zigbee);
  }

  function sectionForControlId(id) {
    if (id.startsWith("ring")) return "ledRing";
    if (id.startsWith("scr") || id === "clockStyle" || id === "visualizerStyle" || id === "autoMusicVisualizer") return "ledScreen";
    if (id.startsWith("night")) return "night";
    if (id === "eqPreset" || id === "bassBoost" || id === "micSensitivity" || id === "captureMode" || id === "aecEnable" || id === "nsEnable" || id === "pdmGain" || id === "pdmFilter" || id === "startupVolume" || id === "startupMaxVolume" || id === "alarmVolume" || id === "timerVolume" || id === "assistantVolume") return "audio";
    if (id === "locCity") return "location";
    if (id.startsWith("act") || id.startsWith("remote") || id.startsWith("rotary")) return "input";
    if (id.startsWith("ast")) return "assistant";
    if (id.startsWith("wyo")) return "wyoming";
    if (id.startsWith("ota")) return "ota";
    return null;
  }

  // Bind ring mode & route buttons
  document.querySelectorAll("#ringModes .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#ringModes .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      scheduleConfigPush("ledRing");
    });
  });
  document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#audioRoutes .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      scheduleConfigPush("audio");
    });
  });

  // Live slider labels + immediate config sync
  [
    ["ringBrightness", "lblBrightness", "%"],
    ["ringMinAuto", "lblMinAuto", "%"],
    ["ringMaxAuto", "lblMaxAuto", "%"],
    ["ringSpeed", "lblSpeed", ""],
    ["scrBri", "lblScrBri", ""],
    ["scrSpeed", "lblScrSpeed", ""]
  ].forEach(([id, lbl, suffix]) => {
    const el = $(id);
    if (!el) return;
    el.addEventListener("input", () => {
      if ($(lbl)) $(lbl).textContent = el.value + (suffix || "");
      scheduleConfigPush(sectionForControlId(id));
    });
  });

  let ampVolSeq = 0;
  function pushAmpVolumePatch(field, value) {
    const seq = ++ampVolSeq;
    ampVolPendingUntil = Date.now() + 800;
    clearTimeout(ampVolTimers[field]);
    ampVolTimers[field] = setTimeout(async () => {
      delete ampVolTimers[field];
      try {
        const next = await api("/api/config", "POST", { audio: { [field]: value } });
        if (seq === ampVolSeq) ampVolPendingUntil = 0;
        applyTelemetry(next, false);
      } catch (e) {
        if (seq === ampVolSeq) ampVolPendingUntil = 0;
        showToast("Ошибка баланса: " + e.message, true);
      }
    }, 90);
  }
  [
    ["wooferVol", "lblWooferVol", "wooferTrim"],
    ["tweetersVol", "lblTweetersVol", "tweetersTrim"],
    ["hpVol", "lblHpVol", "headphoneTrim"]
  ].forEach(([id, lbl, field]) => {
    const el = $(id);
    if (!el) return;
    el.addEventListener("input", () => {
      const val = parseInt(el.value, 10) || 0;
      if ($(lbl)) $(lbl).textContent = formatTrimLabel(val);
      pushAmpVolumePatch(field, val);
    });
  });

  function renderVolume(pct) {
    const muted = pct === 0;
    const label = pct + "%";
    for (const id of ["sysVol","dashVol","volQuick"]) {
      if (+$(id).value !== pct) $(id).value = pct;
    }
    for (const id of ["lblSysVol","dashPercent","volReadout"]) $(id).textContent = label;
    $("badgeVol").textContent = "Громкость: " + label;
    $("badgeVol").disabled = $("dashPercent").disabled = false;
    $("badgeVol").classList.toggle("btn-danger",muted);
    $("dashPercent").classList.toggle("is-muted",muted);
    $("dashPercent").setAttribute("aria-label","Изменить громкость, " + label);
    $("dashVol").setAttribute("aria-valuetext",label);
    $("dashVol").parentElement.style.setProperty("--volume",label);
    $("dashMute").disabled = false;
    $("dashMute").setAttribute("aria-pressed",String(muted));
    $("dashMute").setAttribute("aria-label",muted ? "Вернуть звук на " + lastAudible + "%" : "Выключить звук");
    $("dashMuteLabel").textContent = muted ? "Вернуть звук" : "Без звука";
    $("volQuick").setAttribute("aria-valuetext",label);
    $("volQuick").parentElement.style.setProperty("--level",pct / 100);
    $("volSilence").classList.toggle("btn-danger",muted);
    $("volSilence").setAttribute("aria-pressed",String(muted));
    $("volSilence").textContent = muted ? "Вернуть звук · " + lastAudible + "%" : "Без звука";
  }

  function rememberAudible(pct) {
    if (pct > 0 && pct !== lastAudible) {
      lastAudible = pct;
      try { localStorage.setItem("os_last_audible",String(pct)); } catch {}
    }
  }
  function confirmVolume(pct) {
    appliedVolume = Math.max(0,Math.min(100,Math.round(pct)));
    rememberAudible(appliedVolume);
    renderVolume(appliedVolume);
  }

  // Keep only the newest unsent value. Older replies must not move any slider.
  async function sendVolume() {
    volTimer = null;
    if (volumeSending || desiredVolume === null) return;
    const target = desiredVolume;
    desiredVolume = null;
    volumeSending = true;
    try {
      const result = await api("/api/audio/volume","POST",{percent:target});
      if (desiredVolume === null) {
        confirmVolume(Number.isFinite(result.volumePercent) ? result.volumePercent : target);
        $("volError").hidden = true;
      }
    } catch (e) {
      if (desiredVolume === null) {
        if (appliedVolume !== null) renderVolume(appliedVolume);
        if ($("volumeDialog").open) {
          $("volError").textContent = "Не удалось изменить громкость. Повторите попытку.";
          $("volError").hidden = false;
        } else showToast("Ошибка громкости: " + e.message,true);
      }
    } finally {
      volumeSending = false;
      if (desiredVolume !== null && !volTimer) sendVolume();
    }
  }
  function pushSystemVolume(pct, immediate = false) {
    if (!Number.isFinite(pct)) return;
    desiredVolume = Math.max(0,Math.min(100,Math.round(pct)));
    renderVolume(desiredVolume);
    clearTimeout(volTimer);
    volTimer = null;
    if (immediate) sendVolume();
    else volTimer = setTimeout(sendVolume,80);
  }
  const volDialog = $("volumeDialog");
  function openVolume() {
    $("volError").hidden = true;
    if (volDialog.showModal) volDialog.showModal();
    else volDialog.setAttribute("open","");
    $("volQuick").focus({preventScroll:true});
  }
  function closeVolume() {
    if (volDialog.close) volDialog.close();
    else volDialog.removeAttribute("open");
  }
  $("badgeVol").onclick = $("dashPercent").onclick = openVolume;
  $("volClose").onclick = closeVolume;
  volDialog.addEventListener("click",e => { if (e.target === volDialog) closeVolume(); });
  $("volQuick").oninput = e => pushSystemVolume(+e.target.value);
  $("volSilence").onclick = () => {
    const current = +$("volQuick").value;
    rememberAudible(current);
    pushSystemVolume(current > 0 ? 0 : lastAudible,true);
  };
  if ($("sysVol")) $("sysVol").addEventListener("input", () => pushSystemVolume(parseInt($("sysVol").value, 10) || 0));
  if ($("btnVolDown")) $("btnVolDown").addEventListener("click", () => pushSystemVolume((parseInt($("sysVol")?.value ?? "50", 10) || 0) - 5));
  if ($("btnVolUp")) $("btnVolUp").addEventListener("click", () => pushSystemVolume((parseInt($("sysVol")?.value ?? "50", 10) || 0) + 5));

  function pushEqDebounced() {
    clearTimeout(eqPushTimer);
    eqPushTimer = setTimeout(async () => {
      eqPushTimer = null;
      try {
        await api("/api/audio/eq", "POST", {
          preset: $("eqPreset")?.value || "custom",
          bands: currentEqBands,
          bassBoost: parseInt($("bassBoost")?.value || "20", 10)
        });
      } catch (e) {
        showToast("Ошибка EQ: " + e.message, true);
      }
    }, 120);
  }

  function renderEqCurve() {
    const svg = $("eqCurveSvg");
    if (!svg) return;
    svg.innerHTML = "";

    const zeroLine = document.createElementNS("http://www.w3.org/2000/svg", "line");
    zeroLine.setAttribute("x1", "10");
    zeroLine.setAttribute("y1", "45");
    zeroLine.setAttribute("x2", "310");
    zeroLine.setAttribute("y2", "45");
    zeroLine.setAttribute("stroke", "rgba(255,255,255,0.15)");
    zeroLine.setAttribute("stroke-dasharray", "3 3");
    svg.appendChild(zeroLine);

    const pts = [];
    const n = currentEqBands.length;
    for (let i = 0; i < n; i++) {
      const x = 20 + i * (280 / (n - 1));
      const gain = Math.max(-12, Math.min(12, currentEqBands[i] || 0));
      const y = 45 - (gain / 12) * 36;
      pts.push({ x, y });
    }

    if (pts.length === 0) return;

    let d = `M ${pts[0].x} ${pts[0].y}`;
    for (let i = 0; i < pts.length - 1; i++) {
      const p0 = pts[i];
      const p1 = pts[i + 1];
      const mx = (p0.x + p1.x) / 2;
      d += ` C ${mx} ${p0.y}, ${mx} ${p1.y}, ${p1.x} ${p1.y}`;
    }

    const areaD = `${d} L ${pts[pts.length - 1].x} 90 L ${pts[0].x} 90 Z`;
    const areaPath = document.createElementNS("http://www.w3.org/2000/svg", "path");
    areaPath.setAttribute("d", areaD);
    areaPath.setAttribute("fill", "rgba(0, 212, 255, 0.12)");
    svg.appendChild(areaPath);

    const linePath = document.createElementNS("http://www.w3.org/2000/svg", "path");
    linePath.setAttribute("d", d);
    linePath.setAttribute("fill", "none");
    linePath.setAttribute("stroke", "#00d4ff");
    linePath.setAttribute("stroke-width", "2.2");
    linePath.setAttribute("stroke-linecap", "round");
    svg.appendChild(linePath);

    for (let i = 0; i < pts.length; i++) {
      const dot = document.createElementNS("http://www.w3.org/2000/svg", "circle");
      dot.setAttribute("cx", pts[i].x.toFixed(1));
      dot.setAttribute("cy", pts[i].y.toFixed(1));
      dot.setAttribute("r", "3.5");
      dot.setAttribute("fill", "#38bdf8");
      svg.appendChild(dot);
    }
  }

  function updateEqSliders() {
    for (let i = 0; i < 10; i++) {
      const slider = $(`eqSlider_${i}`);
      const lbl = $(`lblEqVal_${i}`);
      const val = (currentEqBands[i] !== undefined ? currentEqBands[i] : 0).toFixed(1);
      if (slider && document.activeElement !== slider) slider.value = val;
      if (lbl) lbl.textContent = (val > 0 ? `+${val}` : val) + " dB";
    }
  }

  function init10BandEq() {
    const row = $("eqSlidersRow");
    if (!row) return;
    row.innerHTML = "";
    for (let i = 0; i < 10; i++) {
      const col = document.createElement("div");
      col.className = "eq-col";

      const val = (currentEqBands[i] || 0).toFixed(1);
      const valSpan = document.createElement("span");
      valSpan.className = "eq-val";
      valSpan.id = `lblEqVal_${i}`;
      valSpan.textContent = (val > 0 ? `+${val}` : val) + " dB";

      const input = document.createElement("input");
      input.type = "range";
      input.id = `eqSlider_${i}`;
      input.min = "-12";
      input.max = "12";
      input.step = "0.5";
      input.value = val;

      input.addEventListener("input", () => {
        const num = parseFloat(input.value) || 0;
        currentEqBands[i] = num;
        valSpan.textContent = (num > 0 ? `+${num.toFixed(1)}` : num.toFixed(1)) + " dB";
        if ($("eqPreset")) $("eqPreset").value = "custom";
        renderEqCurve();
        pushEqDebounced();
      });

      const wrap = document.createElement("div");
      wrap.className = "eq-slider-wrap";
      wrap.appendChild(input);

      const lblSpan = document.createElement("span");
      lblSpan.className = "eq-lbl";
      lblSpan.textContent = ISO_LABELS[i];

      col.appendChild(valSpan);
      col.appendChild(wrap);
      col.appendChild(lblSpan);
      row.appendChild(col);
    }
    renderEqCurve();

    if ($("eqPreset")) {
      $("eqPreset").addEventListener("change", async () => {
        const p = $("eqPreset").value;
        if (p === "custom") {
          pushEqDebounced();
          return;
        }
        clearTimeout(eqPushTimer);
        eqPushTimer = null;
        try {
          const res = await api("/api/audio/eq", "POST", { preset: p });
          if (Array.isArray(res?.eqBands) && res.eqBands.length >= 10) {
            currentEqBands = res.eqBands.slice(0, 10);
            updateEqSliders();
            renderEqCurve();
          } else if (EQ_PRESETS[p]) {
            currentEqBands = EQ_PRESETS[p].slice();
            updateEqSliders();
            renderEqCurve();
          }
          if (typeof res?.bassBoost === "number" && $("bassBoost")) {
            $("bassBoost").value = String(res.bassBoost);
            if ($("lblBassBoost")) $("lblBassBoost").textContent = `${res.bassBoost}%`;
          }
        } catch (e) {
          showToast("Ошибка эквалайзера: " + e.message, true);
        }
      });
    }

    if ($("bassBoost")) {
      $("bassBoost").addEventListener("input", () => {
        const b = parseInt($("bassBoost").value, 10) || 0;
        if ($("lblBassBoost")) $("lblBassBoost").textContent = `${b}%`;
        pushEqDebounced();
      });
    }

    if ($("btnResetEq")) {
      $("btnResetEq").addEventListener("click", () => {
        currentEqBands = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
        if ($("eqPreset")) $("eqPreset").value = "flat";
        updateEqSliders();
        renderEqCurve();
        pushEqDebounced();
        showToast("Эквалайзер сброшен в 0 дБ");
      });
    }
  }

  function renderMemoryNotes() {
    const box = $("aliceMemoryBox");
    if (!box) return;
    box.innerHTML = "";
    if (!currentMemoryNotes || currentMemoryNotes.length === 0) {
      box.innerHTML = '<div class="hint">Заметок пока нет. Добавьте ниже или скажите Алисе голосом «Запомни...»</div>';
      return;
    }
    currentMemoryNotes.forEach((note, idx) => {
      const item = document.createElement("div");
      item.className = "memory-note-item";
      const text = document.createElement("span");
      text.className = "memory-note-text";
      text.textContent = note;
      const btnDel = document.createElement("button");
      btnDel.className = "memory-note-del";
      btnDel.setAttribute("aria-label", "Удалить");
      btnDel.replaceChildren(createSpriteImg("close", "sp-ico sp-ico-btn"));
      btnDel.title = "Удалить";
      btnDel.addEventListener("click", () => {
        currentMemoryNotes.splice(idx, 1);
        renderMemoryNotes();
        scheduleConfigPush("assistant");
      });
      item.appendChild(text);
      item.appendChild(btnDel);
      box.appendChild(item);
    });
  }

  function initAliceMemoryAndLocation() {
    if ($("btnAddMemoryNote")) {
      $("btnAddMemoryNote").addEventListener("click", () => {
        const inp = $("newMemoryNote");
        if (!inp) return;
        const val = inp.value.trim();
        if (!val) return;
        if (currentMemoryNotes.length >= 25) return showToast("В профиле уже 25 заметок",true);
        if (new TextEncoder().encode(val).length > 240) return showToast("Сократите заметку до 240 байт",true);
        if (currentMemoryNotes.includes(val)) return showToast("Эта заметка уже есть");
        currentMemoryNotes.push(val);
        inp.value = "";
        renderMemoryNotes();
        scheduleConfigPush("assistant");
        showToast("Заметка добавлена");
      });
    }

    if ($("btnDetectLocation")) {
      $("btnDetectLocation").addEventListener("click", async () => {
        try {
          showToast("Определение местоположения по IP...");
          const res = await api("/api/location/detect", "POST", {});
          if ($("locCity")) {
            $("locCity").value = "";
            $("locCity").placeholder = res.city ? `Автоматически: ${res.city}` : "Автоопределение по IP...";
          }
          if (res.city) {
            showToast(`Определено: ${res.city} (${res.country})`);
          } else {
            showToast("Город не удалось определить", true);
          }
        } catch (e) {
          showToast("Ошибка геолокации: " + e.message, true);
        }
      });
    }

    if ($("btnTestWeather")) {
      $("btnTestWeather").addEventListener("click", async () => {
        try {
          const res = await api("/api/weather");
          const el = $("weatherTestResult");
          if (res && res.ok) {
            const cur = res.current || {};
            const desc = `${cur.tempC ?? cur.tempNum ?? "?"}°C, ${cur.condition || "Ясно"} (${res.city || ""})`;
            if (el) setSpriteText(el, "thermometer", desc);
            showToast(desc, false, "thermometer");
          } else {
            if (el) el.textContent = "Погода недоступна";
            showToast("Погода недоступна", true);
          }
        } catch (e) {
          showToast("Ошибка погоды: " + e.message, true);
        }
      });
    }

    if ($("micSensitivity")) {
      $("micSensitivity").addEventListener("input", () => {
        const val = parseInt($("micSensitivity").value, 10) || 85;
        if ($("lblMicSens")) $("lblMicSens").textContent = `${val}%`;
        if ($("soundMicSensitivity")) $("soundMicSensitivity").value = String(val);
        if ($("lblSoundMicSens")) $("lblSoundMicSens").textContent = `${val}%`;
        scheduleConfigPush("audio");
      });
    }
    if ($("soundMicSensitivity")) {
      $("soundMicSensitivity").addEventListener("input", () => {
        const val = parseInt($("soundMicSensitivity").value, 10) || 85;
        if ($("lblSoundMicSens")) $("lblSoundMicSens").textContent = `${val}%`;
        if ($("micSensitivity")) $("micSensitivity").value = String(val);
        if ($("lblMicSens")) $("lblMicSens").textContent = `${val}%`;
        scheduleConfigPush("audio");
      });
    }
    if ($("nsEnable") && $("soundNsEnable")) {
      $("nsEnable").addEventListener("change", () => { $("soundNsEnable").checked = $("nsEnable").checked; });
      $("soundNsEnable").addEventListener("change", () => {
        $("nsEnable").checked = $("soundNsEnable").checked;
        scheduleConfigPush("audio");
      });
    }
    if ($("aecEnable") && $("soundAecEnable")) {
      $("aecEnable").addEventListener("change", () => { $("soundAecEnable").checked = $("aecEnable").checked; });
      $("soundAecEnable").addEventListener("change", () => {
        $("aecEnable").checked = $("soundAecEnable").checked;
        scheduleConfigPush("audio");
      });
    }
    if ($("btnGoMicSettings")) {
      $("btnGoMicSettings").addEventListener("click", () => {
        if (typeof window.revealSetting === "function") window.revealSetting("micSensitivity");
      });
    }
    if ($("alarmVolume")) {
      $("alarmVolume").addEventListener("input", () => {
        const val = Math.max(0, Math.min(100, parseInt($("alarmVolume").value, 10) || 0));
        if ($("lblAlarmVolume")) $("lblAlarmVolume").textContent = val > 0 ? `${val}%` : "Общая";
        scheduleConfigPush("audio");
      });
    }
    if ($("timerVolume")) {
      $("timerVolume").addEventListener("input", () => {
        const val = Math.max(0, Math.min(100, parseInt($("timerVolume").value, 10) || 0));
        if ($("lblTimerVolume")) $("lblTimerVolume").textContent = val > 0 ? `${val}%` : "Общая";
        scheduleConfigPush("audio");
      });
    }
    if ($("assistantVolume")) {
      $("assistantVolume").addEventListener("input", () => {
        const val = Math.max(0, Math.min(100, parseInt($("assistantVolume").value, 10) || 0));
        if ($("lblAssistantVolume")) $("lblAssistantVolume").textContent = val > 0 ? `${val}%` : "Общая";
        scheduleConfigPush("audio");
      });
    }
    if ($("scrAutoBriSens")) {
      $("scrAutoBriSens").addEventListener("input", () => {
        const val = Math.max(25, Math.min(300, parseInt($("scrAutoBriSens").value, 10) || 100));
        if ($("lblScrAutoBriSens")) $("lblScrAutoBriSens").textContent = `${val}%`;
        scheduleConfigPush("ledScreen");
      });
    }
    if ($("astVoiceVolStep")) {
      $("astVoiceVolStep").addEventListener("input", () => {
        const val = Math.max(1, Math.min(30, parseInt($("astVoiceVolStep").value, 10) || 10));
        if ($("lblAstVoiceVolStep")) $("lblAstVoiceVolStep").textContent = `${val}%`;
        scheduleConfigPush("assistant");
      });
    }
  }

  [
    "ringColor", "ringSecColor", "ringAutoBrightness",
    "scrFace", "scrBackground", "scrGlitches", "scrEmotions", "scrEffects",
    "scrMode", "scrText", "scrColor", "scrAutoBri", "scrAutoBriSens", "scrSleepClock", "scrTimerCountdown", "scrDisableReplyMarquee", "clockStyle", "visualizerStyle", "autoMusicVisualizer",
    "nightEnabled", "nightStart", "nightEnd", "nightLight", "nightVolume",
    "captureMode", "aecEnable", "nsEnable", "pdmGain", "pdmFilter", "startupVolume", "startupMaxVolume", "alarmVolume", "timerVolume", "assistantVolume", "actShort", "actLong", "remoteShort", "remoteLong", "remoteDouble",
    "remoteLeftLong", "remoteRightLong", "remoteBackLong", "remotePlayDouble",
    "rotaryInvert", "rotaryStep", "locCity",
    "astEnabled", "astMode", "astRouting", "astPcAddress", "astPcModel", "astOauthRealtimeModel", "astOauthVoice", "astOauthModel", "astOauthProxy", "astVoice", "astModel", "astAgentOrchestrator", "astAgentModel",
    "astProxyHost", "astOpenAiModel", "astOpenAiTranscription", "astOpenAiProxyHost",
    "astPrompt", "astWakeEn", "astQuickMusic", "astQuickLight", "astVoiceVolStep", "astWakeGuard", "astGigaEzhEn", "astGigaEzhThr", "astGigaAmAsrEn", "astChime", "astSearch", "astEchoGuard", "astQuietWhisper", "astSpeakerRecognition",
    "astFastRealtimeFollowup", "astFollowUp", "astMaxSess", "otaAutoCheck", "otaSyncBootanim", "otaRepo", "otaBranch"
  ].forEach((id) => {
    if ($(id)) $(id).addEventListener("change", () => scheduleConfigPush(sectionForControlId(id)));
  });
  if ($("astGigaEzhThr")) {
    $("astGigaEzhThr").addEventListener("input", () => {
      if ($("lblAstGigaEzhThr")) $("lblAstGigaEzhThr").textContent = Number($("astGigaEzhThr").value || 0.52).toFixed(2);
    });
  }
  if ($("astGigaEzhEn")) {
    $("astGigaEzhEn").addEventListener("change", () => {
      if ($("astGigaEzhThrRow")) $("astGigaEzhThrRow").style.display = $("astGigaEzhEn").checked ? "" : "none";
    });
  }
  let gigaAmPollTimer = 0;
  async function refreshGigaAmAsrStatus() {
    if (isMidi) return;
    const stEl = $("astGigaAmAsrStats");
    const btn = $("btnDownloadGigaAmAsr");
    if (!stEl) return;
    try {
      const r = await api("/api/assistant/gigaedge/status");
      const a = r?.asr || {};
      if (a.downloading) {
        stEl.textContent = a.downloadText || `Загрузка модели… ${Number(a.downloadPct || 0)}%`;
        if (btn) { btn.hidden = true; btn.disabled = true; }
        clearTimeout(gigaAmPollTimer);
        gigaAmPollTimer = setTimeout(refreshGigaAmAsrStatus, 1500);
        return;
      }
      if (a.available) {
        if (btn) btn.hidden = true;
        if (a.loaded) {
          stEl.textContent = `Активна · ${Number(a.lastMs || 0).toFixed(0)} мс · RTF ${Number(a.lastRtf || 0).toFixed(2)} · вызовов: ${a.calls || 0}`;
        } else {
          stEl.textContent = "Модель установлена (загружается автоматически при первом голосовом запросе).";
        }
      } else {
        stEl.textContent = a.downloadError
          ? `Ошибка загрузки: ${a.downloadError} (пока работает резервный облачный STT)`
          : "Модель не скачана — пока работает резервный облачный STT.";
        if (btn) { btn.hidden = false; btn.disabled = false; }
      }
    } catch {}
  }
  if ($("btnDownloadGigaAmAsr")) {
    $("btnDownloadGigaAmAsr").addEventListener("click", async () => {
      const btn = $("btnDownloadGigaAmAsr");
      btn.disabled = true;
      try {
        await api("/api/assistant/gigaedge/asr/download", "POST", {});
        showToast("Загрузка GigaAM v4 запущена (~237 МБ)");
        refreshGigaAmAsrStatus();
      } catch (e) {
        btn.disabled = false;
        showToast("GigaAM v4: " + e.message, true);
      }
    });
  }

  function updateVoiceBargeInHint() {
    const hints = {
      full: "Прерывание при обнаружении речи. Риск остановки из-за эха. Команды: «стоп», «замолчи», «хватит».",
      commands: "Команды остановки: «стоп», «замолчи», «хватит». Перебивание словом «Алиса» пока ненадёжно.",
      off: "Голосовые прерывания отключены, включая команды остановки и обращение по имени во время ответа."
    };
    if ($("astVoiceBargeInHint")) {
      $("astVoiceBargeInHint").textContent = hints[$("astVoiceBargeIn")?.value] || hints.commands;
    }
  }
  if ($("astVoiceBargeIn")) {
    $("astVoiceBargeIn").addEventListener("change", () => {
      updateVoiceBargeInHint();
      scheduleConfigPush("assistant");
    });
    updateVoiceBargeInHint();
  }

  if ($("astMode")) {
    $("astMode").addEventListener("change", () => {
      const mode = uiProviderMode();
      const pid = providerOf({ mode });
      if ($("wizProvider") && $("wizProvider").value !== pid) $("wizProvider").value = pid;
      wizBannerSig = "";
      applyProviderFields(mode);
      if (state) syncWizardTelemetry(state, false);
    });
  }
  if ($("astOpenAiModel")) {
    $("astOpenAiModel").addEventListener("change", () => {
      if ($("astModel") && $("astOpenAiModel").value) $("astModel").value = $("astOpenAiModel").value;
    });
  }
  if ($("astModel")) {
    $("astModel").addEventListener("change", () => {
      if (providerOf({ mode: uiProviderMode() }) !== "openai") return;
      fillModelSelect($("astOpenAiModel"), providerEntry("openai").models, $("astModel").value.trim());
    });
  }

  init10BandEq();
  initAliceMemoryAndLocation();
  setInterval(renderStationTimeWidget, 1000);
  async function applyTimezoneSelection(choice, selectEl) {
    if (!choice) return;
    if (selectEl) selectEl.disabled = true;
    try {
      const payload = choice === "auto"
        ? { autoTimeZone: true }
        : { timeZone: choice, manual: true };
      const res = await api("/api/system/time/sync", "POST", payload);
      if (res?.time) applyStationTimeMeta(res.time);
      if (res?.ok === false) throw new Error(res.error || "Не удалось применить часовой пояс");
      if (choice === "auto") {
        const tzLabel = res?.time?.tz ? ` (${res.time.tz})` : "";
        showToast(`Часовой пояс: авто по IP${tzLabel}`);
      } else {
        const label = selectEl?.selectedOptions?.[0]?.textContent || res?.time?.tz || choice;
        showToast(`Часовой пояс: ${label}`);
      }
    } catch (e) {
      showToast("Ошибка часового пояса: " + e.message, true);
      syncTimezoneControls();
    } finally {
      if (selectEl) selectEl.disabled = false;
    }
  }
  async function syncBrowserTimezone(btn) {
    if (btn) btn.disabled = true;
    try {
      let tz = "";
      try { tz = Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch {}
      const res = await api("/api/system/time/sync", "POST", { epochMs: Date.now(), timeZone: tz, useBrowser: true, manual: true });
      if (res?.time) applyStationTimeMeta(res.time);
      if (res?.ok === false) throw new Error(res.error || "Не удалось синхронизировать время и часовой пояс");
      const tzOut = res?.time?.tz || tz;
      showToast(tzOut ? `Время и пояс взяты с устройства (${tzOut})` : "Время и часовой пояс взяты с вашего устройства");
    } catch (e) {
      showToast("Ошибка времени: " + e.message, true);
    } finally {
      if (btn) btn.disabled = false;
    }
  }
  if ($("btnSyncTimeNtp")) {
    $("btnSyncTimeNtp").addEventListener("click", () => {
      api("/api/system/time/sync", "POST", { ntp: true })
        .then((res) => {
          if (res?.time) applyStationTimeMeta(res.time);
          const ok = res?.ok !== false && !!res?.time?.synced;
          showToast(ok ? `Время синхронизировано (${res.time.localTime})` : (res?.error || "Не удалось связаться с NTP"), !ok);
        })
        .catch((e) => showToast("Ошибка времени: " + e.message, true));
    });
  }
  if ($("btnSyncTimeBrowser")) {
    $("btnSyncTimeBrowser").addEventListener("click", () => syncBrowserTimezone($("btnSyncTimeBrowser")));
  }
  if ($("btnWizTzBrowser")) {
    $("btnWizTzBrowser").addEventListener("click", () => syncBrowserTimezone($("btnWizTzBrowser")));
  }
  ["wizTimezone", "sysTimezone"].forEach((id) => {
    const el = $(id);
    if (el) el.addEventListener("change", () => applyTimezoneSelection(el.value, el));
  });
  $("astRouting").addEventListener("change", () => {
    if ($("astMode") && $("astMode").value !== "gemini") {
      $("astMode").value = "gemini";
      if ($("wizProvider") && $("wizProvider").value !== "gemini") $("wizProvider").value = "gemini";
      wizBannerSig = "";
    }
    showRouting();
    applyProviderFields(uiProviderMode());
    if (state) {
      applyAliceBanner(state.assistant?.state || "idle", state.assistant, Object.assign({}, state.config?.assistant || {}, {
        mode: uiProviderMode(),
        routing: $("astRouting").value
      }));
      syncWizardTelemetry(state, false);
    }
  });
  if ($("astVoice")) {
    $("astVoice").addEventListener("change", () => {
      if (isChatGptOAuthActive() && $("astOauthVoice") && $("astVoice").value) {
        $("astOauthVoice").value = $("astVoice").value;
      }
    });
  }
  if ($("astOauthVoice")) {
    $("astOauthVoice").addEventListener("change", () => {
      if (isChatGptOAuthActive() && $("astVoice") && $("astOauthVoice").value) {
        $("astVoice").value = $("astOauthVoice").value;
      }
    });
  }
  for (const id of ["astCloudProvider","astCloudWorkspace","astCloudBaseUrl","astCloudModel","astCloudKey","astDeepSeekVoice"]) {
    const el = $(id);
    if (!el) continue;
    el.addEventListener("input", () => {
      cloudEditing = true;
      if (id === "astCloudProvider" || id === "astCloudWorkspace") $("astCloudKey").value = "";
      if (id === "astCloudProvider") fillCloudProvider(state?.config?.assistant || {}, $("astCloudProvider").value);
      showCloudProvider();
    });
  }
  document.querySelectorAll("#astCloudPresetGrid [data-cprov]").forEach((btn) => {
    btn.addEventListener("click", () => selectCloudProviderUI(btn.dataset.cprov));
  });
  if ($("btnAstCloudModels")) $("btnAstCloudModels").onclick = () => fetchCloudModelsList();
  if ($("btnAstCloudAddPreset")) $("btnAstCloudAddPreset").onclick = () => addCustomCloudPreset();
  $("astCloudSave").onclick = () => saveCloud(false);
  $("astCloudClear").onclick = () => saveCloud(true);
  function switchToChatGptOAuthFromHint() {
    if ($("astMode") && $("astMode").value !== "gemini") {
      $("astMode").value = "gemini";
      if ($("wizProvider")) $("wizProvider").value = "gemini";
      applyProviderFields("gemini");
    }
    if ($("astRouting")) {
      $("astRouting").value = "chatgpt_oauth";
      $("astRouting").dispatchEvent(new Event("change"));
    }
    scheduleConfigPush("assistant");
    const target = $("astChatGptOAuthFields") || $("assistantRoute");
    window.stationUi?.reveal(target);
    let fold = target?.closest?.("details");
    while (fold) {
      fold.open = true;
      fold = fold.parentElement?.closest?.("details");
    }
    if (target && typeof target.scrollIntoView === "function") {
      target.scrollIntoView({ behavior: "smooth", block: "center" });
    }
    showToast("Включён режим ChatGPT по подписке (OAuth) — нажмите «Войти через ChatGPT»");
  }
  if ($("btnCloudToChatGptOAuth")) $("btnCloudToChatGptOAuth").onclick = switchToChatGptOAuthFromHint;
  if ($("btnModeToChatGptOAuth")) $("btnModeToChatGptOAuth").onclick = switchToChatGptOAuthFromHint;
  if ($("btnCgOauthLogin")) {
    $("btnCgOauthLogin").onclick = async () => {
      const btn = $("btnCgOauthLogin");
      btn.disabled = true;
      stopCgOauthPoll();
      try {
        const proxy = $("astOauthProxy")?.value.trim() || "smart-auto";
        const res = await api("/api/assistant/chatgpt_oauth/start", "POST", { proxy });
        renderChatGptOAuth({
          loggedIn: !!state?.assistant?.chatgptOAuth?.loggedIn,
          pending: true,
          userCode: res.userCode || "",
          verificationUrl: res.verificationUrl || "https://auth.openai.com/codex/device",
          error: ""
        });
        showToast("Откройте ссылку и введите код " + (res.userCode || ""));
      } catch (e) {
        btn.disabled = false;
        showToast("Ошибка запуска входа ChatGPT: " + e.message, true);
      }
    };
  }
  if ($("btnCgOauthCopy")) {
    $("btnCgOauthCopy").onclick = async () => {
      const code = $("cgOauthCode")?.textContent?.trim() || "";
      if (!code) return;
      const copied = await copyTextSafe(code);
      showToast(copied ? ("Код скопирован: " + code) : ("Скопируйте код вручную: " + code), !copied);
    };
  }
  if ($("btnCgOauthCancel")) {
    $("btnCgOauthCancel").onclick = async () => {
      stopCgOauthPoll();
      try {
        const cur = await api("/api/assistant/chatgpt_oauth/cancel", "POST", {});
        renderChatGptOAuth(cur);
        showToast("Авторизация ChatGPT отменена");
      } catch (e) {
        showToast("Ошибка отмены: " + e.message, true);
      }
    };
  }
  if ($("btnCgOauthLogout")) {
    $("btnCgOauthLogout").onclick = async () => {
      if (!confirm("Выйти из аккаунта ChatGPT на станции?")) return;
      stopCgOauthPoll();
      try {
        const cur = await api("/api/assistant/chatgpt_oauth/logout", "POST", {});
        renderChatGptOAuth(cur);
        showToast("Выход из ChatGPT выполнен");
        refreshStatus().catch(() => {});
      } catch (e) {
        showToast("Ошибка выхода: " + e.message, true);
      }
    };
  }
  $("listenerPick").onchange = e => changeListener("select",e.target.value);
  $("listenerAdd").onclick = () => changeListener("create",prompt("Имя нового профиля")?.trim());
  $("clearMemoryNotes").onclick = () => {
    if (!currentMemoryNotes.length || !confirm("Удалить все заметки текущего профиля?")) return;
    currentMemoryNotes = [];
    renderMemoryNotes();
    scheduleConfigPush("assistant");
  };

  if ($("btnSaveAll")) $("btnSaveAll").addEventListener("click", () => pushConfig(true));
  if ($("btnSaveAlice")) $("btnSaveAlice").addEventListener("click", () => pushConfig(true));
  function renderAgentBanner(agent, text, step, maxSteps, model, running) {
    const box = $("agentLiveBanner");
    const lbl = $("agentLiveText");
    if (!box || !lbl) return;
    box.hidden = !running;
    if (!running) { lbl.textContent = ""; return; }
    const stepStr = maxSteps > 0 ? ` [${step}/${maxSteps}]` : "";
    const mdlStr = model ? ` · ${model}` : "";
    lbl.textContent = `Агент ${agent}${stepStr}${mdlStr}: ${text}`;
  }
  if ($("btnStopAgent")) {
    $("btnStopAgent").addEventListener("click", async () => {
      try {
        await api("/api/assistant/agents/stop", "POST", {});
        renderAgentBanner("", "", 0, 0, "", false);
        showToast("Останавливаю агента...");
      } catch (e) {
        showToast("Не удалось остановить агента", true);
      }
    });
  }

  if ($("astAgentMode")) {
    $("astAgentMode").addEventListener("change", async () => {
      const enabled = $("astAgentMode").checked;
      try {
        const res = await api("/api/assistant/agent_mode", "POST", { enabled });
        if (state && state.config && state.config.assistant) state.config.assistant.agentMode = !!res.agentMode;
        if (state && state.assistant) state.assistant.agentMode = !!res.agentMode;
        applyAliceBanner(state?.assistant?.state || "idle", state?.assistant, state?.config?.assistant);
        showToast(res.agentMode
          ? "Режим Агента включён — Алиса может выполнять ADB и системные команды"
          : "Режим Агента выключен");
      } catch (e) {
        $("astAgentMode").checked = !enabled;
        showToast("Не удалось переключить Режим Агента: " + (e?.message || e), true);
      }
    });
  }
  if ($("btnSaveSmartHome")) $("btnSaveSmartHome").addEventListener("click", () => pushConfig(true));

  if ($("btnToggleKeyVis")) {
    $("btnToggleKeyVis").addEventListener("click", () => {
      const inp = $("astApiKey");
      if (!inp) return;
      const show = inp.type === "password";
      inp.type = show ? "text" : "password";
      $("btnToggleKeyVis").textContent = show ? "Скрыть" : "Показать";
    });
  }
  if ($("btnClearGeminiFallbackKeys")) {
    $("btnClearGeminiFallbackKeys").addEventListener("click", async () => {
      try {
        const next = await api("/api/config", "POST", { assistant: { clearGeminiFallbackKeys: true } });
        if ($("astGeminiFallbackKeys")) $("astGeminiFallbackKeys").value = "";
        applyTelemetry(next, false);
        showToast("Резервные ключи Gemini очищены");
      } catch (e) {
        showToast("Не удалось очистить резервные ключи: " + (e?.message || e), true);
      }
    });
  }

  async function triggerAlice() {
    try {
      await api("/api/assistant/trigger", "POST", { reason: "webui" });
      showToast("Алиса слушает...");
    } catch {
      showToast("Не удалось запустить Алису (проверьте ключ)", true);
    }
  }
  async function stopAlice() {
    try {
      await api("/api/assistant/stop", "POST", {});
      showToast("Диалог остановлен");
    } catch (e) {
      showToast("Ошибка: " + e.message, true);
    }
  }
  async function sendAliceText() {
    if (switchingListener || configPushInFlight || saveTimer || dirtySections.has("assistant"))
      return showToast("Дождитесь сохранения настроек",true);
    const inp = $("aliceTextPrompt");
    if (!inp) return;
    const val = inp.value.trim();
    if (!val) return;
    inp.value = "";
    try {
      await api("/api/assistant/text", "POST", { text: val });
    } catch (e) {
      showToast("Ошибка отправки: " + e.message, true);
    }
  }

  if ($("btnQuickAlice")) {
    $("btnQuickAlice").addEventListener("click", () => {
      if (state?.assistant?.active) stopAlice();
      else triggerAlice();
    });
  }
  if ($("btnAliceTrigger")) $("btnAliceTrigger").addEventListener("click", triggerAlice);
  if ($("btnAliceStop")) $("btnAliceStop").addEventListener("click", stopAlice);
  async function toggleNewYearMood() {
    try {
      const curOn = !!(state?.newYearMode ?? state?.hardware?.newYearMode);
      const res = await api("/api/assistant/new_year", "POST", { enabled: !curOn });
      const on = !!res.newYearMode;
      if (state) state.newYearMode = on;
      if ($("btnQuickNewYear")) {
        $("btnQuickNewYear").classList.toggle("active", on);
        $("btnQuickNewYear").textContent = on ? "❄ Новый год: ВКЛ" : "❄ Новый год";
      }
      if ($("btnNewYearMood")) {
        $("btnNewYearMood").classList.toggle("active", on);
        $("btnNewYearMood").textContent = on ? "❄ Выключить снег" : "❄ Новогоднее настроение";
      }
      showToast(on
        ? "Новогоднее настроение включено: снег на экране, гирлянда и музыка!"
        : "Новогоднее настроение выключено");
    } catch (e) {
      showToast("Ошибка: " + e.message, true);
    }
  }
  if ($("btnQuickNewYear")) $("btnQuickNewYear").addEventListener("click", toggleNewYearMood);
  if ($("btnNewYearMood")) $("btnNewYearMood").addEventListener("click", toggleNewYearMood);
  if ($("btnAliceSendText")) $("btnAliceSendText").addEventListener("click", sendAliceText);
  if ($("aliceTextPrompt")) {
    $("aliceTextPrompt").addEventListener("keydown", (e) => {
      if (e.key === "Enter") sendAliceText();
    });
  }

  function bindFkPanel() {
    const panel = $("fkPanel");
    if (!panel) return;
    const toggles = [
      [$("fkEnabled"), "enabled", "enable", "disable"],
      [$("fkRestore"), "restore", "restoreOn", "restoreOff"],
      [$("fkAuto"), "auto", "autoOn", "autoOff"],
      [$("fkBadge"), "badge", "show", "hide"]
    ];
    const refresh = $("fkRefresh"), clear = $("fkClear");
    const labels = {
      busy: "Обработка…", ready: "База загружена", cached: "Сохранённая копия",
      empty: "Кеш пуст", clearError: "Не удалось очистить кеш"
    };
    let timer, pending = false, previous, queued;
    async function sync(op = "status") {
      if (pending) {
        if (op !== "status") {
          queued = op;
          toggles.forEach(([input]) => input.disabled = true);
          refresh.disabled = clear.disabled = true;
        }
        return;
      }
      clearTimeout(timer);
      pending = true;
      const writing = op !== "status";
      if (writing) {
        toggles.forEach(([input]) => input.disabled = true);
        refresh.disabled = clear.disabled = true;
      }
      try {
        const s = await api("/api/music/fkcensor", "POST", {op});
        if (!s?.ok) throw new Error(s?.error || "Нет ответа от плеера");
        previous = s;
        $("fkLabel").textContent = s.enabled ? "Включено" : "Выключено";
        toggles.forEach(([input, key]) => {
          input.checked = s[key];
          input.disabled = false;
        });
        $("fkCount").textContent = s.count.toLocaleString("ru-RU");
        $("fkPlayed").textContent = s.played.toLocaleString("ru-RU");
        $("fkRestored").textContent = (s.restored || 0).toLocaleString("ru-RU");
        $("fkFallbacks").textContent = s.fallbacks.toLocaleString("ru-RU");
        $("fkState").textContent = labels[s.state] ||
          (s.count ? "Сбой обновления · используется кеш" : "База недоступна");
        $("fkTime").textContent = "Последнее обновление: " +
          (s.updatedAt ? new Date(s.updatedAt).toLocaleString("ru-RU") : "—");
        refresh.disabled = s.state === "busy";
        clear.disabled = refresh.disabled || !s.count;
      } catch (e) {
        $("fkLabel").textContent = "Плеер недоступен";
        $("fkState").textContent = e.message;
        toggles.forEach(([input, key]) => {
          input.checked = previous?.[key] || false;
          input.disabled = true;
        });
        refresh.disabled = clear.disabled = true;
      } finally {
        pending = false;
        if (queued) {
          const next = queued;
          queued = null;
          sync(next);
        } else if (panel.open) timer = setTimeout(poll, previous?.state === "busy" ? 800 : 4000);
      }
    }
    function poll() {
      if (!panel.open) return;
      if (!document.hidden && panel.getClientRects().length) sync();
      else timer = setTimeout(poll, 2000);
    }
    panel.addEventListener("toggle", () => { clearTimeout(timer); poll(); });
    toggles.forEach(([input, , on, off]) => input.addEventListener("change", () => {
      sync(input.checked ? on : off);
    }));
    refresh.addEventListener("click", () => sync("refresh"));
    clear.addEventListener("click", () => {
      if (window.confirm("Очистить кеш F_ckCensor? До обновления базы новые треки будут играть без замены. Статистика сохранится.")) sync("clear");
    });
  }
  bindFkPanel();

  async function sendMusicCmd(payload, toastOk) {
    try {
      const result = await api("/api/music/command", "POST", payload);
      if (result.ok === false) throw new Error("Не удалось передать команду приложению");
      if (toastOk) showToast(toastOk);
    } catch (e) {
      showToast("Ошибка Яндекс Музыки: " + e.message, true);
    }
  }
  if ($("btnQuickMusic")) {
    $("btnQuickMusic").addEventListener("click", () => {
      const m = state?.music || {};
      const pref = m.preferredProvider || voiceMusicProvider || (isMidi ? "radio" : "yandex");
      if (m.playing || m.paused || m.buffering) {
        if (m.sourceType === "external") {
          api("/api/music/external/command", "POST", { action: "play_pause", package: m.externalPackage || "" })
            .catch((e) => showToast("Ошибка плеера: " + e.message, true));
        } else if (m.sourceType === "radio") {
          sendRadioCommand("toggle");
        } else if (m.sourceType === "soundcloud") {
          api("/api/music/soundcloud/command", "POST", { action: "play_pause" })
            .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
        } else if (m.sourceType === "qobuz" || m.sourceType === "tidal") {
          api(`/api/music/${m.sourceType}/command`, "POST", { action: "play_pause" })
            .catch((e) => showToast("Ошибка плеера: " + e.message, true));
        } else if (m.sourceType === "spotify" || (typeof m.sourceType === "string" && m.sourceType.startsWith("plugin:"))) {
          api("/api/music/control", "POST", { action: "play_pause", service: m.sourceType, fromUi: true })
            .catch((e) => showToast("Ошибка музыки: " + e.message, true));
        } else {
          sendMusicCmd({ cmd: "music_action", action: "PLAY_PAUSE" });
        }
      } else if (pref === "radio") {
        api("/api/radio/command", "POST", { action: "play" })
          .then(() => showToast("Включаем радио..."))
          .catch((e) => showToast("Ошибка радио: " + e.message, true));
      } else if (pref === "soundcloud") {
        api("/api/music/soundcloud/command", "POST", { action: "play_wave" })
          .then(() => showToast("Включаем SoundCloud..."))
          .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
      } else if (pref === "qobuz" || pref === "tidal") {
        api(`/api/music/${pref}/command`, "POST", { action: "play_wave" })
          .then(() => showToast(`Включаем ${pref === "qobuz" ? "Qobuz" : "Tidal"}...`))
          .catch((e) => showToast("Ошибка плеера: " + e.message, true));
      } else if (pref === "spotify" || (pref && pref.startsWith("plugin:"))) {
        const startAct = pref.startsWith("plugin:") ? "play_my_wave" : "play";
        api("/api/music/control", "POST", { action: startAct, service: pref, fromUi: true })
          .then(() => showToast("Включаем музыку..."))
          .catch((e) => showToast("Ошибка музыки: " + e.message, true));
      } else {
        sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну...");
      }
    });
  }
  if ($("btnLaunchMusic")) $("btnLaunchMusic").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music" }, "Открываем Яндекс Музыку на ТВ"));
  if ($("btnMusicWave")) $("btnMusicWave").addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну..."));
  [
    ["btnWaveEnergetic", "energetic", "Бодрая"],
    ["btnWaveJoy", "fun", "Весёлая"],
    ["btnWaveCalm", "calm", "Спокойная"],
    ["btnWaveSad", "sad", "Грустная"]
  ].forEach(([id, mood, label]) => {
    if ($(id)) $(id).addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood, openUi: false }, `Запускаем волну: ${label}...`));
  });
  function dispatchActiveMusicAction(action) {
    const m = state?.music || {};
    const src = typeof m.sourceType === "string" ? m.sourceType : "";
    const pref = m.preferredProvider || voiceMusicProvider || (isMidi ? "radio" : "yandex");
    const active = Boolean(m.playing || m.paused || m.buffering);
    if (active && src === "external") {
      const extAct = { PLAY_PAUSE: "play_pause", NEXT: "next", PREV: "prev" }[action];
      if (extAct) {
        api("/api/music/external/command", "POST", { action: extAct, package: m.externalPackage || "" })
          .catch((e) => showToast("Ошибка плеера: " + e.message, true));
      }
      return;
    }
    if ((active && src === "radio") || (!active && pref === "radio")) {
      if (action === "PLAY_PAUSE") sendRadioCommand("toggle");
      else if (action === "NEXT") sendRadioCommand("next");
      else if (action === "PREV") sendRadioCommand("prev");
      else if (action === "LIKE" && $("btnRadioFav")) $("btnRadioFav").click();
      return;
    }
    if ((active && src === "soundcloud") || (!active && pref === "soundcloud")) {
      const scAct = {
        PLAY_PAUSE: active ? "play_pause" : "play_wave",
        NEXT: "next",
        PREV: "prev",
        LIKE: m.liked ? "unlike" : "like"
      }[action];
      if (scAct) {
        const body = { action: scAct };
        if (action === "LIKE" && m.trackId) body.trackId = m.trackId;
        api("/api/music/soundcloud/command", "POST", body)
          .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
      }
      return;
    }
    if ((active && (src === "qobuz" || src === "tidal")) || (!active && (pref === "qobuz" || pref === "tidal"))) {
      const stProv = active ? src : pref;
      const stAct = {
        PLAY_PAUSE: active ? "play_pause" : "play_wave",
        NEXT: "next",
        PREV: "prev",
        LIKE: m.liked ? "unlike" : "like"
      }[action];
      if (stAct) {
        const body = { action: stAct };
        if (action === "LIKE" && m.trackId) body.trackId = m.trackId;
        api(`/api/music/${stProv}/command`, "POST", body)
          .catch((e) => showToast("Ошибка плеера: " + e.message, true));
      }
      return;
    }
    if ((active && (src === "spotify" || src.startsWith("plugin:"))) ||
        (!active && (pref === "spotify" || (pref && pref.startsWith("plugin:"))))) {
      const targetSvc = active ? src : pref;
      const ctrlAct = {
        PLAY_PAUSE: active ? "play_pause" : (targetSvc.startsWith("plugin:") ? "play_my_wave" : "play"),
        NEXT: "next",
        PREV: "prev",
        LIKE: (targetSvc === "spotify" && m.liked) ? "dislike" : "like"
      }[action];
      if (ctrlAct) {
        api("/api/music/control", "POST", { action: ctrlAct, service: targetSvc, fromUi: true })
          .catch((e) => showToast("Ошибка музыки: " + e.message, true));
      }
      return;
    }
    if (action === "LIKE" && typeof ymLibraryCache === "object" && ymLibraryCache) {
      delete ymLibraryCache.liked;
    }
    sendMusicCmd({ cmd: "music_action", action });
  }
  if ($("btnMusicPrev")) $("btnMusicPrev").addEventListener("click", () => dispatchActiveMusicAction("PREV"));
  if ($("btnMusicPlayPause")) $("btnMusicPlayPause").addEventListener("click", () => dispatchActiveMusicAction("PLAY_PAUSE"));
  if ($("btnMusicNext")) $("btnMusicNext").addEventListener("click", () => dispatchActiveMusicAction("NEXT"));
  if ($("btnMusicLike")) $("btnMusicLike").addEventListener("click", () => dispatchActiveMusicAction("LIKE"));
  if ($("btnMusicShuffle")) $("btnMusicShuffle").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "SHUFFLE" }));
  if ($("btnMusicLikedList")) $("btnMusicLikedList").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "PLAY_LIKED" }, "Включаем «Мне нравится»..."));

  document.querySelectorAll('[data-mini="seek"]').forEach((el) => {
    const startDrag = () => { el.dataset.dragging = "1"; };
    const endDrag = () => { delete el.dataset.dragging; };
    el.addEventListener("pointerdown", startDrag);
    el.addEventListener("touchstart", startDrag, { passive: true });
    el.addEventListener("pointerup", endDrag);
    el.addEventListener("touchend", endDrag);
    el.addEventListener("pointercancel", endDrag);
    el.addEventListener("change", () => {
      endDrag();
      const dur = Number(el.dataset.durationMs || state?.music?.durationMs || 0);
      if (dur <= 0) return;
      const targetMs = Math.round((Number(el.value || 0) / 1000) * dur);
      if (state?.music?.sourceType === "spotify") {
        api("/api/music/spotify/command", "POST", { action: "seek", positionMs: targetMs }).catch(() => {});
      } else {
        sendMusicCmd({ cmd: "music_action", action: "SEEK_TO", positionMs: targetMs });
      }
    });
  });
  document.querySelectorAll(".mini-player .mini-progress").forEach((bar) => {
    bar.addEventListener("click", (ev) => {
      const dur = Number(state?.music?.durationMs || 0);
      if (dur <= 0) return;
      const rect = bar.getBoundingClientRect();
      if (rect.width <= 0) return;
      const frac = Math.max(0, Math.min(1, (ev.clientX - rect.left) / rect.width));
      const targetMs = Math.round(frac * dur);
      if (state?.music?.sourceType === "spotify") {
        api("/api/music/spotify/command", "POST", { action: "seek", positionMs: targetMs }).catch(() => {});
      } else {
        sendMusicCmd({ cmd: "music_action", action: "SEEK_TO", positionMs: targetMs });
      }
    });
  });

  function renderYmSearchResults(data) {
    const box = $("ymSearchResults");
    if (!box) return;
    box.innerHTML = "";
    const items = [];
    const addList = (arr, kind, badge) => {
      if (!Array.isArray(arr)) return;
      arr.forEach((it) => {
        if (!it) return;
        const title = it.title || it.name || "Без названия";
        const subParts = [badge];
        if (it.artist || it.owner) subParts.push(it.artist || it.owner);
        if (it.trackCount) subParts.push(`${it.trackCount} тр.`);
        if (it.likes) subParts.push(`♥ ${it.likes}`);
        items.push({
          kind,
          id: String(it.id ?? it.kind ?? ""),
          uid: it.uid != null ? String(it.uid) : undefined,
          title,
          sub: subParts.filter(Boolean).join(" · "),
          newestFirst: kind === "podcast" ? false : undefined
        });
      });
    };
    addList(data.playlists, "playlist", "Плейлист");
    addList(data.albums, "album", "Альбом");
    addList(data.podcasts, "podcast", "Подкаст / Сказка");
    addList(data.tracks, "track", "Трек");
    if (!items.length) {
      box.hidden = false;
      const empty = document.createElement("div");
      empty.className = "hint";
      empty.textContent = "Ничего не найдено. Попробуйте другой запрос.";
      box.appendChild(empty);
      return;
    }
    items.slice(0, 20).forEach((it) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "ym-search-item";
      const meta = document.createElement("div");
      meta.className = "ym-search-item-meta";
      const t = document.createElement("span");
      t.className = "ym-search-item-title";
      t.textContent = it.title;
      const s = document.createElement("span");
      s.className = "ym-search-item-sub";
      s.textContent = it.sub;
      meta.append(t, s);
      const go = document.createElement("span");
      go.className = "btn btn-sm btn-accent";
      go.textContent = "▶";
      btn.append(meta, go);
      btn.addEventListener("click", () => {
        const body = { kind: it.kind, id: it.id, label: it.title };
        if (it.uid) body.uid = it.uid;
        if (typeof it.newestFirst === "boolean") body.newestFirst = it.newestFirst;
        api("/api/music/ym_play_exact", "POST", body)
          .then(() => {
            showToast(`Включаем: ${it.title}`);
            box.hidden = true;
          })
          .catch((e) => showToast("Ошибка запуска: " + e.message, true));
      });
      box.appendChild(btn);
    });
    box.hidden = false;
  }

  async function findMusicList() {
    const inp = $("musicSearchInput");
    const box = $("ymSearchResults");
    if (!inp || !box) return;
    const q = inp.value.trim();
    if (!q) return;
    box.hidden = false;
    box.innerHTML = '<div class="hint">Ищем треки и плейлисты...</div>';
    try {
      const r = await api("/api/music/ym_search", "POST", { query: q, type: "all", limit: 10 });
      renderYmSearchResults(r || {});
    } catch (e) {
      box.innerHTML = "";
      const err = document.createElement("div");
      err.className = "hint";
      err.textContent = "Поиск недоступен: " + (e?.message || e);
      box.appendChild(err);
    }
  }

  function searchAndPlayMusic() {
    const inp = $("musicSearchInput");
    if (!inp) return;
    const q = inp.value.trim();
    if (!q) return;
    findMusicList();
  }
  if ($("btnMusicFindList")) $("btnMusicFindList").addEventListener("click", findMusicList);
  if ($("btnMusicSearch")) $("btnMusicSearch").addEventListener("click", () => {
    const inp = $("musicSearchInput");
    if (!inp) return;
    const q = inp.value.trim();
    if (!q) return;
    if ($("ymSearchResults")) $("ymSearchResults").hidden = true;
    inp.value = "";
    sendMusicCmd({ cmd: "play_query", query: q, openUi: false }, `Включаем: ${q}`);
  });
  if ($("musicSearchInput")) {
    $("musicSearchInput").addEventListener("keydown", (e) => {
      if (e.key === "Enter") searchAndPlayMusic();
    });
  }
  if ($("btnPushMusicOAuth")) {
    $("btnPushMusicOAuth").addEventListener("click", async () => {
      const inp = $("musicOAuthInput");
      const tok = inp ? inp.value.trim() : "";
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: true }, "Токен передан плееру");
      if (inp) inp.value = "";
    });
  }

  let ymLibraryTab = "my_playlists";
  const ymLibraryCache = {};
  const ymLibraryLoading = {};

  function safeCoverUrl(raw) {
    const s = String(raw || "").trim();
    return (s.startsWith("https://") || s.startsWith("http://")) ? s : "";
  }

  function buildYmLibCard(opts) {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "ym-lib-card";
    const cover = document.createElement("div");
    cover.className = "ym-lib-cover" + (opts.variant ? " ym-lib-cover--" + opts.variant : "");
    const cUrl = safeCoverUrl(opts.coverUrl);
    if (cUrl) {
      const img = document.createElement("img");
      img.src = cUrl;
      img.alt = opts.title || "";
      img.loading = "lazy";
      img.referrerPolicy = "no-referrer";
      img.addEventListener("error", () => { img.remove(); cover.textContent = opts.fallback || "♪"; });
      cover.appendChild(img);
    } else {
      cover.textContent = opts.fallback || "♪";
    }
    const t = document.createElement("span");
    t.className = "ym-lib-title";
    t.textContent = opts.title || "Без названия";
    const s = document.createElement("span");
    s.className = "ym-lib-sub";
    s.textContent = opts.sub || "";
    btn.append(cover, t, s);
    btn.addEventListener("click", opts.onClick);
    return btn;
  }

  function renderYmLibrary(kind, data) {
    const grid = $("ymLibraryGrid");
    if (!grid || ymLibraryTab !== kind) return;
    grid.innerHTML = "";
    const cards = [];
    if (kind === "my_playlists") {
      cards.push({
        title: "Моя волна",
        sub: "Плейлист",
        variant: "wave",
        fallback: "≈",
        onClick: () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну...")
      });
      cards.push({
        title: "Мне нравится",
        sub: "Плейлист",
        variant: "liked",
        fallback: "♥",
        onClick: () => sendMusicCmd({ cmd: "music_action", action: "PLAY_LIKED" }, "Включаем «Мне нравится»...")
      });
      const pls = Array.isArray(data?.playlists) ? data.playlists : [];
      pls.forEach((p) => {
        if (!p) return;
        cards.push({
          title: p.title || "Плейлист",
          sub: p.trackCount ? `${p.trackCount} тр.` : "Плейлист",
          coverUrl: p.coverUrl,
          fallback: "♫",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "playlist",
            id: String(p.kind || ""),
            uid: String(p.uid || ""),
            label: p.title || "Плейлист"
          }).then(() => showToast(`Включаем: ${p.title || "Плейлист"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    } else if (kind === "liked") {
      const items = Array.isArray(data?.items) ? data.items : [];
      items.forEach((it) => {
        if (!it) return;
        cards.push({
          title: it.title || "Трек",
          sub: it.artist || "Трек",
          coverUrl: it.coverUrl,
          fallback: "♪",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "track",
            id: String(it.id || ""),
            label: it.title || "Трек"
          }).then(() => showToast(`Включаем: ${it.title || "Трек"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    } else if (kind === "my_artists") {
      const artists = Array.isArray(data?.artists) ? data.artists : [];
      artists.forEach((ar) => {
        if (!ar) return;
        cards.push({
          title: ar.name || "Исполнитель",
          sub: "Исполнитель",
          coverUrl: ar.coverUrl,
          fallback: "★",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "artist",
            id: String(ar.id || ""),
            label: ar.name || "Исполнитель"
          }).then(() => showToast(`Включаем: ${ar.name || "Исполнитель"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    } else if (kind === "my_albums") {
      const albums = Array.isArray(data?.albums) ? data.albums : [];
      albums.forEach((al) => {
        if (!al) return;
        const subParts = [];
        if (al.artist) subParts.push(al.artist);
        if (al.year) subParts.push(String(al.year));
        cards.push({
          title: al.title || "Альбом",
          sub: subParts.join(" · ") || "Альбом",
          coverUrl: al.coverUrl,
          fallback: "◎",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "album",
            id: String(al.id || ""),
            label: al.title || "Альбом"
          }).then(() => showToast(`Включаем: ${al.title || "Альбом"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    }
    if (!cards.length) {
      const empty = document.createElement("div");
      empty.className = "hint";
      empty.textContent = "Пока пусто.";
      grid.appendChild(empty);
      return;
    }
    cards.forEach((c) => grid.appendChild(buildYmLibCard(c)));
  }

  async function loadYmLibraryTab(kind, force = false) {
    const grid = $("ymLibraryGrid");
    if (!grid) return;
    if (!force && ymLibraryCache[kind]) {
      renderYmLibrary(kind, ymLibraryCache[kind]);
      return;
    }
    if (ymLibraryLoading[kind]) return;
    ymLibraryLoading[kind] = true;
    if (kind === "my_playlists" && !ymLibraryCache[kind]) {
      renderYmLibrary(kind, { playlists: [] });
    } else {
      grid.innerHTML = '<div class="hint">Загрузка...</div>';
    }
    try {
      const res = await api("/api/music/ym_collection", "POST", { kind, limit: 24 });
      ymLibraryCache[kind] = res || {};
      renderYmLibrary(kind, ymLibraryCache[kind]);
    } catch (e) {
      if (kind !== "my_playlists" && ymLibraryTab === kind) {
        grid.innerHTML = "";
        const err = document.createElement("div");
        err.className = "hint";
        err.textContent = "Не удалось загрузить: " + (e?.message || e);
        grid.appendChild(err);
      }
    } finally {
      ymLibraryLoading[kind] = false;
    }
  }

  function ensureYmLibraryLoaded() {
    if (!ymLibraryCache[ymLibraryTab] && !ymLibraryLoading[ymLibraryTab]) {
      loadYmLibraryTab(ymLibraryTab, false);
    }
  }

  document.querySelectorAll("#ymLibraryTabs [data-ym-tab]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const kind = btn.dataset.ymTab || "my_playlists";
      ymLibraryTab = kind;
      document.querySelectorAll("#ymLibraryTabs [data-ym-tab]").forEach((b) => {
        const active = b === btn;
        b.classList.toggle("active", active);
        b.setAttribute("aria-selected", active ? "true" : "false");
      });
      loadYmLibraryTab(kind, false);
    });
  });
  if ($("btnYmLibraryRefresh")) {
    $("btnYmLibraryRefresh").addEventListener("click", () => loadYmLibraryTab(ymLibraryTab, true));
  }

  if ($("btnQuickMute")) {
    $("btnQuickMute").addEventListener("click", async () => {
      if (state?.audio?.micHardwareMuted) {
        showToast("Микрофон выключен кнопкой на станции. Сначала отпустите её.");
        return;
      }
      if (ws && ws.readyState === 1) {
        ws.send(JSON.stringify({ cmd: "mute_toggle" }));
      } else {
        try {
          const nextMute = !(state?.config?.audio?.micMuted);
          const next = await api("/api/config", "POST", { audio: { micMuted: nextMute } });
          applyTelemetry(next, false);
        } catch (e) {
          showToast("Ошибка: " + e.message, true);
        }
      }
    });
  }

  if ($("btnQuickBt")) {
    $("btnQuickBt").addEventListener("click", async () => {
      try {
        const res = await api("/api/bluetooth/toggle", "POST");
        if (res.enabled) {
          showToast(res.discoverable ? "Выберите станцию в настройках Bluetooth телефона" : "Bluetooth включён");
        } else {
          showToast("Bluetooth для музыки выключен. Пульт по-прежнему работает.");
        }
      } catch (e) {
        showToast("Ошибка Bluetooth: " + e.message, true);
      }
    });
  }

  if ($("btnResetAudioTrim")) {
    $("btnResetAudioTrim").addEventListener("click", async () => {
      try {
        clearTimeout(ampVolTimer);
        ampVolTimer = null;
        for (const k of Object.keys(ampVolTimers)) {
          clearTimeout(ampVolTimers[k]);
          delete ampVolTimers[k];
        }
        ampVolSeq++;
        ampVolPendingUntil = 0;
        const next = await api("/api/config", "POST", {
          audio: { wooferTrim: 0, tweetersTrim: 0, headphoneTrim: 0 }
        });
        applyTelemetry(next, false);
        showToast("Баланс громкости сброшен (0.0 дБ)");
      } catch (e) {
        showToast("Ошибка сброса баланса: " + e.message, true);
      }
    });
  }

  // Speaker diagnostic tones
  async function playTone(freq, duration, sweep, label) {
    const stat = $("toneStatusText");
    if (stat) stat.textContent = `Воспроизведение: ${label}...`;
    try {
      await api("/api/audio/test_tone", "POST", { freq, duration, sweep: !!sweep });
      showToast(`Тест: ${label}`);
      if (stat) setTimeout(() => { if (stat.textContent && stat.textContent.includes(label)) stat.textContent = ""; }, duration + 500);
    } catch (e) {
      showToast("Ошибка теста тона: " + e.message, true);
      if (stat) stat.textContent = "Ошибка воспроизведения";
    }
  }

  if ($("btnTestSub")) $("btnTestSub").addEventListener("click", () => playTone(60, 900, false, "Сабвуфер 60 Гц"));
  if ($("btnTestSpeech")) $("btnTestSpeech").addEventListener("click", () => playTone(1000, 700, false, "Голосовой СЧ 1000 Гц"));
  if ($("btnTestHigh")) $("btnTestHigh").addEventListener("click", () => playTone(8000, 700, false, "ВЧ Твитеры 8000 Гц"));
  if ($("btnTestSweep")) $("btnTestSweep").addEventListener("click", () => playTone(1000, 1600, true, "Свип-тон 20-15k Гц"));
  if ($("btnTestChime")) {
    $("btnTestChime").addEventListener("click", async () => {
      try {
        await api("/api/assistant/trigger", "POST", { reason: "test_chime" });
        showToast("Воспроизведён звуковой гонг Алисы");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      }
    });
  }

  // LED Screen text & pixel test
  function hexToRgb(hex) {
    let c = (hex || "#ffffff").replace("#", "");
    if (c.length === 3) c = c[0] + c[0] + c[1] + c[1] + c[2] + c[2];
    const num = parseInt(c, 16) || 0xffffff;
    return { r: (num >> 16) & 255, g: (num >> 8) & 255, b: num & 255 };
  }

  if ($("btnFlashScreenText")) {
    $("btnFlashScreenText").addEventListener("click", async () => {
      const txt = $("scrText")?.value.trim() || "OPEN STATION";
      const rgb = hexToRgb($("scrColor")?.value || "#ffffff");
      try {
        await api("/api/screen/text", "POST", { text: txt, durationMs: 4500, r: rgb.r, g: rgb.g, b: rgb.b });
        showToast(`Текст «${txt}» отправлен на экран станции`);
      } catch (e) {
        showToast("Ошибка экрана: " + e.message, true);
      }
    });
  }

  if ($("btnScreenPixelTest")) {
    $("btnScreenPixelTest").addEventListener("click", async () => {
      try {
        await api("/api/screen/text", "POST", { text: "█████████████████████████", durationMs: 3500, r: 255, g: 255, b: 255 });
        showToast("Тест матричных светодиодов запущен (3.5 сек)");
      } catch (e) {
        showToast("Ошибка теста: " + e.message, true);
      }
    });
  }

  if ($("btnRecoverAudio")) {
    $("btnRecoverAudio").addEventListener("click", async () => {
      const btn = $("btnRecoverAudio");
      btn.disabled = true;
      try {
        await api("/api/audio/recover", "POST", {});
        showToast("Аудиослужба перезапущена — переподключаем микрофон");
        applyTelemetry(await api("/api/status"), false);
        setTimeout(async () => {
          try { applyTelemetry(await api("/api/status"), false); } catch {}
        }, 1200);
      } catch (e) {
        showToast("Ошибка перезапуска аудиослужбы: " + e.message, true);
      } finally {
        btn.disabled = false;
      }
    });
  }

  if ($("btnSwitchDirectAlsa")) {
    $("btnSwitchDirectAlsa").addEventListener("click", async () => {
      const btn = $("btnSwitchDirectAlsa");
      btn.disabled = true;
      try {
        const next = await api("/api/config", "POST", { audio: { captureMode: "alsa_16ch", nativeVqeEnabled: false } });
        if ($("captureMode")) $("captureMode").value = "alsa_16ch";
        applyTelemetry(next, false);
        showToast("Включён прямой захват ALSA 16ch");
        setTimeout(async () => {
          try { applyTelemetry(await api("/api/status"), false); } catch {}
        }, 1000);
      } catch (e) {
        showToast("Ошибка переключения на ALSA: " + e.message, true);
      } finally {
        btn.disabled = false;
      }
    });
  }

  // Bootanimation actions
  async function setBootanimBusy(busy) {
    bootanimBusy = busy;
    applyBootanimState(state?.bootanim || {});
  }

  if ($("btnBootanimOta")) {
    $("btnBootanimOta").addEventListener("click", async () => {
      setBootanimBusy(true);
      try {
        const r = await api("/api/bootanim/install_ota", "POST", {});
        if (state) {
          state.bootanim = r.bootanim || state.bootanim;
          if (r.ota) state.ota = r.ota;
        }
        applyBootanimState(r.bootanim || {});
        if (r.ota) applyOtaState(r.ota, state?.firmwareVersion);
        showToast(r.message || "Фирменная заставка установлена!");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimUpload") && $("bootanimFileInput")) {
    $("btnBootanimUpload").addEventListener("click", () => {
      $("bootanimFileInput").value = "";
      $("bootanimFileInput").click();
    });
    $("bootanimFileInput").addEventListener("change", async () => {
      const file = $("bootanimFileInput").files && $("bootanimFileInput").files[0];
      if (!file) return;
      if (file.size > 24 * 1024 * 1024) {
        showToast("Файл слишком большой (максимум 24 МБ)", true);
        return;
      }
      setBootanimBusy(true);
      showToast("Загрузка заставки на станцию...");
      try {
        const headers = { "Content-Type": "application/zip" };
        let uploadBody = file;
        try {
          if (typeof file.arrayBuffer === "function") {
            uploadBody = new Uint8Array(await file.arrayBuffer());
          }
        } catch {}
        const res = await fetch("/api/bootanim/upload", {
          method: "POST",
          headers,
          body: uploadBody
        });
        let data = null;
        try { data = await res.json(); } catch {}
        if (!res.ok || (data && data.ok === false)) {
          throw new Error((data && (data.message || data.error)) || `HTTP ${res.status}`);
        }
        if (state && data?.bootanim) state.bootanim = data.bootanim;
        applyBootanimState(data?.bootanim || {});
        showToast(data?.message || "Своя заставка установлена!");
      } catch (e) {
        showToast("Не удалось установить заставку: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimRestore")) {
    $("btnBootanimRestore").addEventListener("click", async () => {
      setBootanimBusy(true);
      try {
        const r = await api("/api/bootanim/restore", "POST", {});
        if (state && r.bootanim) state.bootanim = r.bootanim;
        applyBootanimState(r.bootanim || {});
        showToast(r.message || "Оригинальная заставка восстановлена");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimPreview")) {
    $("btnBootanimPreview").addEventListener("click", async () => {
      try {
        const r = await api("/api/bootanim/preview", "POST", {});
        showToast(r.message || "Предпросмотр запущен на экране ТВ");
      } catch (e) {
        showToast("Ошибка предпросмотра: " + e.message, true);
      }
    });
  }

  // Remote D-pad & CEC & Text
  const CEC_LABELS = {
    wakeup: "Включение ТВ",
    standby: "Команда выключения отправлена телевизору",
    volume_up: "ТВ громче",
    volume_down: "ТВ тише"
  };
  document.querySelectorAll("[data-key]").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (ws && ws.readyState === 1) ws.send(JSON.stringify({ cmd: "key", action: btn.dataset.key }));
      else api("/api/remote/key", "POST", { action: btn.dataset.key }).catch(() => {});
    });
  });
  document.querySelectorAll("[data-cec]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      try {
        await api("/api/remote/cec", "POST", { cmd: btn.dataset.cec });
        showToast(CEC_LABELS[btn.dataset.cec] || "Команда отправлена ТВ");
      } catch (e) { showToast("Ошибка управления ТВ: " + e.message, true); }
    });
  });
  if ($("btnSendRemoteText")) {
    $("btnSendRemoteText").addEventListener("click", async () => {
      const inp = $("remoteTextInput");
      const val = inp ? inp.value : "";
      if (!val) return;
      try {
        await api("/api/remote/text", "POST", { text: val });
        if (inp) inp.value = "";
        showToast("Текст отправлен на ТВ");
      } catch (e) { showToast("Ошибка отправки текста: " + e.message, true); }
    });
  }
  if ($("remoteTextInput")) {
    $("remoteTextInput").addEventListener("keydown", (e) => {
      if (e.key === "Enter" && $("btnSendRemoteText")) $("btnSendRemoteText").click();
    });
  }

  async function loadApps() {
    if (isMidi) return;
    const grid = $("appsGrid");
    if (!grid) return;
    try {
      const d = await api("/api/apps");
      grid.innerHTML = "";
      const list = d.apps || [];
      if (!list.length) {
        grid.textContent = "Нет приложений";
        return;
      }
      list.forEach((a) => {
        const tile = document.createElement("button");
        tile.className = "app-tile";
        const nm = document.createElement("div");
        nm.className = "name";
        nm.textContent = a.label || a.package;
        tile.appendChild(nm);
        tile.addEventListener("click", () => {
          api("/api/apps/launch", "POST", { package: a.package })
            .then(() => showToast("Запуск: " + (a.label || a.package)))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true));
        });
        grid.appendChild(tile);
      });
    } catch {
      grid.textContent = "Не удалось загрузить список приложений";
    }
  }
  if ($("btnRefreshApps")) $("btnRefreshApps").addEventListener("click", loadApps);

  // Touchpad Mode & Mouse Control (via WS / /api/remote/mouse)
  function setRemoteInputMode(mode) {
    const useTouch = mode === "touchpad";
    document.querySelectorAll("#remoteInputMode .seg").forEach((b) => {
      b.classList.toggle("active", b.dataset.rmode === (useTouch ? "touchpad" : "dpad"));
    });
    if ($("remoteDpadWrap")) $("remoteDpadWrap").style.display = useTouch ? "none" : "block";
    if ($("remoteTouchpadWrap")) $("remoteTouchpadWrap").style.display = useTouch ? "block" : "none";
    try { localStorage.setItem("os_remote_mode", useTouch ? "touchpad" : "dpad"); } catch {}
  }

  document.querySelectorAll("#remoteInputMode .seg").forEach((btn) => {
    btn.addEventListener("click", () => setRemoteInputMode(btn.dataset.rmode));
  });
  try {
    const savedMode = localStorage.getItem("os_remote_mode");
    if (savedMode === "touchpad") setRemoteInputMode("touchpad");
  } catch {}

  function sendMouseMove(dx, dy) {
    if (!dx && !dy) return;
    if (ws && ws.readyState === 1) {
      ws.send(JSON.stringify({ cmd: "mouse_move", dx, dy }));
    } else {
      api("/api/remote/mouse", "POST", { dx, dy }).catch(() => {});
    }
  }

  function sendMouseClick(button = 0, count = 1) {
    if (ws && ws.readyState === 1) {
      ws.send(JSON.stringify({ cmd: "mouse_click", button, count }));
    } else {
      api("/api/remote/mouse", "POST", { click: true, button, count }).catch(() => {});
    }
  }

  function sendMouseScroll(dy) {
    if (!dy) return;
    if (ws && ws.readyState === 1) {
      ws.send(JSON.stringify({ cmd: "mouse_scroll", dy }));
    } else {
      api("/api/remote/mouse", "POST", { scroll: dy }).catch(() => {});
    }
  }

  if ($("touchSensitivity")) {
    $("touchSensitivity").addEventListener("input", () => {
      if ($("lblTouchSens")) $("lblTouchSens").textContent = parseFloat($("touchSensitivity").value).toFixed(1) + "×";
    });
  }
  if ($("btnMouseLeft")) $("btnMouseLeft").addEventListener("click", () => sendMouseClick(0, 1));
  if ($("btnMouseDouble")) $("btnMouseDouble").addEventListener("click", () => sendMouseClick(0, 2));
  if ($("btnMouseRight")) $("btnMouseRight").addEventListener("click", () => sendMouseClick(1, 1));
  if ($("btnScrollUp")) $("btnScrollUp").addEventListener("click", () => sendMouseScroll(2));
  if ($("btnScrollDown")) $("btnScrollDown").addEventListener("click", () => sendMouseScroll(-2));

  if ($("touchpadSurface")) {
    const pad = $("touchpadSurface");
    const badge = $("touchpadStateBadge");
    const pointers = new Map();
    let accDx = 0;
    let accDy = 0;
    let accScroll = 0;
    let rafId = 0;
    let gestureStartMs = 0;
    let maxPointers = 0;
    let totalTravel = 0;

    function flushMouse() {
      rafId = 0;
      const dx = Math.trunc(accDx);
      const dy = Math.trunc(accDy);
      if (dx !== 0 || dy !== 0) {
        accDx -= dx;
        accDy -= dy;
        sendMouseMove(dx, dy);
      }
      const sc = Math.trunc(accScroll);
      if (sc !== 0) {
        accScroll -= sc;
        sendMouseScroll(sc);
      }
    }

    function scheduleFlush() {
      if (!rafId) rafId = requestAnimationFrame(flushMouse);
    }

    pad.addEventListener("pointerdown", (e) => {
      if (e.button === 2) {
        e.preventDefault();
        sendMouseClick(1, 1);
        return;
      }
      e.preventDefault();
      try { pad.setPointerCapture(e.pointerId); } catch {}
      if (pointers.size === 0) {
        gestureStartMs = performance.now();
        maxPointers = 1;
        totalTravel = 0;
      }
      pointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
      maxPointers = Math.max(maxPointers, pointers.size);
      pad.classList.add("active");
      if (badge) badge.textContent = pointers.size >= 2 ? "Скролл / ПКМ" : "Курсор";
    });

    pad.addEventListener("pointermove", (e) => {
      const prev = pointers.get(e.pointerId);
      if (!prev) return;
      const rawDx = e.clientX - prev.x;
      const rawDy = e.clientY - prev.y;
      prev.x = e.clientX;
      prev.y = e.clientY;
      totalTravel += Math.hypot(rawDx, rawDy);

      const sens = $("touchSensitivity") ? parseFloat($("touchSensitivity").value) || 1.5 : 1.5;
      if (pointers.size >= 2) {
        accScroll += (-rawDy * sens) / 22;
      } else {
        const gain = sens * 1.45;
        accDx += rawDx * gain;
        accDy += rawDy * gain;
      }
      scheduleFlush();
    });

    function onPointerEnd(e) {
      if (!pointers.has(e.pointerId)) return;
      pointers.delete(e.pointerId);
      try { pad.releasePointerCapture(e.pointerId); } catch {}
      if (pointers.size === 0) {
        pad.classList.remove("active");
        if (badge) badge.textContent = "Готов";
        const elapsed = performance.now() - gestureStartMs;
        if (totalTravel < 8 && elapsed < 260) {
          sendMouseClick(maxPointers >= 2 ? 1 : 0, 1);
        }
        maxPointers = 0;
      }
    }

    pad.addEventListener("pointerup", onPointerEnd);
    pad.addEventListener("pointercancel", onPointerEnd);
    pad.addEventListener("contextmenu", (e) => e.preventDefault());
    pad.addEventListener("wheel", (e) => {
      e.preventDefault();
      sendMouseScroll(e.deltaY < 0 ? 1 : -1);
    }, { passive: false });
  }

  // APK Installer (drag & drop + resilient 768 KB chunked fetch upload via /api/apps/upload/*
  // so Android WebViews such as Home Assistant Companion App / Side Door and reverse proxies work reliably)
  let apkInstalling = false;
  async function readApkBlobSlice(blob) {
    if (typeof blob.arrayBuffer === "function") {
      return await blob.arrayBuffer();
    }
    return await new Promise((resolve, reject) => {
      const fr = new FileReader();
      fr.onload = () => resolve(fr.result);
      fr.onerror = () => reject(fr.error || new Error("не удалось прочитать файл"));
      fr.readAsArrayBuffer(blob);
    });
  }
  async function fetchApkWithTimeout(url, opts, timeoutMs) {
    const hasAc = typeof AbortController === "function";
    const ac = hasAc ? new AbortController() : null;
    const timer = ac ? setTimeout(() => ac.abort(), timeoutMs) : null;
    try {
      const reqOpts = ac ? Object.assign({}, opts, { signal: ac.signal }) : opts;
      return await fetch(url, reqOpts);
    } catch (e) {
      if (e && e.name === "AbortError") throw new Error("превышен таймаут ожидания");
      throw e;
    } finally {
      if (timer) clearTimeout(timer);
    }
  }
  async function uploadAndInstallApk(file) {
    if (!file) return;
    if (apkInstalling) {
      showToast("Установка APK уже выполняется...", true);
      return;
    }
    if (!/\.apk$/i.test(file.name || "")) {
      showToast("Выберите файл с расширением .apk", true);
      return;
    }
    if (file.size > 160 * 1024 * 1024) {
      showToast("APK слишком большой (максимум 160 МБ)", true);
      return;
    }
    if (!file.size || file.size < 256) {
      showToast("Файл APK пустой или повреждён", true);
      return;
    }

    apkInstalling = true;
    const progWrap = $("apkProgressWrap");
    const progFill = $("apkProgressFill");
    const progLbl = $("apkProgressLabel");
    const statusBox = $("apkInstallStatus");
    const totalMb = (file.size / (1024 * 1024)).toFixed(1);
    if (progWrap) progWrap.style.display = "block";
    if (progFill) progFill.style.width = "0%";
    if (progLbl) progLbl.textContent = `Загрузка ${file.name}: 0%`;
    if (statusBox) {
      statusBox.style.display = "block";
      statusBox.className = "status-banner live";
      statusBox.textContent = `Передача ${file.name} на станцию...`;
    }

    let uploadId = "";
    let finished = false;
    const parseJsonSafe = async (res) => {
      try { return await res.json(); } catch { return {}; }
    };
    const abortSession = () => {
      if (!uploadId || finished) return;
      const id = uploadId;
      uploadId = "";
      try {
        fetch("/api/apps/upload/abort", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ uploadId: id })
        }).catch(() => {});
      } catch {}
    };

    try {
      // 1. Initialize chunked upload session
      const initRes = await fetchApkWithTimeout("/api/apps/upload/init", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ name: file.name || "app.apk", size: file.size })
      }, 20000);
      const initData = await parseJsonSafe(initRes);
      if (!initRes.ok || initData.ok === false || !initData.uploadId) {
        throw new Error(initData.error || `HTTP ${initRes.status}`);
      }
      uploadId = initData.uploadId;
      const chunkSize = Math.max(65536, Math.min(2 * 1024 * 1024, Number(initData.chunkSize) || 786432));

      // 2. Upload slices via ArrayBuffer -> Uint8Array (WebView & reverse-proxy safe)
      for (let offset = 0; offset < file.size; offset += chunkSize) {
        const end = Math.min(file.size, offset + chunkSize);
        const expectedLen = end - offset;
        let bytes;
        try {
          const buf = await readApkBlobSlice(file.slice(offset, end));
          bytes = new Uint8Array(buf);
        } catch (readErr) {
          throw new Error(`не удалось прочитать файл с устройства (${readErr?.message || "ошибка доступа"})`);
        }
        if (bytes.byteLength !== expectedLen) {
          throw new Error(`браузер не смог прочитать файл целиком (${bytes.byteLength}/${expectedLen} Б)`);
        }

        let chunkOk = false;
        let lastErr = null;
        for (let attempt = 0; attempt < 3; attempt++) {
          try {
            const cRes = await fetchApkWithTimeout(
              `/api/apps/upload/chunk?id=${encodeURIComponent(uploadId)}&offset=${offset}`,
              {
                method: "POST",
                headers: { "Content-Type": "application/octet-stream" },
                body: bytes
              },
              30000
            );
            const cData = await parseJsonSafe(cRes);
            if (cRes.ok && cData.ok !== false) {
              chunkOk = true;
              break;
            }
            const msg = cData.error || `HTTP ${cRes.status}`;
            if (cRes.status >= 400 && cRes.status < 500 && cRes.status !== 408 && cRes.status !== 429) {
              throw Object.assign(new Error(msg), { fatal: true });
            }
            lastErr = new Error(msg);
          } catch (e) {
            if (e && e.fatal) throw e;
            lastErr = e;
          }
          if (attempt < 2) {
            await new Promise((r) => setTimeout(r, 600 * (attempt + 1)));
          }
        }
        if (!chunkOk) {
          throw lastErr || new Error("обрыв передачи части файла");
        }

        const pct = Math.min(100, Math.round((end / file.size) * 100));
        const loadedMb = (end / (1024 * 1024)).toFixed(1);
        if (progFill) progFill.style.width = `${pct}%`;
        if (progLbl) {
          progLbl.textContent = pct >= 100
            ? "Файл передан — выполняется установка на станции..."
            : `Загрузка ${file.name}: ${pct}% (${loadedMb} / ${totalMb} МБ)`;
        }
      }

      // 3. Commit upload and start async pm install on station
      if (progFill) progFill.style.width = "100%";
      if (progLbl) progLbl.textContent = "Файл передан — выполняется установка на станции...";
      if (statusBox) {
        statusBox.className = "status-banner live";
        statusBox.textContent = `Установка ${file.name} на станции...`;
      }
      const finRes = await fetchApkWithTimeout("/api/apps/upload/finish", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ uploadId })
      }, 25000);
      const finData = await parseJsonSafe(finRes);
      if (!finRes.ok || finData.ok === false) {
        throw new Error(finData.error || finData.output || `HTTP ${finRes.status}`);
      }
      finished = true;

      // 4. Poll async install status so reverse proxies never time out during pm install
      let finalResp = finData;
      if (finData.state === "installing") {
        let pollFails = 0;
        for (let tick = 0; tick < 230; tick++) {
          await new Promise((r) => setTimeout(r, 1000));
          try {
            const stRes = await fetchApkWithTimeout(
              `/api/apps/upload/status?id=${encodeURIComponent(finData.jobId || uploadId)}`,
              { method: "GET" },
              15000
            );
            const stData = await parseJsonSafe(stRes);
            if (!stRes.ok) {
              throw new Error(stData.error || `HTTP ${stRes.status}`);
            }
            pollFails = 0;
            if (stData.state !== "installing") {
              finalResp = stData;
              break;
            }
          } catch (pe) {
            pollFails++;
            if (pollFails >= 6) throw pe;
          }
        }
        if (finalResp.state === "installing") {
          throw new Error("превышено время ожидания установки APK");
        }
      }

      const ok = finalResp.ok !== false && finalResp.state !== "error";
      if (progFill) progFill.style.width = ok ? "100%" : "0%";
      if (statusBox) {
        statusBox.className = "status-banner " + (ok ? "ok" : "err");
        if (ok) {
          setSpriteText(statusBox, "check", `Приложение ${file.name} установлено${finalResp.output ? ": " + finalResp.output.trim() : ""}`);
        } else {
          statusBox.textContent = `Ошибка установки: ${finalResp.output || finalResp.error || "неизвестная ошибка"}`;
        }
      }
      showToast(ok ? `${file.name} установлено!` : "Не удалось установить APK", !ok, ok ? "check" : "cross");
      if (ok) loadApps();
    } catch (err) {
      abortSession();
      const reason = (err && err.message) ? String(err.message) : "ошибка соединения";
      if (progFill) progFill.style.width = "0%";
      if (statusBox) {
        statusBox.className = "status-banner err";
        statusBox.textContent = `Ошибка передачи APK: ${reason}`;
      }
      showToast("Ошибка передачи APK на станцию", true);
    } finally {
      apkInstalling = false;
    }
  }

  if ($("btnChooseApk") && $("apkFileInput")) {
    $("btnChooseApk").addEventListener("click", (e) => {
      e.stopPropagation();
      $("apkFileInput").value = "";
      $("apkFileInput").click();
    });
  }
  if ($("apkDropzone") && $("apkFileInput")) {
    $("apkDropzone").addEventListener("click", () => {
      $("apkFileInput").value = "";
      $("apkFileInput").click();
    });
    $("apkDropzone").addEventListener("dragover", (e) => {
      e.preventDefault();
      $("apkDropzone").classList.add("dragover");
    });
    $("apkDropzone").addEventListener("dragleave", () => {
      $("apkDropzone").classList.remove("dragover");
    });
    $("apkDropzone").addEventListener("drop", (e) => {
      e.preventDefault();
      $("apkDropzone").classList.remove("dragover");
      const file = e.dataTransfer?.files?.[0];
      if (file) uploadAndInstallApk(file);
    });
    $("apkFileInput").addEventListener("change", () => {
      const file = $("apkFileInput").files?.[0];
      if (file) uploadAndInstallApk(file);
    });
  }

  // BLE Remote Pair / Find, Matrix Recovery, Startup Show
  async function triggerPairRemote(force = true) {
    try {
      const r = await api("/api/remote/pair", "POST", { force });
      showToast(r.ok !== false ? "Запущен автопоиск штатного BLE-пульта YNDX..." : (r.error || "Не удалось запустить поиск"), r.ok === false);
    } catch (e) { showToast("Ошибка BLE-поиска: " + e.message, true); }
  }
  async function triggerForgetRemote() {
    try {
      const r = await api("/api/remote/forget", "POST", {});
      showToast(r.ok !== false ? "Память пультов очищена — удерживайте «Домой» и «−» на пульте" : (r.error || "Не удалось очистить сопряжение"), r.ok === false);
    } catch (e) { showToast("Ошибка сброса пульта: " + e.message, true); }
  }
  async function triggerFindRemote() {
    try {
      const r = await api("/api/remote/find", "POST", {});
      showToast(r.ok !== false ? "Отправлен звуковой сигнал поиска на BLE-пульт" : (r.error || "Пульт не подключён"), r.ok === false);
    } catch (e) { showToast("Ошибка поиска пульта: " + e.message, true); }
  }
  if ($("btnPairBleRemote")) $("btnPairBleRemote").addEventListener("click", () => triggerPairRemote(true));
  if ($("btnWizPairBle")) $("btnWizPairBle").addEventListener("click", () => triggerPairRemote(true));
  if ($("btnForgetBleRemote")) $("btnForgetBleRemote").addEventListener("click", triggerForgetRemote);
  if ($("btnWizForgetBle")) $("btnWizForgetBle").addEventListener("click", triggerForgetRemote);
  if ($("btnFindBleRemote")) $("btnFindBleRemote").addEventListener("click", triggerFindRemote);
  if ($("btnWizFindBle")) $("btnWizFindBle").addEventListener("click", triggerFindRemote);
  if ($("btnRemoteBtToggle")) $("btnRemoteBtToggle").addEventListener("click", () => $("btnQuickBt")?.click());

  if ($("btnRecoverScreen")) {
    $("btnRecoverScreen").addEventListener("click", async () => {
      try {
        const r = await api("/api/leds/recover", "POST", {});
        showToast(`Экранчик (fb5) переинициализирован (всего восстановлений: ${r.recoveries ?? 1})`);
      } catch (e) { showToast("Ошибка восстановления fb5: " + e.message, true); }
    });
  }
  if ($("btnStartupShow")) {
    $("btnStartupShow").addEventListener("click", async () => {
      try {
        await api("/api/system/startup_show", "POST", { force: true });
        showToast("Запущено стартовое свето-звуковое шоу!");
      } catch (e) { showToast("Ошибка запуска шоу: " + e.message, true); }
    });
  }
  if ($("btnActivateIme")) {
    $("btnActivateIme").addEventListener("click", async () => {
      try {
        const r = await api("/api/system/ime", "POST", {});
        if (r && r.ok) {
          showToast("Клавиатура OpenStation включена и активна на ТВ");
        } else {
          showToast("Не удалось найти OpenStationIME — проверьте OTA-обновление", true);
        }
      } catch (e) { showToast("Ошибка активации клавиатуры: " + e.message, true); }
    });
  }

  function stopHttpFallbackPoll() {
    clearInterval(httpPollTimer);
    httpPollTimer = null;
  }

  function startHttpFallbackPoll() {
    if (httpPollTimer) return;
    httpPollTimer = setInterval(async () => {
      if (document.hidden) return;
      if (ws && ws.readyState === 1 && (Date.now() - lastWsMsgAt) < 12000) {
        stopHttpFallbackPoll();
        return;
      }
      try {
        const s = await api("/api/status");
        setConn(true);
        applyTelemetry(s, state === null);
      } catch {}
    }, 3500);
  }

  function renderSearchSources(result) {
    const box = $("searchSources");
    if (!box || !result?.ok) return;
    box.replaceChildren();
    box.hidden = false;
    const title = document.createElement("strong");
    title.textContent = "Источники поиска · " + (result.engine === "google_search" ? "Google" : "OpenAI");
    box.appendChild(title);
    const answer = document.createElement("p");
    const text = result.answer || "";
    const links = /\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)/g;
    let start = 0;
    for (const match of text.matchAll(links)) {
      answer.appendChild(document.createTextNode(text.slice(start, match.index)));
      const link = document.createElement("a");
      link.textContent = match[1];
      link.href = match[2];
      link.target = "_blank";
      link.rel = "noopener noreferrer";
      answer.appendChild(link);
      start = match.index + match[0].length;
    }
    answer.appendChild(document.createTextNode(text.slice(start)));
    box.appendChild(answer);
    for (const source of result.results || []) {
      try {
        const url = new URL(source.url);
        if (!["https:", "http:"].includes(url.protocol)) continue;
        const row = document.createElement("div");
        const link = document.createElement("a");
        link.href = url.href;
        link.textContent = source.title || url.hostname;
        link.target = "_blank";
        link.rel = "noopener noreferrer";
        row.appendChild(link);
        box.appendChild(row);
      } catch {}
    }
    if (result.engine === "google_search" && result.searchSuggestionsHtml) {
      const suggestions = document.createElement("iframe");
      suggestions.title = "Предложения Google Search";
      suggestions.setAttribute("sandbox", "allow-popups allow-popups-to-escape-sandbox");
      suggestions.srcdoc = result.searchSuggestionsHtml;
      suggestions.style.cssText = "width:100%;height:160px;border:0";
      box.appendChild(suggestions);
    }
  }

  let wsHadDisconnect = false;

  function connectWs() {
    clearTimeout(wsReconnectTimer);
    wsReconnectTimer = null;
    clearInterval(wsWatchdogTimer);
    wsWatchdogTimer = null;
    if (ws) {
      ws.onopen = null;
      ws.onclose = null;
      ws.onerror = null;
      ws.onmessage = null;
      try {
        if (ws.readyState === 0 || ws.readyState === 1) ws.close();
      } catch {}
      ws = null;
    }
    const proto = location.protocol === "https:" ? "wss://" : "ws://";
    ws = new WebSocket(proto + location.host + "/ws");
    ws.binaryType = "arraybuffer";
    ws.onopen = () => {
      lastWsMsgAt = Date.now();
      stopHttpFallbackPoll();
      api("/api/assistant/search_sources").then(renderSearchSources).catch(() => {});
      api("/api/assistant/agents").then((st) => {
        if (st?.active?.running) renderAgentBanner(st.active.agent, st.active.lastStep || st.active.goal, st.active.step, st.active.maxSteps, st.active.model, true);
        else renderAgentBanner("", "", 0, 0, "", false);
      }).catch(() => {});
    };
    ws.onerror = () => {
      try { ws?.close(); } catch {}
    };
    ws.onclose = () => {
      wsHadDisconnect = true;
      setConn(false);
      startHttpFallbackPoll();
      clearInterval(wsWatchdogTimer);
      wsWatchdogTimer = null;
      if (!wsReconnectTimer) {
        wsReconnectTimer = setTimeout(connectWs, 2000);
      }
    };
    wsWatchdogTimer = setInterval(() => {
      if (!document.hidden && ws && ws.readyState === 1 && lastWsMsgAt > 0 && (Date.now() - lastWsMsgAt) > 35000) {
        try { ws.close(); } catch {}
      }
    }, 10000);
    ws.onmessage = (ev) => {
      lastWsMsgAt = Date.now();
      stopHttpFallbackPoll();
      if (typeof ev.data === "string") {
        try {
          const msg = JSON.parse(ev.data);
          if (msg.type === "telemetry") {
            setConn(true);
            const shouldPop = state === null || (wsHadDisconnect && !configPushInFlight && !saveTimer && dirtySections.size === 0);
            wsHadDisconnect = false;
            applyTelemetry(msg.data, shouldPop);
          } else if (msg.type === "alarm_fired" || msg.type === "timer_fired") {
            showToast(msg.type === "alarm_fired"
              ? `Будильник ${msg.time || ""} ${msg.label || ""}`
              : `Таймер «${msg.label || ""}» сработал`);
          } else if (msg.type === "ota") {
            if (state) state.ota = msg.data;
            applyOtaState(msg.data, state?.firmwareVersion);
            if (msg.data?.state === "up_to_date" && msg.data?.progressPct === 100 && !msg.data?.updateAvailable && otaPendingRestart) {
              otaPendingRestart = false;
              showToast("Прошивка обновлена до v" + (msg.data.installedVersion || "2.0.21"));
              if (isPostOtaValid(state) && $("wizardModal")?.style.display !== "flex") {
                openWizard(1);
              }
            }
          } else if (msg.type === "search_sources") {
            renderSearchSources(msg);
          } else if (msg.type === "agent_event") {
            const running = msg.kind === "start" || msg.kind === "step" || msg.kind === "stopping";
            renderAgentBanner(msg.agent || "", msg.text || "", msg.step || 0, msg.maxSteps || 0, msg.model || "", running);
            if (msg.kind === "done" || msg.kind === "error" || msg.kind === "stopped") {
              showToast(`Агент ${msg.agent || ""}: ${String(msg.text || "").slice(0, 90)}`);
            }
          } else if (msg.type === "assistant_event") {
            const fakeAst = Object.assign({}, state?.assistant || {}, {
              state: msg.state || "idle",
              active: !["idle", "error"].includes(msg.state || "idle"),
              lastError: msg.lastError || ""
            });
            if (state) state.assistant = fakeAst;
            applyAliceBanner(msg.state || "idle", fakeAst, state?.config?.assistant);
            updateAliceLiveBox(msg.liveUser || "", msg.liveModel || "");
            if (msg.kind === "message" && msg.text) {
              appendAliceHistoryItem(msg.role || "model", msg.text);
            } else if (msg.kind === "tool_call" && msg.text) {
              appendAliceHistoryItem("tool", msg.text);
            } else if (msg.kind === "error" && msg.text) {
              showToast("Алиса: " + msg.text, true);
            }
          } else if (msg.type === "zigbee" && msg.zigbee) {
            applyZigbeeState(msg.zigbee);
          } else if (msg.type === "plugin_event") {
            window.osPlugins?.refresh?.(true);
          }
        } catch {}
      }
    };
  }
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden && (!ws || ws.readyState > 1)) {
      connectWs();
    }
  });

  function buildAssistantTestBody(pid, source) {
    if (pid === "chatgpt_oauth") {
      const proxy = $("astOauthProxy")?.value.trim() || state?.config?.assistant?.openaiOauthProxy || "smart-auto";
      // A settings test must prove the selected model answered. The
      // onboarding wizard also supports accounts using text plus speech.
      if (source !== "wiz") {
        const probeVoiceModel = $("astOauthRealtimeModel")?.value ||
          state?.config?.assistant?.openaiOauthRealtimeModel || "gpt-realtime-1.5";
        return { probeVoiceModel };
      }
      return { openaiOauthProxy: proxy };
    }
    const isOpenAi = pid === "openai";
    const key = $(source === "wiz" ? "wizApiKey" : "astApiKey")?.value.trim() || "";
    const body = {};
    if (isOpenAi) {
      if (key) body.openaiApiKey = key;
      if (source === "wiz") {
        if (state?.config?.assistant?.openaiModel) body.openaiModel = state.config.assistant.openaiModel;
      } else {
        body.openaiModel = $("astModel")?.value.trim() || $("astOpenAiModel")?.value || "";
      }
      if (providerEntry(pid).routeSupported === true && source !== "wiz") {
        const proxy = $("astOpenAiProxyHost")?.value.trim() || "";
        if (proxy) body.openaiProxyHost = proxy;
      }
    } else {
      if (key) body.geminiApiKey = key;
      body.geminiModel = (source === "wiz" ? state?.config?.assistant?.geminiModel : $("astModel")?.value.trim()) || state?.config?.assistant?.geminiModel || GEMINI_MODEL;
      const proxyEl = source === "wiz" ? $("wizProxyHost") : $("astProxyHost");
      body.geminiProxyHost = proxyEl ? proxyEl.value.trim() : "smart-auto";
    }
    return body;
  }

  async function runAssistantTest(provider, body, targetEl) {
    const pid = provider === "openai" ? "openai" : (provider === "chatgpt_oauth" ? "chatgpt_oauth" : "gemini");
    const label = pid === "chatgpt_oauth"
      ? "ChatGPT OAuth"
      : (providerEntry(pid).label || (pid === "openai" ? "OpenAI Realtime" : "Gemini Live"));
    const isBanner = !!(targetEl && targetEl.classList.contains("status-banner"));
    if (targetEl) {
      setSpriteText(targetEl, "hourglass", `Проверка связи (${label})...`);
      if (isBanner) targetEl.className = "status-banner warn";
    }
    const show = (text, cls, failed) => {
      if (targetEl) {
        setSpriteText(targetEl, failed ? "cross" : "check", text);
        if (isBanner) targetEl.className = "status-banner " + cls;
      }
      if (isBanner) showToast(text, failed, failed ? "cross" : "check");
    };
    try {
      const r = await api("/api/assistant/test", "POST", Object.assign({ provider: pid }, body || {}));
      if (r.ok) {
        if (pid === "chatgpt_oauth" && body?.probeVoiceModel) {
          const match = r.realtime === true && r.model === body.probeVoiceModel;
          if (!match) {
            show("Сервер не подтвердил выбранную голосовую модель.", "err", true);
            return { ...r, ok: false };
          }
          show(`Подключена ${r.model} · ${r.latencyMs} мс`, "ok", false);
        } else if (pid === "chatgpt_oauth") {
          const msg = r.note
            ? `ChatGPT OAuth работает (${r.latencyMs} мс) · ${r.note}`
            : `ChatGPT Realtime работает (${r.latencyMs} мс)`;
          show(msg, "ok", false);
        } else {
          show(`Связь работает (${r.latencyMs} мс)`, "ok", false);
        }
      } else {
        show(`Ошибка${r.code ? " (" + r.code + ")" : ""}: ${r.error || "нет ответа"}`, "err", true);
      }
      return r;
    } catch (e) {
      show("Ошибка проверки: " + e.message, "err", true);
      return null;
    }
  }

  const WIZ_PROMPTS = {
    universal: "Ты — девушка, голосовая помощница Алиса на умной колонке Яндекс Станция Макс с открытой прошивкой OpenStation Max (полный root-доступ и живой доступ в интернет). Отвечай по-русски живо, дружелюбно, естественно и кратко (1-3 предложения, если не просят подробнее). Обязательно используй локальные инструменты: web_search, get_weather, fetch_url, set_volume, set_eq_preset, set_audio_route, set_led_ring, manage_timer, tv_hdmi_cec, remote_control, music_control и manage_apps.",
    concise: "Ты — голосовой ассистент Алиса на Станции Макс. Отвечай максимально кратко и по делу на русском языке (1-2 предложения), сразу выполняй команды управления музыкой, громкостью, ТВ, подсветкой и поиском через доступные инструменты.",
    witty: "Ты — весёлая и остроумная Алиса на Станции Макс. Общайся по-русски тепло, живо и иногда с лёгкой шуткой, оставаясь полезной и используя все встроенные инструменты колонки для музыки, погоды, ТВ и умного дома."
  };
  function matchPromptPresetKey(prompt) {
    const p = (prompt || "").trim();
    if (!p) return "";
    for (const [k, v] of Object.entries(WIZ_PROMPTS)) {
      if (p === v) return k;
    }
    if (
      p.startsWith("Ты — девушка, голосовая помощница ") ||
      p.includes("с открытой прошивкой OpenStation Max (полный root-доступ и живой доступ в интернет)")
    ) {
      return "universal";
    }
    if (p.includes("Отвечай максимально кратко и по делу на русском языке (1-2 предложения)")) {
      return "concise";
    }
    if (p.includes("иногда с лёгкой шуткой, оставаясь полезной")) {
      return "witty";
    }
    return "";
  }
  function syncPromptPresetButtons(prompt) {
    const key = matchPromptPresetKey(prompt);
    document.querySelectorAll("#wizPromptPresets .seg, #astPromptPresets .seg").forEach((b) => {
      b.classList.toggle("active", b.dataset.preset === key);
    });
  }

  const WIZ_TOTAL_STEPS = 7;
  const WIZ_PALETTES = [
    [[56, 189, 248], [16, 185, 129]],
    [[34, 211, 238], [59, 130, 246]],
    [[99, 102, 241], [245, 158, 11]],
    [[139, 92, 246], [232, 198, 134]],
    [[236, 72, 153], [59, 130, 246]],
    [[0, 212, 255], [16, 185, 129]],
    [[16, 185, 129], [251, 191, 36]]
  ];
  const wizWaveBars = new Float32Array(22);
  let wizAuroraMix = [56, 189, 248, 16, 185, 129];

  function hexToRgbTuple(hex) {
    const m = /^#?([0-9a-f]{6})$/i.exec((hex || "").trim());
    if (!m) return [0, 212, 255];
    const v = parseInt(m[1], 16);
    return [(v >> 16) & 255, (v >> 8) & 255, v & 255];
  }

  function spawnWizConfetti() {
    const cols = ["#e8c686", "#38bdf8", "#10b981", "#ec4899", "#a78bfa", "#ffffff"];
    wizConfetti = Array.from({ length: 44 }, () => ({
      x: 0.15 + Math.random() * 0.70,
      y: 0.20 + Math.random() * 0.25,
      vx: (Math.random() - 0.5) * 0.012,
      vy: -0.008 - Math.random() * 0.010,
      size: 3 + Math.random() * 4,
      rot: Math.random() * Math.PI * 2,
      vr: (Math.random() - 0.5) * 0.18,
      color: cols[(Math.random() * cols.length) | 0],
      alpha: 1
    }));
  }

  function ensureCanvasSize(canvas) {
    if (!canvas) return null;
    const rect = canvas.getBoundingClientRect();
    if (!rect.width || !rect.height) return null;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const w = Math.max(1, Math.round(rect.width * dpr));
    const h = Math.max(1, Math.round(rect.height * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
    return { w, h, dpr };
  }

  function drawWizAurora(t) {
    const c = $("wizAuroraCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const tgt = WIZ_PALETTES[Math.max(0, Math.min(WIZ_TOTAL_STEPS - 1, wizStep - 1))];
    const tr = [tgt[0][0], tgt[0][1], tgt[0][2], tgt[1][0], tgt[1][1], tgt[1][2]];
    for (let i = 0; i < 6; i++) wizAuroraMix[i] += (tr[i] - wizAuroraMix[i]) * 0.08;

    const c1 = `rgba(${wizAuroraMix[0] | 0},${wizAuroraMix[1] | 0},${wizAuroraMix[2] | 0},0.22)`;
    const c2 = `rgba(${wizAuroraMix[3] | 0},${wizAuroraMix[4] | 0},${wizAuroraMix[5] | 0},0.18)`;

    const x1 = w * (0.28 + Math.sin(t * 0.45) * 0.16);
    const y1 = h * (0.22 + Math.cos(t * 0.35) * 0.12);
    const g1 = ctx.createRadialGradient(x1, y1, 0, x1, y1, Math.max(w, h) * 0.55);
    g1.addColorStop(0, c1);
    g1.addColorStop(1, "rgba(0,0,0,0)");
    ctx.fillStyle = g1;
    ctx.fillRect(0, 0, w, h);

    const x2 = w * (0.76 + Math.cos(t * 0.38) * 0.14);
    const y2 = h * (0.78 + Math.sin(t * 0.42) * 0.14);
    const g2 = ctx.createRadialGradient(x2, y2, 0, x2, y2, Math.max(w, h) * 0.52);
    g2.addColorStop(0, c2);
    g2.addColorStop(1, "rgba(0,0,0,0)");
    ctx.fillStyle = g2;
    ctx.fillRect(0, 0, w, h);

    if (wizConfetti.length) {
      for (const p of wizConfetti) {
        p.x += p.vx;
        p.y += p.vy;
        p.vy += 0.00035;
        p.rot += p.vr;
        p.alpha -= 0.007;
        if (p.alpha <= 0) continue;
        ctx.save();
        ctx.translate(p.x * w, p.y * h);
        ctx.rotate(p.rot);
        ctx.globalAlpha = Math.max(0, p.alpha);
        ctx.fillStyle = p.color;
        ctx.fillRect(-p.size * 0.6, -p.size * 0.35, p.size * 1.2, p.size * 0.7);
        ctx.restore();
      }
      wizConfetti = wizConfetti.filter((p) => p.alpha > 0);
    }
  }

  function drawWizOrb(t) {
    const c = $("wizOrbCanvas");
    if (!c) return;
    const ctx = c.getContext("2d");
    const w = c.width, h = c.height, cx = w * 0.5, cy = h * 0.5;
    ctx.clearRect(0, 0, w, h);

    const astState = state?.assistant?.state || "idle";
    const rms = Number(state?.audio?.engine?.monoRms || 0);
    const amp = Math.min(1, rms / 1800);
    const R = w * (0.44 + amp * 0.03);

    // 1. Glossy 3D obsidian carbon sphere body
    const bodyGrad = ctx.createRadialGradient(
      cx - R * 0.34, cy - R * 0.36, R * 0.04,
      cx, cy, R
    );
    bodyGrad.addColorStop(0, "rgba(46, 48, 56, 0.98)");
    bodyGrad.addColorStop(0.45, "rgba(12, 13, 17, 0.99)");
    bodyGrad.addColorStop(1, "rgba(2, 2, 4, 1)");
    ctx.fillStyle = bodyGrad;
    ctx.beginPath();
    ctx.arc(cx, cy, R, 0, Math.PI * 2);
    ctx.fill();

    // Subtle metallic studio rim
    ctx.strokeStyle = astState === "listening" ? "rgba(186, 230, 253, 0.55)"
      : astState === "speaking" ? "rgba(224, 231, 255, 0.55)"
      : astState === "thinking" ? "rgba(253, 230, 138, 0.50)"
      : "rgba(255, 255, 255, 0.16)";
    ctx.lineWidth = Math.max(1, w * 0.015);
    ctx.beginPath();
    ctx.arc(cx, cy, R - 0.5, 0, Math.PI * 2);
    ctx.stroke();

    // 2. Curved 3D Spherical Halftone Dot Matrix + sweeping specular lobes
    const N = 6;
    const thetaMax = 1.02;
    const invSinMax = 1 / Math.sin(thetaMax);
    const maxEnv = 0.87;
    const tW = t * (astState === "thinking" ? 2.6 : astState === "idle" ? 0.95 : 1.7);
    const l1x = Math.cos(tW) * 0.48, l1y = Math.sin(tW * 0.72 - 0.35) * 0.48 - 0.10;
    const l2x = Math.sin(tW * 0.8 + 1.85) * 0.54, l2y = Math.cos(tW + 0.9) * 0.44 + 0.06;
    const breath = 0.58 + 0.42 * Math.sin(tW + 0.25);
    const voiceBoost = astState !== "idle" ? (0.35 + amp * 0.65) : 0;

    for (let j = -N; j <= N; j++) {
      for (let i = -N; i <= N; i++) {
        const gx = i / N, gy = j / N;
        const r = Math.hypot(gx, gy);
        if (r > 1.03) continue;
        const angR = r * thetaMax;
        const sx = r > 1e-4 ? (gx / r) * Math.sin(angR) : 0;
        const sy = r > 1e-4 ? (gy / r) * Math.sin(angR) : 0;
        const sz = Math.cos(angR);
        const nx = sx * invSinMax * maxEnv;
        const ny = sy * invSinMax * maxEnv;
        const r2d = Math.hypot(nx, ny);
        if (r2d > maxEnv) continue;

        const d1 = (sx - l1x) ** 2 + (sy - l1y) ** 2;
        const d2 = (sx - l2x) ** 2 + (sy - l2y) ** 2;
        const caustic = (1.12 * Math.exp(-d1 * 7) + 0.95 * Math.exp(-d2 * 6.5)) * (0.32 + 0.68 * breath)
          + voiceBoost * Math.exp(-r2d * r2d * 4.0);
        const rimFade = Math.pow(Math.max(0, Math.min(1, (maxEnv - r2d) / 0.18)), 0.75);
        const inten = Math.max(0, Math.min(1, (0.14 + caustic) * rimFade));

        const px = cx + nx * R;
        const py = cy + ny * R;
        const dr = R * 0.056 * (0.48 + 0.52 * sz) * (0.46 + 0.54 * Math.pow(inten, 0.65));
        const lum = (24 + 231 * Math.pow(inten, 0.88)) | 0;
        const alpha = (0.38 + 0.62 * Math.pow(inten, 0.55) * rimFade).toFixed(2);
        ctx.fillStyle = astState === "listening" && inten > 0.45
          ? `rgba(${(lum * 0.82) | 0},${(lum * 0.95) | 0},${lum},${alpha})`
          : `rgba(${lum},${lum},${lum},${alpha})`;
        ctx.beginPath();
        ctx.arc(px, py, Math.max(0.7, dr), 0, Math.PI * 2);
        ctx.fill();
      }
    }
  }

  function drawWizMicWave(t) {
    if (wizStep !== 4) return;
    const c = $("wizMicWaveCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const eng = state?.audio?.engine || {};
    const ch = Array.isArray(eng.channelRms) ? eng.channelRms : [];
    const monoNorm = Math.min(1, Number(eng.monoRms || 0) / 1800);
    const n = wizWaveBars.length;
    const stepX = w / n;
    const barW = Math.max(3, stepX * 0.56);

    for (let i = 0; i < n; i++) {
      const chVal = ch.length ? Math.min(1, Number(ch[i % ch.length] || 0) / 2000) : monoNorm;
      const env = Math.sin((i / (n - 1)) * Math.PI);
      const idle = 0.08 + 0.08 * Math.abs(Math.sin(t * 2.4 + i * 0.45));
      const target = Math.max(idle, (monoNorm * 0.55 + chVal * 0.45) * (0.55 + 0.45 * env));
      wizWaveBars[i] += (target - wizWaveBars[i]) * 0.25;

      const bh = Math.max(3, wizWaveBars[i] * (h - 6));
      const bx = i * stepX + (stepX - barW) * 0.5;
      const by = (h - bh) * 0.5;
      const grad = ctx.createLinearGradient(0, by, 0, by + bh);
      grad.addColorStop(0, "#e8c686");
      grad.addColorStop(1, "#38bdf8");
      ctx.fillStyle = grad;
      if (ctx.roundRect) {
        ctx.beginPath();
        ctx.roundRect(bx, by, barW, bh, barW * 0.5);
        ctx.fill();
      } else {
        ctx.fillRect(bx, by, barW, bh);
      }
    }
  }

  function drawWizLedRing(t) {
    if (wizStep !== 6) return;
    const c = $("wizLedRingCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const cx = w / 2, cy = h / 2;
    const ringR = Math.min(w, h) * 0.36;
    const mode = $("wizRingMode")?.value || state?.config?.ledRing?.mode || "music";
    const rgb = hexToRgbTuple($("wizRingColor")?.value || state?.config?.ledRing?.color || "#00d4ff");
    const px = Array.isArray(state?.hardware?.ringPixels) ? state.hardware.ringPixels : [];
    const hasHw = px.length === 24 && px.some((p) => (p[0] + p[1] + p[2]) > 18);

    ctx.strokeStyle = "rgba(255,255,255,0.12)";
    ctx.lineWidth = Math.max(1.5, w * 0.02);
    ctx.beginPath();
    ctx.arc(cx, cy, ringR, 0, Math.PI * 2);
    ctx.stroke();

    for (let i = 0; i < 24; i++) {
      const ang = (i / 24) * Math.PI * 2 - Math.PI / 2;
      const lx = cx + Math.cos(ang) * ringR;
      const ly = cy + Math.sin(ang) * ringR;
      let r = rgb[0], g = rgb[1], b = rgb[2], alpha = 0.92;

      if (mode === "off") {
        r = 70; g = 80; b = 100; alpha = 0.25;
      } else if (hasHw) {
        r = px[i][0]; g = px[i][1]; b = px[i][2];
        const mag = Math.max(r, g, b);
        alpha = mag > 10 ? 0.95 : 0.20;
      } else if (mode === "rainbow" || mode === "music") {
        const hue = ((i / 24) * 360 + t * 90) % 360;
        const k = (n) => (n + hue / 30) % 12;
        const f = (n) => 255 * (1 - Math.max(-1, Math.min(k(n) - 3, 9 - k(n), 1)));
        r = f(0) | 0; g = f(8) | 0; b = f(4) | 0;
        if (mode === "music") {
          const beat = 0.55 + 0.45 * Math.sin(t * 5.2 + i * 0.65);
          alpha = Math.max(0.35, beat);
        }
      } else if (mode === "breathe") {
        alpha = 0.25 + 0.70 * (0.5 + 0.5 * Math.sin(t * 2.2));
      } else if (mode === "spinner") {
        const head = (t * 14) % 24;
        const dist = (i - head + 24) % 24;
        alpha = dist < 5 ? (1 - dist * 0.18) : 0.14;
      }

      if (alpha > 0.3) {
        const gg = ctx.createRadialGradient(lx, ly, 0, lx, ly, w * 0.08);
        gg.addColorStop(0, `rgba(${r},${g},${b},${alpha * 0.55})`);
        gg.addColorStop(1, "rgba(0,0,0,0)");
        ctx.fillStyle = gg;
        ctx.beginPath();
        ctx.arc(lx, ly, w * 0.08, 0, Math.PI * 2);
        ctx.fill();
      }
      ctx.fillStyle = `rgba(${r},${g},${b},${alpha})`;
      ctx.beginPath();
      ctx.arc(lx, ly, Math.max(2.5, w * 0.032), 0, Math.PI * 2);
      ctx.fill();
    }
  }

  function startWizardAnimLoop() {
    if (wizAnimRaf) return;
    const tick = (now) => {
      const modal = $("wizardModal");
      if (!modal || modal.style.display === "none") {
        wizAnimRaf = null;
        return;
      }
      const t = now * 0.001;
      drawWizAurora(t);
      drawWizOrb(t);
      drawWizMicWave(t);
      drawWizLedRing(t);
      wizAnimRaf = requestAnimationFrame(tick);
    };
    wizAnimRaf = requestAnimationFrame(tick);
  }

  function stopWizardAnimLoop() {
    if (wizAnimRaf) {
      cancelAnimationFrame(wizAnimRaf);
      wizAnimRaf = null;
    }
  }

  let lastAutoBleScanMs = 0;
  function setWizardStep(step) {
    const target = Math.max(1, Math.min(WIZ_TOTAL_STEPS, step));
    const enterCls = target >= wizPrevStep ? "enter-next" : "enter-prev";
    wizPrevStep = target;
    wizStep = target;
    if (wizStep === 1 && Date.now() - lastAutoBleScanMs > 20000) {
      lastAutoBleScanMs = Date.now();
      api("/api/remote/pair", "POST", { force: false }).catch(() => {});
    }
    document.querySelectorAll(".wiz-step-pill").forEach((b) => {
      const s = parseInt(b.dataset.step, 10);
      b.classList.toggle("active", s === wizStep);
      b.classList.toggle("done", s < wizStep);
      if (s === wizStep) {
        const rail = b.parentElement;
        rail.scrollLeft = b.offsetLeft - rail.offsetLeft - (rail.clientWidth - b.offsetWidth) / 2;
      }
    });
    for (let i = 1; i <= WIZ_TOTAL_STEPS; i++) {
      const p = $("wizStep" + i);
      if (!p) continue;
      p.classList.remove("active", "enter-next", "enter-prev");
      if (i === wizStep) {
        void p.offsetWidth;
        p.classList.add("active", enterCls);
      }
    }
    const body = $("wizStep" + wizStep)?.closest(".wizard-body");
    if (body) body.scrollTop = 0;
    if (wizStep === WIZ_TOTAL_STEPS) spawnWizConfetti();
    if ($("btnWizPrev")) $("btnWizPrev").style.visibility = wizStep > 1 ? "visible" : "hidden";
    if ($("btnWizNext")) $("btnWizNext").style.display = wizStep < WIZ_TOTAL_STEPS ? "inline-flex" : "none";
    if ($("btnWizFinish")) $("btnWizFinish").style.display = wizStep === WIZ_TOTAL_STEPS ? "inline-flex" : "none";
    if ($("wizProgressText")) $("wizProgressText").textContent = `Экран ${wizStep} из ${WIZ_TOTAL_STEPS}`;
    if ($("wizFooterFill")) $("wizFooterFill").style.width = `${Math.round((wizStep / WIZ_TOTAL_STEPS) * 100)}%`;
    if (state) syncWizardTelemetry(state, false);
  }

  function parseWizardHashStep() {
    const m = /^#wizard(?:\/([1-7]))?$/i.exec(location.hash || "");
    return m ? (parseInt(m[1], 10) || 1) : 0;
  }

  function openWizard(step = 1) {
    wizPopulatedOnce = false;
    wizPrevStep = step;
    if (state) syncWizardTelemetry(state, true);
    if ($("wizardModal")) $("wizardModal").style.display = "flex";
    setWizardStep(step);
    startWizardAnimLoop();
  }

  function closeWizard(rememberDismiss = true) {
    stopWizardAnimLoop();
    if ($("wizardModal")) $("wizardModal").style.display = "none";
    if (rememberDismiss) sessionStorage.setItem("os_wiz_dismissed", "1");
    if (state?.postOtaWizardPending) {
      state.postOtaWizardPending = false;
      state.postOtaWizardVersion = "";
      api("/api/setup/dismiss_ota_wizard", "POST", {}).catch(() => {});
    }
    if (parseWizardHashStep()) {
      try { history.replaceState(null, "", location.pathname + location.search); } catch {}
    }
  }

  function syncWizardTelemetry(d, populateFields) {
    const hw = d.hardware || {};
    const cfg = d.config || {};
    const ast = d.assistant || {};
    const ww = ast.wakeWord || {};
    const m = d.music || {};
    const fw = d.firmwareVersion || "2.0.21";

    if ($("wizFwBadge")) {
      $("wizFwBadge").textContent = `v${fw}`;
    }
    if ($("wizOtaBadge") && $("wizOtaBanner")) {
      const postOta = isPostOtaValid(d);
      const postVer = d.postOtaWizardVersion || fw;
      $("wizOtaBadge").style.display = postOta ? "inline-flex" : "none";
      $("wizOtaBadge").textContent = `OTA v${postVer}`;
      $("wizOtaBanner").style.display = postOta ? "block" : "none";
      if (postOta) {
        setSpriteText($("wizOtaBanner"), "sparkle", `Обновление до OpenStation Max v${postVer} успешно установлено! Просмотрите новые возможности: активный ADB Агент, обновлённая Алиса и 24-LED визуализация.`);
      }
    }
    if ($("sysAutoInfo")) {
      $("sysAutoInfo").textContent = `Версия v${fw} · Все службы работают автономно внутри станции (${d.ip || "local"}).`;
    }
    if ($("wizDiagIp")) $("wizDiagIp").textContent = d.ip || "127.0.0.1";
    if ($("wizDiagMdns")) $("wizDiagMdns").textContent = `${d.hostname || "station-max"}.local`;
    if ($("wizDiagHw")) {
      $("wizDiagHw").textContent = hw.fb5Present ? "Активен" : "Отключён";
    }
    if (cfg.assistant && !saveTimer && !configPushInFlight && !dirtySections.has("assistant")) {
      const storedPid = providerOf(cfg.assistant);
      if ($("astMode") && $("astMode").value !== (cfg.assistant.mode || "gemini")) {
        $("astMode").value = cfg.assistant.mode || "gemini";
      }
      if ($("wizProvider") && $("wizProvider").value !== storedPid) $("wizProvider").value = storedPid;
    }
    applyProviderFields(uiProviderMode(), {});
    const cleanAstName = (cfg.assistant?.name || "").trim() || "Алиса";
    const isAlisaWizard = cleanAstName.toLowerCase() === "алиса" || cleanAstName.toLowerCase() === "alisa";
    const wizAvail = Array.isArray(ww.availablePhrases) ? ww.availablePhrases : null;
    const wizHasStock = isAlisaWizard && (!wizAvail || wizAvail.length > 0);
    const wizStockActive = isAlisaWizard && ww.engine === "stock";
    const activePhrase = (ww.phrase === "яндекс" || cfg.assistant?.wakePhrase === "yandex") ? "яндекс" : "алиса";
    const activePhraseName = wizStockActive && activePhrase === "яндекс" ? "Яндекс" : cleanAstName;
    lastWakeWordStatus = ww;
    syncWakePhraseUI(cfg.assistant?.wakePhrase || "alisa");
    syncWakePhraseVisibility(wizHasStock);
    if ($("wizDiagMic")) {
      $("wizDiagMic").textContent = ww.ready
        ? (ww.stockFallback ? `Фраза «${cleanAstName}» (резерв KWS)` : `Фраза «${activePhraseName}» активна`)
        : (ww.status || "Выкл");
    }
    if ($("wizWakeLabel")) {
      $("wizWakeLabel").textContent = wizStockActive
        ? `Откликаться на «${activePhraseName}» (штатный Yandex-споттер)`
        : (ww.stockFallback
          ? `Откликаться на слово «${cleanAstName}» (резерв OpenStation KWS)`
          : `Откликаться на слово «${cleanAstName}»`);
    }
    document.querySelectorAll("#wizNamePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.aname || "").toLowerCase() === cleanAstName.toLowerCase());
    });

    const curPrompt = (cfg.assistant?.systemPrompt || "").trim();
    syncPromptPresetButtons(curPrompt);

    const agentOn = cfg.assistant ? (cfg.assistant.agentMode !== false) : true;
    if ($("wizAgentStep1")) $("wizAgentStep1").checked = agentOn;
    if ($("wizAgentStep2")) $("wizAgentStep2").checked = agentOn;
    if ($("wizAgentHint")) {
      $("wizAgentHint").textContent = agentOn
        ? "Ассистент управляет ADB, настройками Android TV и может сам перезагружать демон."
        : "Агентный ADB-режим выключен (оставлены базовые инструменты и музыка).";
    }

    const monoRms = Math.round(Number(d.audio?.engine?.monoRms || 0));
    if ($("wizMicLiveText")) {
      $("wizMicLiveText").textContent = `${monoRms} RMS · ${micInputLabel(d.audio?.engine)}`;
    }

    const dnsHost = d.privateDnsHost || "";
    const dnsMode = d.privateDnsMode || "";
    if ($("dnsCurrent")) {
      let curTxt = dnsMode === "hostname" && dnsHost
        ? `Текущая настройка: ${dnsHost}` : dnsMode === "off"
          ? "Текущая настройка: защищённый DNS выключен" : "Текущая настройка: DNS системы (авто)";
      if (d.privateDnsAutoBest && d.privateDnsAutoBest === dnsHost && d.privateDnsGeminiOk) {
        const msPart = (d.privateDnsPingMs >= 0) ? ` · ${d.privateDnsPingMs} мс` : "";
        curTxt += ` (Gemini OK${msPart})`;
      }
      $("dnsCurrent").textContent = curTxt;
    }
    if ($("sysAutoDns") && document.activeElement !== $("sysAutoDns")) {
      $("sysAutoDns").checked = d.config?.network?.autoDns !== false;
    }
    if ($("sysDnsChoice")) {
      const choice = $("sysDnsChoice");
      const known = Array.from(choice.options).some(o => o.value === dnsHost);
      const targetVal = dnsMode === "hostname" ? (known ? dnsHost : "custom") : (dnsMode === "off" ? "off" : "opportunistic");
      const serverSig = `${dnsMode}|${dnsHost}`;
      if (!choice.dataset.initialized) {
        choice.value = targetVal;
        if (dnsMode === "hostname" && !known && $("sysDnsHost")) $("sysDnsHost").value = dnsHost;
        if ($("sysDnsHost")) $("sysDnsHost").hidden = choice.value !== "custom";
        choice.dataset.initialized = "1";
        choice.dataset.lastServerSig = serverSig;
        setTimeout(() => checkDnsLatency(false), 0);
      } else if (choice.dataset.lastServerSig !== serverSig) {
        // Server DNS actually changed (e.g. Apply or Auto-DNS): resync control
        choice.dataset.lastServerSig = serverSig;
        dnsChoiceDirty = false;
        if (document.activeElement !== choice && document.activeElement !== $("sysDnsHost")) {
          choice.value = targetVal;
          if (dnsMode === "hostname" && !known && $("sysDnsHost")) $("sysDnsHost").value = dnsHost;
          if ($("sysDnsHost")) $("sysDnsHost").hidden = choice.value !== "custom";
        }
      } else if (!dnsChoiceDirty && document.activeElement !== choice && document.activeElement !== $("sysDnsHost")) {
        choice.value = targetVal;
        if ($("sysDnsHost")) $("sysDnsHost").hidden = choice.value !== "custom";
      }
    }
    if ($("wizDnsHost") && document.activeElement !== $("wizDnsHost") && dnsHost) {
      $("wizDnsHost").value = dnsHost;
    }
    syncTimezoneControls();
    if ($("wizNetBanner")) {
      const dnsLabel = dnsMode === "hostname" && dnsHost ? `DNS: ${dnsHost}` : dnsMode === "off" ? "Защищённый DNS: выкл." : "DNS: авто";
      setSpriteText($("wizNetBanner"), "check", `Автономный режим · IP: ${d.ip || "local"} · ${dnsLabel}`);
    }

    const ota = d.ota || {};
    if ($("wizOtaLiveText")) {
      let otaMsg = `Текущая версия: v${fw} · Нажмите «Проверить обновления».`;
      let otaCls = "status-banner";
      let otaSprite = "";
      if (ota.busy) {
        otaMsg = `${ota.progressText || "Загрузка обновления..."} (${ota.progressPct || 0}%)`;
        otaCls = "status-banner warn";
        otaSprite = "hourglass";
      } else if (ota.updateAvailable && ota.latestVersion) {
        otaMsg = `Доступна новая версия v${ota.latestVersion}${ota.changelog ? ": " + ota.changelog : ""}`;
        otaCls = "status-banner live";
        otaSprite = "download";
      } else if (ota.error) {
        otaMsg = `${ota.error}`;
        otaCls = "status-banner warn";
        otaSprite = "warn";
      } else if (ota.state === "up_to_date") {
        otaMsg = `Установлена актуальная версия OpenStation Max v${fw}`;
        otaCls = "status-banner ok";
        otaSprite = "check";
      }
      setSpriteText($("wizOtaLiveText"), otaSprite, otaMsg);
      $("wizOtaLiveText").className = otaCls;
    }
    if ($("btnWizOtaInstall")) {
      $("btnWizOtaInstall").style.display = (ota.updateAvailable && !ota.busy) ? "inline-flex" : "none";
    }
    if ($("btnWizOtaCheck")) {
      $("btnWizOtaCheck").disabled = !!ota.busy;
    }

    if ($("wizMusicBanner")) {
      if (m.hasAuth) {
        setSpriteText($("wizMusicBanner"), "check", `Яндекс Музыка: @${m.userLogin || "OK"}${m.hasPlus ? " · Плюс" : ""}`);
        $("wizMusicBanner").className = "status-banner ok";
      } else {
        $("wizMusicBanner").textContent = "Аккаунт Яндекс Музыки не подключён — выполните вход по QR-коду на экране станции (ТВ).";
        $("wizMusicBanner").className = "status-banner warn";
      }
    }

    const curColor = ($("wizRingColor")?.value || cfg.ledRing?.color || "#00d4ff").toLowerCase();
    document.querySelectorAll("#wizColorSwatches .wiz-swatch").forEach((b) => {
      b.classList.toggle("active", (b.dataset.color || "").toLowerCase() === curColor);
    });
    if ($("wizLedStudioTitle")) {
      const bri = hw.effectiveBrightness ?? cfg.ledRing?.brightness;
      $("wizLedStudioTitle").textContent = bri !== undefined ? `24 RGB LED Кольцо · Яркость ${Math.round((bri / 255) * 100)}%` : "24 RGB LED Кольцо";
    }

    if ($("wizGeminiBanner")) {
      const wPid = providerOf({ mode: $("wizProvider")?.value || cfg.assistant?.mode });
      const wProv = providerEntry(wPid);
      const wKeySet = providerKeySet(wPid, cfg.assistant);
      const keyRequired = requiresVoiceKey(wPid, cfg.assistant);
      const wIsOauth = wPid === "gemini" && cfg.assistant?.routing === "chatgpt_oauth";
      const wOauthLogged = !!d.assistant?.chatgptOAuth?.loggedIn;
      const deepSeek = wPid === "gemini" ? deepSeekStatus(cfg.assistant) : null;
      const wSig = [wPid, wKeySet, keyRequired, wIsOauth, wOauthLogged, wProv.keyLabel || "", deepSeek?.text].join(":");
      if (wSig !== wizBannerSig) {
        wizBannerSig = wSig;
        if (deepSeek) {
          $("wizGeminiBanner").className = "status-banner " + (deepSeek.target ? "warn" : "ok");
          $("wizGeminiBanner").textContent = deepSeek.text + " · Настройки в разделе «Алиса → Обработка запросов».";
        } else if (wIsOauth) {
          $("wizGeminiBanner").className = "status-banner " + (wOauthLogged ? "ok" : "warn");
          $("wizGeminiBanner").textContent = wOauthLogged
            ? "✓ Вход в ChatGPT (OAuth) выполнен — ключ Gemini не требуется."
            : "Выбран режим ChatGPT по подписке (OAuth). Выполните вход в разделе «Алиса → Модель и способ подключения».";
        } else {
          $("wizGeminiBanner").className = "status-banner" + (wKeySet ? " ok" : "");
          $("wizGeminiBanner").textContent = wKeySet
            ? `✓ ${wProv.keyLabel || "Ключ"} сохранён. Нажмите «Сохранить и проверить связь», чтобы проверить подключение.`
            : !keyRequired ? "Для местных команд ключ Gemini не нужен. Режим обработки запросов выбирается в настройках ассистента."
            : `Укажите ${wProv.keyLabel || "API-ключ ассистента"}${wPid === "gemini" ? " (бесплатно на aistudio.google.com/apikey)" : ""} и нажмите «Сохранить и проверить связь».`;
        }
      }
    }

    if ($("wizChecklist")) {
      const cPid = providerOf(cfg.assistant);
      const cProv = providerEntry(cPid);
      const cKeySet = providerKeySet(cPid, cfg.assistant);
      const cIsOauth = cPid === "gemini" && cfg.assistant?.routing === "chatgpt_oauth";
      const cOauthLogged = !!d.assistant?.chatgptOAuth?.loggedIn;
      const deepSeek = deepSeekStatus(cfg.assistant);
      const checks = [
        { ok: true, txt: "Станция в сети и готова" },
        deepSeek ? { ok: !deepSeek.target, txt: deepSeek.text } : cIsOauth
          ? { ok: cOauthLogged, txt: cOauthLogged ? "ChatGPT по подписке (OAuth) подключён" : "ChatGPT (OAuth): требуется вход в разделе «Алиса»" }
          : (!cKeySet && !requiresVoiceKey(cPid, cfg.assistant)
            ? { ok: true, txt: "Для местных команд ключ Gemini не нужен" }
            : { ok: cKeySet, txt: cKeySet ? `Ключ (${cleanAstName} / ${cProv.label || "Gemini"}) задан` : `${cProv.keyLabel || "Ключ ассистента"} не задан (Шаг 4)` }),
        { ok: !!ww.ready, txt: ww.ready ? `Отклик на фразу «${cleanAstName}» активен` : "Отклик на фразу выключен" },
        { ok: agentOn, txt: agentOn ? "Агент ADB активен по стоку" : "Агент ADB выключен (опц.)" },
        { ok: !!m.hasAuth, txt: m.hasAuth ? `Яндекс Музыка: @${m.userLogin || "OK"}` : "Яндекс Музыка: без входа (опц.)" }
      ];
      // textContent via setSpriteText: userLogin comes from the music account and must not be parsed as HTML
      $("wizChecklist").replaceChildren(...checks.map((c) => {
        const el = document.createElement("div");
        el.className = `wiz-check-item ${c.ok ? "ok" : "warn"}`;
        setSpriteText(el, c.ok ? "check" : "dot_idle", c.txt);
        return el;
      }));
    }

    if ((populateFields || !wizPopulatedOnce) && cfg.assistant) {
      wizPopulatedOnce = true;
      const wCfg = cfg.assistant;
      const wPid = providerOf(wCfg);
      const wProv = providerEntry(wPid);
      if ($("wizName") && document.activeElement !== $("wizName")) $("wizName").value = wCfg.name || "Алиса";
      if ($("wizProvider") && !saveTimer && !configPushInFlight) $("wizProvider").value = wPid;
      if ($("wizApiKey")) $("wizApiKey").value = "";
      if ($("wizProxyHost") && document.activeElement !== $("wizProxyHost")) {
        $("wizProxyHost").value = wCfg.geminiProxyHost !== undefined ? wCfg.geminiProxyHost : "smart-auto";
      }
      if ($("wizVoice") && document.activeElement !== $("wizVoice")) {
        $("wizVoice").value = wPid === "openai" ? (wCfg.openaiVoice || wProv.defaultVoice || "marin") : (wCfg.voiceName || "Aoede");
      }
      if ($("wizWakeEn")) $("wizWakeEn").checked = wCfg.wakeWordEnabled !== false;
      if ($("wizAudioRoute") && document.activeElement !== $("wizAudioRoute")) {
        $("wizAudioRoute").value = cfg.audio?.outputRoute || "speakers";
        if (!$("wizAudioRoute").value) $("wizAudioRoute").value = "auto";
      }
      if ($("wizEqPreset") && document.activeElement !== $("wizEqPreset")) {
        $("wizEqPreset").value = cfg.audio?.eqPreset || "balanced";
        if (!$("wizEqPreset").value) $("wizEqPreset").value = "balanced";
      }
      if ($("wizRingMode") && document.activeElement !== $("wizRingMode")) $("wizRingMode").value = cfg.ledRing?.mode || "music";
      if ($("wizRingColor") && document.activeElement !== $("wizRingColor")) $("wizRingColor").value = cfg.ledRing?.color || "#00d4ff";
      if ($("wizAutoBri")) $("wizAutoBri").checked = cfg.ledRing?.autoBrightness !== false;
      if ($("wizActShort") && document.activeElement !== $("wizActShort")) $("wizActShort").value = cfg.input?.actionShort || "assistant";
    }
  }

  async function toggleAgentFromWizard(enabled, sourceEl) {
    try {
      const res = await api("/api/assistant/agent_mode", "POST", { enabled });
      const active = !!res.agentMode;
      if (state?.config?.assistant) state.config.assistant.agentMode = active;
      if (state?.assistant) state.assistant.agentMode = active;
      if ($("astAgentMode")) $("astAgentMode").checked = active;
      if ($("wizAgentStep1")) $("wizAgentStep1").checked = active;
      if ($("wizAgentStep2")) $("wizAgentStep2").checked = active;
      if (state) syncWizardTelemetry(state, false);
      showToast(active
        ? "Режим Агента включён — Алиса управляет ADB и может перезагружать демон"
        : "Режим Агента выключен");
    } catch (e) {
      if (sourceEl) sourceEl.checked = !enabled;
      showToast("Не удалось переключить Режим Агента: " + (e?.message || e), true);
    }
  }

  async function pushPartialConfig(patch, toastMsg = "") {
    let next = null;
    try {
      configPushInFlight++;
      next = await api("/api/config", "POST", patch);
    } catch (e) {
      showToast("Ошибка применения настроек: " + e.message, true);
      return null;
    } finally {
      configPushInFlight--;
      if (configPushInFlight === 0 && typeof configPushPending !== "undefined" && configPushPending && typeof pushConfig === "function") {
        const nextNotify = typeof configPushPendingNotify !== "undefined" && configPushPendingNotify;
        configPushPending = false;
        if (typeof configPushPendingNotify !== "undefined") configPushPendingNotify = false;
        pushConfig(nextNotify);
      }
    }
    if (next) {
      applyTelemetry(next, false);
      if (toastMsg) showToast(toastMsg);
    }
    return next;
  }

  async function applyDnsHost(hostVal) {
    const clean = (hostVal || "").trim();
    try {
      const payload = clean ? { mode: "hostname", host: clean } : { mode: "opportunistic", host: "" };
      const r = await api("/api/system/dns", "POST", payload);
      showToast(r.ok ? `DNS обновлён: ${r.host || r.mode}` : "Не удалось обновить DNS", !r.ok);
      const s = await api("/api/status");
      applyTelemetry(s, false);
    } catch (e) {
      showToast("Ошибка DNS: " + e.message, true);
    }
  }

  if ($("btnTestAlice")) {
    $("btnTestAlice").addEventListener("click", () => {
      const pid = isChatGptOAuthActive() ? "chatgpt_oauth" : providerOf({ mode: uiProviderMode() });
      runAssistantTest(pid, buildAssistantTestBody(pid, "ast"), $("aliceTestResult"));
    });
  }
  if ($("btnOpenWizard")) $("btnOpenWizard").addEventListener("click", () => openWizard(1));
  if ($("btnSmartOpenWizard")) $("btnSmartOpenWizard").addEventListener("click", () => openWizard(1));
  if ($("btnWizClose")) $("btnWizClose").addEventListener("click", () => closeWizard(true));
  if ($("btnWizSkip")) $("btnWizSkip").addEventListener("click", () => closeWizard(true));
  document.querySelectorAll(".wiz-step-pill").forEach((b) => {
    b.addEventListener("click", () => setWizardStep(parseInt(b.dataset.step, 10) || 1));
  });
  if ($("btnWizPrev")) $("btnWizPrev").addEventListener("click", () => setWizardStep(wizStep - 1));
  if ($("btnWizNext")) $("btnWizNext").addEventListener("click", () => setWizardStep(wizStep + 1));

  if ($("btnWizToggleKey")) {
    $("btnWizToggleKey").addEventListener("click", () => {
      const inp = $("wizApiKey");
      if (!inp) return;
      const show = inp.type === "password";
      inp.type = show ? "text" : "password";
      $("btnWizToggleKey").textContent = show ? "Скрыть" : "Показать";
    });
  }
  const dnsChoices = {
    "free.pereval.top": "Перевал Smart DNS",
    "dns.malw.link": "Malw DNS",
    "xbox-dns.ru": "Xbox DNS",
    "dns.geohide.ru": "GeoHide DNS",
    "dns.comss.one": "Comss DNS",
    "one.one.one.one": "Cloudflare",
    "dns.google": "Google",
    "dns.quad9.net": "Quad9"
  };
  let dnsChoiceDirty = false;
  if ($("sysDnsChoice")) $("sysDnsChoice").addEventListener("change", () => {
    dnsChoiceDirty = true;
    $("sysDnsHost").hidden = $("sysDnsChoice").value !== "custom";
  });
  if ($("sysDnsHost")) $("sysDnsHost").addEventListener("input", () => {
    dnsChoiceDirty = true;
  });
  if ($("sysAutoDns")) $("sysAutoDns").addEventListener("change", async () => {
    dirtySections.add("network");
    await pushConfig(false);
    if ($("sysAutoDns").checked) await checkDnsLatency(true);
  });
  if ($("btnApplyDns")) $("btnApplyDns").addEventListener("click", async () => {
    dnsChoiceDirty = false;
    const choice = $("sysDnsChoice").value;
    if (choice === "custom") {
      const host = $("sysDnsHost").value.trim();
      if (!host) { showToast("Укажите адрес DNS-сервера", true); return; }
      await applyDnsHost(host);
    } else if (choice === "off" || choice === "opportunistic") {
      try {
        const r = await api("/api/system/dns", "POST", { mode: choice });
        showToast(r.ok ? "Настройки DNS сохранены" : "Не удалось обновить DNS", !r.ok);
        applyTelemetry(await api("/api/status"), false);
      } catch (e) { showToast("Ошибка DNS: " + e.message, true); }
    } else await applyDnsHost(choice);
  });
  function renderDnsProbeDetails(details) {
    const choice = $("sysDnsChoice");
    if (!choice) return;
    for (const option of choice.options) {
      if (!Object.prototype.hasOwnProperty.call(dnsChoices, option.value)) continue;
      const d = details && details[option.value];
      if (!d) continue;
      const pingTxt = Number.isFinite(d.pingMs) && d.pingMs >= 0 ? `${d.pingMs} мс` : "без ping";
      const gemTxt = d.geminiOk ? "Gemini OK" : "Gemini X";
      option.textContent = `${dnsChoices[option.value]} — ${pingTxt}, ${gemTxt}`;
    }
  }
  async function checkDnsLatency(chooseFastest) {
    const info = $("dnsProbeInfo");
    $("btnTestDns").disabled = $("btnFastestDns").disabled = true;
    info.textContent = chooseFastest
      ? "Ищем рабочий DNS для Gemini с минимальным пингом…"
      : "Проверяем пинг и доступность Gemini от станции…";
    try {
      if (chooseFastest) {
        const res = await api("/api/system/dns/auto", "POST", { autoDns: $("sysAutoDns") ? $("sysAutoDns").checked : true });
        const byHost = {};
        for (const c of (res.candidates || [])) byHost[c.host] = c;
        renderDnsProbeDetails(byHost);
        if (res.selectedHost) {
          const choice = $("sysDnsChoice");
          if (choice && Object.prototype.hasOwnProperty.call(dnsChoices, res.selectedHost)) {
            choice.value = res.selectedHost;
            if ($("sysDnsHost")) $("sysDnsHost").hidden = true;
          }
          const pingStr = Number.isFinite(res.pingMs) && res.pingMs >= 0 ? `${res.pingMs} мс` : `TLS ${res.tlsMs} мс`;
          info.textContent = res.geminiOk
            ? `Выбран ${res.selectedHost} (${pingStr}, Gemini работает)`
            : `Выбран ${res.selectedHost} (${pingStr}, без подтверждения Gemini)`;
          showToast(res.geminiOk ? `DNS: ${res.selectedHost} (${pingStr})` : `Переключено на ${res.selectedHost}`, !res.geminiOk);
        } else {
          info.textContent = res.error || "Нет ни одного рабочего DNS для Gemini.";
          showToast("Рабочий DNS для Gemini не найден", true);
        }
        applyTelemetry(await api("/api/status"), false);
        return;
      }
      const data = await api("/api/system/dns/latency");
      const details = data.details || {};
      renderDnsProbeDetails(details);
      if (data.bestHost) {
        const pingStr = Number.isFinite(data.bestPingMs) && data.bestPingMs >= 0 ? `${data.bestPingMs} мс` : "TLS OK";
        info.textContent = `Быстрейший рабочий DNS для Gemini: ${data.bestHost} (${pingStr}).`;
      } else {
        info.textContent = "Пинг проверен; ни один DNS из списка не подтвердил Gemini.";
      }
    } catch (e) { info.textContent = "Не удалось проверить DNS: " + e.message; }
    finally { $("btnTestDns").disabled = $("btnFastestDns").disabled = false; }
  }
  if ($("btnTestDns")) $("btnTestDns").addEventListener("click", () => checkDnsLatency(false));
  if ($("btnFastestDns")) $("btnFastestDns").addEventListener("click", () => checkDnsLatency(true));
  if ($("btnWizApplyDns") && $("wizDnsHost")) $("btnWizApplyDns").addEventListener("click", () => applyDnsHost($("wizDnsHost").value));
  ["wizAgentStep1", "wizAgentStep2"].forEach((id) => {
    if ($(id)) {
      $(id).addEventListener("change", () => toggleAgentFromWizard($(id).checked, $(id)));
    }
  });

  function buildWizAssistantPatch() {
    const key = $("wizApiKey")?.value.trim() || "";
    const stored = state?.config?.assistant || null;
    const storedMode = stored?.mode;
    const voiceModeStored = storedMode === "openai" || storedMode === "gemini";
    const mode = $("wizProvider")?.value || ((storedMode === "openai") ? "openai" : "gemini");
    const astPatch = {
      name: ($("wizName")?.value.trim()) || "Алиса",
      wakePhrase: getWakePhrase(),
      wakeWordEnabled: $("wizWakeEn") ? $("wizWakeEn").checked : true,
      agentMode: $("wizAgentStep2") ? $("wizAgentStep2").checked : ($("wizAgentStep1") ? $("wizAgentStep1").checked : true)
    };
    if (!stored || voiceModeStored || wizProviderTouched) astPatch.mode = mode;
    if (!stored || wizProviderTouched) astPatch.enabled = true;
    if (mode === "openai") {
      astPatch.openaiVoice = $("wizVoice")?.value || "marin";
      if (key) astPatch.openaiApiKey = key;
    } else {
      astPatch.geminiProxyHost = $("wizProxyHost")?.value.trim() ?? "smart-auto";
      astPatch.voiceName = $("wizVoice")?.value || "Aoede";
      if (key) astPatch.geminiApiKey = key;
    }
    return astPatch;
  }

  document.querySelectorAll("#wizPromptPresets .seg, #astPromptPresets .seg").forEach((b) => {
    b.addEventListener("click", async () => {
      const p = WIZ_PROMPTS[b.dataset.preset];
      if (!p) return;
      if ($("astPrompt")) $("astPrompt").value = p;
      syncPromptPresetButtons(p);
      await pushPartialConfig({ assistant: { systemPrompt: p } }, `Характер «${b.textContent}» сохранён`);
    });
  });
  if ($("astPrompt")) {
    $("astPrompt").addEventListener("input", () => syncPromptPresetButtons($("astPrompt").value));
  }

  if ($("wizProvider")) {
    $("wizProvider").addEventListener("change", () => {
      const pid = providerOf({ mode: $("wizProvider").value });
      if ($("astMode") && $("astMode").value !== pid && Array.from($("astMode").options).some((o) => o.value === pid)) {
        $("astMode").value = pid;
      }
      wizBannerSig = "";
      wizProviderTouched = true;
      applyProviderFields(pid);
      pushPartialConfig({ assistant: { mode: pid, enabled: true } },
        pid === "openai" ? "Бэкенд ассистента: ChatGPT (OpenAI Realtime)" : "Встроенный ассистент");
      if (state) syncWizardTelemetry(state, false);
    });
  }
  if ($("btnWizTestGemini")) {
    $("btnWizTestGemini").addEventListener("click", async () => {
      const astPatch = buildWizAssistantPatch();
      const basePid = providerOf({ mode: astPatch.mode });
      const pid = (basePid === "gemini" && state?.config?.assistant?.routing === "chatgpt_oauth") ? "chatgpt_oauth" : basePid;
      if (!await pushPartialConfig({ assistant: astPatch })) return;
      await runAssistantTest(pid, buildAssistantTestBody(pid, "wiz"), $("wizGeminiBanner"));
    });
  }
  if ($("btnWizTestSay")) $("btnWizTestSay").addEventListener("click", triggerAlice);

  ["wizName", "wizVoice", "wizWakeEn"].forEach((id) => {
    if ($(id)) {
      $(id).addEventListener("change", () => pushPartialConfig({
        assistant: buildWizAssistantPatch()
      }, "Параметры ассистента сохранены"));
    }
  });
  if ($("btnWizYmOAuth")) {
    $("btnWizYmOAuth").addEventListener("click", async () => {
      const inp = $("wizYmToken");
      const tok = inp ? inp.value.trim() : "";
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: false }, "Токен передан Яндекс Музыке");
      if (inp) inp.value = "";
    });
  }
  if ($("btnWizYmTv")) $("btnWizYmTv").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music", tab: "auth", openLogin: true }, "Запрос на открытие входа на ТВ отправлен"));
  if ($("btnWizYmWave")) $("btnWizYmWave").addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну..."));
  if ($("wizAudioRoute")) {
    $("wizAudioRoute").addEventListener("change", () => pushPartialConfig({ audio: { outputRoute: $("wizAudioRoute").value } }, "Выход звука обновлён"));
  }
  if ($("wizEqPreset")) {
    $("wizEqPreset").addEventListener("change", () => pushPartialConfig({ audio: { eqPreset: $("wizEqPreset").value } }, "Эквалайзер применён"));
  }
  document.querySelectorAll("#wizColorSwatches .wiz-swatch").forEach((b) => {
    b.addEventListener("click", () => {
      const col = b.dataset.color || "#00d4ff";
      if ($("wizRingColor")) $("wizRingColor").value = col;
      pushPartialConfig({
        ledRing: {
          mode: $("wizRingMode")?.value || "music",
          color: col,
          autoBrightness: $("wizAutoBri") ? $("wizAutoBri").checked : true
        }
      }, "Цвет кольца обновлён");
    });
  });
  ["wizRingMode", "wizRingColor", "wizAutoBri"].forEach((id) => {
    if ($(id)) {
      $(id).addEventListener("change", () => pushPartialConfig({
        ledRing: {
          mode: $("wizRingMode")?.value || "music",
          color: $("wizRingColor")?.value || "#00d4ff",
          autoBrightness: $("wizAutoBri") ? $("wizAutoBri").checked : true
        }
      }, "Подсветка обновлена"));
    }
  });
  if ($("wizActShort")) {
    $("wizActShort").addEventListener("change", () => pushPartialConfig({ input: { actionShort: $("wizActShort").value } }, "Кнопка обновлена"));
  }
  if ($("btnWizCecWake")) {
    $("btnWizCecWake").addEventListener("click", () => api("/api/remote/cec", "POST", { cmd: "wakeup" }).then(() => showToast("Команда включения отправлена ТВ")).catch(() => {}));
  }
  if ($("btnWizStartupShow")) {
    $("btnWizStartupShow").addEventListener("click", async () => {
      try {
        await api("/api/system/startup_show", "POST", { force: true });
        showToast("Запущено стартовое свето-звуковое шоу!");
      } catch (e) { showToast("Ошибка запуска шоу: " + e.message, true); }
    });
  }
  if ($("btnWizOtaCheck")) {
    $("btnWizOtaCheck").addEventListener("click", async () => {
      try {
        const r = await api("/api/ota/check", "POST", {});
        if (r && r.ok === false) throw new Error(r.error || "Проверка OTA отклонена");
        showToast("Проверяем обновления на GitHub...");
      } catch (e) { showToast("Ошибка проверки OTA: " + e.message, true); }
    });
  }
  if ($("btnWizOtaInstall")) {
    $("btnWizOtaInstall").addEventListener("click", () => triggerOtaInstall(false, true));
  }
  if ($("btnWizRestartDaemon")) {
    $("btnWizRestartDaemon").addEventListener("click", async () => {
      if (!confirm("Перезапустить демон openstationd сейчас? Панель восстановится через 2-3 секунды.")) return;
      try {
        await api("/api/system/restart_daemon", "POST", {});
        showToast("Демон перезагружается...");
      } catch (e) { showToast("Ошибка рестарта: " + e.message, true); }
    });
  }
  if ($("btnWizFinish")) {
    $("btnWizFinish").addEventListener("click", async () => {
      if ($("btnWizFinish").disabled) return;
      if (configPushInFlight) return showToast("Дождитесь сохранения настроек.", true);
      const buttons = ["btnWizFinish", "btnWizPrev", "btnWizSkip", "btnWizClose"].map($).filter(Boolean);
      buttons.forEach(el => { el.disabled = true; });
      try {
        const saved = await pushPartialConfig({
          assistant: buildWizAssistantPatch(),
          ledRing: {
            mode: $("wizRingMode")?.value || "music",
            color: $("wizRingColor")?.value || "#00d4ff",
            autoBrightness: $("wizAutoBri") ? $("wizAutoBri").checked : true
          },
          audio: {
            outputRoute: $("wizAudioRoute")?.value || "speakers",
            eqPreset: $("wizEqPreset")?.value || "balanced"
          },
          input: { actionShort: $("wizActShort")?.value || "assistant" }
        });
        if (!saved) return;
        const next = await api("/api/setup/complete", "POST", {});
        if (next.ok === false || next.config?.setupCompleted !== true)
          throw Error("Станция не подтвердила завершение настройки.");
        applyTelemetry(next, true);
        closeWizard(true);
        showToast("Настройка завершена! Станция готова.");
      } catch (e) {
        showToast("Ошибка завершения: " + e.message, true);
      } finally {
        buttons.forEach(el => { el.disabled = false; });
      }
    });
  }
  async function copyTextSafe(txt, inpEl) {
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(txt);
        return true;
      } catch {}
    }
    if (inpEl) {
      inpEl.focus();
      inpEl.select();
      try { inpEl.setSelectionRange(0, txt.length); } catch {}
      try {
        if (document.execCommand("copy")) return true;
      } catch {}
    }
    try {
      const ta = document.createElement("textarea");
      ta.value = txt;
      ta.setAttribute("readonly", "");
      ta.style.cssText = "position:fixed;left:-9999px;top:0;opacity:0;pointer-events:none;";
      document.body.appendChild(ta);
      ta.focus();
      ta.select();
      try { ta.setSelectionRange(0, txt.length); } catch {}
      const ok = document.execCommand("copy");
      document.body.removeChild(ta);
      if (ok) return true;
    } catch {}
    return false;
  }

  async function runWifiAdbAction(payload, toastOk) {
    wifiAdbBusy = true;
    applyWifiAdbState(state?.wifiAdb || {}, state || {});
    try {
      const next = await api("/api/system/wifi_adb", "POST", payload);
      wifiAdbBusy = false;
      applyTelemetry(next, false);
      if (next && next.ok === false) {
        showToast(next.error || "Не удалось применить настройки Wi-Fi ADB", true);
      } else if (toastOk) {
        showToast(toastOk, false);
      }
    } catch (e) {
      wifiAdbBusy = false;
      applyWifiAdbState(state?.wifiAdb || {}, state || {});
      showToast("Ошибка Wi-Fi ADB: " + e.message, true);
    }
  }

  if ($("btnCopyWifiAdb")) {
    $("btnCopyWifiAdb").addEventListener("click", async () => {
      const inp = $("wifiAdbCmd");
      const val = inp ? inp.value.trim() : "";
      if (!val) return;
      const copied = await copyTextSafe(val, inp);
      showToast(copied ? ("Скопировано: " + val) : "Выделите и скопируйте команду вручную", !copied);
    });
  }
  if ($("wifiAdbEnabled")) {
    $("wifiAdbEnabled").addEventListener("change", () => {
      const on = $("wifiAdbEnabled").checked;
      runWifiAdbAction(
        { enabled: on, action: on ? "enable" : "disable" },
        on ? "Wi-Fi ADB включён" : "Wi-Fi ADB отключён (оставлен USB ADB)"
      );
    });
  }
  if ($("btnRestartWifiAdb")) {
    $("btnRestartWifiAdb").addEventListener("click", () => {
      runWifiAdbAction({ action: "restart" }, "Служба ADB перезапущена");
    });
  }
  if ($("btnRestartDaemon")) {
    $("btnRestartDaemon").addEventListener("click", async () => {
      if (!confirm("Перезапустить службу управления на станции? Связь восстановится через 2-3 секунды.")) return;
      try {
        await api("/api/system/restart_daemon", "POST", {});
        showToast("Служба перезапускается...");
      } catch (e) { showToast("Ошибка: " + e.message, true); }
    });
  }
  if ($("btnRebootStation")) {
    $("btnRebootStation").addEventListener("click", async () => {
      if (!confirm("Перезагрузить Яндекс Станцию Макс? Панель станет недоступна на ~30 секунд.")) return;
      try {
        await api("/api/system/reboot", "POST", {});
        showToast("Запрос на перезагрузку отправлен");
      } catch (e) { showToast("Ошибка: " + e.message, true); }
    });
  }
  if ($("badgeOtaUpdate")) {
    $("badgeOtaUpdate").addEventListener("click", () => {
      switchTab("system");
      window.stationUi?.reveal($("otaCard"));
      $("otaCard")?.scrollIntoView({ behavior: "smooth", block: "center" });
    });
  }
  if ($("btnOtaCheck")) {
    $("btnOtaCheck").addEventListener("click", async () => {
      try {
        const body = {
          repo: ($("otaRepo")?.value.trim()) || "Olegu621/OPENSTATION",
          branch: ($("otaBranch")?.value.trim()) || "main",
          autoCheck: $("otaAutoCheck") ? $("otaAutoCheck").checked : true,
          syncBootanimation: $("otaSyncBootanim") ? $("otaSyncBootanim").checked : true
        };
        const r = await api("/api/ota/check", "POST", body);
        if (r.ota) applyOtaState(r.ota, state?.firmwareVersion);
        showToast(r.started ? "Проверка обновлений..." : "Проверка уже выполняется");
      } catch (e) { showToast("Ошибка проверки обновлений: " + e.message, true); }
    });
  }
  let otaInstallBusy = false;
  async function triggerOtaInstall(force, wizard = false) {
    if (otaInstallBusy) return;
    otaInstallBusy = true;
    try {
      // The form can contain an unsaved repo. Check the daemon's active
      // channel at the point of installation, including the setup wizard.
      const station = state || await api("/api/status");
      const max = !isMidi && station.hasAndroid !== false && station.platform === "max";
      const ota = max ? await api("/api/ota/status") : station.ota;
      const upstream = max && String(ota?.repo || station.ota?.repo || station.config?.ota?.repo || "")
        .trim().toLowerCase() === "olegu621/openstation";
      const ver = ota?.latestVersion || station.firmwareVersion;
      if (!wizard) {
        const version = ver ? " v" + ver : "";
        const msg = force
          ? "Скачать и переустановить OpenStation Max" + version + "?"
          : "Установить обновление OpenStation Max" + version + "?";
        if (!confirm(msg)) return;
      }
      if (upstream && !confirm(
        "Замена YandexStationProMax\n\n" +
        "Вы выбрали исходный OpenStation из Olegu621/OPENSTATION. " +
        "Установка заменит сборку форка. Могут перестать работать новый главный экран, " +
        "голосовое управление и интеграция с будильниками Яндекса.\n\n" +
        "Заменить форк и продолжить установку?"
      )) return;
      otaPendingRestart = true;
      const r = await api("/api/ota/install", "POST", { force: !!force });
      if (r.ok === false) otaPendingRestart = false;
      if (r.ota) applyOtaState(r.ota, state?.firmwareVersion);
      showToast(r.message || r.error || "Запуск обновления...", !r.ok);
    } catch (e) {
      otaPendingRestart = false;
      showToast("Ошибка обновления: " + e.message, true);
    } finally {
      otaInstallBusy = false;
    }
  }
  if ($("btnOtaInstall")) $("btnOtaInstall").addEventListener("click", () => triggerOtaInstall(false));
  if ($("btnOtaReinstall")) $("btnOtaReinstall").addEventListener("click", () => triggerOtaInstall(true));
  window.addEventListener("hashchange", () => {
    if (location.hash === "#home") return switchTab("home");
    const hs = parseWizardHashStep();
    if (hs) openWizard(hs);
  });

  // ===================== Связь со станцией и мини-плеер =====================
  let connFails = 0;
  function setConn(ok) {
    connFails = ok ? 0 : connFails + 1;
    const off = !ok && connFails >= 2;
    if ($("connBanner")) $("connBanner").hidden = !off;
    panel.connected(ok);
    if ($("connBannerSub")) $("connBannerSub").textContent = `Переподключаемся… попытка ${connFails} · ${location.host}`;
    document.body.classList.toggle("offline", off);
  }
  if ($("btnConnRetry")) {
    $("btnConnRetry").addEventListener("click", async () => {
      connectWs();
      try {
        const s = await api("/api/status");
        setConn(true);
        applyTelemetry(s, true);
      } catch {
        setConn(false);
        showToast("Нет связи со станцией, переподключение...", true);
      }
    });
  }

  document.querySelectorAll("[data-mini-cmd]").forEach((b) => {
    b.addEventListener("click", () => {
      const t = $(b.dataset.miniCmd);
      if (t) t.click();
    });
  });
  document.querySelectorAll(".mini-player .mini-cover, .mini-player .mini-meta").forEach((el) => {
    el.addEventListener("click", () => {
      const m = state?.music || {};
      const active = Boolean(m.playing || m.paused || m.buffering);
      const targetProv = active ? m.sourceType : (m.preferredProvider || voiceMusicProvider || (isMidi ? "radio" : "yandex"));
      if (targetProv === "external") {
        if (m.externalPackage) {
          api("/api/music/external/command", "POST", { action: "open", package: m.externalPackage })
            .then(() => showToast(`Открываем ${m.sourceLabel || "плеер"} на ТВ`))
            .catch(() => switchTab("remote"));
        } else {
          switchTab("remote");
        }
        return;
      }
      if (targetProv === "radio") openRadioFromLink = true;
      else if (targetProv === "soundcloud") openSoundCloudFromLink = true;
      else if (targetProv === "spotify") openSpotifyFromLink = true;
      else if (currentMusicProvider !== targetProv) renderMusicProvider(targetProv || "yandex");
      switchTab("music");
      window.scrollTo({ top: 0, behavior: "smooth" });
    });
  });

  if ($("btnMusicTvLogin")) {
    $("btnMusicTvLogin").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music", tab: "auth", openLogin: true }, "Экран входа открыт на ТВ"));
  }
  if ($("btnMusicPlaylistOfDay")) {
    $("btnMusicPlaylistOfDay").addEventListener("click", () => {
      api("/api/music/ym_play_exact", "POST", { kind: "playlist_of_the_day" })
        .then(() => showToast("Запускаем «Плейлист дня»"))
        .catch((e) => showToast("Плейлист дня: " + e.message, true));
    });
  }
  let ymWebOAuthTimer = null;
  if ($("btnMusicWebLogin")) {
    $("btnMusicWebLogin").addEventListener("click", async () => {
      const box = $("musicWebOAuthBox");
      if (ymWebOAuthTimer) { clearInterval(ymWebOAuthTimer); ymWebOAuthTimer = null; }
      if (box) { box.hidden = false; box.textContent = "Запрашиваю код входа у Яндекса…"; }
      try {
        const res = await api("/api/music/yandex/oauth/start", "POST", {});
        const code = String(res.user_code || "");
        const url = String(res.verification_url || "https://ya.ru/device");
        const devCode = String(res.device_code || "");
        if (!code || !devCode) throw new Error(res.error || "Нет кода входа");
        if (box) {
          box.replaceChildren();
          const line1 = document.createElement("div");
          line1.append("Откройте ");
          const a = document.createElement("a");
          a.href = url.startsWith("https://") ? url : "https://ya.ru/device";
          a.target = "_blank";
          a.rel = "noopener noreferrer";
          a.textContent = a.href;
          a.style.cssText = "color:var(--accent); font-weight:600; text-decoration:underline;";
          line1.append(a, " и введите код: ");
          const strong = document.createElement("strong");
          strong.style.cssText = "font-size:1.15rem; letter-spacing:2px; user-select:all;";
          strong.textContent = code;
          line1.append(strong);
          const line2 = document.createElement("div");
          line2.className = "hint";
          line2.style.marginTop = "6px";
          line2.textContent = "Ожидаю подтверждения входа в Яндексе…";
          box.append(line1, line2);
        }
        const pollMs = Math.max(3000, Math.min(10000, (Number(res.interval) || 5) * 1000));
        let attempts = 0;
        ymWebOAuthTimer = setInterval(async () => {
          attempts++;
          if (attempts > 60) {
            clearInterval(ymWebOAuthTimer);
            ymWebOAuthTimer = null;
            if (box) box.textContent = "Время ожидания истекло — нажмите «Войти по коду» ещё раз.";
            return;
          }
          try {
            const st = await api("/api/music/yandex/oauth/poll", "POST", { device_code: devCode });
            if (st.status === "authorized") {
              clearInterval(ymWebOAuthTimer);
              ymWebOAuthTimer = null;
              if (box) box.textContent = "Готово! Яндекс Музыка подключена.";
              showToast("Яндекс Музыка подключена!");
            }
          } catch (err) {
            clearInterval(ymWebOAuthTimer);
            ymWebOAuthTimer = null;
            if (box) box.textContent = "Ошибка входа: " + err.message;
          }
        }, pollMs);
      } catch (err) {
        if (box) box.textContent = "Не удалось начать вход: " + err.message;
      }
    });
  }
  function extractYandexToken(raw) {
    const s = String(raw || "").trim();
    const m = s.match(/access_token=([^&\s#]+)/i);
    if (m && m[1]) return decodeURIComponent(m[1]);
    return s.replace(/^(OAuth|Bearer)\s+/i, "").trim();
  }
  if ($("btnPushMusicLoginOAuth")) {
    $("btnPushMusicLoginOAuth").addEventListener("click", async () => {
      const inp = $("musicLoginOAuthInput");
      const tok = extractYandexToken(inp ? inp.value : "");
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: true }, "Токен передан плееру");
      if (inp) inp.value = "";
    });
  }

  // ===================== Имя ассистента и подбор голоса =====================
  const MALE_VOICES = new Set(["Puck", "Charon", "Fenrir", "Orus"]);
  const FEMALE_VOICES = new Set(["Aoede", "Kore", "Leda", "Zephyr"]);
  function inferGender(name, hintGender) {
    if (hintGender === "male" || hintGender === "female") return hintGender;
    const l = (name || "").trim().toLowerCase();
    if (/(джарвис|jarvis|макс|max|марк|алекс|олег|иван|арт[её]м|борис|денис|виктор|дмитрий|орион|orion|кеша|барс|робот|greg|alex|steve|tony|ultron|david|john|peter)/.test(l)) return "male";
    return "female";
  }
  async function applyAssistantNameChoice(rawName, hintGender) {
    const clean = (rawName || "").trim() || "Алиса";
    const wantGender = inferGender(clean, hintGender);
    if ($("astName")) $("astName").value = clean;
    if ($("wizName")) $("wizName").value = clean;

    const pid = providerOf({ mode: uiProviderMode() });
    const oauthActive = isChatGptOAuthActive();
    const voicePid = (pid === "openai" || oauthActive) ? "openai" : "gemini";
    const voiceEl = $("astVoice") || $("wizVoice");
    let voice = voiceEl ? voiceEl.value : "";
    const genderOk = wantGender === "male" ? isMaleVoice(voice, voicePid) : isFemaleVoice(voice, voicePid);
    if (!genderOk) voice = defaultVoiceFor(voicePid, wantGender);
    if ($("astVoice")) $("astVoice").value = voice;
    if (oauthActive) {
      if ($("astOauthVoice")) $("astOauthVoice").value = voice;
    } else if ($("wizVoice")) {
      $("wizVoice").value = voice;
    }

    syncAssistantNameLabels(clean);
    const patch = { name: clean, applyPersona: true };
    if (oauthActive) patch.openaiOauthVoice = voice;
    else if (pid === "openai") patch.openaiVoice = voice;
    else patch.voiceName = voice;
    await pushPartialConfig({ assistant: patch }, `Ассистент переименован: «${clean}»`);
  }
  if ($("btnApplyAstName")) {
    $("btnApplyAstName").addEventListener("click", () => applyAssistantNameChoice($("astName")?.value, ""));
  }
  if ($("astName")) {
    $("astName").addEventListener("keydown", (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        applyAssistantNameChoice($("astName").value, "");
      }
    });
  }
  document.querySelectorAll("#astNamePresets .seg, #wizNamePresets .seg").forEach((b) => {
    b.addEventListener("click", () => applyAssistantNameChoice(b.dataset.aname, b.dataset.gender));
  });
  document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
    b.addEventListener("click", async () => {
      if (b.disabled) return;
      const phrase = b.dataset.wphrase === "yandex" ? "yandex" : "alisa";
      syncWakePhraseUI(phrase);
      syncAssistantNameLabels($("astName")?.value || "Алиса");
      await pushPartialConfig(
        { assistant: { wakePhrase: phrase } },
        `Слово активации: «${phrase === "yandex" ? "Яндекс" : "Алиса"}»`
      );
    });
  });

  // ===================== Таймеры и будильники =====================
  const DAY_RU = ["пн", "вт", "ср", "чт", "пт", "сб", "вс"];
  const SOUND_RU = { wave: "Моя волна", calm: "Спокойная волна", chime: "Мелодия станции", music: "Музыка / радио" };
  window.stationUi?.alarmList(api);
  let alarmsCache = [];
  let lastTimersSig = "";

  const pad2 = (n) => String(n).padStart(2, "0");
  const fmtSec = (s) => {
    s = Math.max(0, s | 0);
    const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), r = s % 60;
    return h ? `${h}:${pad2(m)}:${pad2(r)}` : `${pad2(m)}:${pad2(r)}`;
  };
  function daysLabel(days) {
    const d = Array.isArray(days) ? days.map(Boolean) : [];
    const n = d.filter(Boolean).length;
    if (!n) return "один раз";
    if (n === 7) return "каждый день";
    if (n === 5 && d.slice(0, 5).every(Boolean)) return "пн–пт";
    if (n === 2 && d[5] && d[6]) return "сб, вс";
    return DAY_RU.filter((_, i) => d[i]).join(", ");
  }

  let alarmSaveChain = Promise.resolve();
  function saveAlarms(list, okMsg) {
    const task = alarmSaveChain.then(async () => {
      try {
        const r = await api("/api/alarms", "POST", { alarms: list });
        if (r && r.ok === false) throw new Error(r.error || "Ошибка сохранения будильников");
        alarmsCache = r.alarms || list;
        lastTimersSig = "";
        renderTimers(Object.assign({}, state || {}, { alarms: alarmsCache }));
        if (okMsg) showToast(okMsg);
      } catch (e) {
        showToast("Будильники: " + e.message, true);
      }
    });
    alarmSaveChain = task.catch(() => {});
    return task;
  }

  function renderTimers(d) {
    const box = $("timerList");
    if (!box || !d) return;
    const timers = d.timers || d.activeTimers || [];
    if (Array.isArray(d.alarms)) alarmsCache = d.alarms;
    else if (Array.isArray(d.config?.alarms)) alarmsCache = d.config.alarms;

    const ring = d.ringingAlarm;
    if ($("alarmBanner")) {
      $("alarmBanner").hidden = !ring;
      if ($("btnAlarmSnooze")) $("btnAlarmSnooze").hidden = ring?.source === "yandex";
      if (ring) {
        if (ring.isTimer) {
          $("alarmBannerTitle").textContent = "Таймер сработал";
          $("alarmBannerSub").textContent = ring.label || "Время вышло";
          if ($("btnAlarmSnooze")) $("btnAlarmSnooze").textContent = "+5 мин";
        } else {
          $("alarmBannerTitle").textContent = `Будильник ${ring.time || ""}`;
          $("alarmBannerSub").textContent = ring.label || "Звонит сейчас";
          if ($("btnAlarmSnooze")) $("btnAlarmSnooze").textContent = "Отложить 5 мин";
        }
      }
    }

    const sig = JSON.stringify([timers, alarmsCache]);
    if (sig === lastTimersSig) return;
    lastTimersSig = sig;
    box.innerHTML = "";
    if (!timers.length && !alarmsCache.length) {
      box.innerHTML = '<div class="hint">Локальных таймеров и будильников пока нет.</div>';
      return;
    }
    const row = (cls, time, sub, ctrl) => {
      const it = document.createElement("div");
      it.className = "timer-item " + cls;
      const main = document.createElement("div");
      main.className = "t-main";
      const t = document.createElement("span"); t.className = "t-time"; t.textContent = time;
      const s = document.createElement("span"); s.className = "t-sub"; s.textContent = sub;
      main.append(t, s);
      it.append(main, ...ctrl);
      box.appendChild(it);
    };
    timers.forEach((t) => {
      const b = document.createElement("button");
      b.className = "btn btn-sm";
      b.textContent = "Отменить";
      b.addEventListener("click", () => api("/api/timers/cancel", "POST", { id: t.id })
        .then((r) => { lastTimersSig = ""; renderTimers(Object.assign({}, state || {}, { timers: r.timers || [] })); showToast("Таймер отменён"); })
        .catch((e) => showToast("Таймер: " + e.message, true)));
      row("running", fmtSec(t.remainingSec), `Таймер${t.label ? " «" + t.label + "»" : ""} · из ${fmtSec(t.totalSec)}`, [b]);
    });
    alarmsCache.forEach((a, idx) => {
      const sw = document.createElement("input");
      sw.type = "checkbox";
      sw.checked = !!a.enabled;
      sw.setAttribute("aria-label", `Будильник ${a.time}`);
      sw.addEventListener("change", () => {
        const next = alarmsCache.map((x, i) => (i === idx ? Object.assign({}, x, { enabled: sw.checked }) : x));
        saveAlarms(next);
      });
      const del = document.createElement("button");
      del.className = "icon-btn";
      del.setAttribute("aria-label", `Удалить будильник ${a.time}`);
      del.replaceChildren(createSpriteImg("close", "sp-ico sp-ico-btn"));
      del.addEventListener("click", () => saveAlarms(alarmsCache.filter((_, i) => i !== idx), "Будильник удалён"));
      const soundDesc = a.musicQuery
        ? `Музыка: «${a.musicQuery}»`
        : (SOUND_RU[a.sound] || "Моя волна");
      row(a.enabled ? "" : "off", a.time || "--:--",
        `Будильник · ${daysLabel(a.days)} · ${soundDesc}${a.morning ? " · Плавный свет" : ""}${a.label ? " · " + a.label : ""}`, [sw, del]);
    });
  }

  let tmKind = "timer";
  document.querySelectorAll("#tmKind .seg").forEach((b) => b.addEventListener("click", () => {
    tmKind = b.dataset.kind;
    document.querySelectorAll("#tmKind .seg").forEach((x) => x.classList.toggle("active", x === b));
    if ($("tmTimerFields")) $("tmTimerFields").hidden = tmKind !== "timer";
    if ($("tmAlarmFields")) $("tmAlarmFields").hidden = tmKind !== "alarm";
    $("btnTmAdd").textContent = tmKind === "alarm" ? "Добавить будильник" : "Запустить таймер";
  }));
  document.querySelectorAll("#alDays .seg").forEach((b) => b.addEventListener("click", () => b.classList.toggle("active")));
  if ($("alSound") && $("alMusicRow")) {
    const syncAlMusicRow = () => {
      $("alMusicRow").hidden = $("alSound").value !== "music";
    };
    $("alSound").addEventListener("change", syncAlMusicRow);
    syncAlMusicRow();
  }
  if ($("btnTmAdd")) {
    $("btnTmAdd").addEventListener("click", async () => {
      if (tmKind === "timer") {
        const sec = (parseInt($("tmMin").value, 10) || 0) * 60 + (parseInt($("tmSec").value, 10) || 0);
        if (sec <= 0) { showToast("Укажите время таймера", true); return; }
        try {
          const r = await api("/api/timers", "POST", { seconds: sec, label: $("tmLabel").value.trim() });
          lastTimersSig = "";
          renderTimers(Object.assign({}, state || {}, { timers: r.timers || [] }));
          showToast("Таймер запущен: " + fmtSec(sec));
        } catch (e) { showToast("Таймер: " + e.message, true); }
      } else {
        const time = $("alTime").value;
        if (!/^\d{2}:\d{2}$/.test(time)) { showToast("Укажите время будильника", true); return; }
        const days = [...document.querySelectorAll("#alDays .seg")].map((b) => b.classList.contains("active"));
        const alSound = $("alSound").value;
        const musicQuery = (alSound === "music" && $("alMusicQuery")) ? $("alMusicQuery").value.trim() : "";
        const entry = { time, days, label: $("alLabel").value.trim(), enabled: true, sound: alSound, morning: $("alMorning").checked };
        if (musicQuery) entry.musicQuery = musicQuery;
        saveAlarms(alarmsCache.concat([entry]),
          `Будильник на ${time} · ${daysLabel(days)}`);
      }
    });
  }
  if ($("btnAlarmStop")) $("btnAlarmStop").addEventListener("click", () => api("/api/alarms/stop", "POST", {}).then((r) => {
    if (!r?.ok) { showToast("Остановка сигнала не подтверждена", true); return; }
    $("alarmBanner").hidden = true;
  }).catch((e) => showToast(e.message, true)));
  if ($("btnAlarmSnooze")) $("btnAlarmSnooze").addEventListener("click", () => api("/api/alarms/snooze", "POST", { minutes: 5 }).then((r) => {
    if (r && r.ok === false) { showToast(r.error || "Не удалось отложить", true); return; }
    $("alarmBanner").hidden = true;
    showToast("Отложено на 5 минут");
  }).catch((e) => showToast(e.message, true)));

  // ===================== Умный дом (Home Assistant) =====================
  const HA_ICONS = {
    light: "M9 18h6M10 21h4M12 3a6 6 0 0 0-4 10.5c.8.7 1 1.5 1 2.5h6c0-1 .2-1.8 1-2.5A6 6 0 0 0 12 3z",
    switch: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM9.5 9v3M14.5 9v3M10 15.5h4",
    fan: "M12 12m-2 0a2 2 0 1 0 4 0 2 2 0 1 0-4 0M12 10c0-4 1-7 4-7s2 5-2 7M14 12c4 0 7 1 7 4s-5 2-7-2M12 14c0 4-1 7-4 7s-2-5 2-7M10 12c-4 0-7-1-7-4s5-2 7 2",
    cover: "M4 4h16M5 4v16M19 4v16M9 4v9M15 4v9",
    climate: "M3 7h18v8H3zM7 19l1-2M12 19v-2M17 19l-1-2",
    vacuum: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 7.5a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3z",
    media_player: "M3 5h18v12H3zM8 21h8"
  };
  const HA_ON = ["on", "open", "opening", "heat", "cool", "heat_cool", "auto", "dry", "fan_only", "cleaning", "playing"];
  let haEntities = [];
  let haRoom = "";
  let haLoadSerial = 0;
  let haDraft = false;

  function haSetup(show, reason) {
    if ($("haSetupCard")) $("haSetupCard").hidden = !show;
    if ($("haMain")) $("haMain").hidden = show;
    const ha = state?.config?.homeAssistant || {};
    if (show && !haDraft) {
      if ($("haUrl")) $("haUrl").value = ha.url || "";
      if ($("haToken")) $("haToken").placeholder = ha.tokenSet
        ? "Токен сохранён. Оставьте поле пустым, чтобы использовать его снова" : "eyJ…";
    }
    if ($("haConnectionStatus")) {
      $("haConnectionStatus").textContent = show && reason && reason !== "not_configured" ? reason : "";
    }
    if ($("btnHaCancel")) $("btnHaCancel").hidden = true;
  }

  let localHaTimer;
  let localHaRequest = false;
  let localHaSerial = 0;
  let localHaStarting = false;

  function renderLocalHa(result) {
    $("haLocalCard").hidden = false;
    const damaged = result.state === "not_installed" && !!result.installedVersion;
    const texts = {
      not_installed: damaged ? "Установка Home Assistant повреждена. Попробуйте переустановить приложение." : result.installerAvailable ?
        (result.configSaved ? "Настройки и история сохранены. При установке Home Assistant использует их снова." :
          "Home Assistant можно установить на колонку.") :
        "Установка Home Assistant недоступна в этой сборке OpenStation.",
      stopped: "Home Assistant остановлен.",
      starting: "Home Assistant запускается…",
      stopping: "Home Assistant останавливается…",
      start_failed: "Home Assistant завершился при запуске.",
      recovery_pending: "Обновление Home Assistant прервалось. Можно запустить предыдущую версию с её настройками.",
      running: result.managed ? "Home Assistant работает." : "Home Assistant запущен отдельно.",
    };
    const operations = {
      checking: "Проверяем последнюю стабильную версию…",
      downloading: "Скачиваем и распаковываем официальный ARM64-образ… Это может занять до часа.",
      reinstalling: "Скачиваем Home Assistant заново. Это может занять до часа.",
      uninstalling: "Удаляем Home Assistant. Настройки и история останутся на колонке.",
      purging: "Удаляем Home Assistant вместе с настройками и историей…",
      switching: "Переключаем версию Home Assistant и проверяем запуск…",
      rolling_back: "Возвращаем предыдущую версию и её настройки…",
      starting: "Home Assistant запускается…",
    };
    const errors = {
      installer_unavailable: "Загрузчик Home Assistant недоступен в этой сборке.",
      installer_download_failed: "Не удалось скачать загрузчик Home Assistant. Проверьте интернет и повторите.",
      directory_failed: "Не удалось открыть каталог Home Assistant.",
      disk_full: "Для установки, переустановки или обновления требуется 4 ГиБ свободного места.",
      check_failed: "Не удалось проверить последнюю версию.",
      download_failed: "Не удалось скачать или распаковать образ.",
      version_unknown: "Не удалось определить версию Home Assistant.",
      stop_failed: "Не удалось остановить Home Assistant. Действие отменено.",
      autostart_failed: "Не удалось изменить настройку автозапуска Home Assistant.",
      uninstall_failed: "Не удалось удалить Home Assistant. Настройки и история сохранены.",
      uninstall_cleanup_failed: "Home Assistant удалён частично. Нажмите «Завершить удаление».",
      uninstall_purge_failed: "Не удалось полностью удалить Home Assistant и его настройки.",
      downgrade_blocked: "Доступная версия старее той, в которой сохранены настройки. Дождитесь следующего выпуска.",
      config_restored: "Home Assistant не запустился. Сохранённые данные восстановлены. Повторите установку.",
      start_failed: "Не удалось запустить Home Assistant.",
      reverted: "Новая версия не запустилась. Возвращены предыдущая версия и настройки.",
      recovery_failed: "Не удалось восстановить предыдущий запуск.",
      cleanup_failed: "Home Assistant запущен. Не удалось завершить очистку файлов обновления.",
      external_instance: "Сначала остановите отдельно запущенный Home Assistant.",
    };
    const actions = {
      not_installed: result.installerAvailable ? ["install", "Установить"] : null,
      starting: result.managed ? ["stop", "Остановить"] : null,
      stopped: ["start", "Запустить"],
      start_failed: ["start", "Повторить запуск"],
      recovery_pending: ["start", "Восстановить и запустить"],
      running: result.managed ? ["stop", "Остановить"] : null,
    };
    const busy = localHaRequest || !!result.operation || ["starting", "stopping"].includes(result.state);
    const external = result.state === "running" && !result.managed;
    $("haLocalStatus").textContent = operations[result.operation] || texts[result.state] || "";
    $("haLocalError").textContent = errors[result.error] || "";
    const versions = [];
    if (result.installedVersion) versions.push("Установлена " + result.installedVersion);
    if (result.latestVersion) {
      versions.push(result.installedVersion === result.latestVersion ?
        "Последняя стабильная версия" : "Последняя стабильная " + result.latestVersion);
    }
    $("haLocalVersion").textContent = versions.join(" · ");
    $("haLocalOnboarding").hidden = !result.onboardingPending;
    $("haLocalAuto").hidden = !(result.autostart && result.installedVersion);
    $("haLocalNote").hidden = result.state === "recovery_pending" ||
      (!!result.installedVersion && result.state !== "not_installed");
    const free = Number(result.freeBytes || 0);
    $("haLocalFree").textContent = free > 0 ? " Сейчас свободно " + (free / 1073741824).toFixed(1) + " ГБ." : "";

    const button = $("haLocalAction");
    const action = actions[result.state];
    button.hidden = !action || !!result.removalPending || damaged;
    // Let the owner stop a hung standalone start, but not interrupt a switch.
    button.disabled = localHaRequest || !!result.operation || result.state === "stopping";
    if (action) {
      button.dataset.action = action[0];
      button.textContent = action[1];
    }
    $("haLocalCheck").hidden = !result.installerAvailable;
    $("haLocalCheck").disabled = busy;
    $("haLocalUpdate").hidden = result.state === "recovery_pending" || damaged || external || !result.installerAvailable || !result.installedVersion;
    $("haLocalUpdate").disabled = busy || !result.updateAvailable;
    $("haLocalReinstall").hidden = result.state === "recovery_pending" || external || !result.installerAvailable || !result.installedVersion;
    $("haLocalReinstall").disabled = busy;
    $("haLocalUninstall").hidden = external || !result.canUninstall;
    $("haLocalUninstall").disabled = busy;
    $("haLocalUninstall").textContent = result.removalPending ? "Завершить удаление" : "Удалить";
    const purgeBtn = $("haLocalPurge");
    if (purgeBtn) {
      const canPurge = !external && result.state !== "recovery_pending" &&
        (!!result.canPurgeConfig || (!!result.canUninstall && !result.removalPending) || (!!result.configSaved && !result.installedVersion));
      purgeBtn.hidden = !canPurge;
      purgeBtn.disabled = busy;
      purgeBtn.textContent = result.canUninstall ? "Удалить с настройками" : "Удалить сохранённые настройки";
    }
    const setup = $("haLocalSetup");
    const setupUrl = new URL("/", location.href);
    setupUrl.protocol = "http:";
    setupUrl.port = "8123";
    setup.href = setupUrl.href;
    setup.hidden = result.state !== "running";
  }

  function displayLocalHa(result) {
    if (!result?.state) throw Error("Нет данных о состоянии Home Assistant.");
    renderLocalHa(result);
    clearTimeout(localHaTimer);
    // The first /states request often predates the local server. Refresh
    // devices once it comes up, even if the user did not change tabs.
    const justStarted = localHaStarting && result.state === "running" && !result.operation;
    localHaStarting = result.state === "starting" ||
      ["starting", "switching", "rolling_back", "downloading", "reinstalling"].includes(result.operation);
    if (justStarted) loadHaEntities();
    if (result.operation || ["starting", "stopping"].includes(result.state)) {
      localHaTimer = setTimeout(loadLocalHa, 2500);
    } else if (result.autostart && ["stopped", "start_failed", "recovery_pending"].includes(result.state)) {
      localHaStarting = true;
      localHaTimer = setTimeout(loadLocalHa, 10000);
    }
  }

  async function loadLocalHa() {
    if (localHaRequest) return;
    clearTimeout(localHaTimer);
    const serial = ++localHaSerial;
    try {
      const result = await api("/api/ha/local");
      if (serial === localHaSerial) displayLocalHa(result);
    } catch (error) {
      if (serial !== localHaSerial) return;
      $("haLocalCard").hidden = false;
      for (const id of localHaButtons) $(id).disabled = true;
      $("haLocalStatus").textContent = "Не удалось получить статус Home Assistant. Повторяем запрос…";
      localHaTimer = setTimeout(loadLocalHa, 10000);
    }
  }

  const localHaButtons = ["haLocalAction", "haLocalCheck", "haLocalUpdate", "haLocalReinstall", "haLocalUninstall", "haLocalPurge"];
  for (const id of localHaButtons) {
    $(id)?.addEventListener("click", async (event) => {
      const button = event.currentTarget;
      if (localHaRequest || button.disabled || button.hidden) return;
      const action = button.dataset.action;
      const body = action === "uninstall_purge" ? { action: "uninstall", purgeConfig: true } : { action };
      if (action === "reinstall" || action === "uninstall" || action === "uninstall_purge") {
        const prompt = action === "reinstall" ?
          "Переустановить Home Assistant? Станция скачает последнюю стабильную версию и запустит её. Потребуется 4 ГиБ свободного места. Настройки и история сохранятся." :
          action === "uninstall_purge" ?
            (button.textContent === "Удалить сохранённые настройки" ?
              "Удалить сохранённые настройки, учётную запись и историю Home Assistant с колонки? Это действие необратимо." :
              "Удалить Home Assistant вместе со всеми настройками, учётной записью и историей? Автозапуск отключится, восстановить данные будет невозможно.") :
            "Удалить Home Assistant с колонки? Автозапуск отключится. Настройки и история останутся на колонке и будут доступны после повторной установки.";
        if (!confirm(prompt)) return;
        body.confirm = true;
      }
      localHaRequest = true;
      ++localHaSerial;
      const enabled = localHaButtons.map(key => $(key)).filter(el => el && !el.disabled);
      enabled.forEach(el => { el.disabled = true; });
      clearTimeout(localHaTimer);
      try {
        const result = await api("/api/ha/local", "POST", body);
        localHaRequest = false;
        displayLocalHa(result);
      } catch (error) {
        localHaRequest = false;
        enabled.forEach(el => { el.disabled = false; });
        showToast(error.message, true);
        loadLocalHa().catch(() => {});
      }
    });
  }

  async function loadHome() {
    loadLocalHa().catch(() => {});
    refreshZigbee().catch(() => {});
    return loadHaEntities();
  }

  async function loadHaEntities() {
    if (haDraft) return;
    const serial = ++haLoadSerial;
    try {
      const r = await api("/api/ha/states");
      if (serial !== haLoadSerial || haDraft) return;
      if (r.ok === false) { haSetup(true, r.error); return; }
      const entities = Array.isArray(r) ? r : (r.entities || r.states);
      if (!Array.isArray(entities)) throw Error("Не удалось прочитать список устройств.");
      haEntities = entities;
      haSetup(false);
      if ($("haStatus")) {
        $("haStatus").textContent = `Home Assistant · ${haEntities.length} объектов`;
        $("haStatus").classList.remove("off");
      }
      renderHome();
    } catch (e) {
      if (serial === haLoadSerial && !haDraft) haSetup(true, e.message);
    }
  }

  function haStateText(e) {
    const s = e.state;
    if (s === "unavailable") return "Недоступно";
    if (!s || s === "unknown") return "Нет данных";
    if (e.domain === "binary_sensor") {
      if (s !== "on" && s !== "off") return "Нет данных";
      if (e.device_class === "motion") return s === "on" ? "Движение" : "Тихо";
      return s === "on" ? "Открыто" : "Закрыто";
    }
    if (e.domain === "sensor") return e.unit ? s + " " + e.unit : s;
    if (e.domain === "light" && s === "on") return e.brightness_pct != null ? `Вкл · ${e.brightness_pct}%` : "Вкл";
    if (e.domain === "cover") return { open: "Открыто", closed: "Закрыто", opening: "Открывается", closing: "Закрывается" }[s] || s;
    if (e.domain === "vacuum") return { cleaning: "Убирает", docked: "На базе", returning: "Едет на базу", paused: "Пауза", idle: "Ждёт" }[s] || s;
    if (e.domain === "climate") return s === "off" ? "Выкл" : s;
    if (e.domain === "media_player") return { playing: "Играет", paused: "Пауза", off: "Выкл", idle: "Ждёт" }[s] || s;
    return s === "on" ? "Вкл" : s === "off" ? "Выкл" : s;
  }

  const haPending = new Set();
  async function haCall(domain, service, entity_id, tile) {
    if (haPending.has(entity_id)) return false;
    haPending.add(entity_id);
    if (tile) { tile.disabled = true; tile.classList.add("busy"); }
    try {
      const result = await api("/api/ha/service", "POST", { domain, service, entity_id });
      if (result.ok !== true) throw Error(result.error === "not_configured"
        ? "Проверьте адрес и токен." : result.error || "Команда не подтверждена.");
      setTimeout(loadHome, 600);
      return true;
    } catch (err) {
      showToast("Home Assistant: " + err.message, true);
      return false;
    } finally {
      haPending.delete(entity_id);
      if (tile) { tile.disabled = false; tile.classList.remove("busy"); }
    }
  }

  function haToggle(e, tile) {
    const on = HA_ON.includes(e.state);
    if (e.domain === "cover") return haCall("cover", on ? "close_cover" : "open_cover", e.entity_id, tile);
    if (e.domain === "vacuum") return haCall("vacuum", e.state === "cleaning" ? "return_to_base" : "start", e.entity_id, tile);
    if (e.domain === "climate") return haCall("climate", on ? "turn_off" : "turn_on", e.entity_id, tile);
    if (e.domain === "media_player") return haCall("media_player", "media_play_pause", e.entity_id, tile);
    return haCall(e.domain, "toggle", e.entity_id, tile);
  }

  function renderHome() {
    const areas = [...new Set(haEntities.map((e) => e.area).filter(Boolean))];
    if (haRoom && !areas.includes(haRoom)) haRoom = "";
    const inRoom = (e) => !haRoom || e.area === haRoom;

    const rooms = $("haRooms");
    if (rooms) {
      rooms.innerHTML = "";
      ["", ...areas].forEach((a) => {
        const b = document.createElement("button");
        b.className = "seg" + (a === haRoom ? " active" : "");
        b.textContent = a || "Все";
        b.addEventListener("click", () => { haRoom = a; renderHome(); });
        rooms.appendChild(b);
      });
      rooms.hidden = !areas.length;
    }

    const scenes = haEntities.filter((e) => e.domain === "scene" || e.domain === "script");
    if ($("haScenesCard")) $("haScenesCard").hidden = !scenes.length;
    const sc = $("haScenes");
    if (sc) {
      sc.innerHTML = "";
      scenes.forEach((e) => {
        const b = document.createElement("button");
        b.className = "seg";
        b.textContent = e.name || e.entity_id;
        b.disabled = e.state === "unavailable";
        b.addEventListener("click", async () => {
          if (await haCall(e.domain, "turn_on", e.entity_id, b)) showToast("Сценарий: " + (e.name || e.entity_id));
        });
        sc.appendChild(b);
      });
    }

    const grid = $("haDevices");
    if (grid) {
      grid.innerHTML = "";
      haEntities.filter((e) => HA_ICONS[e.domain] && inRoom(e)).forEach((e) => {
        const on = HA_ON.includes(e.state);
        const b = document.createElement("button");
        b.className = "device" + (on ? " on" : "");
        b.setAttribute("aria-pressed", on ? "true" : "false");
        b.innerHTML = `<svg class="ico" width="26" height="26" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="${HA_ICONS[e.domain]}"/></svg>`;
        const meta = document.createElement("span");
        meta.style.cssText = "display:flex;flex-direction:column;gap:2px";
        const n = document.createElement("span"); n.className = "d-name"; n.textContent = e.name || e.entity_id;
        const st = document.createElement("span"); st.className = "d-state"; st.textContent = haStateText(e);
        meta.append(n, st);
        if (e.area && !haRoom) { const ar = document.createElement("span"); ar.className = "d-area"; ar.textContent = e.area; meta.append(ar); }
        b.appendChild(meta);
        b.disabled = e.state === "unavailable";
        if (!b.disabled) b.addEventListener("click", () => haToggle(e, b));
        grid.appendChild(b);
      });
      if (!grid.children.length) grid.innerHTML = '<div class="hint">Нет управляемых устройств' + (haRoom ? " в этой комнате" : "") + ".</div>";
    }

    const sens = $("haSensors");
    if (sens) {
      sens.innerHTML = "";
      haEntities.filter((e) => (e.domain === "sensor" || e.domain === "binary_sensor") && inRoom(e)).forEach((e) => {
        const val = haStateText(e);
        const c = document.createElement("div");
        c.className = "sensor";
        const n = document.createElement("span"); n.className = "s-name"; n.textContent = e.name || e.entity_id;
        const v = document.createElement("span"); v.className = "s-val"; v.textContent = val;
        c.append(n, v);
        sens.appendChild(c);
      });
    }
  }

  if ($("btnHaSave")) {
    for (const id of ["haUrl", "haToken"]) $(id).addEventListener("input", () => {
      haDraft = true;
      if ($("btnHaCancel")) $("btnHaCancel").hidden = false;
    });
    $("btnHaSave").addEventListener("click", async () => {
      if ($("btnHaSave").disabled) return;
      const rawUrl = $("haUrl").value.trim();
      const token = $("haToken").value.trim();
      const saved = state?.config?.homeAssistant;
      let endpoint;
      try { endpoint = new URL(rawUrl); } catch {}
      // The daemon only keeps printable ASCII. Normalize international hostnames
      // before saving to avoid silently discarding part of the server address.
      const url = endpoint?.href.replace(/\/+$/, "");
      if (!endpoint || !/^https?:\/\//i.test(rawUrl) || endpoint.username || endpoint.password ||
          /[?#\s]/.test(rawUrl) || url.length > 256) {
        showToast("Проверьте адрес Home Assistant. Например, http://192.168.1.10:8123", true);
        return;
      }
      if ((!token && !saved?.tokenSet) || /[^!-~]/.test(token) || token.length > 2048) {
        showToast("Введите долгоживущий токен Home Assistant.", true);
        return;
      }
      if (!token && url !== saved.url &&
          !confirm("Использовать сохранённый токен Home Assistant для нового адреса " + url + "?")) return;
      const patch = { homeAssistant: { url } };
      if (token) patch.homeAssistant.token = token;
      const fields = [$("btnHaSave"), $("haUrl"), $("haToken"), $("btnHaCancel")].filter(Boolean);
      fields.forEach(el => { el.disabled = true; });
      try {
        const r = await pushPartialConfig(patch);
        if (!r) return;
        if (!r.config?.homeAssistant?.tokenSet || r.config.homeAssistant.url !== url) {
          showToast("Проверьте адрес и токен. Настройки не подтверждены станцией.", true);
          return;
        }
        haDraft = false;
        if ($("btnHaCancel")) $("btnHaCancel").hidden = true;
        $("haUrl").value = url;
        $("haToken").value = "";
        $("haToken").placeholder = "Токен сохранён. Оставьте поле пустым, чтобы использовать его снова";
        if ($("haConnectionStatus")) $("haConnectionStatus").textContent = "Проверяем подключение…";
        await loadHome();
      } finally {
        fields.forEach(el => { el.disabled = false; });
      }
    });
  }
  if ($("btnHaReconfig")) $("btnHaReconfig").addEventListener("click", () => {
    ++haLoadSerial;
    haSetup(true);
    haDraft = true;
    if ($("btnHaCancel")) $("btnHaCancel").hidden = false;
  });
  if ($("btnHaCancel")) $("btnHaCancel").addEventListener("click", () => {
    haDraft = false;
    $("haToken").value = "";
    haSetup(true);
    loadHaEntities();
  });

  // ===================== Встроенный Zigbee 3.0 Хаб =====================
  let lastZigbeeSig = "";
  let latestZigbee = null;
  let zigbeeLoadSerial = 0;
  let zigbeeEditPending = false;
  let zigbeeChannelPending = false;
  let zigbeePointer = null;

  async function refreshZigbee() {
    const serial = ++zigbeeLoadSerial;
    const result = await api("/api/zigbee/status");
    // A live update or a command response supersedes a slower status request.
    if (serial !== zigbeeLoadSerial) return;
    applyZigbeeState(result);
  }

  function flushZigbeeEdit() {
    if (!zigbeeEditPending) return;
    setTimeout(() => {
      if (zigbeeEditPending && !zigbeeEditing()) applyZigbeeState(latestZigbee);
    }, 0);
  }
  // Moving focus from a number field to its Apply button happens on pointerdown.
  // Replacing the button before pointerup would swallow the click.
  $("zbDevicesGrid")?.addEventListener("focusout", flushZigbeeEdit);
  $("zbDevicesGrid")?.addEventListener("pointerdown", event => { zigbeePointer = event.pointerId; });
  for (const type of ["pointerup", "pointercancel"]) {
    document.addEventListener(type, event => {
      if (zigbeePointer !== event.pointerId) return;
      zigbeePointer = null;
      flushZigbeeEdit();
    }, true);
  }

  function zigbeeLightControls(d, ready) {
    if (!d.supportsColor && !d.supportsColorTemp) return null;
    const st = d.state || {};
    const group = document.createElement("fieldset");
    group.className = "zb-light";
    group.setAttribute("aria-label", "Освещение · " + (d.name || d.ieee));
    group.disabled = !ready;
    const send = async (command, value) => {
      if (group.disabled) return;
      group.disabled = true;
      const body = {ieee:d.ieee, command};
      if (command === "color") body.rgb = value;
      else body.value = value;
      try {
        const r = await api("/api/zigbee/device/control", "POST", body);
        lastZigbeeSig = "";
        applyZigbeeState(r);
      } catch (e) {
        const errors = {
          unsupported_color:"Устройство не поддерживает RGB.",
          unsupported_color_temp:"Устройство не поддерживает настройку белого света.",
          zigbee_not_ready:"Модуль Zigbee ещё запускается.",
          unknown_or_ambiguous_device:"Не удалось найти устройство Zigbee."
        };
        showToast(errors[e.message] || "Zigbee: " + e.message, true);
        if (state?.zigbee) {
          lastZigbeeSig = "";
          applyZigbeeState(state.zigbee);
        }
      } finally {
        group.disabled = !ready;
      }
    };
    if (d.supportsColor) {
      const row = document.createElement("label");
      row.className = "row-between";
      const picker = document.createElement("input");
      picker.type = "color";
      picker.value = /^#[0-9a-f]{6}$/i.test(st.color) ? st.color : "#ffffff";
      picker.setAttribute("aria-label", "Выбрать цвет RGB");
      picker.title = "Выбрать оттенок. Чёрный выключает свет.";
      picker.addEventListener("change", () => send("color", picker.value));
      row.append("Цвет", picker);
      const presets = document.createElement("div");
      presets.className = "zb-palette";
      for (const [label, color] of [
        ["Красный","#ff0000"], ["Оранжевый","#ff8000"], ["Зелёный","#00ff00"],
        ["Синий","#0000ff"], ["Фиолетовый","#8000ff"], ["Белый","#ffffff"]
      ]) {
        const swatch = document.createElement("button");
        swatch.type = "button";
        swatch.title = label;
        swatch.style.setProperty("--swatch", color);
        swatch.setAttribute("aria-label", label);
        swatch.setAttribute("aria-pressed", String(st.on !== false && st.colorMode !== "color_temp" &&
          typeof st.color === "string" && st.color.toLowerCase() === color));
        swatch.addEventListener("click", () => send("color", color));
        presets.append(swatch);
      }
      group.append(row, presets);
    }
    if (d.supportsColorTemp) {
      const label = document.createElement("label");
      const caption = document.createElement("span");
      const kelvin = document.createElement("input");
      kelvin.type = "range";
      kelvin.min = "2000";
      kelvin.max = "6500";
      kelvin.step = "50";
      kelvin.value = String(st.colorTemp > 0 ? 50*Math.round(20000/st.colorTemp) : 4000);
      kelvin.setAttribute("aria-label", "Температура белого света, К");
      const display = () => { caption.textContent = "Белый свет · " + kelvin.value + " К"; };
      if (st.colorTemp > 0 && st.colorMode !== "rgb") display();
      else caption.textContent = "Белый свет";
      kelvin.addEventListener("input", display);
      kelvin.addEventListener("change", () => send("color_temp", Math.round(1000000/Number(kelvin.value))));
      label.append(caption, kelvin);
      group.append(label);
    }
    return group;
  }

  function zigbeeEditing() {
    const active = document.activeElement;
    return zigbeePointer !== null ||
      (active && $("zbDevicesGrid")?.contains(active) && /^(INPUT|SELECT|TEXTAREA)$/.test(active.tagName));
  }

  function applyZigbeeState(zb) {
    ++zigbeeLoadSerial;
    latestZigbee = zb;
    if (state) state.zigbee = zb;
    zigbeeEditPending = false;
    house.zigbee(zb || {});
    const card = $("zigbeeCard");
    if (!card) return;
    if ($("zbChannelSelect")) $("zbChannelSelect").disabled = zigbeeChannelPending || !zb?.hardwarePresent || !zb.ready;
    if (!zb || !zb.hardwarePresent) {
      const expectedHw = !!(zb && zb.expectedByHardware);
      if ($("zbBadge")) {
        $("zbBadge").className = expectedHw ? "badge warn" : "badge";
        $("zbBadge").textContent = expectedHw ? "Требуется UART / DTB" : "Нет радиомодуля";
      }
      if ($("zbMetaHint")) {
        $("zbMetaHint").textContent = (zb && zb.diagnosticError)
          ? zb.diagnosticError
          : "Аппаратный Zigbee-модуль (/dev/zigbee_uart) на этой ревизии станции не обнаружен (версия без Zigbee, например YNDX-0008).";
      }
      if ($("zbControlsRow")) $("zbControlsRow").hidden = true;
      if ($("zbDevicesGrid")) $("zbDevicesGrid").innerHTML = "";
      lastZigbeeSig = "";
      if ($("zbEmptyHint")) $("zbEmptyHint").hidden = true;
      return;
    }

    if ($("zbControlsRow")) $("zbControlsRow").hidden = false;
    const ready = !!zb.ready;
    const pj = !!zb.permitJoin;
    const rem = zb.permitJoinRemainingSec || 0;
    const ch = zb.channel || 15;
    const devs = Array.isArray(zb.devices) ? zb.devices : [];

    if ($("zbBadge")) {
      $("zbBadge").className = "badge " + (ready ? (pj ? "live" : "ok") : "");
      $("zbBadge").textContent = ready
        ? (pj ? `Поиск (${rem}с) · Канал ${ch}` : `Готов · Канал ${ch} · ${devs.length} устр.`)
        : "Инициализация...";
    }
    if ($("zbMetaHint")) {
      const uart = zb.uartPath ? ` · ${zb.uartPath}` : "";
      const ncp = zb.ncpVersion ? ` · ${zb.ncpVersion.split(";")[0]}` : "";
      const diag = !ready && zb.diagnosticError ? ` · ${zb.diagnosticError}` : "";
      $("zbMetaHint").textContent = `IEEE: ${zb.ieee || "--"} · PAN: ${zb.panId || "--"}${uart}${ncp}${diag}`;
    }
    if ($("btnZbPermitJoin")) {
      $("btnZbPermitJoin").disabled = !ready;
      $("btnZbPermitJoin").textContent = pj ? `Идёт поиск (${rem}с) · Стоп` : "Поиск устройств (120с)";
      $("btnZbPermitJoin").className = "btn btn-sm " + (pj ? "btn-danger" : "btn-accent");
    }
    if ($("zbChannelSelect") && !zigbeeChannelPending && document.activeElement !== $("zbChannelSelect")) {
      $("zbChannelSelect").value = String(ch);
    }

    const grid = $("zbDevicesGrid");
    if (!grid) return;
    if (ready && zigbeeEditing()) {
      zigbeeEditPending = true;
      return;
    }
    const sig = JSON.stringify([ready, devs]);
    if (sig === lastZigbeeSig) return;
    lastZigbeeSig = sig;
    grid.innerHTML = "";
    if ($("zbEmptyHint")) $("zbEmptyHint").hidden = devs.length > 0;

    devs.forEach((d) => {
      const st = d.state || {};
      const box = document.createElement("div");
      box.className = "device" + (st.on ? " on" : "");
      box.style.cssText = "display:flex;flex-direction:column;align-items:stretch;gap:8px;text-align:left;cursor:default;";

      const top = document.createElement("div");
      top.className = "row-between";
      const nm = document.createElement("span");
      nm.className = "d-name";
      nm.textContent = d.name || d.ieee;
      const rightBadges = document.createElement("span");
      rightBadges.style.cssText = "display:flex;align-items:center;gap:6px;flex-wrap:wrap;justify-content:flex-end;";
      if (d.room) {
        const rm = document.createElement("span");
        rm.className = "zb-room-badge";
        rm.textContent = d.room;
        rightBadges.appendChild(rm);
      }
      const dot = document.createElement("span");
      dot.className = "badge " + (d.online ? "ok" : "");
      dot.textContent = d.online ? `LQI ${d.lqi || 0}` : "Офлайн";
      rightBadges.appendChild(dot);
      top.append(nm, rightBadges);

      const sub = document.createElement("div");
      sub.className = "d-state";
      const parts = [];
      if (d.model) parts.push(d.model);
      else parts.push(d.shortAddr || d.ieee);
      if (typeof st.temperature === "number") parts.push(`${st.temperature.toFixed(1)}°C`);
      if (typeof st.targetTemperature === "number") parts.push(`🎯 ${st.targetTemperature.toFixed(1)}°C`);
      if (st.hvacMode) parts.push(st.hvacMode === "heat" ? "Нагрев" : (st.hvacMode === "off" ? "Выкл" : st.hvacMode));
      if (typeof st.humidity === "number") parts.push(typeof st.soilMoisture === "number" ? `возд. ${Math.round(st.humidity)}%` : `${Math.round(st.humidity)}%`);
      if (typeof st.soilMoisture === "number") parts.push(`почва ${Math.round(st.soilMoisture)}%`);
      if (typeof st.illuminance === "number") parts.push(Math.round(st.illuminance)+" лк");
      if (typeof st.pressure === "number") parts.push(Math.round(st.pressure)+" гПа");
      if (st.alarm === true) parts.push("Тревога");
      if (typeof st.voltage === "number") parts.push(Math.round(st.voltage)+" В");
      if (typeof st.power === "number") parts.push(`${Math.round(st.power)} Вт`);
      if (typeof st.battery === "number") parts.push(`🔋${st.battery}%`);
      if (typeof st.contact === "boolean") parts.push(st.contact ? "Закрыто" : "Открыто");
      if (typeof st.occupancy === "boolean") parts.push(st.occupancy ? "Движение" : "Нет движения");
      if (st.action) {
        const labels = {single:"Одно нажатие", double:"Два нажатия", triple:"Три нажатия",
          quadruple:"Четыре нажатия", quintuple:"Пять нажатий", many:"Несколько нажатий",
          hold:"Удержание", release:"Отпускание"};
        const m = /^([1-4])_(single|double|hold)$/.exec(String(st.action));
        if (m) {
          const btnKinds = {single:"одиночное нажатие", double:"двойное нажатие", hold:"удержание"};
          parts.push(`Кнопка ${m[1]} · ${btnKinds[m[2]]}`);
        } else {
          parts.push(labels[st.action] || st.action);
        }
      }
      if (typeof st.on === "boolean" && !st.hvacMode && parts.length <= 1) parts.push(st.on ? "Вкл" : "Выкл");
      const gang = d.model === "TS0013" && d.manufacturer === "_TZ3000_teuxbx4c" && d.endpoints?.length === 1 ? d.endpoints[0] : 0;
      if (gang) parts.push("Канал " + gang + " из 3");
      sub.textContent = parts.join(" · ");

      const act = document.createElement("div");
      act.style.cssText = "display:flex;flex-wrap:wrap;gap:6px;align-items:center;";
      if (d.category === "thermostat" || typeof st.targetTemperature === "number") {
        const curT = typeof st.targetTemperature === "number" ? st.targetTemperature : 22.0;
        const isYndx = /YNDX[-]?00518/i.test(String(d.model || "") + " " + String(d.name || ""));
        const maxT = isYndx ? 30.0 : 40.0;
        const minus = document.createElement("button");
        minus.type = "button";
        minus.className = "btn btn-sm";
        minus.textContent = "−0.5°";
        minus.addEventListener("click", () => {
          const nv = Math.round(Math.max(5.0, curT - 0.5) * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const plus = document.createElement("button");
        plus.type = "button";
        plus.className = "btn btn-sm";
        plus.textContent = "+0.5°";
        plus.addEventListener("click", () => {
          const nv = Math.round(Math.min(maxT, curT + 0.5) * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const inp = document.createElement("input");
        inp.type = "number";
        inp.min = "5";
        inp.max = String(maxT);
        inp.step = "0.5";
        inp.value = curT.toFixed(1);
        inp.style.cssText = "width:64px;height:30px;padding:0 6px;border-radius:8px;border:1px solid var(--border);background:var(--surface2);color:var(--text);font-size:0.85rem;";
        const setBtn = document.createElement("button");
        setBtn.type = "button";
        setBtn.className = "btn btn-sm";
        setBtn.textContent = "Установить";
        setBtn.addEventListener("click", () => {
          const v = parseFloat(inp.value);
          if (!Number.isFinite(v) || v < 5.0 || v > maxT) {
            showToast("Температура должна быть от 5 до " + maxT + " °C", true);
            return;
          }
          const nv = Math.round(v * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const mode = document.createElement("select");
        mode.className = "btn btn-sm";
        mode.setAttribute("aria-label", "Режим термостата");
        mode.title = "На YNDX-00518 нагрев открывает клапан. Для регулирования температуры выберите Авто.";
        const current = st.on === false ? "off" : st.hvacMode;
        const choices = [["off", "Выкл", 0], ["auto", "Авто", 1], ["heat", "Нагрев", 4]];
        if (current === "cool") choices.push(["cool", "Охлаждение", 3]);
        if (!choices.some(([key]) => key === current)) {
          const unknown = new Option("Режим", "", true, true);
          unknown.disabled = true;
          mode.add(unknown);
        }
        for (const [key, title, code] of choices) {
          mode.add(new Option(title, String(code), false, key === current));
        }
        const previous = mode.value;
        mode.addEventListener("change", async () => {
          mode.disabled = true;
          try {
            const r = await api("/api/zigbee/device/control", "POST", {
              ieee: d.ieee, command: "hvac_mode", value: Number(mode.value)
            });
            lastZigbeeSig = "";
            applyZigbeeState(r);
            showToast("Команда отправлена. Режим обновится после ответа термостата.");
          } catch (e) {
            mode.value = previous;
            showToast("Zigbee: " + e.message, true);
          } finally {
            mode.disabled = false;
          }
        });
        inp.setAttribute("aria-label", "Целевая температура, °C");
        act.append(minus, inp, plus, setBtn, mode);
      } else if (typeof st.on === "boolean" || d.category === "light" || d.category === "switch" || d.category === "plug") {
        const tg = document.createElement("button");
        tg.type = "button";
        tg.className = "btn btn-sm " + (st.on ? "btn-accent" : "");
        tg.textContent = st.on ? "Выключить" : "Включить";
        tg.addEventListener("click", () => {
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: st.on ? "off" : "on" })
            .then((r) => applyZigbeeState(r))
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        act.appendChild(tg);
      }
      if (d.category === "light" && (d.supportsBrightness || typeof st.brightness === "number")) {
        const sl = document.createElement("input");
        sl.type = "range";
        sl.min = "0";
        sl.max = "100";
        sl.value = String(st.brightness ?? 100);
        sl.setAttribute("aria-label", "Яркость лампы, %");
        sl.style.cssText = "flex:1;min-width:76px;width:88px;margin:0 6px";
        const pct = document.createElement("span");
        pct.className = "d-state";
        pct.textContent = st.brightness == null ? "—" : st.brightness + "%";
        sl.addEventListener("input", () => { pct.textContent = sl.value + "%"; });
        sl.addEventListener("change", async () => {
          if (sl.disabled) return;
          sl.disabled = true;
          try {
            const r = await api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "brightness", value: Number(sl.value) });
            applyZigbeeState(r);
          } catch (e) {
            sl.value = String(st.brightness ?? 100);
            pct.textContent = st.brightness == null ? "—" : st.brightness + "%";
            showToast("Zigbee: " + e.message, true);
          } finally {
            sl.disabled = false;
          }
        });
        act.append(sl, pct);
      }

      const editRow = document.createElement("div");
      editRow.className = "zb-inline-edit";
      editRow.hidden = true;
      const nameInp = document.createElement("input");
      nameInp.type = "text";
      nameInp.placeholder = "Название устройства";
      nameInp.value = d.name || "";
      const roomInp = document.createElement("input");
      roomInp.type = "text";
      roomInp.placeholder = "Комната (напр. Кухня)";
      roomInp.value = d.room || "";
      const saveEdit = document.createElement("button");
      saveEdit.type = "button";
      saveEdit.className = "btn btn-sm btn-accent";
      saveEdit.textContent = "Сохранить";
      const cancelEdit = document.createElement("button");
      cancelEdit.type = "button";
      cancelEdit.className = "btn btn-sm";
      cancelEdit.textContent = "Отмена";
      cancelEdit.addEventListener("click", () => { editRow.hidden = true; });
      saveEdit.addEventListener("click", () => {
        const nextName = nameInp.value.trim() || d.name || "";
        const nextRoom = roomInp.value.trim();
        if (!nextName) {
          showToast("Введите имя устройства", true);
          return;
        }
        api("/api/zigbee/device/rename", "POST", { ieee: d.ieee, name: nextName, room: nextRoom })
          .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); showToast("Сохранено"); })
          .catch((e) => showToast("Zigbee: " + e.message, true));
      });
      editRow.append(nameInp, roomInp, saveEdit, cancelEdit);

      const ren = document.createElement("button");
      ren.type = "button";
      ren.className = "btn btn-sm";
      ren.textContent = "Изменить";
      ren.addEventListener("click", () => {
        editRow.hidden = !editRow.hidden;
        if (!editRow.hidden) nameInp.focus();
      });

      const del = document.createElement("button");
      del.type = "button";
      del.className = "btn btn-sm";
      del.textContent = gang ? "Удалить весь выключатель" : "Удалить";
      del.addEventListener("click", () => {
        if (!confirm(gang ? "Удалить все три канала TS0013 из Zigbee? Потребуется повторное сопряжение." : "Удалить «" + (d.name || d.ieee) + "» из Zigbee? Для повторного подключения потребуется сопряжение.")) return;
        api("/api/zigbee/device/remove", "POST", { ieee: d.ieee })
          .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
          .catch((e) => showToast("Zigbee: " + e.message, true));
      });

      if (d.category === "button" && ["lumi.remote.b1acn02", "WXKG13LM"].includes(d.model)) {
        const setup = document.createElement("button");
        setup.type = "button";
        setup.className = "btn btn-sm";
        setup.textContent = "Настроить нажатия";
        setup.addEventListener("click", async () => {
          setup.disabled = true;
          try {
            await api("/api/zigbee/device/interview", "POST", {ieee: d.ieee});
            showToast("Нажмите кнопку несколько раз, чтобы она приняла настройки");
          } catch (e) {
            showToast("Zigbee: " + e.message, true);
          } finally {
            setup.disabled = false;
          }
        });
        act.appendChild(setup);
      }
      box.append(top, sub);
      if (!ready) act.querySelectorAll("button,input,select").forEach(control => { control.disabled = true; });
      if (act.childElementCount) box.append(act);
      const light = zigbeeLightControls(d, ready);
      if (light) box.append(light);
      const manage = document.createElement("div");
      manage.className = "zb-manage";
      manage.append(ren);
      if (gang <= 1) manage.append(del);
      box.append(manage, editRow);
      grid.appendChild(box);
    });
  }

  if ($("btnZbPermitJoin")) {
    $("btnZbPermitJoin").addEventListener("click", () => {
      const active = !!latestZigbee?.permitJoin;
      api("/api/zigbee/permit_join", "POST", { seconds: active ? 0 : 120 })
        .then((r) => {
          applyZigbeeState(r);
          showToast(active ? "Поиск Zigbee остановлен" : "Режим сопряжения Zigbee включён на 2 мин");
        })
        .catch((e) => showToast("Zigbee: " + e.message, true));
    });
  }
  if ($("zbChannelSelect")) {
    $("zbChannelSelect").addEventListener("change", async () => {
      const select = $("zbChannelSelect");
      const ch = Number(select.value);
      if (select.disabled || !latestZigbee?.ready || !Number.isInteger(ch) || ch < 11 || ch > 26) return;
      zigbeeChannelPending = true;
      select.disabled = true;
      try {
        const r = await api("/api/zigbee/channel", "POST", { channel: ch });
        if (r.ok !== true || r.channel !== ch) throw Error("Станция не подтвердила смену канала.");
        applyZigbeeState(r);
        showToast("Канал Zigbee изменён на " + ch);
      } catch (e) {
        showToast("Zigbee: " + e.message, true);
      } finally {
        zigbeeChannelPending = false;
        select.value = String(latestZigbee?.channel || 15);
        select.disabled = !latestZigbee?.hardwarePresent || !latestZigbee.ready;
      }
    });
  }
  if ($("btnZbRefresh")) {
    $("btnZbRefresh").addEventListener("click", () => {
      refreshZigbee().catch((e) => showToast("Zigbee: " + e.message, true));
    });
  }

  // ===================== Media Receivers =====================
  const mediaReceiverRows = [
    ["airplay", "Airplay", "В AirPlay на устройстве в той же сети выберите «Яндекс станция Макс»."],
  ];
  let mediaReceiverTimer;
  let mediaReceiverRefreshing = false;
  let mediaReceiverAction = false;

  async function refreshMediaReceivers() {
    if (isMidi) return;
    if (!$("mediaReceivers") || mediaReceiverRefreshing || mediaReceiverAction) return;
    clearTimeout(mediaReceiverTimer);
    mediaReceiverRefreshing = true;
    try {
      const data = await api("/api/music/receivers");
      const installing = mediaReceiverRows.some(([key]) => data[key]?.state === "installing");
      for (const [key, suffix, instructions] of mediaReceiverRows) {
        const item = data[key];
        const status = $("media" + suffix + "Status");
        const button = $("media" + suffix + "Toggle");
        const current = item?.state;
        const text = {
          missing: "Требуется установка",
          installing: "Скачивание и установка…",
          running: instructions,
          stopped: "Выключен",
          error: "Приёмник не отвечает",
        };
        status.textContent = item?.message || text[current] || "Статус недоступен";
        button.hidden = !item || current === "unsupported" || current === "installing";
        button.disabled = installing;
        const action = current === "running" ? "stop" : item?.installed ? "start" : "install";
        button.textContent = { install: "Установить", start: "Включить", stop: "Выключить" }[action];
        button.onclick = async () => {
          if (mediaReceiverAction) return;
          mediaReceiverAction = true;
          for (const [, name] of mediaReceiverRows) $("media" + name + "Toggle").disabled = true;
          try {
            await api("/api/music/receivers", "POST", { receiver: key, action });
          } catch (error) {
            showToast(error.message || "Не удалось переключить приёмник", true);
          } finally {
            mediaReceiverAction = false;
            refreshMediaReceivers();
          }
        };
      }
      if (installing && $("tab-music")?.classList.contains("active") && !document.hidden) {
        mediaReceiverTimer = setTimeout(refreshMediaReceivers, 1500);
      }
    } catch (_) {
      for (const [, suffix] of mediaReceiverRows) {
        $("media" + suffix + "Status").textContent = "Статус недоступен";
        $("media" + suffix + "Toggle").hidden = true;
      }
      if ($("tab-music")?.classList.contains("active") && !document.hidden) {
        mediaReceiverTimer = setTimeout(refreshMediaReceivers, 5000);
      }
    } finally {
      mediaReceiverRefreshing = false;
    }
  }

  let currentMusicProvider = "yandex";
  let voiceMusicProvider = "yandex";
  let voiceMusicLocked = false;
  let musicTabInitialized = false;
  let providerChoice = 0;
  let musicServices = [];
  let providerWrites = Promise.resolve();
  const musicDeepLink = new URLSearchParams(location.search).get("music");
  const spotifyDeepLink = musicDeepLink === "spotify";
  const soundCloudDeepLink = musicDeepLink === "soundcloud";
  const radioDeepLink = musicDeepLink === "radio";
  let openSpotifyFromLink = spotifyDeepLink;
  let openSoundCloudFromLink = soundCloudDeepLink;
  let openRadioFromLink = radioDeepLink;

  let radioStations = [];
  let radioOnlineStations = [];
  let radioHiddenPresetsCount = 0;
  let radioLastStationId = "";
  let radioGenre = "all";
  let radioRevision = -1;
  let radioLoaded = false;
  let lastRadioListSig = "";
  let radioSearchSeq = 0;

  function renderRadioList() {
    const box = $("radioStationList");
    if (!box) return;
    const m = state?.music || {};
    const activeId = (m.sourceType === "radio" && typeof m.trackId === "string" && m.trackId.startsWith("radio:"))
      ? m.trackId.slice(6)
      : "";
    const filterQ = ($("radioSearchInput")?.value || "").trim().toLowerCase();

    let items = [];
    if (radioGenre === "online") {
      items = radioOnlineStations;
    } else {
      items = radioStations.filter((st) => {
        if (radioGenre === "fav" && !st.favorite) return false;
        if (radioGenre !== "all" && radioGenre !== "fav" &&
            (st.genre || "").toLowerCase() !== radioGenre.toLowerCase()) return false;
        if (filterQ) {
          const hay = `${st.name || ""} ${st.genre || ""} ${st.codec || ""}`.toLowerCase();
          if (!hay.includes(filterQ)) return false;
        }
        return true;
      });
    }

    const listSig = JSON.stringify([radioGenre, filterQ, items.map((st) => [st.id, st.name, !!st.favorite, st.genre, st.codec, st.bitrate, st.country])]);
    if (listSig === lastRadioListSig && box.querySelectorAll(".radio-item").length === items.length) {
      const rows = box.querySelectorAll(".radio-item");
      items.forEach((st, i) => {
        const row = rows[i];
        if (!row) return;
        const isCurrent = Boolean(activeId && st.id === activeId);
        row.classList.toggle("active", isCurrent);
        const metaEl = row.querySelector(".radio-item-meta");
        if (metaEl) {
          const parts = [];
          if (st.genre) parts.push(st.genre);
          if (st.codec) parts.push(st.bitrate > 0 ? `${st.codec} ${st.bitrate}k` : st.codec);
          if (st.country) parts.push(st.country);
          if (isCurrent && m.playing) parts.push("в эфире");
          metaEl.textContent = parts.join(" · ");
        }
      });
      return;
    }
    lastRadioListSig = listSig;

    box.textContent = "";
    if (!items.length) {
      const empty = document.createElement("div");
      empty.className = "hint";
      empty.textContent = radioGenre === "online"
        ? "Введите название или жанр и нажмите «Найти в мире»."
        : "В этом фильтре пока нет станций.";
      box.appendChild(empty);
    } else {
      for (const st of items) {
        const row = document.createElement("div");
        const isCurrent = activeId && st.id === activeId;
        row.className = "radio-item" + (isCurrent ? " active" : "");

        const info = document.createElement("div");
        info.className = "radio-item-info";
        const nameEl = document.createElement("div");
        nameEl.className = "radio-item-name";
        nameEl.textContent = (st.favorite ? "★ " : "") + (st.name || "Без названия");
        const metaEl = document.createElement("div");
        metaEl.className = "radio-item-meta";
        const parts = [];
        if (st.genre) parts.push(st.genre);
        if (st.codec) parts.push(st.bitrate > 0 ? `${st.codec} ${st.bitrate}k` : st.codec);
        if (st.country) parts.push(st.country);
        if (isCurrent && m.playing) parts.push("в эфире");
        metaEl.textContent = parts.join(" · ");
        info.appendChild(nameEl);
        info.appendChild(metaEl);

        const acts = document.createElement("div");
        acts.className = "radio-item-actions";

        const favBtn = document.createElement("button");
        favBtn.type = "button";
        favBtn.className = "radio-icon-btn" + (st.favorite ? " fav" : "");
        favBtn.textContent = radioGenre === "online" ? "+ Мои" : (st.favorite ? "★" : "☆");
        favBtn.title = radioGenre === "online" ? "Сохранить станцию" : "Избранное";
        favBtn.addEventListener("click", (ev) => {
          ev.stopPropagation();
          toggleRadioStationFavorite(st, radioGenre === "online");
        });
        acts.appendChild(favBtn);

        if (radioGenre !== "online") {
          const delBtn = document.createElement("button");
          delBtn.type = "button";
          delBtn.className = "radio-icon-btn";
          delBtn.textContent = "×";
          delBtn.title = st.custom ? "Удалить станцию" : "Скрыть встроенную станцию";
          delBtn.addEventListener("click", (ev) => {
            ev.stopPropagation();
            removeRadioStation(st);
          });
          acts.appendChild(delBtn);
        }

        row.appendChild(info);
        row.appendChild(acts);
        row.addEventListener("click", () => playRadioStation(st));
        box.appendChild(row);
      }
    }

    if ($("radioCatalogMeta")) {
      $("radioCatalogMeta").textContent = radioGenre === "online"
        ? `Найдено в мире: ${radioOnlineStations.length}`
        : `Станций в каталоге: ${radioStations.length}`;
    }
    if ($("btnRadioResetDefaults")) {
      $("btnRadioResetDefaults").hidden = radioHiddenPresetsCount <= 0;
    }
  }

  function applyRadioPlaybackState(m) {
    m = m || {};
    const isRadio = m.sourceType === "radio";
    const stEl = $("radioNowStation");
    const trEl = $("radioNowTrack");
    const ban = $("radioStatusBanner");
    const btnT = $("btnRadioToggle");
    const btnF = $("btnRadioFav");

    if (stEl) {
      stEl.textContent = isRadio ? (m.sourceLabel || "Интернет-радио") : "Интернет-радио";
    }
    if (trEl) {
      if (!isRadio) {
        trEl.textContent = "Выберите станцию из списка или найдите в мире";
      } else if (m.error) {
        trEl.textContent = m.error;
      } else if (m.buffering) {
        trEl.textContent = "Подключение к потоку...";
      } else if (m.title) {
        trEl.textContent = (m.artist && m.artist !== m.sourceLabel) ? `${m.artist} — ${m.title}` : m.title;
      } else {
        trEl.textContent = "Прямой эфир";
      }
    }
    if (ban) {
      if (isRadio && m.error) {
        setSpriteText(ban, "warn", m.error);
        ban.className = "status-banner warn";
      } else if (isRadio && m.buffering) {
        setSpriteText(ban, "hourglass", `Буферизация: ${m.sourceLabel || "Радио"}...`);
        ban.className = "status-banner warn";
      } else if (isRadio && m.playing) {
        const codec = m.codecLabel ? ` · ${m.codecLabel}` : "";
        setSpriteText(ban, "antenna", `В эфире: ${m.sourceLabel || "Радио"}${codec}`);
        ban.className = "status-banner ok";
      } else if (isRadio && m.paused) {
        setSpriteText(ban, "pause", `Пауза: ${m.sourceLabel || "Радио"}`);
        ban.className = "status-banner";
      } else {
        ban.textContent = "Готово · выберите станцию или скажите «Алиса, включи радио»";
        ban.className = "status-banner";
      }
    }
    if (btnT) {
      const playing = isRadio && (m.playing || m.buffering);
      setSpriteText(btnT, playing ? "pause" : "play", playing ? "Пауза" : "Играть");
    }
    if (btnF) {
      const liked = isRadio && !!m.liked;
      btnF.textContent = liked ? "★" : "☆";
      btnF.classList.toggle("btn-accent", liked);
    }
    if (currentMusicProvider === "radio" && radioLoaded) {
      renderRadioList();
    }
  }

  async function loadRadioState() {
    try {
      const data = await api("/api/radio/state");
      radioStations = Array.isArray(data.stations) ? data.stations : [];
      radioLastStationId = data.lastStationId || "";
      radioHiddenPresetsCount = Number(data.hiddenPresetsCount || 0);
      if (typeof data.revision === "number") radioRevision = data.revision;
      radioLoaded = true;
      renderRadioList();
      if (data.music) applyRadioPlaybackState(data.music);
    } catch (e) {
      if ($("radioStatusBanner")) {
        setSpriteText($("radioStatusBanner"), "warn", "Ошибка загрузки списка радио: " + e.message);
      }
    }
  }

  function handleRadioRevision(rev) {
    if (typeof rev !== "number" || rev <= 0) return;
    if (rev !== radioRevision) {
      radioRevision = rev;
      if (currentMusicProvider === "radio") loadRadioState();
      else radioLoaded = false;
    }
  }

  async function playRadioStation(st) {
    try {
      const res = await api("/api/radio/play", "POST", {
        id: st.id || "",
        url: st.url,
        name: st.name,
        genre: st.genre || ""
      });
      if (!res.ok) throw new Error(res.error || "Ошибка запуска");
      showToast("Радио: " + (st.name || "поток"));
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function sendRadioCommand(action) {
    try {
      const res = await api("/api/radio/command", "POST", { action });
      if (res && res.ok === false) throw new Error(res.error || "Сервис не ответил");
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function toggleRadioStationFavorite(st, addOnline) {
    try {
      const body = addOnline
        ? {
            action: "add",
            name: st.name,
            url: st.url,
            genre: st.genre || "Мир",
            codec: st.codec || "",
            bitrate: st.bitrate || 0,
            favorite: true
          }
        : {
            action: "favorite",
            id: st.id,
            favorite: !st.favorite
          };
      const res = await api("/api/radio/stations", "POST", body);
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
      if (typeof res.revision === "number") radioRevision = res.revision;
      renderRadioList();
      showToast(addOnline ? `Сохранено: ${st.name}` : (!st.favorite ? `В избранном: ${st.name}` : "Убрано из избранного"));
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function removeRadioStation(st) {
    try {
      const res = await api("/api/radio/stations", "POST", { action: "delete", id: st.id });
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
      if (typeof res.revision === "number") radioRevision = res.revision;
      renderRadioList();
      showToast(st.custom ? "Станция удалена" : "Встроенная станция скрыта");
    } catch (e) {
      showToast("Ошибка удаления: " + e.message, true);
    }
  }

  async function searchRadioOnline() {
    const seq = ++radioSearchSeq;
    const q = ($("radioSearchInput")?.value || "").trim();
    const onlineBtn = $("radioGenreFilter")?.querySelector('[data-genre="online"]');
    if (onlineBtn) {
      radioGenre = "online";
      $("radioGenreFilter").querySelectorAll("[data-genre]").forEach((b) => {
        b.classList.toggle("active", b.dataset.genre === "online");
      });
    }
    if ($("radioCatalogMeta")) $("radioCatalogMeta").textContent = "Поиск в Radio-Browser...";
    try {
      const data = await api(`/api/radio/search?q=${encodeURIComponent(q)}&limit=30`);
      if (seq !== radioSearchSeq) return;
      radioOnlineStations = Array.isArray(data.stations) ? data.stations : [];
      renderRadioList();
    } catch (e) {
      if (seq !== radioSearchSeq) return;
      showToast("Ошибка поиска Radio-Browser: " + e.message, true);
    }
  }

  async function addCustomRadioStation() {
    const name = ($("radioAddName")?.value || "").trim();
    const genre = ($("radioAddGenre")?.value || "").trim();
    const url = ($("radioAddUrl")?.value || "").trim();
    if (!name || !url) {
      showToast("Укажите название и URL потока", true);
      return;
    }
    try {
      const res = await api("/api/radio/stations", "POST", { action: "add", name, genre, url, favorite: true });
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      if (typeof res.revision === "number") radioRevision = res.revision;
      if ($("radioAddName")) $("radioAddName").value = "";
      if ($("radioAddGenre")) $("radioAddGenre").value = "";
      if ($("radioAddUrl")) $("radioAddUrl").value = "";
      if (radioGenre === "online") {
        radioGenre = "all";
        $("radioGenreFilter")?.querySelectorAll("[data-genre]").forEach((b) => {
          b.classList.toggle("active", b.dataset.genre === "all");
        });
      }
      renderRadioList();
      showToast(`Станция добавлена: ${name}`);
    } catch (e) {
      showToast("Не удалось добавить: " + e.message, true);
    }
  }

  if ($("btnRadioPrev")) $("btnRadioPrev").addEventListener("click", () => sendRadioCommand("prev"));
  if ($("btnRadioToggle")) $("btnRadioToggle").addEventListener("click", () => sendRadioCommand("toggle"));
  if ($("btnRadioStop")) $("btnRadioStop").addEventListener("click", () => sendRadioCommand("stop"));
  if ($("btnRadioNext")) $("btnRadioNext").addEventListener("click", () => sendRadioCommand("next"));
  if ($("btnRadioTv")) $("btnRadioTv").addEventListener("click", () => sendRadioCommand("open"));
  if ($("btnRadioFav")) {
    $("btnRadioFav").addEventListener("click", async () => {
      if (!radioLoaded) await loadRadioState();
      const m = state?.music || {};
      const activeId = (m.sourceType === "radio" && typeof m.trackId === "string" && m.trackId.startsWith("radio:"))
        ? m.trackId.slice(6)
        : radioLastStationId;
      const st = radioStations.find((s) => s.id === activeId);
      if (st) {
        toggleRadioStationFavorite(st, false);
        return;
      }
      const onlineSt = radioOnlineStations.find((s) => s.id === activeId);
      if (onlineSt) {
        toggleRadioStationFavorite(onlineSt, true);
      } else if (m.sourceType === "radio" && m.streamUrl) {
        toggleRadioStationFavorite({ name: m.sourceLabel || m.artist || m.title || "Радио", url: m.streamUrl, genre: "Мир" }, true);
      }
    });
  }
  if ($("radioGenreFilter")) {
    $("radioGenreFilter").addEventListener("click", (ev) => {
      const btn = ev.target.closest("[data-genre]");
      if (!btn) return;
      radioGenre = btn.dataset.genre || "all";
      $("radioGenreFilter").querySelectorAll("[data-genre]").forEach((b) => {
        b.classList.toggle("active", b === btn);
      });
      if (radioGenre === "online" && radioOnlineStations.length === 0) {
        searchRadioOnline();
      } else {
        renderRadioList();
      }
    });
  }
  if ($("radioSearchInput")) {
    $("radioSearchInput").addEventListener("input", () => {
      if (radioGenre !== "online") renderRadioList();
    });
    $("radioSearchInput").addEventListener("keydown", (ev) => {
      if (ev.key === "Enter") searchRadioOnline();
    });
  }
  if ($("btnRadioOnlineSearch")) $("btnRadioOnlineSearch").addEventListener("click", searchRadioOnline);
  if ($("btnRadioAdd")) $("btnRadioAdd").addEventListener("click", addCustomRadioStation);
  if ($("btnRadioResetDefaults")) {
    $("btnRadioResetDefaults").addEventListener("click", async () => {
      try {
        const res = await api("/api/radio/stations", "POST", { action: "reset_defaults" });
        radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
        radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
        renderRadioList();
        showToast("Встроенные станции восстановлены");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      }
    });
  }

  function setSpotifyFrameVisibility() {
    const frame = $("musicSpotify");
    if (frame && frame.hasAttribute("src")) {
      frame.contentWindow?.postMessage({
        type: "openstation-spotify-visibility",
        active: currentMusicProvider === "spotify" && $("tab-music").classList.contains("active"),
      }, location.origin);
    }
    const scFrame = $("musicSoundCloud");
    if (scFrame && scFrame.hasAttribute("src")) {
      scFrame.contentWindow?.postMessage({
        type: "openstation-sc-visibility",
        active: currentMusicProvider === "soundcloud" && $("tab-music").classList.contains("active"),
      }, location.origin);
    }
  }

  function renderMusicProvider(provider) {
    currentMusicProvider = provider || (isMidi ? "radio" : "yandex");
    if (isMidi && currentMusicProvider !== "radio" &&
        !(Array.isArray(musicServices) && musicServices.some((s) => s.id === currentMusicProvider))) {
      currentMusicProvider = "radio";
    }
    const spotify = !isMidi && currentMusicProvider === "spotify";
    const soundcloud = !isMidi && currentMusicProvider === "soundcloud";
    const qobuz = !isMidi && currentMusicProvider === "qobuz";
    const tidal = !isMidi && currentMusicProvider === "tidal";
    const radio = currentMusicProvider === "radio";
    $("tab-music").classList.toggle("spotify-selected", spotify || qobuz || tidal || (currentMusicProvider !== "yandex" && !soundcloud && !radio));
    $("tab-music").classList.toggle("soundcloud-selected", soundcloud);
    $("tab-music").classList.toggle("radio-selected", radio || isMidi);
    $("musicYandexLogin").hidden = isMidi || currentMusicProvider !== "yandex";
    if ($("mediaReceivers")) $("mediaReceivers").hidden = isMidi;
    renderPluginMusic();
    // Unified single-player binding: unload inactive iframes so only one player lives in memory.
    const mountFrame = (id, active, src) => {
      const el = $(id);
      if (!el) return;
      el.hidden = !active;
      if (active) {
        if (!el.hasAttribute("src")) el.src = src;
      } else if (el.hasAttribute("src")) {
        el.removeAttribute("src");
      }
    };
    mountFrame("musicSpotify", spotify, "/spotify.html");
    mountFrame("musicSoundCloud", soundcloud, "/soundcloud.html");
    mountFrame("musicQobuz", qobuz, "/qobuz.html");
    mountFrame("musicTidal", tidal, "/tidal.html");
    if ($("musicRadio")) $("musicRadio").hidden = !radio;
    if (radio && !radioLoaded) loadRadioState();
    $("musicProvider").querySelectorAll("[data-provider]").forEach((btn) => {
      const active = btn.dataset.provider === currentMusicProvider;
      btn.classList.toggle("active", active);
      btn.setAttribute("aria-pressed", String(active));
    });
    if (!isMidi) setSpotifyFrameVisibility();
  }

  function renderVoiceMusicConfig(provider, locked) {
    voiceMusicProvider = provider || (isMidi ? "radio" : "yandex");
    voiceMusicLocked = Boolean(locked);
    const hintEl = $("musicVoiceHint");
    if (hintEl) {
      const svc = musicServices.find((s) => s.id === voiceMusicProvider);
      const name = svc ? svc.name : (voiceMusicProvider === "radio" ? "Интернет-радио" : voiceMusicProvider);
      hintEl.textContent = isMidi
        ? `По умолчанию активен: «${name}» (веб-панель, кнопка станции и голос). Голосом можно выбрать радиостанцию или сервис из плагинов.`
        : `По умолчанию активен: «${name}» (веб-панель, голос и экран ТВ). Голосом можно явно назвать другой сервис (например, «включи с Яндекс Музыки»).`;
    }
    if (state && state.music) {
      state.music.preferredProvider = voiceMusicProvider;
      applyMusicState(state.music);
    }
  }

  function saveVoiceMusicConfig(patch, toastText) {
    const nextProvider = patch.provider !== undefined ? patch.provider : voiceMusicProvider;
    const nextLocked = patch.locked !== undefined ? Boolean(patch.locked) : voiceMusicLocked;
    const choice = ++providerChoice;
    renderVoiceMusicConfig(nextProvider, nextLocked);
    providerWrites = providerWrites.then(async () => {
      try {
        const saved = await api("/api/music/provider", "POST", patch);
        if (choice === providerChoice) {
          renderVoiceMusicConfig(saved.provider || nextProvider, saved.locked);
          if (toastText) showToast(toastText);
        }
      } catch (error) {
        if (choice === providerChoice) {
          showToast(error.message, true);
          try {
            const saved = await api("/api/music/provider");
            renderVoiceMusicConfig(saved.provider, saved.locked);
          } catch (_) {}
        }
      }
    });
  }

  async function syncMusicProvider() {
    let overrideProvider = "";
    if (openSpotifyFromLink) {
      openSpotifyFromLink = false;
      if (!isMidi) overrideProvider = "spotify";
    } else if (openSoundCloudFromLink) {
      openSoundCloudFromLink = false;
      if (!isMidi) overrideProvider = "soundcloud";
    } else if (openRadioFromLink) {
      openRadioFromLink = false;
      overrideProvider = "radio";
    }
    if (overrideProvider) {
      musicTabInitialized = true;
      renderMusicProvider(overrideProvider);
    }
    const choice = providerChoice;
    try {
      await providerWrites;
      const data = await api("/api/music/provider");
      if (choice === providerChoice) {
        let services = Array.isArray(data.services) ? data.services : [];
        if (isMidi) {
          services = services.filter((s) => s && s.id && !["yandex", "spotify", "soundcloud", "qobuz", "tidal"].includes(s.id));
          if (!services.some((s) => s.id === "radio")) {
            services.unshift({ id: "radio", name: "Интернет-радио", actions: ["play_my_wave", "play", "pause", "stop", "prev", "next"] });
          }
        }
        musicServices = services;
        const group = $("musicProvider"); group.replaceChildren();
        for (const service of musicServices) {
          const btn = document.createElement("button"); btn.type = "button"; btn.className = "seg";
          btn.dataset.provider = service.id; btn.textContent = service.name; group.append(btn);
        }
        let activeProvider = data.provider || (isMidi ? "radio" : "");
        if (isMidi && !musicServices.some((s) => s.id === activeProvider)) activeProvider = "radio";
        renderVoiceMusicConfig(activeProvider, data.locked);
        const keepTab = musicTabInitialized && musicServices.some((s) => s.id === currentMusicProvider);
        musicTabInitialized = true;
        renderMusicProvider(overrideProvider || (keepTab ? currentMusicProvider : activeProvider));
      }
    } catch (_) {}
  }

  $("musicProvider").addEventListener("click", (event) => {
    const button = event.target.closest("[data-provider]");
    if (!button) return;
    const id = button.dataset.provider;
    if (!id) return;
    musicTabInitialized = true;
    renderMusicProvider(id);
    const svc = musicServices.find((s) => s.id === id);
    saveVoiceMusicConfig({ provider: id, locked: true }, `Плеер станции: ${svc ? svc.name : id}`);
  });
  function renderPluginMusic() {
    const panel = $("musicPlugin"); if (!panel) return;
    panel.hidden = ["yandex", "spotify", "soundcloud", "qobuz", "tidal", "radio"].includes(currentMusicProvider);
    if (panel.hidden) return;
    panel.replaceChildren();
    const service = musicServices.find(s => s.id === currentMusicProvider);
    const title = document.createElement("h3"); title.textContent = service?.name || "Выбранный сервис недоступен"; panel.append(title);
    const hint = document.createElement("p"); hint.className = "hint";
    hint.textContent = "Выбран для новых запусков. Голосовые команды «пауза» и «дальше» управляют текущим проигрывателем."; panel.append(hint);
    if (!service) return;
    const status = document.createElement("p"); status.setAttribute("aria-live", "polite"); panel.append(status);
    const buttons = document.createElement("div"); buttons.className = "btn-row"; panel.append(buttons);
    async function command(action, extra = {}) {
      buttons.querySelectorAll("button").forEach(b => b.disabled = true);
      try { await api("/api/music/control", "POST", {service: service.id, action, fromUi: true, ...extra}); await refresh(); }
      catch(e) { showToast(e.message, true); }
      finally { buttons.querySelectorAll("button").forEach(b => b.disabled = false); }
    }
    for (const [action,label] of [["play_my_wave","Включить музыку"],["prev","Назад"],["play","Продолжить"],["pause","Пауза"],["next","Дальше"],["stop","Стоп"]]) {
      if (!service.actions.includes(action)) continue;
      const b = document.createElement("button"); b.type="button"; b.className="btn btn-sm"; b.textContent=label;
      b.addEventListener("click", () => command(action)); buttons.append(b);
    }
    if(service.actions.includes("play_query")) {
      const form=document.createElement("form"), input=document.createElement("input"), b=document.createElement("button");
      form.className="input-send-row"; input.placeholder="Название песни"; input.setAttribute("aria-label","Найти песню"); b.textContent="Включить"; b.className="btn btn-sm";
      form.append(input,b); panel.append(form); form.addEventListener("submit", async e=>{e.preventDefault();if(input.value.trim()){b.disabled=true;await command("play_query",{query:input.value.trim()});b.disabled=false;}});
    }
    async function refresh() {
      try { const data=await api("/api/music/services"), state=data.services.find(s=>s.id===service.id)?.status;
        if (!panel.contains(status)) return;
        status.textContent=state?.ok ? ({playing:"Играет",paused:"На паузе",idle:"Остановлено"}[state.state] || "") + (state.title ? ": " + state.title : "") : "Не удалось получить состояние сервиса";
      } catch (_) { status.textContent="Сервис недоступен"; }
    }
    refresh();
  }
  $("musicSpotify").addEventListener("load", setSpotifyFrameVisibility);
  if ($("musicSoundCloud")) $("musicSoundCloud").addEventListener("load", setSpotifyFrameVisibility);
  window.addEventListener("message", (event) => {
    const frame = $("musicSpotify");
    const scFrame = $("musicSoundCloud");
    if (event.origin === location.origin && frame && event.source === frame.contentWindow &&
        event.data?.type === "openstation-spotify-height") {
      const height = Number(event.data.height);
      if (Number.isFinite(height)) frame.style.height = Math.max(280, Math.min(height, 14000)) + "px";
    }
    if (event.origin === location.origin && scFrame && event.source === scFrame.contentWindow &&
        event.data?.type === "openstation-sc-height") {
      const height = Number(event.data.height);
      if (Number.isFinite(height)) scFrame.style.height = Math.max(280, Math.min(height, 14000)) + "px";
    }
  });

  const RESET_SECTION_LABELS = {
    assistant: "Ассистент и голос",
    audio: "Звук, микрофоны и DSP",
    led_ring: "LED-кольцо сверху",
    led_screen: "Экранчик 25×16 и ночной режим",
    music: "Музыка по умолчанию",
    input: "Кнопки станции и пульт",
    alarms: "Будильники и таймеры",
    smart_home: "Умный дом и сценарии",
    plugins: "Плагины и ИИ-персонажи",
    network: "Сеть, город и OTA"
  };

  async function runSelectiveConfigReset(sections, allFlag = false) {
    const list = allFlag ? Object.keys(RESET_SECTION_LABELS) : (Array.isArray(sections) ? sections : []);
    if (!list.length) {
      showToast("Выберите хотя бы один раздел для сброса", true);
      return false;
    }
    const keepSecrets = $("resetKeepSecrets") ? $("resetKeepSecrets").checked : true;
    const names = list.map((s) => RESET_SECTION_LABELS[s] || s).join(", ");
    const msg = (allFlag
      ? "Сбросить ВСЕ настройки OpenStation Max к стандартным значениям?"
      : `Сбросить выбранные разделы (${names}) к стандартным значениям?`) +
      (keepSecrets
        ? "\n\nAPI-ключи и вход в аккаунты будут сохранены."
        : "\n\nВНИМАНИЕ: сохранённые API-ключи и привязки аккаунтов также будут очищены!");
    if (typeof window !== "undefined" && typeof window.confirm === "function" && !window.confirm(msg)) {
      return false;
    }
    const btnSel = $("btnResetSelected");
    const btnAll = $("btnResetFactory");
    const hint = $("resetStatusHint");
    if (btnSel) btnSel.disabled = true;
    if (btnAll) btnAll.disabled = true;
    if (hint) hint.textContent = "Выполняется сброс настроек…";
    try {
      const res = await api("/api/config/reset", "POST", {
        sections: list,
        all: !!allFlag,
        keepSecrets
      });
      applyTelemetry(res, true);
      if (list.includes("music") || allFlag) syncMusicProvider();
      if (list.includes("smart_home") || allFlag) loadHome();
      const doneText = `Сброшено: ${names}`;
      if (hint) hint.textContent = doneText;
      showToast(doneText);
      return true;
    } catch (e) {
      if (hint) hint.textContent = "Ошибка сброса: " + e.message;
      showToast("Ошибка сброса: " + e.message, true);
      return false;
    } finally {
      if (btnSel) btnSel.disabled = false;
      if (btnAll) btnAll.disabled = false;
    }
  }

  if ($("btnResetSelectAll")) {
    $("btnResetSelectAll").addEventListener("click", () => {
      document.querySelectorAll(".js-reset-sec").forEach((cb) => { cb.checked = true; });
    });
  }
  if ($("btnResetClearSel")) {
    $("btnResetClearSel").addEventListener("click", () => {
      document.querySelectorAll(".js-reset-sec").forEach((cb) => { cb.checked = false; });
    });
  }
  if ($("btnResetSelected")) {
    $("btnResetSelected").addEventListener("click", () => {
      const picked = Array.from(document.querySelectorAll(".js-reset-sec"))
        .filter((cb) => cb.checked)
        .map((cb) => cb.dataset.resetSec)
        .filter(Boolean);
      runSelectiveConfigReset(picked, false);
    });
  }
  if ($("btnResetFactory")) {
    $("btnResetFactory").addEventListener("click", () => {
      runSelectiveConfigReset(Object.keys(RESET_SECTION_LABELS), true);
    });
  }
  if ($("astVoice") && $("astOauthVoice")) {
    $("astVoice").addEventListener("change", () => {
      if ($("astRouting")?.value === "chatgpt_oauth" && $("astMode")?.value !== "openai") {
        $("astOauthVoice").value = $("astVoice").value;
      }
    });
    $("astOauthVoice").addEventListener("change", () => {
      if ($("astRouting")?.value === "chatgpt_oauth" && $("astMode")?.value !== "openai") {
        $("astVoice").value = $("astOauthVoice").value;
      }
    });
  }

  async function loadCustomBgStatus() {
    if (isMidi) return;
    const badge = $("customBgBadge");
    const wrap = $("customBgPreviewWrap");
    const img = $("customBgPreview");
    const rst = $("btnCustomBgReset");
    const chk = $("customBgUseHome");
    const st = $("customBgStatus");
    if (!badge) return;
    try {
      const r = await api("/api/screensaver/background/status");
      if (chk) chk.checked = !!r.useOnHome;
      if (r.exists) {
        badge.textContent = Math.max(1, Math.round((r.size || 0) / 1024)) + " КБ";
        badge.className = "badge ok";
        if (wrap) wrap.hidden = false;
        if (img && r.url) img.src = r.url;
        if (rst) rst.hidden = false;
        if (st) st.textContent = "Готово! Выберите сцену «Своё фото» на заставке ТВ.";
      } else {
        badge.textContent = "По умолчанию";
        badge.className = "badge";
        if (wrap) wrap.hidden = true;
        if (rst) rst.hidden = true;
        if (st) st.textContent = "";
      }
    } catch {}
  }

  function initCustomBg() {
    if (isMidi) return;
    const inp = $("customBgFileInput");
    const btn = $("btnCustomBgUpload");
    const rst = $("btnCustomBgReset");
    if (!btn || !inp) return;
    btn.addEventListener("click", () => inp.click());
    inp.addEventListener("change", async () => {
      const file = inp.files?.[0];
      inp.value = "";
      if (!file) return;
      if (file.size > 8 * 1024 * 1024) {
        showToast("Файл больше 8 МБ", true);
        return;
      }
      const st = $("customBgStatus");
      if (st) st.textContent = "Загрузка…";
      try {
        const useHome = $("customBgUseHome")?.checked ? "1" : "0";
        const resp = await fetch("/api/screensaver/background?home=" + useHome, {
          method: "POST",
          headers: { "Content-Type": file.type || "application/octet-stream" },
          body: file
        });
        const j = await resp.json().catch(() => ({}));
        if (!resp.ok || j.ok === false) throw new Error(j.error || ("HTTP " + resp.status));
        showToast("Обои загружены");
        loadCustomBgStatus();
      } catch (e) {
        if (st) st.textContent = "";
        showToast("Обои: " + e.message, true);
      }
    });
    rst?.addEventListener("click", async () => {
      if (!confirm("Сбросить загруженные обои?")) return;
      try {
        await api("/api/screensaver/background", "DELETE");
        showToast("Обои сброшены");
        loadCustomBgStatus();
      } catch (e) { showToast("Обои: " + e.message, true); }
    });
    const chkHome = $("customBgUseHome");
    chkHome?.addEventListener("change", async () => {
      if (rst && rst.hidden) return;
      try {
        await api("/api/screensaver/background/options", "POST", { useOnHome: !!chkHome.checked });
        showToast(chkHome.checked ? "Обои применены и на главный экран" : "Обои только для заставки");
        loadCustomBgStatus();
      } catch (e) {
        chkHome.checked = !chkHome.checked;
        showToast("Обои: " + e.message, true);
      }
    });
  }

  const house = window.createHouse({api,showToast,haCall,loadHome});
  const yandexHome = window.createYandexHouse({api, showToast,
    openHome: () => switchTab("home"),
    openSettings: () => window.revealSetting("yandexIotCard")
  });
  window.stationUi.viewChanged = (tab,index) => yandexHome.view(tab,index,isMidi);
  const panel = window.createStationPanel({api,switchTab,showToast,pushSystemVolume,loadApps,safeMediaUrl});
  async function init() {

    initCustomBg();
    let savedTab = null;
    try { savedTab = localStorage.getItem("os_tab"); } catch {}
    let status = null;
    try {
      status = await api("/api/status");
      setConn(true);
      applyTelemetry(status, true);
      if (status.platform === "midi" || status.hasAndroid === false) applyMidiUi();
      if (isMidi && savedTab === "remote") savedTab = "overview";
    } catch {
      setConn(false);
      showToast("Нет связи со станцией, переподключение...", true);
    }
    yandexHome.configure(status?.config?.yandexIot);
    switchTab(location.hash === "#home" ? "home" : (openSpotifyFromLink || openSoundCloudFromLink || openRadioFromLink) ? "music" : (savedTab || "overview"));
    if (status) {
      const hs = isMidi ? null : parseWizardHashStep();
      if (!isMidi && (hs || isPostOtaValid(status) || (status.config?.setupCompleted === false && !sessionStorage.getItem("os_wiz_dismissed")))) {
        openWizard(hs || 1);
      }
      if (!isMidi) loadApps();
      syncMusicProvider();
      if (!isMidi) {

        loadCustomBgStatus();
        refreshGigaAmAsrStatus();
      }
    }
    connectWs();
  }

  init();
})();

