/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// Runs the real index.html and app.js in jsdom against a fake gateway.
// npm install --no-save --prefix /tmp/t jsdom@26.1.0
// NODE_PATH=/tmp/t/node_modules node --test test/web_ui/first_time_setup.test.js

const assert = require("node:assert");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const { JSDOM } = require("jsdom");

const ASSETS = path.join(__dirname, "../../components/web_ui/assets");
const CSS = fs.readFileSync(path.join(ASSETS, "style.css"), "utf8");
const HTML = fs.readFileSync(path.join(ASSETS, "index.html"), "utf8")
  .replace(/<script src[^>]*><\/script>/, "");
const SCRIPT = fs.readFileSync(path.join(ASSETS, "app.js"), "utf8");
const ORIGIN = "https://zigbee-gateway-abcdef.local";
const CODE = "00112233445566778899aabbccddeeff";
const PASSWORD = 'пароль "1\\2"';
const SPEED = 50;

function open(t, options = {}) {
  const gateway = Object.assign(
    { admin: null, window: "open", pressed: false, loggedIn: false, connected: false, wifi: null, calls: [], drop: () => false,
      networks: [{ ssid: "Дім", rssi: -50 }, { ssid: "Дім", rssi: -80 }, { ssid: "Cafe <b>", rssi: -60, is_open: true }] },
    options.gateway
  );
  const dom = new JSDOM(HTML, {
    url: (options.origin || ORIGIN) + "/" + (options.hash || ""),
    runScripts: "outside-only",
    pretendToBeVisual: true,
  });
  const { window } = dom;
  let closed = false;
  t.after(() => {
    closed = true;
    window.close();
  });
  const realSetTimeout = window.setTimeout.bind(window);
  window.setTimeout = (callback, ms) => realSetTimeout(callback, (ms || 0) / SPEED);
  window.setInterval = () => 0;
  if (options.now) {
    window.Date.now = options.now;
  }
  window.console.log = () => {};
  window.scrollTo = () => {};
  window.TextEncoder = TextEncoder;
  Object.defineProperty(window.navigator, "language", { value: options.language || "en-US" });

  function answer(url, method, body) {
    if (url === "/api/v1/auth/session") {
      if (gateway.loggedIn) return [200, { csrf_token: "T" }];
      return [401, { error: "unauthenticated" }, gateway.admin ? {} : { "X-Setup": gateway.window }];
    }
    if (url === "/api/v1/auth/login") {
      if (gateway.admin === null) return [503, { error: "capability_unavailable" }];
      if (body.password !== gateway.admin) return [401, { error: "unauthenticated" }];
      gateway.loggedIn = true;
      return [200, {}];
    }
    if (url === "/api/v1/provisioning/enroll") {
      if (gateway.window !== "open") return [409, { error: "provisioning_not_active" }];
      if (body.proof_of_possession !== CODE) return [401, { error: "unauthenticated" }];
      if (!gateway.pressed) return [403, { error: "physical_presence_required" }];
      gateway.admin = body.admin_password;
      gateway.window = "expired";
      return [200, {}];
    }
    if (!gateway.loggedIn) return [401, { error: "unauthenticated" }];
    if (url === "/api/network") return [200, { connected: gateway.connected }];
    if (url === "/api/network/credentials/status") return [202, { request_id: 3 }];
    if (url.includes("request_id=3&")) return [200, { ready: true, ok: true, saved: false }];
    if (url === "/api/network/scan") return [202, { request_id: 1 }];
    if (url === "/api/network/connect") {
      gateway.wifi = body;
      return [202, { request_id: 2 }];
    }
    if (url.includes("request_id=1&")) return [200, { ready: true, ok: true, networks: gateway.networks }];
    if (url.includes("request_id=2&")) return [200, { ready: true, ok: gateway.wifi.password !== "wrong-password" }];
    return [200, { devices: [] }];
  }

  window.fetch = async (url, init = {}) => {
    if (closed) return new Promise(() => {});
    const method = init.method || "GET";
    gateway.calls.push(method + " " + url);
    const result = gateway.drop(url, "before") ? null : answer(url, method, init.body && JSON.parse(init.body));
    if (!result || gateway.drop(url, "after")) throw new TypeError("Load failed"); // Safari's text
    const [status, payload, headers = {}] = result;
    const all = Object.assign({}, status === 401 ? { "X-Gateway-Origin": ORIGIN } : {}, headers);
    return { ok: status < 400, status, headers: { get: (name) => all[name] || null }, text: async () => (closed ? new Promise(() => {}) : JSON.stringify(payload)) };
  };
  window.eval(SCRIPT);

  const $ = (id) => {
    const element = window.document.getElementById(id);
    assert(element, "missing #" + id);
    return element;
  };
  const page = {
    $, gateway, window,
    hidden: (id) => $(id).hidden,
    message: () => $("login-message").textContent,
    title: () => $("gate-title").textContent,
    submit: (id) => $(id).dispatchEvent(new window.Event("submit", { cancelable: true, bubbles: true })),
    until: async (condition, what) => {
      for (let i = 0; i < 300; i += 1) {
        if (condition()) return;
        await new Promise((resolve) => setTimeout(resolve, 10));
      }
      assert.fail("timed out: " + what + " | " + $("gate-title").textContent + " | " + $("login-message").textContent);
    },
    shown: async (id) => page.until(() => !page.hidden(id) && !page.hidden("login-gate"), "#" + id),
    fill: (password = PASSWORD, repeat = password) => {
      $("setup-password").value = password;
      $("setup-repeat").value = repeat;
    },
    choose: (index) => {
      const radio = $("setup-networks").querySelectorAll("input")[index];
      radio.checked = true;
      radio.dispatchEvent(new window.Event("change", { bubbles: true }));
    },
  };
  return page;
}

