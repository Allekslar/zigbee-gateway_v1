/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// A report of an older state arrives after the device has obeyed a newer command.

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_zigbee.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"

namespace {

constexpr uint16_t kLamp = 0x4b81U;
constexpr uint8_t kEndpoint = 3U;

struct Gateway {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime{registry, effect_executor};
    uint32_t now{1000U};
    uint32_t next_id{1U};
    uint32_t last_question{0U};

    Gateway() {
        assert(runtime.initialize_hal_adapter());
        const std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x33, 0x01};
        hal_zigbee_simulate_device_joined_with_identity(kLamp, ieee.data());
        step(1U);
    }
    void step(uint32_t ms) {
        now += ms;
        (void)runtime.process_pending();
        (void)runtime.tick(now);
        (void)runtime.process_pending();
    }
    void command(bool on) {
        core::CoreCommand command{};
        command.type = core::CoreCommandType::kSetDevicePower;
        command.correlation_id = next_id++;
        command.device_short_addr = kLamp;
        command.desired_power_on = on;
        command.issued_at_ms = now;
        assert(runtime.submit_command(command) == core::CoreError::kOk);
        step(10U);
        core::CoreCommandResult result{};
        result.correlation_id = command.correlation_id;
        result.type = core::CoreCommandResultType::kSuccess;
        assert(runtime.handle_command_result(result) == core::CoreError::kOk);
        step(10U);
        assert(is_on() == on);
    }
    void report(bool on) {
        const uint8_t value = on ? 1U : 0U;
        hal_zigbee_raw_attribute_report_t sent{};
        sent.short_addr = kLamp;
        sent.endpoint = kEndpoint;
        sent.cluster_id = 0x0006U;
        sent.zcl_data_type = 0x10U;
        sent.payload = &value;
        sent.payload_len = 1U;
        hal_zigbee_notify_attribute_report_raw(&sent);
        step(10U);
    }
    // Whether the gateway has asked for the state since the last call.
    bool asked() {
        hal_zigbee_test_request_t sent{};
        const unsigned count = hal_zigbee_test_last_request(&sent);
        if (count == seen || sent.kind != HAL_ZIGBEE_TEST_REQUEST_READ_ATTRIBUTE || sent.cluster_id != 0x0006U) {
            return false;
        }
        seen = count;
        assert(sent.short_addr == kLamp && sent.endpoint == kEndpoint && sent.attribute_id == 0U);
        last_question = sent.correlation_id;
        return true;
    }
    void answer(bool on) {
        const uint8_t value = on ? 1U : 0U;
        hal_zigbee_read_attr_result_t sent{};
        sent.short_addr = kLamp;
        sent.endpoint = kEndpoint;
        sent.cluster_id = 0x0006U;
        sent.result = HAL_ZIGBEE_RESULT_SUCCESS;
        sent.value = &value;
        sent.value_len = 1U;
        hal_zigbee_notify_read_attribute_result(last_question, &sent);
        step(10U);
    }
    bool is_on() const {
        const core::CoreState state = runtime.state();
        const auto lamp = std::find_if(state.devices.begin(), state.devices.end(), [](const auto& device) {
            return device.short_addr == kLamp && device.online;
        });
        assert(lamp != state.devices.end());
        return lamp->power_on;
    }

private:
    unsigned seen{0U};
};

}  // namespace

int main() {
    static Gateway gateway;

    // On, off, and 5 seconds later the report of the first command.
    gateway.command(true);
    gateway.step(1000U);
    gateway.command(false);
    gateway.report(false);
    assert(!gateway.asked());
    gateway.step(5000U);
    gateway.report(true);
    assert(!gateway.is_on());
    assert(gateway.asked());
    gateway.answer(false);
    assert(!gateway.is_on());

    // One more late report after the answer.
    gateway.report(true);
    assert(!gateway.is_on());
    assert(gateway.asked());
    gateway.answer(false);
    assert(!gateway.is_on());

    // The button on the lamp, right after a command.
    gateway.command(false);
    gateway.report(true);
    assert(gateway.asked());
    gateway.answer(true);
    assert(gateway.is_on());
    // Pressed again: the answer counts like a confirmed command.
    gateway.report(false);
    assert(gateway.is_on());
    assert(gateway.asked());
    gateway.answer(false);
    assert(!gateway.is_on());

    // No answer: asked once more, then the report counts.
    gateway.command(false);
    gateway.report(true);
    assert(gateway.asked());
    gateway.step(4900U);
    assert(!gateway.asked());
    gateway.step(200U);
    assert(gateway.asked());
    assert(!gateway.is_on());
    gateway.step(5100U);
    assert(!gateway.asked());
    assert(gateway.is_on());

    // A new command during the question: the old answer does not count.
    gateway.command(false);
    gateway.report(true);
    assert(gateway.asked());
    gateway.command(true);
    gateway.answer(false);
    assert(gateway.is_on());
    assert(gateway.asked());
    gateway.answer(true);
    assert(gateway.is_on());

    // Pressed while the answer to a question is on its way: asked once more.
    gateway.command(false);
    gateway.report(true);
    assert(gateway.asked());
    gateway.report(true);
    gateway.answer(false);
    assert(gateway.asked());
    gateway.answer(true);
    assert(gateway.is_on());

    // Another device gets the address: nothing is held back any more.
    gateway.command(false);
    const std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> other = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x33, 0x02};
    hal_zigbee_simulate_device_joined_with_identity(kLamp, other.data());
    gateway.step(10U);
    gateway.report(true);
    assert(!gateway.asked());
    assert(gateway.is_on());

    // Long after a command a report is believed at once.
    gateway.step(service::PowerReportGuard::kDoubtMs);
    gateway.report(false);
    assert(!gateway.is_on());
    assert(!gateway.asked());
    return 0;
}
