/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "core_events.hpp"
#include "core_state.hpp"
#include "config_manager.hpp"

namespace service {

class ReportingManager {
public:
    static constexpr uint8_t kMaxRetryAttempts = 3U;
    static constexpr uint32_t kBaseBackoffMs = 1000U;
    static constexpr uint32_t kMaxBackoffMs = 8000U;
    // Two missed reports: devices are asked for one an hour at least
    // (device_setup_coordinator.cpp).
    static constexpr uint32_t kDefaultMaxSilenceWindowMs = 7500000U;

    enum class State : uint8_t {
        kUnknown = 0,
        kPendingInterview,
        kPendingBind,
        kPendingConfigureReporting,
        kReportingActive,
        kDegraded,
    };

    enum class RetryTarget : uint8_t {
        kNone = 0,
        kBind,
        kConfigureReporting,
    };

    enum class FailureReason : uint8_t {
        kNone = 0,
        kTimeout,
        kNotSupported,
        kNetworkError,
        kUnsupportedAttr,
    };

    struct RuntimeActions {
        bool request_interview{false};
        bool request_bind{false};
        bool request_configure_reporting{false};
        bool mark_degraded{false};
    };

    struct RetryStatus {
        RetryTarget target{RetryTarget::kNone};
        FailureReason reason{FailureReason::kNone};
        uint8_t attempt{0};
        uint32_t next_retry_at_ms{0};
        bool pending{false};
    };

    struct OccupancyPolicy {
        uint32_t debounce_ms{0};
        uint32_t hold_ms{0};
    };

    RuntimeActions handle_event(const core::CoreEvent& event) noexcept;
    RuntimeActions report_operation_failure(
        uint16_t short_addr,
        RetryTarget target,
        FailureReason reason,
        uint32_t now_ms) noexcept;
    RuntimeActions process_timeouts(uint32_t now_ms) noexcept;
    std::size_t collect_stale_candidates(
        uint32_t now_ms,
        uint32_t max_silence_window_ms,
        std::array<uint16_t, core::kMaxDevices>* out_short_addrs) noexcept;
    bool set_stale_pending(uint16_t short_addr, bool pending) noexcept;
    bool get_state(uint16_t short_addr, State* out) const noexcept;
    bool get_retry_status(uint16_t short_addr, RetryStatus* out) const noexcept;
    uint32_t degraded_count() const noexcept;
    bool resolve_profile_for_device(
        const ConfigManager& config,
        const core::DeviceId& device_id,
        uint8_t endpoint,
        uint16_t cluster_id,
        ConfigManager::ReportingProfile* out) const noexcept;
    // The device agreed to report a reading regularly: from now on its silence
    // means something. A single value read during setup does not count.
    void expect_readings(uint16_t short_addr) noexcept;
    // The device has another address now.
    void forget(uint16_t short_addr) noexcept;
    // True when the state changed. When it did not, the event still carries the
    // present state (and the time), so that the device does not look silent.
    bool normalize_occupancy_report(
        uint16_t short_addr,
        bool occupied_raw,
        uint32_t now_ms,
        const OccupancyPolicy& policy,
        core::CoreEvent* out_domain_event) noexcept;
    // A change held back by normalize_occupancy_report() whose time has come: a
    // sensor reports a change once. False when there is none left.
    bool take_due_occupancy(uint32_t now_ms, const OccupancyPolicy& policy, core::CoreEvent* out_domain_event) noexcept;

private:
    struct Entry {
        uint16_t short_addr{core::kUnknownDeviceShortAddr};
        State state{State::kUnknown};
        RetryTarget retry_target{RetryTarget::kNone};
        FailureReason last_failure_reason{FailureReason::kNone};
        uint8_t retry_attempt{0};
        uint32_t next_retry_at_ms{0};
        bool retry_pending{false};
        uint32_t last_report_at_ms{0};
        bool stale_pending{false};
        bool expects_readings{false};
        bool occupancy_valid{false};
        bool occupancy_stable{false};
        bool occupancy_pending_valid{false};
        bool occupancy_pending_target{false};
        uint32_t occupancy_pending_since_ms{0};
        uint32_t occupancy_hold_until_ms{0};
    };

    static bool valid_short_addr(uint16_t short_addr) noexcept;
    static int find_index(const std::array<Entry, core::kMaxDevices>& entries, uint16_t short_addr) noexcept;
    static int find_free_index(const std::array<Entry, core::kMaxDevices>& entries) noexcept;
    static bool is_retryable_reason(FailureReason reason) noexcept;
    static uint32_t compute_backoff_ms(uint8_t attempt) noexcept;
    static bool is_due(uint32_t now_ms, uint32_t deadline_ms) noexcept;
    static ConfigManager::ReportingDeviceClass classify_device_class(uint16_t cluster_id) noexcept;
    static void clear_retry_state(Entry* entry) noexcept;
    static void fill_occupancy_event(const Entry& entry, uint32_t now_ms, core::CoreEvent* out) noexcept;
    static void accept_occupancy(
        Entry& entry, bool occupied, uint32_t now_ms, const OccupancyPolicy& policy, core::CoreEvent* out) noexcept;

    std::array<Entry, core::kMaxDevices> entries_{};
};

}  // namespace service
