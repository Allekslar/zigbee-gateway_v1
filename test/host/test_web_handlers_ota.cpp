/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_ota.h"
#include "service_runtime.hpp"
#include "version.hpp"
#include "web_handler_common.hpp"

#ifndef ESP_PLATFORM
#define ESP_LOGI(tag, fmt, ...) std::printf("I (%s) " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) std::printf("W (%s) " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) std::printf("E (%s) " fmt "\n", tag, ##__VA_ARGS__)
#endif

namespace {

std::string g_last_response;
std::string g_last_status;
std::string g_query_string;
std::string g_request_body;
int g_register_call_count = 0;

extern "C" esp_err_t httpd_resp_set_type(httpd_req_t* req, const char* type) {
    (void)req;
    (void)type;
    return ESP_OK;
}

extern "C" esp_err_t httpd_resp_send(httpd_req_t* req, const char* buf, ssize_t len) {
    (void)req;
    g_last_response = (len == HTTPD_RESP_USE_STRLEN) ? buf : std::string(buf, static_cast<std::size_t>(len));
    return ESP_OK;
}

extern "C" esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t* uri_handler) {
    (void)handle;
    (void)uri_handler;
    ++g_register_call_count;
    return ESP_OK;
}

extern "C" esp_err_t httpd_resp_set_hdr(httpd_req_t*, const char*, const char*) {
    return ESP_OK;
}

extern "C" esp_err_t httpd_resp_set_status(httpd_req_t* req, const char* status) {
    (void)req;
    g_last_status = status == nullptr ? "" : status;
    return ESP_OK;
}

extern "C" int httpd_req_recv(httpd_req_t* req, char* buf, size_t len) {
    (void)req;
    if (g_request_body.empty()) {
        return 0;
    }
    const std::size_t to_copy = std::min(len, g_request_body.size());
    std::memcpy(buf, g_request_body.data(), to_copy);
    g_request_body.erase(0, to_copy);
    return static_cast<int>(to_copy);
}

extern "C" esp_err_t httpd_resp_send_chunk(httpd_req_t* req, const char* buf, ssize_t len) {
    (void)req;
    (void)buf;
    (void)len;
    return ESP_OK;
}

extern "C" esp_err_t httpd_req_get_url_query_str(httpd_req_t* req, char* buf, size_t len) {
    (void)req;
    if (g_query_string.size() >= len) {
        return ESP_FAIL;
    }
    std::strncpy(buf, g_query_string.c_str(), len);
    return ESP_OK;
}

extern "C" esp_err_t httpd_query_key_value(const char* qry, const char* key, char* val, size_t len) {
    const std::string query(qry == nullptr ? "" : qry);
    const std::string token = std::string(key == nullptr ? "" : key) + "=";
    const std::size_t pos = query.find(token);
    if (pos == std::string::npos) {
        return ESP_FAIL;
    }
    const std::size_t start = pos + token.size();
    const std::size_t end = query.find('&', start);
    const std::string value = query.substr(start, end - start);
    if (value.size() >= len) {
        return ESP_FAIL;
    }
    std::strncpy(val, value.c_str(), len);
    return ESP_OK;
}

extern "C" bool hal_ota_platform_verify_manifest_signature(
    const char*, size_t, const char*, const char*, const char* signature_hex) {
    return std::strcmp(signature_hex, "900d") == 0;
}

extern "C" int hal_ota_platform_perform_https_update(
    const hal_ota_https_request_t* request,
    hal_ota_progress_cb_t progress_cb,
    void* user_ctx,
    hal_ota_https_result_t* out_result) {
    assert(request != nullptr);
    assert(out_result != nullptr);
    assert(request->expected_project_name != nullptr);
    assert(std::strcmp(request->expected_project_name, common::kProjectName) == 0);
    assert(request->timeout_ms == 15000U);
    assert(!request->allow_plain_http);
    std::memset(out_result, 0, sizeof(*out_result));
    out_result->status = HAL_OTA_HTTPS_STATUS_OK;
    out_result->reboot_required = true;
    out_result->bytes_read = 2048U;
    out_result->image_size = 4096U;
    out_result->image_size_known = true;
    out_result->last_esp_err = 0x9001U;
    out_result->last_tls_error = 0x8006U;
    out_result->esp_tls_error_code = 0x7100;
    out_result->esp_tls_flags = 0;
    out_result->socket_errno = 11;
    out_result->http_status_code = 200;
    out_result->failure_stage = 3U;
    std::strncpy(out_result->discovered_version, "9.9.9", sizeof(out_result->discovered_version) - 1U);
    if (progress_cb != nullptr) {
        progress_cb(1024U, 4096U, true, user_ctx);
        progress_cb(2048U, 4096U, true, user_ctx);
    }
    return 0;
}

