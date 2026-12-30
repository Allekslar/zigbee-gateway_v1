/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdint>
#include <cstring>

#include "core_commands.hpp"
#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_nvs.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"

namespace {

constexpr uint8_t kLamp[8] = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x22, 0x01};
constexpr uint8_t kSensor[8] = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x22, 0x02};
constexpr uint8_t kStranger[8] = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x22, 0x03};
constexpr const char* kLampHex = "00124b0001aa2201";

struct Gateway {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime{registry, effect_executor};
};

void save_two_devices() {
    static Gateway before;
    assert(before.runtime.initialize_hal_adapter());
    hal_zigbee_simulate_device_joined_with_identity(0x2201U, kLamp);
    hal_zigbee_simulate_device_joined_with_identity(0x2202U, kSensor);
    (void)before.runtime.process_pending();
    assert(before.runtime.state().device_count == 2U);
    (void)before.runtime.process_pending();  // writes the state down
}

unsigned searched() {
    return hal_zigbee_test_find_requests(nullptr, nullptr);
}

bool last_asked(uint16_t short_addr, const uint8_t (&ieee_addr)[8]) {
    uint16_t asked = 0U;
    uint8_t asked_ieee[8]{};
    (void)hal_zigbee_test_find_requests(&asked, asked_ieee);
    return asked == short_addr && std::memcmp(asked_ieee, ieee_addr, sizeof(asked_ieee)) == 0;
}

}  // namespace

int main() {
    assert(hal_nvs_init() == HAL_NVS_STATUS_OK);
    save_two_devices();

    static Gateway restarted;
    service::ServiceRuntime& runtime = restarted.runtime;
    assert(runtime.initialize_hal_adapter());
    assert(runtime.start());  // reads it back
    uint16_t short_addr = 0U;
    assert(runtime.resolve_short_addr_for_device_id_hex(kLampHex, &short_addr) !=
           service::ServiceRuntimeApi::DeviceIdResolveStatus::kResolved);

    // Nobody is asked before the Zigbee network is up.
    const unsigned start = searched();
    hal_zigbee_simulate_network_formed(false);
    (void)runtime.tick(1000U);
    assert(searched() == start);

    // Then every saved device, one a second, at the address it had.
    hal_zigbee_simulate_network_formed(true);
    (void)runtime.tick(20000U);
    assert(searched() == start + 1U && last_asked(0x2201U, kLamp));
    (void)runtime.tick(20500U);
    assert(searched() == start + 1U);
    (void)runtime.tick(21000U);
    assert(searched() == start + 2U && last_asked(0x2202U, kSensor));

    // The lamp answers, under a new address.
    (void)runtime.process_pending();
    hal_zigbee_simulate_device_found(0x3301U, kLamp);
    (void)runtime.process_pending();
    assert(runtime.resolve_short_addr_for_device_id_hex(kLampHex, &short_addr) ==
           service::ServiceRuntimeApi::DeviceIdResolveStatus::kResolved);
    assert(short_addr == 0x3301U);
    core::CoreState state = runtime.state();
    assert(state.device_count == 2U);
    assert(state.devices[0].online && state.devices[0].short_addr == 0x3301U && !state.devices[1].online);

    // It can be switched, and a confirmed command is its state from then on.
    const auto switch_lamp = [&runtime](uint32_t id, bool on, hal_zigbee_result_t result) {
        core::CoreCommand command{};
        command.type = core::CoreCommandType::kSetDevicePower;
        command.correlation_id = id;
        command.device_short_addr = 0x3301U;
        command.desired_power_on = on;
        command.issued_at_ms = 21500U;
        assert(runtime.submit_command(command) == core::CoreError::kOk);
        (void)runtime.process_pending();
        const bool before_answer = runtime.state().devices[0].power_on;
        hal_zigbee_simulate_command_result(id, result);
        (void)runtime.process_pending();
        return before_answer;
    };
    assert(!switch_lamp(501U, true, HAL_ZIGBEE_RESULT_SUCCESS));  // nothing changes before the answer
    assert(runtime.state().devices[0].power_on && runtime.state().last_command_status == 1U);
    assert(switch_lamp(502U, false, HAL_ZIGBEE_RESULT_FAILED));
    assert(runtime.state().devices[0].power_on);  // refused: still on
    assert(switch_lamp(503U, false, HAL_ZIGBEE_RESULT_SUCCESS));
    assert(!runtime.state().devices[0].power_on && !runtime.state().devices[1].power_on);

    // Only the silent one is asked again, after a growing pause.
    (void)runtime.tick(22000U);  // the end of the first round
    (void)runtime.tick(36000U);
    assert(searched() == start + 2U);
    (void)runtime.tick(37000U);
    assert(searched() == start + 3U && last_asked(0x2202U, kSensor));
    (void)runtime.tick(38000U);  // the end of the second round
    (void)runtime.tick(67000U);
    assert(searched() == start + 3U);
    (void)runtime.tick(68000U);
    assert(searched() == start + 4U);
    // The pause stops growing at ten minutes.
    uint32_t now_ms = 69000U;
    for (int round = 0; round < 8; ++round) {
        (void)runtime.tick(now_ms);  // the end of a round
        now_ms += 600000U;
        (void)runtime.tick(now_ms);
        now_ms += 1000U;
    }
    const unsigned silent_rounds = searched();
    assert(silent_rounds == start + 12U);

    // An answer is not a way to join, and a second answer changes nothing.
    const uint32_t revision = runtime.state().revision;
    hal_zigbee_simulate_device_found(0x5501U, kStranger);
    hal_zigbee_simulate_device_found(0x5502U, kLamp);
    hal_zigbee_simulate_device_found(0xFFFFU, kSensor);
    (void)runtime.process_pending();
    assert(runtime.state().revision == revision && runtime.state().device_count == 2U);

    // A device that is back can be removed, and a silent one is still kept.
    hal_zigbee_simulate_device_found(0x2202U, kSensor);
    (void)runtime.process_pending();
    assert(runtime.state().devices[1].online && runtime.state().device_count == 2U);
    (void)runtime.tick(now_ms);
    (void)runtime.tick(now_ms + 700000U);
    (void)runtime.tick(now_ms + 1400000U);
    assert(searched() == silent_rounds);  // everyone is back: nobody is asked
    hal_zigbee_simulate_device_left_with_identity(0x2202U, kSensor);
    (void)runtime.process_pending();
    assert(runtime.state().device_count == 1U);
    return 0;
}
