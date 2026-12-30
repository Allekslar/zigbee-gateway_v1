/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// A device that lost power goes offline, and online again when it is heard.

#include <array>
#include <cassert>
#include <cstdint>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_nvs.h"
#include "hal_zigbee.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"

namespace {

using Presence = service::DevicePresenceMonitor;
constexpr uint16_t kLamp = 0x4401U;
constexpr uint16_t kOther = 0x4402U;
constexpr uint32_t kStep = 500U;

struct Gateway {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime{registry, effect_executor};
    uint32_t now;
    unsigned seen{hal_zigbee_test_check_requests(nullptr)};

    explicit Gateway(uint32_t start_ms = 1000U) : now(start_ms) {
        assert(runtime.initialize_hal_adapter());
        (void)runtime.tick(now);
    }

    void step(uint32_t ms) {
        now += ms;
        (void)runtime.tick(now);
        (void)runtime.process_pending();
    }
    void join(uint16_t short_addr) {
        const std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee = {
            0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x44, static_cast<uint8_t>(short_addr)};
        hal_zigbee_simulate_device_joined_with_identity(short_addr, ieee.data());
        step(1U);
        assert(online(short_addr));
    }
    unsigned questions() {
        const unsigned count = hal_zigbee_test_check_requests(nullptr);
        const unsigned fresh = count - seen;
        seen = count;
        return fresh;
    }
    // Milliseconds until the next question, which must go to this device.
    uint32_t question(uint16_t short_addr, uint32_t limit_ms = 3700000U) {
        const uint32_t from = now;
        while (questions() == 0U) {
            assert(now - from <= limit_ms);
            step(kStep);
        }
        uint16_t asked = 0U;
        (void)hal_zigbee_test_check_requests(&asked);
        assert(asked == short_addr);
        return now - from;
    }
    void answer(uint16_t short_addr, bool always_listens = true) {
        hal_zigbee_notify_device_checked(short_addr, true, always_listens);
        step(1U);
    }
    void pass(uint32_t ms) {
        for (uint32_t gone = 0U; gone < ms; gone += kStep) {
            step(kStep);
        }
    }
    void lose(uint16_t short_addr) {
        const uint32_t from = now;
        while (online(short_addr)) {
            step(kStep);
            assert(now - from < 120000U);  // what the README promises
        }
        (void)questions();
    }
    void report(uint16_t short_addr, bool on) {
        const uint8_t value = on ? 1U : 0U;
        hal_zigbee_raw_attribute_report_t sent{};
        sent.short_addr = short_addr;
        sent.endpoint = 1U;
        sent.cluster_id = 0x0006U;
        sent.payload = &value;
        sent.payload_len = 1U;
        hal_zigbee_notify_attribute_report_raw(&sent);
    }
    core::CoreDeviceRecord device(uint16_t short_addr) const {
        const core::CoreState state = runtime.state();
        for (const auto& record : state.devices) {
            if (record.short_addr == short_addr) {
                return record;
            }
        }
        assert(false);
        return {};
    }
    bool online(uint16_t short_addr) const { return device(short_addr).online; }
};

void lamp_without_power_goes_offline() {
    Gateway gateway;
    gateway.join(kLamp);
    assert(gateway.question(kLamp) <= Presence::kFirstQuestionMs + kStep);
    gateway.answer(kLamp);
    gateway.report(kLamp, true);
    gateway.step(1U);
    const uint32_t revision = gateway.runtime.state().revision;

    // Asked once a minute while it answers.
    for (int i = 0; i < 5; ++i) {
        const uint32_t waited = gateway.question(kLamp);
        assert(waited >= Presence::kQuietMs - Presence::kAnswerWaitMs && waited <= Presence::kQuietMs + kStep);
        gateway.answer(kLamp);
    }
    assert(gateway.runtime.state().revision == revision);  // and nothing is published for it

    gateway.lose(kLamp);
    const core::CoreDeviceRecord lost = gateway.device(kLamp);
    assert(lost.power_on && lost.device_id.valid());  // the rest is kept
    assert(gateway.runtime.state().device_count == 1U);
    gateway.pass(300000U);
    assert(gateway.questions() == 0U);  // the search looks for it now
}

void lost_messages_do_not_matter() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    for (int round = 0; round < 3; ++round) {
        for (unsigned miss = 1U; miss < Presence::kMissesToLose; ++miss) {
            (void)gateway.question(kLamp);
            hal_zigbee_notify_device_checked(kLamp, false, false);
            hal_zigbee_notify_device_checked(kLamp, false, false);  // one question, one miss
        }
        (void)gateway.question(kLamp);
        gateway.answer(kLamp);
        assert(gateway.online(kLamp));
    }
}

