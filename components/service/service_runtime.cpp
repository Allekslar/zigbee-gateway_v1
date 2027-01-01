/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "service_runtime.hpp"

#include <algorithm>
#include <inttypes.h>
#include <cstring>
#include <chrono>

#include "hal_event_adapter_internal.hpp"
#include "log_tags.h"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal_memory.h"
#include "sdkconfig.h"
#endif

#include "hal_identity.h"
#include "hal_matter.h"
#include "hal_zigbee.h"

namespace service {

namespace {

#ifdef ESP_PLATFORM
constexpr const char* kTag = LOG_TAG_SERVICE_RUNTIME;
#define SR_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#define SR_LOGW(...) ESP_LOGW(kTag, __VA_ARGS__)
#else
#define SR_LOGI(...) ((void)0)
#define SR_LOGW(...) ((void)0)
#endif

constexpr uint32_t kForceRemoveDefaultTimeoutMs = 5000U;
constexpr uint32_t kForceRemoveMinTimeoutMs = 500U;
constexpr uint32_t kForceRemoveMaxTimeoutMs = 30000U;
constexpr std::size_t kMaxProcessedEventsPerCycle = 64U;
#ifdef ESP_PLATFORM
constexpr const char* kRuntimeTaskName = "service_runtime";
// NVS + network request processing can exceed 6KB on ESP32-C6 in AP provisioning flow.
// Real HIL testing (Wi-Fi STA connect event -> persist_current_core_state() ->
// CoreRegistry::snapshot_copy()'s own by-value CoreState local, ~2.5KB with
// kMaxDevices=64) found the connected-event call chain overflows a 9216-byte
// budget by ~832 bytes (Guru Meditation "Stack protection fault", real stack
// bounds observed via UART coredump matching this task exactly). This path
// was unreachable in every earlier HIL attempt (all prior boots crashed via
// SoftAP fallback or STA auth-timeout before ever reaching a real "connected"
// event), so the shortfall only surfaced once a board with reliable Wi-Fi
// exercised it -- real measured peak need ~10048 bytes.
//
// This value was tuned three times against real hardware. 16384 fit a
// non-production build but not the PRODUCTION + Flash-Encryption profile,
// where only ~12.3KB of DMA-capable heap remained at this point in boot,
// so xTaskCreateStatic() failed closed and service_runtime never started
// at all. 11264 fit both, but was then itself overflowed (by ~1240 bytes)
// on the network-up persistence path -- which only became reachable at
// all once the real cause of that heap shortage was found and fixed:
// MqttBridge's publication queue was holding ~85KB of permanently
// reserved .bss (see mqtt_bridge.hpp). With that freed, this profile now
// boots with ~144KB of heap instead of ~66KB, so a genuinely comfortable
// stack is affordable again -- 16384 leaves real margin over the deepest
// path measured so far (~12.5KB, save() -> probe_slot()) rather than
// sitting ~1KB under a ceiling.
constexpr uint32_t kRuntimeTaskStackSize = 16384U;
constexpr UBaseType_t kRuntimeTaskPriority = 6U;
constexpr TickType_t kRuntimeTaskPeriodTicks = pdMS_TO_TICKS(20);
constexpr const char* kScanWorkerTaskName = "wifi_scan_worker";
constexpr uint32_t kScanWorkerTaskStackSize = 4608U;
constexpr UBaseType_t kScanWorkerTaskPriority = 5U;
constexpr const char* kOtaWorkerTaskName = "ota_worker";
constexpr uint32_t kOtaWorkerTaskStackSize = 8192U;
constexpr UBaseType_t kOtaWorkerTaskPriority = 5U;
constexpr const char* kRcpWorkerTaskName = "rcp_worker";
constexpr uint32_t kRcpWorkerTaskStackSize = 4096U;
constexpr UBaseType_t kRcpWorkerTaskPriority = 5U;

bool should_start_ota_worker() noexcept {
#if CONFIG_ZGW_OTA_ENABLED
    return true;
#else
    return false;
#endif
}

// Real, hardware-found fix: plain xTaskCreate()'s stack allocator can
// silently fall back to LP-RAM (0x50000000, a ~16KB region meant for
// ULP/RTC-domain code, not general task stacks) when the preferred
// internal-SRAM pool is fragmented enough at the moment of allocation --
// xTaskCreate() has no way to refuse that fallback and returns pdPASS
// either way. Found via a real "Stack protection fault" on real ESP32-C6
// hardware, reported inside the "service_runtime" task
// (kRuntimeTaskStackSize) with stack bounds landing inside the LP-RAM
// region -- the first time this project's HIL testing ever exercised a
// real, successful Wi-Fi station connection (every earlier HIL round
// fell back to AP-only mode, consuming noticeably less internal SRAM by
// this point in boot). xTaskCreateStatic() with a caller-supplied,
// explicitly MALLOC_CAP_INTERNAL-allocated stack buffer makes an
// internal-SRAM shortage fail loudly (task creation refused, the same
// fail-closed contract every other allocation failure in this function
// already has) instead of silently degrading into a memory region too
// small to safely host a deeply-nested C++ call stack. On failure,
// `*out_stack_buffer` is left untouched (nullptr) -- the caller must not
// free it.
TaskHandle_t create_task_pinned_to_internal_stack(
    TaskFunction_t task_code,
    const char* name,
    uint32_t stack_size_bytes,
    void* arg,
    UBaseType_t priority,
    StackType_t** out_stack_buffer,
    StaticTask_t* tcb_buffer) noexcept {
    StackType_t* stack_buffer = static_cast<StackType_t*>(hal_alloc_internal_sram(stack_size_bytes));
    if (stack_buffer == nullptr) {
        return nullptr;
    }
    TaskHandle_t handle = xTaskCreateStatic(task_code, name, stack_size_bytes, arg, priority, stack_buffer, tcb_buffer);
    if (handle == nullptr) {
        hal_free_internal_sram(stack_buffer);
        return nullptr;
    }
    *out_stack_buffer = stack_buffer;
    return handle;
}
#endif

CommandSubmitStatus map_core_submit_status(core::CoreError error) noexcept {
    switch (error) {
        case core::CoreError::kOk:
            return CommandSubmitStatus::kAccepted;
        case core::CoreError::kInvalidArgument:
            return CommandSubmitStatus::kInvalidArgument;
        case core::CoreError::kBusy:
            return CommandSubmitStatus::kBusy;
        case core::CoreError::kNoCapacity:
            return CommandSubmitStatus::kNoCapacity;
        case core::CoreError::kNotFound:
        case core::CoreError::kTimeout:
        case core::CoreError::kInternal:
        default:
            return CommandSubmitStatus::kInternal;
    }
}

uint32_t clamp_force_remove_timeout(uint32_t timeout_ms) noexcept {
    if (timeout_ms < kForceRemoveMinTimeoutMs) {
        return kForceRemoveDefaultTimeoutMs;
    }
    if (timeout_ms > kForceRemoveMaxTimeoutMs) {
        return kForceRemoveMaxTimeoutMs;
    }
    return timeout_ms;
}

// Values that change all day long. Saving each one would wear out the flash.
bool is_frequent_reading(const core::CoreEvent& event) noexcept {
    return event.type == core::CoreEventType::kDeviceTelemetryUpdated &&
           event.telemetry_kind != core::CoreTelemetryKind::kContactIasZoneStatus;
}

bool is_power_state(const ZigbeeRawAttributeReport& report) noexcept {
    return report.cluster_id == 0x0006U && report.attribute_id == 0x0000U;
}

bool decode_raw_u32_le(const ZigbeeRawAttributeReport& report, uint32_t* out_value) noexcept {
    if (out_value == nullptr) {
        return false;
    }

    *out_value = 0U;
    if (report.payload_len == 0U) {
        return true;
    }
    if (report.payload == nullptr || report.payload_len > 4U) {
        return false;
    }

    uint32_t value = 0U;
    for (uint8_t i = 0; i < report.payload_len; ++i) {
        value |= static_cast<uint32_t>(report.payload[i]) << (8U * i);
    }
    *out_value = value;
    return true;
}

bool decode_temperature_centi_c(
    const ZigbeeRawAttributeReport& report,
    int16_t* out_temp_centi_c,
    bool* out_valid) noexcept {
    if (out_temp_centi_c == nullptr || out_valid == nullptr) {
        return false;
    }
    if (report.payload == nullptr || report.payload_len != 2U) {
        return false;
    }

    const uint16_t raw = static_cast<uint16_t>(report.payload[0]) |
                         (static_cast<uint16_t>(report.payload[1]) << 8U);
    if (raw == 0x8000U) {
        *out_temp_centi_c = 0;
        *out_valid = false;
        return true;
    }

    *out_temp_centi_c = static_cast<int16_t>(raw);
    *out_valid = true;
    return true;
}

bool decode_ias_zone_status(
    const ZigbeeRawAttributeReport& report,
    uint32_t* out_normalized_status) noexcept {
    if (out_normalized_status == nullptr) {
        return false;
    }
    if (report.payload == nullptr || report.payload_len != 2U) {
        return false;
    }

    const uint16_t zone_status = static_cast<uint16_t>(report.payload[0]) |
                                 (static_cast<uint16_t>(report.payload[1]) << 8U);
    uint32_t normalized = 0U;
    // IAS Zone status mapping:
    // bit0 alarm1 -> contact open
    // bit2 tamper -> tamper true
    // bit3 battery -> battery low true
    if ((zone_status & (1U << 0U)) != 0U) {
        normalized |= 0x01U;
    }
    if ((zone_status & (1U << 2U)) != 0U) {
        normalized |= 0x02U;
    }
    if ((zone_status & (1U << 3U)) != 0U) {
        normalized |= 0x04U;
    }

    *out_normalized_status = normalized;
    return true;
}

bool decode_battery_percent(
    const ZigbeeRawAttributeReport& report,
    int32_t* out_percent,
    bool* out_valid) noexcept {
    if (out_percent == nullptr || out_valid == nullptr) {
        return false;
    }
    if (report.payload == nullptr || report.payload_len != 1U) {
        return false;
    }

    const uint8_t raw = report.payload[0];
    if (raw == 0xFFU) {
        *out_percent = 0;
        *out_valid = false;
        return true;
    }

    const uint32_t percent = static_cast<uint32_t>(raw) / 2U;
    *out_percent = static_cast<int32_t>(percent > 100U ? 100U : percent);
    *out_valid = true;
    return true;
}

bool decode_battery_voltage_mv(
    const ZigbeeRawAttributeReport& report,
    int32_t* out_mv,
    bool* out_valid) noexcept {
    if (out_mv == nullptr || out_valid == nullptr) {
        return false;
    }
    if (report.payload == nullptr || report.payload_len != 1U) {
        return false;
    }

    const uint8_t raw = report.payload[0];
    if (raw == 0xFFU) {
        *out_mv = 0;
        *out_valid = false;
        return true;
    }

    *out_mv = static_cast<int32_t>(static_cast<uint32_t>(raw) * 100U);
    *out_valid = true;
    return true;
}

bool reporting_profile_equal(
    const ConfigManager::ReportingProfile& lhs,
    const ConfigManager::ReportingProfile& rhs) noexcept {
    return lhs.in_use == rhs.in_use &&
           lhs.key.device_id == rhs.key.device_id &&
           lhs.key.endpoint == rhs.key.endpoint &&
           lhs.key.cluster_id == rhs.key.cluster_id &&
           lhs.min_interval_seconds == rhs.min_interval_seconds &&
           lhs.max_interval_seconds == rhs.max_interval_seconds &&
           lhs.reportable_change == rhs.reportable_change &&
           lhs.capability_flags == rhs.capability_flags;
}

// Resolves the canonical GatewayId (FD-17) from the HAL-owned factory base
// MAC. A HAL read failure yields a default-constructed (invalid)
// GatewayId rather than a fabricated value -- callers must check valid().
common::GatewayId resolve_gateway_id() noexcept {
    uint8_t mac[HAL_IDENTITY_BASE_MAC_LEN]{};
    if (hal_identity_get_factory_base_mac(mac) != 0) {
        return common::GatewayId{};
    }
    std::array<uint8_t, common::GatewayId::kByteLength> bytes{};
    static_assert(
        common::GatewayId::kByteLength == HAL_IDENTITY_BASE_MAC_LEN,
        "GatewayId byte length must match the HAL factory base MAC length");
    std::memcpy(bytes.data(), mac, bytes.size());
    return common::GatewayId(bytes);
}

}  // namespace

ServiceRuntime::ServiceRuntime(core::CoreRegistry& registry, EffectExecutor& effect_executor) noexcept
    : registry_(&registry),
      effect_executor_(&effect_executor),
      gateway_id_(resolve_gateway_id()),
      read_model_coordinator_(registry, matter_endpoint_registry_),
      state_persistence_coordinator_(registry),
      zigbee_lifecycle_coordinator_(network_policy_manager_, device_manager_) {
    matter_endpoint_registry_.load();
    reload_config_bootstrap_state();
    mqtt_status_cache_.last_connect_error = NetworkApiSnapshot::MqttConnectionError::kNone;
    zigbee_lifecycle_coordinator_.set_join_window_cache(false, 0U);
    notify_read_models_from_runtime_stats();
    notify_read_models_from_core_snapshot();
}

void ServiceRuntime::reload_config_bootstrap_state() noexcept {
    (void)config_manager_.load();
    config_timeout_ms_cache_.store(config_manager_.command_timeout_ms(), std::memory_order_relaxed);
    config_max_retries_cache_.store(config_manager_.max_command_retries(), std::memory_order_relaxed);
    config_zigbee_channel_cache_.store(config_manager_.zigbee_channel(), std::memory_order_relaxed);
    notify_read_models_from_config_cache();
}

void ServiceRuntime::set_zigbee_channel_cache(uint8_t channel) noexcept {
    if (zigbee_channel_cache_.exchange(channel, std::memory_order_relaxed) != channel) {
        notify_read_models_from_config_cache();
    }
}

void ServiceRuntime::set_join_window_cache(bool open, uint16_t seconds_left) noexcept {
    zigbee_lifecycle_coordinator_.set_join_window_cache(open, seconds_left);
}

bool ServiceRuntime::persist_current_core_state() noexcept {
    return state_persistence_coordinator_.persist_current_core_state();
}

bool ServiceRuntime::restore_persisted_core_state() noexcept {
    const bool restored = state_persistence_coordinator_.restore_persisted_core_state();
    if (restored) {
        notify_read_models_from_core_snapshot();
    }
    return restored;
}

#ifdef ESP_PLATFORM
void ServiceRuntime::runtime_task_entry(void* arg) {
    ServiceRuntime* runtime = static_cast<ServiceRuntime*>(arg);
    if (runtime == nullptr) {
        vTaskDelete(nullptr);
        return;
    }

    if (runtime->state_persistence_coordinator_.consume_restore_pending()) {
        (void)runtime->restore_persisted_core_state();
    }

    const TickType_t delay_ticks = kRuntimeTaskPeriodTicks > 0 ? kRuntimeTaskPeriodTicks : 1U;
    for (;;) {
        const uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
        hal_zigbee_poll();
        (void)runtime->process_pending();
        (void)runtime->tick(now_ms);
        vTaskDelay(delay_ticks);
    }
}
#endif

bool ServiceRuntime::push_event(const core::CoreEvent& event) noexcept {
    RuntimeLockGuard guard(ingress_lock_);
    if (queue_count_ >= kEventQueueCapacity) {
        (void)dropped_ingress_events_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    event_queue_[queue_tail_] = event;
    queue_tail_ = (queue_tail_ + 1U) % kEventQueueCapacity;
    ++queue_count_;
    return true;
}

bool ServiceRuntime::pop_event(core::CoreEvent* out) noexcept {
    RuntimeLockGuard guard(ingress_lock_);
    if (out == nullptr || queue_count_ == 0) {
        return false;
    }

    *out = event_queue_[queue_head_];
    queue_head_ = (queue_head_ + 1U) % kEventQueueCapacity;
    --queue_count_;
    return true;
}

uint32_t ServiceRuntime::next_operation_request_id() noexcept {
    return operation_result_store_.next_request_id();
}

bool ServiceRuntime::post_event(const core::CoreEvent& event) noexcept {
    return push_event(event);
}

bool ServiceRuntime::queue_network_result(const NetworkResult& result) noexcept {
    return operation_result_store_.publish_network_result(result);
}

bool ServiceRuntime::queue_ota_result(const OtaResult& result) noexcept {
    return operation_result_store_.publish_ota_result(result);
}

bool ServiceRuntime::queue_rcp_update_result(const RcpUpdateResult& result) noexcept {
    return operation_result_store_.publish_rcp_update_result(result);
}

void ServiceRuntime::note_network_operation_poll_status(
    uint32_t request_id,
    NetworkOperationPollStatus status) noexcept {
    operation_result_store_.note_network_poll_status(request_id, status);
}

void ServiceRuntime::note_ota_poll_status(uint32_t request_id, OtaPollStatus status) noexcept {
    SR_LOGI("OTA poll status request_id=%" PRIu32 " status=%u", request_id, static_cast<unsigned>(status));
    operation_result_store_.note_ota_poll_status(request_id, status);
}

void ServiceRuntime::note_rcp_update_poll_status(uint32_t request_id, RcpUpdatePollStatus status) noexcept {
    operation_result_store_.note_rcp_update_poll_status(request_id, status);
}

CommandSubmitStatus ServiceRuntime::post_device_power_request(const DevicePowerCommandRequest& request) noexcept {
    core::CoreCommand command{};
    command.type = core::CoreCommandType::kSetDevicePower;
    command.correlation_id = request.correlation_id;
    command.device_short_addr = request.short_addr;
    command.desired_power_on = request.desired_power_on;
    command.issued_at_ms = request.issued_at_ms;
    return map_core_submit_status(post_command(command));
}

CommandSubmitStatus ServiceRuntime::post_network_refresh_request(
    uint32_t correlation_id,
    uint32_t issued_at_ms) noexcept {
    core::CoreCommand command{};
    command.type = core::CoreCommandType::kRefreshNetwork;
    command.correlation_id = correlation_id;
    command.issued_at_ms = issued_at_ms;
    return map_core_submit_status(post_command(command));
}

core::CoreError ServiceRuntime::post_command(const core::CoreCommand& command) noexcept {
    if (command.type == core::CoreCommandType::kUpdateReportingProfile) {
        if (command.correlation_id == core::kNoCorrelationId) {
            return core::CoreError::kInvalidArgument;
        }

        if (command.device_short_addr == 0U ||
            command.device_short_addr == core::kUnknownDeviceShortAddr ||
            command.reporting_endpoint == 0U ||
            command.reporting_cluster_id == 0U) {
            return core::CoreError::kInvalidArgument;
        }

        if (command.reporting_max_interval_seconds == 0U ||
            command.reporting_min_interval_seconds > command.reporting_max_interval_seconds) {
            return core::CoreError::kInvalidArgument;
        }

        const core::DeviceId device_id = resolve_device_id_for_short_addr(command.device_short_addr);
        if (!device_id.valid()) {
            return core::CoreError::kInvalidArgument;
        }

        ConfigManager::ReportingProfile profile{};
        profile.in_use = true;
        profile.key.device_id = device_id;
        profile.key.endpoint = command.reporting_endpoint;
        profile.key.cluster_id = command.reporting_cluster_id;
        profile.min_interval_seconds = command.reporting_min_interval_seconds;
        profile.max_interval_seconds = command.reporting_max_interval_seconds;
        profile.reportable_change = command.reporting_reportable_change;
        profile.capability_flags = command.reporting_capability_flags;

        ConfigManager::ReportingProfile existing{};
        if (config_manager_.get_reporting_profile(profile.key, &existing) && reporting_profile_equal(existing, profile)) {
            return core::CoreError::kOk;
        }

        if (!post_reporting_profile_write(profile)) {
            return core::CoreError::kNoCapacity;
        }
        return core::CoreError::kOk;
    }

    return command_manager_.post_command(*this, command);
}

core::CoreError ServiceRuntime::submit_command(const core::CoreCommand& command) noexcept {
    // Backward-compatible API: command submission is now always ingress-queued.
    return post_command(command);
}

core::CoreError ServiceRuntime::handle_command_result(const core::CoreCommandResult& result) noexcept {
    return command_manager_.handle_command_result(*this, result);
}

bool ServiceRuntime::post_config_write(const ConfigWriteRequest& request) noexcept {
    return persistence_manager_.post_config_write(*this, request);
}

bool ServiceRuntime::post_reporting_profile_write(const ConfigManager::ReportingProfile& profile) noexcept {
    return persistence_manager_.post_reporting_profile_write(*this, profile);
}

bool ServiceRuntime::post_network_scan(uint32_t request_id) noexcept {
    if (request_id == 0) {
        return false;
    }

    NetworkRequest request{};
    request.request_id = request_id;
    request.operation = NetworkOperationType::kScan;
    const bool queued = network_manager_.enqueue_request(*this, request);
    if (queued) {
        operation_result_store_.note_network_poll_status(request_id, NetworkOperationPollStatus::kScanQueued);
    }
    return queued;
}

bool ServiceRuntime::post_network_connect(
    uint32_t request_id,
    const char* ssid,
    const char* password,
    bool save_credentials) noexcept {
    if (request_id == 0 || ssid == nullptr || ssid[0] == '\0') {
        return false;
    }

    NetworkRequest request{};
    request.request_id = request_id;
    request.operation = NetworkOperationType::kConnect;
    request.save_credentials = save_credentials;
    std::strncpy(request.ssid, ssid, sizeof(request.ssid) - 1U);
    if (password != nullptr) {
        std::strncpy(request.password, password, sizeof(request.password) - 1U);
    }

    return network_manager_.enqueue_request(*this, request);
}

bool ServiceRuntime::post_network_credentials_status(uint32_t request_id) noexcept {
    if (request_id == 0) {
        return false;
    }

    NetworkRequest request{};
    request.request_id = request_id;
    request.operation = NetworkOperationType::kCredentialsStatus;
    return network_manager_.enqueue_request(*this, request);
}

bool ServiceRuntime::post_mqtt_status(const MqttStatusSnapshot& snapshot) noexcept {
    RuntimeLockGuard guard(ingress_lock_);
    pending_mqtt_status_update_.snapshot = snapshot;
    pending_mqtt_status_update_.snapshot.broker_endpoint_summary.back() = '\0';
    pending_mqtt_status_update_.present = true;
    return true;
}

OtaSubmitStatus ServiceRuntime::post_ota_start(const OtaStartRequest& request) noexcept {
    if (rcp_update_manager_.has_pending_or_busy()) {
        return OtaSubmitStatus::kBusy;
    }
#ifdef ESP_PLATFORM
    // See the knownConditionTrueFalse note in ensure_ota_worker_started():
    // its return value depends on a Kconfig macro cppcheck cannot resolve.
    // cppcheck-suppress knownConditionTrueFalse
    if (!ensure_ota_worker_started()) {
        SR_LOGW("OTA request rejected: worker start failed");
        return OtaSubmitStatus::kBusy;
    }
#endif
    return ota_manager_.enqueue_request(*this, request);
}

RcpUpdateSubmitStatus ServiceRuntime::post_rcp_update_start(const RcpUpdateRequest& request) noexcept {
    if (ota_manager_.has_pending_or_busy()) {
        return RcpUpdateSubmitStatus::kConflict;
    }
    return rcp_update_manager_.enqueue_request(*this, request);
}

bool ServiceRuntime::post_open_join_window(uint32_t request_id, uint16_t duration_seconds) noexcept {
    if (request_id == 0 || duration_seconds == 0U) {
        return false;
    }

    NetworkRequest request{};
    request.request_id = request_id;
    request.operation = NetworkOperationType::kOpenJoinWindow;
    request.join_window_seconds = duration_seconds;
    return network_manager_.enqueue_request(*this, request);
}

bool ServiceRuntime::post_zigbee_join_candidate(uint16_t short_addr, const core::DeviceId& device_id) noexcept {
    return zigbee_lifecycle_coordinator_.handle_join_candidate(*this, short_addr, device_id, monotonic_now_ms());
}

bool ServiceRuntime::post_zigbee_device_found(uint16_t short_addr, const core::DeviceId& device_id) noexcept {
    return zigbee_lifecycle_coordinator_.handle_device_found(*this, short_addr, device_id);
}

void ServiceRuntime::note_device_heard(uint16_t short_addr) noexcept {
    if (device_presence_monitor_.note_heard(short_addr, monotonic_now_ms())) {
        (void)zigbee_lifecycle_coordinator_.handle_device_back(*this, short_addr);
    }
}

void ServiceRuntime::note_device_doubt(uint16_t short_addr) noexcept {
    device_presence_monitor_.note_doubt(short_addr, monotonic_now_ms());
}

void ServiceRuntime::note_power_confirmed(uint16_t short_addr, bool on) noexcept {
    power_report_guard_.note_confirmed(short_addr, on, monotonic_now_ms());
}

void ServiceRuntime::post_zigbee_device_checked(uint16_t short_addr, bool answered, bool always_listens) noexcept {
    if (device_presence_monitor_.note_answer(short_addr, answered, always_listens)) {
        (void)zigbee_lifecycle_coordinator_.handle_device_back(*this, short_addr);
    }
}

void ServiceRuntime::post_zigbee_device_unavailable(uint16_t short_addr) noexcept {
    note_device_doubt(short_addr);
}

core::DeviceId ServiceRuntime::resolve_device_id_for_short_addr(uint16_t short_addr) noexcept {
    DeviceLocatorEntry entry{};
    if (device_locator_registry_.find_by_short_addr(short_addr, &entry)) {
        return entry.device_id;
    }
    return core::DeviceId{};
}

ServiceRuntimeApi::DeviceIdResolveStatus ServiceRuntime::resolve_short_addr_for_device_id_hex(
    const char* device_id_hex, uint16_t* out_short_addr) noexcept {
    if (device_id_hex == nullptr || out_short_addr == nullptr) {
        return DeviceIdResolveStatus::kMalformedHex;
    }

    core::DeviceId device_id{};
    if (!core::DeviceId::parse(device_id_hex, std::strlen(device_id_hex), &device_id)) {
        return DeviceIdResolveStatus::kMalformedHex;
    }

    if (registry_ == nullptr) {
        return DeviceIdResolveStatus::kUnknownDevice;
    }
    core::CoreRegistry::SnapshotRef snapshot{};
    if (!registry_->pin_current(&snapshot) || !snapshot.valid()) {
        return DeviceIdResolveStatus::kUnknownDevice;
    }
    const bool device_known = std::any_of(
        snapshot.state->devices.begin(), snapshot.state->devices.end(),
        [&device_id](const core::CoreDeviceRecord& device) {
            return device.device_id.valid() && device.device_id == device_id;
        });
    registry_->release_snapshot(&snapshot);
    if (!device_known) {
        return DeviceIdResolveStatus::kUnknownDevice;
    }

    DeviceLocatorEntry entry{};
    if (!device_locator_registry_.find_by_device_id(device_id, &entry) ||
        entry.status != DeviceLocatorStatus::kOnline) {
        return DeviceIdResolveStatus::kNoCurrentLocator;
    }

    *out_short_addr = entry.short_addr;
    return DeviceIdResolveStatus::kResolved;
}

DeviceNameResult ServiceRuntime::set_device_name(const char* device_id_hex, const char* name) noexcept {
    core::DeviceId device_id{};
    if (device_id_hex == nullptr || !core::DeviceId::parse(device_id_hex, std::strlen(device_id_hex), &device_id)) {
        return DeviceNameResult::kUnknownDevice;
    }
    core::CoreRegistry::SnapshotRef snapshot{};
    if (!registry_->pin_current(&snapshot) || !snapshot.valid()) {
        return DeviceNameResult::kStorageFailed;
    }
    const bool device_known = std::any_of(
        snapshot.state->devices.begin(), snapshot.state->devices.end(),
        [&device_id](const core::CoreDeviceRecord& device) { return device.device_id == device_id; });
    const DeviceNameResult result = device_known && device_id.valid()
                                        ? device_name_store_.set(device_id, name, *snapshot.state)
                                        : DeviceNameResult::kUnknownDevice;
    registry_->release_snapshot(&snapshot);
    return result;
}

bool ServiceRuntime::get_device_name(const char* device_id_hex, char* out, std::size_t out_capacity) const noexcept {
    if (out == nullptr || out_capacity == 0U) {
        return false;
    }
    out[0] = '\0';
    core::DeviceId device_id{};
    return device_id_hex != nullptr &&
           core::DeviceId::parse(device_id_hex, std::strlen(device_id_hex), &device_id) &&
           device_name_store_.get(device_id, out, out_capacity);
}

void ServiceRuntime::post_zigbee_device_endpoint(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    const uint16_t* server_clusters,
    uint8_t count) noexcept {
    if (!device_setup_coordinator_.note_endpoint(correlation_id, endpoint, server_clusters, count)) {
        return;  // late, the device may have left
    }
    // Here and not after the interview: it may end without some of the endpoints.
    (void)device_descriptor_store_.mark_pending(short_addr);
    for (uint8_t i = 0; server_clusters != nullptr && i < count; ++i) {
        uint16_t cluster_id = 0U;
        std::memcpy(&cluster_id, server_clusters + i, sizeof(cluster_id));
        if (cluster_id == kTuyaPrivateClusterId) {
            (void)device_descriptor_store_.mark_tuya_cluster(short_addr);
        }
        if (cluster_id == 0x0006U) {
            (void)device_descriptor_store_.mark_on_off_cluster(short_addr);
        }
    }
}

bool ServiceRuntime::post_zigbee_interview_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    ZigbeeResult result) noexcept {
    // Not after a late answer: its endpoints were ignored.
    if (device_setup_coordinator_.note_result(correlation_id, result) && result == ZigbeeResult::kSuccess &&
        device_setup_coordinator_.all_endpoints_described()) {
        (void)device_descriptor_store_.mark_clusters_complete(short_addr);
    }
    if (short_addr == core::kUnknownDeviceShortAddr || short_addr == 0x0000U || result != ZigbeeResult::kSuccess) {
        return false;
    }

    core::CoreEvent event{};
    event.type = core::CoreEventType::kDeviceInterviewCompleted;
    event.device_id = resolve_device_id_for_short_addr(short_addr);
    event.device_short_addr = short_addr;
    return push_event(event);
}

bool ServiceRuntime::post_zigbee_bind_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    ZigbeeResult result) noexcept {
    (void)device_setup_coordinator_.note_result(correlation_id, result);
    if (short_addr == core::kUnknownDeviceShortAddr || short_addr == 0x0000U || result != ZigbeeResult::kSuccess) {
        return false;
    }

    core::CoreEvent event{};
    event.type = core::CoreEventType::kDeviceBindingReady;
    event.device_id = resolve_device_id_for_short_addr(short_addr);
    event.device_short_addr = short_addr;
    return push_event(event);
}

