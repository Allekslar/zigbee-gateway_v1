/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <atomic>
#include <cstdint>

namespace service {

class ServiceRuntime;

enum class ConnectivityAutoconnectResult : uint8_t {
    kCredentialsMissing = 0,
    kConnectStarted = 1,
    kConnectFailed = 2,
};

class ConnectivityManager {
public:
    // Once, from app_main. Everything else runs on the runtime task and does
    // nothing until this has returned.
    ConnectivityAutoconnectResult autoconnect_at_boot(ServiceRuntime& runtime) noexcept;
    void on_network_down(ServiceRuntime& runtime) noexcept;

    bool has_saved_wifi_credentials() noexcept;
    void mark_wifi_credentials_available() noexcept;

    bool ensure_wifi_mode_for_scan() noexcept;
    bool ensure_wifi_mode_for_sta_connect() noexcept;
    bool start_provisioning_ap(const char* ssid, const char* password) noexcept;
    // Frees the AP's memory early. Any task; only call while connected. Does
    // nothing if a client is joined.
    void close_unused_provisioning_ap() noexcept;

    bool ensure_zigbee_started(ServiceRuntime& runtime) noexcept;
    bool zigbee_started() const noexcept;

    // Call periodically: keeps trying the saved network while disconnected and
    // closes the provisioning AP once it is no longer needed.
    void service_autoconnect(ServiceRuntime& runtime, uint32_t now_ms, bool network_connected) noexcept;
    void clear_autoconnect_backoff(ServiceRuntime& runtime) noexcept;

private:
    // Leaves an attempt time to scan, associate and get an address.
    static constexpr uint32_t kAutoconnectDelayMinMs = 15000U;

    ConnectivityAutoconnectResult autoconnect(ServiceRuntime& runtime, bool wait_for_result) noexcept;
    bool start_connect(const char* ssid, const char* password, bool wait_for_result) noexcept;
    void schedule_autoconnect(ServiceRuntime& runtime) noexcept;
    void service_provisioning_ap(uint32_t now_ms) noexcept;

    uint32_t autoconnect_delay_ms_{kAutoconnectDelayMinMs};
    std::atomic<bool> boot_autoconnect_finished_{false};
    bool autoconnect_attempt_pending_{false};
    uint32_t next_autoconnect_attempt_ms_{0};
    std::atomic<bool> provisioning_ap_open_{false};
    bool ap_close_scheduled_{false};
    uint32_t ap_close_at_ms_{0};
    uint32_t next_ap_check_ms_{0};
    bool zigbee_started_{false};
    bool zigbee_start_allowed_{false};
};

}  // namespace service
