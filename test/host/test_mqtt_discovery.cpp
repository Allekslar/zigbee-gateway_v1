/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "mqtt_discovery.hpp"

namespace {

using mqtt_bridge::build_homeassistant_discovery_message;
using mqtt_bridge::HomeAssistantDiscoveryMessage;
using mqtt_bridge::kDiscoveryEntityCount;
using service::DeviceSwitchSupport;

constexpr const char* kGatewayIdHex = "0012347788aa";
constexpr const char* kDeviceIdHex = "00124b0001aa2201";

service::MqttBridgeDeviceSnapshot device_with_everything() {
    service::MqttBridgeDeviceSnapshot device{};
    device.short_addr = 3105U;
    std::snprintf(device.device_id_hex.data(), device.device_id_hex.size(), "%s", kDeviceIdHex);
    device.online = true;
    device.switch_support = DeviceSwitchSupport::kYes;
    device.has_temperature = true;
    device.occupancy_state = service::DeviceOccupancyState::kOccupied;
    device.contact_state = service::DeviceContactState::kClosed;
    device.has_battery = true;
    return device;
}

HomeAssistantDiscoveryMessage build(
    const service::MqttBridgeDeviceSnapshot& device, const char* name, const std::size_t entity) {
    HomeAssistantDiscoveryMessage message{};
    assert(build_homeassistant_discovery_message(kGatewayIdHex, device, name, entity, &message));
    return message;
}

bool has(const HomeAssistantDiscoveryMessage& message, const char* text) {
    return std::strstr(message.payload, text) != nullptr;
}

void test_entities() {
    struct Expected {
        const char* topic;
        const char* name;
        const char* state_topic;
        const char* property;
    };
    const Expected expected[kDiscoveryEntityCount] = {
        {"homeassistant/switch/zigbee_gateway/zgw_0012347788aa_00124b0001aa2201_power/config", "{\"name\":null,",
         "\"state_topic\":\"zigbee-gateway/v1/devices/00124b0001aa2201/state\"",
         "\"command_topic\":\"zigbee-gateway/v1/devices/00124b0001aa2201/power/set\","
         "\"state_topic\""},
        {"homeassistant/sensor/zigbee_gateway/zgw_0012347788aa_00124b0001aa2201_temperature/config",
         "{\"name\":\"Temperature\",", "\"state_topic\":\"zigbee-gateway/v1/devices/00124b0001aa2201/telemetry\"",
         "\"device_class\":\"temperature\""},
        {"homeassistant/binary_sensor/zigbee_gateway/zgw_0012347788aa_00124b0001aa2201_occupancy/config",
         "{\"name\":\"Occupancy\",", "/telemetry\"", "\"payload_on\":\"occupied\""},
        {"homeassistant/binary_sensor/zigbee_gateway/zgw_0012347788aa_00124b0001aa2201_contact/config",
         "{\"name\":\"Contact\",", "/telemetry\"", "\"device_class\":\"door\""},
        {"homeassistant/sensor/zigbee_gateway/zgw_0012347788aa_00124b0001aa2201_battery/config",
         "{\"name\":\"Battery\",", "/telemetry\"", "\"unit_of_measurement\":\"%\""},
    };
    const auto device = device_with_everything();
    for (std::size_t entity = 0; entity < kDiscoveryEntityCount; ++entity) {
        const auto message = build(device, "Лампа", entity);
        assert(std::strcmp(message.topic, expected[entity].topic) == 0);
        assert(has(message, expected[entity].name));
        assert(has(message, expected[entity].state_topic));
        assert(has(message, expected[entity].property));
        assert(has(message, "\"device\":{\"identifiers\":[\"zgw_0012347788aa_00124b0001aa2201\"],\"name\":\"Лампа\"}}"));
        // Both the gateway and the device have to be there. The payloads are
        // JSON, so Home Assistant needs a template.
        assert(has(
            message,
            "\"availability\":[{\"topic\":\"zigbee-gateway/v1/gateway/state\",\"value_template\":"
            "\"{{ 'online' if value_json.online else 'offline' }}\"},"
            "{\"topic\":\"zigbee-gateway/v1/devices/00124b0001aa2201/availability\",\"value_template\":"
            "\"{{ 'online' if value_json.online else 'offline' }}\"}],\"availability_mode\":\"all\""));
    }
    assert(has(build(device, "x", 0U), "\"payload_on\":\"{\\\"power_on\\\":true}\""));
}

void test_names() {
    const auto device = device_with_everything();
    assert(has(build(device, "", 1U), "\"name\":\"Zigbee device aa2201\"}"));
    assert(has(build(device, nullptr, 1U), "\"name\":\"Zigbee device aa2201\"}"));
    assert(has(build(device, "Кухня \"A\\B\"", 1U), "\"name\":\"Кухня \\\"A\\\\B\\\"\"}"));

    // The longest name in its longest form fits every message.
    const std::string longest(service::kDeviceNameMaxBytes, '"');
    std::string escaped;
    for (std::size_t i = 0; i < longest.size(); ++i) {
        escaped += "\\\"";
    }
    for (std::size_t entity = 0; entity < kDiscoveryEntityCount; ++entity) {
        assert(has(build(device, longest.c_str(), entity), ("\"name\":\"" + escaped + "\"}}").c_str()));
    }
}

void test_switch_only_where_it_works() {
    HomeAssistantDiscoveryMessage message{};
    auto device = device_with_everything();
    device.switch_support = DeviceSwitchSupport::kUnknown;
    assert(!build_homeassistant_discovery_message(kGatewayIdHex, device, "x", 0U, &message));
    device.switch_support = DeviceSwitchSupport::kNo;
    message = build(device, "x", 0U);
    assert(message.payload[0] == '\0');
    assert(std::strstr(message.topic, "homeassistant/switch/") == message.topic);
}

void test_nothing_to_say() {
    HomeAssistantDiscoveryMessage message{};
    const auto device = device_with_everything();
    const auto refused = [&message](const char* gateway, const service::MqttBridgeDeviceSnapshot& changed) {
        for (std::size_t entity = 0; entity < kDiscoveryEntityCount; ++entity) {
            if (build_homeassistant_discovery_message(gateway, changed, "x", entity, &message)) {
                return false;
            }
        }
        return true;
    };
    assert(!refused(kGatewayIdHex, device));
    assert(refused(nullptr, device));
    auto changed = device;
    changed.device_id_hex[0] = '\0';
    assert(refused(kGatewayIdHex, changed));
    changed = device;
    changed.online = false;
    assert(refused(kGatewayIdHex, changed));
    changed = device;
    changed.short_addr = service::kUnknownShortAddr;
    assert(refused(kGatewayIdHex, changed));
    changed = service::MqttBridgeDeviceSnapshot{};
    changed.short_addr = 3105U;
    changed.online = true;
    changed.device_id_hex = device.device_id_hex;
    assert(refused(kGatewayIdHex, changed));
    assert(!build_homeassistant_discovery_message(kGatewayIdHex, device, "x", kDiscoveryEntityCount, &message));
}

void test_schema_changes() {
    const auto device = device_with_everything();
    assert(!mqtt_bridge::discovery_schema_changed(device, device));
    auto changed = device;
    changed.has_temperature = false;
    assert(mqtt_bridge::discovery_schema_changed(device, changed));
    changed = device;
    changed.switch_support = DeviceSwitchSupport::kNo;
    assert(mqtt_bridge::discovery_schema_changed(device, changed));
    // Not known (again) is no news, learning it is.
    changed.switch_support = DeviceSwitchSupport::kUnknown;
    assert(!mqtt_bridge::discovery_schema_changed(device, changed));
    assert(mqtt_bridge::discovery_schema_changed(changed, device));
}

// Legacy discovery tombstones (plan S4 MQTT #14/#17).
void test_legacy_tombstones() {
    const char* const topics[kDiscoveryEntityCount] = {
        "homeassistant/switch/zigbee_gateway/zgw_3105_power/config",
        "homeassistant/sensor/zigbee_gateway/zgw_3105_temperature/config",
        "homeassistant/binary_sensor/zigbee_gateway/zgw_3105_occupancy/config",
        "homeassistant/binary_sensor/zigbee_gateway/zgw_3105_contact/config",
        "homeassistant/sensor/zigbee_gateway/zgw_3105_battery/config",
    };
    HomeAssistantDiscoveryMessage message{};
    for (std::size_t entity = 0; entity < kDiscoveryEntityCount; ++entity) {
        message.payload[0] = 'x';
        assert(mqtt_bridge::build_legacy_homeassistant_discovery_tombstone(3105U, entity, &message));
        assert(std::strcmp(message.topic, topics[entity]) == 0);
        assert(message.payload[0] == '\0');
    }
    assert(!mqtt_bridge::build_legacy_homeassistant_discovery_tombstone(3105U, kDiscoveryEntityCount, &message));
    assert(!mqtt_bridge::build_legacy_homeassistant_discovery_tombstone(service::kUnknownShortAddr, 0U, &message));
}

}  // namespace

int main() {
    test_entities();
    test_names();
    test_switch_only_where_it_works();
    test_nothing_to_say();
    test_schema_changes();
    test_legacy_tombstones();
    return 0;
}
