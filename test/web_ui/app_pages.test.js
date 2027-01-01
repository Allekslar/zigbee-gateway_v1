/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// The pages after signing in: the real index.html and app.js in jsdom against
// a fake gateway. See first_time_setup.test.js for how to run.

const assert = require("node:assert");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const { JSDOM } = require("jsdom");

const ASSETS = path.join(__dirname, "../../components/web_ui/assets");
const HTML = fs.readFileSync(path.join(ASSETS, "index.html"), "utf8").replace(/<script src[^>]*><\/script>/, "");
const SCRIPT = fs.readFileSync(path.join(ASSETS, "app.js"), "utf8");
const ORIGIN = "https://zigbee-gateway-abcdef.local";

let nextDevice = 1;
function device(shortAddr, fields) {
  return Object.assign(
    {
      device_id: "00124b00" + String(nextDevice++).padStart(8, "0"), name: "", short_addr: shortAddr, online: true, power_on: false, reporting_state: "reporting_active", stale: false,
      temperature_c: null, occupancy: "unknown", contact: { state: "unknown", tamper: false, battery_low: false },
      battery: { percent: null, voltage_mv: null }, lqi: null, rssi: null, force_remove_armed: false,
      manufacturer: "", model: "",
    },
    fields
  );
}
const LAMP = 0x4a1f;
const SENSOR = 0xc602;
const home = () => [
  device(LAMP),
  device(0x2b70, { temperature_c: 21.44, battery: { percent: 86, voltage_mv: 3000 } }),
  device(0x13d8, { contact: { state: "closed" }, battery: { percent: 12, voltage_mv: null } }),
  device(SENSOR, { online: false, temperature_c: 20 }),
];

