// Run with node --test daemon/tests/web_controls_test.js. No browser dependencies.
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

function fragment(file, start, end) {
  const src = fs.readFileSync(path.join(__dirname, "../web_ui", file), "utf8").replace(/\r\n/g,"\n");
  const a = src.indexOf(start), b = src.indexOf(end, a);
  assert.ok(a >= 0 && b > a, "Can't locate " + start);
  return src.slice(a, b);
}

test("F_ckCensor loads on demand, confirms cache removal and stops polling when closed", async () => {
  const code = fragment("app.js", "function bindFkPanel()", "async function sendMusicCmd");
  const controls = {}, calls = [];
  const $ = id => controls[id] ||= {
    addEventListener(event, callback) { this[event] = callback; },
    getClientRects() { return [1]; }
  };
  let timer, confirm = false;
  const api = async (path, method, body) => {
    calls.push([path, method, body.op]);
    return {ok:true, state:"ready", count:42, enabled:true, badge:true, auto:false, played:3, restored:2, restore:true, fallbacks:1};
  };
  vm.runInNewContext(code, {
    $, document:{hidden:false}, api, window:{confirm: () => confirm},
    setTimeout(fn) { timer = fn; }, clearTimeout() { timer = null; }
  });
  assert.equal(calls.length, 0);
  $("fkPanel").open = true;
  $("fkPanel").toggle();
  await new Promise(resolve => setImmediate(resolve));
  assert.deepEqual(calls[0], ["/api/music/fkcensor","POST","status"]);
  assert.equal($("fkCount").textContent, "42");
  assert.equal($("fkEnabled").checked, true);
  assert.equal($("fkRestore").checked, true);
  assert.equal($("fkRestored").textContent, "2");
  $("fkClear").click();
  assert.equal(calls.length, 1);
  confirm = true;
  $("fkClear").click();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(calls.at(-1)[2], "clear");
  timer();
  $("fkBadge").checked = false;
  $("fkBadge").change();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(calls.at(-1)[2], "hide");
  $("fkPanel").open = false;
  $("fkPanel").toggle();
  assert.equal(timer, null);
});

function wyomingControls() {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  const nodes = {}, posts = [], errors = [];
  for (const [, id] of html.matchAll(/id="(wyo\w+|astWakeEn)"/g)) {
    assert.ok(!nodes[id], "duplicate control " + id);
    nodes[id] = {
      value: "", checked: false, textContent: "",
      addEventListener(type, cb) { this[type] = cb; }
    };
  }
  const code = fragment("app.js", "const PULSAR_NAME =", "const ALICE_STATE_RU =");
  const ui = vm.runInNewContext(code +
    "\n({ load:loadWyomingControls, status:showPulsarStatus, read:readWyomingControls, save:pushConfig })", {
    $: id => nodes[id], saveTimer: null, dirtySections: new Set(), configPushInFlight: 0,
    setTimeout: () => 1, clearTimeout() {}, showToast: msg => errors.push(msg),
    api: async (url, method, data) => posts.push([url, method, JSON.parse(JSON.stringify(data))]),
    applyTelemetry() {},
    async pushPartialConfig(patch) {
      posts.push(JSON.parse(JSON.stringify(patch)));
      return {config: patch};
    },
    syncWakePhraseUI(phrase) { nodes.phrase = phrase; }
  });
  return { ...ui, nodes, posts, errors, html };
}

test("Pulsar is opt-in and Wyoming saves the local wake settings atomically", async () => {
  const { nodes: n, load, read, save, posts, html } = wyomingControls();
  assert.doesNotMatch(html.match(/<input[^>]+id="wyoPulsarNearest"[^>]*>/)[0], /checked/);
  assert.match(html, /data-goto="alice" data-target="astMode"/);
  assert.match(html, /data-goto="system" data-target="wyoEn"/);
  load({ enabled: true, deviceName: "Макс", alwaysStream: true, useLocalKws: true, vadThreshold: 280 });
  assert.equal(read().pulsarNearest, false);
  assert.equal(n.wyoPulsarOptions.hidden, true);
  assert.equal(n.wyoAlways.checked, true);
  assert.equal(n.wyoUseLocalKws.checked, true);
  assert.equal(n.wyoVad.disabled, false);
  n.wyoPulsarNearest.checked = true;
  n.wyoPulsarNearest.change();
  assert.equal(n.wyoPulsarOptions.hidden, false);
  assert.equal(n.wyoAlways.disabled, true);
  assert.equal(n.wyoAlways.checked, false);
  assert.equal(n.wyoUseLocalKws.disabled, true);
  assert.equal(n.wyoUseLocalKws.checked, false);
  assert.equal(n.wyoVad.disabled, true);
  assert.equal(Number(n.wyoVad.value), 0);
  await save();
  assert.deepEqual(posts, [["/api/config", "POST", { wyoming: {
    enabled: true, deviceName: "Макс", alwaysStream: false, useLocalKws: false, vadThreshold: 0,
    pulsarNearest: true, pulsarName: "station-max", pulsarOffsetDb: 0
  } }]]);
  // Reloading a contradictory stored configuration cannot re-enable streaming.
  load({ ...posts[0][2].wyoming, alwaysStream: true, useLocalKws: true, vadThreshold: 400 });
  assert.equal(read().alwaysStream, false);
  assert.equal(read().useLocalKws, false);
  assert.equal(read().vadThreshold, 0);
  n.wyoPulsarNearest.checked = false;
  n.wyoPulsarNearest.change();
  assert.equal(n.wyoAlways.disabled, false);
  assert.equal(n.wyoAlways.checked, false);
  assert.equal(n.wyoUseLocalKws.disabled, false);
  assert.equal(n.wyoUseLocalKws.checked, false);
  assert.equal(n.wyoVad.disabled, false);
  n.wyoVad.value = "210";
  n.wyoVad.change();
  await save();
  assert.equal(posts[1][2].wyoming.vadThreshold, 210);
  assert.equal(posts[1][2].wyoming.pulsarNearest, false);
});

test("Pulsar validates unique LAN names and clamps integral gain without editing the satellite name", async () => {
  const { nodes: n, load, read, save, posts, errors } = wyomingControls();
  load({ enabled: true, deviceName: "Гостиная", pulsarNearest: true, pulsarName: "max_2-1", pulsarOffsetDb: -6 });
  assert.equal(read().pulsarOffsetDb, -6);
  for (const name of ["", "Кухня", "hello world", "name.x", "a".repeat(32)]) {
    n.wyoPulsarName.value = name;
    n.wyoPulsarName.change();
    assert.equal(n.wyoPulsarName.value, "max_2-1");
    await save();
  }
  assert.equal(errors.length, 5);
  assert.equal(posts.length, 0);
  n.wyoPulsarName.value = "a".repeat(31);
  n.wyoPulsarName.change();
  await save();
  assert.equal(posts[0][2].wyoming.pulsarName, "a".repeat(31));
  assert.equal(posts[0][2].wyoming.deviceName, "Гостиная");
  for (const [value, expected] of [["71", 24], ["-29", -24], ["3.5", 3], ["", 0]]) {
    n.wyoPulsarOffsetDb.value = value;
    n.wyoPulsarOffsetDb.change();
    await save();
    assert.equal(posts.at(-1)[2].wyoming.pulsarOffsetDb, expected);
  }
});

test("Pulsar offers explicit local activation even when Wyoming hides built-in phrase choices", async () => {
  const { nodes: n, status, load, posts } = wyomingControls();
  load({ enabled: true, pulsarNearest: true });
  status({ state: "wake_disabled" });
  assert.match(n.wyoPulsarStatus.textContent, /включите отклик.*Алиса/);
  assert.equal(n.wyoPulsarWakeRow.hidden, false);
  assert.equal(posts.length, 0);
  await n.wyoPulsarWake.click();
  assert.deepEqual(posts, [{ assistant: { wakeWordEnabled: true, wakePhrase: "alisa" } }]);
  assert.equal(n.astWakeEn.checked, true);
  assert.equal(n.phrase, "alisa");
  assert.equal(n.wyoPulsarWake.disabled, false);
  status({ state: "ready" });
  assert.equal(n.wyoPulsarWakeRow.hidden, true);
});

test("Pulsar shows actual decisions only and keeps polling independent of edits", () => {
  const { nodes: n, status, load } = wyomingControls();
  load({ pulsarNearest: true });
  n.wyoPulsarName.value = "draft";
  const stats = n.wyoPulsarStats;
  for (const state of ["off", "waiting_ha", "starting", "ready", "voting", "network_error", "kws_error", "inactive", "muted"]) {
    status({ state, lastWinner: "", wins: 0, losses: 0, lastLevelDb: 0, lastWinnerDb: 0 });
    assert.equal(stats.hidden, true);
    assert.equal(stats.textContent, "");
    assert.ok(n.wyoPulsarStatus.textContent.length);
    assert.doesNotMatch(n.wyoPulsarStatus.textContent, /Ожидание состояния Pulsar/);
  }
  status({ state: "ready", lastWinner: "midi", wins: 0, losses: 1, lastLevelDb: -42, lastWinnerDb: -35 });
  assert.equal(stats.hidden, false);
  assert.match(stats.textContent, /midi.*-42 дБ.*-35 дБ.*0.*1/);
  status({ state: "ready", lastWinner: "max", wins: 1, losses: 0, lastLevelDb: null });
  assert.doesNotMatch(stats.textContent, /дБ|undefined|NaN/);
  status(undefined);
  assert.equal(stats.hidden, true);
  assert.equal(stats.textContent, "");
  assert.equal(n.wyoPulsarName.value, "draft");
});

