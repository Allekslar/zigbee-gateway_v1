/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "zigbee_lifecycle_coordinator.hpp"

#include <algorithm>
#include <array>

#include "device_manager.hpp"
#include "hal_zigbee.h"
#include "log_tags.h"
#include "network_policy_manager.hpp"
#include "service_runtime.hpp"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

namespace service {

namespace {

#ifdef ESP_PLATFORM
constexpr const char* kTag = LOG_TAG_SERVICE_RUNTIME;
#define ZLC_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#else
#define ZLC_LOGI(...) ((void)0)
#endif

// One device a second, so that the radio stays free for commands. Those that
// do not answer are asked again after 15 s, 30 s, ... at most 10 minutes.
constexpr uint32_t kSearchStepMs = 1000U;
constexpr uint32_t kFirstSearchPauseMs = 15000U;
constexpr uint32_t kLongestSearchPauseMs = 600000U;

}  // namespace

ZigbeeLifecycleCoordinator::ZigbeeLifecycleCoordinator(
    NetworkPolicyManager& network_policy_manager,
    DeviceManager& device_manager) noexcept
    : device_manager_(&device_manager), network_policy_manager_(&network_policy_manager) {}

void ZigbeeLifecycleCoordinator::set_join_window_cache(bool open, uint16_t seconds_left) noexcept {
    join_window_open_cache_.store(open, std::memory_order_release);
    join_window_seconds_left_cache_.store(open ? static_cast<uint32_t>(seconds_left) : 0U, std::memory_order_release);
}

bool ZigbeeLifecycleCoordinator::get_join_window_status(uint16_t* seconds_left) const noexcept {
    if (seconds_left == nullptr) {
        return false;
    }

    const bool open = join_window_open_cache_.load(std::memory_order_acquire);
    const uint32_t cached_seconds = join_window_seconds_left_cache_.load(std::memory_order_acquire);
    const uint16_t local_seconds_left = cached_seconds > 0xFFFFU ? 0xFFFFU : static_cast<uint16_t>(cached_seconds);
    *seconds_left = open ? local_seconds_left : 0U;
    return open;
}

bool ZigbeeLifecycleCoordinator::request_join_window_open(
    ServiceRuntime& runtime,
    uint16_t duration_seconds,
    uint32_t now_ms) noexcept {
    return network_policy_manager_->request_join_window_open(runtime, duration_seconds, now_ms);
}

void ZigbeeLifecycleCoordinator::process_join_window_policy(ServiceRuntime& runtime, uint32_t now_ms) noexcept {
    network_policy_manager_->process_zigbee_join_window_policy(runtime, now_ms);
    network_policy_manager_->process_zigbee_channel(runtime, now_ms);
}

bool ZigbeeLifecycleCoordinator::handle_join_candidate(
    ServiceRuntime& runtime,
    uint16_t short_addr,
    const core::DeviceId& device_id,
    uint32_t now_ms) noexcept {
    if (short_addr == core::kUnknownDeviceShortAddr || short_addr == 0x0000U) {
        return false;
    }

    if (device_manager_->is_duplicate_join_candidate(short_addr, now_ms)) {
        ZLC_LOGI(
            "Suppress duplicate join candidate short_addr=0x%04x window_ms=%lu",
            static_cast<unsigned>(short_addr),
            static_cast<unsigned long>(DeviceManager::kJoinDedupWindowMs));
        return true;
    }

    // FD-02/Section 7.2: the locator registry is updated first (steps 1-5 of
    // the remap algorithm -- including displacing any other DeviceId that
    // previously owned this short_addr), then one CoreEvent carrying the
    // resolved DeviceId is posted (step 6). When identity is unresolved for
    // this occurrence, the registry is left untouched and the event carries
    // only the locator; Core's legacy fallback (core_reducer.cpp) handles it.
    if (device_id.valid()) {
        uint32_t mapping_revision = 0U;
        (void)runtime.device_locator_registry().remap(device_id, short_addr, &mapping_revision);
    }

    core::CoreEvent event{};
    event.type = core::CoreEventType::kDeviceJoined;
    event.device_id = device_id;
    event.device_short_addr = short_addr;
    if (!runtime.push_event(event)) {
        return false;
    }

    maybe_auto_close_join_window_after_first_join(runtime, short_addr);
    return true;
}

void ZigbeeLifecycleCoordinator::look_for_saved_devices(const ServiceRuntime& runtime, uint32_t now_ms) noexcept {
    if (!hal_zigbee_is_network_formed()) {
        return;
    }
    if (!search_scheduled_) {
        search_scheduled_ = true;
        search_pause_ms_ = kFirstSearchPauseMs;
        next_search_ms_ = now_ms;
    }
    if (static_cast<int32_t>(now_ms - next_search_ms_) < 0) {
        return;
    }

    core::CoreRegistry::SnapshotRef snapshot{};
    if (!runtime.registry_->pin_current(&snapshot) || !snapshot.valid()) {
        return;
    }
    const auto& devices = snapshot.state->devices;
    while (search_index_ < devices.size() &&
           (!devices[search_index_].device_id.valid() || devices[search_index_].online)) {
        ++search_index_;
    }
    core::DeviceId device_id{};
    uint16_t last_short_addr = core::kUnknownDeviceShortAddr;
    if (search_index_ < devices.size()) {
        device_id = devices[search_index_].device_id;
        last_short_addr = devices[search_index_].short_addr;
    }
    runtime.registry_->release_snapshot(&snapshot);

    if (!device_id.valid()) {  // everyone has been asked
        search_index_ = 0U;
        next_search_ms_ = now_ms + search_pause_ms_;
        search_pause_ms_ = std::min(search_pause_ms_ * 2U, kLongestSearchPauseMs);
        return;
    }
    ++search_index_;
    next_search_ms_ = now_ms + kSearchStepMs;
    (void)hal_zigbee_find_device(device_id.bytes().data(), last_short_addr);
}

bool ZigbeeLifecycleCoordinator::handle_device_found(
    ServiceRuntime& runtime, uint16_t short_addr, const core::DeviceId& device_id) noexcept {
    if (!device_id.valid() || short_addr == core::kUnknownDeviceShortAddr || short_addr == 0x0000U) {
        return false;
    }
    // Only a device the gateway still keeps: this is not a way to join.
    core::CoreRegistry::SnapshotRef snapshot{};
    if (!runtime.registry_->pin_current(&snapshot) || !snapshot.valid()) {
        return false;
    }
    const bool waiting = std::any_of(
        snapshot.state->devices.begin(), snapshot.state->devices.end(),
        [&device_id](const core::CoreDeviceRecord& device) {
            return device.device_id == device_id && !device.online;
        });
    runtime.registry_->release_snapshot(&snapshot);
    if (!waiting) {
        return false;
    }

    const DeviceLocatorRemapResult remapped =
        runtime.device_locator_registry().remap(device_id, short_addr, nullptr);
    if (remapped == DeviceLocatorRemapResult::kNoCapacity || remapped == DeviceLocatorRemapResult::kInvalidArgument) {
        return false;
    }
    core::CoreEvent event{};
    event.type = core::CoreEventType::kDeviceJoined;
    event.device_id = device_id;
    event.device_short_addr = short_addr;
    return runtime.push_event(event);  // if the queue is full, the next search finds it again
}

void ZigbeeLifecycleCoordinator::search_again(uint32_t now_ms) noexcept {
    // Never later than planned: one device after another may get lost.
    if (!search_scheduled_ || static_cast<int32_t>(next_search_ms_ - now_ms) > static_cast<int32_t>(kFirstSearchPauseMs)) {
        next_search_ms_ = now_ms + kFirstSearchPauseMs;
    }
    search_scheduled_ = true;
    search_pause_ms_ = kFirstSearchPauseMs;
}

bool ZigbeeLifecycleCoordinator::handle_device_back(ServiceRuntime& runtime, uint16_t short_addr) noexcept {
    // Not checked against the state: the event that takes the device offline
    // may still be in the queue, ahead of this one.
    core::CoreEvent event{};
    event.type = core::CoreEventType::kDeviceJoined;
    event.device_id = runtime.resolve_device_id_for_short_addr(short_addr);
    event.device_short_addr = short_addr;
    return event.device_id.valid() && runtime.push_event(event);  // if the queue is full, the search finds it
}

void ZigbeeLifecycleCoordinator::maybe_auto_close_join_window_after_first_join(
    ServiceRuntime& runtime,
    uint16_t short_addr) noexcept {
#ifndef ESP_PLATFORM
    (void)short_addr;
#endif

    if (network_policy_manager_->join_window_waits()) {
        return;  // a known device that came back during a move, not the awaited one
    }

    uint16_t join_window_seconds_left = 0U;
    if (!get_join_window_status(&join_window_seconds_left)) {
        return;
    }

    if (hal_zigbee_close_network() != HAL_ZIGBEE_STATUS_OK) {
        ZLC_LOGI("Failed to auto-close join window after join short_addr=0x%04x", static_cast<unsigned>(short_addr));
        return;
    }

    network_policy_manager_->on_join_window_force_closed(runtime);

    ZLC_LOGI(
        "Auto-closed join window after first join short_addr=0x%04x seconds_left=%u",
        static_cast<unsigned>(short_addr),
        static_cast<unsigned>(join_window_seconds_left));
}

bool ZigbeeLifecycleCoordinator::handle_remove_device(
    ServiceRuntime& runtime,
    const NetworkRequest& request,
    NetworkResult* result) noexcept {
    if (result == nullptr) {
        return false;
    }

    result->status = NetworkOperationStatus::kOk;

    if (request.device_short_addr == core::kUnknownDeviceShortAddr || request.device_short_addr == 0x0000U) {
        result->status = NetworkOperationStatus::kInvalidArgument;
        return true;
    }

    result->force_remove = request.force_remove;
    result->force_remove_timeout_ms = request.force_remove_timeout_ms;

    // Resolved before the request goes out: a quick answer takes the address away.
    const core::DeviceId device_id = runtime.resolve_device_id_for_short_addr(request.device_short_addr);
    const bool zigbee_ready = runtime.ensure_zigbee_started();
    if (!zigbee_ready && !request.force_remove) {
        result->status = NetworkOperationStatus::kHalFailed;
        return true;
    }

    if (zigbee_ready) {
        const hal_zigbee_status_t remove_status = hal_zigbee_remove_device(request.device_short_addr);
        if (remove_status != HAL_ZIGBEE_STATUS_OK && !request.force_remove) {
            result->status = NetworkOperationStatus::kHalFailed;
            return true;
        }
    }

    if (request.force_remove) {
        const uint32_t deadline_ms = runtime.monotonic_now_ms() + request.force_remove_timeout_ms;
        if (!runtime.device_manager_.schedule_force_remove(request.device_short_addr, deadline_ms)) {
            result->status = NetworkOperationStatus::kNoCapacity;
            return true;
        }
    }

    // Only now: a refused removal must not cost the device its name.
    runtime.device_name_store_.expect_removal(device_id);
    result->device_short_addr = request.device_short_addr;
    return true;
}

std::size_t ZigbeeLifecycleCoordinator::process_force_remove_timeouts(
    ServiceRuntime& runtime,
    uint32_t now_ms) noexcept {
    std::array<uint16_t, DeviceManager::kMaxPendingForceRemove> expired_short_addrs{};
    const std::size_t expired_count = runtime.device_manager_.collect_expired_force_remove(now_ms, &expired_short_addrs);

    std::size_t queued = 0;
    for (std::size_t i = 0; i < expired_count; ++i) {
        const uint16_t short_addr = expired_short_addrs[i];
        core::CoreEvent fallback_event{};
        fallback_event.type = core::CoreEventType::kDeviceLeft;
        // Without the identity the reducer would not find the device.
        fallback_event.device_id = runtime.resolve_device_id_for_short_addr(short_addr);
        fallback_event.device_short_addr = short_addr;
        if (runtime.push_event(fallback_event)) {
            ++queued;
            (void)runtime.device_locator_registry().mark_offline(fallback_event.device_id);
            ZLC_LOGI(
                "Force-remove timeout reached, posted fallback kDeviceLeft short_addr=0x%04x",
                static_cast<unsigned>(short_addr));
        } else {
            runtime.note_dropped_event();
            ZLC_LOGI(
                "Force-remove timeout reached but queue full, short_addr=0x%04x",
                static_cast<unsigned>(short_addr));
        }
    }

    return queued;
}

}  // namespace service