const enrollCalls = (page) => page.gateway.calls.filter((call) => call.endsWith("/enroll")).length;

test("from the label's QR code to the home network", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE });
  await page.shown("setup-form");
  assert.strictEqual(page.window.location.hash, "", "the code must leave the address bar");
  assert(page.hidden("setup-code-row") && !page.hidden("setup-code-ok"));
  assert(page.hidden("app-root") && page.hidden("login-form"));

  page.fill();
  page.submit("setup-form");
  await page.shown("setup-press");
  await page.until(() => enrollCalls(page) > 2, "it keeps asking");
  page.gateway.pressed = true;
  await page.shown("setup-wifi");
  assert.strictEqual(page.gateway.admin, PASSWORD);
  assert.strictEqual(page.$("setup-password").value, "");

  await page.until(() => page.$("setup-networks").children.length > 0, "networks");
  const names = [...page.$("setup-networks").querySelectorAll("span")].map((span) => span.textContent);
  assert.deepStrictEqual(names, ["Дім", "Cafe <b>", "Another network"]);
  page.choose(1);
  assert(page.hidden("setup-wifi-password-row"), "an open network needs no password");
  page.choose(0);
  page.submit("setup-wifi");
  assert.match(page.message(), /at least 8/);
  page.$("setup-wifi-password").value = "wrong-password";
  page.submit("setup-wifi");
  await page.until(() => /Could not connect/.test(page.message()), "refused password");
  page.$("setup-wifi-password").value = "home-password";
  page.submit("setup-wifi");
  await page.shown("setup-done");
  assert.deepStrictEqual(page.gateway.wifi, { ssid: "Дім", password: "home-password", save_credentials: true });
  assert.match(page.message(), /connected to “Дім”/);
  assert.strictEqual(page.$("setup-open").textContent, ORIGIN);
  assert(page.hidden("setup-done-back"));
});

test("a typed code, and mistakes caught before the button", async (t) => {
  const page = open(t);
  await page.shown("setup-form");
  assert(!page.hidden("setup-code-row"));
  const refused = (pattern) => {
    page.submit("setup-form");
    assert.match(page.message(), pattern);
  };
  page.fill();
  refused(/complete device code/);
  page.$("setup-code").value = CODE.toUpperCase().replace(/(.{4})/g, "$1 ");
  page.fill("short");
  refused(/at least 8/);
  page.fill("long enough", "different");
  refused(/do not match/);
  page.fill("x".repeat(128));
  refused(/too long/);
  page.fill('"'.repeat(120)); // fits, but not once it is escaped
  refused(/too long/);
  assert.strictEqual(enrollCalls(page), 0);

  page.fill();
  page.$("setup-code").value = "ff".repeat(16);
  page.submit("setup-form");
  await page.until(() => /not for this gateway/.test(page.message()), "wrong code");
  assert(!page.hidden("setup-form"));

  page.$("setup-code").value = CODE.toUpperCase().replace(/(.{4})/g, "$1 ");
  page.submit("setup-form");
  await page.shown("setup-press");
  page.$("setup-cancel").click();
  await page.shown("setup-form");
  await page.until(() => !page.$("setup-form").querySelector("button").disabled, "ready again");
  const calls = enrollCalls(page);
  await new Promise((resolve) => setTimeout(resolve, 150));
  assert.strictEqual(enrollCalls(page), calls, "Back stops asking");
});

test("the button is never pressed", async (t) => {
  let clock = 0;
  const page = open(t, { hash: "#setup=" + CODE, now: () => clock });
  await page.shown("setup-form");
  page.fill();
  page.submit("setup-form");
  await page.shown("setup-press");
  clock = 121000;
  await page.shown("setup-form");
  assert.match(page.message(), /was not pressed/);
});