async function open(t, options = {}) {
  const gateway = Object.assign(
    { devices: home(), join: 0, calls: [], bodies: {}, down: false, loggedIn: true, status: {}, results: {},
      network: { connected: true, revision: 3, mqtt: { enabled: false, connected: false } },
      ota: { stage: "idle", current_version: "1.2.0", target_version: "", last_error: "ok" },
      config: { revision: 5, last_command_status: 1, command_timeout_ms: 5000, max_command_retries: 2, autoconnect_failures: 0, zigbee_channel: 13, zigbee_channel_chosen: 0 } },
    options.gateway
  );
  const dom = new JSDOM(HTML, { url: (options.origin || ORIGIN) + "/" + (options.hash || ""), runScripts: "outside-only", pretendToBeVisual: true });
  const { window } = dom;
  const timers = [];
  let active = 0;
  let closed = false;
  t.after(() => {
    closed = true;
    window.close();
  });
  const realSetTimeout = window.setTimeout.bind(window);
  // Messages hide after seconds: leave those on, shorten the rest.
  window.setTimeout = (callback, ms) => (ms === 4000 || ms === 8000 ? 0 : realSetTimeout(callback, (ms || 0) / 50));
  window.setInterval = (callback, ms) => timers.push({ callback, ms });
  window.clearInterval = (id) => { timers[id - 1] = null; };
  window.scrollTo = () => {};
  window.console.log = () => {};
  window.TextEncoder = TextEncoder;
  window.HTMLDialogElement.prototype.showModal = function () { this.open = true; };
  window.HTMLDialogElement.prototype.close = function () {
    if (this.open) {
      this.open = false;
      this.dispatchEvent(new window.Event("close"));
    }
  };
  Object.defineProperty(window.navigator, "language", { value: options.language || "en-US" });

  const accepted = { "/api/network/scan": 1, "/api/network/connect": 2, "/api/network/credentials/status": 3, "/api/devices/join": 4, "/api/devices/remove": 5, "/api/ota": 6 };
  const results = {
    1: { networks: [{ ssid: "Дім", rssi: -50 }, { ssid: "Cafe <b>", rssi: -60, is_open: true }] },
    3: { saved: true, has_password: true, ssid: "Дім" },
    4: { duration_seconds: 60 },
    6: { reboot_required: true },
  };
  function answer(url, method) {
    if (!gateway.loggedIn) return [401, { error: "unauthenticated" }];
    if (gateway.status[url] && method === "POST") return gateway.status[url];
    if (url === "/api/v1/auth/session") return [200, { csrf_token: "T" }];
    if (url === "/api/devices") {
      return [200, { revision: 9, devices: gateway.devices, join_window_open: gateway.join > 0, join_window_seconds_left: gateway.join }];
    }
    if (url === "/api/network") return [200, gateway.network];
    if (url === "/api/config" && method === "GET") return [200, gateway.config];
    if (url === "/api/ota" && method === "GET") return [200, gateway.ota];
    if (accepted[url]) return [202, { request_id: accepted[url] }];
    const id = /request_id=(\d+)&/.exec(url);
    if (id) return [200, Object.assign({ ready: true, ok: true }, results[id[1]], gateway.results[id[1]])];
    return [200, { accepted: true, correlation_id: 7 }];
  }
  window.fetch = async (url, init = {}) => {
    if (closed) return new Promise(() => {});
    const method = init.method || "GET";
    gateway.calls.push(method + " " + url);
    if (init.body) gateway.bodies[url] = JSON.parse(init.body);
    active += 1;
    gateway.most = Math.max(gateway.most || 0, active);
    await new Promise((resolve) => setTimeout(resolve, 1));
    active -= 1;
    if (gateway.down) throw new TypeError("Load failed");
    const [status, payload] = answer(url, method);
    return {
      ok: status < 400, status, text: async () => (closed ? new Promise(() => {}) : (url === "/api/devices" && gateway.raw) || (gateway.rawUrl && url.startsWith(gateway.rawUrl) && "{broken") || JSON.stringify(payload)),
      headers: { get: (name) => (status >= 400 && name === "X-Gateway-Origin" ? ORIGIN : null) },
    };
  };
  window.eval(SCRIPT);

  const document = window.document;
  const $ = (id) => {
    const element = document.getElementById(id);
    assert(element, "missing #" + id);
    return element;
  };
  const page = {
    $, gateway, window, document,
    tiles: () => Array.from(document.querySelectorAll(".tile")),
    tile: (address) => page.tiles().find((tile) => tile.textContent.includes(address)),
    toggle: (address) => page.tile(address).querySelector(".switch"),
    summary: () => $("summary-title").textContent + " | " + $("summary-text").textContent,
    toast: () => ($("toast").hidden ? "" : $("toast").textContent),
    submit: (id) => $(id).dispatchEvent(new window.Event("submit", { cancelable: true, bubbles: true })),
    poll: () => timers.filter(Boolean).forEach((timer) => timer.callback()),
    joinTimers: () => timers.filter((timer) => timer && timer.ms === 1000).length,
    go: (hash) => {
      window.location.hash = hash;
      window.dispatchEvent(new window.Event("hashchange"));
    },
    settle: () => new Promise((resolve) => setTimeout(resolve, 30)),
    until: async (condition, what) => {
      for (let i = 0; i < 300; i += 1) {
        if (condition()) return;
        await new Promise((resolve) => setTimeout(resolve, 10));
      }
      assert.fail("timed out: " + what);
    },
  };
  await page.until(() => !$("app-root").hidden && gateway.calls.filter((call) => call === "GET /api/ota").length > 0, "app");
  await page.settle();
  return page;
}

test("tiles show each device, and the status line names the one in trouble", async (t) => {
  const page = await open(t);
  assert.strictEqual(page.tiles().length, 4);
  assert.strictEqual(page.summary(), "One device is not responding | Temperature, 0xC602. The other 3 are connected.");
  assert.match(page.tile("0x2B70").textContent, /21\.4 °C.*Battery 86%/);
  assert(page.tile("0x13D8").querySelector(".tile-foot.warn"), "a low battery needs attention");
  assert(page.toggle("0x2B70").hidden, "a sensor has no switch");
  assert.strictEqual(page.toggle("0x4A1F").getAttribute("aria-label"), "Switch, 0x4A1F");

  page.document.querySelector('.lang [data-lang="uk"]').click();
  assert.strictEqual(page.summary(), "Один пристрій не відповідає | Температура, 0xC602. Решта 3 на зв’язку.");
  assert.match(page.tile("0x2B70").textContent, /21,4 °C.*Батарея 86%/);
  assert.strictEqual(page.document.documentElement.lang, "uk");
  assert.strictEqual(page.window.localStorage.getItem("zgw-language"), "uk");
});