test("assistant controls show the effective persona settings for each provider", () => {
  const code = fragment("app.js", "function effectiveAssistantConfig(d)", "function providersFromStatus()");
  for (const [mode, routing, voiceKey] of [["gemini", "live", "voiceName"], ["openai", "live", "openaiVoice"], ["gemini", "chatgpt_oauth", "openaiOauthVoice"]]) {
    const d = {config: {assistant: {mode, routing, name: "base", followUpSec: 8}},
      assistant: {profileOverride: {active: true, name: "Макс", followUpSec: 3, effectiveVoiceName: "Puck"}}};
    const c = vm.runInNewContext(code + "\neffectiveAssistantConfig(d)", {d});
    assert.equal(c.name, "base"); // Persona changes may keep the activation name.
    assert.equal(c.followUpSec, 3);
    assert.equal(c[voiceKey], "Puck");
    assert.equal(d.config.assistant.name, "base");
  }
});

test("audio settings preserve native input with an empty select and allow explicit changes", () => {
  const code = fragment("app.js", 'if (want("audio") && $("eqPreset"))', 'if (want("location")');
  for (const [selected, expected] of [["", "stock_vqe"], ["stock_vqe", "stock_vqe"], ["aaudio", "aaudio"], ["alsa_16ch", "alsa_16ch"]]) {
    const payload = {};
    vm.runInNewContext(code, {
      payload, want: () => true, currentEqBands: [],
      state: {config: {audio: {captureMode: "stock_vqe"}}},
      $: id => id === "eqPreset" ? {value: "flat"} : id === "captureMode" ? {value: selected} : null,
      document: {querySelector: () => null}
    });
    assert.equal(payload.audio.captureMode, expected);
    assert.equal(payload.audio.nativeVqeEnabled, expected === "stock_vqe");
  }
});

test("Alice holds offer setup on the station and remote, preserving previous bindings", () => {
  const options = fragment("app.js", "const INPUT_ACTION_OPTIONS", "function createSpriteImg");
  const read = fragment("app.js", 'if ($("actShort"))', 'if ($("rotaryInvert"))');
  const makeSelect = allowPtt => ({
    dataset: {allowPtt}, options: [],
    appendChild(o) { this.options.push(o.value); },
    set value(v) { this.selected = this.options.includes(v) ? v : ""; }
  });
  const actLong = makeSelect("0"), remoteLong = makeSelect("1");
  const nodes = {actLong, remoteLong};
  const document = {querySelectorAll: () => Object.values(nodes), createElement: () => ({})};
  vm.runInNewContext(options, {document});
  assert.deepEqual(remoteLong.options.filter(a => a !== "push_to_talk"), actLong.options);
  assert.ok(!actLong.options.includes("push_to_talk"));
  const loadInput = input => vm.runInNewContext(read, {cfg: {input}, $: id => nodes[id]});
  loadInput({});
  assert.equal(actLong.selected, "setup_wizard");
  assert.equal(remoteLong.selected, "setup_wizard");
  for (const action of ["push_to_talk", "assistant", "next", "launcher", "vol_up", "none"]) {
    loadInput({actionLong: "led_cycle", remoteLong: action});
    assert.equal(actLong.selected, "led_cycle");
    assert.equal(remoteLong.selected, action);
  }
});

test("system panel keeps the JSON report and offers a separate log attachment", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  assert.match(html, /id="healthDownload"/);
  assert.match(html, /id="logDownload"[^>]+href="\/api\/logs\/download"[^>]+download="OpenStation-Max\.log">[^<]*1 МБ/);
});

test("settings search ranks specific actions first and skips unavailable controls", () => {
  const catalogue = fragment("settings.js", "const entries = [", "// Navigate without");
  const search = fragment("settings.js", "function normalize(value)", "function render()");
  const hidden = new Set();
  const lookup = vm.runInNewContext(catalogue + search + "\nq => findSettings(normalize(q))", {
    $: id => ({closest: selector => selector === "[hidden]" && hidden.has(id)})
  });
  assert.equal(lookup("").length, 8);
  assert.equal(lookup("Где скачать лог?")[0].id, "logDownload");
  assert.equal(lookup("добавить будильник")[0].kind, "alarm");
  assert.equal(lookup("таймер")[0].kind, undefined);
  assert.equal(lookup("подсветка")[0].id, "ringModes");
  assert.equal(lookup("Wi-Fi")[0].id, "devHost");
  assert.equal(lookup("шепот")[0].id, "astQuietWhisper");
  hidden.add("logDownload");
  assert.equal(lookup("скачать лог").some(x => x.id === "logDownload"), false);
  assert.equal(lookup("несуществующий запрос").length, 0);
});

test("APK picker allows iOS files and filters unsupported and oversized files before upload", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  const input = html.match(/<input[^>]*id="apkFileInput"[^>]*>/);
  assert.ok(input);
  assert.doesNotMatch(input[0], /\baccept=/);
  const code = fragment("app.js", "let apkInstalling = false", 'if ($("btnChooseApk")');
  const errors = [];
  const upload = vm.runInNewContext(code + "\nuploadAndInstallApk", {
    showToast: msg => errors.push(msg)
  });
  upload(null);
  upload({ name: "test.apk.txt", size: 20 });
  upload({ name: "TEST.APK", size: 160 * 1024 * 1024 + 1 });
  assert.equal(errors.length, 2);
  assert.match(errors[0], /\.apk/);
  assert.match(errors[1], /160 МБ/);
});

test("wake protection displays separate counters only when running", () => {
  const block = fragment("app.js", "const wakeStats =", "const bww =");
  const hint = {};
  const render = ww => vm.runInNewContext(block, { ww, $: id => id === "astWakeStats" && hint });
  render({ready:true, idleGuard:true, ignoredMentions:5, ignoredPlayback:2});
  assert.match(hint.textContent, /упоминаний — 5, шумов — 0, повторов из динамика — 2/);
  render({ready:true, idleGuard:false});
  assert.equal(hint.textContent, "");
  render({ready:false, idleGuard:true});
  assert.equal(hint.textContent, "");
});

const queue = fragment("plugins.js", "let dspPushTimer", "const DSP_PRESETS");
function makeQueue() {
  const errors = [];
  const schedule = vm.runInNewContext(queue + "\nscheduleDspWrite", {
    setTimeout, clearTimeout, toast: msg => errors.push(msg)
  });
  return { schedule, errors };
}
const turn = () => new Promise(resolve => setImmediate(resolve));

test("a slow DSP response never overwrites newer slider edits", async () => {
  const { schedule } = makeQueue();
  const sent = [], rendered = [];
  let release;
  const wait = new Promise(resolve => { release = resolve; });
  for (const value of [1, 2, 3]) {
    schedule(async current => {
      sent.push(value);
      if (value === 1) await wait;
      if (current()) rendered.push(value);
    }, 0, true);
  }
  assert.deepEqual(sent, [1]);
  release();
  await turn();
  assert.deepEqual(sent, [1, 3]);
  assert.deepEqual(rendered, [3]);
});

test("actions stay ordered and a failed request does not stall the queue", async () => {
  const { schedule, errors } = makeQueue();
  const events = [];
  schedule(() => events.push(1), 300, true);
  schedule(() => events.push(2), 300, true);
  schedule(async () => { events.push("reset"); throw Error("offline"); });
  schedule(() => events.push(3), 0, true);
  await turn();
  assert.deepEqual(events, [2, "reset", 3]);
  assert.equal(errors.length, 1);
});

test("vertical scroll rolls back, an immediate new horizontal drag still works", () => {
  const events = {};
  const root = { dataset: {}, addEventListener(name, fn) { events[name] = fn; } };
  class Element {
    constructor() { this.value = "1"; this.dataset = {}; }
    matches(selector) { return selector === 'input[type="range"]'; }
    closest() { return null; }
    dispatchEvent(e) { events[e.type]({ target: this }); }
  }
  const slider = new Element();
  const guard = fragment("plugins.js", "let activeTouchRollback", "guardTouchScrollControls(tabEl);");
  vm.runInNewContext(guard + "\nguardTouchScrollControls(root)", { Element, Event, root, document: root });
  const touch = (type, x, y) => events[type]({ target: slider, touches: [{clientX: x, clientY: y}] });
  touch("touchstart", 10, 10);
  slider.value = "4";
  touch("touchmove", 12, 32);
  touch("touchend");
  assert.equal(slider.value, "1");
  touch("touchstart", 10, 10);
  slider.value = "6";
  touch("touchmove", 40, 11);
  events.scroll();
  touch("touchend");
  assert.equal(slider.value, "6");
  assert.equal(slider.dataset.touchPending, undefined);
});

