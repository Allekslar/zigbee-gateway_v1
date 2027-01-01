/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <array>
#include <cstdint>

#include "core_events.hpp"
#include "core_state.hpp"
#include "runtime_lock.hpp"

namespace service {

class ServiceRuntime;

// A report can arrive seconds late, after the device has obeyed a newer
// command, and carries no time. So a report that contradicts a command
// confirmed a moment ago is held back and the device is asked for its state.
class PowerReportGuard {
public:
    static constexpr uint32_t kDoubtMs = 10000U;  // a late report was seen after 6 s
    static constexpr uint32_t kAnswerWaitMs = 5000U;
    static constexpr uint8_t kTries = 2U;

    // Any task.
    void note_confirmed(uint16_t short_addr, bool on, uint32_t now_ms) noexcept;
    // Posts the On/Off report, or holds it back until the device has answered.
    // False: the event queue is full.
    bool post_report(ServiceRuntime& runtime, const core::CoreEvent& report, uint8_t endpoint, uint32_t now_ms) noexcept;
    // Before the answer itself is passed to post_report(). False: it is of no
    // use, because a newer report contradicts it. The device is asked again.
    bool note_answer(uint32_t correlation_id, bool on, uint32_t now_ms) noexcept;
    void forget(uint16_t short_addr) noexcept;

    // Runtime task only.
    void tick(ServiceRuntime& runtime, uint32_t now_ms) noexcept;

private:
    struct Entry {
        uint16_t short_addr{core::kUnknownDeviceShortAddr};
        uint8_t endpoint{0};
        bool on{false};        // what the device said last for certain
        bool reported{false};  // the report held back
        bool checking{false};
        bool newer_report{false};  // came after the question
        uint8_t tries{0};
        uint32_t known_ms{0};
        uint32_t asked_ms{0};
        uint32_t correlation_id{0};
    };

    Entry* find(uint16_t short_addr) noexcept;
    bool hold_back(uint16_t short_addr, uint8_t endpoint, bool on, uint32_t now_ms) noexcept;

    RuntimeLock lock_{};
    std::array<Entry, core::kMaxDevices> entries_{};
};

}  // namespace service
