/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "device_name_store.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "hal_nvs.h"
#include "utf8.hpp"

namespace service {

namespace {

constexpr const char* kUsedSlotsKey = "dname_use";
// Names share the small NVS partition with device states, certificates and
// Wi-Fi. A new name must leave room for the largest of their records.
constexpr uint32_t kMinFreeEntries = 120U;
constexpr std::size_t kHexLength = core::DeviceId::kHexLength;
constexpr std::size_t kRecordCapacity = kHexLength + kDeviceNameMaxBytes + 1U;

using UsedSlots = std::array<uint8_t, (kServiceMaxDevices + 7U) / 8U>;
using NameBuffer = std::array<char, kDeviceNameMaxBytes + 1U>;

struct SlotKey {
    explicit SlotKey(std::size_t slot) noexcept {
        (void)std::snprintf(text, sizeof(text), "dname_n%02u", static_cast<unsigned>(slot % 100U));
    }
    char text[16]{};
};

// Trims spaces at both ends and checks the rest.
DeviceNameResult normalize(const char* name, NameBuffer* out) noexcept {
    if (name == nullptr) {
        return DeviceNameResult::kInvalid;
    }
    while (*name == ' ') {
        ++name;
    }
    std::size_t length = std::strlen(name);
    while (length > 0U && name[length - 1U] == ' ') {
        --length;
    }

    std::size_t characters = 0U;
    for (std::size_t i = 0U; i < length; ++characters) {
        uint32_t code_point = 0U;
        const std::size_t char_length = common::utf8_char_length(name + i, &code_point);
        const bool control = code_point < 0x20U || (code_point >= 0x7FU && code_point < 0xA0U);
        if (char_length == 0U || control) {
            return DeviceNameResult::kInvalid;
        }
        i += char_length;
    }
    if (characters > kDeviceNameMaxCharacters || length > kDeviceNameMaxBytes) {
        return DeviceNameResult::kTooLong;
    }
    out->fill('\0');
    std::memcpy(out->data(), name, length);
    return DeviceNameResult::kSaved;
}

}  // namespace

void DeviceNameStore::load() noexcept {
    const RuntimeLockGuard guard(lock_);
    entries_.fill(Entry{});

    UsedSlots used{};
    uint32_t used_length = 0U;
    if (hal_nvs_get_blob(kUsedSlotsKey, used.data(), used.size(), &used_length) != HAL_NVS_STATUS_OK ||
        used_length != used.size()) {
        return;
    }
    for (std::size_t slot = 0U; slot < entries_.size(); ++slot) {
        if ((used[slot / 8U] & (1U << (slot % 8U))) == 0U) {
            continue;
        }
        char record[kRecordCapacity]{};
        core::DeviceId device_id{};
        NameBuffer name{};
        if (hal_nvs_get_str(SlotKey(slot).text, record, sizeof(record)) != HAL_NVS_STATUS_OK ||
            std::strlen(record) <= kHexLength || !core::DeviceId::parse(record, kHexLength, &device_id) ||
            !device_id.valid() || find(device_id) != kNoSlot ||
            normalize(record + kHexLength, &name) != DeviceNameResult::kSaved || name[0] == '\0') {
            continue;  // unreadable: the slot counts as free
        }
        entries_[slot].device_id = device_id;
        entries_[slot].name = name;
    }
}

DeviceNameResult DeviceNameStore::set(
    const core::DeviceId& device_id, const char* name, const core::CoreState& known) noexcept {
    NameBuffer clean{};
    const DeviceNameResult checked = normalize(name, &clean);
    if (checked != DeviceNameResult::kSaved) {
        return checked;
    }
    if (!device_id.valid()) {
        return DeviceNameResult::kUnknownDevice;
    }

    const RuntimeLockGuard guard(lock_);
    std::size_t slot = find(device_id);
    const bool is_new = slot == kNoSlot;
    if (clean[0] == '\0') {
        return is_new || erase(slot) ? DeviceNameResult::kSaved : DeviceNameResult::kStorageFailed;
    }
    if (!is_new) {
        entries_[slot].removal_expected = false;  // a device being named is a device to keep
    }
    if (is_new) {
        uint32_t free_entries = 0U;
        if (hal_nvs_get_free_entries(&free_entries) != HAL_NVS_STATUS_OK || free_entries < kMinFreeEntries) {
            return DeviceNameResult::kStorageFailed;
        }
        slot = find_vacant(known);
        if (slot == kNoSlot) {
            return DeviceNameResult::kStorageFailed;
        }
    } else if (entries_[slot].name == clean) {
        return DeviceNameResult::kSaved;
    }

    char record[kRecordCapacity]{};
    if (!device_id.format(record, kHexLength)) {
        return DeviceNameResult::kStorageFailed;
    }
    std::memcpy(record + kHexLength, clean.data(), clean.size());
    if (hal_nvs_set_str(SlotKey(slot).text, record) != HAL_NVS_STATUS_OK) {
        return DeviceNameResult::kStorageFailed;
    }
    if (!is_new) {
        entries_[slot].name = clean;
        return DeviceNameResult::kSaved;
    }

    entries_[slot] = Entry{};
    entries_[slot].device_id = device_id;
    entries_[slot].name = clean;
    if (!save_used_slots()) {
        entries_[slot] = Entry{};
        (void)hal_nvs_erase_key(SlotKey(slot).text);
        return DeviceNameResult::kStorageFailed;
    }
    return DeviceNameResult::kSaved;
}

bool DeviceNameStore::get(const core::DeviceId& device_id, char* out, std::size_t out_capacity) const noexcept {
    if (out == nullptr || out_capacity == 0U) {
        return false;
    }
    out[0] = '\0';
    const RuntimeLockGuard guard(lock_);
    const std::size_t slot = find(device_id);
    if (slot == kNoSlot || std::strlen(entries_[slot].name.data()) >= out_capacity) {
        return false;
    }
    (void)std::snprintf(out, out_capacity, "%s", entries_[slot].name.data());
    return true;
}

void DeviceNameStore::expect_removal(const core::DeviceId& device_id) noexcept {
    const RuntimeLockGuard guard(lock_);
    const std::size_t slot = find(device_id);
    if (slot != kNoSlot) {
        entries_[slot].removal_expected = true;
    }
}

void DeviceNameStore::on_device_joined(const core::DeviceId& device_id) noexcept {
    const RuntimeLockGuard guard(lock_);
    const std::size_t slot = find(device_id);
    if (slot != kNoSlot) {
        entries_[slot].removal_expected = false;
    }
}

void DeviceNameStore::on_device_left(const core::DeviceId& device_id) noexcept {
    const RuntimeLockGuard guard(lock_);
    const std::size_t slot = find(device_id);
    if (slot != kNoSlot && entries_[slot].removal_expected) {
        (void)erase(slot);
    }
}

std::size_t DeviceNameStore::find(const core::DeviceId& device_id) const noexcept {
    if (!device_id.valid()) {
        return kNoSlot;
    }
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&device_id](const Entry& entry) {
        return entry.device_id == device_id;
    });
    return static_cast<std::size_t>(found - entries_.begin());
}

