/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <cstddef>
#include <cstdint>

namespace service {

// Plan S6 #28/#29: login attempts are limited per source address, with an
// exponential 2-60 second backoff after each failure. Always recovers by
// itself; nothing is persisted.
constexpr std::size_t kLoginSourceSlots = 8U;
// Sources that logged in most recently. They have their own backoff, but no
// other source can take their slot, so somebody blocking all shared slots does
// not keep the administrator out.
constexpr std::size_t kLoginTrustedSlots = 2U;
constexpr uint32_t kLoginBackoffMinMs = 2000U;
constexpr uint32_t kLoginBackoffMaxMs = 60000U;
// A source that stays quiet this long starts again from zero.
constexpr uint32_t kLoginFailureMemoryMs = 15U * 60U * 1000U;
constexpr uint32_t kLoginMaxAttemptsPerMinute = 5U;  // upper Kconfig bound

struct LoginSourceSlot {
    bool used{false};
    uint64_t source{0U};
    uint32_t failures{0U};
    uint64_t blocked_until_ms{0U};
    // Times of the latest failures, newest last, for the per-minute limit.
    uint64_t failed_at_ms[kLoginMaxAttemptsPerMinute]{};
};

// Not synchronized: only the single httpd worker task uses it.
struct LoginRateLimiterState {
    LoginSourceSlot slots[kLoginSourceSlots]{};
    LoginSourceSlot trusted[kLoginTrustedSlots]{};  // latest first
};

// 0 if an attempt is allowed now, otherwise the time to wait.
uint32_t login_rate_limiter_retry_after_ms(
    const LoginRateLimiterState& state, uint64_t source, uint64_t now_ms) noexcept;

// Call after an allowed attempt.
void login_rate_limiter_on_failure(LoginRateLimiterState* state, uint64_t source, uint64_t now_ms) noexcept;
void login_rate_limiter_on_success(LoginRateLimiterState* state, uint64_t source) noexcept;

}  // namespace service
