/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "command_manager.hpp"

#include <algorithm>

#include "service_runtime.hpp"

namespace service {

core::CoreError CommandManager::post_command(ServiceRuntime& runtime, const core::CoreCommand& command) noexcept {
    if (command.correlation_id == core::kNoCorrelationId || command.type == core::CoreCommandType::kUnknown) {
        return core::CoreError::kInvalidArgument;
    }

    CommandIngressNotification notification{};
    notification.command = command;
    if (!queue_command_request(notification)) {
        (void)runtime.dropped_ingress_events_.fetch_add(1, std::memory_order_relaxed);
        return core::CoreError::kNoCapacity;
    }

    return core::CoreError::kOk;
}

core::CoreError CommandManager::handle_command_result(
    ServiceRuntime& runtime,
    const core::CoreCommandResult& result) noexcept {
    if (result.correlation_id == core::kNoCorrelationId) {
        return core::CoreError::kInvalidArgument;
    }

    if (!queue_command_result(result)) {
        (void)runtime.dropped_ingress_events_.fetch_add(1, std::memory_order_relaxed);
        return core::CoreError::kNoCapacity;
    }

    return core::CoreError::kOk;
}

bool CommandManager::queue_command_request(const CommandIngressNotification& notification) noexcept {
    RuntimeLockGuard guard(queue_lock_);
    if (command_request_count_ >= kCommandIngressQueueCapacity) {
        return false;
    }

    command_request_queue_[command_request_tail_] = notification;
    command_request_tail_ = (command_request_tail_ + 1U) % kCommandIngressQueueCapacity;
    ++command_request_count_;
    return true;
}

bool CommandManager::pop_command_request(CommandIngressNotification* out) noexcept {
    RuntimeLockGuard guard(queue_lock_);
    if (out == nullptr || command_request_count_ == 0) {
        return false;
    }

    *out = command_request_queue_[command_request_head_];
    command_request_head_ = (command_request_head_ + 1U) % kCommandIngressQueueCapacity;
    --command_request_count_;
    return true;
}

bool CommandManager::queue_command_result(const core::CoreCommandResult& result) noexcept {
    RuntimeLockGuard guard(queue_lock_);
    if (command_result_count_ >= kCommandResultQueueCapacity) {
        return false;
    }

    command_result_queue_[command_result_tail_] = result;
    command_result_tail_ = (command_result_tail_ + 1U) % kCommandResultQueueCapacity;
    ++command_result_count_;
    return true;
}

bool CommandManager::pop_command_result(core::CoreCommandResult* out) noexcept {
    RuntimeLockGuard guard(queue_lock_);
    if (out == nullptr || command_result_count_ == 0) {
        return false;
    }

    *out = command_result_queue_[command_result_head_];
    command_result_head_ = (command_result_head_ + 1U) % kCommandResultQueueCapacity;
    --command_result_count_;
    return true;
}

CommandManager::TrackedCommand* CommandManager::find_tracked_command(uint32_t correlation_id) noexcept {
    if (correlation_id == core::kNoCorrelationId) {
        return nullptr;
    }

    for (std::size_t i = 0; i < tracked_commands_.size(); ++i) {
        TrackedCommand& tracked = tracked_commands_[i];
        if (tracked.in_use && tracked.command.correlation_id == correlation_id) {
            return &tracked;
        }
    }

    return nullptr;
}

CommandManager::TrackedCommand* CommandManager::allocate_tracked_command() noexcept {
    for (std::size_t i = 0; i < tracked_commands_.size(); ++i) {
        TrackedCommand& tracked = tracked_commands_[i];
        if (!tracked.in_use) {
            tracked = TrackedCommand{};
            tracked.in_use = true;
            return &tracked;
        }
    }

    return nullptr;
}

void CommandManager::release_tracked_command(uint32_t correlation_id) noexcept {
    TrackedCommand* tracked = find_tracked_command(correlation_id);
    if (tracked != nullptr) {
        *tracked = TrackedCommand{};
    }
}

// A late repeat of an older command must not undo the newer one.
void CommandManager::supersede_older_power_commands(const TrackedCommand& newer) noexcept {
    for (TrackedCommand& tracked : tracked_commands_) {
        if (tracked.in_use && tracked.command.type == core::CoreCommandType::kSetDevicePower &&
            tracked.command.device_short_addr == newer.command.device_short_addr &&
            static_cast<int32_t>(newer.order - tracked.order) > 0) {
            tracked.retries_left = 0;
            tracked.superseded = true;
        }
    }
}

// See resolve_command_result() for what a late answer to an older command means.
void CommandManager::mark_older_power_outdated(const TrackedCommand& newer) noexcept {
    for (TrackedCommand& tracked : tracked_commands_) {
        if (tracked.in_use && tracked.command.type == core::CoreCommandType::kSetDevicePower &&
            tracked.command.device_short_addr == newer.command.device_short_addr &&
            static_cast<int32_t>(newer.order - tracked.order) > 0) {
            tracked.outdated = true;
            tracked.newest_on = newer.command.desired_power_on;
        }
    }
}

bool CommandManager::has_newer_power_command(const TrackedCommand& older) const noexcept {
    return std::any_of(tracked_commands_.begin(), tracked_commands_.end(), [&older](const TrackedCommand& tracked) {
        return tracked.in_use && tracked.command.type == core::CoreCommandType::kSetDevicePower &&
               tracked.command.device_short_addr == older.command.device_short_addr &&
               static_cast<int32_t>(tracked.order - older.order) > 0;
    });
}

void CommandManager::refresh_pending_commands_cache() noexcept {
    pending_dispatcher_commands_cache_.store(
        static_cast<uint32_t>(command_dispatcher_.pending_count()),
        std::memory_order_release);
}

core::CoreError CommandManager::submit_command_internal(
    ServiceRuntime& runtime,
    const core::CoreCommand& command) noexcept {
    core::CoreEvent request_event{};
    const core::CoreError submit_err = command_dispatcher_.submit(command, &request_event);
    if (submit_err != core::CoreError::kOk) {
        return submit_err;
    }
    refresh_pending_commands_cache();

    TrackedCommand* tracked = find_tracked_command(command.correlation_id);
    if (tracked == nullptr) {
        tracked = allocate_tracked_command();
    }
    if (tracked == nullptr) {
        return core::CoreError::kNoCapacity;
    }

    tracked->command = command;
    tracked->retries_left = runtime.config_manager_.max_command_retries();
    tracked->order = ++next_command_order_;
    if (command.type == core::CoreCommandType::kSetDevicePower) {
        supersede_older_power_commands(*tracked);
    }

    if (!runtime.push_event(request_event)) {
        return core::CoreError::kNoCapacity;
    }

    return core::CoreError::kOk;
}

core::CoreError CommandManager::resolve_command_result(
    ServiceRuntime& runtime,
    const core::CoreCommandResult& result) noexcept {
    core::CoreEvent completion_event{};
    const core::CoreError resolve_err = command_dispatcher_.resolve(result, &completion_event);
    if (resolve_err != core::CoreError::kOk) {
        return resolve_err;
    }
    refresh_pending_commands_cache();

    const TrackedCommand* tracked = find_tracked_command(result.correlation_id);
    if (tracked != nullptr && tracked->command.type == core::CoreCommandType::kSetDevicePower) {
        if (result.type == core::CoreCommandResultType::kSuccess) {
            runtime.note_device_heard(tracked->command.device_short_addr);
        } else {
            runtime.note_device_doubt(tracked->command.device_short_addr);
        }
    }
    if (tracked != nullptr && result.type == core::CoreCommandResultType::kSuccess && tracked->outdated &&
        !has_newer_power_command(*tracked)) {
        // Either only the answer was late, or the device obeyed the older
        // command last. Nobody can tell, so the newest wish is sent once more.
        core::CoreCommand again = tracked->command;
        again.desired_power_on = tracked->newest_on;
        again.issued_at_ms = last_tick_ms_;
        release_tracked_command(result.correlation_id);
        return submit_command_internal(runtime, again);
    }
    if (tracked != nullptr && result.type == core::CoreCommandResultType::kSuccess &&
        tracked->command.type == core::CoreCommandType::kSetDevicePower && !tracked->outdated) {
        mark_older_power_outdated(*tracked);
        // The device confirmed the command, so this is its state now.
        // First the guard: a late report may come from another task at any time.
        runtime.note_power_confirmed(tracked->command.device_short_addr, tracked->command.desired_power_on);
        core::CoreEvent state_event{};
        state_event.type = core::CoreEventType::kAttributeReported;
        state_event.device_id = runtime.resolve_device_id_for_short_addr(tracked->command.device_short_addr);
        state_event.device_short_addr = tracked->command.device_short_addr;
        state_event.cluster_id = 0x0006U;
        state_event.attribute_id = 0x0000U;
        state_event.value_bool = tracked->command.desired_power_on;
        state_event.value_u32 = tracked->command.desired_power_on ? 1U : 0U;
        if (!runtime.push_event(state_event)) {
            (void)runtime.stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const bool superseded = tracked != nullptr && tracked->superseded;
    release_tracked_command(result.correlation_id);
    if (superseded && result.type != core::CoreCommandResultType::kSuccess) {
        return core::CoreError::kOk;  // the newer command tells whether the device can be reached
    }

    if (!runtime.push_event(completion_event)) {
        return core::CoreError::kNoCapacity;
    }

    return core::CoreError::kOk;
}

bool CommandManager::drain_command_requests(ServiceRuntime& runtime) noexcept {
    bool drained = false;
    CommandIngressNotification notification{};

    while (pop_command_request(&notification)) {
        drained = true;
        const core::CoreError err = submit_command_internal(runtime, notification.command);
        if (err != core::CoreError::kOk) {
            (void)runtime.stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
        }
    }

    return drained;
}

bool CommandManager::drain_command_results(ServiceRuntime& runtime) noexcept {
    bool drained = false;
    core::CoreCommandResult result{};

    while (pop_command_result(&result)) {
        drained = true;
        if (runtime.try_route_tuya_init_result(result)) {
            continue;
        }
        const core::CoreError err = resolve_command_result(runtime, result);
        if (err != core::CoreError::kOk) {
            (void)runtime.stats_.dropped_events.fetch_add(1, std::memory_order_relaxed);
        }
    }

    return drained;
}

std::size_t CommandManager::process_timeouts(ServiceRuntime& runtime, uint32_t now_ms) noexcept {
    last_tick_ms_ = now_ms;
    std::array<core::CoreEvent, core::CoreCommandDispatcher::kMaxPending> timeout_events{};
    const std::size_t expired = command_dispatcher_.expire_timeouts(
        now_ms,
        runtime.config_manager_.command_timeout_ms(),
        timeout_events.data(),
        timeout_events.size());

    std::size_t queued = 0;
    for (std::size_t i = 0; i < expired; ++i) {
        const core::CoreEvent& timeout_event = timeout_events[i];
        TrackedCommand* tracked = find_tracked_command(timeout_event.correlation_id);
        if (tracked != nullptr && tracked->command.type == core::CoreCommandType::kSetDevicePower) {
            runtime.note_device_doubt(tracked->command.device_short_addr);
        }
        if (tracked != nullptr && tracked->retries_left > 0) {
            --tracked->retries_left;
            tracked->command.issued_at_ms = now_ms;
            (void)runtime.stats_.command_retries.fetch_add(1, std::memory_order_relaxed);

            core::CoreEvent retry_request{};
            const core::CoreError retry_submit = command_dispatcher_.submit(tracked->command, &retry_request);
            if (retry_submit == core::CoreError::kOk && runtime.push_event(retry_request)) {
                ++queued;
                continue;
            }
        }

        (void)runtime.stats_.command_timeouts.fetch_add(1, std::memory_order_relaxed);
        const bool superseded = tracked != nullptr && tracked->superseded;
        release_tracked_command(timeout_event.correlation_id);
        if (superseded) {
            continue;  // the newer command tells whether the device can be reached
        }
        if (runtime.push_event(timeout_event)) {
            ++queued;
        }
    }

    refresh_pending_commands_cache();
    return queued;
}

std::size_t CommandManager::pending_ingress_count() const noexcept {
    RuntimeLockGuard guard(queue_lock_);
    return command_request_count_ + command_result_count_;
}

std::size_t CommandManager::pending_commands() const noexcept {
    RuntimeLockGuard guard(queue_lock_);
    return pending_dispatcher_commands_cache_.load(std::memory_order_acquire) + command_request_count_;
}

}  // namespace service
