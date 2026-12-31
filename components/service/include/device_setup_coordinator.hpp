/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "core_state.hpp"
#include "runtime_lock.hpp"
#include "service_runtime_api.hpp"

namespace service {

class ServiceRuntime;

// Makes a device report to the gateway after it joins or comes back: finds its
// endpoints, reads who made it, binds the clusters the gateway understands,
// asks for reports and reads the present values. One request at a time, so
// that the radio stays free for commands.
class DeviceSetupCoordinator {
public:
    static constexpr uint32_t kStartDelayMs = 2000U;      // the device settles after joining
    static constexpr uint32_t kInterviewWaitMs = 30000U;  // several questions in one
    static constexpr uint32_t kAnswerWaitMs = 10000U;
    static constexpr uint8_t kTriesPerRequest = 2U;
    static constexpr uint32_t kFirstPauseMs = 60000U;  // then twice as long each time
    static constexpr uint32_t kLongestPauseMs = 3600000U;
    // A device may never accept a request, or never answer it.
    static constexpr uint8_t kMaxRefusedRounds = 3U;
    static constexpr uint8_t kMaxSilentRounds = 10U;
    static constexpr uint32_t kHeardPauseMs = 10000U;  // the same for a device that was heard
    // ReportingManager::kDefaultMaxSilenceWindowMs relies on it.
    static constexpr uint16_t kLongestReportSeconds = 3600U;

    // Runtime task only.
    void start(uint16_t short_addr, uint32_t now_ms) noexcept;
    void cancel(uint16_t short_addr) noexcept;
    void tick(ServiceRuntime& runtime, uint32_t now_ms) noexcept;

    // Any task. Answers to anything but the present request are ignored.
    bool note_endpoint(
        uint32_t correlation_id, uint8_t endpoint, const uint16_t* server_clusters, uint8_t count) noexcept;
    // Whether the interview that has just succeeded described every endpoint.
    bool all_endpoints_described() noexcept;
    // kTimeout: no answer, or the request could not be sent.
    bool note_result(uint32_t correlation_id, ZigbeeResult result) noexcept;
    // A battery device can be asked right after it was heard.
    void note_heard(uint16_t short_addr) noexcept;

private:
    static constexpr std::size_t kMaxPlanItems = 12U;

    enum class Phase : uint8_t { kIdle, kInterview, kManufacturer, kModel, kBind, kConfigure, kRead };
    enum class Answer : uint8_t { kNone, kSuccess, kSilence, kRefusal };

    struct Job {
        uint16_t short_addr{core::kUnknownDeviceShortAddr};
        uint8_t rounds{0};
        uint8_t refused_rounds{0};
        uint8_t silent_rounds{0};
        bool was_silent{false};
        uint32_t ended_ms{0};
        uint32_t due_ms{0};
    };
    struct PlanItem {
        uint8_t endpoint{0};
        uint8_t report_index{0};
        bool bound{false};
    };

    Job* find_job(uint16_t short_addr) noexcept;
    void begin_round(uint16_t short_addr) noexcept;
    void advance() noexcept;
    bool phase_done() const noexcept;
    bool send(ServiceRuntime& runtime, uint32_t correlation_id) noexcept;
    void apply_answer(Answer answer) noexcept;
    void finish_round(uint32_t now_ms) noexcept;
    void leave_round() noexcept;
    void postpone(Job& job, uint32_t now_ms) const noexcept;
    void hurry(uint16_t short_addr, uint32_t now_ms) noexcept;
    void expect(uint32_t correlation_id) noexcept;
    Answer take_answer() noexcept;

    // Runtime task only.
    std::array<Job, core::kMaxDevices> jobs_{};
    uint16_t active_{core::kUnknownDeviceShortAddr};
    Phase phase_{Phase::kIdle};
    std::size_t item_{0};
    uint8_t tries_{0};
    bool waiting_{false};
    bool refused_{false};
    bool silent_{false};
    uint32_t sent_ms_{0};

    // Shared with the task that delivers answers.
    RuntimeLock lock_{};
    uint32_t expected_{0};
    Answer answer_{Answer::kNone};
    uint16_t heard_{core::kUnknownDeviceShortAddr};
    // Written by note_endpoint() while an interview is expected, read after it.
    std::array<PlanItem, kMaxPlanItems> plan_{};
    std::size_t plan_size_{0};
    bool endpoint_missing_{false};
};

}  // namespace service
