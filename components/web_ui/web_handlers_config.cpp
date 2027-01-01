/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "web_routes.hpp"

#include "capability.hpp"
#include "web_route_auth_dispatch.hpp"

#include <inttypes.h>
#include <cstdio>

#include "application_command_mapper.hpp"
#ifdef ESP_PLATFORM
#include "esp_http_server.h"
#endif
#include "service_runtime_api.hpp"
#include "web_handler_common.hpp"

namespace web_ui {

namespace {

esp_err_t config_get_handler(httpd_req_t* req) {
    if (req == nullptr || req->user_ctx == nullptr) {
        return ESP_FAIL;
    }

    auto* context = static_cast<WebRouteContext*>(req->user_ctx);
    service::ConfigApiSnapshot snapshot{};
    if (!context->runtime->build_config_api_snapshot(&snapshot)) {
        return send_json_error(req, "500 Internal Server Error", "snapshot_unavailable");
    }

    char response[320]{};
    const int written = std::snprintf(
        response,
        sizeof(response),
        "{\"revision\":%" PRIu32 ",\"last_command_status\":%u,\"command_timeout_ms\":%" PRIu32 ",\"max_command_retries\":%u,\"autoconnect_failures\":%" PRIu32
        ",\"zigbee_channel\":%u,\"zigbee_channel_chosen\":%u}",
        snapshot.revision,
        static_cast<unsigned>(snapshot.last_command_status),
        snapshot.command_timeout_ms,
        static_cast<unsigned>(snapshot.max_command_retries),
        snapshot.autoconnect_failures,
        static_cast<unsigned>(snapshot.zigbee_channel),
        static_cast<unsigned>(snapshot.zigbee_channel_chosen));
    if (written <= 0 || written >= static_cast<int>(sizeof(response))) {
        return ESP_FAIL;
    }

    (void)httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
}

esp_err_t config_post_handler(httpd_req_t* req) {
    if (req == nullptr || req->user_ctx == nullptr) {
        return ESP_FAIL;
    }

    auto* context = static_cast<WebRouteContext*>(req->user_ctx);
    char body[kMaxRequestBodyBytes]{};
    if (!read_request_body(req, body, sizeof(body))) {
        return send_json_error(req, "400 Bad Request", "invalid_body");
    }

    service::ConfigWriteRequest request{};
    uint32_t timeout_ms = 0;
    if (find_json_u32_field(body, "command_timeout_ms", &timeout_ms)) {
        if (timeout_ms == 0U) {
            return send_json_error(req, "400 Bad Request", "invalid_command_timeout_ms");
        }
        request.set_timeout_ms = true;
        request.timeout_ms = timeout_ms;
    }

    uint32_t max_retries_raw = 0;
    if (find_json_u32_field(body, "max_command_retries", &max_retries_raw)) {
        if (max_retries_raw > 5U) {
            return send_json_error(req, "400 Bad Request", "invalid_max_command_retries");
        }
        request.set_max_retries = true;
        request.max_retries = static_cast<uint8_t>(max_retries_raw);
    }

    uint32_t channel = 0U;
    if (find_json_u32_field(body, "zigbee_channel", &channel)) {
        if (channel < service::ConfigManager::kMinZigbeeChannel || channel > service::ConfigManager::kMaxZigbeeChannel) {
            return send_json_error(req, "400 Bad Request", "invalid_zigbee_channel");
        }
        request.set_zigbee_channel = true;
        request.zigbee_channel = static_cast<uint8_t>(channel);
    }

    if (!request.set_timeout_ms && !request.set_max_retries && !request.set_zigbee_channel) {
        return send_json_error(req, "400 Bad Request", "empty_update");
    }

    if (!context->runtime->post_config_write(request)) {
        return send_json_error(req, "503 Service Unavailable", "config_queue_full");
    }

    char response[64]{};
    const int written = std::snprintf(response, sizeof(response), "{\"accepted\":true}");
    if (written <= 0 || written >= static_cast<int>(sizeof(response))) {
        return ESP_FAIL;
    }

    (void)httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
}

esp_err_t config_reporting_post_handler(httpd_req_t* req) {
    if (req == nullptr || req->user_ctx == nullptr) {
        return ESP_FAIL;
    }

    auto* context = static_cast<WebRouteContext*>(req->user_ctx);
    char body[kMaxRequestBodyBytes]{};
    if (!read_request_body(req, body, sizeof(body))) {
        return send_json_error(req, "400 Bad Request", "invalid_body");
    }

    service::ReportingProfileWriteRequest request{};
    const service::ApplicationCommandParseStatus parse_status =
        service::parse_web_reporting_profile_request(body, &request);
    if (parse_status != service::ApplicationCommandParseStatus::kOk) {
        return send_json_error(req, "400 Bad Request", service::application_command_parse_error(parse_status));
    }

    // Deliberately `auto`, not a spelled-out Core-namespaced type: web_ui
    // adapters must not name Core symbols directly (INV-M030) -- the
    // DeviceId type stays opaque to this layer, which only needs .valid()
    // and to store it back into the service-owned ReportingProfileKey.
    const auto device_id = context->runtime->resolve_device_id_for_short_addr(request.short_addr);
    if (!device_id.valid()) {
        return send_json_error(req, "404 Not Found", "unknown_device");
    }
    request.profile.key.device_id = device_id;

    if (!context->runtime->post_reporting_profile_write(request.profile)) {
        return send_json_error(req, "503 Service Unavailable", "config_queue_full");
    }

    char response[64]{};
    const int written = std::snprintf(response, sizeof(response), "{\"accepted\":true}");
    if (written <= 0 || written >= static_cast<int>(sizeof(response))) {
        return ESP_FAIL;
    }

    (void)httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
}

}  // namespace

bool register_config_routes(void* server_handle, WebRouteContext* context) noexcept {
    if (server_handle == nullptr || context == nullptr) {
        return false;
    }

    httpd_uri_t config_get_uri{};
    config_get_uri.uri = "/api/config";
    config_get_uri.method = HTTP_GET;
    config_get_uri.handler = config_get_handler;
    config_get_uri.user_ctx = context;

    httpd_uri_t config_post_uri{};
    config_post_uri.uri = "/api/config";
    config_post_uri.method = HTTP_POST;
    config_post_uri.handler = config_post_handler;
    config_post_uri.user_ctx = context;

    httpd_uri_t config_reporting_post_uri{};
    config_reporting_post_uri.uri = "/api/config/reporting";
    config_reporting_post_uri.method = HTTP_POST;
    config_reporting_post_uri.handler = config_reporting_post_handler;
    config_reporting_post_uri.user_ctx = context;

    auto handle = static_cast<httpd_handle_t>(server_handle);
    if (!register_profile_scoped_uri_handler(handle, config_get_uri, service::Capability::kReadStatus)) {
        return false;
    }

    if (!register_profile_scoped_uri_handler(handle, config_post_uri, service::Capability::kManageNetwork)) {
        return false;
    }

    if (!register_profile_scoped_uri_handler(handle, config_reporting_post_uri, service::Capability::kManageNetwork)) {
        return false;
    }

    return true;
}

}  // namespace web_ui