bool ServiceRuntime::post_zigbee_configure_reporting_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    ZigbeeResult result) noexcept {
    (void)device_setup_coordinator_.note_result(correlation_id, result);
    if (short_addr == core::kUnknownDeviceShortAddr || short_addr == 0x0000U || result != ZigbeeResult::kSuccess) {
        return false;
    }

    core::CoreEvent event{};
    event.type = core::CoreEventType::kDeviceReportingConfigured;
    event.device_id = resolve_device_id_for_short_addr(short_addr);
    event.device_short_addr = short_addr;
    return push_event(event);
}

bool ServiceRuntime::post_zigbee_read_attribute_result(
    uint32_t correlation_id,
    const ZigbeeReadAttributeResult& result) noexcept {
    (void)device_setup_coordinator_.note_result(correlation_id, result.result);
    const bool success = result.result == ZigbeeResult::kSuccess;

    static constexpr uint16_t kBasicClusterId = 0x0000U;
    static constexpr uint16_t kManufacturerNameAttrId = 0x0004U;
    static constexpr uint16_t kModelIdentifierAttrId = 0x0005U;

    if (result.short_addr == core::kUnknownDeviceShortAddr || result.short_addr == 0x0000U) {
        return false;
    }

    if (result.cluster_id != kBasicClusterId) {
        if (!success || result.value == nullptr || result.value_len == 0U) {
            return true;  // the device does not have this value
        }
        ZigbeeRawAttributeReport report{};
        report.short_addr = result.short_addr;
        report.endpoint = result.endpoint;
        report.cluster_id = result.cluster_id;
        report.attribute_id = result.attribute_id;
        report.payload = result.value;
        report.payload_len = result.value_len;
        uint32_t value = 0U;
        if (is_power_state(report) && decode_raw_u32_le(report, &value) &&
            !power_report_guard_.note_answer(correlation_id, value != 0U, monotonic_now_ms())) {
            note_device_heard(report.short_addr);
            return true;
        }
        return post_zigbee_attribute_report_raw(report);
    }

    if (!success || result.value == nullptr || result.value_len == 0U) {
        SR_LOGW(
            "Identity read failed short_addr=0x%04x attr=0x%04x",
            static_cast<unsigned>(result.short_addr),
            static_cast<unsigned>(result.attribute_id));
        return true;
    }

    // ZCL char string: first byte is length, followed by string bytes.
    const uint8_t zcl_str_len = result.value[0];
    const char* str_data = reinterpret_cast<const char*>(result.value + 1U);
    const std::size_t available = (result.value_len > 1U) ? static_cast<std::size_t>(result.value_len - 1U) : 0U;
    const std::size_t actual_len = (zcl_str_len <= available) ? zcl_str_len : available;

    if (result.attribute_id == kManufacturerNameAttrId) {
        device_descriptor_store_.store_manufacturer(result.short_addr, str_data, actual_len);
        SR_LOGI(
            "Identity manufacturer short_addr=0x%04x value=%.*s",
            static_cast<unsigned>(result.short_addr),
            static_cast<int>(actual_len),
            str_data);
    } else if (result.attribute_id == kModelIdentifierAttrId) {
        device_descriptor_store_.store_model(result.short_addr, str_data, actual_len);
        SR_LOGI(
            "Identity model short_addr=0x%04x value=%.*s",
            static_cast<unsigned>(result.short_addr),
            static_cast<int>(actual_len),
            str_data);
    }

    maybe_start_tuya_init(result.short_addr);
    return true;
}