test("leaving radio resets all covers and re-enables shuffle", () => {
  const controls = [0, 1, 2].map(() => ({
    classList: { toggle() {} }, setAttribute(name, val) { this[name] = val; }
  }));
  const covers = [0, 1, 2].map(() => ({ getAttribute(name) { return this[name]; } }));
  const document = {
    body: { classList: { toggle() {} } },
    getElementById(id) { return { playerCoverImg: covers[0], btnMusicShuffle: controls[0] }[id]; },
    querySelectorAll(sel) {
      if (sel === '[data-mini="cover"]') return covers.slice(1);
      if (sel === '[data-mini="shuffle"]') return controls.slice(1);
      return [];
    }
  };
  const apply = vm.runInNewContext(
    fragment("app.js", "const $ =", "const isPostOtaValid") +
    fragment("app.js", "function applyMusicState(", "function applyBootanimState(") +
    "\napplyMusicState", { document });
  apply({sourceType: "radio", shuffle: true});
  assert.ok(controls.every(e => e.disabled && e["aria-pressed"] === "false"));
  assert.ok(covers.every(e => e.src === "/sprites/antenna.svg"));
  apply({sourceType: "playlist", shuffle: true});
  assert.ok(controls.every(e => !e.disabled && e["aria-pressed"] === "true"));
  assert.ok(covers.every(e => e.src === "/sprites/vinyl.png"));
});

test("muted microphones are distinct from an unavailable capture device", () => {
  const label = vm.runInNewContext(fragment("app.js", "function micInputLabel(", "function applyAliceBanner(") + "\nmicInputLabel");
  assert.equal(label({ backend: "paused_muted", channels: 0 }), "Микрофон выключен");
  assert.equal(label({ backend: "alsa_unavailable", channels: 0 }), "Микрофон недоступен");
  assert.equal(label({ backend: "paused_for_app", channels: 0 }), "Захват приостановлен");
});

test("physical mute takes precedence over software and blocks both quick controls", async () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  assert.match(html, /data-fire="btnQuickMute"[^<]*.*id="dashMic"/);
  const app = fragment("app.js", 'if ($("btnQuickMute")) {\n    $("btnQuickMute").addEventListener', 'if ($("btnQuickBt"))');
  const panel = fragment("panel.js", "const hardwareMuted=", 'updateToggle("dashBt"');
  const button = {addEventListener(name, fn) { this[name]=fn; }};
  const state = {config:{audio:{micMuted:false}}, audio:{micHardwareMuted:true}};
  const sent = [], notices = [], toggles = [];
  const ws = {readyState:1, send:msg => sent.push(JSON.parse(msg))};
  vm.runInNewContext(app, {state, ws, $:()=>button, showToast:msg=>notices.push(msg),
    api:async(path, method, body)=>sent.push(body),applyTelemetry(){}});
  const sync = () => vm.runInNewContext(panel, {d:state,cfg:state.config,updateToggle:(...args)=>toggles.push(args)});
  sync();
  assert.deepEqual(toggles.pop(),["dashMic",false,"Выкл. кнопкой"]);
  await button.click();
  ws.readyState = 3;
  await button.click();
  assert.equal(sent.length,0);
  assert.equal(notices.length,2);
  assert.match(notices[0], /кнопкой на станции/);
  state.audio.micHardwareMuted=false;
  sync();
  assert.deepEqual(toggles.pop(),["dashMic",true,"Включён"]);
  await button.click();
  assert.equal(sent[0].audio.micMuted,true);
  ws.readyState=1;
  await button.click();
  assert.equal(sent[1].cmd,"mute_toggle");
});

test("room recommendations require reliable data and can only trim bass", () => {
  const proposal = vm.runInNewContext(fragment("plugins.js", "function roomProposal", "function syncDspDomValues") + "\nroomProposal");
  for (const state of ["timeout", "noisy", "weak", "clipping", "cancelled", "measuring", "input_unavailable"]) {
    assert.throws(() => proposal({state, roomLowDb:-2, roomMidDb:0}));
  }
  assert.throws(() => proposal({state:"weak",weakHz:225}),/225 Гц/);
  assert.throws(() => proposal({state:"weak"}),/35%/);
  assert.throws(() => proposal({state:"input_unavailable"}),/без эхоподавления/);
  for (const value of [-4, 1, NaN, Infinity, "0", null]) {
    assert.throws(() => proposal({state:"ready", roomLowDb:value, roomMidDb:0}));
  }
  const settings = proposal({state:"ready", roomLowDb:-2.5, roomMidDb:0, extra:true});
  assert.deepEqual({...settings}, {roomLowDb:-2.5, roomMidDb:0});
});

test("dashboard clock uses four bounded glyphs and two separator dots", () => {
  const script=fragment("panel.js","function drawTime(","function draw(canvas");
  const points=[];
  const draw=vm.runInNewContext(script+"\ndrawTime", {buf:{fillRect:(x,y)=>points.push([x,y])}});
  for(const time of ["00:00","12:34","15:56","17:08","23:59"]){
    points.length=0;
    draw(time);
    assert.ok(points.length>30);
    assert.ok(points.every(([x,y])=>x>=0&&x<25&&y>=0&&y<16));
    assert.equal(points.filter(([x])=>x===12).length,2);
  }
});

test("dashboard handles old browser preferences and drops invalid entries", () => {
  const script=fragment("panel.js","const defaults=()=>Object.entries(labels)","function arrange()");
  const restore=old=>JSON.parse(vm.runInNewContext(script+"\nJSON.stringify(widgets)",{
    labels:{music:"Music",volume:"Volume",screen:"Screen"},read:()=>old
  }));
  assert.deepEqual(restore(null).map(w=>w.id),["music","volume","screen"]);
  const widgets=restore([{id:"screen",hidden:true},null,{id:"screen"},{id:"bad"}]);
  assert.deepEqual(widgets.map(w=>w.id),["screen","music","volume"]);
  assert.equal(widgets[0].hidden,true);
});

test("Zigbee lights separate RGB, white and brightness and send only completed changes", async () => {
  const calls=[], renders=[], errors=[];
  function createElement(tag) {
    return {tag, children:[], style:{setProperty(k,v){this[k]=v;}},
      append(...items){this.children.push(...items);},
      setAttribute(k,v){this[k]=v;},addEventListener(k,v){this[k]=v;}};
  }
  const draw=vm.runInNewContext('let lastZigbeeSig="";'+
    fragment("app.js","function zigbeeLightControls(","function applyZigbeeState(")+"\nzigbeeLightControls", {
      document:{createElement}, state:{}, applyZigbeeState:r=>renders.push(r),showToast:s=>errors.push(s),
      api:async(path,method,payload)=>{
        assert.equal(path,"/api/zigbee/device/control");assert.equal(method,"POST");
        calls.push({...payload});
        if(payload.rgb==="#0000ff")throw Error("unsupported_color");
        return {ready:true,devices:[]};
      }
    });
  const lamp={ieee:"0x0011223344556677",name:"Тест",state:{brightness:50,colorTemp:250,color:"#FF0000",colorMode:"rgb"}};
  assert.equal(draw(lamp,true),null);
  const white=draw({...lamp,supportsColorTemp:true},true);
  assert.equal(white.children.length,1);
  const slider=white.children[0].children[1];
  assert.equal(slider.value,"4000");
  slider.value="2500";slider.input();assert.equal(calls.length,0);
  await slider.change();
  assert.deepEqual(calls.shift(),{ieee:lamp.ieee,command:"color_temp",value:400});
  const rgb=draw({...lamp,supportsColor:true},true);
  const picker=rgb.children[0].children[1], presets=rgb.children[1].children;
  assert.equal(picker.value,"#FF0000");
  assert.equal(presets[0]["aria-pressed"],"true");
  picker.value="#40c0ff";
  await Promise.all([picker.change(),picker.change()]);
  assert.deepEqual(calls,[{ieee:lamp.ieee,command:"color",rgb:"#40c0ff"}]);
  assert.equal(renders.length,2);
  await presets.find(b=>b.title==="Синий").click();
  assert.match(errors[0],/не поддерживает RGB/);
  assert.equal(rgb.disabled,false);
  const offline=draw({...lamp,supportsColor:true,supportsColorTemp:true},false);
  assert.equal(offline.children.length,3);
  await offline.children[1].children[0].click();
  assert.equal(calls.length,2);
});

test("Web wizard keeps settings open on a rejected save, failed completion or missing confirmation",async()=>{
  const code=fragment("app.js","async function api(","function saveJson(")+
    fragment("app.js","async function pushPartialConfig(","async function applyDnsHost(")+
    fragment("app.js",'if ($("btnWizFinish")) {',"async function copyTextSafe(");
  for (const fail of ["save","complete","invalid_save","invalid_complete","none"]) {
    const calls=[],toasts=[];
    let closed=0;
    const button={addEventListener(_,fn){this.click=fn;}};
    vm.runInNewContext(code,{
      $:id=>id==="btnWizFinish"?button:null,configPushInFlight:0,buildWizAssistantPatch:()=>({}),
      showToast:(text,error=false)=>toasts.push(error),applyTelemetry(){},closeWizard(){++closed;},
      fetch:async path=>{
        calls.push(path);
        const step=path==="/api/config"?"save":"complete";
        const ok=fail!==step;
        return {ok,status:ok?200:500,json:async()=>fail==="invalid_"+step?{}:{config:{setupCompleted:step==="complete"}}};
      }
    });
    await Promise.all([button.click(),button.click()]);
    assert.equal(button.disabled,false);
    assert.equal(closed,fail==="none"?1:0);
    assert.deepEqual(toasts,[fail!=="none"]);
    assert.deepEqual(calls,fail.endsWith("save")?["/api/config"]:["/api/config","/api/setup/complete"]);
  }
});