void reports_answer_too() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    for (int i = 0; i < 20; ++i) {
        gateway.pass(30000U);
        gateway.report(kLamp, i % 2 == 0);
    }
    assert(gateway.questions() == 0U);
}

void lamp_is_back_when_heard() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);

    gateway.lose(kLamp);
    gateway.report(kLamp, true);
    gateway.step(1U);
    assert(gateway.online(kLamp) && gateway.device(kLamp).power_on);
    // It is set up anew: it may have forgotten what to report.
    hal_zigbee_test_request_t sent{};
    const unsigned before = hal_zigbee_test_last_request(nullptr);
    gateway.pass(5000U);
    assert(hal_zigbee_test_last_request(&sent) > before && sent.short_addr == kLamp);

    // A late answer counts as well, and the lamp can be lost again.
    gateway.lose(kLamp);
    gateway.answer(kLamp);
    assert(gateway.online(kLamp));

    // Gone before it could be asked again: it is known to listen always.
    gateway.lose(kLamp);
}

void search_finds_it_soon() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    for (int i = 0; i < 60; ++i) {  // the pauses of the search have grown
        (void)gateway.question(kLamp);
        gateway.answer(kLamp);
    }
    gateway.lose(kLamp);
    const unsigned before = hal_zigbee_test_find_requests(nullptr, nullptr);
    gateway.pass(17000U);
    uint16_t asked = 0U;
    std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee{};
    assert(hal_zigbee_test_find_requests(&asked, ieee.data()) > before && asked == kLamp);
    hal_zigbee_simulate_device_found(kLamp, ieee.data());
    gateway.step(1U);
    assert(gateway.online(kLamp));
}

// "It is back" arrives before the runtime has handled "it is gone".
void back_at_the_same_moment() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    for (unsigned miss = 0U; miss < Presence::kMissesToLose; ++miss) {
        (void)gateway.question(kLamp);
        hal_zigbee_notify_device_checked(kLamp, false, false);
    }
    (void)gateway.runtime.tick(gateway.now + 1U);  // queued, not handled
    assert(gateway.online(kLamp));
    gateway.report(kLamp, true);
    (void)gateway.runtime.process_pending();
    assert(gateway.online(kLamp) && gateway.device(kLamp).power_on);
}

void sleeping_device_is_left_alone() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp, false);
    hal_zigbee_notify_device_unavailable(kLamp);
    gateway.pass(7200000U);
    assert(gateway.questions() == 0U);
    assert(gateway.online(kLamp));
}

void unknown_device_is_not_given_up() {
    Gateway gateway;
    gateway.join(kLamp);
    gateway.pass(7200000U);  // it never says whether it sleeps
    assert(gateway.online(kLamp));
    const unsigned asked = gateway.questions();
    assert(asked >= 8U && asked <= 12U);  // more and more rarely
    // Awake now: a good time to ask.
    gateway.report(kLamp, true);
    assert(gateway.question(kLamp) <= Presence::kAwakeMs + kStep);
    // Asleep again: one question for each report, no more.
    gateway.pass(60000U);
    (void)gateway.questions();
    for (int i = 0; i < 20; ++i) {
        gateway.report(kLamp, i % 2 == 0);
        gateway.pass(60000U);
        assert(gateway.questions() == 1U);
    }
    gateway.report(kLamp, true);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    gateway.lose(kLamp);
}

void failed_command_makes_it_quicker() {
    Gateway gateway;
    assert(gateway.runtime.config_manager().set_command_timeout_ms(1000U));
    assert(gateway.runtime.config_manager().set_max_command_retries(1U));
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    gateway.pass(Presence::kRepeatMs);
    assert(gateway.questions() == 0U);

    core::CoreCommand command{};
    command.type = core::CoreCommandType::kSetDevicePower;
    command.correlation_id = 7U;
    command.device_short_addr = kLamp;
    command.desired_power_on = true;
    command.issued_at_ms = gateway.now;
    assert(gateway.runtime.submit_command(command) == core::CoreError::kOk);
    const uint32_t from = gateway.now;
    assert(gateway.question(kLamp) <= 2000U);
    while (gateway.online(kLamp)) {
        // The stack complains all the time. It must not cost the lamp its chances.
        hal_zigbee_notify_device_checked(kLamp, false, false);
        hal_zigbee_notify_device_unavailable(kLamp);
        gateway.step(kStep);
    }
    assert(gateway.now - from >= (Presence::kMissesToLose - 1U) * Presence::kRepeatMs);
    assert(gateway.now - from <= 45000U);
}

