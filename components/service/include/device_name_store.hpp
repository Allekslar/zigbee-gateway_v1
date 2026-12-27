/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "core_state.hpp"
#include "device_id.hpp"
#include "runtime_lock.hpp"
#include "service_public_types.hpp"

namespace service {

// Names that people give their devices, by DeviceId.
//
// Each name is one NVS string, "<16 hex digits of the DeviceId><name>", in
// one of kServiceMaxDevices numbered slots. The NVS partition is only 24 KB
// and shared with everything else, so a slot takes space only while it is
// used, and renaming rewrites one short string instead of the whole table.
// A bitmap says which slots are used.
//
// A name outlives a device that leaves by itself, because devices also leave
// for a moment when they rejoin. It is erased when a person removed the
// device, or when a new name needs the space of a device that is gone.
//
// Safe to call from several tasks: the HTTP server renames and reads, the
// runtime task reports devices that join and leave.
class DeviceNameStore {
public:
    void load() noexcept;

    // An empty name (after trimming spaces) removes the name. `known` is used
    // only when every slot is taken: names of devices missing from it go.
    DeviceNameResult set(const core::DeviceId& device_id, const char* name, const core::CoreState& known) noexcept;

    // Always terminates `out`; false and an empty string if there is no name.
    bool get(const core::DeviceId& device_id, char* out, std::size_t out_capacity) const noexcept;

    // A person asked for this device to be removed: the name goes with it.
    void expect_removal(const core::DeviceId& device_id) noexcept;
    void on_device_joined(const core::DeviceId& device_id) noexcept;
    void on_device_left(const core::DeviceId& device_id) noexcept;

private:
    struct Entry {
        core::DeviceId device_id{};  // invalid: the slot is free
        std::array<char, kDeviceNameMaxBytes + 1U> name{};
        bool removal_expected{false};
    };

    static constexpr std::size_t kNoSlot = kServiceMaxDevices;

    std::size_t find(const core::DeviceId& device_id) const noexcept;
    std::size_t find_vacant(const core::CoreState& known) noexcept;
    bool save_used_slots() const noexcept;
    bool erase(std::size_t slot) noexcept;

    mutable RuntimeLock lock_{};
    std::array<Entry, kServiceMaxDevices> entries_{};
};

}  // namespace service
