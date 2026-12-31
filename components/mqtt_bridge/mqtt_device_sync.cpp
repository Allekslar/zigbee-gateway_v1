/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "mqtt_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace mqtt_bridge {
namespace {

uint32_t monotonic_now_ms() noexcept {
    using clock = std::chrono::steady_clock;
    const auto now = clock::now().time_since_epoch();
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

bool is_active_device(const service::MqttBridgeDeviceSnapshot& device) noexcept {
    return device.short_addr != service::kUnknownShortAddr && device.online;
}

// Identity-keyed lookup (plan S4 MQTT #15): a device is "the same device"
// across syncs iff its DeviceId matches, regardless of short_addr, so a
// short_addr remap is a locator update, not a disappearance+recreation --
// this is what keeps a remap from ever touching a legacy topic again
// after cutover (only the one-time first-sync tombstone sweep below ever
// writes to a legacy topic, and it fires at most once per boot).
const service::MqttBridgeDeviceSnapshot* find_device_by_device_id_hex(
    const service::MqttBridgeDeviceSnapshot* devices,
    const uint16_t count,
    const char* device_id_hex) noexcept {
    if (devices == nullptr || device_id_hex == nullptr || device_id_hex[0] == '\0') {
        return nullptr;
    }
    for (uint16_t i = 0; i < count; ++i) {
        if (devices[i].device_id_hex[0] != '\0' && std::strcmp(devices[i].device_id_hex.data(), device_id_hex) == 0) {
            return &devices[i];
        }
    }
    return nullptr;
}

bool telemetry_fields_equal(
    const service::MqttBridgeDeviceSnapshot& a,
    const service::MqttBridgeDeviceSnapshot& b) noexcept {
    return a.has_temperature == b.has_temperature &&
           a.temperature_centi_c == b.temperature_centi_c &&
           a.occupancy_state == b.occupancy_state &&
           a.contact_state == b.contact_state &&
           a.contact_tamper == b.contact_tamper &&
           a.contact_battery_low == b.contact_battery_low &&
           a.has_battery == b.has_battery &&
           a.battery_percent == b.battery_percent &&
           a.has_battery_voltage == b.has_battery_voltage &&
           a.battery_voltage_mv == b.battery_voltage_mv &&
           a.has_lqi == b.has_lqi &&
           a.lqi == b.lqi &&
           a.has_rssi == b.has_rssi &&
           a.rssi_dbm == b.rssi_dbm &&
           a.stale == b.stale &&
           a.last_report_at_ms == b.last_report_at_ms;
}

bool build_v1_availability_publication(
    const char* gateway_id_hex,
    const char* device_id_hex,
    const uint32_t revision,
    const bool online,
    MqttPublishedMessage* out) noexcept {
    if (out == nullptr) {
        return false;
    }

    if (!topic_v1_device_availability(device_id_hex, out->topic, sizeof(out->topic))) {
        return false;
    }

    std::size_t payload_len = 0U;
    if (!serialize_v1_availability_payload(
            gateway_id_hex, device_id_hex, revision, online, monotonic_now_ms(), out->payload, sizeof(out->payload),
            &payload_len) ||
        payload_len == 0U) {
        return false;
    }

    out->retain = true;
    return true;
}

bool build_v1_state_publication(
    const char* gateway_id_hex,
    const uint32_t revision,
    const service::MqttBridgeDeviceSnapshot& device,
    MqttPublishedMessage* out) noexcept {
    if (out == nullptr) {
        return false;
    }

    if (!topic_v1_device_state(device.device_id_hex.data(), out->topic, sizeof(out->topic))) {
        return false;
    }

    std::size_t payload_len = 0U;
    if (!serialize_v1_state_payload(
            gateway_id_hex,
            device.device_id_hex.data(),
            revision,
            device.power_on,
            monotonic_now_ms(),
            out->payload,
            sizeof(out->payload),
            &payload_len) ||
        payload_len == 0U) {
        return false;
    }

    out->retain = true;
    return true;
}

bool build_v1_telemetry_publication(
    const char* gateway_id_hex,
    const uint32_t revision,
    const service::MqttBridgeDeviceSnapshot& device,
    MqttPublishedMessage* out) noexcept {
    if (out == nullptr) {
        return false;
    }

    if (!topic_v1_device_telemetry(device.device_id_hex.data(), out->topic, sizeof(out->topic))) {
        return false;
    }

    MqttSensorSnapshot snapshot{};
    snapshot.has_temperature = device.has_temperature;
    snapshot.temperature_centi_c = device.temperature_centi_c;
    snapshot.occupancy = device.occupancy_state;
    snapshot.contact_state = device.contact_state;
    snapshot.contact_tamper = device.contact_tamper;
    snapshot.contact_battery_low = device.contact_battery_low;
    snapshot.has_battery_percent = device.has_battery;
    snapshot.battery_percent = device.battery_percent;
    snapshot.has_battery_voltage = device.has_battery_voltage;
    snapshot.battery_voltage_mv = device.battery_voltage_mv;
    snapshot.has_lqi = device.has_lqi;
    snapshot.lqi = device.lqi;
    snapshot.has_rssi = device.has_rssi;
    snapshot.rssi_dbm = device.rssi_dbm;
    snapshot.stale = device.stale;
    snapshot.timestamp_ms = device.last_report_at_ms;

    std::size_t payload_len = 0;
    if (!serialize_v1_sensor_payload(
            gateway_id_hex, device.device_id_hex.data(), revision, snapshot, out->payload, sizeof(out->payload),
            &payload_len) ||
        payload_len == 0U) {
        return false;
    }

    out->retain = true;
    return true;
}

// One-time legacy retained-topic cleanup (plan S4 MQTT #14): an empty
// retained payload clears whatever real content the legacy topic tree
// carried before this firmware's v1 cutover. Takes a legacy topic builder
// by function pointer so the three legacy topics (state/telemetry/
// availability) share one implementation instead of three near-identical
// copies.
bool build_legacy_tombstone_publication(
    bool (*legacy_topic_builder)(uint16_t, char*, std::size_t),
    const uint16_t short_addr,
    MqttPublishedMessage* out) noexcept {
    if (out == nullptr || legacy_topic_builder == nullptr) {
        return false;
    }

    if (!legacy_topic_builder(short_addr, out->topic, sizeof(out->topic))) {
        return false;
    }

    out->payload[0] = '\0';
    out->retain = true;
    return true;
}

}  // namespace

void MqttBridge::add_pending_offline(
    const char* device_id_hex, const service::MqttBridgeSnapshot& snapshot) noexcept {
    if (pending_offline_count_ == service::kServiceMaxDevices) {
        // Only a removed device can give way: a saved one would come back at once.
        const auto saved = [&snapshot](const PendingOffline& entry) {
            return find_device_by_device_id_hex(snapshot.devices.data(), snapshot.device_count, entry.device_id_hex) !=
                   nullptr;
        };
        PendingOffline* const end = pending_offline_ + pending_offline_count_;
        PendingOffline* removed = std::find_if(
            pending_offline_, end, [&saved](const PendingOffline& entry) { return entry.queued && !saved(entry); });
        if (removed == end) {
            removed = std::find_if_not(pending_offline_, end, saved);
        }
        if (removed == end) {
            return;
        }
        *removed = pending_offline_[--pending_offline_count_];
    }
    PendingOffline& entry = pending_offline_[pending_offline_count_++];
    entry = PendingOffline{};
    std::snprintf(entry.device_id_hex, sizeof(entry.device_id_hex), "%s", device_id_hex);
}

std::size_t MqttBridge::sync_snapshot(const service::MqttBridgeSnapshot& snapshot) noexcept {
    if (!started_) {
        return 0U;
    }

    if (!ensure_publication_queue()) {
        return 0U;  // No memory: leave the cache alone, the next pass retries.
    }

    // A device is staged completely or not at all, so what is committed to the
    // cache is exactly what was queued. Devices that do not fit are carried
    // over to the next pass. Messages still queued (a failed publish, or a power
    // command that arrived meanwhile) are kept: the cache already counts them.
    std::size_t staged = pending_publication_count_;
    bool device_overflowed = false;
    const auto enqueue_publication = [&](const MqttPublishedMessage& publication) noexcept {
        if (staged >= pending_publication_capacity_) {
            device_overflowed = true;
            return;
        }
        pending_publications_[staged++] = publication;
    };

    // The legacy sweep covers the devices present at the first sync after
    // start()/reset_sync_cache() (plan #14), over several passes if they do not
    // all fit. Later devices and remaps leave legacy topics alone (#15).
    const bool first_sync = !cache_initialized_;
    const bool legacy_sweep = first_sync || legacy_sweep_incomplete_;
    bool new_device_deferred = false;
    bool deferred = false;
    ensure_gateway_id_hex();

    uint16_t next_count = 0;
    const auto keep = [&](const service::MqttBridgeDeviceSnapshot& device,
                          const bool needs_publish,
                          const DiscoveryEntry& discovery) noexcept {
        sync_discovery_scratch_[next_count] = discovery;
        sync_devices_scratch_[next_count] = device;
        sync_needs_publish_scratch_[next_count] = needs_publish;
        ++next_count;
    };

    for (std::size_t i = 0; i < snapshot.device_count && i < snapshot.devices.size(); ++i) {
        const service::MqttBridgeDeviceSnapshot& current = snapshot.devices[i];
        if (!is_active_device(current)) {
            continue;
        }

        const bool publishable = current.device_id_hex[0] != '\0' && gateway_id_hex_ready_;
        const service::MqttBridgeDeviceSnapshot* previous = nullptr;
        if (!first_sync && current.device_id_hex[0] != '\0') {
            previous = find_device_by_device_id_hex(cached_devices_, cached_device_count_, current.device_id_hex.data());
        }

        const std::size_t cached_index = previous != nullptr ? static_cast<std::size_t>(previous - cached_devices_) : 0U;
        const bool full = previous == nullptr || cached_needs_publish_[cached_index];
        DiscoveryEntry discovery = previous != nullptr ? cached_discovery_[cached_index] : DiscoveryEntry{};
        if (publishable && discovery.work == DiscoveryWork::kNone && (full || discovery_schema_changed(*previous, current))) {
            discovery.work = DiscoveryWork::kPublish;
        }

        const std::size_t staged_before = staged;
        device_overflowed = false;
        MqttPublishedMessage publication{};

        // Devices without an identity cannot be told apart between passes, so
        // they are swept on the first pass only.
        if (legacy_sweep && previous == nullptr && (first_sync || publishable)) {
            discovery.work = DiscoveryWork::kPublishAndSweepLegacy;
            if (build_legacy_tombstone_publication(&topic_device_state, current.short_addr, &publication)) {
                enqueue_publication(publication);
            }
            if (build_legacy_tombstone_publication(&topic_device_telemetry, current.short_addr, &publication)) {
                enqueue_publication(publication);
            }
            if (build_legacy_tombstone_publication(&topic_device_availability, current.short_addr, &publication)) {
                enqueue_publication(publication);
            }
        }

        if (publishable) {
            if (full && build_v1_availability_publication(
                            gateway_id_hex_, current.device_id_hex.data(), snapshot.revision, true, &publication)) {
                enqueue_publication(publication);
            }
            if ((full || previous->power_on != current.power_on) &&
                build_v1_state_publication(gateway_id_hex_, snapshot.revision, current, &publication)) {
                enqueue_publication(publication);
            }
            if ((full || !telemetry_fields_equal(*previous, current)) &&
                build_v1_telemetry_publication(gateway_id_hex_, snapshot.revision, current, &publication)) {
                enqueue_publication(publication);
            }
        }

        if (!device_overflowed) {
            keep(current, !publishable, discovery);
            continue;
        }
        staged = staged_before;
        deferred = true;
        if (previous != nullptr) {
            keep(*previous, cached_needs_publish_[cached_index], discovery);
        } else {
            new_device_deferred = true;
        }
    }

    // Remember devices that disappeared.
    for (uint16_t i = 0; !first_sync && i < cached_device_count_; ++i) {
        const char* id = cached_devices_[i].device_id_hex.data();
        if (id[0] != '\0' &&
            find_device_by_device_id_hex(sync_devices_scratch_, next_count, id) == nullptr) {
            // Listed already if it came and went while deferred.
            bool listed = false;
            for (uint16_t j = 0; j < pending_offline_count_; ++j) {
                if (std::strcmp(pending_offline_[j].device_id_hex, id) == 0) {
                    pending_offline_[j].queued = false;
                    listed = true;
                }
            }
            if (!listed) {
                add_pending_offline(id, snapshot);
            }
        }
    }
    // Saved devices that have been away since before start(): the broker may
    // still hold an "online" from an earlier run.
    for (std::size_t i = 0; i < snapshot.device_count && i < snapshot.devices.size(); ++i) {
        const char* id = snapshot.devices[i].device_id_hex.data();
        const auto same = [id](const PendingOffline& entry) { return std::strcmp(entry.device_id_hex, id) == 0; };
        if (!is_active_device(snapshot.devices[i]) && id[0] != '\0' &&
            std::none_of(pending_offline_, pending_offline_ + pending_offline_count_, same)) {
            add_pending_offline(id, snapshot);
        }
    }
    for (uint16_t i = 0; gateway_id_hex_ready_ && i < pending_offline_count_;) {
        PendingOffline& entry = pending_offline_[i];
        if (find_device_by_device_id_hex(sync_devices_scratch_, next_count, entry.device_id_hex) != nullptr) {
            entry = pending_offline_[--pending_offline_count_];  // Back again.
            continue;
        }
        MqttPublishedMessage availability{};
        if (!entry.queued && build_v1_availability_publication(
                                 gateway_id_hex_, entry.device_id_hex, snapshot.revision, false, &availability)) {
            device_overflowed = false;
            enqueue_publication(availability);
            entry.queued = !device_overflowed;
            deferred = deferred || device_overflowed;
        }
        ++i;
    }

    std::memcpy(cached_devices_, sync_devices_scratch_, sizeof(cached_devices_));
    std::memcpy(cached_needs_publish_, sync_needs_publish_scratch_, sizeof(cached_needs_publish_));
    std::memcpy(cached_discovery_, sync_discovery_scratch_, sizeof(cached_discovery_));
    cached_device_count_ = next_count;
    cache_initialized_ = true;
    legacy_sweep_incomplete_ = legacy_sweep && new_device_deferred;
    synced_since_connect_ = synced_since_connect_ || !deferred;
    pending_publication_count_ = staged;
    return staged;
}

std::size_t MqttBridge::drain_publications(MqttPublishedMessage* out, const std::size_t capacity) noexcept {
    if (out == nullptr || capacity == 0U || pending_publications_ == nullptr || pending_publication_count_ == 0U) {
        return 0U;
    }

    const std::size_t to_copy = std::min(capacity, pending_publication_count_);
    for (std::size_t i = 0; i < to_copy; ++i) {
        out[i] = pending_publications_[i];
    }

    const std::size_t remaining = pending_publication_count_ - to_copy;
    for (std::size_t i = 0; i < remaining; ++i) {
        pending_publications_[i] = pending_publications_[i + to_copy];
    }
    pending_publication_count_ = remaining;

    return to_copy;
}

}  // namespace mqtt_bridge