void only_the_silent_one_goes() {
    Gateway gateway;
    gateway.join(kLamp);
    gateway.join(kOther);
    const uint32_t from = gateway.now;
    while (gateway.now - from < 300000U) {
        gateway.step(kStep);
        if (gateway.questions() != 0U) {
            uint16_t asked = 0U;
            (void)hal_zigbee_test_check_requests(&asked);
            if (asked == kOther || gateway.now - from < 60000U) {
                gateway.answer(asked);
            }
        }
    }
    assert(!gateway.online(kLamp) && gateway.online(kOther));
}

// One wall switch for all of them, among devices that stay.
void group_goes_in_time() {
    for (const uint16_t dead : {2U, 5U, 10U}) {
        for (const bool stack_tells : {true, false}) {
            Gateway gateway;
            constexpr uint16_t kAll = 15U;
            for (uint16_t i = 0U; i < kAll; ++i) {
                gateway.join(static_cast<uint16_t>(kLamp + i));
            }
            std::array<uint32_t, kAll> asked_at{};
            uint32_t off_at = 0U;
            for (uint32_t from = gateway.now; gateway.now - from < 300000U;) {
                gateway.step(kStep);
                if (off_at == 0U && gateway.now - from > 90000U) {
                    off_at = gateway.now;
                }
                uint16_t asked = 0U;
                const unsigned questions = gateway.questions();
                assert(questions <= 1U);
                (void)hal_zigbee_test_check_requests(&asked);
                if (questions != 0U && (off_at == 0U || asked >= kLamp + dead)) {
                    gateway.answer(asked);
                } else if (questions != 0U) {
                    asked_at[asked - kLamp] = gateway.now;
                }
                for (uint16_t i = 0U; stack_tells && i < dead; ++i) {
                    if (asked_at[i] != 0U && gateway.now - asked_at[i] >= 5000U) {
                        asked_at[i] = 0U;
                        hal_zigbee_notify_device_checked(static_cast<uint16_t>(kLamp + i), false, false);
                    }
                }
                if (off_at != 0U && gateway.now - off_at >= 120000U) {
                    break;
                }
            }
            for (uint16_t i = 0U; i < kAll; ++i) {
                assert(gateway.online(static_cast<uint16_t>(kLamp + i)) == (i >= dead));
            }
        }
    }
}

// The lamp announces itself just before it is given up.
void joined_at_the_same_moment() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    for (unsigned miss = 0U; miss < Presence::kMissesToLose; ++miss) {
        (void)gateway.question(kLamp);
        hal_zigbee_notify_device_checked(kLamp, false, false);
    }
    const std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x44, 0x01};
    hal_zigbee_simulate_device_joined_with_identity(kLamp, ieee.data());  // queued first
    (void)gateway.runtime.tick(gateway.now + 1U);                         // then given up
    (void)gateway.runtime.process_pending();
    assert(gateway.online(kLamp));
    const unsigned before = hal_zigbee_test_last_request(nullptr);
    gateway.pass(5000U);
    assert(hal_zigbee_test_last_request(nullptr) > before);  // and it is set up
}

void losses_do_not_put_the_search_off() {
    Gateway gateway;
    for (uint16_t i = 0U; i < 6U; ++i) {
        gateway.join(static_cast<uint16_t>(kLamp + i));
    }
    for (uint32_t from = gateway.now; gateway.now - from < 60000U;) {
        gateway.step(kStep);
        if (gateway.questions() != 0U) {
            uint16_t asked = 0U;
            (void)hal_zigbee_test_check_requests(&asked);
            gateway.answer(asked);
        }
    }
    while (gateway.online(kLamp)) {
        gateway.step(kStep);
    }
    const unsigned before = hal_zigbee_test_find_requests(nullptr, nullptr);
    gateway.pass(17000U);  // the others get lost meanwhile
    assert(!gateway.online(static_cast<uint16_t>(kLamp + 5U)));
    assert(hal_zigbee_test_find_requests(nullptr, nullptr) > before);
}

