/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdint>
#include <initializer_list>

#include "login_rate_limiter.hpp"

using namespace service;

namespace {

// Attempts as fast as allowed for the given time; returns how many were made.
uint32_t brute_force(LoginRateLimiterState* state, const uint32_t sources, const uint64_t duration_ms) {
    uint32_t attempts = 0U;
    for (uint64_t now = 1000U; now < 1000U + duration_ms; now += 250U) {
        for (uint64_t source = 1U; source <= sources; ++source) {
            const uint32_t wait = login_rate_limiter_retry_after_ms(*state, source, now);
            assert(wait <= kLoginBackoffMaxMs);  // never a permanent lockout
            if (wait == 0U) {
                login_rate_limiter_on_failure(state, source, now);
                ++attempts;
            }
        }
    }
    return attempts;
}

}  // namespace

int main() {
    LoginRateLimiterState state{};
    uint64_t now = 1000U;
    assert(login_rate_limiter_retry_after_ms(state, 1U, now) == 0U);

    // 2, 4, 8, 16, 32, 60, 60 seconds.
    for (const uint32_t expected : {2000U, 4000U, 8000U, 16000U, 32000U, 60000U, 60000U}) {
        login_rate_limiter_on_failure(&state, 1U, now);
        assert(login_rate_limiter_retry_after_ms(state, 1U, now) == expected);
        assert(login_rate_limiter_retry_after_ms(state, 1U, now + expected - 1U) == 1U);
        assert(login_rate_limiter_retry_after_ms(state, 2U, now) == 0U);  // others unaffected
        now += expected;
        assert(login_rate_limiter_retry_after_ms(state, 1U, now) == 0U);
    }

    // Success starts over; so does a long pause.
    login_rate_limiter_on_success(&state, 1U);
    login_rate_limiter_on_failure(&state, 1U, now);
    assert(login_rate_limiter_retry_after_ms(state, 1U, now) == kLoginBackoffMinMs);
    now += 5000U;
    login_rate_limiter_on_failure(&state, 1U, now);
    now += kLoginFailureMemoryMs;
    login_rate_limiter_on_failure(&state, 1U, now);
    assert(login_rate_limiter_retry_after_ms(state, 1U, now) == kLoginBackoffMinMs);

    // At most 5 in the first minute, then about one per minute.
    LoginRateLimiterState single{};
    assert(brute_force(&single, 1U, 60000U) == 5U);
    LoginRateLimiterState hour{};
    assert(brute_force(&hour, 1U, 3600000U) <= 65U);

    // Many addresses share the slots instead of resetting the backoff.
    LoginRateLimiterState many{};
    assert(brute_force(&many, 200U, 3600000U) <= 65U * kLoginSourceSlots);

    // 16 addresses retry at every opportunity. An administrator who logged in
    // before still gets in on every try, and may mistype.
    LoginRateLimiterState siege{};
    constexpr uint64_t kAdmin = 1000U;
    login_rate_limiter_on_success(&siege, kAdmin);
    for (uint64_t t = 1000U; t < 1800000U; t += 50U) {
        for (uint64_t source = 1U; source <= 16U; ++source) {
            if (login_rate_limiter_retry_after_ms(siege, source, t) == 0U) {
                login_rate_limiter_on_failure(&siege, source, t);
            }
        }
        if (t % 60000U == 0U) {
            assert(login_rate_limiter_retry_after_ms(siege, kAdmin, t) == 0U);
            login_rate_limiter_on_failure(&siege, kAdmin, t);
            assert(login_rate_limiter_retry_after_ms(siege, kAdmin, t) == kLoginBackoffMinMs);
            login_rate_limiter_on_success(&siege, kAdmin);
        }
    }

    // The two latest are kept, without duplicates; a known source is limited too.
    LoginRateLimiterState trusted{};
    for (const uint64_t source : {1U, 2U, 2U, 3U, 2U}) {
        login_rate_limiter_on_success(&trusted, source);
    }
    assert(trusted.trusted[0].source == 2U && trusted.trusted[1].source == 3U);
    LoginRateLimiterState known{};
    login_rate_limiter_on_success(&known, 1U);
    assert(brute_force(&known, 1U, 3600000U) <= 65U);
    return 0;
}
