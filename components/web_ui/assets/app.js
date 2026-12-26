/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

(function () {
  const byId = (id) => document.getElementById(id);
  const log = (...args) => console.log("[web-ui]", ...args);
  const withDefault = (value, fallback) => (value === null || value === undefined ? fallback : value);
  let joinStatusPollTimer = null;
  let deviceListPollTimer = null;
  let forceRemoveIndicatorTimer = null;
  let joinSubmitInFlight = false;
  let devicesLoadInFlight = false;
  let devicesLoadInFlightSince = 0;
  let scanInFlight = false;
  let otaSubmitInFlight = false;
  let pendingRemoveRequest = null;
  let statusToastTimer = null;
  let lastDevicesPayload = { devices: [], join_window_open: false, join_window_seconds_left: 0 };
  const pendingPowerCommands = new Map();
  const optimisticPowerState = new Map();
  const pendingPowerFeedbackMs = 8000;
  const defaultHttpTimeoutMs = 8000;
  const pollHttpTimeoutMs = 4000;
  const otaPollTimeoutMs = 20 * 60 * 1000;

  const ui = {
    statusLine: byId("status-line"),
    debugLine: byId("debug-line"),
    toastMessage: byId("toast-message"),
    refreshAllBtn: byId("refresh-all-btn"),
    networkConnected: byId("network-connected"),
    networkRevision: byId("network-revision"),
    mqttEnabled: byId("mqtt-enabled"),
    mqttConnected: byId("mqtt-connected"),
    mqttLastError: byId("mqtt-last-error"),
    mqttBrokerEndpoint: byId("mqtt-broker-endpoint"),
    networkRefreshBtn: byId("network-refresh-btn"),
    networkScanBtn: byId("network-scan-btn"),
    wifiCredentialsStatus: byId("wifi-credentials-status"),
    wifiCredentialsSsid: byId("wifi-credentials-ssid"),
    wifiScanBody: byId("wifi-scan-body"),
    wifiConnectForm: byId("wifi-connect-form"),
    wifiSsid: byId("wifi-ssid"),
    wifiPassword: byId("wifi-password"),
    wifiSaveCredentials: byId("wifi-save-credentials"),
    deviceJoinForm: byId("device-join-form"),
    deviceJoinDuration: byId("device-join-duration"),
    deviceJoinBtn: byId("device-join-btn"),
    devicesBody: byId("devices-body"),
    configForm: byId("config-form"),
    configTimeout: byId("config-timeout"),
    configRetries: byId("config-retries"),
    configLastStatus: byId("config-last-status"),
    configRevision: byId("config-revision"),
    otaForm: byId("ota-form"),
    otaManifest: byId("ota-manifest"),
    otaSubmitBtn: byId("ota-submit-btn"),
    otaCurrentVersion: byId("ota-current-version"),
    otaTargetVersion: byId("ota-target-version"),
    otaStage: byId("ota-stage"),
    otaProgress: byId("ota-progress"),
    otaLastError: byId("ota-last-error"),
    otaRequestId: byId("ota-request-id"),
    removeConfirmBox: byId("remove-confirm-box"),
    removeConfirmText: byId("remove-confirm-text"),
    removeForceRow: byId("remove-force-row"),
    removeForceCheckbox: byId("remove-force-checkbox"),
    removeConfirmBtn: byId("remove-confirm-btn"),
    removeCancelBtn: byId("remove-cancel-btn"),
  };

  function setDebug(message) {
    const stamp = new Date().toLocaleTimeString();
    const line = "[" + stamp + "] " + String(message);
    log("debug:", line);
    if (ui.debugLine) {
      ui.debugLine.textContent = line;
    }
  }

  function bind(element, eventName, handler) {
    if (!element) {
      log("Missing UI element for event:", eventName);
      return;
    }
    element.addEventListener(eventName, handler);
  }

  function setStatus(message, level) {
    log("status:", message, level || "info");
    ui.statusLine.textContent = message;
    ui.statusLine.className = "status-line";
    if (level) {
      ui.statusLine.classList.add("status-" + level);
    }

    if (!ui.toastMessage) {
      return;
    }

    ui.toastMessage.textContent = message;
    ui.toastMessage.className = "toast-message";
    if (level) {
      ui.toastMessage.classList.add("status-" + level);
    }
    ui.toastMessage.hidden = false;
    if (statusToastTimer !== null) {
      window.clearTimeout(statusToastTimer);
    }
    statusToastTimer = window.setTimeout(function () {
      if (ui.toastMessage) {
        ui.toastMessage.hidden = true;
      }
      statusToastTimer = null;
    }, 3500);
  }

  window.addEventListener("error", function (event) {
    log("window error:", event.message, "at", event.filename + ":" + event.lineno);
    setStatus("JS error: " + String(event.message || "unknown"), "error");
    setDebug("window error " + String(event.filename || "?") + ":" + String(event.lineno || 0));
  });

  window.addEventListener("unhandledrejection", function (event) {
    log("unhandled rejection:", event.reason);
    const reason =
      event && event.reason && event.reason.message ? event.reason.message : String(withDefault(event && event.reason, "unknown"));
    setStatus("Promise error: " + reason, "error");
    setDebug("unhandled rejection " + reason);
  });

  // Session state for the v1 control plane. The legacy /api/* surface this
  // UI calls is authenticated in production exactly like the v1 routes, so
  // every mutation needs the CSRF token that GET /api/v1/auth/session
  // hands out alongside the session cookie.
  let csrfToken = "";
  let sessionActive = false;
  let gatewayOrigin = ""; // the one address the gateway accepts commands from

  // Sessions end while the page is open (timeout, device restart), and signing
  // in from another tab replaces the CSRF token.
  async function requestJson(url, options) {
    const sentToken = csrfToken; // another request may refresh it meanwhile
    try {
      return await sendJson(url, options);
    } catch (error) {
      if (url === "/api/v1/auth/login" || url === "/api/v1/auth/session") {
        throw error;
      }
      if (error && error.status === 401 && sessionActive) {
        showLogin("sessionEnded", false);
      }
      if (error && error.message === "csrf_or_origin_invalid") {
        const session = await sendJson("/api/v1/auth/session");
        const token = String(withDefault(session && session.csrf_token, ""));
        if (token === sentToken) {
          const refused = new Error("this address is read-only, open " + (gatewayOrigin || "the gateway by its .local name"));
          refused.code = "read_only";
          throw refused;
        }
        csrfToken = token;
        return await sendJson(url, options);
      }
      throw error;
    }
  }

  async function sendJson(url, options) {
    log("request:start", url, options && options.method ? options.method : "GET");
    setDebug("request:start " + String(options && options.method ? options.method : "GET") + " " + url);
    const requestOptions = Object.assign({ cache: "no-store", credentials: "same-origin" }, options || {});
    const requestMethod = String(requestOptions.method || "GET").toUpperCase();
    if (requestMethod !== "GET" && csrfToken) {
      requestOptions.headers = Object.assign({}, requestOptions.headers || {}, { "X-CSRF-Token": csrfToken });
    }
    const timeoutCandidate = Number(withDefault(requestOptions.timeoutMs, defaultHttpTimeoutMs));
    const timeoutMs = Number.isFinite(timeoutCandidate) && timeoutCandidate > 0 ? timeoutCandidate : defaultHttpTimeoutMs;
    delete requestOptions.timeoutMs;

    const controller = typeof AbortController !== "undefined" ? new AbortController() : null;
    if (controller !== null) {
      requestOptions.signal = controller.signal;
    }

    let response;
    let text = "";
    let raceTimeoutHandle = null;
    try {
      const fetchPromise = fetch(url, requestOptions);
      const timeoutPromise = new Promise(function (_resolve, reject) {
        raceTimeoutHandle = window.setTimeout(function () {
          if (controller !== null) {
            controller.abort();
          }
          const timeoutError = new Error("request_timeout");
          timeoutError.code = "timeout";
          reject(timeoutError);
        }, timeoutMs);
      });
      response = await Promise.race([fetchPromise, timeoutPromise]);
      text = await response.text();
      setDebug("request:response " + String(response.status) + " " + url);
    } catch (error) {
      if (error && error.name === "AbortError") {
        const timeoutError = new Error("request_timeout");
        timeoutError.code = "timeout";
        setDebug("request:timeout " + url);
        throw timeoutError;
      }
      setDebug("request:error " + url + " " + String(error && error.message ? error.message : error));
      throw error;
    } finally {
      if (raceTimeoutHandle !== null) {
        window.clearTimeout(raceTimeoutHandle);
      }
    }

    log("request:response", url, response.status, text);
    let payload = {};
    if (text) {
      try {
        payload = JSON.parse(text);
      } catch (_error) {
        payload = { error: "invalid_json" };
      }
    }

    if (!response.ok) {
      gatewayOrigin = response.headers.get("X-Gateway-Origin") || gatewayOrigin;
      const reason = payload && payload.error ? payload.error : "request_failed";
      const error = new Error(reason);
      error.status = response.status;
      error.retryAfter = Number(response.headers.get("Retry-After")) || 0;
      error.payload = payload;
      error.setup = response.headers.get("X-Setup") || "";
      throw error;
    }

    return payload;
  }

  function formatTemperature(value) {
    if (value === null || value === undefined) {
      return "n/a";
    }
    const parsed = Number(value);
    if (!Number.isFinite(parsed)) {
      return "n/a";
    }
    return parsed.toFixed(2) + " °C";
  }

  function formatBattery(battery) {
    if (!battery || (battery.percent === null || battery.percent === undefined) && (battery.voltage_mv === null || battery.voltage_mv === undefined)) {
      return "n/a";
    }
    const parts = [];
    if (battery.percent !== null && battery.percent !== undefined) {
      parts.push(String(battery.percent) + "%");
    }
    if (battery.voltage_mv !== null && battery.voltage_mv !== undefined) {
      parts.push(String(battery.voltage_mv) + " mV");
    }
    return parts.join(" / ");
  }

  function formatContact(contact) {
    if (!contact) {
      return "unknown";
    }
    let text = String(withDefault(contact.state, "unknown"));
    if (contact.tamper) {
      text += ", tamper";
    }
    if (contact.battery_low) {
      text += ", battery_low";
    }
    return text;
  }

  function reportingStateClass(reportingState) {
    switch (reportingState) {
      case "reporting_active":
        return "chip-ok";
      case "stale":
        return "chip-warn";
      case "unknown":
        return "chip-error";
      default:
        return "chip";
    }
  }

  function sleep(ms) {
    return new Promise(function (resolve) {
      window.setTimeout(resolve, ms);
    });
  }

  function extractRequestId(payload) {
    const requestId = Number(withDefault(payload && payload.request_id, payload && payload.correlation_id));
    if (!Number.isFinite(requestId) || requestId <= 0) {
      throw new Error("invalid_request_id");
    }
    return requestId;
  }

  function getPendingPowerCommand(shortAddr) {
    const pending = pendingPowerCommands.get(shortAddr);
    if (!pending) {
      return null;
    }
    if (Date.now() - pending.startedAt > pendingPowerFeedbackMs) {
      pendingPowerCommands.delete(shortAddr);
      optimisticPowerState.delete(shortAddr);
      return null;
    }
    return pending;
  }

  function reconcilePendingPowerCommands(devices) {
    const activeShortAddrs = new Set();
    devices.forEach(function (device) {
      const shortAddr = Number(device.short_addr || 0);
      if (!Number.isFinite(shortAddr) || shortAddr <= 0) {
        return;
      }
      activeShortAddrs.add(shortAddr);
      const pending = getPendingPowerCommand(shortAddr);
      if (!pending) {
        return;
      }
      if (Boolean(device.power_on) === pending.nextPower) {
        pendingPowerCommands.delete(shortAddr);
        optimisticPowerState.delete(shortAddr);
      }
    });

    Array.from(pendingPowerCommands.keys()).forEach(function (shortAddr) {
      if (!activeShortAddrs.has(shortAddr)) {
        pendingPowerCommands.delete(shortAddr);
        optimisticPowerState.delete(shortAddr);
      } else {
        getPendingPowerCommand(shortAddr);
      }
    });
  }

  function renderPowerButton(shortAddr, desiredPower, selectedPower, pending) {
    const isSelected = selectedPower === desiredPower;
    const isPending = Boolean(pending) && pending.nextPower === desiredPower;
    const label = desiredPower ? "Turn On" : "Turn Off";
    const classes = [
      "secondary",
      "device-power-btn",
      desiredPower ? "power-on" : "power-off",
      isSelected ? "is-current" : "is-idle",
      isPending ? "is-pending" : "",
    ]
      .filter(Boolean)
      .join(" ");
    const disabledAttr = pending ? " disabled" : "";

    return (
      '<button class="' +
      classes +
      '" data-device-toggle="' +
      shortAddr +
      '" data-next-power="' +
      String(desiredPower) +
      '"' +
      disabledAttr +
      ">" +
      label +
      "</button>"
    );
  }

  function rerenderDevicesFromCache() {
    reconcilePendingPowerCommands(Array.isArray(lastDevicesPayload.devices) ? lastDevicesPayload.devices : []);
    renderDevices(lastDevicesPayload);
  }

  // The gateway did not answer. Browsers word this differently, so the text of
  // the error says nothing.
  function isConnectionError(error) {
    return Boolean(error) && !error.status && error.code !== "read_only";
  }

  async function pollNetworkResult(requestId, timeoutMs, pollIntervalMs, onPending) {
    const startedAt = Date.now();
    const timeout = Number.isFinite(timeoutMs) && timeoutMs > 0 ? timeoutMs : 5000;
    const interval = Number.isFinite(pollIntervalMs) && pollIntervalMs > 0 ? pollIntervalMs : 150;

    while (Date.now() - startedAt <= timeout) {
      let result = null;
      try {
        result = await requestJson(
          "/api/network/result?request_id=" + String(requestId) + "&_ts=" + String(Date.now()),
          { method: "GET", timeoutMs: pollHttpTimeoutMs }
        );
      } catch (error) {
        if (isConnectionError(error)) {
          await sleep(interval);
          continue;
        }
        throw error;
      }
      if (Boolean(result.ready)) {
        return result;
      }
      if (typeof onPending === "function") {
        onPending(result);
      }
      await sleep(interval);
    }

    throw new Error("operation_timeout");
  }

  async function pollOtaResult(requestId, timeoutMs, pollIntervalMs, onPending) {
    const startedAt = Date.now();
    const timeout = Number.isFinite(timeoutMs) && timeoutMs > 0 ? timeoutMs : 20000;
    const interval = Number.isFinite(pollIntervalMs) && pollIntervalMs > 0 ? pollIntervalMs : 250;

    while (Date.now() - startedAt <= timeout) {
      const snapshot = await loadOta();
      if (Number(withDefault(snapshot && snapshot.active_request_id, 0)) === Number(requestId) && typeof onPending === "function") {
        onPending(snapshot);
      }

      let result = null;
      try {
        result = await requestJson(
          "/api/ota/result?request_id=" + String(requestId) + "&_ts=" + String(Date.now()),
          { method: "GET", timeoutMs: pollHttpTimeoutMs }
        );
      } catch (error) {
        if (isConnectionError(error)) {
          await sleep(interval);
          continue;
        }
        throw error;
      }

      if (Boolean(result.ready)) {
        return result;
      }
      await sleep(interval);
    }

    throw new Error("operation_timeout");
  }

  function renderDevices(data) {
    const devices = Array.isArray(data.devices) ? data.devices : [];
    if (devices.length === 0) {
      pendingPowerCommands.clear();
      optimisticPowerState.clear();
      ui.devicesBody.innerHTML = '<tr><td colspan="6">No devices</td></tr>';
      return;
    }

    const rows = devices
      .map((device) => {
        const shortAddr = Number(device.short_addr || 0);
        const powerOn = Boolean(device.power_on);
        const pendingPower = getPendingPowerCommand(shortAddr);
        const optimisticSelection = optimisticPowerState.get(shortAddr);
        const selectedPower = optimisticSelection === undefined ? powerOn : optimisticSelection;
        const forceRemoveArmed = Boolean(device.force_remove_armed);
        const forceRemoveMsLeft = Number(withDefault(device.force_remove_ms_left, 0));
        const forceRemoveSecondsLeft = Math.max(0, Math.ceil(forceRemoveMsLeft / 1000));
        const forceRemoveIndicator = forceRemoveArmed
          ? '<div class="pending-remove" data-force-remove-seconds="' +
            String(forceRemoveSecondsLeft) +
            '">force-remove armed (' +
            String(forceRemoveSecondsLeft) +
            "s left)</div>"
          : "";
        const removeDisabledAttr = forceRemoveArmed ? " disabled" : "";
        const offline = !Boolean(device.online);
        const stale = Boolean(device.stale);
        const healthChips =
          '<div class="chip-row">' +
          '<span class="chip ' + (offline ? "chip-error" : "chip-ok") + '">' + (offline ? "offline" : "online") + "</span>" +
          (stale ? '<span class="chip chip-warn">stale</span>' : "") +
          "</div>";
        const reportingState = String(withDefault(device.reporting_state, "unknown"));
        const reportingClass = reportingStateClass(reportingState);
        const reportingCell =
          '<div class="chip-row"><span class="chip ' +
          reportingClass +
          '">' +
          reportingState +
          '</span><span class="chip">last=' +
          String(withDefault(device.last_report_at, 0)) +
          " ms</span></div>";
        const telemetryCell =
          '<div class="telemetry-grid">' +
          '<div class="telemetry-value">T: ' + formatTemperature(device.temperature_c) + "</div>" +
          '<div class="telemetry-value">Occ: ' + String(withDefault(device.occupancy, "unknown")) + "</div>" +
          '<div class="telemetry-value">Contact: ' + formatContact(device.contact) + "</div>" +
          '<div class="telemetry-value">Battery: ' + formatBattery(device.battery) + "</div>" +
          '<div class="telemetry-value">LQI/RSSI: ' +
          String(withDefault(device.lqi, "n/a")) +
          " / " +
          String(withDefault(device.rssi, "n/a")) +
          "</div>" +
          "</div>";
        const powerButtons =
          '<div class="device-power-actions">' +
          renderPowerButton(shortAddr, true, selectedPower, pendingPower) +
          renderPowerButton(shortAddr, false, selectedPower, pendingPower) +
          "</div>";
        return (
          "<tr>" +
          "<td>" +
          shortAddr +
          "</td>" +
          "<td>" +
          healthChips +
          "</td>" +
          "<td>" +
          (powerOn ? "on" : "off") +
          "</td>" +
          "<td>" +
          reportingCell +
          "</td>" +
          "<td>" +
          telemetryCell +
          "</td>" +
          "<td>" +
          powerButtons +
          ' <button class="danger" data-device-remove="' +
          shortAddr +
          '"' +
          removeDisabledAttr +
          ">Remove</button>" +
          forceRemoveIndicator +
          "</td>" +
          "</tr>"
        );
      })
      .join("");

    ui.devicesBody.innerHTML = rows;
    ensureForceRemoveIndicatorTimer();
  }

  function stopJoinStatusPolling() {
    if (joinStatusPollTimer !== null) {
      window.clearInterval(joinStatusPollTimer);
      joinStatusPollTimer = null;
    }
  }

  function ensureDeviceListPolling() {
    if (deviceListPollTimer !== null) {
      return;
    }
    deviceListPollTimer = window.setInterval(function () {
      if (devicesLoadInFlight && Date.now() - devicesLoadInFlightSince > defaultHttpTimeoutMs + 2000) {
        log("device polling watchdog: reset stale in-flight flag");
        devicesLoadInFlight = false;
        devicesLoadInFlightSince = 0;
      }
      if (scanInFlight || !sessionActive) {
        return;
      }
      loadDevices().catch(function (error) {
        log("device polling loadDevices failed:", error && error.message ? error.message : error);
      });
    }, 3000);
  }

  function applyJoinWindowState(open, secondsLeft) {
    const joinOpen = Boolean(open);
    const safeSeconds = Math.max(0, Number(withDefault(secondsLeft, 0)));

    if (joinOpen) {
      ui.deviceJoinBtn.classList.add("joining");
      ui.deviceJoinBtn.disabled = true;
      ui.deviceJoinBtn.style.setProperty("--join-progress", "0%");
      ui.deviceJoinBtn.textContent = "Joining... " + String(safeSeconds) + "s";
      if (joinStatusPollTimer === null) {
        joinStatusPollTimer = window.setInterval(function () {
          loadDevices().catch(function (error) {
            log("join polling loadDevices failed:", error && error.message ? error.message : error);
          });
        }, 1000);
      }
      return;
    }

    stopJoinStatusPolling();
    ui.deviceJoinBtn.classList.remove("joining");
    ui.deviceJoinBtn.disabled = false;
    ui.deviceJoinBtn.style.removeProperty("--join-progress");
    ui.deviceJoinBtn.textContent = "Join Device";
  }

  async function loadDevices() {
    if (devicesLoadInFlight) {
      setDebug("loadDevices skipped in-flight");
      return;
    }
    devicesLoadInFlight = true;
    devicesLoadInFlightSince = Date.now();
    log("loadDevices");
    setDebug("loadDevices start");
    try {
      const data = await requestJson("/api/devices", { method: "GET", timeoutMs: pollHttpTimeoutMs });
      lastDevicesPayload = data;
      reconcilePendingPowerCommands(Array.isArray(data.devices) ? data.devices : []);
      renderDevices(data);
      applyJoinWindowState(data.join_window_open, data.join_window_seconds_left);
      setDebug("loadDevices ok");
    } finally {
      devicesLoadInFlight = false;
      devicesLoadInFlightSince = 0;
    }
  }

  async function loadNetwork() {
    log("loadNetwork");
    setDebug("loadNetwork start");
    const data = await requestJson("/api/network", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    const mqtt = data && data.mqtt ? data.mqtt : {};
    ui.networkConnected.textContent = data.connected ? "yes" : "no";
    ui.networkRevision.textContent = String(withDefault(data.revision, "-"));
    ui.mqttEnabled.textContent = mqtt.enabled ? "yes" : "no";
    ui.mqttConnected.textContent = mqtt.connected ? "yes" : "no";
    ui.mqttLastError.textContent = String(withDefault(mqtt.last_connect_error, "none"));
    ui.mqttBrokerEndpoint.textContent = String(withDefault(mqtt.broker_endpoint, "")) || "-";
    setDebug("loadNetwork ok");
  }

  async function loadCredentialsStatus() {
    log("loadCredentialsStatus");
    setDebug("loadCredentialsStatus start");
    const accepted = await requestJson("/api/network/credentials/status", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    const requestId = extractRequestId(accepted);
    const data = await pollNetworkResult(requestId, 2000, 100);
    const saved = Boolean(data.saved);
    const hasPassword = Boolean(data.has_password);
    ui.wifiCredentialsStatus.textContent = saved
      ? hasPassword
        ? "saved"
        : "saved (open/no password)"
      : "not saved";
    ui.wifiCredentialsSsid.textContent = saved ? String(data.ssid || "-") : "-";
    setDebug("loadCredentialsStatus ok");
  }

  function escapeHtml(value) {
    return String(value)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  function renderScanResult(data) {
    const networks = Array.isArray(data.networks) ? data.networks : [];
    if (networks.length === 0) {
      ui.wifiScanBody.innerHTML = '<tr><td colspan="3">No networks found</td></tr>';
      return;
    }

    ui.wifiScanBody.innerHTML = networks
      .map(function (net) {
        const ssid = String(net.ssid || "");
        // Anyone in radio range chooses this text.
        const safeSsid = escapeHtml(ssid);
        return (
          "<tr data-ssid=\"" +
          safeSsid +
          "\">" +
          "<td>" +
          safeSsid +
          "</td>" +
          "<td>" +
              String(withDefault(net.rssi, "-")) +
              "</td>" +
              "<td>" +
              (Boolean(withDefault(net.is_open, net.open)) ? "yes" : "no") +
              "</td>" +
              "</tr>"
            );
      })
      .join("");
  }

  async function loadConfig() {
    log("loadConfig");
    setDebug("loadConfig start");
    const data = await requestJson("/api/config", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    ui.configTimeout.value = String(withDefault(data.command_timeout_ms, ""));
    ui.configRetries.value = String(withDefault(data.max_command_retries, ""));
    ui.configLastStatus.textContent = String(withDefault(data.last_command_status, "-"));
    ui.configRevision.textContent = String(withDefault(data.revision, "-"));
    setDebug("loadConfig ok");
  }

  function renderOta(data) {
    const currentVersion = String(withDefault(data && data.current_version, "")) || "-";
    const targetVersion = String(withDefault(data && data.target_version, "")) || "-";
    const stage = String(withDefault(data && data.stage, "idle"));
    const lastError = String(withDefault(data && data.last_error, "ok"));
    const requestId = Number(withDefault(data && data.active_request_id, 0));
    const downloadedBytes = Number(withDefault(data && data.downloaded_bytes, 0));
    const imageSize = Number(withDefault(data && data.image_size, 0));
    const progressPercent = Number(withDefault(data && data.progress_percent, 0));
    const imageSizeKnown = Boolean(withDefault(data && data.image_size_known, false));
    const progressText = imageSizeKnown && imageSize > 0
      ? String(progressPercent) + "% (" + String(downloadedBytes) + "/" + String(imageSize) + " B)"
      : String(downloadedBytes) + " B";

    ui.otaCurrentVersion.textContent = currentVersion;
    ui.otaTargetVersion.textContent = targetVersion;
    ui.otaStage.textContent = stage;
    ui.otaProgress.textContent = progressText;
    ui.otaLastError.textContent = lastError;
    ui.otaRequestId.textContent = requestId > 0 ? String(requestId) : "-";
  }

  async function loadOta() {
    log("loadOta");
    setDebug("loadOta start");
    const data = await requestJson("/api/ota", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    renderOta(data);
    setDebug("loadOta ok");
    return data;
  }

  function otaStageIsActive(stage) {
    return stage === "queued" || stage === "downloading" || stage === "switch_pending" || stage === "reboot_pending";
  }

  async function refreshAll() {
    log("refreshAll");
    setDebug("refreshAll start");
    setStatus("Refreshing...", "warn");
    const tasks = [
      { name: "devices", run: loadDevices },
      { name: "network", run: loadNetwork },
      { name: "credentials", run: loadCredentialsStatus },
      { name: "config", run: loadConfig },
      { name: "ota", run: loadOta },
    ];
    // Sequential, NOT Promise.allSettled over the whole list.
    //
    // Firing these in parallel makes the browser open a separate connection
    // per request, and each one costs a full TLS handshake -- measured at
    // ~0.4s on this device, performed one at a time by the single HTTPS
    // server task. Five at once therefore spend seconds queueing before the
    // last even starts, and the 4s per-request timeout cancelled most of
    // them (visible in the browser as `network`, `status`, `config` and
    // `ota` all cancelled at exactly 4.00s).
    //
    // Run in sequence and the browser reuses one kept-alive connection for
    // all of them: one handshake instead of five. Measured end to end at
    // roughly one second for the whole set, against several seconds and
    // partial failure when parallel.
    const settled = [];
    for (const task of tasks) {
      try {
        settled.push({ status: "fulfilled", value: await task.run() });
      } catch (error) {
        settled.push({ status: "rejected", reason: error });
      }
    }
    const failed = settled
      .map(function (entry, index) {
        return { entry: entry, name: tasks[index].name };
      })
      .filter(function (item) {
        return item.entry.status === "rejected";
      });
    if (failed.length === 0) {
      setStatus("Data updated", "ok");
      setDebug("refreshAll ok");
      return;
    }

    const firstReason = failed[0] && failed[0].entry && failed[0].entry.reason ? failed[0].entry.reason : null;
    const firstMessage = firstReason && firstReason.message ? firstReason.message : "partial_refresh_failed";
    const failedNames = failed.map(function (item) {
      return item.name;
    }).join(",");
    setStatus("Partial refresh: " + firstMessage, "warn");
    setDebug("refreshAll failed " + failedNames + " " + firstMessage);
  }

  async function submitNetworkRefresh() {
    log("submitNetworkRefresh");
    setStatus("Submitting network refresh...", "warn");
    try {
      const result = await requestJson("/api/network/refresh", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: "{}",
      });
      setStatus("Network refresh accepted, correlation_id=" + result.correlation_id, "ok");
      await loadNetwork();
    } catch (error) {
      setStatus("Network refresh failed: " + error.message, "error");
    }
  }

  async function scanNetworks() {
    if (scanInFlight) {
      setStatus("Scan is already in progress...", "warn");
      return;
    }
    scanInFlight = true;
    if (ui.networkScanBtn) {
      ui.networkScanBtn.disabled = true;
    }
    log("scanNetworks:button-click");
    setStatus("Scanning Wi-Fi...", "warn");
    try {
      const accepted = await requestJson("/api/network/scan", { method: "GET" });
      const requestId = extractRequestId(accepted);
      let scanQueuedShown = false;
      let scanProgressShown = false;
      const data = await pollNetworkResult(requestId, 15000, 200, function (pending) {
        if (pending && pending.status === "scan_queued" && !scanQueuedShown) {
          scanQueuedShown = true;
          setStatus("Scanning Wi-Fi... (queued)", "warn");
          return;
        }
        if (pending && pending.status === "scan_in_progress" && !scanProgressShown) {
          scanProgressShown = true;
          setStatus("Scanning Wi-Fi... (scan in progress)", "warn");
        }
      });
      if (!Boolean(data.ok)) {
        throw new Error(String(withDefault(data.error, "scan_failed")));
      }
      renderScanResult(data);
      const count = Number(
        withDefault(data.count, withDefault(data.scan_count, Array.isArray(data.networks) ? data.networks.length : 0))
      );
      setStatus("Scan complete: " + String(Number.isFinite(count) ? count : 0) + " network(s)", "ok");
    } catch (error) {
      setStatus("Scan failed: " + error.message, "error");
    } finally {
      scanInFlight = false;
      if (ui.networkScanBtn) {
        ui.networkScanBtn.disabled = false;
      }
    }
  }

  async function submitWifiConnect(event) {
    event.preventDefault();
    log("submitWifiConnect");

    const ssid = ui.wifiSsid.value.trim();
    if (!ssid) {
      setStatus("SSID is required", "error");
      return;
    }

    const password = ui.wifiPassword.value;
    const saveCredentials = Boolean(ui.wifiSaveCredentials.checked);

    setStatus("Connecting to Wi-Fi...", "warn");
    try {
      const accepted = await requestJson("/api/network/connect", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          ssid: ssid,
          password: password,
          save_credentials: saveCredentials,
        }),
      });
      const requestId = extractRequestId(accepted);
      const result = await pollNetworkResult(requestId, 15000, 200);
      if (!Boolean(result.ok)) {
        throw new Error(String(withDefault(result.error, "connect_failed")));
      }
      setStatus("Wi-Fi connect request accepted", "ok");
      await loadNetwork();
      await loadCredentialsStatus();
    } catch (error) {
      setStatus("Wi-Fi connect failed: " + error.message, "error");
    }
  }

  async function submitDevicePower(shortAddr, nextPower) {
    log("submitDevicePower", shortAddr, nextPower);
    optimisticPowerState.set(shortAddr, Boolean(nextPower));
    pendingPowerCommands.set(shortAddr, {
      nextPower: Boolean(nextPower),
      startedAt: Date.now(),
    });
    rerenderDevicesFromCache();
    setStatus("Submitting device command...", "warn");
    try {
      const result = await requestJson("/api/devices/power", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          short_addr: shortAddr,
          power_on: nextPower,
        }),
      });
      setStatus("Device command accepted, correlation_id=" + result.correlation_id, "ok");
      await loadDevices();
      await loadConfig();
    } catch (error) {
      pendingPowerCommands.delete(shortAddr);
      optimisticPowerState.delete(shortAddr);
      rerenderDevicesFromCache();
      setStatus("Device command failed: " + error.message, "error");
    }
  }

  function removeDeviceRowFromUi(shortAddr) {
    const row = ui.devicesBody.querySelector('button[data-device-remove="' + String(shortAddr) + '"]');
    if (!row) {
      return;
    }
    const tableRow = row.closest("tr");
    if (tableRow) {
      tableRow.remove();
    }
    if (!ui.devicesBody.querySelector("tr")) {
      ui.devicesBody.innerHTML = '<tr><td colspan="6">No devices</td></tr>';
    }
  }

  function hideRemoveConfirm() {
    pendingRemoveRequest = null;
    ui.removeForceCheckbox.checked = false;
    ui.removeConfirmBox.hidden = true;
  }

  function requestDeviceRemove(shortAddr) {
    const hex = "0x" + shortAddr.toString(16);
    pendingRemoveRequest = { shortAddr: shortAddr };
    ui.removeConfirmText.textContent = "Confirm device removal " + hex;
    ui.removeConfirmBox.hidden = false;
    setStatus("Confirm removal in the Status section", "warn");
  }

  async function submitDeviceRemove(shortAddr, forceRemove) {
    log("submitDeviceRemove", shortAddr, forceRemove);
    const forceRemoveTimeoutMs = 5000;

    setStatus("Removing device...", "warn");
    try {
      const accepted = await requestJson("/api/devices/remove", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          short_addr: shortAddr,
          force_remove: forceRemove,
          force_remove_timeout_ms: forceRemoveTimeoutMs,
        }),
      });
      const requestId = extractRequestId(accepted);
      const result = await pollNetworkResult(requestId, 8000, 200);
      if (!Boolean(result.ok)) {
        throw new Error(String(withDefault(result.error, "remove_failed")));
      }
      if (result.force_remove) {
        setStatus(
          "Force remove armed, fallback timeout " +
            String(withDefault(result.force_remove_timeout_ms, forceRemoveTimeoutMs)) +
            " ms",
          "ok"
        );
        await loadDevices();
      } else {
        removeDeviceRowFromUi(shortAddr);
        setStatus("Device remove requested", "ok");
      }
      await loadConfig();
      window.setTimeout(refreshAll, 1500);
    } catch (error) {
      setStatus("Device remove failed: " + error.message, "error");
    }
  }

  async function submitDeviceJoin() {
    log("submitDeviceJoin");
    if (joinSubmitInFlight) {
      return;
    }

    const durationSeconds = Number(ui.deviceJoinDuration.value);
    if (!Number.isFinite(durationSeconds) || durationSeconds < 1 || durationSeconds > 255) {
      setStatus("Join duration must be in range 1..255 seconds", "error");
      return;
    }

    joinSubmitInFlight = true;
    ui.deviceJoinBtn.disabled = true;
    setStatus("Starting join window...", "warn");
    try {
      const accepted = await requestJson("/api/devices/join", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ duration_seconds: durationSeconds }),
      });
      const requestId = extractRequestId(accepted);
      const result = await pollNetworkResult(requestId, 5000, 150);
      if (!Boolean(result.ok)) {
        throw new Error(String(withDefault(result.error, "join_failed")));
      }
      const activeWindow = Number(withDefault(result.duration_seconds, durationSeconds));
      setStatus("Join window opened for " + String(activeWindow) + "s", "ok");
      await loadDevices();
    } catch (error) {
      if (error && error.message === "join_window_already_open") {
        const secondsLeft = Number(withDefault(error.payload && error.payload.seconds_left, 0));
        setStatus("Join window already open (" + String(Math.max(0, secondsLeft)) + "s left)", "warn");
        await loadDevices();
        return;
      }
      setStatus("Device join failed: " + error.message, "error");
    } finally {
      joinSubmitInFlight = false;
      if (!ui.deviceJoinBtn.classList.contains("joining")) {
        ui.deviceJoinBtn.disabled = false;
      }
    }
  }

  function tickForceRemoveIndicators() {
    const indicators = ui.devicesBody.querySelectorAll(".pending-remove[data-force-remove-seconds]");
    indicators.forEach(function (node) {
      const current = Number(node.getAttribute("data-force-remove-seconds"));
      if (!Number.isFinite(current) || current <= 0) {
        return;
      }
      const next = current - 1;
      node.setAttribute("data-force-remove-seconds", String(next));
      node.textContent = "force-remove armed (" + String(next) + "s left)";
    });
  }

  function ensureForceRemoveIndicatorTimer() {
    if (forceRemoveIndicatorTimer !== null) {
      return;
    }
    forceRemoveIndicatorTimer = window.setInterval(tickForceRemoveIndicators, 1000);
  }

  async function submitConfig(event) {
    event.preventDefault();
    log("submitConfig");

    const timeout = Number(ui.configTimeout.value);
    const retries = Number(ui.configRetries.value);
    const payload = {};
    if (Number.isFinite(timeout) && timeout > 0) {
      payload.command_timeout_ms = timeout;
    }
    if (Number.isFinite(retries) && retries >= 0 && retries <= 5) {
      payload.max_command_retries = retries;
    }

    setStatus("Saving config...", "warn");
    try {
      await requestJson("/api/config", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload),
      });
      setStatus("Config update accepted", "ok");
      await loadConfig();
    } catch (error) {
      setStatus("Config save failed: " + error.message, "error");
    }
  }

  async function submitOta(event) {
    event.preventDefault();
    if (otaSubmitInFlight) {
      return;
    }

    const file = ui.otaManifest.files && ui.otaManifest.files[0];
    if (!file) {
      setStatus("Choose the update manifest file", "error");
      return;
    }

    otaSubmitInFlight = true;
    if (ui.otaSubmitBtn) {
      ui.otaSubmitBtn.disabled = true;
    }

    setStatus("Starting OTA...", "warn");
    try {
      let manifest;
      try {
        manifest = JSON.parse(await file.text());
      } catch (_error) {
        manifest = null;
      }
      if (!manifest || typeof manifest.url !== "string") {
        throw new Error("this file is not an update manifest");
      }
      const accepted = await requestJson("/api/ota", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          url: manifest.url,
          target_version: manifest.version,
          sha256: manifest.sha256,
          project: manifest.project,
          board: manifest.board,
          chip_target: manifest.chip_target,
          min_schema: manifest.min_schema,
          allow_downgrade: manifest.allow_downgrade,
          signature_algo: manifest.signature_algo,
          signature_key_id: manifest.signature_key_id,
          signature: manifest.signature,
        }),
      });
      const requestId = extractRequestId(accepted);
      const result = await pollOtaResult(requestId, otaPollTimeoutMs, 500, function (snapshot) {
        const stage = String(withDefault(snapshot && snapshot.stage, "queued"));
        if (stage === "queued") {
          setStatus("OTA queued...", "warn");
          return;
        }

        const progress = Number(withDefault(snapshot && snapshot.progress_percent, 0));
        setStatus("OTA " + stage + " (" + String(progress) + "%)", "warn");
      });

      if (!Boolean(result.ok)) {
        throw new Error(String(withDefault(result.error, "ota_failed")));
      }

      await loadOta();
      setStatus(
        result.reboot_required
          ? "OTA image staged successfully. Reboot is scheduled automatically."
          : "OTA completed successfully.",
        "ok"
      );
    } catch (error) {
      let snapshot = null;
      try {
        snapshot = await loadOta();
      } catch (ignored) {
        snapshot = null;
      }
      if (error && error.message === "operation_timeout") {
        const activeRequestId = Number(withDefault(snapshot && snapshot.active_request_id, 0));
        const activeStage = String(withDefault(snapshot && snapshot.stage, "idle"));
        if (activeRequestId === Number(requestId) && otaStageIsActive(activeStage)) {
          setStatus("OTA still in progress. Use Refresh to monitor progress.", "warn");
          return;
        }
      }
      setStatus("OTA failed: " + error.message, "error");
    } finally {
      otaSubmitInFlight = false;
      if (ui.otaSubmitBtn) {
        ui.otaSubmitBtn.disabled = false;
      }
    }
  }

  bind(ui.refreshAllBtn, "click", refreshAll);
  bind(ui.networkRefreshBtn, "click", submitNetworkRefresh);
  bind(ui.networkScanBtn, "click", scanNetworks);
  bind(ui.wifiConnectForm, "submit", submitWifiConnect);
  bind(ui.deviceJoinForm, "submit", function (event) {
    event.preventDefault();
  });
  bind(ui.deviceJoinBtn, "click", submitDeviceJoin);
  bind(ui.configForm, "submit", submitConfig);
  bind(ui.otaForm, "submit", submitOta);
  bind(ui.removeConfirmBtn, "click", function () {
    if (!pendingRemoveRequest) {
      return;
    }
    const request = pendingRemoveRequest;
    const forceRemove = Boolean(ui.removeForceCheckbox.checked);
    hideRemoveConfirm();
    submitDeviceRemove(request.shortAddr, forceRemove);
  });
  bind(ui.removeCancelBtn, "click", function () {
    hideRemoveConfirm();
    setStatus("Removal canceled", "warn");
  });
  bind(ui.wifiScanBody, "click", function (event) {
    const row = event.target.closest("tr");
    if (!row) {
      return;
    }
    const ssid = row.getAttribute("data-ssid");
    if (!ssid) {
      return;
    }
    ui.wifiSsid.value = ssid;
  });
  bind(ui.devicesBody, "click", function (event) {
    const target = event.target;
    if (!(target instanceof HTMLButtonElement)) {
      return;
    }
    const removeText = target.getAttribute("data-device-remove");
    if (removeText) {
      const shortAddrRemove = Number(removeText);
      if (!Number.isFinite(shortAddrRemove)) {
        return;
      }
      requestDeviceRemove(shortAddrRemove);
      return;
    }
    const addrText = target.getAttribute("data-device-toggle");
    const nextPowerText = target.getAttribute("data-next-power");
    if (!addrText || !nextPowerText) {
      return;
    }
    const shortAddr = Number(addrText);
    const nextPower = nextPowerText === "true";
    if (!Number.isFinite(shortAddr)) {
      return;
    }
    log("device-toggle click", shortAddr, nextPower ? "ON" : "OFF");
    submitDevicePower(shortAddr, nextPower);
  });

  const loginForm = byId("login-form");
  const loginPassword = byId("login-password");
  const loginSubmit = byId("login-submit");
  const appRoot = byId("app-root");
  const logoutBtn = byId("logout-btn");
  const gate = {
    root: byId("login-gate"),
    title: byId("gate-title"),
    message: byId("login-message"),
    addressWarning: byId("address-warning"),
    addressLink: byId("address-link"),
    // One of these is shown at a time.
    views: {
      signIn: loginForm,
      setup: byId("setup-form"),
      press: byId("setup-press"),
      expired: byId("setup-expired"),
      wifi: byId("setup-wifi"),
      done: byId("setup-done"),
    },
  };
  const setup = {
    codeOk: byId("setup-code-ok"),
    codeRow: byId("setup-code-row"),
    code: byId("setup-code"),
    password: byId("setup-password"),
    repeat: byId("setup-repeat"),
    networks: byId("setup-networks"),
    rescan: byId("setup-rescan"),
    ssidRow: byId("setup-ssid-row"),
    ssid: byId("setup-ssid"),
    wifiPasswordRow: byId("setup-wifi-password-row"),
    wifiPassword: byId("setup-wifi-password"),
    wifiSubmit: byId("setup-wifi-submit"),
    wifiSkip: byId("setup-wifi-skip"),
    openLink: byId("setup-open"),
    doneBack: byId("setup-done-back"),
  };
  const setupPressMs = 120000;
  const setupPressPollMs = 1500;
  const wifiConnectTimeoutMs = 40000;
  let appStarted = false;

  // [Ukrainian, English]. {name} is replaced by a value.
  const TEXTS = {
    signInTitle: ["Вхід", "Sign in"],
    setupTitle: ["Створіть пароль адміністратора", "Create the administrator password"],
    pressTitle: ["Натисніть кнопку BOOT на платі", "Press the BOOT button on the board"],
    expiredTitle: ["Час налаштування минув", "Setup time is over"],
    wifiTitle: ["Підключіть шлюз до Wi-Fi", "Connect the gateway to Wi-Fi"],
    doneTitle: ["Залишився останній крок", "One last step"],

    addressWarning: [
      "За цією адресою можна лише переглядати дані. Щоб налаштовувати шлюз, керувати пристроями або вийти, відкрийте",
      "At this address you can only view data. To change settings, control devices or sign out, open",
    ],
    adminPassword: ["Пароль адміністратора", "Administrator password"],
    signIn: ["Увійти", "Sign in"],
    deviceCode: ["Код пристрою", "Device code"],
    deviceCodeHint: [
      "Відскануйте другий QR-код на наклейці або введіть код із неї. Пробіли не важливі.",
      "Scan the second QR code on the label or type the code printed on it. Spaces do not matter.",
    ],
    codeFromLabel: ["Код пристрою прочитано з наклейки", "Device code read from the label"],
    newPassword: ["Новий пароль", "New password"],
    newPasswordHint: ["Щонайменше 8 символів", "At least 8 characters"],
    repeatPassword: ["Повторіть пароль", "Repeat the password"],
    showPassword: ["Показати пароль", "Show the password"],
    createPassword: ["Створити пароль", "Create the password"],
    back: ["Назад", "Back"],
    checkAgain: ["Перевірити ще раз", "Check again"],
    network: ["Мережа", "Network"],
    searchAgain: ["Шукати ще раз", "Search again"],
    networkName: ["Назва мережі", "Network name"],
    wifiPassword: ["Пароль мережі", "Network password"],
    connect: ["Підключити", "Connect"],
    skip: ["Пропустити", "Skip"],
    otherNetwork: ["Інша мережа", "Another network"],
    openNetwork: ["без пароля", "no password"],
    chooseNetwork: ["Вибрати мережу ще раз", "Choose the network again"],
    doneStepWifi: ["Підключіть телефон або комп’ютер до домашньої мережі.", "Connect your phone or computer to your home network."],
    doneStepOpen: ["Відкрийте", "Open"],

    sessionEnded: ["Сеанс завершився. Увійдіть ще раз.", "Your session has ended. Sign in again."],
    unreachable: ["Шлюз не відповідає. Пробую ще раз…", "Could not reach the gateway. Retrying…"],
    enterPassword: ["Введіть пароль адміністратора.", "Enter the administrator password."],
    tooManyAttempts: ["Забагато спроб. Спробуйте через {seconds} с.", "Too many attempts. Try again in {seconds} s."],
    tryNow: ["Можна спробувати ще раз.", "You can try again now."],
    wrongPassword: ["Неправильний пароль.", "Wrong password."],
    tooManySessions: [
      "Відкрито забагато сеансів. Вийдіть на іншому пристрої або зачекайте 15 хвилин.",
      "Too many open sessions. Sign out elsewhere or wait 15 minutes.",
    ],
    signInFailed: ["Не вдалося увійти: {reason}", "Sign-in failed: {reason}"],
    signInNow: ["Пароль створено. Увійдіть із ним.", "The password is created. Sign in with it."],
    pressedBeforeBack: [
      "Кнопку вже було натиснуто, тож шлюз зберіг пароль, який ви ввели. Увійдіть із ним.",
      "The button was already pressed, so the gateway saved the password you had entered. Sign in with it.",
    ],
    otherPassword: [
      "Адміністратора вже створено, але з іншим паролем. Увійдіть із ним.",
      "There is already an administrator, with a different password. Sign in with that one.",
    ],
    continueAtAddress: [
      "Пароль створено. Щоб підключити Wi-Fi, відкрийте шлюз за адресою нижче й увійдіть.",
      "The password is created. To connect to Wi-Fi, open the gateway at the address below and sign in.",
    ],

    setupIntro: ["З ним ви входитимете у вебінтерфейс шлюзу.", "You will use it to sign in to the gateway."],
    codeInvalid: ["Введіть код пристрою з наклейки повністю.", "Enter the complete device code from the label."],
    codeWrong: ["Код не від цього шлюзу. Перевірте наклейку.", "This code is not for this gateway. Check the label."],
    passwordShort: ["Пароль закороткий: треба щонайменше 8 символів.", "The password is too short: use at least 8 characters."],
    passwordLong: ["Пароль задовгий.", "The password is too long."],
    passwordsDiffer: ["Паролі не збігаються.", "The passwords do not match."],
    pressIntro: [
      "Так шлюз переконається, що ви поруч. Кнопку RESET не натискайте. Сторінка продовжить сама.",
      "This shows the gateway that you are next to it. Do not press RESET. The page continues by itself.",
    ],
    pressTimeout: ["Кнопку не було натиснуто. Спробуйте ще раз.", "The button was not pressed. Try again."],
    setupLost: ["Шлюз не відповідає. Перевірте, чи ви в його мережі.", "The gateway does not respond. Check that you are on its network."],
    setupFailed: [
      "Шлюз не зміг створити пароль. Спробуйте ще раз. Якщо не допоможе, зверніться до того, хто готував плату: на ній може бракувати заводських даних.",
      "The gateway could not create the password. Try again. If that does not help, contact whoever prepared the board: its factory data may be missing.",
    ],
    expiredHelp: [
      "Вимкніть і знову ввімкніть живлення шлюзу. Після запуску на налаштування є 10 хвилин.",
      "Turn the gateway's power off and on. After it starts, you have 10 minutes to set it up.",
    ],

    searching: ["Шукаю мережі…", "Searching for networks…"],
    searchFailed: ["Не вдалося знайти мережі. Спробуйте ще раз або введіть назву.", "Could not find networks. Search again or type the name."],
    chooseHomeNetwork: ["Виберіть домашню мережу.", "Choose your home network."],
    connecting: ["Підключаю. Це може тривати до 40 секунд…", "Connecting. This can take up to 40 seconds…"],
    connectFailed: ["Не вдалося підключитися. Перевірте пароль мережі.", "Could not connect. Check the network password."],
    wifiPasswordShort: ["Пароль Wi-Fi має щонайменше 8 символів.", "A Wi-Fi password has at least 8 characters."],
    wifiPasswordLong: ["Назва мережі або пароль задовгі.", "The network name or password is too long."],
    connected: ["Шлюз підключено до мережі «{ssid}».", "The gateway is connected to “{ssid}”."],
    connectLost: [
      "Зв’язок зі шлюзом перервався. Якщо його мережа зникла, він уже підключився до «{ssid}».",
      "The connection to the gateway was lost. If its network is gone, it has joined “{ssid}”.",
    ],
  };

  function initialLanguage() {
    try {
      const saved = window.localStorage.getItem("zgw-language");
      if (saved === "uk" || saved === "en") {
        return saved;
      }
    } catch (_error) {
      // storage is blocked: use the browser's language
    }
    return /^uk\b/i.test(String(window.navigator.language || "")) ? "uk" : "en";
  }

  let language = initialLanguage();
  let gateState = { view: "signIn", message: "", values: {}, isError: false };

  function text(key, values) {
    const entry = TEXTS[key];
    if (!entry) {
      return "";
    }
    return entry[language === "uk" ? 0 : 1].replace(/\{(\w+)\}/g, function (_match, name) {
      return String(withDefault(values && values[name], ""));
    });
  }

  function renderGateTexts() {
    document.documentElement.lang = gate.root.hidden ? "en" : language; // the rest is English until #74
    document.querySelectorAll("[data-t]").forEach(function (element) {
      element.textContent = text(element.dataset.t);
    });
    document.querySelectorAll("[data-lang]").forEach(function (button) {
      button.setAttribute("aria-pressed", String(button.dataset.lang === language));
    });
    gate.title.textContent = text(gateState.view + "Title");
    gate.message.textContent = text(gateState.message, gateState.values);
    gate.message.classList.toggle("error", gateState.isError);
  }

  function showMessage(key, isError, values) {
    gateState.message = key;
    gateState.values = values || {};
    gateState.isError = Boolean(isError);
    renderGateTexts();
    if (gateState.isError) {
      gate.root.scrollTop = 0; // the message is above the form
    }
  }

  function showGate(view, key, isError, values) {
    const changed = gateState.view !== view || gate.root.hidden;
    gateState.view = view;
    Object.keys(gate.views).forEach(function (name) {
      gate.views[name].hidden = name !== view;
    });
    gate.root.hidden = false;
    appRoot.hidden = true;
    if (gateState.view === "setup") {
      const fromLabel = Boolean(setupCode);
      setup.codeOk.hidden = !fromLabel;
      setup.codeRow.hidden = fromLabel;
    }
    gate.addressWarning.hidden = view === "done" || !atOtherAddress();
    gate.addressLink.textContent = gatewayOrigin;
    gate.addressLink.setAttribute("href", gatewayOrigin + (setupCode ? "/#setup=" + setupCode : ""));
    showMessage(key, isError, values);
    if (view === "signIn") {
      loginPassword.focus();
    } else if (changed) {
      gate.root.scrollTop = 0;
      gate.title.focus(); // announces the new step
    }
  }

  // Commands are refused at any address but the gateway's own.
  function atOtherAddress() {
    return Boolean(gatewayOrigin) && window.location.origin !== gatewayOrigin;
  }

  function showLogin(key, isError, values) {
    sessionActive = false;
    csrfToken = "";
    showGate("signIn", key, isError, values);
  }

  // The label's QR code carries the device code after "#", which browsers do
  // not send. Take it and remove it from the address bar and this tab's
  // history. The browser's own list of visited pages may still keep it.
  function takeCodeFromAddress() {
    const match = /^#setup=([0-9a-fA-F]+)$/.exec(window.location.hash);
    if (!match) {
      return "";
    }
    window.history.replaceState(null, "", window.location.pathname + window.location.search);
    return match[1].toLowerCase();
  }

  let setupCode = takeCodeFromAddress();
  let bootstrapRun = 0; // a new value stops an older session check
  let setupAttempt = 0; // a new value stops the loop that waits for the button

  function startApp() {
    sessionActive = true;
    gate.root.hidden = true;
    appRoot.hidden = false;
    renderGateTexts();
    logoutBtn.hidden = !csrfToken; // development profile: no sessions
    if (appStarted) {
      refreshAll();
      return;
    }
    appStarted = true;
    log("session established");
    ensureDeviceListPolling();
    refreshAll();
  }

  async function needsNetwork() {
    for (let attempt = 0; ; attempt += 1) {
      try {
        return !(await requestJson("/api/network")).connected;
      } catch (error) {
        log("network state unknown", error && error.message);
        if (attempt >= 2 || !isConnectionError(error)) {
          return false;
        }
        await sleep(600);
      }
    }
  }

  // Single entry point: the UI shows nothing until the device confirms a
  // session.
  //
  // The outcomes must be told apart, because they look identical to a user
  // otherwise. A 401 is the normal not-signed-in path; its X-Setup header
  // means that there is no administrator yet. A 404 means the development
  // profile, where the v1 auth routes do not exist. Any other failure is the
  // connection itself -- this device drops a small fraction of TLS
  // handshakes under load, and treating that as "not signed in" silently
  // threw the user back to the password prompt right after a successful
  // sign-in, which reads as the password having been ignored. Those get
  // retried, and if they keep failing they say so.
  //
  // `after` is "signIn" or "setup" when the user has just signed in: a gateway
  // without a network then gets the Wi-Fi step first.
  async function bootstrapSession(after) {
    const run = (bootstrapRun += 1);
    for (let attempt = 0; attempt < 4; attempt += 1) {
      try {
        const session = await requestJson("/api/v1/auth/session");
        if (run !== bootstrapRun) {
          return false;
        }
        csrfToken = String(withDefault(session && session.csrf_token, ""));
        sessionActive = true;
        const offerNetwork = Boolean(after) && (await needsNetwork());
        if (run !== bootstrapRun) {
          return false;
        }
        if (offerNetwork) {
          if (!atOtherAddress()) {
            showGate("wifi", "searching", false);
            searchNetworks();
            return true;
          }
          if (after === "setup") {
            showLogin("continueAtAddress", false);
            return true;
          }
        }
        if (sessionActive) {
          startApp();
        }
        return true;
      } catch (error) {
        if (run !== bootstrapRun) {
          return false;
        }
        const status = error && error.status;
        if (status === 401) {
          if (error.setup === "open") {
            showGate("setup", "setupIntro", false);
          } else if (error.setup) {
            showGate("expired", "expiredHelp", false);
          } else {
            setupCode = "";
            showLogin("", false);
          }
          return false;
        }
        if (status === 404) {
          log("auth routes absent, continuing without a session");
          startApp();
          return true;
        }
        log("session check failed, attempt", attempt + 1, error && error.message);
        if (attempt < 3) {
          await sleep(600);
          if (run !== bootstrapRun) {
            return false;
          }
        }
      }
    }
    showLogin("unreachable", true);
    window.setTimeout(function () {
      if (run === bootstrapRun) {
        bootstrapSession(after);
      }
    }, 2000);
    return false;
  }

  // Same reasoning as bootstrapSession(): a dropped handshake must not be
  // reported as a rejected password.
  async function signIn(password) {
    for (let attempt = 0; ; attempt += 1) {
      try {
        await requestJson("/api/v1/auth/login", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ password: password }),
        });
        return;
      } catch (error) {
        if (attempt >= 2 || (error && (error.status === 401 || error.status === 429))) {
          throw error;
        }
        await sleep(600);
      }
    }
  }

  // --- First-time setup ---------------------------------------------------

  const byteLength = (value) => new TextEncoder().encode(value).length;

  function clearSetupSecrets() {
    setupCode = "";
    [setup.code, setup.password, setup.repeat].forEach(function (input) {
      input.value = "";
    });
    gate.addressLink.setAttribute("href", gatewayOrigin); // it carried the code
  }

  async function submitSetup(event) {
    event.preventDefault();
    const code = setupCode || setup.code.value.replace(/[\s:-]/g, "").toLowerCase();
    const password = setup.password.value;
    const body = JSON.stringify({ proof_of_possession: code, admin_password: password });
    if (!/^([0-9a-f]{2}){16,64}$/.test(code)) {
      setupCode = "";
      showGate("setup", "codeInvalid", true);
      return;
    }
    if (Array.from(password).length < 8) {
      showMessage("passwordShort", true);
      return;
    }
    if (byteLength(password) > 127 || byteLength(body) > 255) {
      showMessage("passwordLong", true); // the firmware's limits
      return;
    }
    if (password !== setup.repeat.value) {
      showMessage("passwordsDiffer", true);
      return;
    }

    // Send the request before asking for the button: the gateway checks the
    // code first, so a press is not spent on a wrong one.
    const attempt = (setupAttempt += 1);
    const deadline = Date.now() + setupPressMs;
    let reached = false;
    gate.views.setup.querySelector("button").disabled = true;
    try {
      while (attempt === setupAttempt) {
        try {
          await requestJson("/api/v1/provisioning/enroll", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: body,
            timeoutMs: 15000,
          });
          if (attempt !== setupAttempt) {
            clearSetupSecrets();
            showLogin("pressedBeforeBack", false);
            return;
          }
          await finishSetup(password, true);
          return;
        } catch (error) {
          if (attempt !== setupAttempt && error.status !== 409) {
            return;
          }
          reached = Boolean(error.status);
          if (error.status === 403) {
            if (gateState.view !== "press") {
              showGate("press", "pressIntro", false);
            }
          } else if (error.status === 401) {
            setupCode = "";
            showGate("setup", "codeWrong", true);
            return;
          } else if (error.status === 409) {
            // Setup is closed: either its time is over, or an earlier answer
            // got lost and the password is already saved. Signing in tells.
            await finishSetup(password, false);
            return;
          } else if (error.status) {
            showGate("setup", "setupFailed", true);
            return;
          }
        }
        if (Date.now() > deadline) {
          showGate("setup", reached ? "pressTimeout" : "setupLost", true);
          return;
        }
        await sleep(setupPressPollMs);
      }
    } finally {
      gate.views.setup.querySelector("button").disabled = false;
    }
  }

  // Never throws: submitSetup() would take that for a failed enrollment.
  // `saved` is false when it is not known whether the gateway has the password.
  async function finishSetup(password, saved) {
    try {
      await signIn(password);
    } catch (error) {
      if (error && error.status === 503 && error.message === "capability_unavailable") {
        showGate("expired", "expiredHelp", false); // still no administrator
      } else if (!saved && isConnectionError(error)) {
        showGate("setup", "setupLost", true);
      } else {
        clearSetupSecrets();
        showLogin(saved ? "signInNow" : error && error.status === 401 ? "otherPassword" : "", false);
      }
      return;
    }
    clearSetupSecrets();
    await bootstrapSession("setup");
  }

  function selectedNetwork() {
    const radio = setup.networks.querySelector("input:checked");
    if (!radio || radio.value === "other") {
      return { ssid: radio ? setup.ssid.value : "", open: false, other: Boolean(radio) };
    }
    return { ssid: radio.dataset.ssid, open: radio.dataset.open === "true", other: false };
  }

  function updateNetworkFields() {
    const selected = selectedNetwork();
    setup.ssidRow.hidden = !selected.other;
    setup.wifiPasswordRow.hidden = selected.open;
  }

  function renderNetworks(networks) {
    const strongest = new Map();
    networks.forEach(function (network) {
      const known = strongest.get(network.ssid);
      if (network.ssid && (!known || network.rssi > known.rssi)) {
        strongest.set(network.ssid, network);
      }
    });
    const list = Array.from(strongest.values()).sort((a, b) => b.rssi - a.rssi);
    setup.networks.textContent = "";
    list.concat([null]).forEach(function (network) {
      const label = document.createElement("label");
      const radio = document.createElement("input");
      const name = document.createElement("span");
      radio.type = "radio";
      radio.name = "setup-network";
      if (network) {
        radio.value = "listed";
        radio.dataset.ssid = network.ssid;
        radio.dataset.open = String(Boolean(network.is_open));
        name.textContent = network.ssid;
      } else {
        radio.value = "other";
        radio.checked = list.length === 0;
        name.dataset.t = "otherNetwork";
      }
      label.append(radio, name);
      if (network && network.is_open) {
        const note = document.createElement("small");
        note.dataset.t = "openNetwork";
        label.append(note);
      }
      setup.networks.append(label);
    });
    updateNetworkFields();
  }

  function setWifiBusy(busy) {
    [setup.rescan, setup.wifiSubmit].forEach(function (button) {
      button.disabled = busy;
    });
  }

  async function searchNetworks() {
    setWifiBusy(true);
    setup.networks.textContent = "";
    updateNetworkFields();
    showMessage("searching", false);
    try {
      const accepted = await requestJson("/api/network/scan");
      const result = await pollNetworkResult(extractRequestId(accepted), 25000, 500);
      if (!result.ok || !Array.isArray(result.networks)) {
        throw new Error("scan_failed");
      }
      renderNetworks(result.networks);
      showMessage("chooseHomeNetwork", false);
    } catch (error) {
      log("setup scan failed", error && error.message);
      if (sessionActive) {
        renderNetworks([]);
        showMessage("searchFailed", true);
      }
    } finally {
      setWifiBusy(false);
    }
  }

  function showWifiDone(ssid, lost) {
    const address = gatewayOrigin || window.location.origin;
    setup.openLink.textContent = address;
    setup.openLink.setAttribute("href", address);
    setup.doneBack.hidden = !lost;
    showGate("done", lost ? "connectLost" : "connected", false, { ssid: ssid });
  }

  async function submitSetupWifi(event) {
    event.preventDefault();
    const network = selectedNetwork();
    const password = network.open ? "" : setup.wifiPassword.value;
    const body = JSON.stringify({ ssid: network.ssid, password: password, save_credentials: true });
    if (!network.ssid) {
      showMessage("chooseHomeNetwork", true);
      return;
    }
    // An empty password is allowed for a typed name: that network may be open.
    if ((password || !network.other) && !network.open && byteLength(password) < 8) {
      showMessage("wifiPasswordShort", true);
      return;
    }
    if (byteLength(network.ssid) > 32 || byteLength(password) > 64) {
      showMessage("wifiPasswordLong", true);
      return;
    }
    setWifiBusy(true);
    setup.wifiSkip.disabled = true;
    showMessage("connecting", false);
    try {
      const accepted = await requestJson("/api/network/connect", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: body,
      });
      const result = await pollNetworkResult(extractRequestId(accepted), wifiConnectTimeoutMs, 700);
      if (result.ok) {
        setup.wifiPassword.value = "";
        showWifiDone(network.ssid, false);
      } else {
        showMessage("connectFailed", true);
      }
    } catch (error) {
      if (!sessionActive) {
        return; // the sign-in form is on screen
      }
      if (!isConnectionError(error)) {
        showMessage("connectFailed", true);
      } else {
        // The access point moves to the router's channel, so a phone often
        // drops off right when the gateway has connected.
        showWifiDone(network.ssid, true);
      }
    } finally {
      setWifiBusy(false);
      setup.wifiSkip.disabled = false;
    }
  }

  function bindShowPassword(checkbox, inputs) {
    bind(checkbox, "change", function () {
      inputs.forEach(function (input) {
        input.type = checkbox.checked ? "text" : "password";
      });
    });
  }

  document.querySelectorAll("[data-lang]").forEach(function (button) {
    button.addEventListener("click", function () {
      language = button.dataset.lang;
      try {
        window.localStorage.setItem("zgw-language", language);
      } catch (_error) {
        // storage is blocked: the choice lasts until the page closes
      }
      renderGateTexts();
    });
  });
  window.addEventListener("hashchange", function () {
    const code = takeCodeFromAddress();
    const waiting = ["setup", "expired"].includes(gateState.view) && !gate.root.hidden;
    if (code && waiting) {
      setupCode = code;
      showGate(gateState.view, gateState.message, gateState.isError, gateState.values);
    }
  });
  bind(gate.views.setup, "submit", submitSetup);
  bindShowPassword(byId("setup-show"), [setup.password, setup.repeat]);
  bindShowPassword(byId("setup-wifi-show"), [setup.wifiPassword]);
  bind(byId("setup-cancel"), "click", function () {
    setupAttempt += 1;
    showGate("setup", "setupIntro", false);
  });
  bind(byId("setup-recheck"), "click", function () {
    bootstrapSession();
  });
  bind(setup.networks, "change", updateNetworkFields);
  bind(setup.rescan, "click", searchNetworks);
  bind(gate.views.wifi, "submit", submitSetupWifi);
  bind(setup.wifiSkip, "click", startApp);
  bind(setup.doneBack, "click", function () {
    showGate("wifi", "searching", false);
    searchNetworks();
  });

  bind(logoutBtn, "click", async function () {
    logoutBtn.disabled = true;
    try {
      await requestJson("/api/v1/auth/logout", { method: "POST" });
    } catch (error) {
      if (!error || error.status !== 401) {
        logoutBtn.disabled = false;
        setStatus("Sign-out failed: " + String(error && error.message ? error.message : error), "error");
        return;
      }
    }
    window.location.reload(); // drops everything this page has loaded
  });

  bind(loginForm, "submit", async function (event) {
    event.preventDefault();
    const password = loginPassword.value;
    if (!password) {
      showLogin("enterPassword", true);
      return;
    }
    loginSubmit.disabled = true;
    bootstrapRun += 1;
    try {
      await signIn(password);
      loginPassword.value = "";
      await bootstrapSession("signIn");
    } catch (error) {
      const status = error && error.status;
      const reason = error && error.message ? error.message : "unknown";
      if (status === 429) {
        const seconds = error.retryAfter || 60;
        showLogin("tooManyAttempts", true, { seconds: seconds });
        await sleep(seconds * 1000);
        if (!sessionActive) {
          showLogin("tryNow", false);
        }
      } else if (status === 401) {
        showLogin("wrongPassword", true);
      } else if (reason === "no_capacity") {
        showLogin("tooManySessions", true);
      } else {
        showLogin("signInFailed", true, { reason: reason });
        if (isConnectionError(error)) {
          bootstrapSession(); // notices when the gateway is back
        }
      }
    } finally {
      loginSubmit.disabled = false;
    }
  });

  log("ui initialized");
  setDebug("ui initialized");
  bootstrapSession();
})();