test("devices without an address yet stay apart and cannot be commanded", async (t) => {
  const page = await open(t, { gateway: { devices: [device(0xffff, { online: false }), device(0xffff, { online: false, temperature_c: 5 })] } });
  assert.strictEqual(page.tiles().length, 2);
  assert(page.tiles().every((tile) => tile.querySelector(".switch").hidden));
  assert.match(page.summary(), /^Devices not responding: 2 \| Switch; Temperature\.$/);
  page.tiles()[1].querySelector(".tile-open").click();
  assert.strictEqual(page.$("device-title").textContent, "Temperature");
  assert(page.$("device-control").hidden && page.$("device-remove").hidden);
});

test("a switch turns on at once and is confirmed by the gateway", async (t) => {
  const page = await open(t);
  const tile = page.tile("0x4A1F");
  page.toggle("0x4A1F").click();
  assert(tile.classList.contains("on") && !page.toggle("0x4A1F").disabled);
  assert.match(tile.textContent, /Turning on/);
  await page.settle();
  assert.deepStrictEqual(page.gateway.bodies["/api/devices/power"], { short_addr: LAMP, power_on: true });
  page.gateway.devices[0].power_on = true;
  await page.until(() => !/Turning on/.test(tile.textContent), "confirmed without waiting for the next poll");
  assert.strictEqual(page.toggle("0x4A1F").getAttribute("aria-checked"), "true");
  assert.strictEqual(page.tile("0x4A1F"), tile, "the tile is updated, not rebuilt");
});

test("a command that fails or is never confirmed is reported and undone", async (t) => {
  const page = await open(t);
  page.gateway.status["/api/devices/power"] = [503, { error: "command_rejected" }];
  page.toggle("0x4A1F").click();
  await page.until(() => /0x4A1F: the command failed/.test(page.toast()), "failure");
  assert.strictEqual(page.toggle("0x4A1F").getAttribute("aria-checked"), "false");

  page.gateway.status = {};
  page.toggle("0x4A1F").click();
  await page.settle();
  const now = page.window.Date.now;
  page.window.Date.now = () => now() + 9000;
  page.poll();
  await page.settle();
  assert.match(page.tile("0x4A1F").textContent, /Turning on/, "5 s with 2 retries: the gateway is still trying");
  page.window.Date.now = () => now() + 19000;
  page.poll();
  await page.until(() => /did not confirm/.test(page.toast()), "no confirmation");
  assert.doesNotMatch(page.tile("0x4A1F").textContent, /Turning on/);
});

test("a switch can be tapped again before the first command is confirmed", async (t) => {
  const page = await open(t);
  const sent = () => page.gateway.calls.filter((call) => call === "POST /api/devices/power").length;
  page.toggle("0x4A1F").click();
  page.toggle("0x4A1F").click(); // the first request has no answer yet
  assert.match(page.tile("0x4A1F").textContent, /Turning off/);
  assert.strictEqual(sent(), 1, "one after another, so they cannot swap");
  await page.until(() => sent() === 2, "the second command");
  assert.deepStrictEqual(page.gateway.bodies["/api/devices/power"], { short_addr: LAMP, power_on: false });
  await page.until(() => !/Turning/.test(page.tile("0x4A1F").textContent), "confirmed");
  assert.strictEqual(page.toggle("0x4A1F").getAttribute("aria-checked"), "false");
  assert.strictEqual(sent(), 2);
});

test("a command that did not reach the gateway is sent again", async (t) => {
  const page = await open(t);
  const sent = () => page.gateway.calls.filter((call) => call === "POST /api/devices/power").length;
  page.toggle("0x4A1F").click();
  await page.until(() => sent() === 1, "the first command");
  await page.settle();
  page.gateway.down = true;
  page.toggle("0x4A1F").click();
  assert.strictEqual(sent(), 2);
  await new Promise((resolve) => setTimeout(resolve, 5));
  page.gateway.down = false;
  page.poll(); // still "off": not a confirmation of a command that got lost
  await page.until(() => sent() === 3, "the same command again");
  assert.deepStrictEqual(page.gateway.bodies["/api/devices/power"], { short_addr: LAMP, power_on: false });
  await page.until(() => !/Turning/.test(page.tile("0x4A1F").textContent), "confirmed");
  assert.strictEqual(page.toggle("0x4A1F").getAttribute("aria-checked"), "false");
});

