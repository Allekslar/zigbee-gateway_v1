/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// After joining, a device is asked what it can do and made to report.

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_nvs.h"
#include "hal_zigbee.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"

namespace {

constexpr uint16_t kDevice = 0x2201U;
constexpr std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> kIeee = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x22, 0x01};
using Setup = service::DeviceSetupCoordinator;

struct Gateway {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime{registry, effect_executor};
    uint32_t now{1000U};
    unsigned seen{hal_zigbee_test_last_request(nullptr)};

    Gateway() { assert(runtime.initialize_hal_adapter()); }

    void step(uint32_t ms) {
        now += ms;
        (void)runtime.process_pending();
        (void)runtime.tick(now);
        (void)runtime.process_pending();
    }
    void join() {
        hal_zigbee_simulate_device_joined_with_identity(kDevice, kIeee.data());
        step(1U);
    }
    bool quiet() const { return hal_zigbee_test_last_request(nullptr) == seen; }
    // The one request sent since the last call.
    hal_zigbee_test_request_t request(hal_zigbee_test_request_kind_t kind) {
        hal_zigbee_test_request_t sent{};
        const unsigned count = hal_zigbee_test_last_request(&sent);
        assert(count == seen + 1U);
        seen = count;
        assert(sent.kind == kind);
        assert(sent.short_addr == kDevice);
        return sent;
    }
    void interview(const uint16_t* clusters, uint8_t count) {
        const auto sent = request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
        hal_zigbee_notify_device_endpoint(sent.correlation_id, kDevice, 3U, clusters, count);
        hal_zigbee_notify_interview_result(sent.correlation_id, kDevice, HAL_ZIGBEE_RESULT_SUCCESS);
        step(10U);
    }
    void read(uint16_t cluster, uint16_t attribute, const uint8_t* value, uint8_t length) {
        const auto sent = request(HAL_ZIGBEE_TEST_REQUEST_READ_ATTRIBUTE);
        assert(sent.cluster_id == cluster && sent.attribute_id == attribute && sent.endpoint == 3U);
        hal_zigbee_read_attr_result_t answer{};
        answer.short_addr = kDevice;
        answer.endpoint = sent.endpoint;
        answer.cluster_id = cluster;
        answer.attribute_id = attribute;
        answer.result = value == nullptr ? HAL_ZIGBEE_RESULT_FAILED : HAL_ZIGBEE_RESULT_SUCCESS;
        answer.value = value;
        answer.value_len = length;
        hal_zigbee_notify_read_attribute_result(sent.correlation_id, &answer);
        step(10U);
    }
    void name(uint16_t attribute, const char* text) {
        uint8_t value[33];
        value[0] = static_cast<uint8_t>(std::strlen(text));
        std::memcpy(value + 1, text, value[0]);
        read(0x0000U, attribute, value, static_cast<uint8_t>(value[0] + 1U));
    }
    void identity(const char* maker = "Acme", const char* model = "X1") {
        name(0x0004U, maker);
        name(0x0005U, model);
    }
    void report(uint16_t cluster, uint8_t value) {
        hal_zigbee_raw_attribute_report_t sent{};
        sent.short_addr = kDevice;
        sent.endpoint = 3U;
        sent.cluster_id = cluster;
        sent.payload = &value;
        sent.payload_len = 1U;
        hal_zigbee_notify_attribute_report_raw(&sent);
        step(10U);
    }
    void bind(uint16_t cluster, hal_zigbee_result_t result = HAL_ZIGBEE_RESULT_SUCCESS) {
        const auto sent = request(HAL_ZIGBEE_TEST_REQUEST_BIND);
        assert(sent.cluster_id == cluster && sent.endpoint == 3U);
        hal_zigbee_notify_bind_result(sent.correlation_id, kDevice, result);
        step(10U);
    }
    void configure(uint16_t cluster, uint16_t attribute, hal_zigbee_result_t result = HAL_ZIGBEE_RESULT_SUCCESS) {
        const auto sent = request(HAL_ZIGBEE_TEST_REQUEST_CONFIGURE_REPORTING);
        assert(sent.cluster_id == cluster && sent.attribute_id == attribute && sent.endpoint == 3U);
        assert(sent.min_interval_seconds < sent.max_interval_seconds);
        // Rarer reports would make a healthy device look silent.
        assert(sent.max_interval_seconds * 2000U < service::ReportingManager::kDefaultMaxSilenceWindowMs);
        hal_zigbee_notify_configure_reporting_result(sent.correlation_id, kDevice, result);
        step(10U);
    }
    core::CoreDeviceRecord device() const {
        const core::CoreState state = runtime.state();
        for (const auto& record : state.devices) {
            if (record.short_addr == kDevice) {
                return record;
            }
        }
        assert(false);
        return {};
    }
};

