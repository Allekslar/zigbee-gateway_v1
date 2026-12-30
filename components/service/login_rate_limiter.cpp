/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "login_rate_limiter.hpp"

#include <algorithm>
#include <iterator>

#include "security_bounds.hpp"

namespace service {

namespace {

constexpr uint64_t kMinuteMs = 60000U;

uint64_t last_failure_ms(const LoginSourceSlot& slot) noexcept {
    return slot.failed_at_ms[kLoginMaxAttemptsPerMinute - 1U];
}

bool matches(const LoginSourceSlot& slot, const uint64_t source) noexcept {
    return slot.used && slot.source == source;
}

// The slot this source has, or would take over. Null if every slot belongs to
// another source that is still blocked.
const LoginSourceSlot* find_slot(
    const LoginRateLimiterState& state, const uint64_t source, const uint64_t now_ms) noexcept {
    const auto* trusted = std::find_if(
        std::begin(state.trusted), std::end(state.trusted), [source](const LoginSourceSlot& slot) {
            return matches(slot, source);
        });
    if (trusted != std::end(state.trusted)) {
        return trusted;
    }
    const LoginSourceSlot* candidate = nullptr;
    for (const LoginSourceSlot& slot : state.slots) {
        if (matches(slot, source)) {
            return &slot;
        }
        if (slot.used && slot.blocked_until_ms > now_ms) {
            continue;
        }
        if (candidate == nullptr || (candidate->used && (!slot.used || last_failure_ms(slot) < last_failure_ms(*candidate)))) {
            candidate = &slot;
        }
    }
    return candidate;
}

bool forgotten(const LoginSourceSlot& slot, const uint64_t now_ms) noexcept {
    return now_ms >= last_failure_ms(slot) + kLoginFailureMemoryMs;
}

uint32_t backoff_ms(const uint32_t failures) noexcept {
    uint32_t delay = kLoginBackoffMinMs;
    for (uint32_t i = 1U; i < failures && delay < kLoginBackoffMaxMs; ++i) {
        delay *= 2U;
    }
    return std::min(delay, kLoginBackoffMaxMs);
}

}  // namespace

uint32_t login_rate_limiter_retry_after_ms(
    const LoginRateLimiterState& state, const uint64_t source, const uint64_t now_ms) noexcept {
    const LoginSourceSlot* slot = find_slot(state, source, now_ms);
    uint64_t allowed_at_ms = 0U;
    if (slot != nullptr) {
        // Another source's expired slot does not delay this one.
        allowed_at_ms = matches(*slot, source) ? slot->blocked_until_ms : 0U;
    } else {
        const auto* earliest = std::min_element(
            std::begin(state.slots), std::end(state.slots), [](const LoginSourceSlot& a, const LoginSourceSlot& b) {
                return a.blocked_until_ms < b.blocked_until_ms;
            });
        allowed_at_ms = earliest->blocked_until_ms;
    }
    return allowed_at_ms > now_ms ? static_cast<uint32_t>(allowed_at_ms - now_ms) : 0U;
}

void login_rate_limiter_on_failure(
    LoginRateLimiterState* state, const uint64_t source, const uint64_t now_ms) noexcept {
    if (state == nullptr) {
        return;
    }
    // Points into *state, which the caller passed as mutable.
    auto* const found = const_cast<LoginSourceSlot*>(find_slot(*state, source, now_ms));
    if (found == nullptr) {
        return;
    }
    LoginSourceSlot& slot = *found;
    if (!slot.used || forgotten(slot, now_ms)) {
        slot = LoginSourceSlot{};
    }
    // A new source keeps the failure count of the slot it takes over, so
    // rotating addresses does not reset the backoff.
    slot.used = true;
    slot.source = source;
    ++slot.failures;
    std::move(std::begin(slot.failed_at_ms) + 1, std::end(slot.failed_at_ms), std::begin(slot.failed_at_ms));
    slot.failed_at_ms[kLoginMaxAttemptsPerMinute - 1U] = now_ms;

    slot.blocked_until_ms = now_ms + backoff_ms(slot.failures);
    const uint32_t limit =
        std::clamp<uint32_t>(security_bounds().login_attempts_per_minute, 1U, kLoginMaxAttemptsPerMinute);
    if (slot.failures >= limit) {
        const uint64_t window_start_ms = slot.failed_at_ms[kLoginMaxAttemptsPerMinute - limit];
        slot.blocked_until_ms = std::max(slot.blocked_until_ms, window_start_ms + kMinuteMs);
    }
}

void login_rate_limiter_on_success(LoginRateLimiterState* state, const uint64_t source) noexcept {
    if (state == nullptr) {
        return;
    }
    std::replace_if(
        std::begin(state->slots), std::end(state->slots),
        [source](const LoginSourceSlot& slot) { return matches(slot, source); }, LoginSourceSlot{});
    // Move the source to the front, over its old entry or the oldest one.
    std::size_t last = 0U;
    while (last + 1U < kLoginTrustedSlots && !matches(state->trusted[last], source)) {
        ++last;
    }
    std::move_backward(state->trusted, state->trusted + last, state->trusted + last + 1U);
    state->trusted[0] = LoginSourceSlot{};
    state->trusted[0].used = true;
    state->trusted[0].source = source;
}

}  // namespace service