test("a lost answer to a command is not taken for a refusal", async (t) => {
  const page = await open(t);
  page.gateway.down = true;
  page.toggle("0x4A1F").click();
  await page.settle();
  assert.match(page.tile("0x4A1F").textContent, /Turning on/);
  assert.doesNotMatch(page.toast(), /failed/);
  page.gateway.down = false;
  page.gateway.devices[0].power_on = true; // the device did obey
  page.poll();
  await page.until(() => !/Turning/.test(page.tile("0x4A1F").textContent), "confirmed by the list");
  assert.strictEqual(page.toggle("0x4A1F").getAttribute("aria-checked"), "true");
});

test("adding a device: countdown, the new device, the end of the search", async (t) => {
  const page = await open(t);
  page.$("join-open").click();
  assert(page.$("join-dialog").open);
  page.gateway.join = 60;
  page.submit("join-form");
  assert.strictEqual(page.document.activeElement, page.$("join-title"), "the focus stays in the dialog");
  await page.until(() => page.$("join-left").textContent === "60 s left", "countdown");
  assert.deepStrictEqual(page.gateway.bodies["/api/devices/join"], { duration_seconds: 60 });
  assert.strictEqual(page.joinTimers(), 1);
  page.gateway.join = 41;
  page.gateway.devices.push(device(0x7777));
  page.poll();
  await page.until(() => !page.$("join-found").hidden, "found");
  assert.strictEqual(page.$("join-found").textContent, "Switch, 0x7777");
  assert.strictEqual(page.$("join-open-text").textContent, "41 s");
  page.gateway.join = 0;
  page.poll();
  await page.until(() => /search is over. New devices found: 1/.test(page.$("join-note").textContent), "end");
  assert.strictEqual(page.joinTimers(), 0);
  assert.strictEqual(page.$("join-open-text").textContent, "Add");
});

test("a search refused by the radio says what to do", async (t) => {
  const page = await open(t, { gateway: { results: { 4: { ok: false, error: "failed" } } } });
  page.$("join-open").click();
  page.submit("join-form");
  await page.until(() => /connect it to Wi-Fi first/.test(page.$("join-note").textContent), "advice");
  assert(!page.$("join-form").hidden && !page.$("join-submit").disabled);
});

test("removing asks first, and forces it for a device that cannot answer", async (t) => {
  const page = await open(t);
  page.tile("0xC602").querySelector(".tile-open").click();
  assert(page.$("remove-form").hidden);
  page.$("device-remove").click();
  assert(!page.$("remove-form").hidden && page.$("remove-force").checked);
  assert(!page.gateway.calls.includes("POST /api/devices/remove"));
  page.gateway.devices.pop();
  page.submit("remove-form");
  await page.until(() => /removing the device/.test(page.toast()), "sent");
  assert.deepStrictEqual(page.gateway.bodies["/api/devices/remove"], { short_addr: SENSOR, force_remove: true, force_remove_timeout_ms: 5000 });
  assert(!page.$("device-dialog").open);
  await page.until(() => !page.tile("0xC602"), "tile gone");
  assert.strictEqual(page.summary(), "All devices are connected | ");
});

