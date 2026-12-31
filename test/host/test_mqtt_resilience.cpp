/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "mqtt_bridge.hpp"
#include "mqtt_bridge_test_access.hpp"
#include "mqtt_connect_breaker.hpp"

namespace {

using mqtt_bridge::MqttBridgeTestAccess;
using mqtt_bridge::MqttConnectBreaker;

void trip(MqttConnectBreaker& breaker, const uint32_t now_ms) {
    for (uint32_t i = 0; i < mqtt_bridge::kMqttMaxConsecutiveConnectFailures; ++i) {
        assert(!breaker.suspended());
        breaker.on_disconnected(now_ms);
    }
    assert(breaker.suspended());
    assert(breaker.release_pending());
}

void test_breaker() {
    using namespace mqtt_bridge;
    MqttConnectBreaker breaker;
    // Losing a stable session leaves the full number of attempts.
    breaker.on_start_attempt(0U);
    breaker.on_connected(0U);
    breaker.on_disconnected(kMqttStableSessionMs);
    // Close to the uint32_t wrap: the cooldown must span it.
    const uint32_t t0 = UINT32_MAX - 10U;
    trip(breaker, t0);
    assert(!breaker.resume_due(t0 + kMqttRetryCooldownInitialMs));  // not released yet
    breaker.on_released(t0);
    assert(!breaker.resume_due(t0 + kMqttRetryCooldownInitialMs - 1U));
    uint32_t now = t0 + kMqttRetryCooldownInitialMs;
    assert(breaker.resume_due(now));

    // Every retry gets one attempt, forever, at most the maximum cooldown apart.
    for (int i = 0; i < 10; ++i) {
        breaker.on_resume_attempt();
        breaker.on_start_attempt(now);
        assert(!breaker.suspended());
        breaker.on_disconnected(now);
        assert(breaker.release_pending());
        breaker.on_released(now);
        assert(!breaker.resume_due(now + kMqttRetryCooldownInitialMs));
        now += kMqttRetryCooldownMaxMs;
        assert(breaker.resume_due(now));
    }

    // A stable session restores the initial policy.
    breaker.on_resume_attempt();
    breaker.on_connected(now);
    now += kMqttStableSessionMs;
    breaker.on_disconnected(now);
    trip(breaker, now);
    breaker.on_released(now);
    assert(breaker.resume_due(now + kMqttRetryCooldownInitialMs));

    // A connect racing with the release must not leave it dead.
    MqttConnectBreaker raced;
    trip(raced, 0U);
    raced.on_connected(1U);
    raced.on_released(5U);
    assert(raced.resume_due(5U + kMqttRetryCooldownInitialMs));

    // A broker that accepts and immediately drops is a failing broker.
    MqttConnectBreaker flapping;
    for (uint32_t i = 0; i < kMqttMaxConsecutiveConnectFailures; ++i) {
        assert(!flapping.suspended());
        flapping.on_connected(i * 5000U);
        flapping.on_disconnected(i * 5000U + 100U);
    }
    assert(flapping.suspended());

    // A client that dies without any event is replaced; a live session is not.
    MqttConnectBreaker silent;
    silent.on_start_attempt(1000U);
    silent.check_stalled(1000U + kMqttStallTimeoutMs - 1U);
    assert(!silent.suspended());
    silent.check_stalled(1000U + kMqttStallTimeoutMs);
    assert(silent.suspended());
    MqttConnectBreaker healthy;
    healthy.on_connected(0U);
    healthy.check_stalled(10U * kMqttStallTimeoutMs);
    assert(!healthy.suspended());
}

service::MqttBridgeSnapshot full_house() {
    service::MqttBridgeSnapshot snapshot{};
    snapshot.device_count = service::kServiceMaxDevices;
    for (std::size_t i = 0; i < service::kServiceMaxDevices; ++i) {
        auto& device = snapshot.devices[i];
        device.short_addr = static_cast<uint16_t>(0x1000U + i);
        std::snprintf(device.device_id_hex.data(), device.device_id_hex.size(), "00124b00%08x", static_cast<unsigned>(i));
        device.online = true;
    }
    return snapshot;
}

// Runs sync passes until quiet; returns how often each topic was published.
std::map<std::string, int> settle(mqtt_bridge::MqttBridge& bridge, const service::MqttBridgeSnapshot& snapshot) {
    static mqtt_bridge::MqttPublishedMessage out[mqtt_bridge::kMaxMqttPublicationsPerSync];
    std::map<std::string, int> topics;
    for (int pass = 0; pass < 30; ++pass) {
        if (bridge.sync_snapshot(snapshot) == 0U) {
            return topics;
        }
        const std::size_t count = bridge.drain_publications(out, mqtt_bridge::kMaxMqttPublicationsPerSync);
        for (std::size_t i = 0; i < count; ++i) {
            ++topics[out[i].topic];
        }
    }
    assert(false && "sync never converges");
    return topics;
}

void assert_each_once(const std::map<std::string, int>& topics, const std::size_t expected) {
    assert(topics.size() == expected);
    for (const auto& entry : topics) {
        assert(entry.second == 1);
    }
}

void test_burst_larger_than_queue() {
    static mqtt_bridge::MqttBridge bridge;
    assert(bridge.start());
    MqttBridgeTestAccess::set_gateway_id_hex_for_test(bridge, "0012347788aa");
    service::MqttBridgeSnapshot snapshot = full_house();

    // 3 v1 topics and 3 legacy tombstones per device.
    assert_each_once(settle(bridge, snapshot), service::kServiceMaxDevices * 6U);

    // Reconnect: everything again, but no second legacy sweep.
    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    MqttBridgeTestAccess::handle_transport_connected(bridge);
    assert_each_once(settle(bridge, snapshot), service::kServiceMaxDevices * 3U);

    // All gone at once: more offline messages than the queue holds.
    snapshot.device_count = 0;
    assert_each_once(settle(bridge, snapshot), service::kServiceMaxDevices);
    bridge.stop();
}

void test_change_during_outage_is_published() {
    static mqtt_bridge::MqttBridge bridge;
    assert(bridge.start());
    MqttBridgeTestAccess::set_gateway_id_hex_for_test(bridge, "0012347788aa");
    service::MqttBridgeSnapshot snapshot = full_house();
    snapshot.device_count = 2;
    (void)settle(bridge, snapshot);
    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    snapshot.device_count = 1;
    MqttBridgeTestAccess::handle_transport_connected(bridge);
    // Remaining device in full, removed one offline.
    assert_each_once(settle(bridge, snapshot), 4U);
    bridge.stop();
}

std::size_t count_containing(mqtt_bridge::MqttBridge& bridge, const char* topic, const char* payload) {
    static mqtt_bridge::MqttPublishedMessage out[mqtt_bridge::kMaxMqttPublicationsPerSync];
    const std::size_t count = bridge.drain_publications(out, mqtt_bridge::kMaxMqttPublicationsPerSync);
    std::size_t found = 0U;
    for (std::size_t i = 0; i < count; ++i) {
        found += std::strstr(out[i].topic, topic) != nullptr && std::strstr(out[i].payload, payload) != nullptr;
    }
    return found;
}

void test_failed_publish_is_retried() {
    static mqtt_bridge::MqttBridge bridge;
    assert(bridge.start());
    MqttBridgeTestAccess::set_gateway_id_hex_for_test(bridge, "0012347788aa");
    service::MqttBridgeSnapshot snapshot = full_house();
    snapshot.device_count = 2;

    MqttBridgeTestAccess::set_publish_ok(bridge, false);
    assert(bridge.sync_snapshot(snapshot) == 12U);
    assert(bridge.publish_pending_publications() == 0U);
    MqttBridgeTestAccess::publish_discovery(bridge);
    assert(bridge.sync_snapshot(snapshot) == 12U);  // kept, not duplicated
    MqttBridgeTestAccess::set_publish_ok(bridge, true);
    assert(bridge.publish_pending_publications() == 12U);

    // Discovery: the failed round is made up for, then stays quiet.
    const uint32_t before = MqttBridgeTestAccess::publish_count(bridge);
    MqttBridgeTestAccess::publish_discovery(bridge);
    const uint32_t after = MqttBridgeTestAccess::publish_count(bridge);
    assert(after > before);
    MqttBridgeTestAccess::publish_discovery(bridge);
    assert(MqttBridgeTestAccess::publish_count(bridge) == after);
    bridge.stop();
}

void test_power_command_before_sync_is_published() {
    static mqtt_bridge::MqttBridge bridge;
    assert(bridge.start());
    MqttBridgeTestAccess::set_gateway_id_hex_for_test(bridge, "0012347788aa");
    service::MqttBridgeSnapshot snapshot = full_house();
    snapshot.device_count = 1;
    (void)settle(bridge, snapshot);

    MqttBridgeTestAccess::command_power(bridge, snapshot.devices[0].short_addr, true);
    snapshot.devices[0].power_on = true;
    (void)bridge.sync_snapshot(snapshot);
    assert(count_containing(bridge, "/state", "\"power_on\":true") == 1U);

    // While disconnected: no queue, and the reconnect publishes the state.
    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    MqttBridgeTestAccess::command_power(bridge, snapshot.devices[0].short_addr, false);
    snapshot.devices[0].power_on = false;
    MqttBridgeTestAccess::handle_transport_connected(bridge);
    (void)bridge.sync_snapshot(snapshot);
    assert(count_containing(bridge, "/state", "\"power_on\":false") == 1U);
    bridge.stop();
}

// Every slot in use, one device replaced while offline, and the first offline
// message lost with the connection.
void test_replaced_device_goes_offline_at_capacity() {
    static mqtt_bridge::MqttBridge bridge;
    assert(bridge.start());
    MqttBridgeTestAccess::set_gateway_id_hex_for_test(bridge, "0012347788aa");
    service::MqttBridgeSnapshot snapshot = full_house();
    while (bridge.sync_snapshot(snapshot) != 0U) {
        (void)bridge.publish_pending_publications();
    }
    const std::string removed = snapshot.devices[5].device_id_hex.data();
    std::snprintf(
        snapshot.devices[5].device_id_hex.data(), snapshot.devices[5].device_id_hex.size(), "00124b00000000ff");
    (void)bridge.sync_snapshot(snapshot);
    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    MqttBridgeTestAccess::handle_transport_connected(bridge);

    std::size_t offline = 0U;
    for (int pass = 0; pass < 10; ++pass) {
        (void)bridge.sync_snapshot(snapshot);
        offline += count_containing(bridge, removed.c_str(), "\"online\":false");
    }
    assert(offline == 1U);

    // Accepted by the client, but the connection may have taken it along.
    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    MqttBridgeTestAccess::handle_transport_connected(bridge);
    for (int pass = 0; pass < 10; ++pass) {
        (void)bridge.sync_snapshot(snapshot);
        offline += count_containing(bridge, removed.c_str(), "\"online\":false");
    }
    assert(offline == 2U);
    bridge.stop();
}

// A restarted gateway says that its saved but silent devices are away, once per
// connection, also when every slot is taken.
void test_saved_offline_devices_are_reported() {
    static mqtt_bridge::MqttBridge bridge;
    assert(bridge.start());
    MqttBridgeTestAccess::set_gateway_id_hex_for_test(bridge, "0012347788aa");
    service::MqttBridgeSnapshot snapshot = full_house();
    for (auto& device : snapshot.devices) {
        device.online = false;
        device.short_addr = service::kUnknownShortAddr;
    }
    assert_each_once(settle(bridge, snapshot), service::kServiceMaxDevices);
    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    MqttBridgeTestAccess::handle_transport_connected(bridge);
    assert_each_once(settle(bridge, snapshot), service::kServiceMaxDevices);

    // Another device takes the place of a removed one and is away as well.
    std::snprintf(
        snapshot.devices[5].device_id_hex.data(), snapshot.devices[5].device_id_hex.size(), "00124b00000000ff");
    assert_each_once(settle(bridge, snapshot), 1U);

    // One comes back.
    snapshot.devices[0].online = true;
    snapshot.devices[0].short_addr = 0x1000U;
    (void)bridge.sync_snapshot(snapshot);
    assert(count_containing(bridge, "00124b0000000000/availability", "\"online\":true") == 1U);
    snapshot.devices[0].online = false;
    (void)bridge.sync_snapshot(snapshot);
    assert(count_containing(bridge, "00124b0000000000/availability", "\"online\":false") == 1U);
    bridge.stop();
}

void test_gateway_reports_itself_online_after_connecting() {
    static mqtt_bridge::MqttBridge bridge;
    assert(bridge.start());
    MqttBridgeTestAccess::set_gateway_id_hex_for_test(bridge, "0012347788aa");
    service::MqttBridgeSnapshot snapshot = full_house();
    snapshot.device_count = 1;
    MqttBridgeTestAccess::handle_transport_connected(bridge);

    // Devices first: until then the broker holds what the last session left.
    (void)bridge.sync_snapshot(snapshot);
    MqttBridgeTestAccess::publish_gateway_online(bridge);
    assert(MqttBridgeTestAccess::publish_count(bridge) == 0U);
    (void)bridge.publish_pending_publications();

    const uint32_t before = MqttBridgeTestAccess::publish_count(bridge);
    MqttBridgeTestAccess::set_publish_ok(bridge, false);
    MqttBridgeTestAccess::publish_gateway_online(bridge);
    MqttBridgeTestAccess::set_publish_ok(bridge, true);
    for (int pass = 0; pass < 3; ++pass) {
        MqttBridgeTestAccess::publish_gateway_online(bridge);
        assert(MqttBridgeTestAccess::publish_count(bridge) == before + 1U);
    }
    assert(std::strcmp(MqttBridgeTestAccess::last_topic(bridge), "zigbee-gateway/v1/gateway/state") == 0);
    assert(std::strstr(MqttBridgeTestAccess::last_payload(bridge), "\"online\":true") != nullptr);

    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    MqttBridgeTestAccess::handle_transport_connected(bridge);
    MqttBridgeTestAccess::publish_gateway_online(bridge);
    assert(MqttBridgeTestAccess::publish_count(bridge) == before + 1U);  // not before the devices
    (void)bridge.sync_snapshot(snapshot);
    (void)bridge.publish_pending_publications();
    MqttBridgeTestAccess::publish_gateway_online(bridge);
    assert(std::strcmp(MqttBridgeTestAccess::last_topic(bridge), "zigbee-gateway/v1/gateway/state") == 0);

    // More devices than fit into one pass.
    snapshot = full_house();
    MqttBridgeTestAccess::handle_transport_disconnected(bridge);
    MqttBridgeTestAccess::handle_transport_connected(bridge);
    uint32_t passes = 0U;
    do {
        ++passes;
        (void)bridge.sync_snapshot(snapshot);
        (void)bridge.publish_pending_publications();
        MqttBridgeTestAccess::publish_gateway_online(bridge);
        assert(passes < 30U);
    } while (std::strcmp(MqttBridgeTestAccess::last_topic(bridge), "zigbee-gateway/v1/gateway/state") != 0);
    assert(passes == service::kServiceMaxDevices * 3U / mqtt_bridge::kMaxMqttPublicationsPerSync);
    assert(bridge.sync_snapshot(snapshot) == 0U);  // nothing was left
    bridge.stop();
}

}  // namespace

int main() {
    test_breaker();
    test_burst_larger_than_queue();
    test_change_during_outage_is_published();
    test_failed_publish_is_retried();
    test_power_command_before_sync_is_published();
    test_replaced_device_goes_offline_at_capacity();
    test_saved_offline_devices_are_reported();
    test_gateway_reports_itself_online_after_connecting();
    return 0;
}
