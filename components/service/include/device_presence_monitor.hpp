/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "core_state.hpp"
#include "runtime_lock.hpp"

namespace service {

class ServiceRuntime;

// Notices that a device has lost power or left the range. A device that was
// not heard for a while is asked whether it is there. Only a device that said
// itself that it always listens can be missed: one that sleeps does not answer
// and is left to its reports.
class DevicePresenceMonitor {
public:
    static constexpr uint32_t kFirstQuestionMs = 15000U;  // after joining, the setup goes first
    static constexpr uint32_t kQuietMs = 60000U;
    static constexpr uint32_t kRepeatMs = 10000U;
    static constexpr uint32_t kAwakeMs = 1000U;  // a sleeping device listens a little after a report
    static constexpr uint32_t kGapMs = 1000U;         // between questions to different devices
    static constexpr uint32_t kAnswerWaitMs = 9000U;  // less than kRepeatMs
    // One lost message is normal while Wi-Fi keeps the radio busy.
    static constexpr uint8_t kMissesToLose = 4U;
    // A lamp group on one wall switch goes all at once. Few enough for the
    // stack, enough to keep asking while the first ones are silent.
    static constexpr std::size_t kMaxOpenQuestions = 8U;
    static constexpr uint32_t kLongestPauseMs = 3600000U;

    // Runtime task only.
    // Returns the device that had this address until now, if it was another one.
    core::DeviceId start(uint16_t short_addr, const core::DeviceId& device_id, uint32_t now_ms) noexcept;
    void forget(uint16_t short_addr) noexcept;
    void tick(ServiceRuntime& runtime, uint32_t now_ms) noexcept;

    // Any task. Whether the device is watched at any address and not given up.
    bool is_present(const core::DeviceId& device_id) noexcept;
    // True when the device had been given up, or was not watched: it is back.
    bool note_heard(uint16_t short_addr, uint32_t now_ms) noexcept;
    // Something sent to the device failed: ask now, do not wait.
    void note_doubt(uint16_t short_addr, uint32_t now_ms) noexcept;
    // The answer to a question, if there was one. True when it had been given up.
    bool note_answer(uint16_t short_addr, bool answered, bool always_listens) noexcept;

private:
    enum class Listens : uint8_t { kUnknown, kAlways, kSometimes };

    struct Entry {
        core::DeviceId device_id{};
        uint32_t due_ms{0};
        uint32_t asked_ms{0};
        uint16_t short_addr{core::kUnknownDeviceShortAddr};
        uint8_t misses{0};
        Listens listens{Listens::kUnknown};
        bool waiting{false};  // for an answer
        bool lost{false};
    };

    Entry* find(uint16_t short_addr) noexcept;
    void miss(Entry& entry) noexcept;

    RuntimeLock lock_{};
    std::array<Entry, core::kMaxDevices> entries_{};
    uint32_t last_question_ms_{0};
};

}  // namespace service
