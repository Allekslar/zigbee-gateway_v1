/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "device_presence_monitor.hpp"

#include <algorithm>

#include "hal_zigbee.h"
#include "log_tags.h"
#include "service_runtime.hpp"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

namespace service {

namespace {

#ifdef ESP_PLATFORM
constexpr const char* kTag = LOG_TAG_SERVICE_RUNTIME;
#define DPM_LOGW(...) ESP_LOGW(kTag, __VA_ARGS__)
#else
#define DPM_LOGW(...) ((void)0)
#endif

bool reached(uint32_t now_ms, uint32_t deadline_ms) noexcept {
    return static_cast<int32_t>(now_ms - deadline_ms) >= 0;
}

}  // namespace

DevicePresenceMonitor::Entry* DevicePresenceMonitor::find(uint16_t short_addr) noexcept {
    if (short_addr == core::kUnknownDeviceShortAddr) {
        return nullptr;
    }
    const auto found = std::find_if(entries_.begin(), entries_.end(), [short_addr](const Entry& entry) {
        return entry.short_addr == short_addr;
    });
    return found == entries_.end() ? nullptr : &*found;
}

core::DeviceId DevicePresenceMonitor::start(
    uint16_t short_addr, const core::DeviceId& device_id, uint32_t now_ms) noexcept {
    if (short_addr == core::kUnknownDeviceShortAddr || !device_id.valid()) {
        return {};
    }
    RuntimeLockGuard guard(lock_);
    Entry* entry = find(short_addr);
    if (entry == nullptr) {
        const auto free = std::find_if(entries_.begin(), entries_.end(), [](const Entry& candidate) {
            return candidate.short_addr == core::kUnknownDeviceShortAddr;
        });
        if (free == entries_.end()) {
            return {};
        }
        entry = &*free;
    }
    const core::DeviceId before = entry->device_id;
    const Listens listens = before == device_id ? entry->listens : Listens::kUnknown;
    *entry = Entry{};
    entry->device_id = device_id;
    entry->short_addr = short_addr;
    entry->listens = listens;
    entry->due_ms = now_ms + kFirstQuestionMs;
    entry->asked_ms = now_ms;
    return before == device_id ? core::DeviceId{} : before;
}

bool DevicePresenceMonitor::is_present(const core::DeviceId& device_id) noexcept {
    RuntimeLockGuard guard(lock_);
    return device_id.valid() && std::any_of(entries_.begin(), entries_.end(), [&device_id](const Entry& entry) {
        return entry.device_id == device_id && !entry.lost;
    });
}

void DevicePresenceMonitor::forget(uint16_t short_addr) noexcept {
    RuntimeLockGuard guard(lock_);
    Entry* entry = find(short_addr);
    if (entry != nullptr) {
        *entry = Entry{};
    }
}

bool DevicePresenceMonitor::note_heard(uint16_t short_addr, uint32_t now_ms) noexcept {
    RuntimeLockGuard guard(lock_);
    Entry* entry = find(short_addr);
    if (entry == nullptr) {
        return true;
    }
    const bool was_lost = entry->lost;
    entry->lost = false;
    if (entry->listens != Listens::kUnknown) {
        entry->misses = 0U;
        entry->due_ms = now_ms + kQuietMs;
        return was_lost;
    }
    // It is awake: a good time to ask, once. The misses stay, or a sleeping
    // device would be asked several times after each report.
    const uint32_t earliest = entry->asked_ms + kRepeatMs;
    const uint32_t due = reached(now_ms + kAwakeMs, earliest) ? now_ms + kAwakeMs : earliest;
    if (reached(entry->due_ms, due)) {
        entry->due_ms = due;
    }
    return was_lost;
}

void DevicePresenceMonitor::note_doubt(uint16_t short_addr, uint32_t now_ms) noexcept {
    RuntimeLockGuard guard(lock_);
    Entry* entry = find(short_addr);
    if (entry == nullptr) {
        return;
    }
    // Many failures in a row are still one reason to ask.
    const uint32_t earliest = entry->asked_ms + kRepeatMs;
    const uint32_t due = reached(now_ms, earliest) ? now_ms : earliest;
    if (reached(entry->due_ms, due)) {
        entry->due_ms = due;
    }
}

void DevicePresenceMonitor::miss(Entry& entry) noexcept {
    if (entry.misses < UINT8_MAX) {
        ++entry.misses;
    }
    entry.waiting = false;
    uint32_t pause = kRepeatMs;
    if (entry.listens != Listens::kAlways && entry.misses >= kMissesToLose) {
        // It never answered and may be asleep. Ask it more and more rarely.
        pause = std::min(kQuietMs << std::min<uint32_t>(entry.misses - kMissesToLose, 6U), kLongestPauseMs);
    }
    entry.due_ms = entry.asked_ms + pause;
}

bool DevicePresenceMonitor::note_answer(uint16_t short_addr, bool answered, bool always_listens) noexcept {
    RuntimeLockGuard guard(lock_);
    Entry* entry = find(short_addr);
    if (entry == nullptr) {
        return false;
    }
    if (!answered) {
        if (entry->waiting) {  // else counted already
            miss(*entry);
        }
        return false;
    }
    const bool was_lost = entry->lost;
    entry->lost = false;
    entry->waiting = false;
    entry->listens = always_listens ? Listens::kAlways : Listens::kSometimes;
    entry->misses = 0U;
    entry->due_ms = entry->asked_ms + kQuietMs;
    return was_lost;
}

void DevicePresenceMonitor::tick(ServiceRuntime& runtime, uint32_t now_ms) noexcept {
    if (!hal_zigbee_is_network_formed()) {
        return;
    }
    uint16_t ask_short_addr = core::kUnknownDeviceShortAddr;
    {
        RuntimeLockGuard guard(lock_);
        std::size_t open_questions = 0U;
        for (Entry& entry : entries_) {
            if (entry.waiting && now_ms - entry.asked_ms >= kAnswerWaitMs) {
                miss(entry);
            }
            open_questions += entry.waiting ? 1U : 0U;
            if (entry.short_addr != core::kUnknownDeviceShortAddr && !entry.lost &&
                entry.listens == Listens::kAlways && entry.misses >= kMissesToLose) {
                core::CoreEvent event{};
                event.type = core::CoreEventType::kDeviceUnreachable;
                event.device_id = entry.device_id;
                event.device_short_addr = entry.short_addr;
                // Under the lock, so that "it is back" cannot overtake it.
                entry.lost = runtime.post_event(event);
                if (entry.lost) {
                    DPM_LOGW("Device does not answer short_addr=0x%04x", static_cast<unsigned>(entry.short_addr));
                }
            }
        }
        if (open_questions < kMaxOpenQuestions && now_ms - last_question_ms_ >= kGapMs) {
            Entry* next = nullptr;
            for (Entry& entry : entries_) {
                // The search for saved devices takes over from here for a lost one.
                if (entry.short_addr == core::kUnknownDeviceShortAddr || entry.lost || entry.waiting ||
                    entry.listens == Listens::kSometimes || !reached(now_ms, entry.due_ms)) {
                    continue;
                }
                if (next == nullptr || !reached(entry.due_ms, next->due_ms)) {
                    next = &entry;
                }
            }
            if (next != nullptr) {
                ask_short_addr = next->short_addr;
                last_question_ms_ = now_ms;
                next->waiting = true;  // before the request: the answer may be quick
                next->asked_ms = now_ms;
                next->due_ms = now_ms + kRepeatMs;
            }
        }
    }

    // Outside the lock: the answer comes back into this class.
    if (ask_short_addr != core::kUnknownDeviceShortAddr &&
        hal_zigbee_check_device(ask_short_addr) != HAL_ZIGBEE_STATUS_OK) {
        // The gateway's own trouble says nothing about the device.
        RuntimeLockGuard guard(lock_);
        Entry* entry = find(ask_short_addr);
        if (entry != nullptr) {
            entry->waiting = false;
        }
    }
}

}  // namespace service
