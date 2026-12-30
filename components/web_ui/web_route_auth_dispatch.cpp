/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "web_route_auth_dispatch.hpp"

#include <inttypes.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "log_tags.h"
// Route registration failures are silent by nature -- httpd just returns
// an error code at boot and the server refuses to start, with nothing to
// say which route was responsible. These logs earned their keep once
// already, isolating an inverted return-value check in the legacy
// registration call sites.
#define ZGW_ROUTE_LOGE(...) ESP_LOGE(LOG_TAG_WEB_SERVER, __VA_ARGS__)
#else
#define ZGW_ROUTE_LOGE(...) ((void)0)
#endif

#include <algorithm>
#include <iterator>

#include "admin_verifier.hpp"
#include "commissioning_window.hpp"
#include "hal_time.h"
#include "web_v1_common.hpp"

namespace web_ui {

namespace {

struct AuthenticatedRouteBinding {
    // `decltype(httpd_uri_t{}.handler)`, not the host-only `httpd_handler_t`
    // name: the real esp_http_server.h declares `httpd_uri_t::handler`
    // inline (`esp_err_t (*handler)(httpd_req_t *r)`), with no portable
    // named typedef -- `httpd_handler_t` only exists in this project's own
    // host mock (web_handler_common.hpp), so naming it here would not
    // compile against the real target.
    decltype(httpd_uri_t{}.handler) real_handler{nullptr};
    WebRouteContext* context{nullptr};
    service::Capability required{service::Capability::kReadStatus};
};

AuthenticatedRouteBinding g_bindings[kMaxAuthenticatedRoutes]{};
uint32_t g_binding_count = 0U;

esp_err_t authenticated_dispatch_trampoline(httpd_req_t* req) {
    if (req == nullptr) {
        return ESP_FAIL;
    }
    auto* binding = static_cast<AuthenticatedRouteBinding*>(req->user_ctx);
    if (binding == nullptr || binding->real_handler == nullptr || binding->context == nullptr) {
        return ESP_FAIL;
    }

    const service::RouteAuthResult result = authorize_v1_request(req, binding->context, binding->required);
    if (result != service::RouteAuthResult::kAllowed) {
        // Tells a page opened by IP address which address accepts commands.
        // Not a secret: mDNS and the certificate carry the same name.
        const char* const gateway_origin = binding->context->expected_origin;
        if (gateway_origin != nullptr && gateway_origin[0] != '\0') {
            (void)httpd_resp_set_hdr(req, "X-Gateway-Origin", gateway_origin);
        }
        // Tells the page to offer the first-time setup instead of sign-in.
        // Sign-in already answers differently while there is no administrator.
        if (result == service::RouteAuthResult::kUnauthenticated && !service::admin_credential_exists()) {
            const service::CommissioningWindowState* const window = binding->context->commissioning_window;
            const bool open =
                window != nullptr && service::commissioning_window_is_active(*window, hal_time_now_ms());
            (void)httpd_resp_set_hdr(req, "X-Setup", open ? "open" : "expired");
        }
        return send_v1_auth_error(req, result);
    }

    // Restore the user_ctx every real handler's own body expects
    // (WebRouteContext*, exactly as every pre-existing v1 registration
    // already sets it) -- the binding above was only ever a registration-
    // time/dispatch-time detail, invisible to the real handler.
    req->user_ctx = binding->context;
    return binding->real_handler(req);
}

}  // namespace

bool register_authenticated_uri_handler_v1(
    void* server_handle, const httpd_uri_t& uri_def, service::Capability required) noexcept {
    if (server_handle == nullptr || uri_def.handler == nullptr || uri_def.user_ctx == nullptr) {
        return false;
    }
    if (g_binding_count >= kMaxAuthenticatedRoutes) {
        ZGW_ROUTE_LOGE("binding table full at uri=%s", uri_def.uri != nullptr ? uri_def.uri : "?");
        return false;
    }

    AuthenticatedRouteBinding& binding = g_bindings[g_binding_count];
    binding.real_handler = uri_def.handler;
    binding.context = static_cast<WebRouteContext*>(uri_def.user_ctx);
    binding.required = required;
    ++g_binding_count;

    httpd_uri_t wrapped = uri_def;
    wrapped.handler = &authenticated_dispatch_trampoline;
    wrapped.user_ctx = &binding;

    const esp_err_t err = httpd_register_uri_handler(static_cast<httpd_handle_t>(server_handle), &wrapped);
    if (err != ESP_OK) {
        ZGW_ROUTE_LOGE(
            "httpd_register_uri_handler failed uri=%s count=%" PRIu32,
            uri_def.uri != nullptr ? uri_def.uri : "?", g_binding_count);
    }
    return err == ESP_OK;
}

bool register_profile_scoped_uri_handler(
    void* server_handle, const httpd_uri_t& uri_def, service::Capability required) noexcept {
#if defined(CONFIG_ZGW_PRODUCTION_PROFILE) && CONFIG_ZGW_PRODUCTION_PROFILE
    const bool ok = register_authenticated_uri_handler_v1(server_handle, uri_def, required);
    if (!ok) {
        ZGW_ROUTE_LOGE(
            "legacy route registration failed uri=%s bindings=%" PRIu32 "/%" PRIu32,
            uri_def.uri != nullptr ? uri_def.uri : "?", g_binding_count, kMaxAuthenticatedRoutes);
    }
    return ok;
#else
    (void)required;
    return httpd_register_uri_handler(static_cast<httpd_handle_t>(server_handle), &uri_def) == ESP_OK;
#endif
}

void reset_authenticated_route_bindings_for_test() noexcept {
    g_binding_count = 0U;
    std::fill(std::begin(g_bindings), std::end(g_bindings), AuthenticatedRouteBinding{});
}

}  // namespace web_ui
