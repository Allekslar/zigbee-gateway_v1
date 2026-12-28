/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "core_commands.hpp"
#include "runtime_lock.hpp"

namespace service {

class ServiceRuntime;

class CommandManager {
public:
    static constexpr std::size_t kCommandIngressQueueCapacity = core::CoreCommandDispatcher::kMaxPending;
    static constexpr std::size_t kCommandResultQueueCapacity = core::CoreCommandDispatcher::kMaxPending;

    core::CoreError post_command(ServiceRuntime& runtime, const core::CoreCommand& command) noexcept;
    core::CoreError handle_command_result(ServiceRuntime& runtime, const core::CoreCommandResult& result) noexcept;

    bool drain_command_requests(ServiceRuntime& runtime) noexcept;
    bool drain_command_results(ServiceRuntime& runtime) noexcept;
    std::size_t process_timeouts(ServiceRuntime& runtime, uint32_t now_ms) noexcept;

    std::size_t pending_ingress_count() const noexcept;
    std::size_t pending_commands() const noexcept;

private:
    struct TrackedCommand {
        bool in_use{false};
        core::CoreCommand command{};
        uint8_t retries_left{0};
        uint32_t order{0};       // grows with every new command
        bool superseded{false};  // a newer command for this device was given
        bool outdated{false};    // ... and confirmed
        bool newest_on{false};   // the state that one asked for
    };

    struct CommandIngressNotification {
        core::CoreCommand command{};
    };

    bool queue_command_request(const CommandIngressNotification& notification) noexcept;
    bool pop_command_request(CommandIngressNotification* out) noexcept;
    bool queue_command_result(const core::CoreCommandResult& result) noexcept;
    bool pop_command_result(core::CoreCommandResult* out) noexcept;

    TrackedCommand* find_tracked_command(uint32_t correlation_id) noexcept;
    TrackedCommand* allocate_tracked_command() noexcept;
    void release_tracked_command(uint32_t correlation_id) noexcept;
    void supersede_older_power_commands(const TrackedCommand& newer) noexcept;
    void mark_older_power_outdated(const TrackedCommand& newer) noexcept;

    void refresh_pending_commands_cache() noexcept;
    bool has_newer_power_command(const TrackedCommand& older) const noexcept;
    core::CoreError submit_command_internal(ServiceRuntime& runtime, const core::CoreCommand& command) noexcept;
    core::CoreError resolve_command_result(ServiceRuntime& runtime, const core::CoreCommandResult& result) noexcept;

    mutable RuntimeLock queue_lock_{};

    std::array<CommandIngressNotification, kCommandIngressQueueCapacity> command_request_queue_{};
    std::size_t command_request_head_{0};
    std::size_t command_request_tail_{0};
    std::size_t command_request_count_{0};

    std::array<core::CoreCommandResult, kCommandResultQueueCapacity> command_result_queue_{};
    std::size_t command_result_head_{0};
    std::size_t command_result_tail_{0};
    std::size_t command_result_count_{0};

    std::array<TrackedCommand, core::CoreCommandDispatcher::kMaxPending> tracked_commands_{};
    uint32_t next_command_order_{0};
    uint32_t last_tick_ms_{0};
    core::CoreCommandDispatcher command_dispatcher_{};
    std::atomic<uint32_t> pending_dispatcher_commands_cache_{0};
};

}  // namespace service