test("Zigbee rejects missing status and failed commands even over HTTP 200",async()=>{
  let body;
  const api=vm.runInNewContext(fragment("app.js","async function api(","function saveJson(")+"\napi",{
    fetch:async()=>({ok:true,status:200,json:async()=>body})
  });
  await assert.rejects(api("/api/zigbee/status"));
  body={ok:false,hardwarePresent:true};
  await assert.rejects(api("/api/zigbee/device/control","POST",{}));
  body={ok:true};
  await api("/api/zigbee/device/interview","POST",{});
  body={hardwarePresent:false};
  assert.equal((await api("/api/zigbee/status")).hardwarePresent,false);
});

function zigbeePanel(api) {
  const createElement = tag => ({
    tagName:tag.toUpperCase(), style:{}, children:[],
    get childElementCount(){return this.children.length;},
    set innerHTML(text){assert.equal(text,"");this.children=[];},
    append(...items){this.children.push(...items);}, appendChild(item){this.append(item);},
    addEventListener(event,fn){this[event]=fn;}, setAttribute(){},
    contains(n){return this===n||this.children.some(child=>child.contains?.(n));},
    querySelectorAll(){return this.children;}
  });
  const grid=createElement("div"), select=createElement("select"), errors=[], state={};
  const nodes={zbDevicesGrid:grid, zigbeeCard:{}, zbChannelSelect:select};
  const document={createElement, activeElement:null, addEventListener(event,fn){this[event]=fn;}};
  const code=fragment("app.js",'let lastZigbeeSig = "";',"// ===================== Media Receivers");
  const apiMethods=vm.runInNewContext(code+"\n({apply:applyZigbeeState,refresh:refreshZigbee})",{
    $:id=>nodes[id],document,house:{zigbee(){}},api,state,showToast:(s,error)=>{if(error)errors.push(s);},
    setTimeout:fn=>fn()
  });
  const controls=()=>grid.children[0].children[2].children;
  const lamp=(brightness,ready=true)=>({hardwarePresent:true,ready,channel:16,devices:[
    {ieee:"0011",category:"light",supportsBrightness:true,state:{on:brightness>0,brightness}}
  ]});
  return {...apiMethods,controls,grid,select,errors,state,document,lamp};
}

test("Zigbee latest report survives a slow refresh and reappears after a focused edit", async () => {
  let release;
  const ui=zigbeePanel(()=>new Promise(resolve=>{release=resolve;}));
  ui.apply(ui.lamp(15));
  ui.document.activeElement=ui.controls()[1];
  const pending=ui.refresh();
  ui.apply(ui.lamp(48));
  release(ui.lamp(30));
  await pending;
  assert.equal(ui.controls()[1].value,"15");
  ui.document.activeElement=null;
  ui.grid.focusout();
  assert.equal(ui.controls()[1].value,"48");
  assert.equal(ui.state.zigbee.devices[0].state.brightness,48);
  ui.apply(ui.lamp(48,false));
  assert.ok(ui.controls()[0].disabled && ui.controls()[1].disabled);
});

test("Zigbee restores brightness and channel after failed requests", async () => {
  const ui=zigbeePanel(async path=>{
    if(path==="/api/zigbee/channel")return {ok:false,channel:20};
    throw Error("offline");
  });
  ui.apply(ui.lamp(33));
  const [,slider,label]=ui.controls();
  slider.value="50";slider.input();
  assert.equal(label.textContent,"50%");
  await slider.change();
  assert.equal(label.textContent,"33%");
  assert.equal(slider.value,"33");
  assert.equal(slider.disabled,false);
  ui.select.value="20";
  await ui.select.change();
  assert.equal(ui.select.value,"16");
  assert.equal(ui.errors.length,2);
});

test("Zigbee updates on moving from a field to a button and keeps unavailable channels locked", async () => {
  let finish;
  const ui=zigbeePanel(()=>new Promise(done=>{finish=done;}));
  ui.apply(ui.lamp(15));
  ui.document.activeElement=ui.controls()[1];
  ui.apply(ui.lamp(50));
  ui.grid.pointerdown({pointerId:1});
  ui.document.activeElement=ui.controls()[0];
  ui.grid.focusout();
  assert.equal(ui.controls()[1].value,"15");
  ui.document.pointerup({pointerId:1});
  assert.equal(ui.controls()[1].value,"50");
  ui.select.value="18";
  const pending=ui.select.change();
  ui.apply(ui.lamp(55));
  assert.equal(ui.select.value,"18");
  assert.ok(ui.select.disabled);
  ui.apply(ui.lamp(55,false));
  finish({ok:false});
  await pending;
  assert.ok(ui.select.disabled);
  assert.equal(ui.select.value,"16");
  ui.apply(ui.lamp(55));
  assert.equal(ui.select.disabled,false);
});

test("Zigbee scene editor filters unsupported brightness and RGB, preserves black and leading zeroes", () => {
  const devices=[{ieee:"0011",supportsColor:true,supportsBrightness:true},
    {ieee:"0022",category:"light",supportsColorTemp:true,supportsBrightness:false}];
  const root={children:[],append(a){this.children.push(a);}};
  const el=tag=>({tag,children:[],append(...items){this.children.push(...items);},
    replaceChildren(){this.children=[];},setAttribute(){},
    querySelectorAll(){return this.children.flatMap(n=>[n,...n.querySelectorAll()]).filter(n=>n.name);}});
  const api=vm.runInNewContext(fragment("house.js","const stepTypes=","for(const [i,d] of")+ "\n({targets,addStep})",{
    el,button:()=>el("button"),devices,$:()=>root,home:{haDevices:[{id:"ha:light.spot"}]},
    options:(select,rows,id)=>{select.value=id||rows[0][0];}
  });
  assert.deepEqual(Array.from(api.targets("color"),r=>r[0]),["zb:0011"]);
  assert.deepEqual(Array.from(api.targets("brightness"),r=>r[0]),["zb:0011","ha:light.spot"]);
  for(const value of [0,255,0xff0000,0x10ff]){
    const scene={op:"color",target:"zb:0011",value};
    api.addStep(scene);
    assert.deepEqual({...root.children.at(-1).step()},scene);
  }
});

test("Home readings distinguish power, energy and contact states", () => {
  const ui = vm.runInNewContext(fragment("house.js","const metrics=","let home=")+"\n({reading,title})");
  assert.equal(ui.reading({key:"zb:meter/power",value:0}), "0 Вт");
  assert.equal(ui.reading({key:"ha:sensor.m/energy",value:0.123}), "0,123 кВт·ч");
  assert.equal(ui.reading({key:"zb:door/open",value:0}), "Закрыто");
  assert.equal(ui.title({key:"zb:door/open",label:"Окно"}), "Zigbee · Окно · Контакт");
});

test("Home history respects time range, gaps, energy reset and empty data", () => {
  const nodes=[], caption={};
  const svg={style:{},replaceChildren:()=>{nodes.length=0;},append:n=>nodes.push(n)};
  const plot=vm.runInNewContext(fragment("house.js","function plot(","async function sensorChanged")+"\nplot",{
    $:id=>id==="houseChart"?svg:caption, fmt:String, stamp:String, metrics:{energy:["","кВт·ч"]},
    document:{createElementNS:(_,tag)=>({tag,setAttribute(k,v){this[k]=v;}})}
  });
  const now=100000;
  plot([[0,500],[90000,120],[90600,123],[99400,0],[now,2],[now+1,60]],24,"energy",now);
  assert.match(caption.textContent,/4 точек · прирост 5 кВт·ч/);
  assert.equal(nodes.find(n=>n.tag==="path").d.match(/M/g).length,2);
  const smallLeft=nodes.find(n=>n.tag==="line").x1;
  plot([[now-60,12345.678],[now,12346.678]],24,"energy",now);
  const axis=nodes.find(n=>n.tag==="line");
  const tick=nodes.find(n=>n.tag==="text");
  assert.ok(axis.x1>smallLeft);
  assert.ok(tick.x>=tick.textContent.length*7 && tick.x<axis.x1);
  assert.equal(nodes.find(n=>n.tag==="path").d.split("L").pop().trim().split(/[ ,]/)[0],"350");
  plot([],24,"energy",now);
  assert.equal(svg.style.display,"none");
  assert.equal(nodes.length,0);
});

function quickVolume(api) {
  const elements = {};
  const memory = new Map();
  const $ = id => elements[id] ||= {
    value: "0", classList: { toggle(name, flag) { this[name] = flag; } },
    parentElement: { style: { setProperty() {} } },
    setAttribute() {}, addEventListener() {}
  };
  const ctx = {
    $, api, clearTimeout, setTimeout, showToast() {},
    localStorage: {getItem: k=>memory.get(k), setItem:(k,v)=>memory.set(k,v)}
  };
  const source = fragment("app.js","let volTimer = null;", "let ampVolTimer") +
    fragment("app.js","function renderVolume(pct)", 'if ($("sysVol")) $("sysVol").addEventListener');
  vm.runInNewContext(source,ctx);
  return {...ctx, memory};
}

test("speaker mute restores the last volume without a microphone configuration write",async()=>{
  const requests = [];
  const ui = quickVolume(async (url,method,data)=>{
    requests.push([url,method,data.percent]);
    return {volumePercent:data.percent};
  });
  ui.confirmVolume(29);
  ui.$("volSilence").onclick();
  await turn();
  assert.equal(ui.$("badgeVol").classList["btn-danger"],true);
  assert.equal(ui.$("dashPercent").textContent,"0%");
  ui.$("volSilence").onclick();
  await turn();
  assert.equal(ui.$("sysVol").value,29);
  assert.equal(ui.$("badgeVol").classList["btn-danger"],false);
  assert.deepEqual(requests,[["/api/audio/volume","POST",0],["/api/audio/volume","POST",29]]);
});

