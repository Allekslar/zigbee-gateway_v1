/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstddef>
#include <string>

#include "json_text.hpp"

int main() {
    const auto escaped = [](const char* text, std::size_t capacity) {
        std::string out(capacity, 'x');
        common::escape_json_text(text, &out[0], capacity);
        return std::string(out.c_str());
    };
    assert(escaped("TS\"01\\\n\x7F", 64) == "TS\\\"01\\\\\\u000a\\u007f");
    assert(escaped("a\xFFЇ\xD0", 64) == "a?Ї?");
    assert(escaped("ab\"", 4) == "ab");   // no half of an escape
    assert(escaped("aЇЇ", 4) == "aЇ");      // no half of a character
    assert(escaped(nullptr, 4).empty());
    return 0;
}
