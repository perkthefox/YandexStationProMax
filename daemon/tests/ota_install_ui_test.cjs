// Exercise the real panel and wizard handlers without a browser or network.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const source = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
const begin = source.indexOf("  let otaInstallBusy = false;");
const end = source.indexOf("  window.addEventListener(", begin);
const setup = source.indexOf('  if ($("btnWizOtaInstall")) {\n    $("btnWizOtaInstall").addEventListener');
const setupEnd = source.indexOf('  if ($("btnWizRestartDaemon"))', setup);
assert(begin >= 0 && end > begin && setup >= 0 && setupEnd > setup);
assert.equal(source.split('"/api/ota/install"').length - 1, 1, "all installations must share this guard");

const upstream = "Olegu621/OPENSTATION";
const fork = "perkthefox/YandexStationProMax";
const install = "btnOtaInstall", reinstall = "btnOtaReinstall", wizard = "btnWizOtaInstall";
function fixture({ platform = "max", repo = upstream, cached = fork, cold = false, choices = [] } = {}) {
  const handlers = {}, requests = [], dialogs = [], errors = [];
  const status = { platform, hasAndroid: platform !== "midi", ota: { repo: cached }, firmwareVersion: "2.0.33" };
  const ctx = {
    state: cold ? null : status, isMidi: platform === "midi", otaPendingRestart: false,
    $: id => ({ addEventListener(type, cb) { assert.equal(type, "click"); handlers[id] = cb; } }),
    confirm(text) {
      dialogs.push(text);
      assert.equal(requests.filter(r => r.method === "POST").length, 0);
      assert.equal(ctx.otaPendingRestart, false);
      return choices.shift() === true;
    },
    showToast(message, error) { if (error) errors.push(message); },
    applyOtaState() {},
    async api(route, method = "GET", data = null) {
      requests.push({ route, method, data });
      if (route === "/api/status") return status;
      if (route === "/api/ota/status") return { repo, latestVersion: "2.0.40" };
      assert.equal(route, "/api/ota/install");
      assert.equal(method, "POST");
      return { ok: true };
    },
  };
  vm.runInNewContext(source.slice(setup, setupEnd) + source.slice(begin, end), ctx);
  return { ctx, dialogs, requests, errors, click: id => handlers[id](),
    installs: () => requests.filter(r => r.route === "/api/ota/install") };
}

(async () => {
  for (const id of [install, reinstall, wizard]) {
    const choices = id === wizard ? [] : [true];
    const f = fixture({ choices: [...choices, false], repo: "  OlEgu621/openstation  " });
    await f.click(id);
    assert.equal(f.dialogs.length, choices.length + 1);
    assert.match(f.dialogs.at(-1), /YandexStationProMax/);
    assert.match(f.dialogs.at(-1), /Olegu621\/OPENSTATION/);
    assert.match(f.dialogs.at(-1), /Могут перестать работать/);
    assert.deepEqual(f.installs(), []);
    assert.equal(f.ctx.otaPendingRestart, false);
    assert.deepEqual(f.errors, []);

    const allowed = fixture({ choices: [...choices, true], cold: id === wizard });
    await allowed.click(id);
    assert.equal(allowed.installs().length, 1);
    assert.equal(allowed.installs()[0].data.force, id === reinstall);
    assert.equal(allowed.ctx.otaPendingRestart, true);
    assert.deepEqual(allowed.errors, []);

    // A changed channel must override stale UI state in either direction.
    for (const preset of [
      { repo: fork, cached: upstream }, { repo: upstream + "-fork" }, { platform: "midi" }
    ]) {
      const normal = fixture({ ...preset, choices: [...choices] });
      await normal.click(id);
      assert.equal(normal.dialogs.length, choices.length);
      assert.equal(normal.installs().length, 1);
      assert.deepEqual(normal.errors, []);
    }
  }

  const cancel = fixture({ choices: [false] });
  await cancel.click(install);
  assert.equal(cancel.dialogs.length, 1);
  assert.equal(cancel.installs().length, 0);
  const retry = fixture({ choices: [true] });
  const api = retry.ctx.api;
  retry.ctx.api = async () => { throw Error("offline"); };
  await retry.click(wizard);
  assert.equal(retry.installs().length, 0);
  assert.equal(retry.ctx.otaPendingRestart, false);
  assert.equal(retry.errors.length, 1);
  retry.ctx.api = api;
  await Promise.all([retry.click(wizard), retry.click(reinstall)]);
  assert.equal(retry.installs().length, 1);
  assert(!retry.requests.some(r => r.route === "/api/ota/check" || r.route === "/api/config"));
  console.log("PASS Max OTA source confirmation, all three buttons, cancellation, retry and changed channels");
})().catch(err => { console.error(err); process.exitCode = 1; });