void ServiceRuntime::maybe_start_tuya_init(uint16_t short_addr) noexcept {
    if (tuya_init_coordinator_.status(short_addr) != TuyaInitStatus::kNotStarted) {
        return;
    }
    DeviceDescriptorEntry identity{};
    if (!device_descriptor_store_.find(short_addr, &identity) || !identity.has_tuya_cluster ||
        identity.status != DeviceDescriptorStatus::kResolved) {
        return;
    }
    TuyaFingerprint fp{};
    fp.manufacturer = identity.manufacturer.data();
    fp.model = identity.model.data();
    fp.endpoint = 1;
    if (!tuya_translator_.has_plugin(fp)) {
        return;
    }
    TuyaInitPlan plan = tuya_translator_.get_init_plan(fp);
    tuya_init_coordinator_.notify_device_resolved(short_addr, plan);
    SR_LOGI(
        "Tuya init started short_addr=0x%04x steps=%u",
        static_cast<unsigned>(short_addr),
        static_cast<unsigned>(plan.step_count));
}

bool ServiceRuntime::try_route_tuya_init_result(const core::CoreCommandResult& result) noexcept {
    if (result.correlation_id < kTuyaInitCorrelationIdBase) {
        return false;
    }
    const bool success = (result.type == core::CoreCommandResultType::kSuccess);
    return tuya_init_coordinator_.notify_ack(result.correlation_id, success);
}

