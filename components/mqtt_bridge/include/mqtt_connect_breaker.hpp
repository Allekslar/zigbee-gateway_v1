/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <cstdint>

namespace mqtt_bridge {

// Consecutive failed connection attempts before the transport is released.
constexpr uint32_t kMqttMaxConsecutiveConnectFailures = 3U;
// Pause before the first retry after a release; doubles up to the maximum.
constexpr uint32_t kMqttRetryCooldownInitialMs = 60000U;
constexpr uint32_t kMqttRetryCooldownMaxMs = 300000U;
// A session shorter than this counts as a failed attempt: a broker that accepts
// and then drops us (duplicate client id, ACL) would otherwise cause a full
// republish every few seconds, forever.
constexpr uint32_t kMqttStableSessionMs = 30000U;
// No event at all for this long means the client died silently (esp-mqtt's task
// exits without an event when it runs out of memory). Longer than the network
// timeout plus the reconnect delay.
constexpr uint32_t kMqttStallTimeoutMs = 120000U;

// Decides when the MQTT client may hold memory. An unreachable or rejecting
// broker must not pin the client's heap forever (that starved the HTTPS
// server), but must not disable MQTT until reboot either: after a cooldown the
// client gets one new attempt, and a single failure suspends it again.
//
// Pure state machine: no I/O, no locking (the owner serializes calls), time is
// injected and compared by subtraction so uint32_t wrap-around is harmless.
class MqttConnectBreaker {
public:
    void reset() noexcept { *this = MqttConnectBreaker{}; }

    // Call before every start of the client.
    void on_start_attempt(const uint32_t now_ms) noexcept { last_event_ms_ = now_ms; }

    void on_connected(const uint32_t now_ms) noexcept {
        suspended_ = false;
        release_pending_ = false;
        connected_ = true;
        last_event_ms_ = now_ms;
    }

    void on_disconnected(const uint32_t now_ms) noexcept {
        if (suspended_) {
            return;
        }
        const bool was_stable = connected_ && static_cast<uint32_t>(now_ms - last_event_ms_) >= kMqttStableSessionMs;
        connected_ = false;
        last_event_ms_ = now_ms;
        if (was_stable) {
            // Not a failed attempt: a broker restart gets the full number of
            // quick reconnects.
            failures_ = 0U;
            cooldown_ms_ = kMqttRetryCooldownInitialMs;
            return;
        }
        ++failures_;
        if (failures_ >= kMqttMaxConsecutiveConnectFailures) {
            suspend(now_ms);
        }
    }

    void check_stalled(const uint32_t now_ms) noexcept {
        if (!suspended_ && !connected_ && static_cast<uint32_t>(now_ms - last_event_ms_) >= kMqttStallTimeoutMs) {
            suspend(now_ms);
        }
    }

    void suspend(const uint32_t now_ms) noexcept {
        suspended_ = true;
        release_pending_ = true;
        connected_ = false;
        suspended_at_ms_ = now_ms;
    }

    // Always ends suspended, even if a connect raced with the release: the
    // client is gone now, so only a later resume can bring it back.
    void on_released(const uint32_t now_ms) noexcept {
        suspend(now_ms);
        release_pending_ = false;
    }

    void on_resume_attempt() noexcept {
        suspended_ = false;
        failures_ = kMqttMaxConsecutiveConnectFailures - 1U;
        cooldown_ms_ = cooldown_ms_ >= kMqttRetryCooldownMaxMs / 2U ? kMqttRetryCooldownMaxMs : cooldown_ms_ * 2U;
    }

    bool suspended() const noexcept { return suspended_; }
    bool release_pending() const noexcept { return release_pending_; }
    bool resume_due(const uint32_t now_ms) const noexcept {
        return suspended_ && !release_pending_ && static_cast<uint32_t>(now_ms - suspended_at_ms_) >= cooldown_ms_;
    }

private:
    uint32_t failures_{0U};
    uint32_t cooldown_ms_{kMqttRetryCooldownInitialMs};
    uint32_t suspended_at_ms_{0U};
    uint32_t last_event_ms_{0U};
    bool suspended_{false};
    bool release_pending_{false};
    bool connected_{false};
};

}  // namespace mqtt_bridge
