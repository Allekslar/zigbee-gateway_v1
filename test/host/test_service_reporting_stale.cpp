/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstddef>
#include <cstdint>

#include "core_events.hpp"
#include "core_registry.hpp"
#include "core_state.hpp"
#include "effect_executor.hpp"
#include "service_runtime.hpp"

namespace {

const core::CoreDeviceRecord* find_device(const core::CoreState& state, uint16_t short_addr) {
    for (std::size_t i = 0; i < state.devices.size(); ++i) {
        if (state.devices[i].short_addr == short_addr) {
            return &state.devices[i];
        }
    }
    return nullptr;
}

}  // namespace

int main() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);

    core::CoreEvent joined{};
    joined.type = core::CoreEventType::kDeviceJoined;
    joined.device_short_addr = 0x7711;
    assert(runtime.post_event(joined));

    core::CoreEvent reporting_configured{};
    reporting_configured.type = core::CoreEventType::kDeviceReportingConfigured;
    reporting_configured.device_short_addr = 0x7711;
    assert(runtime.post_event(reporting_configured));

    core::CoreEvent telemetry{};
    telemetry.type = core::CoreEventType::kDeviceTelemetryUpdated;
    telemetry.device_short_addr = 0x7711;
    telemetry.value_u32 = 1000U;
    assert(runtime.post_event(telemetry));

    assert(runtime.process_pending() == 3);
    runtime.note_periodic_readings(0x7711);
    // NOTE: runtime.state() returns a CoreState snapshot by value. Do not pass it
    // inline into find_device() — the returned pointer would alias a temporary
    // that is destroyed at the end of the full expression (stack-use-after-scope).
    // Always bind the snapshot to a named local first.
    core::CoreState state = runtime.state();
    const core::CoreDeviceRecord* device = find_device(state, 0x7711);
    assert(device != nullptr);
    assert(device->reporting_state == core::CoreReportingState::kReportingActive);
    assert(!device->stale);

    constexpr uint32_t kStaleAtMs = 1000U + service::ReportingManager::kDefaultMaxSilenceWindowMs;
    assert(runtime.tick(kStaleAtMs - 1U) == 0);
    assert(runtime.process_pending() == 0);
    state = runtime.state();
    device = find_device(state, 0x7711);
    assert(device != nullptr);
    assert(!device->stale);

    assert(runtime.tick(kStaleAtMs) == 1);
    assert(runtime.process_pending() == 1);
    state = runtime.state();
    device = find_device(state, 0x7711);
    assert(device != nullptr);
    assert(device->stale);
    assert(device->reporting_state == core::CoreReportingState::kStale);

    core::CoreEvent recovered_telemetry{};
    recovered_telemetry.type = core::CoreEventType::kDeviceTelemetryUpdated;
    recovered_telemetry.device_short_addr = 0x7711;
    recovered_telemetry.value_u32 = kStaleAtMs + 1000U;
    assert(runtime.post_event(recovered_telemetry));
    assert(runtime.process_pending() == 1);
    state = runtime.state();
    device = find_device(state, 0x7711);
    assert(device != nullptr);
    assert(!device->stale);
    assert(device->reporting_state == core::CoreReportingState::kReportingActive);

    return 0;
}