bool ServiceRuntime::try_tuya_translate(const ZigbeeRawAttributeReport& report, uint32_t now_ms) noexcept {
    const core::DeviceId device_id = resolve_device_id_for_short_addr(report.short_addr);
    TuyaPayloadView view{};
    view.short_addr = report.short_addr;
    view.endpoint = report.endpoint;
    view.cluster_id = report.cluster_id;
    view.data = report.payload;
    view.data_len = report.payload_len;

    TuyaFingerprint fingerprint{};
    DeviceDescriptorEntry identity{};
    if (device_descriptor_store_.find(report.short_addr, &identity) &&
        identity.status == DeviceDescriptorStatus::kResolved) {
        fingerprint.manufacturer = identity.manufacturer.data();
        fingerprint.model = identity.model.data();
    }
    fingerprint.endpoint = report.endpoint;

    TuyaTranslateResult tr = tuya_translator_.translate(view, fingerprint);
    if (!tr.routed) {
        return false;
    }

    if (!tr.plugin_found || !tr.plugin_result.handled) {
        SR_LOGI(
            "Tuya 0xEF00 unhandled short_addr=0x%04x parsed=%d plugin=%d",
            static_cast<unsigned>(report.short_addr),
            tr.parsed ? 1 : 0,
            tr.plugin_found ? 1 : 0);
        return true;
    }

    for (uint8_t i = 0; i < tr.plugin_result.output_count; ++i) {
        const TuyaNormalizedOutput& out = tr.plugin_result.outputs[i];
        core::CoreEvent event{};
        event.type = core::CoreEventType::kDeviceTelemetryUpdated;
        event.device_short_addr = report.short_addr;
        event.device_id = device_id;
        event.value_u32 = now_ms;
        event.telemetry_valid = out.valid;

        switch (out.kind) {
            case TuyaNormalizedKind::kTemperatureCentiC:
                event.telemetry_kind = core::CoreTelemetryKind::kTemperatureCentiC;
                event.telemetry_i32 = out.value;
                break;
            case TuyaNormalizedKind::kContactOpen:
                event.telemetry_kind = core::CoreTelemetryKind::kContactIasZoneStatus;
                /* IAS zone status bit 0 = alarm1 = contact open. */
                event.telemetry_i32 = out.value ? 1 : 0;
                break;
            case TuyaNormalizedKind::kOccupancy:
                event.telemetry_kind = core::CoreTelemetryKind::kOccupancy;
                event.telemetry_i32 = out.value;
                break;
            case TuyaNormalizedKind::kBatteryPercent:
                event.telemetry_kind = core::CoreTelemetryKind::kBatteryPercent;
                event.telemetry_i32 = out.value;
                break;
            case TuyaNormalizedKind::kPowerOn:
                event.type = core::CoreEventType::kAttributeReported;
                event.cluster_id = 0x0006U;
                event.attribute_id = 0x0000U;
                event.value_u32 = out.value ? 1U : 0U;
                event.value_bool = (out.value != 0);
                break;
            case TuyaNormalizedKind::kNone:
            default:
                continue;
        }

        if (!push_event(event)) {
            return false;
        }
    }

    return true;
}

bool ServiceRuntime::try_execute_tuya_on_off(const core::CoreEffect& effect, bool* routed) noexcept {
    *routed = false;

    // The same Tuya models exist with ordinary On/Off only: ask what the device has.
    DeviceDescriptorEntry identity{};
    if (!device_descriptor_store_.find(effect.device_short_addr, &identity) || !identity.has_tuya_cluster ||
        identity.status != DeviceDescriptorStatus::kResolved) {
        return false;
    }

    TuyaFingerprint fp{};
    fp.manufacturer = identity.manufacturer.data();
    fp.model = identity.model.data();
    fp.endpoint = 1;

    TuyaCommandRequest request{};
    request.kind = TuyaNormalizedKind::kPowerOn;
    request.value = effect.arg_bool ? 1 : 0;

    TuyaCommandEncodeResult encode = tuya_translator_.encode_command(fp, request);
    if (!encode.plugin_found || !encode.dp_command.supported) {
        return false;
    }

    // Not sent (the board cannot do it yet): the caller tries ordinary On/Off.
    *routed = hal_zigbee_send_tuya_dp(
               effect.correlation_id,
               effect.device_short_addr,
               encode.dp_command.endpoint,
               encode.dp_command.dp_id,
               static_cast<uint8_t>(encode.dp_command.dp_type),
               encode.dp_command.value,
               encode.dp_command.value_len) == HAL_ZIGBEE_STATUS_OK;
    return *routed;
}