void lamp_is_set_up_and_its_button_is_seen() {
    Gateway gateway;
    gateway.join();
    assert(gateway.quiet());  // let it settle first
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0000U, 0x0003U, 0x0006U, 0x0008U};
    gateway.interview(clusters, 4U);
    gateway.identity();
    gateway.bind(0x0006U);
    gateway.configure(0x0006U, 0x0000U);
    const uint8_t on = 1U;
    gateway.read(0x0006U, 0x0000U, &on, 1U);  // it was on already
    assert(gateway.device().power_on);
    assert(gateway.device().reporting_state == core::CoreReportingState::kReportingConfigured);
    gateway.step(Setup::kLongestPauseMs);
    assert(gateway.quiet());  // done

    gateway.report(0x0006U, 0U);
    assert(!gateway.device().power_on);

    gateway.join();  // came back after a power cut: once more
    gateway.step(Setup::kStartDelayMs);
    (void)gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
}

void sensor_with_battery() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0000U, 0x0001U, 0x0402U};
    gateway.interview(clusters, 3U);
    gateway.identity();
    gateway.bind(0x0001U);  // once for both battery values
    gateway.bind(0x0402U);
    gateway.configure(0x0001U, 0x0021U);
    gateway.configure(0x0001U, 0x0020U, HAL_ZIGBEE_RESULT_FAILED);  // refused: not asked again now
    gateway.configure(0x0402U, 0x0000U);
    const uint8_t half = 100U;
    gateway.read(0x0001U, 0x0021U, &half, 1U);
    gateway.read(0x0001U, 0x0020U, nullptr, 0U);
    const uint8_t temperature[] = {0x34U, 0x08U};  // 21.00
    gateway.read(0x0402U, 0x0000U, temperature, 2U);
    assert(gateway.device().battery_percent == 50U);
    assert(gateway.device().has_temperature && gateway.device().temperature_centi_c == 2100);
    assert(!gateway.device().stale);
    gateway.step(Setup::kFirstPauseMs);
    (void)gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);  // tried again later
}

void sleeping_device_is_asked_when_it_is_heard() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const auto first = gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
    gateway.step(Setup::kInterviewWaitMs - 10U);
    assert(gateway.quiet());
    gateway.step(10U);
    const auto second = gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
    // An answer to the request given up is not taken for the present one.
    hal_zigbee_notify_interview_result(first.correlation_id, kDevice, HAL_ZIGBEE_RESULT_SUCCESS);
    gateway.step(10U);
    assert(gateway.quiet());
    hal_zigbee_notify_interview_result(second.correlation_id, kDevice, HAL_ZIGBEE_RESULT_TIMEOUT);
    gateway.step(10U);
    gateway.step(Setup::kFirstPauseMs / 2U);
    assert(gateway.quiet());

    gateway.report(0x0406U, 1U);
    (void)gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);

    hal_zigbee_simulate_device_left_with_identity(kDevice, kIeee.data());
    gateway.step(1U);
    gateway.step(Setup::kLongestPauseMs);
    assert(gateway.quiet());  // gone, nobody to ask
}

// Binds in vain; returns when the round is over.
void silent_round(Gateway& gateway) {
    const uint16_t clusters[] = {0x0006U};
    gateway.interview(clusters, 1U);
    gateway.identity();
    gateway.bind(0x0006U, HAL_ZIGBEE_RESULT_TIMEOUT);
    gateway.bind(0x0006U, HAL_ZIGBEE_RESULT_TIMEOUT);  // silence: asked twice
    const uint8_t on = 1U;
    gateway.read(0x0006U, 0x0000U, &on, 1U);
}

