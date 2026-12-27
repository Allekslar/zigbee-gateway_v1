/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <cstddef>
#include <cstdint>

namespace common {

// Length in bytes (1 to 4) of the valid UTF-8 character that starts at
// `text`, or 0 if there is none: a stray or missing continuation byte, an
// overlong form, a surrogate, or a value above U+10FFFF. Never reads past a
// terminating zero. `code_point` may be null.
std::size_t utf8_char_length(const char* text, uint32_t* code_point) noexcept;

}  // namespace common