test("volume keeps the latest edit, respects the night cap and rolls back a failed write",async()=>{
  const sent = [];
  let release;
  const ui = quickVolume(async (url,method,data)=>{
    sent.push(data.percent);
    if(sent.length===1) await new Promise(resolve=>{release=resolve;});
    if(sent.length===3) throw Error("offline");
    return {volumePercent:Math.min(data.percent,12)};
  });
  ui.confirmVolume(10);
  ui.pushSystemVolume(14,true);
  ui.pushSystemVolume(23,true);
  ui.pushSystemVolume(30,true);
  assert.deepEqual(sent,[14]);
  release();
  await turn();
  assert.deepEqual(sent,[14,30]);
  assert.equal(ui.$("volReadout").textContent,"12%");
  ui.pushSystemVolume(0,true);
  await turn();
  assert.equal(ui.$("dashPercent").textContent,"12%");
  assert.equal(ui.$("volQuick").value,12);
});

test("microphone status distinguishes playback, loopback and an idle echo estimator", () => {
  const label = vm.runInNewContext(fragment("app.js", "function micInputLabel", "// ===================== Бэкенд ассистента") + "\nmicInputLabel");
  const e = { backend: "aaudio_1ch_16k_vqe", channels: 1, sampleRate: 16000, aecEngine: "WebRTC AEC3",
              aecReference: "playback", nsEngine: "WebRTC NS2", aecActive: true, erleDb: 5.2, aecDelayMs: 42 };
  assert.match(label(e), /Yandex VQE.*AEC3.*звук станции.*NS2.*5.2 дБ.*42 мс/);
  assert.match(label({...e, aecActive:false}), /ожидание/);
  assert.match(label({...e, nsLevel:"adaptive"}), /NS2 .*адаптивный/);
  assert.match(label({...e, aecAligned:true}), /синхронизирован/);
  assert.doesNotMatch(label({...e, aecAligned:true, aecActive:false}), /синхронизирован/);
  assert.doesNotMatch(label({...e, aecActive:false}), /ERLE|мс/);
  assert.match(label({...e, backend:"alsa_16ch", aecReference:"loopback"}), /AEC3.*loopback/);
  assert.doesNotMatch(label({...e, aecEngine:"OFF", aecActive:false}), /AEC3/);
  assert.match(label({...e, backend:"paused_muted"}), /выключен/);
  const native = label({...e, backend:"stock_yandex_vqe_7mic_hwref", aecEngine:"Yandex VQE (installed library)"});
  assert.match(native, /Заводская Yandex VQE.*7 микрофонов.*обратная связь динамиков/);
  assert.doesNotMatch(native, /AAudio|AEC3|NS2|ERLE/);
});

test("ChatGPT OAuth status shows reconnect/errors, stops stale polls, and uses refreshStatus", async () => {
  const code = fragment("app.js", "async function refreshStatus(", "let cloudEditing = false;");
  const nodes = {
    cgOauthStatus: { textContent: "", className: "" },
    cgOauthDeviceBox: { hidden: true },
    cgOauthCode: { textContent: "" },
    cgOauthLink: { href: "", textContent: "" },
    btnCgOauthLogin: { textContent: "", disabled: false },
    btnCgOauthLogout: { hidden: true }
  };
  let intervalFn = null;
  let pollResponse = null;
  let pollResolve = null;
  const toasts = [];
  const telemetries = [];
  const ctx = {
    $: id => nodes[id] || null,
    document: { hidden: false },
    setInterval: fn => { intervalFn = fn; return 1; },
    clearInterval: () => { intervalFn = null; },
    showToast: (msg, err = false) => toasts.push([msg, err]),
    applyTelemetry: (s, pop) => telemetries.push([s, pop]),
    api: async path => {
      if (path === "/api/status") return { firmwareVersion: "2.0.17" };
      return new Promise(resolve => { pollResolve = () => resolve(pollResponse); });
    }
  };
  vm.runInNewContext(code, ctx);
  // Logged in + pending reconnect keeps device box visible and live status
  ctx.renderChatGptOAuth({ loggedIn: true, pending: true, userCode: "ABCD-1234", verificationUrl: "https://auth.openai.com/codex/device" });
  assert.equal(nodes.cgOauthDeviceBox.hidden, false);
  assert.equal(nodes.cgOauthCode.textContent, "ABCD-1234");
  assert.match(nodes.cgOauthStatus.textContent, /Переподключение/);
  assert.equal(nodes.cgOauthStatus.className, "status-banner live");
  assert.ok(typeof intervalFn === "function");

  // Stale in-flight poll cancelled before resolving must not re-open device box
  const inFlight = intervalFn();
  ctx.stopCgOauthPoll();
  ctx.renderChatGptOAuth({ loggedIn: false, pending: false, error: "" });
  assert.equal(nodes.cgOauthDeviceBox.hidden, true);
  pollResponse = { loggedIn: false, pending: true, userCode: "STALE-9999" };
  pollResolve();
  await inFlight;
  assert.equal(nodes.cgOauthDeviceBox.hidden, true);
  assert.equal(nodes.cgOauthCode.textContent, "ABCD-1234");

  // Logged in with refresh error surfaces warning instead of hiding error
  ctx.renderChatGptOAuth({ loggedIn: true, pending: false, email: "u@example.com", plan: "plus", error: "token expired" });
  assert.equal(nodes.cgOauthStatus.className, "status-banner warn");
  assert.match(nodes.cgOauthStatus.textContent, /token expired/);

  // Poll completing with loggedIn=true calls defined refreshStatus() -> applyTelemetry(..., false)
  ctx.renderChatGptOAuth({ loggedIn: false, pending: true, userCode: "NEW-5678" });
  const donePoll = intervalFn();
  pollResponse = { loggedIn: true, pending: false, email: "u@example.com", plan: "pro", error: "" };
  pollResolve();
  await donePoll;
  await turn();
  assert.equal(toasts.length, 1);
  assert.equal(toasts[0][1], false);
  assert.equal(telemetries.length, 1);
  assert.equal(telemetries[0][1], false);
});

test("DeepSeek voice is opt-in and cloud save selects the route with its own API key", async () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  assert.match(html, /<input type="checkbox" id="astDeepSeekVoice"\s*\/>/);
  const code = fragment("app.js", "let cloudEditing = false", "function syncProfiles(");
  const fields = {};
  const state = {config: {assistant: {mode:"openai", routing:"live", cloudProvider:"deepseek"}}};
  const sent = [], toasts = [];
  const ctx = {
    state, $: id => fields[id] ||= {value:"", checked:false},
    configPushInFlight: false, saveTimer: null, dirtySections: new Set(),
    showToast: msg => toasts.push(msg),
    api: async (url, method, {assistant}) => {
      assert.equal(url, "/api/config");
      assert.equal(method, "POST");
      sent.push(assistant);
      const {cloudApiKey, ...safe} = assistant;
      return {config: {assistant: {...safe, cloudKeySet: true}}};
    },
    applyTelemetry: next => { state.config = next.config; }
  };
  vm.runInNewContext(code, ctx);
  ctx.syncCloud(state.config.assistant);
  assert.equal(fields.astCloudModel.value, "deepseek-flash");
  assert.equal(fields.astDeepSeekVoice.checked, false);
  assert.equal(fields.astDeepSeekVoiceRow.hidden, false);
  fields.astCloudModel.value = "";
  fields.astCloudKey.value = "test-key";
  await ctx.saveCloud(false);
  assert.equal(sent[0].cloudModel, "deepseek-flash");
  assert.equal(sent[0].cloudApiKey, "test-key");
  assert.equal(sent[0].routing, "cloud");
  assert.equal(sent[0].mode, "gemini");
  assert.equal(sent[0].deepseekVoice, false);
  assert.equal(sent[0].geminiApiKey, undefined);
  assert.equal(fields.astCloudKey.value, "");
  assert.equal(ctx.deepSeekStatus(state.config.assistant).target, "astDeepSeekVoice");
  fields.astDeepSeekVoice.checked = true;
  await ctx.saveCloud(false);
  assert.equal(sent[1].deepseekVoice, true);
  assert.equal(sent[1].cloudApiKey, undefined);
  assert.equal(ctx.deepSeekStatus(state.config.assistant).target, undefined);
  assert.doesNotMatch(toasts.at(-1), /Gemini|test-key/);
  assert.equal(ctx.deepSeekStatus({...state.config.assistant, mode:"openai"}), null);
  assert.equal(ctx.deepSeekStatus({...state.config.assistant, cloudKeySet:false}).target, "astCloudKey");
  fields.astCloudProvider.value = "glm";
  ctx.fillCloudProvider(state.config.assistant, "glm");
  ctx.showCloudProvider();
  assert.equal(fields.astDeepSeekVoiceRow.hidden, true);
  assert.equal(fields.astDeepSeekVoice.checked, false);
  assert.equal(fields.astCloudModel.value, "");
  assert.equal(fields.astCloudClear.disabled, true);
  fields.astCloudModel.value = "custom-id";
  await ctx.saveCloud(false);
  assert.equal(sent.length, 2, "provider switch must require a new key");
});

