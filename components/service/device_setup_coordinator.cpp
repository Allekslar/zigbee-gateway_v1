/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "device_setup_coordinator.hpp"

#include <algorithm>
#include <cstring>

#include "config_manager.hpp"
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
#define DSC_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#else
#define DSC_LOGI(...) ((void)0)
#endif

constexpr uint8_t kGatewayEndpoint = 1U;
constexpr uint8_t kDefaultEndpoint = 1U;
constexpr uint16_t kBasicCluster = 0x0000U;
constexpr uint16_t kOnOffCluster = 0x0006U;
constexpr uint16_t kManufacturerAttribute = 0x0004U;
constexpr uint16_t kModelAttribute = 0x0005U;

struct Report {
    uint16_t cluster_id;
    uint16_t attribute_id;
    uint16_t min_seconds;
    uint16_t max_seconds;
    uint32_t change;
};

constexpr uint16_t kHour = DeviceSetupCoordinator::kLongestReportSeconds;
constexpr std::array<Report, 5> kReports{{
    {kOnOffCluster, 0x0000U, 0U, kHour, 0U},      // on/off
    {0x0402U, 0x0000U, 30U, kHour, 20U},    // temperature, 0.2 degrees
    {0x0406U, 0x0000U, 0U, kHour, 0U},      // occupancy
    {0x0001U, 0x0021U, 600U, kHour, 2U},    // battery, 1 %
    {0x0001U, 0x0020U, 600U, kHour, 1U},    // battery, 0.1 V
}};

bool is_due(uint32_t now_ms, uint32_t due_ms) noexcept {
    return static_cast<int32_t>(now_ms - due_ms) >= 0;
}

}  // namespace

DeviceSetupCoordinator::Job* DeviceSetupCoordinator::find_job(uint16_t short_addr) noexcept {
    const auto found = std::find_if(
        jobs_.begin(), jobs_.end(), [short_addr](const Job& job) { return job.short_addr == short_addr; });
    return found == jobs_.end() ? nullptr : &*found;
}

void DeviceSetupCoordinator::start(uint16_t short_addr, uint32_t now_ms) noexcept {
    if (short_addr == core::kUnknownDeviceShortAddr || short_addr == 0x0000U) {
        return;
    }
    cancel(short_addr);
    Job* job = find_job(core::kUnknownDeviceShortAddr);
    if (job != nullptr) {
        job->short_addr = short_addr;
        job->due_ms = now_ms + kStartDelayMs;
    }
}

void DeviceSetupCoordinator::cancel(uint16_t short_addr) noexcept {
    if (short_addr == core::kUnknownDeviceShortAddr) {
        return;
    }
    if (active_ == short_addr) {
        leave_round();
    }
    Job* job = find_job(short_addr);
    if (job != nullptr) {
        *job = Job{};
    }
}

void DeviceSetupCoordinator::expect(uint32_t correlation_id) noexcept {
    RuntimeLockGuard guard(lock_);
    expected_ = correlation_id;
    answer_ = Answer::kNone;
    if (correlation_id != 0U && phase_ == Phase::kInterview) {
        plan_size_ = 0U;
        endpoint_missing_ = false;
    }
}

DeviceSetupCoordinator::Answer DeviceSetupCoordinator::take_answer() noexcept {
    RuntimeLockGuard guard(lock_);
    return answer_;
}

bool DeviceSetupCoordinator::note_endpoint(
    uint32_t correlation_id, uint8_t endpoint, const uint16_t* server_clusters, uint8_t count) noexcept {
    RuntimeLockGuard guard(lock_);
    if (correlation_id == 0U || correlation_id != expected_ || answer_ != Answer::kNone) {
        return false;
    }
    if (server_clusters == nullptr) {
        endpoint_missing_ = true;
        return false;
    }
    for (uint8_t i = 0; i < count; ++i) {
        uint16_t cluster_id = 0U;
        std::memcpy(&cluster_id, server_clusters + i, sizeof(cluster_id));
        for (std::size_t r = 0; r < kReports.size() && plan_size_ < plan_.size(); ++r) {
            if (kReports[r].cluster_id == cluster_id) {
                plan_[plan_size_] = PlanItem{endpoint, static_cast<uint8_t>(r), false};
                ++plan_size_;
            }
        }
    }
    return true;
}

bool DeviceSetupCoordinator::all_endpoints_described() noexcept {
    RuntimeLockGuard guard(lock_);
    return !endpoint_missing_;
}

bool DeviceSetupCoordinator::note_result(uint32_t correlation_id, ZigbeeResult result) noexcept {
    RuntimeLockGuard guard(lock_);
    if (correlation_id == 0U || correlation_id != expected_ || answer_ != Answer::kNone) {
        return false;
    }
    answer_ = result == ZigbeeResult::kSuccess   ? Answer::kSuccess
              : result == ZigbeeResult::kTimeout ? Answer::kSilence
                                                 : Answer::kRefusal;
    return true;
}

