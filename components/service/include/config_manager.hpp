/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "device_id.hpp"

namespace service {

class ConfigManager {
public:
    static constexpr uint32_t kCurrentSchemaVersion = 4;
    static constexpr uint32_t kDefaultCommandTimeoutMs = 5000;
    static constexpr uint8_t kDefaultMaxCommandRetries = 1;
    static constexpr uint8_t kMaxCommandRetries = 5;
    static constexpr uint8_t kMinZigbeeChannel = 11;
    static constexpr uint8_t kMaxZigbeeChannel = 26;
    static constexpr std::size_t kMaxReportingProfiles = 16;
    static constexpr std::size_t kReportingDeviceClassCount = 3;

    enum class ReportingDeviceClass : uint8_t {
        kUnknown = 0,
        kTemperature = 1,
        kMotion = 2,
        kContact = 3,
    };

    // Durable key (FD-01): identified by DeviceId, never by short_addr. A
    // profile whose device_id cannot be resolved at write time is rejected
    // (see ServiceRuntime's kUpdateReportingProfile handler); a schema-3
    // profile that predates DeviceId cannot be migrated (ConfigManager has
    // no access to the locator registry) and is quarantined by omission on
    // the one-time schema 3->4 migration -- see docs/architecture/PERSISTENCE.md.
    struct ReportingProfileKey {
        core::DeviceId device_id{};
        uint8_t endpoint{0};
        uint16_t cluster_id{0};
    };

    struct ReportingProfile {
        bool in_use{false};
        ReportingProfileKey key{};
        uint16_t min_interval_seconds{0};
        uint16_t max_interval_seconds{0};
        uint32_t reportable_change{0};
        uint8_t capability_flags{0};
    };

    struct ReportingPolicyDefault {
        bool in_use{false};
        uint16_t cluster_id{0};
        uint16_t min_interval_seconds{0};
        uint16_t max_interval_seconds{0};
        uint32_t reportable_change{0};
        uint8_t capability_flags{0};
        uint32_t occupancy_debounce_ms{0};
        uint32_t occupancy_hold_ms{0};
    };

    enum class LoadStatus : uint8_t {
        kNotLoaded = 0,
        kReady = 1,
        kMigrated = 2,
        kFreshInstall = 3,
        kFailed = 4,
    };

    struct LoadReport {
        LoadStatus status{LoadStatus::kNotLoaded};
        uint32_t from_schema_version{0};
        uint32_t to_schema_version{kCurrentSchemaVersion};
        bool schema_key_missing{false};
        bool schema_repair_persist_failed{false};
    };

    bool load() noexcept;
    bool save() noexcept;
    const LoadReport& load_report() const noexcept;
    bool loaded_ok() const noexcept;
    bool migration_performed() const noexcept;
    uint32_t schema_version() const noexcept;
    bool set_command_timeout_ms(uint32_t timeout_ms) noexcept;
    uint32_t command_timeout_ms() const noexcept;
    bool set_max_command_retries(uint8_t retries) noexcept;
    uint8_t max_command_retries() const noexcept;
    bool set_zigbee_channel(uint8_t channel) noexcept;
    // 0: nobody chose a channel, the network stays where it is.
    uint8_t zigbee_channel() const noexcept;
    bool set_reporting_profile(const ReportingProfile& profile) noexcept;
    bool clear_reporting_profile(const ReportingProfileKey& key) noexcept;
    bool get_reporting_profile(const ReportingProfileKey& key, ReportingProfile* out) const noexcept;
    std::size_t reporting_profile_count() const noexcept;
    bool set_reporting_policy_default(ReportingDeviceClass device_class, const ReportingPolicyDefault& policy) noexcept;
    bool get_reporting_policy_default(ReportingDeviceClass device_class, ReportingPolicyDefault* out) const noexcept;
    bool resolve_reporting_profile(
        const ReportingProfileKey& key,
        ReportingDeviceClass device_class,
        ReportingProfile* out) const noexcept;
    uint32_t motion_occupancy_debounce_ms() const noexcept;
    uint32_t motion_occupancy_hold_ms() const noexcept;
    bool dirty() const noexcept;

private:
    bool migrate_to_current(uint32_t from_version) noexcept;
    void load_current_values() noexcept;
    bool save_reporting_profiles() noexcept;
    void load_reporting_profiles() noexcept;
    static bool profile_key_equal(const ReportingProfileKey& lhs, const ReportingProfileKey& rhs) noexcept;
    int find_profile_index(const ReportingProfileKey& key) const noexcept;
    int find_free_profile_index() const noexcept;
    static bool valid_reporting_device_class(ReportingDeviceClass device_class) noexcept;
    static std::size_t reporting_device_class_index(ReportingDeviceClass device_class) noexcept;
    static ReportingPolicyDefault default_policy_for_class(ReportingDeviceClass device_class) noexcept;

    uint32_t schema_version_{kCurrentSchemaVersion};
    uint32_t command_timeout_ms_{kDefaultCommandTimeoutMs};
    uint8_t max_command_retries_{kDefaultMaxCommandRetries};
    uint8_t zigbee_channel_{0};
    std::array<ReportingProfile, kMaxReportingProfiles> reporting_profiles_{};
    std::array<ReportingPolicyDefault, kReportingDeviceClassCount> reporting_policy_defaults_{};
    bool dirty_{false};
    LoadReport load_report_{};
};

}  // namespace service
