/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// The gateway must find its way back to the saved network on its own, however
// long the network was away. It once gave up after five attempts.

#include <cassert>
#include <cstdint>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_nvs.h"
#include "hal_wifi.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"

namespace {

// Runs the runtime in 1 s steps; returns how many attempts failed meanwhile.
uint32_t run_for(service::ServiceRuntime& runtime, uint32_t* now_ms, const uint32_t duration_ms) {
    const uint32_t before = runtime.stats().autoconnect_failures;
    for (const uint32_t end = *now_ms + duration_ms; *now_ms != end; *now_ms += 1000U) {
        runtime.tick(*now_ms);
        (void)runtime.process_pending();
    }
    return runtime.stats().autoconnect_failures - before;
}

// The device's real order: the runtime task ticks before app_main connects.
void test_boot_with_router_present() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    uint32_t now_ms = 1000U;
    (void)run_for(runtime, &now_ms, 5000U);
    assert(runtime.autoconnect_from_saved_credentials() ==
           service::ServiceRuntime::BootAutoconnectResult::kConnectStarted);
    (void)run_for(runtime, &now_ms, 2000U);
    assert(runtime.state().network_connected);
    assert(runtime.stats().autoconnect_failures == 0U);
}

// Nothing saved at boot; saved later while the router is away.
void test_credentials_saved_later() {
    assert(hal_nvs_set_str("wifi_ssid", "") == HAL_NVS_STATUS_OK);
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    assert(runtime.autoconnect_from_saved_credentials() ==
           service::ServiceRuntime::BootAutoconnectResult::kCredentialsMissing);
    assert(runtime.start_provisioning_ap("setup", "password"));
    assert(!runtime.ensure_zigbee_started());  // app_main's one-time start comes too early
    hal_wifi_simulate_connect_failure(true);
    assert(runtime.post_network_connect(100U, "Retry_AP", "password", true));
    uint32_t now_ms = 1000U;
    (void)run_for(runtime, &now_ms, 600000U);
    assert(!runtime.state().network_connected);
    hal_wifi_simulate_connect_failure(false);
    (void)run_for(runtime, &now_ms, 121000U);
    assert(runtime.state().network_connected);
    (void)run_for(runtime, &now_ms, 80000U);  // the AP closes, then Zigbee starts
    assert(runtime.zigbee_started());
}

hal_wifi_mode_t wifi_mode() {
    hal_wifi_mode_t mode = HAL_WIFI_MODE_NULL;
    assert(hal_wifi_get_mode(&mode) == HAL_WIFI_STATUS_OK);
    return mode;
}

// The provisioning AP once closed at the first retry, 15 s after boot.
void test_provisioning_ap_stays_open_until_connected() {
    assert(hal_nvs_set_str("wifi_ssid", "Gone_AP") == HAL_NVS_STATUS_OK);
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    uint32_t now_ms = 1000U;
    (void)run_for(runtime, &now_ms, 5000U);
    // Mode persisted by the driver before a power loss, with no AP running.
    assert(hal_wifi_set_mode(HAL_WIFI_MODE_APSTA) == HAL_WIFI_STATUS_OK);
    hal_wifi_simulate_connect_failure(true);
    assert(runtime.autoconnect_from_saved_credentials() ==
           service::ServiceRuntime::BootAutoconnectResult::kConnectFailed);
    assert(wifi_mode() == HAL_WIFI_MODE_STA);
    assert(runtime.start_provisioning_ap("setup", "password"));

    // Two quiet minutes for a phone to join, then rare retries; the AP stays.
    assert(run_for(runtime, &now_ms, 119000U) == 0U);
    assert(wifi_mode() == HAL_WIFI_MODE_AP);
    const uint32_t retries = run_for(runtime, &now_ms, 600000U);
    assert(retries >= 4U && retries <= 6U);
    assert(!runtime.state().network_connected);
    assert(wifi_mode() == HAL_WIFI_MODE_APSTA);

    // The router is back, but nobody using the AP is cut off.
    hal_wifi_simulate_connect_failure(false);
    hal_wifi_simulate_ap_client_count(1U);
    (void)run_for(runtime, &now_ms, 300000U);
    assert(!runtime.state().network_connected);

    // They connect the gateway themselves and stay on the AP.
    assert(runtime.post_network_connect(101U, "New_AP", "password", true));
    (void)run_for(runtime, &now_ms, 300000U);
    assert(runtime.state().network_connected);
    assert(wifi_mode() == HAL_WIFI_MODE_APSTA);

    // They leave: closed a minute later, connection untouched.
    hal_wifi_simulate_ap_client_count(0U);
    (void)run_for(runtime, &now_ms, 50000U);
    assert(wifi_mode() == HAL_WIFI_MODE_APSTA);
    (void)run_for(runtime, &now_ms, 20000U);
    assert(wifi_mode() == HAL_WIFI_MODE_STA);
    assert(runtime.state().network_connected);
}

