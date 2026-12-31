/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <cstddef>

namespace common {

// Escapes text for a JSON string. Text from devices can hold anything, so an
// invalid UTF-8 byte becomes "?". The worst case is 6 bytes for one; text that
// does not fit is cut at a whole character. Always terminates `out`.
void escape_json_text(const char* text, char* out, std::size_t out_capacity) noexcept;

}  // namespace common