bool ServiceRuntime::post_zigbee_attribute_report_raw(const ZigbeeRawAttributeReport& report) noexcept {
    if (report.short_addr == core::kUnknownDeviceShortAddr || report.short_addr == 0x0000U) {
        return false;
    }
    device_setup_coordinator_.note_heard(report.short_addr);
    note_device_heard(report.short_addr);  // first: a device that is back goes online before its report
    const uint32_t now_ms = monotonic_now_ms();
    const core::DeviceId device_id = resolve_device_id_for_short_addr(report.short_addr);

    if (report.has_lqi) {
        core::CoreEvent lqi_event{};
        lqi_event.type = core::CoreEventType::kDeviceTelemetryUpdated;
        lqi_event.device_short_addr = report.short_addr;
        lqi_event.device_id = device_id;
        lqi_event.value_u32 = now_ms;
        lqi_event.telemetry_kind = core::CoreTelemetryKind::kLqi;
        lqi_event.telemetry_i32 = static_cast<int32_t>(report.lqi);
        lqi_event.telemetry_valid = true;
        if (!push_event(lqi_event)) {
            return false;
        }
    }

    if (report.has_rssi) {
        core::CoreEvent rssi_event{};
        rssi_event.type = core::CoreEventType::kDeviceTelemetryUpdated;
        rssi_event.device_short_addr = report.short_addr;
        rssi_event.device_id = device_id;
        rssi_event.value_u32 = now_ms;
        rssi_event.telemetry_kind = core::CoreTelemetryKind::kRssiDbm;
        rssi_event.telemetry_i32 = static_cast<int32_t>(report.rssi_dbm);
        rssi_event.telemetry_valid = true;
        if (!push_event(rssi_event)) {
            return false;
        }
    }

    if (report.cluster_id == kTuyaPrivateClusterId) {
        return try_tuya_translate(report, now_ms);
    }

    if (report.cluster_id == 0x0402U && report.attribute_id == 0x0000U) {
        int16_t temperature_centi_c = 0;
        bool temperature_valid = false;
        if (!decode_temperature_centi_c(report, &temperature_centi_c, &temperature_valid)) {
            return false;
        }

        core::CoreEvent event{};
        event.type = core::CoreEventType::kDeviceTelemetryUpdated;
        event.device_short_addr = report.short_addr;
        event.device_id = device_id;
        event.value_u32 = now_ms;
        event.telemetry_kind = core::CoreTelemetryKind::kTemperatureCentiC;
        event.telemetry_i32 = static_cast<int32_t>(temperature_centi_c);
        event.telemetry_valid = temperature_valid;
        return push_event(event);
    }

    if (report.cluster_id == 0x0500U && report.attribute_id == 0x0002U) {
        uint32_t normalized_status = 0U;
        if (!decode_ias_zone_status(report, &normalized_status)) {
            return false;
        }

        core::CoreEvent event{};
        event.type = core::CoreEventType::kDeviceTelemetryUpdated;
        event.device_short_addr = report.short_addr;
        event.device_id = device_id;
        event.value_u32 = now_ms;
        event.telemetry_kind = core::CoreTelemetryKind::kContactIasZoneStatus;
        event.telemetry_i32 = static_cast<int32_t>(normalized_status);
        event.telemetry_valid = true;
        return push_event(event);
    }

    if (report.cluster_id == 0x0001U && report.attribute_id == 0x0021U) {
        int32_t battery_percent = 0;
        bool battery_valid = false;
        if (!decode_battery_percent(report, &battery_percent, &battery_valid)) {
            return false;
        }

        core::CoreEvent event{};
        event.type = core::CoreEventType::kDeviceTelemetryUpdated;
        event.device_short_addr = report.short_addr;
        event.device_id = device_id;
        event.value_u32 = now_ms;
        event.telemetry_kind = core::CoreTelemetryKind::kBatteryPercent;
        event.telemetry_i32 = battery_percent;
        event.telemetry_valid = battery_valid;
        return push_event(event);
    }

    if (report.cluster_id == 0x0001U && report.attribute_id == 0x0020U) {
        int32_t battery_mv = 0;
        bool battery_valid = false;
        if (!decode_battery_voltage_mv(report, &battery_mv, &battery_valid)) {
            return false;
        }

        core::CoreEvent event{};
        event.type = core::CoreEventType::kDeviceTelemetryUpdated;
        event.device_short_addr = report.short_addr;
        event.device_id = device_id;
        event.value_u32 = now_ms;
        event.telemetry_kind = core::CoreTelemetryKind::kBatteryVoltageMilliV;
        event.telemetry_i32 = battery_mv;
        event.telemetry_valid = battery_valid;
        return push_event(event);
    }

    uint32_t decoded_u32 = 0U;
    if (!decode_raw_u32_le(report, &decoded_u32)) {
        return false;
    }

    core::CoreEvent event{};
    event.type = core::CoreEventType::kAttributeReported;
    event.device_short_addr = report.short_addr;
    event.device_id = device_id;
    event.cluster_id = report.cluster_id;
    event.attribute_id = report.attribute_id;
    event.value_u32 = decoded_u32;
    event.value_bool = (decoded_u32 != 0U);
    return is_power_state(report) ? power_report_guard_.post_report(*this, event, report.endpoint, now_ms)
                                  : push_event(event);
}

bool ServiceRuntime::post_remove_device(
    uint32_t request_id,
    uint16_t short_addr,
    bool force_remove,
    uint32_t force_remove_timeout_ms) noexcept {
    if (request_id == 0 || short_addr == core::kUnknownDeviceShortAddr || short_addr == 0x0000U) {
        return false;
    }

    NetworkRequest request{};
    request.request_id = request_id;
    request.operation = NetworkOperationType::kRemoveDevice;
    request.device_short_addr = short_addr;
    request.force_remove = force_remove;
    request.force_remove_timeout_ms = clamp_force_remove_timeout(force_remove_timeout_ms);
    return network_manager_.enqueue_request(*this, request);
}

bool ServiceRuntime::get_join_window_status(uint16_t* seconds_left) const noexcept {
    return zigbee_lifecycle_coordinator_.get_join_window_status(seconds_left);
}

bool ServiceRuntime::build_devices_runtime_snapshot(
    const core::CoreState& state,
    uint32_t now_ms,
    DevicesRuntimeSnapshot* out) const noexcept {
    if (out == nullptr) {
        return false;
    }

    uint16_t join_window_seconds_left = 0U;
    const bool join_window_open = zigbee_lifecycle_coordinator_.get_join_window_status(&join_window_seconds_left);
    return device_manager_.build_runtime_snapshot(
        state,
        now_ms,
        join_window_open,
        join_window_seconds_left,
        out);
}

bool ServiceRuntime::build_devices_api_snapshot(uint32_t now_ms, DevicesApiSnapshot* out) const noexcept {
    if (out == nullptr) {
        return false;
    }

    core::CoreRegistry::SnapshotRef snapshot{};
    if (!registry_->pin_current(&snapshot) || !snapshot.valid()) {
        return false;
    }

    DevicesRuntimeSnapshot runtime_snapshot{};
    const bool runtime_ok = build_devices_runtime_snapshot(*snapshot.state, now_ms, &runtime_snapshot);
    if (!runtime_ok) {
        registry_->release_snapshot(&snapshot);
        return false;
    }

    const bool built = read_model_coordinator_.publish_devices_api_snapshot(
                           *snapshot.state, runtime_snapshot, device_descriptor_store_, device_locator_registry_) &&
                       read_model_coordinator_.build_devices_api_snapshot(out);
    registry_->release_snapshot(&snapshot);
    return built;
}

bool ServiceRuntime::build_mqtt_bridge_snapshot(MqttBridgeSnapshot* out) const noexcept {
    if (!read_model_coordinator_.build_mqtt_bridge_snapshot(out)) {
        return false;
    }
    for (std::size_t i = 0; i < out->device_count && i < out->devices.size(); ++i) {
        out->devices[i].switch_support = device_descriptor_store_.switch_support(out->devices[i].short_addr);
    }
    return true;
}

bool ServiceRuntime::build_matter_bridge_snapshot(MatterBridgeSnapshot* out) const noexcept {
    return read_model_coordinator_.build_matter_bridge_snapshot(out);
}

bool ServiceRuntime::capture_core_read_model(CoreReadModel* out) const noexcept {
    if (out == nullptr) {
        return false;
    }

    core::CoreRegistry::SnapshotRef snapshot{};
    if (!registry_->pin_current(&snapshot) || !snapshot.valid()) {
        return false;
    }

    out->revision = snapshot.state->revision;
    out->network_connected = snapshot.state->network_connected;
    out->last_command_status = snapshot.state->last_command_status;
    registry_->release_snapshot(&snapshot);
    return true;
}

void ServiceRuntime::notify_read_models_from_runtime_stats() noexcept {
    ReadModelCoordinator::NetworkPublishInput input{};
    input.refresh_requests = stats_.network_refresh_requests.load(std::memory_order_relaxed);
    input.current_backoff_ms = stats_.current_backoff_ms.load(std::memory_order_relaxed);
    input.mqtt = mqtt_status_cache_;
    read_model_coordinator_.on_runtime_stats_changed(input);
}

void ServiceRuntime::notify_read_models_from_config_cache() noexcept {
    ReadModelCoordinator::ConfigPublishInput input{};
    input.command_timeout_ms = config_timeout_ms_cache_.load(std::memory_order_relaxed);
    input.max_command_retries = static_cast<uint8_t>(config_max_retries_cache_.load(std::memory_order_relaxed));
    input.autoconnect_failures = stats_.autoconnect_failures.load(std::memory_order_relaxed);
    input.zigbee_channel = zigbee_channel_cache_.load(std::memory_order_relaxed);
    input.zigbee_channel_chosen = config_zigbee_channel_cache_.load(std::memory_order_relaxed);
    read_model_coordinator_.on_config_changed(input);
}

void ServiceRuntime::notify_read_models_from_core_snapshot() noexcept {
    sync_matter_endpoint_allocations();

    CoreReadModel core_snapshot{};
    if (!capture_core_read_model(&core_snapshot)) {
        return;
    }

    ReadModelCoordinator::CorePublishInput input{};
    input.revision = core_snapshot.revision;
    input.network_connected = core_snapshot.network_connected;
    input.last_command_status = core_snapshot.last_command_status;
    read_model_coordinator_.on_core_state_published(input);
}

void ServiceRuntime::sync_matter_endpoint_allocations() noexcept {
    if (registry_ == nullptr) {
        return;
    }

    core::CoreRegistry::SnapshotRef snapshot{};
    if (!registry_->pin_current(&snapshot) || !snapshot.valid()) {
        return;
    }

    // Every online, identity-resolved device gets a Matter endpoint as soon
    // as it joins -- allocation is not gated on capability discovery (that
    // would just mean an endpoint with no clusters populated yet until an
    // attribute report arrives, which is harmless and keeps this pass
    // deterministic and independent of interview timing).
    bool allocation_changed = false;
    for (const core::CoreDeviceRecord& device : snapshot.state->devices) {
        if (!device.online || !device.device_id.valid()) {
            continue;
        }

        uint8_t endpoint = 0U;
        const MatterEndpointAllocateResult result = matter_endpoint_registry_.allocate(device.device_id, &endpoint);
        if (result == MatterEndpointAllocateResult::kAssigned) {
            allocation_changed = true;
        }
    }

    registry_->release_snapshot(&snapshot);

    if (allocation_changed) {
        (void)persist_current_core_state();
    }
}

bool ServiceRuntime::build_network_api_snapshot(NetworkApiSnapshot* out) const noexcept {
    return read_model_coordinator_.build_network_api_snapshot(out);
}

bool ServiceRuntime::build_config_api_snapshot(ConfigApiSnapshot* out) const noexcept {
    return read_model_coordinator_.build_config_api_snapshot(out);
}

bool ServiceRuntime::build_ota_api_snapshot(OtaApiSnapshot* out) const noexcept {
    return ota_manager_.build_api_snapshot(out);
}

bool ServiceRuntime::is_ota_in_progress() const noexcept {
    return ota_manager_.has_pending_or_busy();
}

bool ServiceRuntime::build_rcp_update_api_snapshot(RcpUpdateApiSnapshot* out) const noexcept {
    return rcp_update_manager_.build_api_snapshot(out);
}

