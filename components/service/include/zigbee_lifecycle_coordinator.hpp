/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "device_id.hpp"

namespace service {

class DeviceManager;
class NetworkPolicyManager;
struct NetworkRequest;
struct NetworkResult;
class ServiceRuntime;

class ZigbeeLifecycleCoordinator {
public:
    ZigbeeLifecycleCoordinator(NetworkPolicyManager& network_policy_manager, DeviceManager& device_manager) noexcept;

    void set_join_window_cache(bool open, uint16_t seconds_left) noexcept;
    bool get_join_window_status(uint16_t* seconds_left) const noexcept;
    bool request_join_window_open(ServiceRuntime& runtime, uint16_t duration_seconds, uint32_t now_ms) noexcept;
    void process_join_window_policy(ServiceRuntime& runtime, uint32_t now_ms) noexcept;
    bool handle_join_candidate(
        ServiceRuntime& runtime,
        uint16_t short_addr,
        const core::DeviceId& device_id,
        uint32_t now_ms) noexcept;
    // After a restart the saved devices have no address until they are heard
    // from. Asks them one at a time, more and more rarely, until each answers.
    void look_for_saved_devices(const ServiceRuntime& runtime, uint32_t now_ms) noexcept;
    bool handle_device_found(ServiceRuntime& runtime, uint16_t short_addr, const core::DeviceId& device_id) noexcept;
    // A device was lost a moment ago: look for it soon, however long the pause has grown.
    void search_again(uint32_t now_ms) noexcept;
    // A lost device was heard at the address it had.
    bool handle_device_back(ServiceRuntime& runtime, uint16_t short_addr) noexcept;
    void maybe_auto_close_join_window_after_first_join(ServiceRuntime& runtime, uint16_t short_addr) noexcept;
    bool handle_remove_device(ServiceRuntime& runtime, const NetworkRequest& request, NetworkResult* result) noexcept;
    std::size_t process_force_remove_timeouts(ServiceRuntime& runtime, uint32_t now_ms) noexcept;

private:
    DeviceManager* device_manager_{nullptr};
    NetworkPolicyManager* network_policy_manager_{nullptr};
    std::atomic<bool> join_window_open_cache_{false};
    std::atomic<uint32_t> join_window_seconds_left_cache_{0};
    // Used by the runtime task only.
    bool search_scheduled_{false};
    uint32_t next_search_ms_{0};
    uint32_t search_pause_ms_{0};
    std::size_t search_index_{0};
};

}  // namespace service