test("voicesForProvider uses voiceProvider so ChatGPT OAuth OpenAI voices never pollute Gemini", () => {
  const code = fragment("app.js", "const FALLBACK_PROVIDERS =", "function setBlockVisible(");
  const ctx = {
    $: () => null,
    state: {
      config: { assistant: { mode: "gemini", routing: "chatgpt_oauth" } },
      assistant: {
        provider: "gemini",
        voiceProvider: "openai",
        voices: [{ id: "marin", label: "Marin", gender: "female", default: true }],
        providers: [
          { id: "gemini", voices: [{ id: "Aoede", label: "Aoede", gender: "female", default: true }] },
          { id: "openai", voices: [{ id: "marin", label: "Marin", gender: "female", default: true }] }
        ]
      }
    }
  };
  vm.runInNewContext(code, ctx);
  assert.deepEqual(ctx.voicesForProvider("gemini").map(v => v.id), ["Aoede"]);
  assert.deepEqual(ctx.voicesForProvider("openai").map(v => v.id), ["marin"]);
  assert.equal(ctx.isChatGptOAuthActive("gemini", "chatgpt_oauth"), true);
  assert.equal(ctx.isChatGptOAuthActive("openai", "chatgpt_oauth"), false);
});

test("plugins setPersonaVoiceContext switches to OpenAI voices for ChatGPT OAuth routing", () => {
  const code = fragment("plugins.js", "function setPersonaVoiceContext(", "async function refreshPersonaVoiceContext(");
  const ctx = { personaVoiceContext: {} };
  vm.runInNewContext(code, ctx);
  ctx.setPersonaVoiceContext({
    config: { assistant: { mode: "gemini", routing: "chatgpt_oauth", openaiOauthVoice: "coral", voiceName: "Aoede" } },
    assistant: {
      provider: "gemini",
      voiceProvider: "openai",
      voiceName: "coral",
      voices: [{ id: "marin", label: "Marin", gender: "female" }, { id: "coral", label: "Coral", gender: "female" }],
      providers: [
        { id: "gemini", voices: [{ id: "Aoede", label: "Aoede", gender: "female" }] },
        { id: "openai", voices: [{ id: "marin", label: "Marin", gender: "female" }, { id: "coral", label: "Coral", gender: "female" }] }
      ]
    }
  });
  assert.equal(ctx.personaVoiceContext.ready, true);
  assert.equal(ctx.personaVoiceContext.provider, "openai");
  assert.equal(ctx.personaVoiceContext.voiceName, "coral");
  assert.deepEqual(ctx.personaVoiceContext.voices.map(v => v.id), ["marin", "coral"]);
});

test("chunked APK uploader retries transient chunk failure, polls async install, and surfaces exact errors", async () => {
  const code = fragment("app.js", "let apkInstalling = false", 'if ($("btnChooseApk")');
  const nodes = {
    apkProgressWrap: { style: {} },
    apkProgressFill: { style: {} },
    apkProgressLabel: { textContent: "" },
    apkInstallStatus: { style: {}, className: "", textContent: "" }
  };
  const calls = [];
  const toasts = [];
  let appsLoaded = 0;
  let chunk1Fails = 1;
  let statusPolls = 0;

  const rawBytes = new Uint8Array(150000);
  rawBytes.set([0x50, 0x4b, 0x03, 0x04], 0);
  const fakeFile = {
    name: "Vimu.Media.Player.12.50.apk",
    size: rawBytes.length,
    slice(start, end) {
      const view = rawBytes.slice(start, end);
      return { async arrayBuffer() { return view.buffer; } };
    }
  };

  const ctx = {
    $: id => nodes[id] || null,
    Uint8Array,
    AbortController,
    setTimeout: fn => { fn(); return 1; },
    clearTimeout: () => {},
    encodeURIComponent,
    setSpriteText: (el, _icon, txt) => { el.textContent = txt; },
    showToast: (msg, err = false) => toasts.push([msg, err]),
    loadApps: () => { appsLoaded++; },
    fetch: async (url, opts = {}) => {
      calls.push([opts.method || "GET", url, opts.body ? opts.body.byteLength || opts.body.length : 0]);
      if (url === "/api/apps/upload/init") {
        return { ok: true, status: 200, async json() { return { ok: true, uploadId: "apk_test_1", chunkSize: 65536 }; } };
      }
      if (url.startsWith("/api/apps/upload/chunk")) {
        if (url.includes("offset=65536") && chunk1Fails-- > 0) {
          throw new Error("transient wifi drop");
        }
        return { ok: true, status: 200, async json() { return { ok: true }; } };
      }
      if (url === "/api/apps/upload/finish") {
        return { ok: true, status: 200, async json() { return { ok: true, state: "installing", jobId: "apk_test_1" }; } };
      }
      if (url.startsWith("/api/apps/upload/status")) {
        statusPolls++;
        if (statusPolls === 1) {
          return { ok: true, status: 200, async json() { return { ok: true, state: "installing" }; } };
        }
        return { ok: true, status: 200, async json() { return { ok: true, state: "done", output: "Success" }; } };
      }
      return { ok: true, status: 200, async json() { return { ok: true }; } };
    }
  };
  const upload = vm.runInNewContext(code + "\nuploadAndInstallApk", ctx);
  await upload(fakeFile);

  assert.equal(appsLoaded, 1);
  assert.equal(nodes.apkProgressFill.style.width, "100%");
  assert.match(nodes.apkInstallStatus.textContent, /установлено: Success/);
  assert.equal(toasts.at(-1)[1], false);
  // 150000 bytes / 65536 = 3 chunks + 1 retry on chunk 1 = 4 chunk POSTs
  assert.equal(calls.filter(c => c[1].startsWith("/api/apps/upload/chunk")).length, 4);
  assert.equal(statusPolls, 2);

  // Fatal 400 on chunk 0 immediately aborts session and shows exact server reason (no retries)
  const abortCalls = [];
  ctx.fetch = async (url) => {
    if (url === "/api/apps/upload/init") {
      return { ok: true, status: 200, async json() { return { ok: true, uploadId: "apk_bad", chunkSize: 65536 }; } };
    }
    if (url.startsWith("/api/apps/upload/chunk")) {
      return { ok: false, status: 400, async json() { return { ok: false, error: "Invalid APK file" }; } };
    }
    if (url === "/api/apps/upload/abort") {
      abortCalls.push(url);
      return { ok: true, status: 200, async json() { return { ok: true }; } };
    }
    return { ok: false, status: 500, async json() { return {}; } };
  };
  await upload(fakeFile);
  assert.equal(abortCalls.length, 1);
  assert.match(nodes.apkInstallStatus.textContent, /Invalid APK file/);
});

test("setup wizard and system tab expose timezone selectors with auto/manual API sync", async () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  assert.match(html, /id="wizTimezone"/);
  assert.match(html, /id="btnWizTzBrowser"/);
  assert.match(html, /id="wizTzHint"/);
  assert.match(html, /id="sysTimezone"/);
  assert.match(html, /id="astCloudOAuthTip"/);
  assert.match(html, /id="btnCloudToChatGptOAuth"/);
  assert.match(html, /id="btnModeToChatGptOAuth"/);
  assert.doesNotMatch(html, /miscRepairModal|btnOpenMiscModal|btnOpenMiscRestore/i);

  const tzHelpers = fragment("app.js", "  function normalizeUiTimezone(", "  function formatStationHMS(");

  const makeSelect = (vals) => {
    const opts = vals.map((v) => ({ value: v, textContent: v }));
    return {
      value: vals[0],
      disabled: false,
      options: opts,
      appendChild(o) { opts.push(o); }
    };
  };
  const wizSel = makeSelect(["auto", "Europe/Moscow", "Etc/GMT-5", "Europe/Kiev", "Asia/Yekaterinburg"]);
  const sysSel = makeSelect(["auto", "Europe/Moscow", "Etc/GMT-5", "Europe/Kiev", "Asia/Yekaterinburg"]);
  const wizHint = { textContent: "" };
  const ctx = {
    stationClockMeta: { offsetMs: 0, utcOffsetSec: 10800, tz: "", autoTimeZone: true, synced: false, source: "" },
    $: (id) => ({ wizTimezone: wizSel, sysTimezone: sysSel, wizTzHint: wizHint }[id] || null),
    document: { activeElement: null, createElement: () => ({ value: "", textContent: "" }) },
    formatStationHMS: () => "12:34",
    renderStationTimeWidget: () => {}
  };
  vm.runInNewContext(tzHelpers, ctx);

  assert.equal(ctx.normalizeUiTimezone("Asia/Almaty"), "Etc/GMT-5");
  assert.equal(ctx.normalizeUiTimezone("Europe/Kyiv"), "Europe/Kiev");

  ctx.applyStationTimeMeta({ epochMs: Date.now(), utcOffsetSec: 18000, tz: "Asia/Yekaterinburg", autoTimeZone: false, synced: true, source: "sntp" });
  assert.equal(wizSel.value, "Asia/Yekaterinburg");
  assert.equal(sysSel.value, "Asia/Yekaterinburg");
  assert.match(wizHint.textContent, /12:34 · Asia\/Yekaterinburg \(выбран вручную\)/);

  ctx.applyStationTimeMeta({ epochMs: Date.now(), utcOffsetSec: 10800, tz: "Europe/Moscow", autoTimeZone: true, synced: true, source: "sntp" });
  assert.equal(wizSel.value, "auto");
  assert.equal(sysSel.value, "auto");
  assert.match(wizHint.textContent, /авто по IP/);

  // Custom non-preset IANA zone dynamically appends an option without breaking select state
  ctx.applyStationTimeMeta({ epochMs: Date.now(), utcOffsetSec: 32400, tz: "Asia/Tokyo", autoTimeZone: false, synced: true, source: "sntp" });
  assert.equal(wizSel.value, "Asia/Tokyo");
  assert.equal(sysSel.value, "Asia/Tokyo");
});