bool ServiceRuntime::take_config_result(uint32_t request_id, ConfigResult* out) noexcept {
    return operation_result_store_.take_config_result(request_id, out);
}

bool ServiceRuntime::get_force_remove_remaining_ms(
    uint16_t short_addr,
    uint32_t now_ms,
    uint32_t* remaining_ms) const noexcept {
    return device_manager_.get_force_remove_remaining_ms(short_addr, now_ms, remaining_ms);
}

bool ServiceRuntime::take_network_result(uint32_t request_id, NetworkResult* out) noexcept {
    return operation_result_store_.take_network_result(request_id, out);
}

bool ServiceRuntime::take_ota_result(uint32_t request_id, OtaResult* out) noexcept {
    return operation_result_store_.take_ota_result(request_id, out);
}

bool ServiceRuntime::take_rcp_update_result(uint32_t request_id, RcpUpdateResult* out) noexcept {
    return operation_result_store_.take_rcp_update_result(request_id, out);
}

NetworkOperationPollStatus ServiceRuntime::get_network_operation_poll_status(uint32_t request_id) const noexcept {
    return operation_result_store_.get_network_operation_poll_status(request_id);
}

OtaPollStatus ServiceRuntime::get_ota_poll_status(uint32_t request_id) const noexcept {
    return operation_result_store_.get_ota_poll_status(request_id);
}

RcpUpdatePollStatus ServiceRuntime::get_rcp_update_poll_status(uint32_t request_id) const noexcept {
    return operation_result_store_.get_rcp_update_poll_status(request_id);
}

OperationStatusSnapshot ServiceRuntime::poll_operation_status(uint32_t request_id) const noexcept {
    return operation_result_store_.poll_operation_status(request_id);
}

bool ServiceRuntime::is_scan_request_queued(uint32_t request_id) const noexcept {
    return operation_result_store_.get_network_operation_poll_status(request_id) ==
           NetworkOperationPollStatus::kScanQueued;
}

bool ServiceRuntime::is_scan_request_in_progress(uint32_t request_id) const noexcept {
    return operation_result_store_.get_network_operation_poll_status(request_id) ==
           NetworkOperationPollStatus::kScanInProgress;
}

bool ServiceRuntime::initialize_hal_adapter() noexcept {
    if (!init_hal_event_adapter(*this)) {
        return false;
    }

    // The runtime is a global object: its constructor runs before NVS is open.
    device_name_store_.load();
    reload_config_bootstrap_state();
    state_persistence_coordinator_.mark_restore_pending();
    return true;
}

bool ServiceRuntime::ensure_wifi_mode_for_scan() noexcept {
    return connectivity_manager_.ensure_wifi_mode_for_scan();
}

bool ServiceRuntime::ensure_wifi_mode_for_sta_connect() noexcept {
    return connectivity_manager_.ensure_wifi_mode_for_sta_connect();
}

bool ServiceRuntime::start_provisioning_ap(const char* ssid, const char* password) noexcept {
    return connectivity_manager_.start_provisioning_ap(ssid, password);
}

ServiceRuntime::BootAutoconnectResult ServiceRuntime::autoconnect_from_saved_credentials() noexcept {
    const BootAutoconnectResult result = connectivity_manager_.autoconnect_at_boot(*this);
    notify_read_models_from_runtime_stats();
    return result;
}

void ServiceRuntime::post_network_down() noexcept {
    core::CoreEvent event{};
    event.type = core::CoreEventType::kNetworkDown;
    // Losing this event would leave the gateway "connected" and never retrying.
    network_down_undelivered_.store(!post_event(event), std::memory_order_release);
}

bool ServiceRuntime::has_saved_wifi_credentials() noexcept {
    return connectivity_manager_.has_saved_wifi_credentials();
}

void ServiceRuntime::mark_wifi_credentials_available() noexcept {
    connectivity_manager_.mark_wifi_credentials_available();
}

bool ServiceRuntime::ensure_zigbee_started() noexcept {
    return connectivity_manager_.ensure_zigbee_started(*this);
}

bool ServiceRuntime::zigbee_started() const noexcept {
    return connectivity_manager_.zigbee_started();
}

bool ServiceRuntime::start() noexcept {
    if (!config_manager_.loaded_ok()) {
        SR_LOGW(
            "Config bootstrap failed from schema=%" PRIu32 " to schema=%" PRIu32,
            config_manager_.load_report().from_schema_version,
            config_manager_.load_report().to_schema_version);
        return false;
    }

#ifdef ESP_PLATFORM
    if (runtime_task_handle_ != nullptr) {
        return true;
    }

    // `static`: xTaskCreateStatic() requires both the stack buffer and
    // the StaticTask_t control block to remain valid for the task's
    // whole lifetime, and this function has exactly one real call site
    // (app_main(), once at boot) -- same `static`-is-safe-here precedent
    // this project already applies elsewhere for exactly this reason.
    static StaticTask_t s_runtime_task_tcb;
    static StackType_t* s_runtime_task_stack = nullptr;
    TaskHandle_t runtime_task = create_task_pinned_to_internal_stack(
        &ServiceRuntime::runtime_task_entry, kRuntimeTaskName, kRuntimeTaskStackSize, this, kRuntimeTaskPriority,
        &s_runtime_task_stack, &s_runtime_task_tcb);
    if (runtime_task == nullptr) {
        runtime_task_handle_ = nullptr;
        SR_LOGI("Failed to create service runtime task (internal-SRAM stack allocation or task creation failed)");
        return false;
    }

    runtime_task_handle_ = runtime_task;

    // Non-fatal past this point: runtime_task (above) is the one worker
    // this project's own real hardware testing found actually crashing
    // boot outright (a request/reply path core devices depend on).
    // scan_worker/rcp_worker degrade gracefully instead -- a WiFi-scan or
    // RCP-update request simply never completes if its own worker never
    // got created, the same "capability unavailable" posture this
    // project already applies to MQTT/Matter/Zigbee when a resource or
    // capability isn't there -- rather than halting the entire device at
    // boot over a real, hardware-confirmed internal-SRAM shortage this
    // deep in the boot sequence (Wi-Fi driver init alone, before any
    // connection, was found to consume roughly 65KB of the ~77KB
    // available at app_main() start -- see this project's own real HIL
    // evidence for the exact numbers).
    static StaticTask_t s_scan_worker_task_tcb;
    static StackType_t* s_scan_worker_task_stack = nullptr;
    TaskHandle_t scan_worker_task = create_task_pinned_to_internal_stack(
        &ScanManager::worker_task_entry, kScanWorkerTaskName, kScanWorkerTaskStackSize, this,
        kScanWorkerTaskPriority, &s_scan_worker_task_stack, &s_scan_worker_task_tcb);
    if (scan_worker_task == nullptr) {
        SR_LOGW(
            "Wi-Fi scan worker not started: internal-SRAM stack allocation or task creation failed -- scan "
            "requests will not complete until this resolves");
    } else {
        scan_worker_task_handle_ = scan_worker_task;
    }

    if (should_start_ota_worker()) {
        SR_LOGI("OTA worker deferred until first request");
    } else {
        SR_LOGI("OTA worker not started: OTA disabled in config");
    }

    if (capabilities_.rcp_update_available) {
        static StaticTask_t s_rcp_worker_task_tcb;
        static StackType_t* s_rcp_worker_task_stack = nullptr;
        TaskHandle_t rcp_worker_task = create_task_pinned_to_internal_stack(
            &RcpUpdateManager::worker_task_entry, kRcpWorkerTaskName, kRcpWorkerTaskStackSize, this,
            kRcpWorkerTaskPriority, &s_rcp_worker_task_stack, &s_rcp_worker_task_tcb);
        if (rcp_worker_task == nullptr) {
            SR_LOGW(
                "RCP update worker not started: internal-SRAM stack allocation or task creation failed -- RCP "
                "update requests will not complete until this resolves");
        } else {
            rcp_update_worker_task_handle_ = rcp_worker_task;
        }
    } else {
        SR_LOGI("RCP worker not started: capability unavailable (no target backend configured)");
    }
    SR_LOGI("Service runtime task started");
    return true;
#else
    if (state_persistence_coordinator_.consume_restore_pending()) {
        (void)restore_persisted_core_state();
    }
    return true;
#endif
}

#ifdef ESP_PLATFORM
bool ServiceRuntime::ensure_ota_worker_started() noexcept {
    // should_start_ota_worker()'s return value depends on the Kconfig-gated
    // CONFIG_ZGW_OTA_ENABLED, which is only resolved at a real ESP-IDF
    // build; cppcheck (run without a real sdkconfig) explores both possible
    // values and reports this as a contradictory "always true"/"always
    // false" condition depending on which it assumes.
    // cppcheck-suppress knownConditionTrueFalse
    if (!should_start_ota_worker()) {
        return false;
    }
    // Lock-free fast path: if another thread already completed
    // initialization, skip acquiring worker_start_lock_ entirely.
    if (ota_worker_task_handle_ != nullptr) {
        return true;
    }

    RuntimeLockGuard guard(worker_start_lock_);
    // Double-checked locking: another thread may have started the worker
    // between the fast-path check above and acquiring the lock here.
    // cppcheck-suppress identicalConditionAfterEarlyExit
    if (ota_worker_task_handle_ != nullptr) {
        return true;
    }

    TaskHandle_t ota_worker_task = nullptr;
    const BaseType_t ota_task_ok = xTaskCreate(
        &OtaManager::worker_task_entry,
        kOtaWorkerTaskName,
        kOtaWorkerTaskStackSize,
        this,
        kOtaWorkerTaskPriority,
        &ota_worker_task);
    if (ota_task_ok != pdPASS) {
        SR_LOGI("Failed to create OTA worker task on demand");
        return false;
    }

    ota_worker_task_handle_ = ota_worker_task;
    SR_LOGI("OTA worker created on demand");
    return true;
}
#endif

void ServiceRuntime::forget_short_addr(uint16_t short_addr) noexcept {
    device_setup_coordinator_.cancel(short_addr);
    device_presence_monitor_.forget(short_addr);
    power_report_guard_.forget(short_addr);
    (void)device_descriptor_store_.remove(short_addr);
    tuya_init_coordinator_.notify_device_removed(short_addr);
}

ReportingManager::OccupancyPolicy ServiceRuntime::occupancy_policy() const noexcept {
    ReportingManager::OccupancyPolicy policy{};
    policy.debounce_ms = config_manager_.motion_occupancy_debounce_ms();
    policy.hold_ms = config_manager_.motion_occupancy_hold_ms();
    return policy;
}

