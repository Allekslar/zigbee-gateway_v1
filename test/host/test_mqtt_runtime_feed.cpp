/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdint>
#include <cstring>

#include "core_events.hpp"
#include "core_registry.hpp"
#include "device_id.hpp"
#include "effect_executor.hpp"
#include "hal_zigbee_test.h"
#include "mqtt_bridge.hpp"
#include "mqtt_bridge_test_access.hpp"
#include "service_runtime.hpp"

namespace {

bool has_topic(const mqtt_bridge::MqttPublishedMessage* messages, std::size_t count, const char* topic) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(messages[i].topic, topic) == 0) {
            return true;
        }
    }
    return false;
}

const mqtt_bridge::MqttPublishedMessage* find_topic(
    const mqtt_bridge::MqttPublishedMessage* messages, std::size_t count, const char* topic) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(messages[i].topic, topic) == 0) {
            return &messages[i];
        }
    }
    return nullptr;
}

// Name and switch reach Home Assistant from the runtime.
void test_discovery_follows_the_runtime() {
    using Access = mqtt_bridge::MqttBridgeTestAccess;
    constexpr const char* kId = "00124b0001aa2201";
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    mqtt_bridge::MqttBridge bridge;
    bridge.attach_runtime(&runtime);
    assert(bridge.start());

    const auto pass = [&]() {
        const uint32_t before = Access::publish_count(bridge);
        (void)bridge.sync_runtime_snapshot();
        return Access::publish_count(bridge) - before;
    };
    const auto interview = [&](const uint16_t cluster, const uint32_t now_ms) {
        hal_zigbee_test_request_t sent{};
        (void)runtime.tick(now_ms);
        (void)hal_zigbee_test_last_request(&sent);
        assert(sent.kind == HAL_ZIGBEE_TEST_REQUEST_INTERVIEW);
        hal_zigbee_notify_device_endpoint(sent.correlation_id, 0x2201U, 1U, &cluster, 1U);
        hal_zigbee_notify_interview_result(sent.correlation_id, 0x2201U, HAL_ZIGBEE_RESULT_SUCCESS);
        (void)runtime.process_pending();
    };
    const uint8_t ieee[HAL_ZIGBEE_IEEE_ADDR_LEN] = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x22, 0x01};
    hal_zigbee_simulate_device_joined_with_identity(0x2201U, ieee);
    (void)runtime.process_pending();
    (void)runtime.tick(1000U);

    // Nothing is known about it yet: only the five old entities are cleared.
    assert(pass() == 5U);
    assert(pass() == 0U);

    // A sensor: a switch from older firmware goes away.
    interview(0x0402U, 1000U + service::DeviceSetupCoordinator::kStartDelayMs);
    assert(pass() == 1U);
    assert(std::strstr(Access::last_topic(bridge), "homeassistant/switch/") != nullptr);
    assert(Access::last_payload(bridge)[0] == '\0');
    assert(pass() == 0U);

    // It joins again and turns out to be a lamp.
    hal_zigbee_simulate_device_left(0x2201U);
    (void)runtime.process_pending();
    (void)pass();
    hal_zigbee_simulate_device_joined_with_identity(0x2201U, ieee);
    (void)runtime.process_pending();
    (void)runtime.tick(100000U);
    assert(pass() == 0U);
    interview(0x0006U, 100000U + service::DeviceSetupCoordinator::kStartDelayMs);
    assert(pass() == 1U);
    assert(std::strstr(Access::last_payload(bridge), "\"name\":\"Zigbee device aa2201\"") != nullptr);

    // A new name is announced without any other change, once.
    assert(runtime.set_device_name(kId, "Лампа") == service::DeviceNameResult::kSaved);
    Access::set_publish_ok(bridge, false);
    assert(pass() == 0U);
    Access::set_publish_ok(bridge, true);
    assert(pass() == 1U);
    assert(std::strstr(Access::last_payload(bridge), "\"name\":\"Лампа\"") != nullptr);
    assert(pass() == 0U);
    bridge.stop();
}

}  // namespace

int main() {
    test_discovery_follows_the_runtime();

    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);

    mqtt_bridge::MqttBridge bridge;
    bridge.attach_runtime(&runtime);
    assert(bridge.start());

    core::DeviceId device_id{};
    assert(core::DeviceId::parse("00124b0001aa2201", 16, &device_id));

    core::CoreEvent joined{};
    joined.type = core::CoreEventType::kDeviceJoined;
    joined.device_id = device_id;
    joined.device_short_addr = 0x2201U;
    assert(runtime.post_event(joined));
    assert(runtime.process_pending() == 1U);

    // First sync after start(): the resolved-identity device gets 3 v1
    // publications (availability/state/telemetry) AND, once per boot, 3
    // legacy retained-empty-payload tombstones for the same device's
    // legacy short_addr topics (plan S4 MQTT #14).
    assert(bridge.sync_runtime_snapshot() == 6U);
    mqtt_bridge::MqttPublishedMessage out[mqtt_bridge::kMaxMqttPublicationsPerSync]{};
    std::size_t drained = bridge.drain_publications(out, mqtt_bridge::kMaxMqttPublicationsPerSync);
    assert(drained == 6U);

    assert(has_topic(out, drained, "zigbee-gateway/v1/devices/00124b0001aa2201/availability"));
    assert(has_topic(out, drained, "zigbee-gateway/v1/devices/00124b0001aa2201/state"));
    assert(has_topic(out, drained, "zigbee-gateway/v1/devices/00124b0001aa2201/telemetry"));

    const mqtt_bridge::MqttPublishedMessage* v1_availability =
        find_topic(out, drained, "zigbee-gateway/v1/devices/00124b0001aa2201/availability");
    assert(v1_availability != nullptr);
    assert(std::strstr(v1_availability->payload, "\"schema_version\":1") != nullptr);
    assert(std::strstr(v1_availability->payload, "\"online\":true") != nullptr);

    // Legacy topics carry only the one-time empty tombstone -- never real
    // content -- after cutover.
    assert(has_topic(out, drained, "zigbee-gateway/devices/8705/availability"));
    assert(has_topic(out, drained, "zigbee-gateway/devices/8705/state"));
    assert(has_topic(out, drained, "zigbee-gateway/devices/8705/telemetry"));
    const mqtt_bridge::MqttPublishedMessage* legacy_availability =
        find_topic(out, drained, "zigbee-gateway/devices/8705/availability");
    assert(legacy_availability != nullptr);
    assert(legacy_availability->payload[0] == '\0');

    // Second sync: no change, and the one-time tombstone sweep never fires
    // again.
    assert(bridge.sync_runtime_snapshot() == 0U);

    core::CoreEvent left{};
    left.type = core::CoreEventType::kDeviceLeft;
    left.device_id = device_id;
    left.device_short_addr = 0x2201U;
    assert(runtime.post_event(left));
    assert(runtime.process_pending() == 1U);

    // Device gone: only the v1 availability:false publication -- no
    // legacy topic is ever touched again (plan S4 MQTT #15).
    assert(bridge.sync_runtime_snapshot() == 1U);
    drained = bridge.drain_publications(out, mqtt_bridge::kMaxMqttPublicationsPerSync);
    assert(drained == 1U);
    assert(std::strcmp(out[0].topic, "zigbee-gateway/v1/devices/00124b0001aa2201/availability") == 0);
    assert(std::strstr(out[0].payload, "\"online\":false") != nullptr);

    bridge.stop();
    return 0;
}
