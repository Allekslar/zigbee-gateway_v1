/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "connectivity_manager.hpp"

#include "hal_nvs.h"
#include "hal_wifi.h"
#include "hal_zigbee.h"
#include "service_runtime.hpp"

#include "log_tags.h"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

namespace service {

namespace {

#ifdef ESP_PLATFORM
constexpr const char* kTag = LOG_TAG_SERVICE_RUNTIME;
#define CM_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#define CM_LOGW(...) ESP_LOGW(kTag, __VA_ARGS__)
#else
#define CM_LOGI(...) ((void)0)
#define CM_LOGW(...) ((void)0)
#endif

constexpr uint8_t kDefaultZigbeeChannel = 13;  // for a new network, if nobody chose another
constexpr uint8_t kServiceZigbeeMaxChildren = 16U;
// Retries never stop: the router may come back hours after the gateway did.
constexpr uint32_t kAutoconnectDelayMaxMs = 60000U;
// Tries at boot before the provisioning AP opens: the first one often misses a
// weak or busy router, and the AP would then open for nothing.
constexpr int kBootConnectAttempts = 3;
// While the provisioning AP is open, every attempt takes the radio off its
// channel for seconds, so a phone cannot join then. Leave long quiet periods.
constexpr uint32_t kProvisioningApRetryDelayMs = 120000U;
constexpr uint32_t kZigbeeStartRetryDelayMs = 10000U;
// Once connected, a phone gets this long to rejoin the AP (it moves to the
// router's channel) and to show the result.
constexpr uint32_t kProvisioningApIdleCloseMs = 60000U;
constexpr uint32_t kProvisioningApCheckIntervalMs = 5000U;

bool is_deadline_reached(uint32_t now_ms, uint32_t deadline_ms) noexcept {
    return static_cast<int32_t>(now_ms - deadline_ms) >= 0;
}

}  // namespace

bool ConnectivityManager::ensure_wifi_mode_for_scan() noexcept {
    hal_wifi_mode_t mode = HAL_WIFI_MODE_NULL;
    if (hal_wifi_get_mode(&mode) != HAL_WIFI_STATUS_OK) {
        return false;
    }

    switch (mode) {
        case HAL_WIFI_MODE_STA:
        case HAL_WIFI_MODE_APSTA:
        case HAL_WIFI_MODE_AP:
            // Keep provisioning AP session stable during scan.
            // Switching AP -> APSTA can drop connected browser clients.
            return true;
        case HAL_WIFI_MODE_NULL:
            return hal_wifi_set_mode(HAL_WIFI_MODE_STA) == HAL_WIFI_STATUS_OK;
        default:
            return false;
    }
}

bool ConnectivityManager::ensure_wifi_mode_for_sta_connect() noexcept {
    hal_wifi_mode_t mode = HAL_WIFI_MODE_NULL;
    if (hal_wifi_get_mode(&mode) != HAL_WIFI_STATUS_OK) {
        return false;
    }

    switch (mode) {
        case HAL_WIFI_MODE_STA:
        case HAL_WIFI_MODE_APSTA:
            return true;
        case HAL_WIFI_MODE_AP:
            return hal_wifi_set_mode(HAL_WIFI_MODE_APSTA) == HAL_WIFI_STATUS_OK;
        case HAL_WIFI_MODE_NULL:
            return hal_wifi_set_mode(HAL_WIFI_MODE_STA) == HAL_WIFI_STATUS_OK;
        default:
            return false;
    }
}

bool ConnectivityManager::start_provisioning_ap(const char* ssid, const char* password) noexcept {
    if (ssid == nullptr || password == nullptr || ssid[0] == '\0') {
        return false;
    }
    // Set first: a retry on the runtime task must not close the AP just opened.
    provisioning_ap_open_.store(true, std::memory_order_release);
    if (hal_wifi_start_ap(ssid, password) != HAL_WIFI_STATUS_OK) {
        provisioning_ap_open_.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void ConnectivityManager::close_unused_provisioning_ap() noexcept {
    if (!provisioning_ap_open_.load(std::memory_order_acquire)) {
        return;
    }
    size_t client_count = 0U;
    if (hal_wifi_get_ap_client_count(&client_count) != HAL_WIFI_STATUS_OK || client_count > 0U) {
        CM_LOGW("Provisioning AP kept open: in use");
        return;
    }
    // Cleared first: a retry on the runtime task must not reopen the AP while
    // the flag says it is closed.
    provisioning_ap_open_.store(false, std::memory_order_release);
    if (hal_wifi_stop_ap() != HAL_WIFI_STATUS_OK) {
        provisioning_ap_open_.store(true, std::memory_order_release);
        return;
    }
    CM_LOGI("Provisioning AP closed: memory needed");
}

ConnectivityAutoconnectResult ConnectivityManager::autoconnect_at_boot(ServiceRuntime& runtime) noexcept {
    // Waits for the result: app_main needs it to decide about the provisioning
    // AP. The runtime task already runs and stays out until this has finished.
    const ConnectivityAutoconnectResult result = autoconnect(runtime, true);
    boot_autoconnect_finished_.store(true, std::memory_order_release);
    return result;
}

void ConnectivityManager::on_network_down(ServiceRuntime& runtime) noexcept {
    if (boot_autoconnect_finished_.load(std::memory_order_acquire)) {
        (void)autoconnect(runtime, false);
    }
}

ConnectivityAutoconnectResult ConnectivityManager::autoconnect(
    ServiceRuntime& runtime, const bool wait_for_result) noexcept {
    if (autoconnect_attempt_pending_) {
        // The previous attempt was started but never reached an address.
        autoconnect_attempt_pending_ = false;
        (void)runtime.stats_.autoconnect_failures.fetch_add(1, std::memory_order_relaxed);
    }

    char ssid[33]{};
    if (hal_nvs_get_str("wifi_ssid", ssid, sizeof(ssid)) != HAL_NVS_STATUS_OK || ssid[0] == '\0') {
        // They may be saved later, so keep looking.
        schedule_autoconnect(runtime);
        return ConnectivityAutoconnectResult::kCredentialsMissing;
    }

    char password[65]{};
    if (hal_nvs_get_str("wifi_password", password, sizeof(password)) != HAL_NVS_STATUS_OK) {
        password[0] = '\0';
    }

    bool started = start_connect(ssid, password, wait_for_result);
    for (int attempt = 1; !started && wait_for_result && attempt < kBootConnectAttempts; ++attempt) {
        CM_LOGI("Auto-connect: trying again before opening the provisioning AP");
        started = start_connect(ssid, password, wait_for_result);
    }
    if (!started) {
        (void)runtime.stats_.autoconnect_failures.fetch_add(1, std::memory_order_relaxed);
        schedule_autoconnect(runtime);
        CM_LOGW("Auto-connect failed, will retry in %lu ms",
                static_cast<unsigned long>(runtime.stats_.current_backoff_ms.load(std::memory_order_relaxed)));
        return ConnectivityAutoconnectResult::kConnectFailed;
    }

    mark_wifi_credentials_available();
    if (wait_for_result) {
        clear_autoconnect_backoff(runtime);
        CM_LOGI("Auto-connect: connected");
    } else {
        autoconnect_attempt_pending_ = true;
        schedule_autoconnect(runtime);
        CM_LOGI("Auto-connect: Wi-Fi connect requested");
    }
    return ConnectivityAutoconnectResult::kConnectStarted;
}

bool ConnectivityManager::start_connect(
    const char* ssid, const char* password, const bool wait_for_result) noexcept {
    // The provisioning AP stays open between attempts: it is the only way in
    // when the saved network no longer exists.
    const bool keep_ap = provisioning_ap_open_.load(std::memory_order_acquire);
    if (keep_ap) {
        // Do not cut off somebody who is using it: an attempt changes channels.
        size_t ap_client_count = 0U;
        if (hal_wifi_get_ap_client_count(&ap_client_count) != HAL_WIFI_STATUS_OK || ap_client_count > 0U) {
            CM_LOGI("Auto-connect deferred: provisioning AP in use");
            return false;
        }
    }

    // Set explicitly: the driver persists its mode, so after a reboot it can
    // still be in APSTA.
    if (hal_wifi_set_mode(keep_ap ? HAL_WIFI_MODE_APSTA : HAL_WIFI_MODE_STA) != HAL_WIFI_STATUS_OK) {
        return false;
    }

    if (keep_ap) {
        // Another task may have closed it meanwhile; it is open again now.
        provisioning_ap_open_.store(true, std::memory_order_release);
    }

    // Later attempts must not block the runtime task for seconds each time;
    // their success arrives as a network-up event.
    const hal_wifi_status_t status =
        wait_for_result ? hal_wifi_connect_sta(ssid, password) : hal_wifi_connect_sta_async(ssid, password);
    return status == HAL_WIFI_STATUS_OK;
}

void ConnectivityManager::schedule_autoconnect(ServiceRuntime& runtime) noexcept {
    uint32_t delay_ms = autoconnect_delay_ms_;
    if (provisioning_ap_open_.load(std::memory_order_acquire)) {
        delay_ms = kProvisioningApRetryDelayMs;
    } else {
        autoconnect_delay_ms_ = delay_ms >= kAutoconnectDelayMaxMs / 2U ? kAutoconnectDelayMaxMs : delay_ms * 2U;
    }
    // Counted from now, not from the start of an attempt that took seconds.
    const uint32_t at_ms = runtime.monotonic_now_ms() + delay_ms;
    next_autoconnect_attempt_ms_ = at_ms == 0U ? 1U : at_ms;  // 0 means "not scheduled"
    runtime.stats_.current_backoff_ms.store(delay_ms, std::memory_order_relaxed);
}

bool ConnectivityManager::has_saved_wifi_credentials() noexcept {
    char ssid[33]{};
    return hal_nvs_get_str("wifi_ssid", ssid, sizeof(ssid)) == HAL_NVS_STATUS_OK && ssid[0] != '\0';
}

void ConnectivityManager::mark_wifi_credentials_available() noexcept {
    zigbee_start_allowed_ = true;
}

bool ConnectivityManager::ensure_zigbee_started(ServiceRuntime& runtime) noexcept {
    const bool started = start_zigbee(runtime);
    // Set only after the attempt: service_autoconnect() must not start a second one meanwhile.
    zigbee_start_wanted_.store(!started, std::memory_order_release);
    return started;
}

void ConnectivityManager::retry_zigbee_start(ServiceRuntime& runtime, const uint32_t now_ms) noexcept {
    // An update closes the AP to get its memory: do not take it for Zigbee.
    if (!zigbee_start_wanted_.load(std::memory_order_acquire) ||
        provisioning_ap_open_.load(std::memory_order_acquire) || runtime.ota_manager_.has_pending_or_busy()) {
        return;
    }
    if (zigbee_retry_scheduled_ && !is_deadline_reached(now_ms, next_zigbee_retry_ms_)) {
        return;
    }
    zigbee_retry_scheduled_ = true;
    next_zigbee_retry_ms_ = now_ms + kZigbeeStartRetryDelayMs;
    (void)ensure_zigbee_started(runtime);
}

bool ConnectivityManager::start_zigbee(ServiceRuntime& runtime) noexcept {
    if (zigbee_started_) {
        return true;
    }

    if (!zigbee_start_allowed_) {
        return false;
    }

    if (provisioning_ap_open_.load(std::memory_order_acquire)) {
        // One radio: with Zigbee running next to the AP, no phone can join it.
        // service_autoconnect() starts Zigbee once the AP is closed.
        CM_LOGI("Zigbee start postponed: provisioning AP is open");
        return false;
    }

    const uint8_t chosen_channel = runtime.config_manager_.zigbee_channel();
    const hal_zigbee_status_t channel_status = hal_zigbee_set_primary_channel_mask(
        1UL << (chosen_channel != 0U ? chosen_channel : kDefaultZigbeeChannel));
    if (channel_status != HAL_ZIGBEE_STATUS_OK) {
        CM_LOGW(
            "Failed to apply Zigbee primary channel policy from service runtime (status=%d)",
            static_cast<int>(channel_status));
        return false;
    }
    const hal_zigbee_status_t children_status = hal_zigbee_set_max_children(kServiceZigbeeMaxChildren);
    if (children_status != HAL_ZIGBEE_STATUS_OK) {
        CM_LOGW(
            "Failed to apply Zigbee max-children policy from service runtime (status=%d)",
            static_cast<int>(children_status));
        return false;
    }

    const hal_zigbee_status_t init_status = hal_zigbee_init();
    if (init_status != HAL_ZIGBEE_STATUS_OK) {
        CM_LOGW("Failed to initialize Zigbee HAL from service runtime (status=%d)", static_cast<int>(init_status));
        return false;
    }

    zigbee_started_ = true;
    runtime.network_policy_manager_.on_zigbee_started(runtime, runtime.monotonic_now_ms());
    return true;
}

bool ConnectivityManager::zigbee_started() const noexcept {
    return zigbee_started_;
}

void ConnectivityManager::service_autoconnect(
    ServiceRuntime& runtime, const uint32_t now_ms, const bool network_connected) noexcept {
    if (!boot_autoconnect_finished_.load(std::memory_order_acquire)) {
        return;
    }
    if (network_connected) {
        if (next_autoconnect_attempt_ms_ != 0U || autoconnect_attempt_pending_) {
            clear_autoconnect_backoff(runtime);
        }
        service_provisioning_ap(now_ms);
        retry_zigbee_start(runtime, now_ms);
        return;
    }
    ap_close_scheduled_ = false;
    const bool ap_open = provisioning_ap_open_.load(std::memory_order_acquire);
    if (ap_open && !ap_was_open_) {
        // The attempt scheduled before the AP opened would come too soon.
        schedule_autoconnect(runtime);
    }
    ap_was_open_ = ap_open;
    if (next_autoconnect_attempt_ms_ == 0U) {
        // E.g. a connection requested by the user has failed: return to the
        // saved network.
        schedule_autoconnect(runtime);
        return;
    }
    if (is_deadline_reached(now_ms, next_autoconnect_attempt_ms_)) {
        (void)autoconnect(runtime, false);
    }
}

void ConnectivityManager::service_provisioning_ap(const uint32_t now_ms) noexcept {
    if (!provisioning_ap_open_.load(std::memory_order_acquire)) {
        return;
    }
    if (ap_close_scheduled_ && !is_deadline_reached(now_ms, next_ap_check_ms_)) {
        return;
    }
    next_ap_check_ms_ = now_ms + kProvisioningApCheckIntervalMs;

    size_t client_count = 0U;
    const bool in_use = hal_wifi_get_ap_client_count(&client_count) != HAL_WIFI_STATUS_OK || client_count > 0U;
    if (!ap_close_scheduled_ || in_use) {
        ap_close_scheduled_ = true;
        ap_close_at_ms_ = now_ms + kProvisioningApIdleCloseMs;
        return;
    }
    if (is_deadline_reached(now_ms, ap_close_at_ms_) && hal_wifi_stop_ap() == HAL_WIFI_STATUS_OK) {
        provisioning_ap_open_.store(false, std::memory_order_release);
        ap_close_scheduled_ = false;
        CM_LOGI("Provisioning AP closed: connected and no longer in use");
    }
}

void ConnectivityManager::clear_autoconnect_backoff(ServiceRuntime& runtime) noexcept {
    autoconnect_delay_ms_ = kAutoconnectDelayMinMs;
    autoconnect_attempt_pending_ = false;
    next_autoconnect_attempt_ms_ = 0U;
    runtime.stats_.current_backoff_ms.store(0U, std::memory_order_relaxed);
}

}  // namespace service
