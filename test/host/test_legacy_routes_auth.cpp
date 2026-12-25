/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

// Built with CONFIG_ZGW_PRODUCTION_PROFILE=1: every legacy /api/* route must
// refuse a request without a session. They were once served to anybody.

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "service_runtime.hpp"
#include "session_store.hpp"
#include "web_handler_common.hpp"
#include "web_routes.hpp"

std::string g_last_status;
std::vector<httpd_uri_t> g_routes;

extern "C" int64_t esp_timer_get_time() {
    return 2000000LL;
}

extern "C" esp_err_t httpd_resp_set_type(httpd_req_t* req, const char* type) {
    (void)req;
    (void)type;
    return ESP_OK;
}

extern "C" esp_err_t httpd_resp_send(httpd_req_t* req, const char* buf, ssize_t len) {
    (void)req;
    (void)buf;
    (void)len;
    return ESP_OK;
}

extern "C" esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t* uri_handler) {
    (void)handle;
    g_routes.push_back(*uri_handler);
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
    (void)buf;
    (void)len;
    return 0;
}

extern "C" esp_err_t httpd_resp_send_chunk(httpd_req_t* req, const char* buf, ssize_t len) {
    (void)req;
    (void)buf;
    (void)len;
    return ESP_OK;
}

extern "C" esp_err_t httpd_req_get_url_query_str(httpd_req_t* req, char* buf, size_t len) {
    (void)req;
    (void)buf;
    (void)len;
    return ESP_FAIL;
}

extern "C" esp_err_t httpd_query_key_value(const char* qry, const char* key, char* val, size_t len) {
    (void)qry;
    (void)key;
    (void)val;
    (void)len;
    return ESP_FAIL;
}

int main() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    std::atomic<uint32_t> next_id{1};
    static service::SessionStoreState sessions{};
    web_ui::WebRouteContext context{};
    context.runtime = &runtime;
    context.next_correlation_id = &next_id;
    context.sessions = &sessions;

    void* server = &registry;
    assert(web_ui::register_device_routes(server, &context));
    assert(web_ui::register_network_routes(server, &context));
    assert(web_ui::register_config_routes(server, &context));
    assert(web_ui::register_ota_routes(server, &context));
    assert(web_ui::register_rcp_routes(server, &context));
    assert(g_routes.size() == 19U);

    for (const httpd_uri_t& route : g_routes) {
        g_last_status.clear();
        httpd_req_t req{};
        req.method = route.method;
        req.user_ctx = route.user_ctx;
        (void)route.handler(&req);
        std::printf("%s -> %s\n", route.uri, g_last_status.c_str());
        assert(g_last_status == "401 Unauthorized");
    }
    return 0;
}
