/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <cstddef>
#include <cstdint>

#include "service_runtime_api.hpp"

namespace mqtt_bridge {

constexpr std::size_t kDiscoveryTopicMaxLen = 128U;
constexpr std::size_t kDiscoveryPayloadMaxLen = 1024U;
// Switch, temperature, occupancy, contact, battery. A device is announced one
// entity at a time, so that one message buffer is enough.
constexpr std::size_t kDiscoveryEntityCount = 5U;

// Always retained. An empty payload removes the entity from Home Assistant.
struct HomeAssistantDiscoveryMessage {
    char topic[kDiscoveryTopicMaxLen]{};
    char payload[kDiscoveryPayloadMaxLen]{};
};

// Versioned (plan S4 MQTT #16, #19): unique_id/object_id/device "identifiers"
// are derived from both the device's DeviceId and the canonical FD-17
// GatewayId, and every topic is in the v1 tree. `name` is the name a person
// gave to the device; empty or null if there is none.
//
// False when there is nothing to say about this entity: the device lacks it, is
// offline or has no identity yet, or it is not known yet whether it can be
// switched. A device that is known not to be switchable gets an empty payload
// for its switch, because older firmware announced one for every device.
bool build_homeassistant_discovery_message(
    const char* gateway_id_hex,
    const service::MqttBridgeDeviceSnapshot& device,
    const char* name,
    std::size_t entity,
    HomeAssistantDiscoveryMessage* out) noexcept;

bool discovery_schema_changed(
    const service::MqttBridgeDeviceSnapshot& previous,
    const service::MqttBridgeDeviceSnapshot& current) noexcept;

// One-time legacy cleanup (plan S4 MQTT #14/#17): the retained empty payload
// for one of the discovery topics that were keyed by short address. It is not
// known which of them a device had; clearing one that never existed is harmless.
bool build_legacy_homeassistant_discovery_tombstone(
    uint16_t short_addr, std::size_t entity, HomeAssistantDiscoveryMessage* out) noexcept;

}  // namespace mqtt_bridge
