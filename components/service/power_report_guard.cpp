/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "power_report_guard.hpp"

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
#define PRG_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#else
#define PRG_LOGI(...) ((void)0)
#endif

constexpr uint16_t kOnOffCluster = 0x0006U;
constexpr uint16_t kOnOffAttribute = 0x0000U;

}  // namespace

PowerReportGuard::Entry* PowerReportGuard::find(uint16_t short_addr) noexcept {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [short_addr](const Entry& entry) {
        return entry.short_addr == short_addr;
    });
    return found == entries_.end() ? nullptr : &*found;
}

void PowerReportGuard::note_confirmed(uint16_t short_addr, bool on, uint32_t now_ms) noexcept {
    if (short_addr == core::kUnknownDeviceShortAddr) {
        return;
    }
    RuntimeLockGuard guard(lock_);
    Entry* entry = find(short_addr);
    if (entry == nullptr) {
        entry = find(core::kUnknownDeviceShortAddr);
    }
    if (entry == nullptr) {  // addresses that are not in use any more
        entry = &*std::max_element(entries_.begin(), entries_.end(), [now_ms](const Entry& a, const Entry& b) {
            return now_ms - a.known_ms < now_ms - b.known_ms;
        });
    }
    *entry = Entry{};  // a check under way is about the time before this command
    entry->short_addr = short_addr;
    entry->on = on;
    entry->known_ms = now_ms;
}

bool PowerReportGuard::post_report(
    ServiceRuntime& runtime, const core::CoreEvent& report, uint8_t endpoint, uint32_t now_ms) noexcept {
    // Posted under the lock, or a command confirmed in between would be undone.
    RuntimeLockGuard guard(lock_);
    return hold_back(report.device_short_addr, endpoint, report.value_bool, now_ms) || runtime.post_event(report);
}

// Under the lock.
bool PowerReportGuard::hold_back(uint16_t short_addr, uint8_t endpoint, bool on, uint32_t now_ms) noexcept {
    Entry* entry = short_addr == core::kUnknownDeviceShortAddr ? nullptr : find(short_addr);
    if (entry == nullptr) {
        return false;
    }
    if (entry->checking) {
        entry->reported = on;
        entry->newer_report = entry->tries > 0U;
        return on != entry->on;
    }
    // Signed: the command may be confirmed after the caller has read the clock.
    if (on == entry->on ||
        static_cast<int32_t>(now_ms - entry->known_ms) >= static_cast<int32_t>(kDoubtMs)) {
        return false;
    }
    entry->checking = true;
    entry->reported = on;
    entry->endpoint = endpoint;
    entry->newer_report = false;
    entry->tries = 0U;
    entry->correlation_id = 0U;
    return true;
}

bool PowerReportGuard::note_answer(uint32_t correlation_id, bool on, uint32_t now_ms) noexcept {
    if (correlation_id == 0U) {
        return true;
    }
    RuntimeLockGuard guard(lock_);
    const auto asked = std::find_if(entries_.begin(), entries_.end(), [correlation_id](const Entry& entry) {
        return entry.checking && entry.correlation_id == correlation_id;
    });
    if (asked == entries_.end()) {
        return true;
    }
    if (asked->newer_report && asked->reported != on) {
        asked->newer_report = false;
        asked->tries = 0U;
        asked->correlation_id = 0U;
        return false;
    }
    asked->checking = false;
    asked->on = on;
    asked->known_ms = now_ms;  // another late report may still follow
    return true;
}

void PowerReportGuard::forget(uint16_t short_addr) noexcept {
    if (short_addr == core::kUnknownDeviceShortAddr) {
        return;
    }
    RuntimeLockGuard guard(lock_);
    Entry* entry = find(short_addr);
    if (entry != nullptr) {
        *entry = Entry{};
    }
}

void PowerReportGuard::tick(ServiceRuntime& runtime, uint32_t now_ms) noexcept {
    for (Entry& slot : entries_) {
        Entry ask{};
        {
            RuntimeLockGuard guard(lock_);
            if (!slot.checking || (slot.tries > 0U && now_ms - slot.asked_ms < kAnswerWaitMs)) {
                continue;
            }
            if (slot.tries >= kTries) {
                // No answer: the report is the newest that is known.
                core::CoreEvent event{};
                event.type = core::CoreEventType::kAttributeReported;
                event.device_id = runtime.resolve_device_id_for_short_addr(slot.short_addr);
                event.device_short_addr = slot.short_addr;
                event.cluster_id = kOnOffCluster;
                event.attribute_id = kOnOffAttribute;
                event.value_bool = slot.reported;
                event.value_u32 = slot.reported ? 1U : 0U;
                // Under the lock, so that it cannot overtake a newer state.
                if (runtime.post_event(event)) {
                    slot.checking = false;
                    slot.on = slot.reported;
                    slot.known_ms = now_ms;
                }
                continue;
            }
            if (slot.correlation_id == 0U) {
                slot.correlation_id = runtime.next_operation_request_id();
            }
            ++slot.tries;
            slot.asked_ms = now_ms;
            ask = slot;  // without the lock: the answer comes from another task
        }
        PRG_LOGI(
            "Report contradicts the last command, asking short_addr=0x%04x reported=%d try=%u",
            static_cast<unsigned>(ask.short_addr),
            ask.reported ? 1 : 0,
            static_cast<unsigned>(ask.tries));
        // Not sent counts as not answered.
        (void)hal_zigbee_request_read_attribute(
            ask.correlation_id, ask.short_addr, ask.endpoint, kOnOffCluster, kOnOffAttribute);
    }
}

}  // namespace service