test("left mini-player displays Spotify, external players, and preferred provider and routes transport cleanly", async () => {
  const miniTitle = { textContent: "" };
  const miniArtist = { textContent: "" };
  const miniLike = { disabled: false, classList: { toggle() {} } };
  const miniShuffle = { disabled: false, classList: { toggle() {} }, setAttribute(k, v) { this[k] = v; } };
  const document = {
    body: { classList: { toggle() {} } },
    getElementById() { return null; },
    querySelectorAll(sel) {
      if (sel === '[data-mini="title"]') return [miniTitle];
      if (sel === '[data-mini="artist"]') return [miniArtist];
      if (sel === '[data-mini="like"]') return [miniLike];
      if (sel === '[data-mini="shuffle"]') return [miniShuffle];
      return [];
    }
  };
  const apply = vm.runInNewContext(
    fragment("app.js", "const $ =", "const isPostOtaValid") +
    fragment("app.js", "function applyMusicState(", "function applyBootanimState(") +
    "\napplyMusicState", { document });

  // 1. Idle preferred provider = Spotify shows Spotify in mini-player
  apply({ sourceType: "idle", preferredProvider: "spotify" });
  assert.equal(miniTitle.textContent, "Spotify");
  assert.equal(miniArtist.textContent, "Spotify");
  assert.equal(miniShuffle.disabled, true);

  // 2. Playing external player shows its title/artist and disables like/shuffle
  apply({
    playing: true,
    sourceType: "external",
    sourceLabel: "SmartTube",
    externalPackage: "org.smarttube.stable",
    title: "Lofi Beats",
    artist: "Lofi Girl"
  });
  assert.equal(miniTitle.textContent, "Lofi Beats");
  assert.equal(miniArtist.textContent, "Lofi Girl");
  assert.equal(miniLike.disabled, true);
  assert.equal(miniShuffle.disabled, true);

  // 3. dispatchActiveMusicAction routes Spotify, external, and idle preferred provider properly
  const apiCalls = [];
  const ymCalls = [];
  const dispatchCtx = {
    state: { music: {} },
    voiceMusicProvider: "spotify",
    $: () => null,
    api: (url, method, body) => { apiCalls.push({ url, method, body }); return Promise.resolve({ ok: true }); },
    sendRadioCommand: (act) => apiCalls.push({ url: "radio:" + act }),
    sendMusicCmd: (payload) => ymCalls.push(payload),
    showToast: () => {}
  };
  const dispatch = vm.runInNewContext(
    fragment("app.js", "  function dispatchActiveMusicAction(", '  if ($("btnMusicPrev"))') +
    "\ndispatchActiveMusicAction", dispatchCtx);

  dispatchCtx.state.music = { playing: true, sourceType: "spotify", title: "Track" };
  dispatch("NEXT");
  assert.deepEqual(JSON.parse(JSON.stringify(apiCalls.pop())), { url: "/api/music/control", method: "POST", body: { action: "next", service: "spotify", fromUi: true } });

  dispatchCtx.state.music = { playing: true, sourceType: "external", externalPackage: "org.smarttube.stable", title: "Video" };
  dispatch("NEXT");
  assert.deepEqual(JSON.parse(JSON.stringify(apiCalls.pop())), { url: "/api/music/external/command", method: "POST", body: { action: "next", package: "org.smarttube.stable" } });

  dispatchCtx.state.music = { playing: false, paused: false, sourceType: "idle", preferredProvider: "soundcloud" };
  dispatch("PLAY_PAUSE");
  assert.deepEqual(JSON.parse(JSON.stringify(apiCalls.pop())), { url: "/api/music/soundcloud/command", method: "POST", body: { action: "play_wave" } });
  assert.equal(ymCalls.length, 0);
});

test("voice volume step control is wired in Web UI HTML and config sync", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  assert.match(html, /id="astVoiceVolStep"/);
  assert.match(html, /id="lblAstVoiceVolStep"/);
  assert.match(html, /«Тише»/);
  assert.match(html, /«Громче»/);
  const app = fs.readFileSync(path.join(__dirname, "../web_ui", "app.js"), "utf8");
  assert.match(app, /voiceVolumeStep:\s*Math\.max\(1,\s*Math\.min\(30,\s*parseInt\(\$\("astVoiceVolStep"\)/);
  assert.match(app, /cfgAst\.voiceVolumeStep/);
  assert.match(html, /id="alarmVolume"/);
  assert.match(html, /id="timerVolume"/);
  assert.match(app, /alarmVolume:/);
  assert.match(app, /timerVolume:/);
});

test("LED ring brightness uses 0..100% UI and monochrome 25x16 screen hides color picker & renders white pixels", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  assert.match(html, /<input[^>]+id="ringBrightness"[^>]+min="0"[^>]+max="100"[^>]+value="63"/);
  assert.match(html, /<span id="lblBrightness">63%<\/span>/);
  assert.match(html, /<input type="hidden" id="scrColor" value="#ffffff"\s*\/>/);
  assert.doesNotMatch(html, /<input type="color" id="scrColor"/);

  const drawSrc = fragment("panel.js", "function draw(canvas,mode,i){", "async function preview(){");
  const drawn = [];
  const fakeCtx = {
    fillStyle: "",
    clearRect() {},
    beginPath() {},
    arc() {},
    fill() { drawn.push(this.fillStyle); }
  };
  const fakeBuf = {
    fillStyle: "",
    font: "",
    clearRect() {},
    fillRect() {},
    fillText() {},
    measureText() { return { width: 10 }; },
    getImageData() { return { data: new Uint8ClampedArray(25 * 16 * 4) }; }
  };
  const facePixels = new Uint8Array(60 * 400 * 3);
  // Colored green and red pixels from face frames must render as monochrome white rgb(v,v,v)
  facePixels[0] = 30; facePixels[1] = 240; facePixels[2] = 90;
  facePixels[3] = 250; facePixels[4] = 20; facePixels[5] = 20;
  const drawFn = vm.runInNewContext(drawSrc + "\ndraw", {
    buf: fakeBuf,
    pixels: facePixels,
    drawTime() {},
    stationHHMM: () => "12:00",
    $: () => ({ value: "#ff0000" })
  });
  drawFn({ getContext: () => fakeCtx }, "face", 0);
  assert.equal(drawn.length, 400);
  for (const idx of [0, 1]) {
    const m = drawn[idx].match(/^rgb\((\d+),(\d+),(\d+)\)$/);
    assert.ok(m, "Expected rgb(...) for active pixel, got " + drawn[idx]);
    assert.equal(m[1], m[2]);
    assert.equal(m[2], m[3]);
    assert.ok(Number(m[1]) > 80);
  }
  assert.equal(drawn[2], "#21282a");
});

test("selective settings reset card is searchable and posts chosen categories to /api/config/reset", async () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  assert.match(html, /id="resetCard"/);
  for (const sec of ["assistant", "audio", "led_ring", "led_screen", "music", "input", "alarms", "smart_home", "plugins", "network"]) {
    assert.match(html, new RegExp(`data-reset-sec="${sec}"`));
  }
  assert.match(html, /id="resetKeepSecrets"\s+checked/);

  const catalogue = fragment("settings.js", "const entries = [", "// Navigate without");
  const search = fragment("settings.js", "function normalize(value)", "function render()");
  const lookup = vm.runInNewContext(catalogue + search + "\nq => findSettings(normalize(q))", {
    $: () => ({ closest: () => false })
  });
  assert.equal(lookup("сброс настроек")[0].id, "resetCard");

  const resetCode = fragment("app.js", "  const RESET_SECTION_LABELS =", '  if ($("btnResetSelectAll"))');
  const calls = [];
  const hintNode = { textContent: "" };
  const runReset = vm.runInNewContext(resetCode + "\nrunSelectiveConfigReset", {
    window: { confirm: () => true },
    $: (id) => {
      if (id === "resetKeepSecrets") return { checked: true };
      if (id === "resetStatusHint") return hintNode;
      return null;
    },
    api: async (url, method, body) => { calls.push({ url, method, body }); return { ok: true, config: {} }; },
    applyTelemetry: () => {},
    syncMusicProvider: () => {},
    loadHome: () => {},
    showToast: () => {}
  });
  const ok = await runReset(["assistant", "audio"], false);
  assert.equal(ok, true);
  assert.equal(calls.length, 1);
  assert.deepEqual(JSON.parse(JSON.stringify(calls[0])), {
    url: "/api/config/reset",
    method: "POST",
    body: { sections: ["assistant", "audio"], all: false, keepSecrets: true }
  });
  assert.match(hintNode.textContent, /Ассистент и голос/);
});