// The saved network returns by itself: the AP closes without anyone's help.
void test_provisioning_ap_closes_after_reconnect() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    uint32_t now_ms = 1000U;
    (void)run_for(runtime, &now_ms, 5000U);
    hal_wifi_simulate_connect_failure(true);
    assert(runtime.autoconnect_from_saved_credentials() ==
           service::ServiceRuntime::BootAutoconnectResult::kConnectFailed);
    assert(runtime.start_provisioning_ap("setup", "password"));
    // Zigbee would keep phones from joining: it waits until the AP is closed.
    assert(!runtime.ensure_zigbee_started());
    hal_wifi_simulate_connect_failure(false);
    (void)run_for(runtime, &now_ms, 125000U);
    assert(runtime.state().network_connected);
    assert(wifi_mode() == HAL_WIFI_MODE_APSTA);
    assert(!runtime.zigbee_started());
    // The first two starts fail, e.g. for lack of memory.
    hal_zigbee_simulate_init_failures(2U);
    (void)run_for(runtime, &now_ms, 70000U);
    assert(wifi_mode() == HAL_WIFI_MODE_STA);
    assert(runtime.state().network_connected);
    assert(!runtime.zigbee_started());
    (void)run_for(runtime, &now_ms, 20000U);
    assert(runtime.zigbee_started());
}

}  // namespace

int main() {
    assert(hal_nvs_init() == HAL_NVS_STATUS_OK);
    assert(hal_nvs_set_str("wifi_ssid", "Retry_AP") == HAL_NVS_STATUS_OK);
    test_boot_with_router_present();
    test_credentials_saved_later();

    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);

    // Close to the uint32_t wrap, which the outage below crosses.
    uint32_t now_ms = UINT32_MAX - 30U * 60U * 1000U + 1U;
    runtime.tick(now_ms);
    assert(runtime.initialize_hal_adapter());

    // Router absent at boot.
    hal_wifi_simulate_connect_failure(true);
    assert(runtime.autoconnect_from_saved_credentials() ==
           service::ServiceRuntime::BootAutoconnectResult::kConnectFailed);

    // Three hours later it still tries, about once a minute.
    const uint32_t failures = run_for(runtime, &now_ms, 3U * 3600U * 1000U);
    assert(failures >= 175U && failures <= 185U);
    assert(!runtime.state().network_connected);

    // The router comes back: connected within a minute, then no more attempts.
    hal_wifi_simulate_connect_failure(false);
    (void)run_for(runtime, &now_ms, 61000U);
    assert(runtime.state().network_connected);
    assert(run_for(runtime, &now_ms, 600000U) == 0U);
    assert(runtime.stats().current_backoff_ms == 0U);

    // Connection lost during operation: tried at once, then recovered.
    hal_wifi_simulate_connect_failure(true);
    hal_wifi_simulate_network_down();
    assert(run_for(runtime, &now_ms, 1000U) == 1U);
    assert(!runtime.state().network_connected);
    hal_wifi_simulate_connect_failure(false);
    (void)run_for(runtime, &now_ms, 16000U);
    assert(runtime.state().network_connected);

    test_provisioning_ap_stays_open_until_connected();
    test_provisioning_ap_closes_after_reconnect();
    return 0;
}
