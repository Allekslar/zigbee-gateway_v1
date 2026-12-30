/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstring>
#include <string>

#include "service_public_types.hpp"
#include "web_dto.hpp"
#include "web_handler_common.hpp"

// Mocks for linker (web_handler_common.cpp uses these)
extern "C" esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type) {
    (void)r; (void)type;
    return ESP_OK;
}
extern "C" esp_err_t httpd_resp_send(httpd_req_t *r, const char *buf, ssize_t len) {
    (void)r; (void)buf; (void)len;
    return ESP_OK;
}
extern "C" esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *status) {
    (void)r; (void)status;
    return ESP_OK;
}
extern "C" int httpd_req_recv(httpd_req_t *r, char *buf, size_t len) {
    (void)r; (void)buf; (void)len;
    return 0;
}
extern "C" esp_err_t httpd_resp_send_chunk(httpd_req_t *r, const char *buf, ssize_t len) {
    (void)r; (void)buf; (void)len;
    return ESP_OK;
}

int main() {
    const char* valid_json = "{\"cmd_id\": 123, \"enabled\": true, \"ssid\": \"MyHome\"}";
    
    
    uint32_t u32_val = 0;
    assert(web_ui::find_json_u32_field(valid_json, "cmd_id", &u32_val));
    assert(u32_val == 123);

    
    bool bool_val = false;
    assert(web_ui::find_json_bool_field(valid_json, "enabled", &bool_val));
    assert(bool_val == true);

    
    char str_val[32];
    assert(web_ui::find_json_string_field(valid_json, "ssid", str_val, sizeof(str_val)));
    assert(std::strcmp(str_val, "MyHome") == 0);

    
    assert(!web_ui::find_json_u32_field(valid_json, "missing", &u32_val));
    
    const char* invalid_json = "{\"val\": \"not_a_number\"}";
    assert(!web_ui::find_json_u32_field(invalid_json, "val", &u32_val));

    // Escapes must be decoded: a password with a quote used to be cut there.
    const auto decode = [](const char* body, std::size_t capacity = 32U) -> std::string {
        char value[32]{};
        return web_ui::find_json_string_field(body, "p", value, capacity) ? value : "<refused>";
    };
    assert(decode(R"({"p":"a\"b\\c\/d","q":1})") == "a\"b\\c/d");
    assert(decode(R"({"p":"\u0009\t\u00e9\u20AC"})") == "\t\t\xC3\xA9\xE2\x82\xAC");
    assert(decode("{\"p\":\"\xD0\x94\xD1\x96\xD0\xBC\"}") == "\xD0\x94\xD1\x96\xD0\xBC");
    assert(decode(R"({"q":"\"p\":\"x","p":"real"})") == "real");
    assert(decode(R"({"p":""})").empty());
    for (const char* bad : {R"({"p":"a)", R"({"p":"a\)", R"({"p":"\x"})", R"({"p":"\u12"})", R"({"p":"\u0000"})",
                            R"({"p":"\ud800"})"}) {
        assert(decode(bad) == "<refused>");
    }
    assert(decode(R"({"p":"abc"})", 4U) == "abc");
    assert(decode(R"({"p":"abcd"})", 4U) == "<refused>");
    assert(decode(R"({"p":"ab\u20AC"})", 5U) == "<refused>");

    char leftover[4] = "old";
    assert(!web_ui::find_json_string_field(R"({"p":"abcd"})", "p", leftover, sizeof(leftover)));
    assert(leftover[0] == '\0');
    assert(web_ui::has_json_field(R"({"p":5})", "p") && !web_ui::has_json_field(R"({"p":5})", "q"));

    web_ui::DeviceDto dto{};
    assert(dto.short_addr == 0U);
    assert(!dto.online);
    assert(!dto.power_on);
    assert(dto.reporting_state == service::DeviceReportingState::kUnknown);
    assert(dto.last_report_at_ms == 0U);
    assert(!dto.stale);
    assert(!dto.has_temperature);
    assert(dto.occupancy_state == service::DeviceOccupancyState::kUnknown);
    assert(dto.contact_state == service::DeviceContactState::kUnknown);
    assert(!dto.contact_tamper);
    assert(!dto.contact_battery_low);
    assert(!dto.has_battery);
    assert(!dto.has_battery_voltage);
    assert(!dto.has_lqi);
    assert(!dto.has_rssi);
    assert(!dto.force_remove_armed);
    assert(dto.force_remove_ms_left == 0U);

    return 0;
}