test("10-band EQ uses rotated cross-browser vertical sliders, screen auto-brightness is visible, and Sound tab exposes mic controls", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  const css = fs.readFileSync(path.join(__dirname, "../web_ui", "style.css"), "utf8");
  const appJs = fs.readFileSync(path.join(__dirname, "../web_ui", "app.js"), "utf8");

  assert.doesNotMatch(css, /writing-mode:\s*vertical-lr/);
  assert.match(css, /\.eq-slider-wrap\s*\{/);
  assert.match(css, /\.eq-col input\[type="range"\][\s\S]*?transform:\s*rotate\(-90deg\)/);
  assert.match(appJs, /wrap\.className\s*=\s*"eq-slider-wrap"/);

  const tabSoundIdx = html.indexOf('id="tab-sound"');
  const tabHomeIdx = html.indexOf('id="tab-home"');
  assert.ok(tabSoundIdx > 0 && tabHomeIdx > tabSoundIdx);
  const soundHtml = html.slice(tabSoundIdx, tabHomeIdx);
  assert.match(soundHtml, /id="detailsSoundMic"/);
  assert.match(soundHtml, /id="soundMicSensitivity"/);

  const scrAutoIdx = soundHtml.indexOf('id="scrAutoBri"');
  const otherScreenDetailsIdx = soundHtml.indexOf("Другие настройки экрана");
  assert.ok(scrAutoIdx > 0 && otherScreenDetailsIdx > scrAutoIdx);
});

test("custom LLM provider configurator supports presets, custom base URL, per-provider stored keys, and live /models list", async () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  assert.match(html, /id="astCloudPresetGrid"/);
  assert.match(html, /data-cprov="groq"/);
  assert.match(html, /data-cprov="openrouter"/);
  assert.match(html, /data-cprov="ollama"/);
  assert.match(html, /id="astCloudBaseUrl"/);
  assert.match(html, /id="btnAstCloudModels"/);

  const code = fragment("app.js", "let cloudEditing = false", "function syncProfiles(");
  const fields = {};
  const state = {
    config: {
      assistant: {
        mode: "gemini",
        routing: "cloud",
        cloudProvider: "deepseek",
        cloudKeySet: true,
        cloudSavedKeyProviders: ["deepseek", "groq"]
      }
    }
  };
  const calls = [], toasts = [];
  const ctx = {
    state,
    $: (id) => (fields[id] ||= { value: "", checked: false }),
    configPushInFlight: false,
    saveTimer: null,
    dirtySections: new Set(),
    showToast: (msg) => toasts.push(msg),
    api: async (url, method, body) => {
      calls.push({ url, method, body });
      if (url === "/api/assistant/cloud_models") {
        return { ok: true, models: ["llama-3.3-70b-versatile", "qwen/qwen3-32b"] };
      }
      return {
        config: {
          assistant: {
            ...state.config.assistant,
            ...body.assistant,
            cloudKeySet: true
          }
        }
      };
    },
    applyTelemetry: (next) => { state.config = next.config; }
  };
  vm.runInNewContext(code, ctx);

  // Switching to Groq pre-fills Groq's API base URL and recognizes its stored per-provider key
  ctx.selectCloudProviderUI("groq");
  assert.equal(fields.astCloudBaseUrl.value, "https://api.groq.com/openai/v1");
  assert.match(fields.astCloudKey.placeholder, /Ключ сохранён/);

  // Fetching /api/assistant/cloud_models auto-fills first model when input is empty
  await ctx.fetchCloudModelsList();
  assert.equal(calls[0].url, "/api/assistant/cloud_models");
  assert.equal(calls[0].body.provider, "groq");
  assert.equal(fields.astCloudModel.value, "llama-3.3-70b-versatile");

  // Saving Groq without re-typing key reuses stored per-provider key on speaker
  await ctx.saveCloud(false);
  assert.equal(calls[1].url, "/api/config");
  assert.equal(calls[1].body.assistant.cloudProvider, "groq");
  assert.equal(calls[1].body.assistant.cloudApiKey, undefined);
  assert.equal(calls[1].body.assistant.cloudModel, "llama-3.3-70b-versatile");
});

test("LED screen option disables assistant reply marquee and is searchable", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  assert.match(html, /for="scrDisableReplyMarquee">Отключить бегущую строку при ответах<\/label>/);
  assert.match(html, /id="scrDisableReplyMarquee"/);

  const collect = fragment("app.js", 'if (want("ledScreen") && $("scrMode"))', 'if (want("audio") && $("eqPreset"))');
  const fields = {
    scrMode: { value: "clock" },
    scrFace: { value: "auto" },
    scrBackground: { checked: true },
    scrGlitches: { checked: true },
    scrEmotions: { checked: true },
    scrEffects: { checked: true },
    scrText: { value: "TEST" },
    scrBri: { value: "90" },
    clockStyle: { value: "classic" },
    visualizerStyle: { value: "pulse_bars" },
    autoMusicVisualizer: { checked: true },
    scrSleepClock: { checked: true },
    scrTimerCountdown: { checked: true },
    scrDisableReplyMarquee: { checked: true }
  };
  const payload = {};
  vm.runInNewContext(collect, { payload, want: () => true, $: id => fields[id] || null });
  assert.equal(payload.ledScreen.disableReplyMarquee, true);

  const catalogue = fragment("settings.js", "const entries = [", "// Navigate without");
  const search = fragment("settings.js", "function normalize(value)", "function render()");
  const lookup = vm.runInNewContext(catalogue + search + "\nq => findSettings(normalize(q))", {
    $: () => ({ closest: () => null })
  });
  assert.equal(lookup("бегущая строка при ответах")[0].id, "scrDisableReplyMarquee");
});

test("mobile bottom navigation keeps 5-column unclipped grid for Alice orb and More tab", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  assert.match(html, /id="dashMore"[^>]*>.*<span>Ещё<\/span><\/button>/);

  const css = fs.readFileSync(path.join(__dirname, "../web_ui", "style.css"), "utf8");
  assert.match(css, /\.bottom-nav\s*\{[^}]*grid-template-columns:\s*repeat\(5,\s*minmax\(0,\s*1fr\)\)[^}]*overflow:\s*visible;/);

  const kt = fs.readFileSync(path.join(__dirname, "../../mobile/app/src/main/java/com/openstation/mobile/MainActivity.kt"), "utf8");
  assert.match(kt, /mobile-enhancements\.js/);
  const enh = fs.readFileSync(path.join(__dirname, "../../mobile/app/src/main/assets/mobile-enhancements.js"), "utf8");
  assert.doesNotMatch(enh, /bottom-nav\{[^}]*overflow-y:hidden/);
  assert.match(enh, /nav\.bottom-nav\{[^}]*overflow:visible!important/);
  assert.match(enh, /data-osm-theme="light"/);
  assert.match(enh, /osm-dock-bg/);
});

test("agent orchestrator defaults to gemini-4-live + gemini-3.6-flash with 7 agents and Gemini key rotation", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui", "index.html"), "utf8");
  assert.match(html, /id="astModel"[^>]*value="gemini-4-live"/);
  assert.match(html, /id="astAgentOrchestrator"/);
  assert.match(html, /yandex_music.*news/);
  assert.match(html, /id="astAgentModel"[^>]*value="gemini-3\.6-flash"/);
  assert.match(html, /id="btnStopAgent"/);
  assert.match(html, /id="astGeminiFallbackKeys"/);
  assert.match(html, /id="btnClearGeminiFallbackKeys"/);
  assert.match(html, /id="geminiKeyPoolHint"/);

  const appJs = fs.readFileSync(path.join(__dirname, "../web_ui", "app.js"), "utf8");
  assert.match(appJs, /const GEMINI_MODEL = "gemini-4-live"/);
  assert.match(appJs, /msg\.type === "agent_event"/);
  assert.match(appJs, /\/api\/assistant\/agents\/stop/);
  assert.match(appJs, /geminiFallbackKeys/);
  assert.match(appJs, /clearGeminiFallbackKeys/);

  const catalogue = fragment("settings.js", "const entries = [", "// Navigate without");
  const search = fragment("settings.js", "function normalize(value)", "function render()");
  const lookup = vm.runInNewContext(catalogue + search + "\nq => findSettings(normalize(q))", {
    $: () => ({ closest: () => null })
  });
  assert.equal(lookup("оркестратор 3.6 flash")[0].id, "astAgentOrchestrator");
  assert.equal(lookup("ротация резервный ключ gemini")[0].id, "astGeminiFallbackKeys");
});

test("ChatGPT settings verify the selected voice model without accepting a fallback", async () => {
  const code = fragment("app.js", "function buildAssistantTestBody(", "const WIZ_PROMPTS =");
  const controls = {astOauthRealtimeModel:{value:"gpt-live-1.1-codex"}};
  const ctx = {
    $: id => controls[id],
    state: {config:{assistant:{openaiOauthRealtimeModel:"gpt-realtime-1.5"}}},
    setSpriteText: (el, icon, text) => Object.assign(el, {icon, text})
  };
  vm.runInNewContext(code, ctx);
  const target = {classList:{contains: () => false}};
  const body = ctx.buildAssistantTestBody("chatgpt_oauth", "ast");
  assert.equal(body.probeVoiceModel, "gpt-live-1.1-codex");
  assert.equal(ctx.buildAssistantTestBody("chatgpt_oauth", "wiz").probeVoiceModel, undefined);
  for (const [model, realtime, expected] of [
    ["gpt-realtime-1.5", true, false], [body.probeVoiceModel, false, false],
    [undefined, true, false], [body.probeVoiceModel, true, true]
  ]) {
    ctx.api = async (path, method, data) => {
      assert.equal(path, "/api/assistant/test");
      assert.equal(method, "POST");
      assert.equal(data.probeVoiceModel, body.probeVoiceModel);
      return {ok:true, model, realtime, latencyMs:123};
    };
    const result = await ctx.runAssistantTest("chatgpt_oauth", body, target);
    assert.equal(result.ok, expected);
    assert.equal(target.icon, expected ? "check" : "cross");
    if (expected) assert.ok(target.text.includes(model));
  }
});
