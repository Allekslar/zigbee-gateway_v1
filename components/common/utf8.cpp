/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "utf8.hpp"

namespace common {

std::size_t utf8_char_length(const char* text, uint32_t* code_point) noexcept {
    if (text == nullptr || text[0] == '\0') {
        return 0U;
    }

    const auto first = static_cast<unsigned char>(text[0]);
    std::size_t length = 1U;
    uint32_t code = first;
    uint32_t smallest = 0U;  // for this length; less means an overlong form
    if (first >= 0xF0U && first <= 0xF4U) {
        length = 4U;
        code = first & 0x07U;
        smallest = 0x10000U;
    } else if (first >= 0xE0U && first < 0xF0U) {
        length = 3U;
        code = first & 0x0FU;
        smallest = 0x800U;
    } else if (first >= 0xC0U && first < 0xE0U) {
        length = 2U;
        code = first & 0x1FU;
        smallest = 0x80U;
    } else if (first >= 0x80U) {
        return 0U;
    }

    for (std::size_t i = 1U; i < length; ++i) {
        const auto next = static_cast<unsigned char>(text[i]);
        if ((next & 0xC0U) != 0x80U) {  // also true for the terminating zero
            return 0U;
        }
        code = (code << 6U) | (next & 0x3FU);
    }
    if (code < smallest || code > 0x10FFFFU || (code >= 0xD800U && code <= 0xDFFFU)) {
        return 0U;
    }
    if (code_point != nullptr) {
        *code_point = code;
    }
    return length;
}

}  // namespace common
