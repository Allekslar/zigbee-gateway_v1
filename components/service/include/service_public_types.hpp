/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <cstddef>
#include <cstdint>

namespace service {

inline constexpr std::size_t kServiceMaxDevices = 64U;
inline constexpr uint32_t kNoCorrelationId = 0U;
inline constexpr uint16_t kUnknownShortAddr = 0xFFFFU;

// Names people give their devices (device_name_store.hpp). 64 bytes hold 32
// letters of Cyrillic or Greek, but fewer of a script with longer encoding.
inline constexpr std::size_t kDeviceNameMaxCharacters = 32U;
inline constexpr std::size_t kDeviceNameMaxBytes = 64U;

enum class DeviceNameResult : uint8_t {
    kSaved = 0,
    kUnknownDevice = 1,
    kInvalid = 2,  // not UTF-8, or has control characters
    kTooLong = 3,
    kStorageFailed = 4,
};

enum class DeviceReportingState : uint8_t {
    kUnknown = 0,
    kInterviewCompleted = 1,
    kBindingReady = 2,
    kReportingConfigured = 3,
    kReportingActive = 4,
    kStale = 5,
};

enum class DeviceOccupancyState : uint8_t {
    kUnknown = 0,
    kNotOccupied = 1,
    kOccupied = 2,
};

// Whether a device can be switched on and off. Unknown until its clusters have
// been read, which happens anew after every start of the gateway.
enum class DeviceSwitchSupport : uint8_t {
    kUnknown = 0,
    kNo = 1,
    kYes = 2,
};

enum class DeviceContactState : uint8_t {
    kUnknown = 0,
    kClosed = 1,
    kOpen = 2,
};

}  // namespace service