test("the answer to a successful setup gets lost", async (t) => {
  let dropped = false;
  const page = open(t, {
    hash: "#setup=" + CODE,
    gateway: { pressed: true, connected: true, drop: (url, when) => when === "after" && url.endsWith("/enroll") && !dropped && (dropped = true) },
  });
  await page.shown("setup-form");
  page.fill();
  page.submit("setup-form");
  await page.until(() => !page.hidden("app-root"), "signed in");
  assert(page.hidden("login-gate"), "already on the home network: no Wi-Fi step");
});

test("the connection drops while the gateway joins the network", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE, gateway: { pressed: true } });
  await page.shown("setup-form");
  page.fill();
  page.submit("setup-form");
  await page.shown("setup-wifi");
  await page.until(() => page.$("setup-networks").children.length > 0, "networks");
  let clock = Date.now();
  page.window.Date.now = () => (clock += 5000);
  page.gateway.drop = (url) => url.includes("request_id=2&");
  page.choose(2);
  page.$("setup-ssid").value = "Hidden";
  page.$("setup-wifi-password").value = "home-password";
  page.submit("setup-wifi");
  await page.shown("setup-done");
  assert.match(page.message(), /connection to the gateway was lost/);
  assert(!page.hidden("setup-done-back"));
});

test("setup time is over, then the gateway restarts", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE, gateway: { window: "expired" } });
  await page.shown("setup-expired");
  page.gateway.window = "open";
  page.$("setup-recheck").click();
  await page.shown("setup-form");
  assert(!page.hidden("setup-code-ok"), "the code is still known");
  page.gateway.window = "expired";
  page.fill();
  page.submit("setup-form");
  await page.shown("setup-expired");
});

test("with an administrator the page asks to sign in, in either language", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE, language: "uk-UA", origin: "https://192.0.2.7", gateway: { admin: PASSWORD } });
  await page.shown("login-form");
  assert(page.hidden("setup-form"));
  assert.strictEqual(page.window.location.hash, "");
  assert.strictEqual(page.title(), "Вхід");
  assert.strictEqual(page.window.document.documentElement.lang, "uk");
  assert(!page.hidden("address-warning"));
  assert.strictEqual(page.$("address-link").getAttribute("href"), ORIGIN);
  page.$("login-password").value = "wrong";
  page.submit("login-form");
  await page.until(() => page.message() === "Неправильний пароль.", "refused");
  page.window.document.querySelector('[data-lang="en"]').click();
  assert.strictEqual(page.message(), "Wrong password.");
  assert.strictEqual(page.window.localStorage.getItem("zgw-language"), "en");
  page.$("login-password").value = PASSWORD;
  page.submit("login-form");
  await page.until(() => !page.hidden("app-root"), "signed in");
});

test("opened by IP address, setup points to the .local name with the code", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE, origin: "https://192.0.2.7" });
  await page.shown("setup-form");
  assert(!page.hidden("address-warning"));
  assert.strictEqual(page.$("address-link").getAttribute("href"), ORIGIN + "/#setup=" + CODE);
});

test("by IP address the password is created, and Wi-Fi is left to the .local page", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE, origin: "https://192.0.2.7", gateway: { pressed: true } });
  await page.shown("setup-form");
  page.fill();
  page.submit("setup-form");
  await page.shown("login-form");
  await page.until(() => /open the gateway at the address below/.test(page.message()), "advice");
  assert(!page.hidden("address-warning"));
  assert.strictEqual(page.$("address-link").getAttribute("href"), ORIGIN, "the code is gone");
  assert(!page.gateway.calls.some((call) => call.includes("/scan")));
});

test("signing in to a gateway without a network offers Wi-Fi, and one lost answer is not a failure", async (t) => {
  const lost = new Set();
  const page = open(t, {
    gateway: {
      admin: PASSWORD,
      drop: (url) => url.includes("/result") && !lost.has(url.split("&")[0]) && Boolean(lost.add(url.split("&")[0])),
    },
  });
  await page.shown("login-form");
  page.$("login-password").value = PASSWORD;
  page.submit("login-form");
  await page.shown("setup-wifi");
  await page.until(() => page.$("setup-networks").children.length === 3, "networks");
  page.choose(0);
  page.$("setup-wifi-password").value = "wrong-password";
  page.submit("setup-wifi");
  await page.until(() => /Could not connect/.test(page.message()), "a wrong password is named");
  assert.strictEqual(lost.size, 2);
  page.$("setup-wifi-skip").click();
  assert(!page.hidden("app-root"));
  await page.until(() => page.gateway.calls.includes("GET /api/ota"), "the app has loaded");
});