void silence_is_not_a_refusal() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    // More rounds than a refusing device gets, and not one after another.
    for (unsigned i = 0; i <= Setup::kMaxRefusedRounds; ++i) {
        silent_round(gateway);
        gateway.step((Setup::kHeardPauseMs << i) - 100U);
        gateway.report(0x0006U, 1U);
        assert(gateway.quiet());
        gateway.step(100U);
        gateway.report(0x0006U, 0U);
        if (gateway.quiet()) {
            gateway.step(1U);
        }
    }
    // It answers at last.
    const uint16_t clusters[] = {0x0006U};
    gateway.interview(clusters, 1U);
    gateway.identity();
    gateway.bind(0x0006U);
    gateway.configure(0x0006U, 0x0000U);
    const uint8_t on = 1U;
    gateway.read(0x0006U, 0x0000U, &on, 1U);
    gateway.step(Setup::kLongestPauseMs);
    assert(gateway.quiet());
}

void silence_has_an_end() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    for (unsigned i = 0; i < Setup::kMaxSilentRounds; ++i) {
        silent_round(gateway);
        gateway.step(Setup::kLongestPauseMs);
    }
    assert(gateway.quiet());
}

void refused_interview_has_an_end() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    for (unsigned i = 0; i < Setup::kMaxRefusedRounds; ++i) {
        for (unsigned j = 0; j < Setup::kTriesPerRequest; ++j) {
            const auto sent = gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
            hal_zigbee_notify_interview_result(sent.correlation_id, kDevice, HAL_ZIGBEE_RESULT_FAILED);
            gateway.step(10U);
        }
        gateway.step(Setup::kLongestPauseMs);
    }
    assert(gateway.quiet());
}

// Devices that talk but never answer must not keep a new one waiting.
void new_device_gets_its_turn() {
    Gateway gateway;
    std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> ieee = kIeee;
    for (uint8_t i = 1U; i <= 3U; ++i) {
        ieee[7] = static_cast<uint8_t>(0x10U + i);
        hal_zigbee_simulate_device_joined_with_identity(static_cast<uint16_t>(kDevice + i), ieee.data());
        gateway.step(1U);
    }
    gateway.step(600000U);
    gateway.join();
    for (unsigned second = 0; second < 600U; ++second) {
        for (uint8_t i = 1U; i <= 3U; ++i) {
            const uint8_t value = 1U;
            hal_zigbee_raw_attribute_report_t sent{};
            sent.short_addr = static_cast<uint16_t>(kDevice + i);
            sent.endpoint = 1U;
            sent.cluster_id = 0x0006U;
            sent.payload = &value;
            sent.payload_len = 1U;
            hal_zigbee_notify_attribute_report_raw(&sent);
            gateway.step(333U);
            hal_zigbee_test_request_t last{};
            (void)hal_zigbee_test_last_request(&last);
            if (last.short_addr == kDevice) {
                return;
            }
        }
    }
    assert(false);
}

void refusing_device_is_left_alone() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0006U};
    const uint8_t on = 1U;
    for (unsigned i = 0; i < Setup::kMaxRefusedRounds; ++i) {
        gateway.interview(clusters, 1U);
        gateway.identity();
        gateway.bind(0x0006U, HAL_ZIGBEE_RESULT_FAILED);
        gateway.read(0x0006U, 0x0000U, &on, 1U);
        gateway.step(Setup::kHeardPauseMs);
        gateway.report(0x0006U, 0U);
        assert(gateway.quiet());  // it can hear us, no reason to hurry
        gateway.step(Setup::kLongestPauseMs);
    }
    assert(gateway.quiet());
}

void part_of_an_interview_is_used() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0402U};
    for (unsigned i = 0; i < Setup::kTriesPerRequest; ++i) {
        const auto sent = gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
        hal_zigbee_notify_device_endpoint(sent.correlation_id, kDevice, 3U, clusters, 1U);
        hal_zigbee_notify_interview_result(sent.correlation_id, kDevice, HAL_ZIGBEE_RESULT_TIMEOUT);
        gateway.step(10U);
    }
    gateway.identity();
    gateway.bind(0x0402U);
    gateway.configure(0x0402U, 0x0000U);
    gateway.read(0x0402U, 0x0000U, nullptr, 0U);
    gateway.step(Setup::kFirstPauseMs);
    (void)gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);  // for the rest
}

