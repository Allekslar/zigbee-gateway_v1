/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "mqtt_discovery.hpp"

#include <cstdio>
#include <cstring>

#include "json_text.hpp"
#include "mqtt_topics_v1.hpp"

namespace mqtt_bridge {
namespace {

constexpr const char* kDiscoveryPrefix = "homeassistant";
constexpr const char* kNodeId = "zigbee_gateway";
constexpr const char* kOnlineTemplate = "{{ 'online' if value_json.online else 'offline' }}";
constexpr std::size_t kSwitchEntity = 0U;

struct Entity {
    const char* component;
    const char* suffix;
    const char* name;  // JSON; Home Assistant puts the device name before it
    const char* value_template;
    const char* properties;
};

constexpr Entity kEntities[kDiscoveryEntityCount] = {
    // The switch is the device itself and has just its name.
    {"switch", "power", "null", "{{ 'ON' if value_json.power_on else 'OFF' }}",
     R"("payload_on":"{\"power_on\":true}","payload_off":"{\"power_on\":false}","state_on":"ON","state_off":"OFF")"},
    {"sensor", "temperature", "\"Temperature\"", "{{ value_json.temperature_c }}",
     R"("unit_of_measurement":"°C","device_class":"temperature","state_class":"measurement")"},
    {"binary_sensor", "occupancy", "\"Occupancy\"", "{{ value_json.occupancy }}",
     R"("payload_on":"occupied","payload_off":"not_occupied","device_class":"occupancy")"},
    {"binary_sensor", "contact", "\"Contact\"", "{{ value_json.contact.state }}",
     R"("payload_on":"open","payload_off":"closed","device_class":"door")"},
    {"sensor", "battery", "\"Battery\"", "{{ value_json.battery.percent }}",
     R"("unit_of_measurement":"%","device_class":"battery","state_class":"measurement")"},
};

bool fits(const int written, const std::size_t out_size) noexcept {
    return written > 0 && static_cast<std::size_t>(written) < out_size;
}

bool build_discovery_topic(const Entity& entity, const char* object_id, char* out, const std::size_t out_size) noexcept {
    return fits(
        std::snprintf(out, out_size, "%s/%s/%s/%s/config", kDiscoveryPrefix, entity.component, kNodeId, object_id),
        out_size);
}

bool device_has(const service::MqttBridgeDeviceSnapshot& device, const std::size_t entity) noexcept {
    switch (entity) {
        case kSwitchEntity:
            return device.switch_support != service::DeviceSwitchSupport::kUnknown;
        case 1U:
            return device.has_temperature;
        case 2U:
            return device.occupancy_state != service::DeviceOccupancyState::kUnknown;
        case 3U:
            return device.contact_state != service::DeviceContactState::kUnknown;
        case 4U:
            return device.has_battery;
        default:
            return false;
    }
}

}  // namespace

bool build_homeassistant_discovery_message(
    const char* gateway_id_hex,
    const service::MqttBridgeDeviceSnapshot& device,
    const char* name,
    const std::size_t entity,
    HomeAssistantDiscoveryMessage* out) noexcept {
    const char* id = device.device_id_hex.data();
    if (out == nullptr || gateway_id_hex == nullptr || device.short_addr == service::kUnknownShortAddr ||
        !device.online || std::strlen(id) != kV1DeviceIdHexLength || !device_has(device, entity)) {
        return false;
    }
    const Entity& info = kEntities[entity];

    char object_id[64]{};
    if (!fits(
            std::snprintf(object_id, sizeof(object_id), "zgw_%s_%s_%s", gateway_id_hex, id, info.suffix),
            sizeof(object_id)) ||
        !build_discovery_topic(info, object_id, out->topic, sizeof(out->topic))) {
        return false;
    }
    if (entity == kSwitchEntity && device.switch_support == service::DeviceSwitchSupport::kNo) {
        out->payload[0] = '\0';
        return true;
    }

    char device_name[2U * service::kDeviceNameMaxBytes + 1U]{};  // quotes and backslashes take two bytes
    if (name != nullptr && name[0] != '\0') {
        common::escape_json_text(name, device_name, sizeof(device_name));
    } else {
        (void)std::snprintf(device_name, sizeof(device_name), "Zigbee device %s", id + kV1DeviceIdHexLength - 6U);
    }

    char state_topic[kV1TopicMaxLen]{};
    char availability_topic[kV1TopicMaxLen]{};
    char command[kV1TopicMaxLen + 32U]{};
    if (!(entity == kSwitchEntity ? topic_v1_device_state(id, state_topic, sizeof(state_topic))
                                  : topic_v1_device_telemetry(id, state_topic, sizeof(state_topic))) ||
        !topic_v1_device_availability(id, availability_topic, sizeof(availability_topic))) {
        return false;
    }
    if (entity == kSwitchEntity) {
        char topic[kV1TopicMaxLen]{};
        if (!topic_v1_device_power_set(id, topic, sizeof(topic)) ||
            !fits(std::snprintf(command, sizeof(command), "\"command_topic\":\"%s\",", topic), sizeof(command))) {
            return false;
        }
    }

    return fits(
        std::snprintf(
            out->payload,
            sizeof(out->payload),
            "{\"name\":%s,\"unique_id\":\"%s\",%s\"state_topic\":\"%s\",\"value_template\":\"%s\",%s,"
            "\"availability\":[{\"topic\":\"%s\",\"value_template\":\"%s\"},{\"topic\":\"%s\",\"value_template\":\"%s\"}],"
            "\"availability_mode\":\"all\","
            "\"device\":{\"identifiers\":[\"zgw_%s_%s\"],\"name\":\"%s\"}}",
            info.name,
            object_id,
            command,
            state_topic,
            info.value_template,
            info.properties,
            topic_v1_gateway_state(),
            kOnlineTemplate,
            availability_topic,
            kOnlineTemplate,
            gateway_id_hex,
            id,
            device_name),
        sizeof(out->payload));
}

bool discovery_schema_changed(
    const service::MqttBridgeDeviceSnapshot& previous,
    const service::MqttBridgeDeviceSnapshot& current) noexcept {
    if (device_has(current, kSwitchEntity) && previous.switch_support != current.switch_support) {
        return true;
    }
    for (std::size_t entity = kSwitchEntity + 1U; entity < kDiscoveryEntityCount; ++entity) {
        if (device_has(previous, entity) != device_has(current, entity)) {
            return true;
        }
    }
    return false;
}

bool build_legacy_homeassistant_discovery_tombstone(
    const uint16_t short_addr, const std::size_t entity, HomeAssistantDiscoveryMessage* out) noexcept {
    if (out == nullptr || entity >= kDiscoveryEntityCount || short_addr == service::kUnknownShortAddr) {
        return false;
    }
    char object_id[48]{};
    out->payload[0] = '\0';
    return fits(
               std::snprintf(
                   object_id, sizeof(object_id), "zgw_%u_%s", static_cast<unsigned>(short_addr),
                   kEntities[entity].suffix),
               sizeof(object_id)) &&
           build_discovery_topic(kEntities[entity], object_id, out->topic, sizeof(out->topic));
}

}  // namespace mqtt_bridge