void address_taken_by_another() {
    Gateway gateway;
    gateway.join(kLamp);
    const core::DeviceId old_id = gateway.device(kLamp).device_id;
    const std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x44, 0x77};
    gateway.pass(20000U);
    const unsigned before = hal_zigbee_test_last_request(nullptr);
    hal_zigbee_simulate_device_joined_with_identity(kLamp, ieee.data());
    gateway.pass(5000U);
    unsigned found = 0U;
    const core::CoreState state = gateway.runtime.state();
    for (const auto& record : state.devices) {
        if (record.device_id.valid()) {
            ++found;
            assert(record.online == !(record.device_id == old_id));
        }
    }
    assert(found == 2U);
    assert(hal_zigbee_test_last_request(nullptr) > before);  // the setup of the new one goes on
}

void unwatched_device_is_noticed() {
    Gateway gateway;
    // The queue was full when it joined: only its address is known.
    const core::DeviceId device_id({0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x44, 0x01});
    (void)gateway.runtime.device_locator_registry().remap(device_id, kLamp, nullptr);
    gateway.report(kLamp, true);
    gateway.step(1U);
    assert(gateway.online(kLamp) && gateway.device(kLamp).power_on);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    gateway.lose(kLamp);
}

void lost_device_can_be_removed() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    gateway.lose(kLamp);
    assert(gateway.runtime.post_remove_device(11U, kLamp, true, 5000U));
    gateway.step(1U);
    static service::DevicesApiSnapshot snapshot{};
    assert(gateway.runtime.build_devices_api_snapshot(gateway.now, &snapshot));
    assert(snapshot.device_count == 1U && !snapshot.devices[0].online && snapshot.devices[0].force_remove_armed);
    gateway.pass(6000U);
    assert(gateway.runtime.state().device_count == 0U);
}

void own_trouble_is_not_the_lamps() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    gateway.answer(kLamp);
    hal_zigbee_simulate_check_failure(true);
    gateway.pass(600000U);
    assert(gateway.online(kLamp));
    hal_zigbee_simulate_check_failure(false);
    hal_zigbee_simulate_network_formed(false);
    gateway.pass(600000U);
    assert(gateway.questions() == 0U && gateway.online(kLamp));
    hal_zigbee_simulate_network_formed(true);
    (void)gateway.question(kLamp, Presence::kRepeatMs);
    gateway.answer(kLamp);
    assert(gateway.online(kLamp));
}

void removed_device_is_not_asked() {
    Gateway gateway;
    gateway.join(kLamp);
    (void)gateway.question(kLamp);
    const std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x44, 0x01};
    hal_zigbee_simulate_device_left_with_identity(kLamp, ieee.data());
    gateway.step(1U);
    gateway.answer(kLamp);  // late
    gateway.pass(600000U);
    assert(gateway.questions() == 0U);
    assert(gateway.runtime.state().device_count == 0U);
}

void clock_may_wrap() {
    for (const uint32_t start : {0x7FFFFFFFU - 30000U, 0xFFFFFFFFU - 30000U, 0xC0000000U}) {
        Gateway gateway(start);
        gateway.join(kLamp);
        assert(gateway.question(kLamp) <= Presence::kFirstQuestionMs + kStep);
        gateway.answer(kLamp);
        for (int i = 0; i < 3; ++i) {
            assert(gateway.question(kLamp) <= Presence::kQuietMs + kStep);
            gateway.answer(kLamp);
        }
        gateway.lose(kLamp);
    }
}

}  // namespace

int main() {
    assert(hal_nvs_init() == HAL_NVS_STATUS_OK);
    lamp_without_power_goes_offline();
    lost_messages_do_not_matter();
    reports_answer_too();
    lamp_is_back_when_heard();
    search_finds_it_soon();
    back_at_the_same_moment();
    sleeping_device_is_left_alone();
    unknown_device_is_not_given_up();
    failed_command_makes_it_quicker();
    only_the_silent_one_goes();
    group_goes_in_time();
    joined_at_the_same_moment();
    losses_do_not_put_the_search_off();
    address_taken_by_another();
    unwatched_device_is_noticed();
    lost_device_can_be_removed();
    own_trouble_is_not_the_lamps();
    removed_device_is_not_asked();
    clock_may_wrap();
    return 0;
}
