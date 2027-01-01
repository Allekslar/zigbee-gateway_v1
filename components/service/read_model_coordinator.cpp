/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "read_model_coordinator.hpp"

#include <cstring>

namespace service {

namespace {

template <typename T>
bool load_snapshot(const detail::SnapshotStorage<T>& storage, T* out) noexcept {
    if (out == nullptr) {
        return false;
    }
    if (!storage.ready.load(std::memory_order_acquire)) {
        return false;
    }

    for (;;) {
        const uint32_t start_seq = storage.seq.load(std::memory_order_acquire);
        if ((start_seq & 1U) != 0U) {
            continue;
        }

        T snapshot = storage.value;
        const uint32_t end_seq = storage.seq.load(std::memory_order_acquire);
        if (start_seq == end_seq) {
            *out = snapshot;
            return true;
        }
    }
}

template <typename T>
void store_snapshot(detail::SnapshotStorage<T>* storage, const T& value) noexcept {
    if (storage == nullptr) {
        return;
    }

    const uint32_t start_seq = storage->seq.load(std::memory_order_relaxed);
    storage->seq.store(start_seq + 1U, std::memory_order_release);
    storage->value = value;
    storage->seq.store(start_seq + 2U, std::memory_order_release);
    storage->ready.store(true, std::memory_order_release);
}

}  // namespace

ReadModelCoordinator::ReadModelCoordinator(
    core::CoreRegistry& registry, const MatterEndpointRegistry& matter_endpoint_registry) noexcept
    : bridge_snapshot_builder_(registry, matter_endpoint_registry) {}

bool ReadModelCoordinator::publish_devices_api_snapshot(
    const core::CoreState& state,
    const DeviceRuntimeSnapshot& runtime_snapshot,
    const DeviceDescriptorStore& identity_store,
    const DeviceLocatorRegistry& locator_registry) const noexcept {
    DevicesApiSnapshot snapshot{};
    if (!devices_api_snapshot_builder_.build(state, runtime_snapshot, identity_store, locator_registry, &snapshot)) {
        return false;
    }

    store_snapshot(&devices_api_snapshot_, snapshot);
    return true;
}

bool ReadModelCoordinator::build_devices_api_snapshot(DevicesApiSnapshot* out) const noexcept {
    return load_snapshot(devices_api_snapshot_, out);
}

bool ReadModelCoordinator::build_mqtt_bridge_snapshot(MqttBridgeSnapshot* out) const noexcept {
    return load_snapshot(mqtt_bridge_snapshot_, out);
}

bool ReadModelCoordinator::build_matter_bridge_snapshot(MatterBridgeSnapshot* out) const noexcept {
    return load_snapshot(matter_bridge_snapshot_, out);
}

void ReadModelCoordinator::rebuild_network_snapshot() noexcept {
    const uint32_t start_seq = network_api_snapshot_.seq.load(std::memory_order_relaxed);
    network_api_snapshot_.seq.store(start_seq + 1U, std::memory_order_release);
    network_api_snapshot_.revision.store(core_publish_input_.revision, std::memory_order_relaxed);
    network_api_snapshot_.connected.store(core_publish_input_.network_connected, std::memory_order_relaxed);
    network_api_snapshot_.refresh_requests.store(network_publish_input_.refresh_requests, std::memory_order_relaxed);
    network_api_snapshot_.current_backoff_ms.store(
        network_publish_input_.current_backoff_ms,
        std::memory_order_relaxed);
    network_api_snapshot_.mqtt_enabled.store(network_publish_input_.mqtt.enabled, std::memory_order_relaxed);
    network_api_snapshot_.mqtt_connected.store(network_publish_input_.mqtt.connected, std::memory_order_relaxed);
    network_api_snapshot_.mqtt_last_connect_error.store(
        static_cast<uint32_t>(network_publish_input_.mqtt.last_connect_error),
        std::memory_order_relaxed);
    std::memcpy(
        network_api_snapshot_.mqtt_broker_endpoint_summary.data(),
        network_publish_input_.mqtt.broker_endpoint_summary.data(),
        network_api_snapshot_.mqtt_broker_endpoint_summary.size());
    network_api_snapshot_.seq.store(start_seq + 2U, std::memory_order_release);
}

void ReadModelCoordinator::rebuild_config_snapshot() noexcept {
    const uint32_t start_seq = config_api_snapshot_.seq.load(std::memory_order_relaxed);
    config_api_snapshot_.seq.store(start_seq + 1U, std::memory_order_release);
    config_api_snapshot_.revision.store(core_publish_input_.revision, std::memory_order_relaxed);
    config_api_snapshot_.last_command_status.store(core_publish_input_.last_command_status, std::memory_order_relaxed);
    config_api_snapshot_.command_timeout_ms.store(config_publish_input_.command_timeout_ms, std::memory_order_relaxed);
    config_api_snapshot_.max_command_retries.store(
        config_publish_input_.max_command_retries,
        std::memory_order_relaxed);
    config_api_snapshot_.autoconnect_failures.store(
        config_publish_input_.autoconnect_failures,
        std::memory_order_relaxed);
    config_api_snapshot_.zigbee_channel.store(config_publish_input_.zigbee_channel, std::memory_order_relaxed);
    config_api_snapshot_.zigbee_channel_chosen.store(
        config_publish_input_.zigbee_channel_chosen,
        std::memory_order_relaxed);
    config_api_snapshot_.seq.store(start_seq + 2U, std::memory_order_release);
}

void ReadModelCoordinator::refresh_bridge_snapshots() noexcept {
    MqttBridgeSnapshot mqtt_snapshot{};
    const bool mqtt_ok = bridge_snapshot_builder_.build_mqtt_snapshot(&mqtt_snapshot);

    MatterBridgeSnapshot matter_snapshot{};
    const bool matter_ok = bridge_snapshot_builder_.build_matter_snapshot(&matter_snapshot);

    if (mqtt_ok) {
        store_snapshot(&mqtt_bridge_snapshot_, mqtt_snapshot);
    }
    if (matter_ok) {
        store_snapshot(&matter_bridge_snapshot_, matter_snapshot);
    }
}

void ReadModelCoordinator::on_core_state_published(const CorePublishInput& input) noexcept {
    core_publish_input_ = input;
    rebuild_network_snapshot();
    rebuild_config_snapshot();
    refresh_bridge_snapshots();
}

void ReadModelCoordinator::on_runtime_stats_changed(const NetworkPublishInput& input) noexcept {
    network_publish_input_ = input;
    rebuild_network_snapshot();
    rebuild_config_snapshot();
}

void ReadModelCoordinator::on_config_changed(const ConfigPublishInput& input) noexcept {
    config_publish_input_ = input;
    rebuild_config_snapshot();
}

void ReadModelCoordinator::on_mqtt_status_changed(const NetworkApiSnapshot::MqttStatusSnapshot& snapshot) noexcept {
    network_publish_input_.mqtt = snapshot;
    rebuild_network_snapshot();
}

bool ReadModelCoordinator::build_network_api_snapshot(NetworkApiSnapshot* out) const noexcept {
    if (out == nullptr) {
        return false;
    }

    for (;;) {
        const uint32_t start_seq = network_api_snapshot_.seq.load(std::memory_order_acquire);
        if ((start_seq & 1U) != 0U) {
            continue;
        }

        NetworkApiSnapshot snapshot{};
        snapshot.revision = network_api_snapshot_.revision.load(std::memory_order_relaxed);
        snapshot.connected = network_api_snapshot_.connected.load(std::memory_order_relaxed);
        snapshot.refresh_requests = network_api_snapshot_.refresh_requests.load(std::memory_order_relaxed);
        snapshot.current_backoff_ms = network_api_snapshot_.current_backoff_ms.load(std::memory_order_relaxed);
        snapshot.mqtt.enabled = network_api_snapshot_.mqtt_enabled.load(std::memory_order_relaxed);
        snapshot.mqtt.connected = network_api_snapshot_.mqtt_connected.load(std::memory_order_relaxed);
        snapshot.mqtt.last_connect_error = static_cast<NetworkApiSnapshot::MqttConnectionError>(
            network_api_snapshot_.mqtt_last_connect_error.load(std::memory_order_relaxed));
        std::memcpy(
            snapshot.mqtt.broker_endpoint_summary.data(),
            network_api_snapshot_.mqtt_broker_endpoint_summary.data(),
            snapshot.mqtt.broker_endpoint_summary.size());

        const uint32_t end_seq = network_api_snapshot_.seq.load(std::memory_order_acquire);
        if (start_seq == end_seq) {
            *out = snapshot;
            return true;
        }
    }
}

bool ReadModelCoordinator::build_config_api_snapshot(ConfigApiSnapshot* out) const noexcept {
    if (out == nullptr) {
        return false;
    }

    for (;;) {
        const uint32_t start_seq = config_api_snapshot_.seq.load(std::memory_order_acquire);
        if ((start_seq & 1U) != 0U) {
            continue;
        }

        ConfigApiSnapshot snapshot{};
        snapshot.revision = config_api_snapshot_.revision.load(std::memory_order_relaxed);
        snapshot.last_command_status = static_cast<uint8_t>(
            config_api_snapshot_.last_command_status.load(std::memory_order_relaxed));
        snapshot.command_timeout_ms = config_api_snapshot_.command_timeout_ms.load(std::memory_order_relaxed);
        snapshot.max_command_retries = static_cast<uint8_t>(
            config_api_snapshot_.max_command_retries.load(std::memory_order_relaxed));
        snapshot.autoconnect_failures = config_api_snapshot_.autoconnect_failures.load(std::memory_order_relaxed);
        snapshot.zigbee_channel = static_cast<uint8_t>(
            config_api_snapshot_.zigbee_channel.load(std::memory_order_relaxed));
        snapshot.zigbee_channel_chosen = static_cast<uint8_t>(
            config_api_snapshot_.zigbee_channel_chosen.load(std::memory_order_relaxed));

        const uint32_t end_seq = config_api_snapshot_.seq.load(std::memory_order_acquire);
        if (start_seq == end_seq) {
            *out = snapshot;
            return true;
        }
    }
}

}  // namespace service
