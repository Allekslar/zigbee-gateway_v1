/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// Two switch commands for one device overlap when the answer to the first is lost.

#include <array>
#include <cassert>
#include <cstdint>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_zigbee.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"

namespace {

constexpr uint16_t kLamp = 0x3301U;
constexpr uint16_t kOther = 0x3302U;

void join(service::ServiceRuntime& runtime, uint8_t last_byte, uint16_t short_addr) {
    const std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x33, last_byte};
    hal_zigbee_simulate_device_joined_with_identity(short_addr, ieee.data());
    (void)runtime.process_pending();
}

void send(service::ServiceRuntime& runtime, uint32_t id, uint16_t short_addr, bool on, uint32_t now_ms) {
    core::CoreCommand command{};
    command.type = core::CoreCommandType::kSetDevicePower;
    command.correlation_id = id;
    command.device_short_addr = short_addr;
    command.desired_power_on = on;
    command.issued_at_ms = now_ms;
    assert(runtime.submit_command(command) == core::CoreError::kOk);
    (void)runtime.process_pending();
}

void confirm(service::ServiceRuntime& runtime, uint32_t id) {
    core::CoreCommandResult result{};
    result.correlation_id = id;
    result.type = core::CoreCommandResultType::kSuccess;
    assert(runtime.handle_command_result(result) == core::CoreError::kOk);
    (void)runtime.process_pending();
}

bool lamp_is_on(const service::ServiceRuntime& runtime) {
    const core::CoreState& state = runtime.state();
    for (const auto& device : state.devices) {
        if (device.short_addr == kLamp) {
            return device.power_on;
        }
    }
    assert(false);
    return false;
}

}  // namespace

int main() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    assert(runtime.config_manager().set_command_timeout_ms(1000U));
    assert(runtime.config_manager().set_max_command_retries(1U));
    join(runtime, 0x01U, kLamp);
    join(runtime, 0x02U, kOther);

    // The older command is not repeated after a newer one; another device's is.
    send(runtime, 1U, kLamp, true, 1000U);
    send(runtime, 2U, kOther, true, 1000U);
    send(runtime, 3U, kLamp, false, 1900U);
    (void)runtime.tick(2100U);
    (void)runtime.process_pending();
    assert(runtime.stats().command_retries == 1U);  // number 2
    assert(runtime.stats().command_timeouts == 1U);  // number 1
    assert(runtime.pending_commands() == 2U);
    assert(runtime.state().last_command_status == 0U);  // not reported as a failure
    confirm(runtime, 2U);
    confirm(runtime, 3U);
    assert(runtime.pending_commands() == 0U);
    assert(!lamp_is_on(runtime));

    // Answers in the order of the commands: each one counts.
    send(runtime, 4U, kLamp, true, 3000U);
    send(runtime, 5U, kLamp, false, 3010U);
    confirm(runtime, 4U);
    assert(lamp_is_on(runtime));
    confirm(runtime, 5U);
    assert(!lamp_is_on(runtime));

    // A late answer to the older command: the lamp may have obeyed it last, so
    // the newest wish is sent once more and the state stays as wished.
    send(runtime, 6U, kLamp, true, 4000U);
    send(runtime, 7U, kLamp, false, 4010U);
    confirm(runtime, 7U);
    confirm(runtime, 6U);
    assert(!lamp_is_on(runtime));
    assert(runtime.pending_commands() == 1U);
    confirm(runtime, 6U);
    assert(!lamp_is_on(runtime));
    assert(runtime.pending_commands() == 0U);

    // Not when a still newer command is on its way.
    send(runtime, 9U, kLamp, true, 4100U);
    send(runtime, 10U, kLamp, false, 4110U);
    confirm(runtime, 10U);
    send(runtime, 11U, kLamp, true, 4120U);
    confirm(runtime, 9U);
    assert(runtime.pending_commands() == 1U);
    confirm(runtime, 11U);
    assert(lamp_is_on(runtime));
    assert(runtime.pending_commands() == 0U);

    // The older command fails after a newer one was given: not reported.
    send(runtime, 12U, kLamp, false, 4200U);
    send(runtime, 13U, kLamp, true, 4210U);
    core::CoreCommandResult failed{};
    failed.correlation_id = 12U;
    failed.type = core::CoreCommandResultType::kFailed;
    assert(runtime.handle_command_result(failed) == core::CoreError::kOk);
    (void)runtime.process_pending();
    assert(runtime.state().last_command_status == 1U);
    confirm(runtime, 13U);

    // A command given just after the clock was read has not expired.
    const uint32_t retries = runtime.stats().command_retries;
    send(runtime, 14U, kLamp, true, 4510U);
    (void)runtime.tick(4500U);
    assert(runtime.stats().command_retries == retries);
    assert(runtime.pending_commands() == 1U);
    confirm(runtime, 14U);

    // The next command is judged on its own.
    send(runtime, 8U, kLamp, true, 5000U);
    confirm(runtime, 8U);
    assert(lamp_is_on(runtime));
    return 0;
}