service::DeviceSwitchSupport switch_support(const Gateway& gateway) {
    service::MqttBridgeSnapshot snapshot{};
    assert(gateway.runtime.build_mqtt_bridge_snapshot(&snapshot));
    for (std::size_t i = 0; i < snapshot.device_count; ++i) {
        if (snapshot.devices[i].short_addr == kDevice) {
            return snapshot.devices[i].switch_support;
        }
    }
    assert(false);
    return service::DeviceSwitchSupport::kUnknown;
}

// Only a complete interview proves that a device has no switch.
void switch_is_ruled_out_only_by_a_complete_interview() {
    using Support = service::DeviceSwitchSupport;
    const uint16_t temperature = 0x0402U;
    const uint16_t on_off = 0x0006U;
    for (const bool complete : {false, true}) {
        Gateway gateway;
        gateway.join();
        gateway.step(Setup::kStartDelayMs);
        const auto sent = gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
        hal_zigbee_notify_device_endpoint(sent.correlation_id, kDevice, 1U, &temperature, 1U);
        if (!complete) {
            hal_zigbee_notify_device_endpoint(sent.correlation_id, kDevice, 2U, nullptr, 0U);
        }
        assert(switch_support(gateway) == Support::kUnknown);
        hal_zigbee_notify_interview_result(sent.correlation_id, kDevice, HAL_ZIGBEE_RESULT_SUCCESS);
        gateway.step(10U);
        assert(switch_support(gateway) == (complete ? Support::kNo : Support::kUnknown));
    }

    // Another device gets the address of a lamp: nothing is known about it.
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    gateway.interview(&on_off, 1U);
    assert(switch_support(gateway) == Support::kYes);
    gateway.step(service::DeviceManager::kJoinDedupWindowMs + 1U);
    std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> other = kIeee;
    other[7] = 0x77U;
    hal_zigbee_simulate_device_joined_with_identity(kDevice, other.data());
    gateway.step(1U);
    assert(switch_support(gateway) == Support::kUnknown);
}

// Tuya models with ordinary On/Off must not get Tuya commands.
void tuya_switch(bool has_tuya_cluster, bool can_send) {
    Gateway gateway;
    hal_zigbee_simulate_tuya_dp_failure(!can_send);
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0006U, 0xEF00U};
    gateway.interview(clusters, has_tuya_cluster ? 2U : 1U);
    gateway.identity("_TZ3000_abc", "TS0001");
    gateway.bind(0x0006U);
    gateway.configure(0x0006U, 0x0000U);
    const uint8_t off = 0U;
    gateway.read(0x0006U, 0x0000U, &off, 1U);

    core::CoreCommand command{};
    command.type = core::CoreCommandType::kSetDevicePower;
    command.correlation_id = 4242U;
    command.device_short_addr = kDevice;
    command.desired_power_on = true;
    command.issued_at_ms = gateway.now;
    assert(gateway.runtime.post_command(command) == core::CoreError::kOk);
    (void)gateway.runtime.process_pending();
    (void)gateway.request(has_tuya_cluster && can_send ? HAL_ZIGBEE_TEST_REQUEST_TUYA_DP : HAL_ZIGBEE_TEST_REQUEST_ON_OFF);
    hal_zigbee_simulate_tuya_dp_failure(false);
}

void motion_is_seen_and_ends() {
    Gateway gateway;
    gateway.join();
    gateway.report(0x0406U, 1U);
    assert(gateway.device().occupancy_state == core::CoreOccupancyState::kOccupied);
    gateway.report(0x0406U, 0U);  // told once
    assert(gateway.device().occupancy_state == core::CoreOccupancyState::kOccupied);
    gateway.step(1300U);  // default hold and debounce
    assert(gateway.device().occupancy_state == core::CoreOccupancyState::kNotOccupied);
    gateway.report(0x0406U, 1U);
    gateway.step(300U);
    assert(gateway.device().occupancy_state == core::CoreOccupancyState::kOccupied);
}