test("a name replaces the kind and the address, and an empty one brings them back", async (t) => {
  const page = await open(t);
  const lamp = page.gateway.devices[0];
  const names = () => page.gateway.calls.filter((call) => call === "POST /api/devices/name").length;
  page.tile("0x4A1F").querySelector(".tile-open").click();
  assert(page.$("name-form").hidden);
  page.$("device-rename").click();
  assert(page.$("device-view").hidden && !page.$("name-form").hidden && page.$("device-name").value === "");
  page.$("name-cancel").click();
  assert(!page.$("device-view").hidden && names() === 0);

  // A poll must not overwrite the text being typed.
  const name = 'Лампа "<b>біля</b>" дзеркала';
  page.$("device-rename").click();
  page.$("device-name").value = "  " + name + " ";
  page.poll();
  await page.settle();
  assert(!page.$("name-form").hidden && page.$("device-name").value.includes(name));

  page.gateway.status["/api/devices/name"] = [400, { error: "name_too_long" }];
  page.submit("name-form");
  await page.until(() => /Could not save: the name is too long/.test(page.$("name-note").textContent), "refused");
  assert(!page.$("name-form").hidden && page.tile("0x4A1F"));

  page.gateway.status = {};
  page.submit("name-form");
  await page.until(() => page.toast() === "Saved.", "saved");
  assert.deepStrictEqual(page.gateway.bodies["/api/devices/name"], { device_id: lamp.device_id, name });
  lamp.name = name;
  lamp.short_addr = 0x1234; // it joined again: the same device, a new address
  page.poll();
  await page.settle();
  assert(page.$("device-dialog").open && !page.$("device-view").hidden);
  assert.strictEqual(page.$("device-title").textContent, name);
  assert.match(page.$("device-facts").textContent, /0x1234/);
  assert.strictEqual(page.tiles()[0].querySelector(".tile-name").textContent, name);
  assert.strictEqual(page.tiles()[0].querySelector(".switch").getAttribute("aria-label"), name);
  assert(!page.document.querySelector(".tile-name b"));

  page.$("device-rename").click();
  assert.strictEqual(page.$("device-name").value, name);
  page.$("device-name").value = " ";
  lamp.name = "";
  page.submit("name-form");
  await page.until(() => page.tile("Switch, 0x1234"), "back to the kind and address");
});

test("a named device is named in the status line", async (t) => {
  const devices = home();
  devices[3].name = "Балкон";
  const page = await open(t, { gateway: { devices } });
  assert.strictEqual(page.summary(), "One device is not responding | Балкон. The other 3 are connected.");
});

test("a gateway that stops answering is named, and the last data stay", async (t) => {
  const page = await open(t);
  page.gateway.down = true;
  page.poll();
  await page.settle();
  assert.match(page.summary(), /^One device/, "one lost answer is not a failure");
  page.poll();
  await page.until(() => /^The gateway does not respond/.test(page.summary()), "lost");
  assert.strictEqual(page.tiles().length, 4);
  page.gateway.down = false;
  page.poll();
  await page.until(() => /^One device/.test(page.summary()), "back");
});

test("network page: state, another network, a wrong password", async (t) => {
  const page = await open(t, { hash: "#network", gateway: { results: { 2: { ok: false, error: "connect_failed" } } } });
  assert(!page.$("page-network").hidden && page.$("page-devices").hidden);
  assert.strictEqual(page.$("network-connected").textContent, "Connected");
  assert.strictEqual(page.$("network-saved").textContent, "Дім");
  assert.strictEqual(page.$("mqtt-state").textContent, "Turned off");
  page.$("wifi-scan").click();
  await page.until(() => !page.$("wifi-details").hidden, "networks");
  assert.strictEqual(page.$("wifi-networks").querySelector("b"), null, "names are not markup");
  page.$("wifi-networks").querySelector("input").checked = true;
  page.$("wifi-password").value = "short";
  page.submit("wifi-form");
  assert.match(page.$("wifi-note").textContent, /at least 8/);
  page.$("wifi-password").value = "long enough";
  page.submit("wifi-form");
  await page.until(() => /Could not connect/.test(page.$("wifi-note").textContent), "refused");
  assert.deepStrictEqual(page.gateway.bodies["/api/network/connect"], { ssid: "Дім", password: "long enough", save_credentials: true });
});

test("settings: a save, a refused value, and no overwriting while typing", async (t) => {
  const page = await open(t);
  page.go("#settings");
  await page.settle();
  const timeout = page.$("config-timeout");
  assert.strictEqual(timeout.value, "5000");
  timeout.value = "0";
  timeout.dispatchEvent(new page.window.Event("input", { bubbles: true }));
  page.go("#devices");
  page.go("#settings");
  await page.settle();
  assert.strictEqual(timeout.value, "0");
  page.submit("config-form");
  assert.match(page.$("config-note").textContent, /above zero/);
  timeout.value = "7000";
  page.submit("config-form");
  await page.until(() => page.$("config-note").textContent === "Saved.", "saved");
  assert.deepStrictEqual(page.gateway.bodies["/api/config"], { command_timeout_ms: 7000, max_command_retries: 2 });
});

