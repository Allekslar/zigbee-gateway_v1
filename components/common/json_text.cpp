/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "json_text.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "utf8.hpp"

namespace common {

void escape_json_text(const char* text, char* out, std::size_t out_capacity) noexcept {
    if (out == nullptr || out_capacity == 0U) {
        return;
    }
    std::size_t used = 0U;
    out[0] = '\0';
    while (text != nullptr && *text != '\0') {
        char piece[8]{};
        uint32_t code_point = 0U;
        const std::size_t char_length = utf8_char_length(text, &code_point);
        std::size_t piece_length = char_length;
        if (char_length == 0U) {
            piece[0] = '?';
            piece_length = 1U;
        } else if (code_point < 0x20U || code_point == 0x7FU) {
            (void)std::snprintf(piece, sizeof(piece), "\\u%04x", static_cast<unsigned>(code_point));
            piece_length = 6U;
        } else if (code_point == '"' || code_point == '\\') {
            piece[0] = '\\';
            piece[1] = *text;
            piece_length = 2U;
        } else {
            std::memcpy(piece, text, char_length);
        }
        if (used + piece_length >= out_capacity) {
            return;
        }
        std::memcpy(out + used, piece, piece_length);
        used += piece_length;
        out[used] = '\0';
        text += char_length == 0U ? 1U : char_length;
    }
}

}  // namespace common