void motion_after_a_month() {
    Gateway gateway;
    gateway.join();
    gateway.report(0x0406U, 1U);
    for (unsigned hour = 0; hour < 24U * 26U; ++hour) {
        gateway.step(3600000U);
    }
    gateway.report(0x0406U, 0U);
    gateway.step(1000U);
    assert(gateway.device().occupancy_state == core::CoreOccupancyState::kNotOccupied);
}

void set_up_presence_sensor(Gateway& gateway, hal_zigbee_result_t configured) {
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0406U};
    gateway.interview(clusters, 1U);
    gateway.identity();
    gateway.bind(0x0406U);
    gateway.configure(0x0406U, 0x0000U, configured);
    const uint8_t empty = 0U;
    gateway.read(0x0406U, 0x0000U, &empty, 1U);
}

void quiet_room_is_not_a_silent_sensor() {
    Gateway gateway;
    set_up_presence_sensor(gateway, HAL_ZIGBEE_RESULT_SUCCESS);
    for (unsigned hour = 0; hour < 5U; ++hour) {
        gateway.step(3600000U);
        gateway.report(0x0406U, 0U);  // nothing new
        assert(!gateway.device().stale);
    }
    gateway.step(service::ReportingManager::kDefaultMaxSilenceWindowMs);
    assert(gateway.device().stale);
    gateway.report(0x0406U, 0U);
    assert(!gateway.device().stale);
}

void one_reading_is_no_promise() {
    Gateway gateway;
    set_up_presence_sensor(gateway, HAL_ZIGBEE_RESULT_FAILED);
    gateway.step(service::ReportingManager::kDefaultMaxSilenceWindowMs + 1000U);
    assert(!gateway.device().stale);
}

void returning_sensor_is_not_silent() {
    Gateway gateway;
    set_up_presence_sensor(gateway, HAL_ZIGBEE_RESULT_SUCCESS);
    gateway.step(2U * service::ReportingManager::kDefaultMaxSilenceWindowMs);
    assert(gateway.device().stale);
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0406U};
    gateway.interview(clusters, 1U);
    gateway.identity();
    gateway.bind(0x0406U);
    gateway.configure(0x0406U, 0x0000U);
    gateway.read(0x0406U, 0x0000U, nullptr, 0U);
    gateway.step(1000U);
    assert(!gateway.device().stale);
}

service::DeviceDescriptorStatus names_status(const Gateway& gateway, uint16_t short_addr) {
    service::DevicesApiSnapshot snapshot{};
    assert(gateway.runtime.build_devices_api_snapshot(gateway.now, &snapshot));
    for (const auto& device : snapshot.devices) {
        if (device.short_addr == short_addr) {
            return device.identity_status;
        }
    }
    assert(false);
    return service::DeviceDescriptorStatus::kUnknown;
}

