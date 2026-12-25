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
    hal_wifi_simulate_connect_failure(true);
    assert(runtime.post_network_connect(100U, "Retry_AP", "password", true));
    uint32_t now_ms = 1000U;
    (void)run_for(runtime, &now_ms, 600000U);
    assert(!runtime.state().network_connected);
    hal_wifi_simulate_connect_failure(false);
    (void)run_for(runtime, &now_ms, 61000U);
    assert(runtime.state().network_connected);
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
    return 0;
}