test("setup time runs out and the connection drops: no claim that the password exists", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE });
  await page.shown("setup-form");
  page.gateway.window = "expired";
  page.gateway.drop = (url) => url.endsWith("/login");
  page.fill();
  page.submit("setup-form");
  await page.until(() => /does not respond/.test(page.message()), "message");
  assert(!page.hidden("setup-form") && !page.hidden("setup-code-ok"));
});

test("Back after the button was pressed says which password counts", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE });
  await page.shown("setup-form");
  page.fill();
  page.submit("setup-form");
  await page.shown("setup-press");
  let release;
  const fetch = page.window.fetch;
  page.window.fetch = async (url, init) => {
    if (url.endsWith("/enroll")) await new Promise((resolve) => (release = resolve));
    return fetch(url, init);
  };
  await page.until(() => release, "a request on its way");
  page.gateway.pressed = true;
  page.$("setup-cancel").click();
  release();
  await page.shown("login-form");
  assert.match(page.message(), /already pressed/);
});

test("the QR code opened in a tab that already shows the page", async (t) => {
  const page = open(t);
  await page.shown("setup-form");
  page.window.location.hash = "#setup=" + CODE;
  await page.until(() => !page.hidden("setup-code-ok"), "code taken");
  assert.strictEqual(page.window.location.hash, "");
});

test("signing in by hand while the page still retries by itself", async (t) => {
  let down = true;
  let lost = 0;
  const page = open(t, {
    gateway: { admin: PASSWORD, drop: (url) => down || (url === "/api/network" && (lost += 1) < 3) },
  });
  await page.until(() => /Could not reach/.test(page.message()), "retrying");
  down = false;
  page.$("login-password").value = PASSWORD;
  page.submit("login-form");
  await page.shown("setup-wifi");
  await new Promise((resolve) => setTimeout(resolve, 200)); // the old retry would come now
  assert(!page.hidden("setup-wifi") && page.hidden("app-root"));
  assert.strictEqual(page.gateway.calls.filter((call) => call.endsWith("/scan")).length, 1);
});

test("a failed sign-in does not stop the page from noticing the gateway again", async (t) => {
  let down = true;
  const page = open(t, { gateway: { drop: () => down } });
  await page.until(() => /Could not reach/.test(page.message()), "retrying");
  page.$("login-password").value = PASSWORD;
  page.submit("login-form");
  await page.until(() => /Sign-in failed/.test(page.message()), "refused");
  down = false;
  await page.shown("setup-form");
});

test("a late answer does not bring the Wi-Fi step back after Skip", async (t) => {
  const page = open(t, { gateway: { admin: PASSWORD } });
  await page.shown("login-form");
  const fetch = page.window.fetch;
  let release;
  page.window.fetch = async (url, init) => {
    if (url === "/api/network" && !release) await new Promise((resolve) => (release = resolve));
    return fetch(url, init);
  };
  page.$("login-password").value = PASSWORD;
  page.submit("login-form");
  await page.until(() => release, "the first check hangs");
  page.submit("login-form");
  await page.shown("setup-wifi");
  page.$("setup-wifi-skip").click();
  release();
  await new Promise((resolve) => setTimeout(resolve, 100));
  assert(!page.hidden("app-root") && page.hidden("login-gate"));
});

test("an administrator with another password already exists", async (t) => {
  const page = open(t, { hash: "#setup=" + CODE });
  await page.shown("setup-form");
  Object.assign(page.gateway, { admin: "someone else's", window: "expired" });
  page.fill();
  page.submit("setup-form");
  await page.shown("login-form");
  assert.match(page.message(), /different password/);
});

// jsdom does not resolve the cascade, so this checks the rule itself.
test("no style can show a hidden element", () => {
  assert.match(CSS, /^\[hidden\] \{ display: none !important; \}$/m);
});

test("every text exists in both languages", () => {
  const texts = new Function("return {" + /const TEXTS = \{([\s\S]*?)\n  \};/.exec(SCRIPT)[1] + "}")();
  for (const [key, entry] of Object.entries(texts)) {
    assert(entry.length === 2 && entry[0] && entry[1] && entry[0] !== entry[1], key);
    const values = (line) => (line.match(/\{\w+\}/g) || []).join();
    assert.strictEqual(values(entry[0]), values(entry[1]), key);
  }
  for (const [, key] of (HTML + SCRIPT).matchAll(/(?:data-t="|dataset\.t = "|show(?:Message|Login)\("|showGate\("\w+", ")(\w+)"/g)) {
    assert(texts[key], "no text for " + key);
  }
});