void address_changes_hands() {
    Gateway gateway;
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    const auto old_interview = gateway.request(HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
    const uint16_t clusters[] = {0x0006U};
    hal_zigbee_notify_device_endpoint(old_interview.correlation_id, kDevice, 3U, clusters, 1U);
    std::array<uint8_t, HAL_ZIGBEE_IEEE_ADDR_LEN> other = kIeee;
    other[7] = 0x77U;

    // The first device moves away; the next answer from its old address is late.
    constexpr uint16_t kMoved = 0x3301U;
    hal_zigbee_simulate_device_joined_with_identity(kMoved, kIeee.data());
    gateway.step(1U);
    hal_zigbee_notify_device_endpoint(old_interview.correlation_id, kDevice, 4U, clusters, 1U);
    hal_zigbee_simulate_device_joined_with_identity(kDevice, other.data());
    gateway.step(1U);
    assert(names_status(gateway, kDevice) == service::DeviceDescriptorStatus::kUnknown);

    // Now the other one takes the address of a device that has yet to say so.
    gateway.step(service::DeviceManager::kJoinDedupWindowMs + 1U);
    hal_zigbee_simulate_device_joined_with_identity(kMoved, other.data());
    gateway.step(1U);
    hal_zigbee_simulate_device_joined_with_identity(0x3302U, kIeee.data());
    gateway.step(1U);
    const unsigned before = hal_zigbee_test_last_request(nullptr);
    bool asked = false;
    for (unsigned i = 0; i < 200U && !asked; ++i) {
        gateway.step(1000U);
        hal_zigbee_test_request_t last{};
        asked = hal_zigbee_test_last_request(&last) != before && last.short_addr == kMoved;
    }
    assert(asked);
}

void silent_sensor_is_shown() {
    Gateway gateway;
    gateway.join();
    gateway.runtime.note_periodic_readings(kDevice);
    core::CoreEvent reading{};
    reading.type = core::CoreEventType::kDeviceTelemetryUpdated;
    reading.device_short_addr = kDevice;
    reading.device_id = gateway.runtime.resolve_device_id_for_short_addr(kDevice);
    reading.value_u32 = gateway.now;
    assert(reading.device_id.valid());
    assert(gateway.runtime.post_event(reading));
    gateway.step(service::ReportingManager::kDefaultMaxSilenceWindowMs - 1U);
    assert(!gateway.device().stale);
    gateway.step(1U);
    assert(gateway.device().stale);
}

void own_intervals_are_used() {
    Gateway gateway;
    gateway.join();
    service::ConfigManager::ReportingProfile profile{};
    profile.in_use = true;
    profile.key.device_id = gateway.runtime.resolve_device_id_for_short_addr(kDevice);
    profile.key.endpoint = 3U;
    profile.key.cluster_id = 0x0402U;
    profile.min_interval_seconds = 7U;
    profile.max_interval_seconds = 77U;
    profile.reportable_change = 5U;
    assert(gateway.runtime.config_manager().set_reporting_profile(profile));
    gateway.step(Setup::kStartDelayMs);
    const uint16_t clusters[] = {0x0402U};
    gateway.interview(clusters, 1U);
    gateway.identity();
    gateway.bind(0x0402U);
    const auto sent = gateway.request(HAL_ZIGBEE_TEST_REQUEST_CONFIGURE_REPORTING);
    assert(sent.min_interval_seconds == 7U && sent.max_interval_seconds == 77U && sent.reportable_change == 5U);

    profile.min_interval_seconds = 5000U;
    profile.max_interval_seconds = 60000U;
    assert(gateway.runtime.config_manager().set_reporting_profile(profile));
    gateway.join();
    gateway.step(Setup::kStartDelayMs);
    gateway.interview(clusters, 1U);
    gateway.identity();
    gateway.bind(0x0402U);
    const auto rare = gateway.request(HAL_ZIGBEE_TEST_REQUEST_CONFIGURE_REPORTING);
    assert(rare.min_interval_seconds == 3600U && rare.max_interval_seconds == 3600U);
}

void readings_are_saved_rarely() {
    service::StatePersistenceCoordinator::FlushResult result{};
    core::CoreRegistry registry;
    service::StatePersistenceCoordinator saver(registry);
    using Flush = service::StatePersistenceCoordinator::FlushResult;
    saver.tick(1000U);
    assert(saver.flush_if_needed() == Flush::kNoop);
    saver.note_reading_changed();
    saver.tick(2000U);
    saver.note_reading_changed();
    saver.tick(1999U + saver.kReadingSaveDelayMs);
    assert(saver.flush_if_needed() == Flush::kNoop);
    saver.tick(2000U + saver.kReadingSaveDelayMs);
    result = saver.flush_if_needed();
    assert(result == Flush::kFlushed);
    saver.tick(9000U + 2U * saver.kReadingSaveDelayMs);
    assert(saver.flush_if_needed() == Flush::kNoop);
}

}  // namespace

int main() {
    lamp_is_set_up_and_its_button_is_seen();
    sensor_with_battery();
    sleeping_device_is_asked_when_it_is_heard();
    silence_is_not_a_refusal();
    refusing_device_is_left_alone();
    part_of_an_interview_is_used();
    switch_is_ruled_out_only_by_a_complete_interview();
    silence_has_an_end();
    refused_interview_has_an_end();
    new_device_gets_its_turn();
    tuya_switch(false, true);
    tuya_switch(true, true);
    tuya_switch(true, false);
    motion_after_a_month();
    quiet_room_is_not_a_silent_sensor();
    one_reading_is_no_promise();
    motion_is_seen_and_ends();
    silent_sensor_is_shown();
    returning_sensor_is_not_silent();
    address_changes_hands();
    own_intervals_are_used();
    readings_are_saved_rarely();
    return 0;
}