std::vector<int> open_connections() {
    std::vector<int> open;
    for (const int connection : mock_httpd_connections) {
        if (connection != -1) {
            open.push_back(connection);
        }
    }
    std::sort(open.begin(), open.end());
    return open;
}

void open_connection(int connection, bool update_running) {
    *std::find(std::begin(mock_httpd_connections), std::end(mock_httpd_connections), -1) = connection;
    web_ui::note_connection_opened(nullptr, connection, update_running);
}

uint32_t extract_request_id(const std::string& response) {
    const std::string token = "\"request_id\":";
    const std::size_t pos = response.find(token);
    assert(pos != std::string::npos);
    const std::size_t start = pos + token.size();
    const std::size_t end = response.find_first_not_of("0123456789", start);
    return static_cast<uint32_t>(std::stoul(response.substr(start, end - start)));
}

}  // namespace

#include "../../components/web_ui/web_handlers_ota.cpp"

int main() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);

    std::atomic<uint32_t> next_id{1U};
    web_ui::WebRouteContext route_ctx{};
    route_ctx.runtime = &runtime;
    route_ctx.next_correlation_id = &next_id;

    httpd_req_t req{};
    req.user_ctx = &route_ctx;
    req.mock_sockfd = 53;
    for (const int connection : {51, 52, 53, 54}) {
        open_connection(connection, false);
    }

    g_last_response.clear();
    g_last_status.clear();
    assert(web_ui::ota_get_handler(&req) == ESP_OK);
    assert(g_last_response.find("\"stage\":\"idle\"") != std::string::npos);
    assert(g_last_response.find("\"current_version\":\"host-test\"") != std::string::npos);
    assert(g_last_response.find("\"transport_failure_stage\":\"none\"") != std::string::npos);
    assert(g_last_response.find("\"debug_request_id\":0") != std::string::npos);

    g_request_body = "{\"target_version\":\"1.2.3\"}";
    assert(g_request_body.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max()));
    req.content_len = static_cast<int>(g_request_body.size());
    g_last_response.clear();
    g_last_status.clear();
    assert(web_ui::ota_post_handler(&req) == ESP_OK);
    assert(g_last_status == "400 Bad Request");
    assert(g_last_response.find("\"error\":\"invalid_url\"") != std::string::npos);

    g_request_body = "{\"url\":\"https://updates.local/gateway.bin\",\"target_version\":\"1.2.3\"}";
    req.content_len = static_cast<int>(g_request_body.size());
    g_last_response.clear();
    assert(web_ui::ota_post_handler(&req) == ESP_OK);
    assert(g_last_response.find("\"error\":\"invalid_ota_manifest\"") != std::string::npos);
    assert(open_connections() == (std::vector<int>{51, 52, 53, 54}));  // a refused update closes nothing

    g_request_body =
        "{\"url\":\"https://updates.local/gateway.bin\",\"target_version\":\"1.2.3\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"signature_algo\":\"ecdsa-p256-sha256\","
        "\"signature_key_id\":\"ota-release-v1\",\"signature\":\"900d\"}";
    assert(g_request_body.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max()));
    req.content_len = static_cast<int>(g_request_body.size());
    g_last_response.clear();
    g_last_status.clear();
    assert(web_ui::ota_post_handler(&req) == ESP_OK);
    assert(g_last_status != "400 Bad Request");
    assert(g_last_response.find("\"error\":\"invalid_body\"") == std::string::npos);
    const uint32_t request_id = extract_request_id(g_last_response);
    // The download needs the memory: only the connection that asked for the update stays.
    assert(open_connections() == (std::vector<int>{53}));
    assert(runtime.is_ota_in_progress());

    // While the update runs, the two newest connections stay.
    open_connection(51, true);
    assert(open_connections() == (std::vector<int>{51, 53}));
    open_connection(52, true);
    assert(open_connections() == (std::vector<int>{51, 52}));

    g_query_string = "request_id=" + std::to_string(request_id);
    g_last_response.clear();
    assert(web_ui::ota_result_get_handler(&req) == ESP_OK);
    assert(g_last_response.find("\"ready\":false") != std::string::npos);
    assert(g_last_response.find("\"status\":\"queued\"") != std::string::npos);

    assert(runtime.process_pending() == 0U);
    assert(!runtime.is_ota_in_progress());
    open_connection(53, false);
    open_connection(54, false);
    assert(open_connections() == (std::vector<int>{51, 52, 53, 54}));

    g_last_response.clear();
    assert(web_ui::ota_get_handler(&req) == ESP_OK);
    assert(g_last_response.find("\"stage\":\"switch_pending\"") != std::string::npos);
    assert(g_last_response.find("\"target_version\":\"1.2.3\"") != std::string::npos);
    assert(g_last_response.find("\"progress_percent\":50") != std::string::npos);
    assert(g_last_response.find("\"debug_request_id\":") != std::string::npos);

    g_last_response.clear();
    assert(web_ui::ota_result_get_handler(&req) == ESP_OK);
    assert(g_last_response.find("\"ready\":true") != std::string::npos);
    assert(g_last_response.find("\"ok\":true") != std::string::npos);
    assert(g_last_response.find("\"reboot_required\":true") != std::string::npos);
    assert(g_last_response.find("\"transport_http_status_code\":200") != std::string::npos);
    assert(g_last_response.find("\"transport_failure_stage\":\"perform\"") != std::string::npos);
    assert(g_last_response.find("\"target_version\":\"1.2.3\"") != std::string::npos);

    char signed_body[1024]{};
    const int signed_body_written = std::snprintf(
        signed_body,
        sizeof(signed_body),
        "{\"url\":\"https://updates.local/gateway.bin\",\"target_version\":\"1.2.4\",\"project\":\"%s\","
        "\"board\":\"%s\",\"chip_target\":\"%s\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"min_schema\":3,\"allow_downgrade\":false,"
        "\"signature_algo\":\"ecdsa-p256-sha256\",\"signature_key_id\":\"ota-release-v1\","
        "\"signature\":\"3046022100fe133bfe133bfe133bfe133bfe133bfe133bfe133bfe133bfe133bfe133b022100"
        "ab57ab57ab57ab57ab57ab57ab57ab57ab57ab57ab57ab57ab57ab57ab57ab57\"}",
        common::kProjectName,
        common::kBoardId,
        common::kChipTarget);
    assert(signed_body_written > 0);
    g_request_body = signed_body;
    assert(g_request_body.size() > web_ui::kMaxRequestBodyBytes);
    req.content_len = static_cast<int>(g_request_body.size());
    g_last_response.clear();
    g_last_status.clear();
    assert(web_ui::ota_post_handler(&req) == ESP_OK);
    assert(g_last_status != "400 Bad Request");
    assert(g_last_response.find("\"error\":\"invalid_body\"") == std::string::npos);

    g_request_body =
        "{\"url\":\"https://updates.local/gateway.bin\",\"project\":\"foreign-project\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}";
    assert(g_request_body.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max()));
    req.content_len = static_cast<int>(g_request_body.size());
    g_last_response.clear();
    g_last_status.clear();
    assert(web_ui::ota_post_handler(&req) == ESP_OK);
    assert(g_last_status == "409 Conflict");
    assert(g_last_response.find("\"error\":\"project_mismatch\"") != std::string::npos);

    g_register_call_count = 0;
    assert(web_ui::register_ota_routes(reinterpret_cast<void*>(1), &route_ctx));
    assert(g_register_call_count == 3);

    return 0;
}