void DeviceSetupCoordinator::note_heard(uint16_t short_addr) noexcept {
    RuntimeLockGuard guard(lock_);
    heard_ = short_addr;
}

void DeviceSetupCoordinator::begin_round(uint16_t short_addr) noexcept {
    active_ = short_addr;
    phase_ = Phase::kInterview;
    item_ = 0U;
    tries_ = 0U;
    waiting_ = false;
    refused_ = false;
    silent_ = false;
}

void DeviceSetupCoordinator::leave_round() noexcept {
    active_ = core::kUnknownDeviceShortAddr;
    phase_ = Phase::kIdle;
    waiting_ = false;
    expect(0U);
}

bool DeviceSetupCoordinator::phase_done() const noexcept {
    return item_ >= plan_size_;
}

// To the next request that makes sense, or to kIdle when there is none left.
void DeviceSetupCoordinator::advance() noexcept {
    tries_ = 0U;
    switch (phase_) {
        case Phase::kInterview:
            phase_ = Phase::kManufacturer;
            return;
        case Phase::kManufacturer:
            phase_ = Phase::kModel;
            return;
        case Phase::kModel:
            phase_ = Phase::kBind;
            item_ = 0U;
            break;
        case Phase::kBind:
        case Phase::kConfigure:
        case Phase::kRead:
            ++item_;
            break;
        case Phase::kIdle:
        default:
            return;
    }
    for (;;) {
        if (phase_done()) {
            if (phase_ == Phase::kRead || plan_size_ == 0U) {
                phase_ = Phase::kIdle;
                return;
            }
            phase_ = phase_ == Phase::kBind ? Phase::kConfigure : Phase::kRead;
            item_ = 0U;
            continue;
        }
        const bool same_cluster_as_before =
            item_ > 0U && plan_[item_ - 1U].endpoint == plan_[item_].endpoint &&
            kReports[plan_[item_ - 1U].report_index].cluster_id == kReports[plan_[item_].report_index].cluster_id;
        if (phase_ == Phase::kBind && same_cluster_as_before) {
            plan_[item_].bound = plan_[item_ - 1U].bound;  // one bind serves the whole cluster
            ++item_;
            continue;
        }
        if (phase_ == Phase::kConfigure && !plan_[item_].bound) {
            ++item_;
            continue;
        }
        return;
    }
}

bool DeviceSetupCoordinator::send(ServiceRuntime& runtime, uint32_t correlation_id) noexcept {
    switch (phase_) {
        case Phase::kInterview:
            return hal_zigbee_request_interview(correlation_id, active_) == HAL_ZIGBEE_STATUS_OK;
        case Phase::kManufacturer:
        case Phase::kModel: {
            const uint8_t endpoint = plan_size_ == 0U ? kDefaultEndpoint : plan_[0].endpoint;
            const uint16_t attribute = phase_ == Phase::kModel ? kModelAttribute : kManufacturerAttribute;
            return hal_zigbee_request_read_attribute(correlation_id, active_, endpoint, kBasicCluster, attribute) ==
                   HAL_ZIGBEE_STATUS_OK;
        }
        case Phase::kBind:
        case Phase::kConfigure:
        case Phase::kRead:
            break;
        case Phase::kIdle:
        default:
            return false;
    }

    const PlanItem& item = plan_[item_];
    const Report& report = kReports[item.report_index];
    if (phase_ == Phase::kBind) {
        return hal_zigbee_request_bind(correlation_id, active_, item.endpoint, report.cluster_id, kGatewayEndpoint) ==
               HAL_ZIGBEE_STATUS_OK;
    }
    if (phase_ == Phase::kRead) {
        return hal_zigbee_request_read_attribute(
                   correlation_id, active_, item.endpoint, report.cluster_id, report.attribute_id) ==
               HAL_ZIGBEE_STATUS_OK;
    }

    uint16_t min_seconds = report.min_seconds;
    uint16_t max_seconds = report.max_seconds;
    uint32_t change = report.change;
    ConfigManager::ReportingProfileKey key{};
    key.device_id = runtime.resolve_device_id_for_short_addr(active_);
    key.endpoint = item.endpoint;
    key.cluster_id = report.cluster_id;
    ConfigManager::ReportingProfile profile{};
    if (key.device_id.valid() && runtime.config_manager().get_reporting_profile(key, &profile)) {
        min_seconds = profile.min_interval_seconds;
        max_seconds = profile.max_interval_seconds;
        change = profile.reportable_change;
        if (max_seconds > kLongestReportSeconds) {  // or a healthy device would look silent
            max_seconds = kLongestReportSeconds;
            min_seconds = std::min(min_seconds, max_seconds);
        }
    }
    return hal_zigbee_request_configure_reporting(
               correlation_id, active_, item.endpoint, report.cluster_id, report.attribute_id, min_seconds,
               max_seconds, change) == HAL_ZIGBEE_STATUS_OK;
}

