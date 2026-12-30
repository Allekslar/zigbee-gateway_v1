/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "web_routes.hpp"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "log_tags.h"
#define ZGW_ROUTE_STEP(name, expr)                                        \
    if (!(expr)) {                                                       \
        ESP_LOGE(LOG_TAG_WEB_SERVER, "route group failed: %s", name);     \
        return false;                                                    \
    }
#else
#define ZGW_ROUTE_STEP(name, expr)                                        \
    if (!(expr)) {                                                       \
        return false;                                                    \
    }
#endif

namespace web_ui {

bool register_web_routes(void* server_handle, WebRouteContext* context) noexcept {
    if (server_handle == nullptr || context == nullptr || context->runtime == nullptr ||
        context->next_correlation_id == nullptr) {
        return false;
    }

    ZGW_ROUTE_STEP("static", register_static_routes(server_handle, context));

    ZGW_ROUTE_STEP("device", register_device_routes(server_handle, context));

    ZGW_ROUTE_STEP("network", register_network_routes(server_handle, context));

    ZGW_ROUTE_STEP("config", register_config_routes(server_handle, context));

    ZGW_ROUTE_STEP("ota", register_ota_routes(server_handle, context));

    ZGW_ROUTE_STEP("rcp", register_rcp_routes(server_handle, context));

    return true;
}

}  // namespace web_ui