std::size_t DeviceNameStore::find_vacant(const core::CoreState& known) noexcept {
    std::size_t gone = kNoSlot;
    for (std::size_t slot = 0U; slot < entries_.size(); ++slot) {
        const core::DeviceId& device_id = entries_[slot].device_id;
        if (!device_id.valid()) {
            return slot;
        }
        const bool is_known =
            std::any_of(known.devices.begin(), known.devices.end(), [&device_id](const core::CoreDeviceRecord& device) {
                return device.device_id == device_id;
            });
        if (!is_known) {
            gone = slot;
        }
    }
    return gone != kNoSlot && erase(gone) ? gone : kNoSlot;
}

bool DeviceNameStore::save_used_slots() const noexcept {
    UsedSlots used{};
    for (std::size_t slot = 0U; slot < entries_.size(); ++slot) {
        if (entries_[slot].device_id.valid()) {
            used[slot / 8U] = static_cast<uint8_t>(used[slot / 8U] | (1U << (slot % 8U)));
        }
    }
    return hal_nvs_set_blob(kUsedSlotsKey, used.data(), used.size()) == HAL_NVS_STATUS_OK;
}

// The bitmap goes first: a slot marked as used must always have its name.
bool DeviceNameStore::erase(std::size_t slot) noexcept {
    const Entry previous = entries_[slot];
    entries_[slot] = Entry{};
    if (!save_used_slots()) {
        entries_[slot] = previous;
        return false;
    }
    (void)hal_nvs_erase_key(SlotKey(slot).text);
    return true;
}

}  // namespace service