void DeviceSetupCoordinator::apply_answer(Answer answer) noexcept {
    if (phase_ == Phase::kBind) {
        plan_[item_].bound = answer == Answer::kSuccess;
    }
    // Many devices lack one of the values; only the reports are essential.
    if (phase_ == Phase::kInterview || phase_ == Phase::kBind || phase_ == Phase::kConfigure) {
        refused_ = refused_ || answer == Answer::kRefusal;
        silent_ = silent_ || answer == Answer::kNone || answer == Answer::kSilence;
    }
}

void DeviceSetupCoordinator::postpone(Job& job, uint32_t now_ms) const noexcept {
    uint32_t pause_ms = kFirstPauseMs;
    for (uint8_t i = 0; i < job.rounds && pause_ms < kLongestPauseMs; ++i) {
        pause_ms *= 2U;
    }
    job.due_ms = now_ms + std::min(pause_ms, kLongestPauseMs);
    job.ended_ms = now_ms;
    job.was_silent = silent_;
    if (job.rounds < UINT8_MAX) {
        ++job.rounds;
    }
}

// A battery device listens for a moment after it has spoken.
void DeviceSetupCoordinator::hurry(uint16_t short_addr, uint32_t now_ms) noexcept {
    Job* job = short_addr == core::kUnknownDeviceShortAddr ? nullptr : find_job(short_addr);
    if (job == nullptr || !job->was_silent || short_addr == active_) {
        return;
    }
    uint32_t pause_ms = kHeardPauseMs;
    for (uint8_t i = 1U; i < job->rounds && pause_ms < kLongestPauseMs; ++i) {
        pause_ms *= 2U;
    }
    const uint32_t earliest_ms = job->ended_ms + pause_ms;
    if (is_due(now_ms, earliest_ms)) {
        job->due_ms = now_ms;
    }
}

void DeviceSetupCoordinator::finish_round(uint32_t now_ms) noexcept {
    const uint16_t short_addr = active_;
    const bool found_nothing = plan_size_ == 0U && silent_;
    leave_round();
    Job* job = find_job(short_addr);
    if (job == nullptr) {
        return;
    }
    DSC_LOGI(
        "Device setup finished short_addr=0x%04x values=%u refused=%d silent=%d",
        static_cast<unsigned>(short_addr),
        static_cast<unsigned>(plan_size_),
        refused_ ? 1 : 0,
        silent_ ? 1 : 0);
    // A device that says nothing at all is asked for as long as it is saved.
    const bool give_up = silent_ ? !found_nothing && ++job->silent_rounds >= kMaxSilentRounds
                                 : !refused_ || ++job->refused_rounds >= kMaxRefusedRounds;
    if (give_up) {
        *job = Job{};
        return;
    }
    postpone(*job, now_ms);
}

void DeviceSetupCoordinator::tick(ServiceRuntime& runtime, uint32_t now_ms) noexcept {
    uint16_t heard = core::kUnknownDeviceShortAddr;
    {
        RuntimeLockGuard guard(lock_);
        std::swap(heard, heard_);
    }
    hurry(heard, now_ms);

    if (active_ == core::kUnknownDeviceShortAddr) {
        Job* next = nullptr;  // the one that has waited longest
        for (Job& job : jobs_) {
            if (job.short_addr != core::kUnknownDeviceShortAddr && is_due(now_ms, job.due_ms) &&
                (next == nullptr || now_ms - job.due_ms > now_ms - next->due_ms)) {
                next = &job;
            }
        }
        if (next == nullptr) {
            return;
        }
        if (!runtime.resolve_device_id_for_short_addr(next->short_addr).valid()) {
            *next = Job{};  // the device has another address by now
            return;
        }
        begin_round(next->short_addr);
    }

    if (waiting_) {
        const Answer answer = take_answer();
        const uint32_t wait_ms = phase_ == Phase::kInterview ? kInterviewWaitMs : kAnswerWaitMs;
        if (answer == Answer::kNone && !is_due(now_ms, sent_ms_ + wait_ms)) {
            return;
        }
        waiting_ = false;
        // A refusal is final, silence is not.
        const bool ask_again = tries_ < kTriesPerRequest && answer != Answer::kSuccess &&
                               (answer != Answer::kRefusal || phase_ == Phase::kInterview);
        if (!ask_again) {
            expect(0U);
            if (phase_ == Phase::kConfigure && answer == Answer::kSuccess &&
                kReports[plan_[item_].report_index].cluster_id != kOnOffCluster) {
                runtime.note_periodic_readings(active_);
            }
            apply_answer(answer);
            if (phase_ == Phase::kInterview && answer != Answer::kSuccess && plan_size_ == 0U) {
                finish_round(now_ms);
                return;
            }
            advance();
            if (phase_ == Phase::kIdle) {
                finish_round(now_ms);
                return;
            }
        }
    }

    const uint32_t correlation_id = runtime.next_operation_request_id();
    expect(correlation_id);  // before sending: the answer comes from another task
    ++tries_;
    waiting_ = true;
    sent_ms_ = now_ms;
    if (!send(runtime, correlation_id)) {
        (void)note_result(correlation_id, ZigbeeResult::kTimeout);
    }
}

}  // namespace service