test("settings: no channel can be sent before the settings are known", async (t) => {
  const page = await open(t, { hash: "#settings", gateway: { rawUrl: "/api/config" } });
  await page.settle();
  assert.strictEqual(page.$("channel-submit").disabled, true);
  page.submit("channel-form");
  await page.settle();
  assert.strictEqual(page.gateway.bodies["/api/config"], undefined);
  page.gateway.rawUrl = "";
  for (let i = 0; i < 3; i += 1) {
    page.poll();
    await page.settle();
  }
  assert.strictEqual(page.$("channel-submit").disabled, false);
  assert.strictEqual(page.$("channel-select").value, "13");
});

test("settings: the Zigbee channel is changed and the move is shown", async (t) => {
  const page = await open(t, { hash: "#settings" });
  await page.settle();
  const select = page.$("channel-select");
  assert.strictEqual(select.value, "13");
  assert.strictEqual(select.options.length, 16);
  assert.match(page.$("channel-now").textContent, /on channel 13 now/);
  page.submit("channel-form");
  assert.match(page.$("channel-note").textContent, /already chosen/);
  assert.strictEqual(page.gateway.bodies["/api/config"], undefined);

  select.value = "25";
  select.dispatchEvent(new page.window.Event("change", { bubbles: true }));
  page.poll();
  await page.settle();
  assert.strictEqual(select.value, "25", "a poll does not undo the choice");
  page.submit("channel-form");
  await page.until(() => /from channel 13 to 25/.test(page.$("channel-now").textContent), "moving");
  assert.deepStrictEqual(page.gateway.bodies["/api/config"], { zigbee_channel: 25 });

  Object.assign(page.gateway.config, { zigbee_channel: 25, zigbee_channel_chosen: 25 });
  page.poll();
  await page.until(() => /on channel 25 now/.test(page.$("channel-now").textContent), "moved");
});

test("updates: a wrong file, then an update with a lost answer on the way", async (t) => {
  const page = await open(t, { hash: "#updates" });
  assert.strictEqual(page.$("ota-current").textContent, "1.2.0");
  const choose = (content) =>
    Object.defineProperty(page.$("ota-manifest"), "files", { configurable: true, value: [{ text: async () => content }] });
  page.submit("ota-form");
  assert.match(page.$("ota-note").textContent, /Choose the update file/);
  choose("not json");
  page.submit("ota-form");
  await page.until(() => /this is not an update file/.test(page.$("ota-note").textContent), "wrong file");

  choose(JSON.stringify({ url: "https://updates.example/a.bin", version: "1.3.0" }));
  page.gateway.results[6] = { ready: false };
  page.gateway.ota = { stage: "downloading", image_size_known: true, progress_percent: 40, current_version: "1.2.0", target_version: "1.3.0" };
  page.submit("ota-form");
  await page.until(() => /Downloading: 40%/.test(page.$("ota-stage").textContent), "progress");
  assert(page.$("ota-submit").disabled && !page.$("ota-progress").hidden);
  page.gateway.down = true;
  await page.settle();
  page.gateway.down = false;
  page.gateway.results[6] = {};
  page.gateway.ota = { stage: "reboot_pending", current_version: "1.2.0", target_version: "1.3.0" };
  await page.until(() => /restarts by itself/.test(page.$("ota-note").textContent), "done");
});

test("at another address the page points to the right one when a command is refused", async (t) => {
  const page = await open(t, { origin: "https://192.0.2.1", gateway: { status: { "/api/devices/power": [403, { error: "csrf_or_origin_invalid" }] } } });
  page.toggle("0x4A1F").click();
  await page.until(() => /only view data/.test(page.toast()), "refused");
  assert(!page.$("app-address-warning").hidden);
  assert.strictEqual(page.$("app-address-link").getAttribute("href"), ORIGIN);
});

test("the end of the session closes dialogs and asks to sign in", async (t) => {
  const page = await open(t);
  page.tile("0x4A1F").querySelector(".tile-open").click();
  page.gateway.loggedIn = false;
  page.poll();
  await page.until(() => !page.$("login-gate").hidden, "sign-in");
  assert(!page.$("device-dialog").open && page.$("app-root").hidden);
});