std::size_t ServiceRuntime::release_due_occupancy() noexcept {
    std::size_t queued = 0U;
    core::CoreEvent event{};
    while (reporting_manager_.take_due_occupancy(monotonic_now_ms(), occupancy_policy(), &event)) {
        event.device_id = resolve_device_id_for_short_addr(event.device_short_addr);
        if (push_event(event)) {
            ++queued;
        } else {
            (void)stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return queued;
}

void ServiceRuntime::apply_managers(const core::CoreEvent& event) noexcept {
    if (event.type == core::CoreEventType::kAttributeReported &&
        event.cluster_id == 0x0406U &&
        event.attribute_id == 0x0000U) {
        const bool occupied_raw = (event.value_u32 & 0x01U) != 0U;
        core::CoreEvent domain_event{};
        (void)reporting_manager_.normalize_occupancy_report(
            event.device_short_addr, occupied_raw, monotonic_now_ms(), occupancy_policy(), &domain_event);
        if (domain_event.type != core::CoreEventType::kUnknown) {
            domain_event.device_id =
                event.device_id.valid() ? event.device_id : resolve_device_id_for_short_addr(event.device_short_addr);
            if (!push_event(domain_event)) {
                (void)stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    const ReportingManager::RuntimeActions reporting_actions = reporting_manager_.handle_event(event);
    if (reporting_actions.mark_degraded) {
        (void)stats_.reporting_failures.fetch_add(1, std::memory_order_relaxed);
    }
    if (reporting_actions.request_interview || reporting_actions.request_bind ||
        reporting_actions.request_configure_reporting) {
        // Retry/backoff orchestration is introduced in RPT-006.
        // For RPT-005 we keep the counter observable and deterministic.
        (void)stats_.reporting_retries.fetch_add(1, std::memory_order_relaxed);
    }
    stats_.stale_devices.store(reporting_manager_.degraded_count(), std::memory_order_relaxed);

    (void)device_manager_.handle_event(event);
    (void)network_manager_.handle_event(event);
    network_policy_manager_.maybe_request_auto_rejoin_window(
        *this,
        event.type,
        event.device_short_addr,
        monotonic_now_ms());
    stats_.network_refresh_requests.store(network_manager_.refresh_count(), std::memory_order_relaxed);

    if (event.type == core::CoreEventType::kDeviceLeft) {
        // The incoming event's device_id may be unresolved if the HAL could not
        // supply an IEEE address for this leave notification; fall back to the
        // locator registry, which the leave path (hal_event_adapter.cpp) marks
        // offline but does not unmap, before core_reduce (called after
        // apply_managers) wipes the CoreDeviceRecord entirely.
        const core::DeviceId leaving_device_id =
            event.device_id.valid() ? event.device_id : resolve_device_id_for_short_addr(event.device_short_addr);
        if (leaving_device_id.valid()) {
            handle_matter_endpoint_removal_on_device_left(leaving_device_id);
            device_name_store_.on_device_left(leaving_device_id);
        }
        forget_short_addr(event.device_short_addr);
    } else if (event.type == core::CoreEventType::kDeviceJoined) {
        device_name_store_.on_device_joined(event.device_id);
        core::CoreRegistry::SnapshotRef before{};
        if (event.device_id.valid() && registry_->pin_current(&before)) {
            const auto& devices = before.state->devices;
            const auto known = std::find_if(devices.begin(), devices.end(), [&event](const auto& device) {
                return device.device_id == event.device_id;
            });
            const uint16_t old_short_addr =
                known == devices.end() ? core::kUnknownDeviceShortAddr : known->short_addr;
            registry_->release_snapshot(&before);
            if (old_short_addr != event.device_short_addr) {
                // What is known there is about the device that had this address before.
                (void)device_descriptor_store_.remove(event.device_short_addr);
                power_report_guard_.forget(event.device_short_addr);
            }
            const core::DeviceId present_owner = resolve_device_id_for_short_addr(old_short_addr);
            const bool taken_over = present_owner.valid() && !(present_owner == event.device_id);
            if (old_short_addr != event.device_short_addr && old_short_addr != core::kUnknownDeviceShortAddr &&
                !taken_over) {
                forget_short_addr(old_short_addr);
                reporting_manager_.forget(old_short_addr);
            }
        }
        const uint32_t now_ms = last_tick_ms_.load(std::memory_order_acquire);
        device_setup_coordinator_.start(event.device_short_addr, now_ms);
        core::CoreEvent displaced{};
        displaced.type = core::CoreEventType::kDeviceUnreachable;
        displaced.device_id = device_presence_monitor_.start(event.device_short_addr, event.device_id, now_ms);
        displaced.device_short_addr = event.device_short_addr;
        if (displaced.device_id.valid()) {
            (void)push_event(displaced);  // its address belongs to another device now
        }
    } else if (event.type == core::CoreEventType::kDeviceUnreachable) {
        if (resolve_device_id_for_short_addr(event.device_short_addr) == event.device_id) {
            device_setup_coordinator_.cancel(event.device_short_addr);  // starts again when it is back
        }
        zigbee_lifecycle_coordinator_.search_again(last_tick_ms_.load(std::memory_order_acquire));
    }

    event_bus_.publish(event);
}

void ServiceRuntime::handle_matter_endpoint_removal_on_device_left(const core::DeviceId& leaving_device_id) noexcept {
    uint8_t endpoint = 0U;
    if (!matter_endpoint_registry_.mark_pending_removal(leaving_device_id, &endpoint)) {
        return;  // No Matter endpoint was ever allocated for this device.
    }

    // Two-phase removal (plan S4 #24): the endpoint stays kPendingRemoval
    // (never reusable) unless the Matter adapter confirms the tombstone.
    // Host builds return success here for testability, matching every
    // other hal_matter_* host stub; an ESP_PLATFORM build without a real
    // Matter backend linked truthfully reports failure via the weak hook
    // default, so confirm_removed() is correctly never reached there until
    // a real adapter exists -- see docs/architecture/MATTER_ENDPOINT_IDENTITY.md.
    if (hal_matter_remove_endpoint(endpoint) == 0) {
        (void)matter_endpoint_registry_.confirm_removed(leaving_device_id);
    }
    // No explicit persist_current_core_state() call needed here:
    // mark_pending_removal()/confirm_removed() already persist the Matter
    // registry's own independent store internally, and the S3 CoreState
    // side is already covered by core_reduce's kPersistState effect for
    // kDeviceLeft (core_reducer.cpp), executed right after this returns.
}

void ServiceRuntime::execute_effects(const core::CoreEffectList& effects, bool save_later) noexcept {
    for (uint8_t i = 0; i < effects.count; ++i) {
        const core::CoreEffect& effect = effects.items[i];
        if (effect.type == core::CoreEffectType::kPersistState && save_later) {
            state_persistence_coordinator_.note_reading_changed();
            continue;
        }

        bool ok = false;
        if (effect.type == core::CoreEffectType::kSendZigbeeOnOff) {
            bool routed = false;
            ok = try_execute_tuya_on_off(effect, &routed);
            if (!routed) {
                ok = effect_executor_->execute(effect);
            }
        } else {
            ok = effect_executor_->execute(effect);
        }

        (void)stats_.executed_effects.fetch_add(1, std::memory_order_relaxed);
        if (!ok) {
            (void)stats_.failed_effects.fetch_add(1, std::memory_order_relaxed);
        }

        if (effect.type == core::CoreEffectType::kPersistState) {
            (void)config_manager_.save();
            state_persistence_coordinator_.note_persist_state_requested();
        }
    }
}

std::size_t ServiceRuntime::process_pending() noexcept {
    std::size_t processed = 0;
    bool overall_progress = false;
    if (drain_mqtt_status_update()) {
        overall_progress = true;
    }
    if (drain_ota_status_update()) {
        overall_progress = true;
    }
    if (drain_rcp_update_status_update()) {
        overall_progress = true;
    }
    for (;;) {
        if (processed >= kMaxProcessedEventsPerCycle) {
            break;
        }

        bool made_progress = false;

        const uint32_t dropped_ingress = dropped_ingress_events_.exchange(0, std::memory_order_acq_rel);
        (void)stats_.dropped_events.fetch_add(dropped_ingress, std::memory_order_relaxed);
        overall_progress = overall_progress || (dropped_ingress != 0U);

        const StatePersistenceCoordinator::FlushResult persistence_flush =
            state_persistence_coordinator_.flush_if_needed();
        if (persistence_flush == StatePersistenceCoordinator::FlushResult::kFlushed) {
            made_progress = true;
        } else if (persistence_flush == StatePersistenceCoordinator::FlushResult::kFailed) {
            made_progress = true;
            (void)stats_.failed_effects.fetch_add(1, std::memory_order_relaxed);
        }

        if (drain_nvs_writes()) {
            made_progress = true;
        }

        if (drain_config_writes()) {
            made_progress = true;
        }

        if (persistence_manager_.drain_reporting_profile_writes(*this)) {
            made_progress = true;
        }

        if (drain_network_requests()) {
            made_progress = true;
        }

        if (drain_ota_requests()) {
            made_progress = true;
        }

        if (drain_ota_status_update()) {
            made_progress = true;
        }

        if (drain_rcp_update_requests()) {
            made_progress = true;
        }

        if (drain_rcp_update_status_update()) {
            made_progress = true;
        }

        if (drain_command_requests()) {
            made_progress = true;
        }

        if (drain_command_results()) {
            made_progress = true;
        }

        core::CoreEvent event{};
        if (!pop_event(&event)) {
            if (!made_progress) {
                break;
            }
            overall_progress = true;
            continue;
        }

        ++processed;
        overall_progress = true;
        (void)stats_.processed_events.fetch_add(1, std::memory_order_relaxed);

        if (event.type == core::CoreEventType::kDeviceUnreachable &&
            device_presence_monitor_.is_present(event.device_id)) {
            continue;  // it came back while this event was in the queue
        }
        apply_managers(event);

        if (event.type == core::CoreEventType::kNetworkDown) {
            // Switching networks at the user's request also reports "down".
            if (!network_policy_manager_.has_pending_sta_connect()) {
                SR_LOGW("Network down detected, triggering automatic reconnection");
                connectivity_manager_.on_network_down(*this);
            }
        }

        core::CoreRegistry::SnapshotRef prev_snapshot{};
        if (!registry_->pin_current(&prev_snapshot)) {
            (void)stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        const core::CoreState prev = *prev_snapshot.state;
        registry_->release_snapshot(&prev_snapshot);
        const core::CoreReduceResult reduced = core::core_reduce(prev, event);

        if (reduced.next.revision != prev.revision) {
            if (!registry_->publish(reduced.next)) {
                (void)stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
            }

            if (event.type == core::CoreEventType::kDeviceJoined ||
                event.type == core::CoreEventType::kDeviceLeft) {
                SR_LOGI(
                    "Applied event=%u short_addr=0x%04x device_count=%u revision=%lu",
                    static_cast<unsigned>(event.type),
                    static_cast<unsigned>(event.device_short_addr),
                    static_cast<unsigned>(reduced.next.device_count),
                    static_cast<unsigned long>(reduced.next.revision));
            }
        }

        execute_effects(reduced.effects, is_frequent_reading(event));
    }

    if (overall_progress) {
        notify_read_models_from_runtime_stats();
        notify_read_models_from_config_cache();
        if (processed != 0U) {
            notify_read_models_from_core_snapshot();
        }
    }

    return processed;
}

std::size_t ServiceRuntime::tick(uint32_t now_ms) noexcept {
    stats_.stale_devices.store(reporting_manager_.degraded_count(), std::memory_order_relaxed);
    last_tick_ms_.store(now_ms, std::memory_order_release);
    (void)drain_mqtt_status_update();
    process_zigbee_network_policy(now_ms);
    zigbee_lifecycle_coordinator_.look_for_saved_devices(*this, now_ms);
    device_setup_coordinator_.tick(*this, now_ms);
    device_presence_monitor_.tick(*this, now_ms);
    power_report_guard_.tick(*this, now_ms);
    state_persistence_coordinator_.tick(now_ms);
    std::size_t queued = command_manager_.process_timeouts(*this, now_ms);

    queued += release_due_occupancy();

    std::array<uint16_t, core::kMaxDevices> stale_short_addrs{};
    const std::size_t stale_count =
        reporting_manager_.collect_stale_candidates(now_ms, ReportingManager::kDefaultMaxSilenceWindowMs, &stale_short_addrs);
    for (std::size_t i = 0; i < stale_count; ++i) {
        core::CoreEvent stale_event{};
        stale_event.type = core::CoreEventType::kDeviceStale;
        stale_event.device_short_addr = stale_short_addrs[i];
        stale_event.device_id = resolve_device_id_for_short_addr(stale_short_addrs[i]);
        if (push_event(stale_event)) {
            ++queued;
        } else {
            (void)stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
            (void)reporting_manager_.set_stale_pending(stale_short_addrs[i], false);
        }
    }

    {
        TuyaInitAction init_action = tuya_init_coordinator_.tick(now_ms);
        if (init_action.pending) {
            const bool ok = hal_zigbee_send_tuya_dp(
                                init_action.correlation_id,
                                init_action.short_addr,
                                init_action.endpoint,
                                init_action.dp_id,
                                static_cast<uint8_t>(init_action.dp_type),
                                init_action.value,
                                init_action.value_len) == HAL_ZIGBEE_STATUS_OK;
            if (!ok) {
                tuya_init_coordinator_.notify_ack(init_action.correlation_id, false);
            }
        }
    }

    queued += process_pending_sta_connect(now_ms);
    queued += zigbee_lifecycle_coordinator_.process_force_remove_timeouts(*this, now_ms);

    if (network_down_undelivered_.load(std::memory_order_acquire)) {
        post_network_down();
    }

    CoreReadModel core_snapshot{};
    const bool have_core_snapshot = capture_core_read_model(&core_snapshot);
    if (have_core_snapshot && !network_policy_manager_.has_pending_sta_connect()) {
        connectivity_manager_.service_autoconnect(*this, now_ms, core_snapshot.network_connected);
    }

    notify_read_models_from_runtime_stats();
    return queued;
}

void ServiceRuntime::on_nvs_u32_written(const char* key, uint32_t value) noexcept {
    persistence_manager_.on_nvs_u32_written(*this, key, value);
}

ServiceRuntime::RuntimeStats ServiceRuntime::stats() const noexcept {
    RuntimeStats snapshot{};
    snapshot.processed_events = stats_.processed_events.load(std::memory_order_relaxed);
    snapshot.dropped_events = stats_.dropped_events.load(std::memory_order_relaxed);
    snapshot.executed_effects = stats_.executed_effects.load(std::memory_order_relaxed);
    snapshot.failed_effects = stats_.failed_effects.load(std::memory_order_relaxed);
    snapshot.command_retries = stats_.command_retries.load(std::memory_order_relaxed);
    snapshot.command_timeouts = stats_.command_timeouts.load(std::memory_order_relaxed);
    snapshot.reporting_retries = stats_.reporting_retries.load(std::memory_order_relaxed);
    snapshot.reporting_failures = stats_.reporting_failures.load(std::memory_order_relaxed);
    snapshot.stale_devices = stats_.stale_devices.load(std::memory_order_relaxed);
    snapshot.autoconnect_failures = stats_.autoconnect_failures.load(std::memory_order_relaxed);
    snapshot.current_backoff_ms = stats_.current_backoff_ms.load(std::memory_order_relaxed);
    snapshot.nvs_writes = stats_.nvs_writes.load(std::memory_order_relaxed);
    snapshot.last_nvs_revision = stats_.last_nvs_revision.load(std::memory_order_relaxed);
    snapshot.network_refresh_requests = stats_.network_refresh_requests.load(std::memory_order_relaxed);
    return snapshot;
}

ServiceRuntime::ConfigSnapshot ServiceRuntime::config_snapshot() const noexcept {
    ConfigSnapshot snapshot{};
    snapshot.command_timeout_ms = config_timeout_ms_cache_.load(std::memory_order_relaxed);
    snapshot.max_command_retries = static_cast<uint8_t>(config_max_retries_cache_.load(std::memory_order_relaxed));
    return snapshot;
}

core::CoreState ServiceRuntime::state() const noexcept {
    return registry_->snapshot_copy();
}

void ServiceRuntime::set_capabilities(const RuntimeCapabilities& capabilities) noexcept {
    RuntimeLockGuard guard(capabilities_lock_);
    capabilities_ = capabilities;
}

RuntimeCapabilities ServiceRuntime::capabilities() const noexcept {
    RuntimeLockGuard guard(capabilities_lock_);
    return capabilities_;
}

common::GatewayId ServiceRuntime::gateway_id() const noexcept {
    return gateway_id_;
}

std::size_t ServiceRuntime::pending_events() const noexcept {
    std::size_t local_queue_count = 0;
    {
        RuntimeLockGuard guard(ingress_lock_);
        local_queue_count = queue_count_;
    }

    return local_queue_count + command_manager_.pending_ingress_count() + persistence_manager_.pending_ingress_count() +
           network_manager_.pending_ingress_count() + operation_result_store_.pending_network_results() +
           operation_result_store_.pending_ota_results() + operation_result_store_.pending_rcp_update_results() +
           scan_manager_.pending_ingress_count() + ota_manager_.pending_ingress_count() +
           rcp_update_manager_.pending_ingress_count();
}

std::size_t ServiceRuntime::pending_commands() const noexcept {
    return command_manager_.pending_commands();
}

ConfigManager& ServiceRuntime::config_manager() noexcept {
    return config_manager_;
}

const ConfigManager::LoadReport& ServiceRuntime::config_load_report() const noexcept {
    return config_manager_.load_report();
}

bool ServiceRuntime::config_bootstrap_ok() const noexcept {
    return config_manager_.loaded_ok();
}

bool ServiceRuntime::drain_command_results() noexcept {
    return command_manager_.drain_command_results(*this);
}

bool ServiceRuntime::drain_command_requests() noexcept {
    return command_manager_.drain_command_requests(*this);
}

bool ServiceRuntime::drain_nvs_writes() noexcept {
    return persistence_manager_.drain_nvs_writes(*this);
}

bool ServiceRuntime::drain_config_writes() noexcept {
    return persistence_manager_.drain_config_writes(*this);
}

bool ServiceRuntime::drain_network_requests() noexcept {
    return network_manager_.drain_requests(*this);
}

bool ServiceRuntime::drain_ota_requests() noexcept {
#ifdef ESP_PLATFORM
    return false;
#else
    return ota_manager_.drain_requests(*this);
#endif
}

bool ServiceRuntime::drain_rcp_update_requests() noexcept {
#ifdef ESP_PLATFORM
    return false;
#else
    return rcp_update_manager_.drain_requests(*this);
#endif
}

bool ServiceRuntime::drain_ota_status_update() noexcept {
    OtaManager::StatusUpdate update{};
    if (!ota_manager_.take_status_update(&update)) {
        return false;
    }

    SR_LOGI(
        "OTA status update kind=%u request_id=%" PRIu32 " bytes=%" PRIu32 " size=%" PRIu32,
        static_cast<unsigned>(update.kind),
        update.request_id,
        update.downloaded_bytes,
        update.image_size);
    return ota_manager_.apply_status_update(update);
}

bool ServiceRuntime::drain_rcp_update_status_update() noexcept {
    RcpUpdateManager::StatusUpdate update{};
    if (!rcp_update_manager_.take_status_update(&update)) {
        return false;
    }

    return rcp_update_manager_.apply_status_update(update);
}

uint32_t ServiceRuntime::monotonic_now_ms() const noexcept {
    const uint32_t last_tick = last_tick_ms_.load(std::memory_order_acquire);
    if (last_tick != 0U) {
        return last_tick;
    }
#ifdef ESP_PLATFORM
    return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
#else
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
#endif
}

bool ServiceRuntime::request_join_window_open(uint16_t duration_seconds) noexcept {
    return zigbee_lifecycle_coordinator_.request_join_window_open(*this, duration_seconds, monotonic_now_ms());
}

void ServiceRuntime::process_zigbee_network_policy(uint32_t now_ms) noexcept {
    zigbee_lifecycle_coordinator_.process_join_window_policy(*this, now_ms);
}

std::size_t ServiceRuntime::process_pending_sta_connect(uint32_t now_ms) noexcept {
    CoreReadModel core_snapshot{};
    if (!capture_core_read_model(&core_snapshot)) {
        return 0;
    }

    return network_policy_manager_.process_pending_sta_connect(*this, core_snapshot.network_connected, now_ms);
}

void ServiceRuntime::note_dropped_event() noexcept {
    (void)stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
}

bool ServiceRuntime::drain_mqtt_status_update() noexcept {
    MqttStatusSnapshot snapshot{};
    {
        RuntimeLockGuard guard(ingress_lock_);
        if (!pending_mqtt_status_update_.present) {
            return false;
        }
        snapshot = pending_mqtt_status_update_.snapshot;
        pending_mqtt_status_update_.present = false;
    }

    mqtt_status_cache_ = snapshot;
    read_model_coordinator_.on_mqtt_status_changed(snapshot);
    return true;
}

}  // namespace service