test("every known reading is shown", async (t) => {
  const facts = (page, address) => {
    page.tile(address).querySelector(".tile-open").click();
    return page.$("device-facts").textContent;
  };
  const page = await open(t, { gateway: { devices: [
    device(0x0001, { temperature_c: 21, contact: { state: "open" } }),
    device(0x0002, { temperature_c: 22, occupancy: "occupied" }),
    device(0x0003, { temperature_c: 40, power_on: true, model: "<b>\"plug\"</b>" }),
  ] } });
  assert.match(page.tile("0x0001").textContent, /Open21\.0 °C/);
  assert.match(facts(page, "0x0001"), /Open.*21\.0 °C/);
  assert.match(facts(page, "0x0002"), /Motion.*22\.0 °C/);
  assert.match(facts(page, "0x0003"), /SwitchOn.*40\.0 °C.*<b>/);
  assert.strictEqual(page.$("device-facts").querySelector("b"), null, "device text is not markup");
  assert.strictEqual(page.$("device-on").getAttribute("aria-pressed"), "true");
  const next = () => ["device-on", "device-off"].filter((id) => !page.$(id).classList.contains("quiet"));
  assert.deepStrictEqual(next(), ["device-off"], "the next step stands out");
  page.gateway.devices[2].power_on = false;
  page.poll();
  await page.until(() => page.toggle("0x0003").getAttribute("aria-checked") === "false", "off");
  assert.deepStrictEqual(next(), ["device-on"]);
  assert(!page.toggle("0x0003").hidden, "a plug that was turned off keeps its switch");
});

test("a silent device is named, and its removal is forced; a refusal is not a success", async (t) => {
  const page = await open(t, { gateway: { devices: [device(LAMP, { stale: true })], results: { 5: { ok: false, error: "remove_failed" } } } });
  assert.strictEqual(page.summary(), "One device has sent no data for a while | Switch, 0x4A1F.");
  page.tile("0x4A1F").querySelector(".tile-open").click();
  page.$("device-remove").click();
  assert(page.$("remove-force").checked);
  page.submit("remove-form");
  await page.until(() => /Could not remove it: the gateway reported an error/.test(page.toast()), "refused");
  assert(page.$("device-dialog").open);
});

test("one request at a time while the page loads", async (t) => {
  const page = await open(t);
  assert.strictEqual(page.gateway.most, 1);
});

test("an unreadable answer is not an empty list", async (t) => {
  const page = await open(t);
  page.gateway.raw = '{"devices":[{"model":"a"b"}]}';
  page.poll();
  await page.until(() => /could not be read/.test(page.summary()), "named");
  assert.strictEqual(page.tiles().length, 4);
});

test("a search that is already running is joined", async (t) => {
  const page = await open(t, { gateway: { status: { "/api/devices/join": [409, { error: "join_window_already_open", seconds_left: 20 }] } } });
  page.$("join-open").click();
  page.$("join-duration").value = "240";
  page.gateway.join = 20;
  page.submit("join-form");
  await page.until(() => page.$("join-left").textContent === "20 s left", "joined");
  assert.strictEqual(page.gateway.bodies["/api/devices/join"].duration_seconds, 240);
});

test("an update that outlives the session is judged by the installed version", async (t) => {
  for (const [version, stage, expected] of [["1.3.0", "idle", /^The update is installed/], ["1.2.0", "failed", /not installed/], ["1.2.0", "idle", /not known/]]) {
    const page = await open(t, { hash: "#updates" });
    Object.defineProperty(page.$("ota-manifest"), "files", { value: [{ text: async () => '{"url":"https://u.example/a","version":"1.3.0"}' }] });
    page.gateway.results[6] = { ready: false };
    page.gateway.ota = { stage: "downloading", current_version: "1.2.0", target_version: "1.3.0" };
    page.submit("ota-form");
    await page.until(() => /Downloading/.test(page.$("ota-stage").textContent), "progress");
    page.gateway.loggedIn = false;
    await page.until(() => !page.$("login-gate").hidden, "sign-in");
    await page.settle();
    assert.doesNotMatch(page.$("ota-note").textContent, /not installed/);
    page.gateway.loggedIn = true;
    page.gateway.ota = { stage, current_version: version, target_version: "1.3.0", last_error: "verify_failed" };
    page.$("login-password").value = "password";
    page.submit("login-form");
    await page.until(() => expected.test(page.$("ota-note").textContent), String(expected));
  }
});

async function startUpdate(page, manifest = { url: "https://u.example/a", version: "1.3.0" }) {
  Object.defineProperty(page.$("ota-manifest"), "files", { value: [{ text: async () => JSON.stringify(manifest) }] });
  page.gateway.results[6] = { ready: false };
  page.gateway.ota = { stage: "downloading", current_version: "1.2.0", target_version: "1.3.0" };
  page.submit("ota-form");
  await page.until(() => /Downloading/.test(page.$("ota-stage").textContent), "progress");
}

test("after the restart the page tells the new version from a rollback", async (t) => {
  for (const [version, expected] of [["1.3.0", /^The update is installed\.$/], ["1.2.0", /with the previous version/]]) {
    const page = await open(t, { hash: "#updates" });
    await startUpdate(page);
    page.gateway.ota.stage = "reboot_pending";
    page.gateway.results[6] = {};
    await page.until(() => /restarts by itself/.test(page.$("ota-note").textContent), "installed");
    await page.settle();
    page.gateway.loggedIn = false;
    page.poll();
    await page.until(() => !page.$("login-gate").hidden, "sign-in");
    page.gateway.loggedIn = true;
    page.gateway.ota = { stage: "idle", current_version: version, target_version: "" };
    page.$("login-password").value = "password";
    page.submit("login-form");
    await page.until(() => expected.test(page.$("ota-note").textContent), String(expected));
  }
});

test("a damaged answer is not a failed update, and a refusal is one", async (t) => {
  const page = await open(t, { hash: "#updates" });
  await startUpdate(page);
  page.gateway.rawUrl = "/api/ota/result";
  await page.until(() => !page.$("ota-submit").disabled || page.gateway.calls.filter((call) => call === "GET /api/ota").length > 3, "damaged");
  await page.settle();
  assert.match(page.$("ota-note").textContent, /Do not turn off/);
  page.gateway.ota = { stage: "failed", current_version: "1.3.0", target_version: "1.3.0", last_error: "download_failed" };
  page.poll();
  await page.until(() => /not installed: the download failed/.test(page.$("ota-note").textContent), "failed, though the version is the same");

  const other = await open(t, { hash: "#updates" });
  await startUpdate(other);
  other.gateway.results[6] = { ok: false, error: "invalid_signature" };
  await other.until(() => /not installed: the file's signature is wrong/.test(other.$("ota-note").textContent), "refused");
});

test("an update already running is followed, and scanning pauses the polling", async (t) => {
  const page = await open(t, { gateway: { ota: { stage: "downloading", image_size_known: true, progress_percent: 10, current_version: "1" } } });
  page.gateway.ota.progress_percent = 55;
  page.poll();
  await page.until(() => /55%/.test(page.$("ota-stage").textContent), "followed");
  page.gateway.results[1] = { ready: false };
  page.$("wifi-scan").click();
  const before = page.gateway.calls.filter((call) => call === "GET /api/devices").length;
  page.poll();
  await page.settle();
  assert.strictEqual(page.gateway.calls.filter((call) => call === "GET /api/devices").length, before);
});

test("the MQTT connection state is shown", async (t) => {
  const page = await open(t, { gateway: { network: { connected: true, mqtt: { enabled: true, connected: false, last_connect_error: "subscribe_failed" } } } });
  assert.match(page.$("mqtt-state").textContent, /^Not connected: the server refused/);
});

test("every text the page asks for exists, and none is left over", () => {
  const block = /const TEXTS = \{([\s\S]*?)\n  \};/.exec(SCRIPT)[1];
  const texts = new Function("return {" + block + "}")();
  const code = SCRIPT.replace(block, "");
  const used = new Set();
  for (const [, key] of HTML.matchAll(/data-t(?:-label)?="(\w+)"/g)) used.add(key);
  for (const key of used) assert(texts[key], "no text for " + key);
  for (const [, key] of code.matchAll(/"(\w+)"/g)) used.add(key);
  for (const key of Object.keys(texts)) {
    const built = /^err_|Kind$|Title$|^command\d$/.test(key);
    assert(built || used.has(key), "unused text " + key);
  }
});
