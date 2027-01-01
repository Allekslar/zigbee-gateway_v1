/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "hal_zigbee.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

static hal_zigbee_callbacks_t s_callbacks;
static void* s_context = 0;

// Forward-declared unconditionally (unlike most of this file's internals,
// these four are called from code paths compiled on both the ESP_PLATFORM
// and host-mock sides) so both build configurations see a prototype before
// first use.
void hal_zigbee_notify_device_joined(uint16_t short_addr);
void hal_zigbee_notify_device_left(uint16_t short_addr);
void hal_zigbee_notify_device_joined_with_identity(uint16_t short_addr, const uint8_t* ieee_addr);
void hal_zigbee_notify_device_left_with_identity(uint16_t short_addr, const uint8_t* ieee_addr);
void hal_zigbee_notify_device_found(uint16_t short_addr, const uint8_t* ieee_addr);
void hal_zigbee_notify_device_endpoint(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    const uint16_t* server_clusters,
    uint8_t server_cluster_count);

#ifndef ESP_PLATFORM
#include "hal_zigbee_test.h"
static bool s_mock_network_formed = true;
static uint32_t s_mock_primary_channel_mask = 0U;
static uint8_t s_mock_channel = 13U;
static uint8_t s_mock_requested_channel = 0U;
static unsigned s_mock_channel_changes = 0U;
static uint16_t s_mock_join_window_seconds = 0U;
static unsigned s_mock_open_requests = 0U;
static bool s_mock_next_formation_status_once_armed = false;
static unsigned s_mock_init_failures = 0U;
static hal_zigbee_status_t s_mock_next_formation_status_once = HAL_ZIGBEE_STATUS_OK;
#endif

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal_memory.h"
#include "log_tags.h"

#if defined(CONFIG_ZB_ENABLED) && CONFIG_ZB_ENABLED
#include "esp_err.h"
#include "esp_zigbee_cluster.h"
#include "esp_zigbee_core.h"
#include "esp_zigbee_endpoint.h"
#include "nwk/esp_zigbee_nwk.h"
#include "zboss_api.h"
#include "zcl/esp_zigbee_zcl_command.h"
#include "zcl/esp_zigbee_zcl_common.h"
#include "zcl/esp_zigbee_zcl_core.h"
#include "zdo/esp_zigbee_zdo_command.h"
#include "zdo/esp_zigbee_zdo_common.h"
#if defined(CONFIG_ESP_COEX_SW_COEXIST_ENABLE) && CONFIG_ESP_COEX_SW_COEXIST_ENABLE
#include "esp_coexist.h"
#endif
#define HAL_ZIGBEE_HAS_ESP_ZB_SDK 1
#else
#define HAL_ZIGBEE_HAS_ESP_ZB_SDK 0
#endif

// Target adapter contract:
// This weak symbol is a placeholder only. Production ESP target builds should
// provide a strong implementation from the real Zigbee stack adapter.
static const char* kTag = LOG_TAG_HAL_ZIGBEE;
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
static bool s_stack_started = false;
static bool s_network_formed = false;
static bool s_coex_enabled = false;
static bool s_endpoint_registered = false;
static TaskHandle_t s_stack_task_handle = NULL;
static bool s_permit_join_open = false;
static int64_t s_permit_join_deadline_us = 0;
static int64_t s_explicit_permit_join_deadline_us = 0;
static bool s_implicit_permit_join_close_scheduled = false;
static portMUX_TYPE s_join_state_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_primary_channel_mask = (1UL << 13);
static volatile uint8_t s_channel = 0U;  // written in the Zigbee task only
// Time for the devices to hear the broadcast on the old channel.
static const uint32_t kOwnChannelChangeDelayMs = 3000U;
// The stack takes a while to apply it: look every second, for less time than
// the service waits before it asks again.
static const uint32_t kChannelCheckPeriodMs = 1000U;
static const uint8_t kChannelCheckMax = 20U;
static uint8_t s_channel_checks = 0U;
static uint8_t s_max_children = 16U;
static const uint8_t kGatewayEndpoint = 1U;
static const uint8_t kDefaultOnOffEndpoint = 1U;
static const TickType_t kDeviceRemoveLockTimeout = pdMS_TO_TICKS(2000);
static const int64_t kCommandBridgeEntryTtlUs = 60LL * 1000LL * 1000LL;

typedef enum {
    COMMAND_KIND_ON_OFF = 0,
    COMMAND_KIND_CONFIGURE_REPORTING,
    COMMAND_KIND_READ_ATTRIBUTE,
} command_kind_t;

typedef struct {
    bool in_use;
    command_kind_t kind;
    uint8_t endpoint;       // the last three: reads only
    uint16_t cluster_id;
    uint16_t attribute_id;
    uint8_t tsn;
    uint8_t command_id;
    uint16_t short_addr;
    uint32_t correlation_id;
    int64_t created_at_us;
} command_bridge_entry_t;

enum { kCommandBridgeCapacity = 16 };
static command_bridge_entry_t s_command_bridge[kCommandBridgeCapacity];
static portMUX_TYPE s_command_bridge_lock = portMUX_INITIALIZER_UNLOCKED;
enum { kKnownDeviceIdentityCapacity = 64 };
enum { kRecentDepartureCapacity = 16 };
static const int64_t kRecentDepartureTtlUs = 15LL * 1000LL * 1000LL;
typedef struct {
    bool in_use;
    esp_zb_ieee_addr_t ieee_addr;
    uint16_t short_addr;
} known_device_identity_t;
static known_device_identity_t s_known_device_identities[kKnownDeviceIdentityCapacity];
static portMUX_TYPE s_known_device_identities_lock = portMUX_INITIALIZER_UNLOCKED;
typedef struct {
    bool in_use;
    uint16_t short_addr;
    int64_t expires_at_us;
} recent_departure_entry_t;
static recent_departure_entry_t s_recent_departures[kRecentDepartureCapacity];
static portMUX_TYPE s_recent_departures_lock = portMUX_INITIALIZER_UNLOCKED;

void hal_zigbee_notify_attribute_report(
    uint16_t short_addr,
    uint16_t cluster_id,
    uint16_t attribute_id,
    bool value_bool,
    uint32_t value_u32);
void hal_zigbee_notify_command_result(uint32_t correlation_id, hal_zigbee_result_t result);
void hal_zigbee_notify_interview_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    hal_zigbee_result_t result);
void hal_zigbee_notify_bind_result(uint32_t correlation_id, uint16_t short_addr, hal_zigbee_result_t result);
void hal_zigbee_notify_configure_reporting_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    hal_zigbee_result_t result);
void hal_zigbee_notify_attribute_report_raw(const hal_zigbee_raw_attribute_report_t* report);
void hal_zigbee_notify_read_attribute_result(
    uint32_t correlation_id,
    const hal_zigbee_read_attr_result_t* result);

static bool is_valid_short_addr(uint16_t short_addr) {
    return short_addr != 0xFFFFU && short_addr != 0x0000U;
}

static uint16_t resolve_short_from_ieee(esp_zb_ieee_addr_t ieee_addr);
static bool is_valid_ieee_addr(const esp_zb_ieee_addr_t ieee_addr);

static const char* device_update_status_to_string(uint8_t status) {
    switch (status) {
        case ESP_ZB_ZDO_STANDARD_DEV_SECURED_REJOIN:
            return "secured_rejoin";
        case ESP_ZB_ZDO_STANDARD_DEV_UNSECURED_JOIN:
            return "unsecured_join";
        case ESP_ZB_ZDO_STANDARD_DEV_LEFT:
            return "left";
        case ESP_ZB_ZDO_STANDARD_DEV_TC_REJOIN:
            return "tc_rejoin";
        default:
            return "unknown";
    }
}

static const char* authorization_type_to_string(uint8_t authorization_type) {
    switch (authorization_type) {
        case 0x00U:
            return "legacy_pre_r21";
        case 0x01U:
            return "r21_tclk";
        case 0x02U:
            return "se_cbke";
        default:
            return "unknown";
    }
}

static const char* authorization_status_to_string(uint8_t authorization_type, uint8_t authorization_status) {
    switch (authorization_type) {
        case 0x00U:
            switch (authorization_status) {
                case 0x00U:
                    return "success";
                case 0x01U:
                    return "failed";
                default:
                    return "unknown";
            }
        case 0x01U:
            switch (authorization_status) {
                case 0x00U:
                    return "success";
                case 0x01U:
                    return "timeout";
                case 0x02U:
                    return "failed";
                default:
                    return "unknown";
            }
        case 0x02U:
            return authorization_status == 0x00U ? "success" : "unknown";
        default:
            return "unknown";
    }
}

typedef enum {
    ZIGBEE_SIGNAL_LOG_INFO = 0,
    ZIGBEE_SIGNAL_LOG_WARN,
    ZIGBEE_SIGNAL_LOG_ERROR,
} zigbee_signal_log_level_t;

static zigbee_signal_log_level_t classify_zigbee_signal_log_level(
    esp_zb_app_signal_type_t signal_type,
    esp_err_t status) {
    switch (signal_type) {
        case ESP_ZB_ZDO_SIGNAL_PRODUCTION_CONFIG_READY:
            return ZIGBEE_SIGNAL_LOG_INFO;
        case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
        case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
        case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
            return (status == ESP_OK) ? ZIGBEE_SIGNAL_LOG_INFO : ZIGBEE_SIGNAL_LOG_ERROR;
        case ESP_ZB_ZDO_SIGNAL_ERROR:
            return ZIGBEE_SIGNAL_LOG_ERROR;
        case ESP_ZB_BDB_SIGNAL_FORMATION:
        case ESP_ZB_BDB_SIGNAL_STEERING:
        case ESP_ZB_BDB_SIGNAL_TC_REJOIN_DONE:
        case ESP_ZB_BDB_SIGNAL_STEERING_CANCELLED:
        case ESP_ZB_BDB_SIGNAL_FORMATION_CANCELLED:
        case ESP_ZB_BDB_SIGNAL_TOUCHLINK:
        case ESP_ZB_BDB_SIGNAL_TOUCHLINK_TARGET:
        case ESP_ZB_BDB_SIGNAL_TOUCHLINK_NWK:
        case ESP_ZB_NLME_STATUS_INDICATION:
        case ESP_ZB_NWK_SIGNAL_PANID_CONFLICT_DETECTED:
        case ESP_ZB_ZDO_DEVICE_UNAVAILABLE:
            return (status == ESP_OK) ? ZIGBEE_SIGNAL_LOG_INFO : ZIGBEE_SIGNAL_LOG_WARN;
        default:
            return (status == ESP_OK) ? ZIGBEE_SIGNAL_LOG_INFO : ZIGBEE_SIGNAL_LOG_WARN;
    }
}

static void log_zigbee_app_signal(esp_zb_app_signal_type_t signal_type, esp_err_t status) {
    const char* signal_name = esp_zb_zdo_signal_to_string(signal_type);
    if (signal_type == ESP_ZB_ZDO_SIGNAL_PRODUCTION_CONFIG_READY && status == ESP_FAIL) {
        ESP_LOGI(
            kTag,
            "Zigbee app signal: %s (%u), no production config in storage",
            signal_name,
            (unsigned)signal_type);
        return;
    }

    switch (classify_zigbee_signal_log_level(signal_type, status)) {
        case ZIGBEE_SIGNAL_LOG_ERROR:
            ESP_LOGE(kTag, "Zigbee app signal: %s (%u), status=%s", signal_name, (unsigned)signal_type, esp_err_to_name(status));
            return;
        case ZIGBEE_SIGNAL_LOG_WARN:
            ESP_LOGW(kTag, "Zigbee app signal: %s (%u), status=%s", signal_name, (unsigned)signal_type, esp_err_to_name(status));
            return;
        case ZIGBEE_SIGNAL_LOG_INFO:
        default:
            ESP_LOGI(kTag, "Zigbee app signal: %s (%u), status=%s", signal_name, (unsigned)signal_type, esp_err_to_name(status));
            return;
    }
}

static void log_ieee_addr(const char* prefix, const esp_zb_ieee_addr_t ieee_addr) {
    if (prefix == NULL || !is_valid_ieee_addr(ieee_addr)) {
        return;
    }

    ESP_LOGI(
        kTag,
        "%s%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
        prefix,
        ieee_addr[0],
        ieee_addr[1],
        ieee_addr[2],
        ieee_addr[3],
        ieee_addr[4],
        ieee_addr[5],
        ieee_addr[6],
        ieee_addr[7]);
}

static bool is_valid_ieee_addr(const esp_zb_ieee_addr_t ieee_addr) {
    if (ieee_addr == NULL) {
        return false;
    }
    for (size_t i = 0; i < sizeof(esp_zb_ieee_addr_t); ++i) {
        if (ieee_addr[i] != 0U) {
            return true;
        }
    }
    return false;
}

static void clear_known_device_identities(void) {
    portENTER_CRITICAL(&s_known_device_identities_lock);
    memset(s_known_device_identities, 0, sizeof(s_known_device_identities));
    portEXIT_CRITICAL(&s_known_device_identities_lock);
}

static void prune_recent_departures_locked(int64_t now_us) {
    for (size_t i = 0; i < kRecentDepartureCapacity; ++i) {
        if (!s_recent_departures[i].in_use || now_us < s_recent_departures[i].expires_at_us) {
            continue;
        }
        memset(&s_recent_departures[i], 0, sizeof(s_recent_departures[i]));
    }
}

static void note_recent_departure(uint16_t short_addr) {
    if (!is_valid_short_addr(short_addr)) {
        return;
    }

    const int64_t now_us = esp_timer_get_time();
    recent_departure_entry_t* slot = NULL;

    portENTER_CRITICAL(&s_recent_departures_lock);
    prune_recent_departures_locked(now_us);

    for (size_t i = 0; i < kRecentDepartureCapacity; ++i) {
        if (!s_recent_departures[i].in_use || s_recent_departures[i].short_addr != short_addr) {
            continue;
        }
        slot = &s_recent_departures[i];
        break;
    }

    if (slot == NULL) {
        for (size_t i = 0; i < kRecentDepartureCapacity; ++i) {
            if (s_recent_departures[i].in_use) {
                continue;
            }
            slot = &s_recent_departures[i];
            break;
        }
    }

    if (slot == NULL) {
        slot = &s_recent_departures[0];
        for (size_t i = 1; i < kRecentDepartureCapacity; ++i) {
            if (s_recent_departures[i].expires_at_us < slot->expires_at_us) {
                slot = &s_recent_departures[i];
            }
        }
    }

    slot->in_use = true;
    slot->short_addr = short_addr;
    slot->expires_at_us = now_us + kRecentDepartureTtlUs;
    portEXIT_CRITICAL(&s_recent_departures_lock);
}

static bool was_recently_departed(uint16_t short_addr) {
    if (!is_valid_short_addr(short_addr)) {
        return false;
    }

    const int64_t now_us = esp_timer_get_time();
    bool found = false;
    portENTER_CRITICAL(&s_recent_departures_lock);
    prune_recent_departures_locked(now_us);
    for (size_t i = 0; i < kRecentDepartureCapacity; ++i) {
        if (!s_recent_departures[i].in_use || s_recent_departures[i].short_addr != short_addr) {
            continue;
        }
        found = true;
        break;
    }
    portEXIT_CRITICAL(&s_recent_departures_lock);
    return found;
}

static void clear_recent_departure(uint16_t short_addr) {
    if (!is_valid_short_addr(short_addr)) {
        return;
    }

    portENTER_CRITICAL(&s_recent_departures_lock);
    for (size_t i = 0; i < kRecentDepartureCapacity; ++i) {
        if (!s_recent_departures[i].in_use || s_recent_departures[i].short_addr != short_addr) {
            continue;
        }
        memset(&s_recent_departures[i], 0, sizeof(s_recent_departures[i]));
    }
    portEXIT_CRITICAL(&s_recent_departures_lock);
}

static bool find_known_device_by_ieee(
    const esp_zb_ieee_addr_t ieee_addr,
    known_device_identity_t* out_identity) {
    if (!is_valid_ieee_addr(ieee_addr) || out_identity == NULL) {
        return false;
    }

    bool found = false;
    portENTER_CRITICAL(&s_known_device_identities_lock);
    for (size_t i = 0; i < kKnownDeviceIdentityCapacity; ++i) {
        if (!s_known_device_identities[i].in_use ||
            memcmp(s_known_device_identities[i].ieee_addr, ieee_addr, sizeof(esp_zb_ieee_addr_t)) != 0) {
            continue;
        }
        *out_identity = s_known_device_identities[i];
        found = true;
        break;
    }
    portEXIT_CRITICAL(&s_known_device_identities_lock);
    return found;
}

static void upsert_known_device_identity(const esp_zb_ieee_addr_t ieee_addr, uint16_t short_addr) {
    if (!is_valid_ieee_addr(ieee_addr)) {
        return;
    }

    known_device_identity_t* slot = NULL;
    portENTER_CRITICAL(&s_known_device_identities_lock);

    for (size_t i = 0; i < kKnownDeviceIdentityCapacity; ++i) {
        if (!s_known_device_identities[i].in_use ||
            memcmp(s_known_device_identities[i].ieee_addr, ieee_addr, sizeof(esp_zb_ieee_addr_t)) != 0) {
            continue;
        }
        slot = &s_known_device_identities[i];
        break;
    }

    if (slot == NULL) {
        for (size_t i = 0; i < kKnownDeviceIdentityCapacity; ++i) {
            if (s_known_device_identities[i].in_use) {
                continue;
            }
            slot = &s_known_device_identities[i];
            break;
        }
    }

    if (slot != NULL) {
        slot->in_use = true;
        memcpy(slot->ieee_addr, ieee_addr, sizeof(esp_zb_ieee_addr_t));
        slot->short_addr = short_addr;
    }
    portEXIT_CRITICAL(&s_known_device_identities_lock);
}

static void remove_known_device_identity(const esp_zb_ieee_addr_t ieee_addr, uint16_t short_addr) {
    portENTER_CRITICAL(&s_known_device_identities_lock);
    for (size_t i = 0; i < kKnownDeviceIdentityCapacity; ++i) {
        if (!s_known_device_identities[i].in_use) {
            continue;
        }
        const bool ieee_match =
            is_valid_ieee_addr(ieee_addr) &&
            memcmp(s_known_device_identities[i].ieee_addr, ieee_addr, sizeof(esp_zb_ieee_addr_t)) == 0;
        const bool short_match = is_valid_short_addr(short_addr) && s_known_device_identities[i].short_addr == short_addr;
        if (!ieee_match && !short_match) {
            continue;
        }
        memset(&s_known_device_identities[i], 0, sizeof(s_known_device_identities[i]));
    }
    portEXIT_CRITICAL(&s_known_device_identities_lock);
}

static void clear_command_bridge(void) {
    portENTER_CRITICAL(&s_command_bridge_lock);
    memset(s_command_bridge, 0, sizeof(s_command_bridge));
    portEXIT_CRITICAL(&s_command_bridge_lock);
}

static bool is_command_bridge_entry_expired(const command_bridge_entry_t* entry, int64_t now_us) {
    if (entry == NULL || !entry->in_use) {
        return false;
    }
    if (now_us < entry->created_at_us) {
        return false;
    }
    return (now_us - entry->created_at_us) > kCommandBridgeEntryTtlUs;
}

static void prune_expired_command_bridge_entries_locked(int64_t now_us) {
    for (size_t i = 0; i < kCommandBridgeCapacity; ++i) {
        if (!is_command_bridge_entry_expired(&s_command_bridge[i], now_us)) {
            continue;
        }
        memset(&s_command_bridge[i], 0, sizeof(s_command_bridge[i]));
    }
}

static bool track_request(
    command_kind_t kind,
    uint8_t tsn,
    uint8_t command_id,
    uint16_t short_addr,
    uint8_t endpoint,
    uint16_t cluster_id,
    uint16_t attribute_id,
    uint32_t correlation_id) {
    if (correlation_id == 0U) {
        return false;
    }

    const int64_t now_us = esp_timer_get_time();
    bool evicted_oldest = false;
    command_bridge_entry_t* slot = NULL;

    portENTER_CRITICAL(&s_command_bridge_lock);
    prune_expired_command_bridge_entries_locked(now_us);

    for (size_t i = 0; i < kCommandBridgeCapacity; ++i) {
        if (s_command_bridge[i].in_use && s_command_bridge[i].tsn == tsn) {
            slot = &s_command_bridge[i];
            break;
        }
    }

    if (slot == NULL) {
        for (size_t i = 0; i < kCommandBridgeCapacity; ++i) {
            if (!s_command_bridge[i].in_use) {
                slot = &s_command_bridge[i];
                break;
            }
        }
    }

    if (slot == NULL) {
        slot = &s_command_bridge[0];
        for (size_t i = 1; i < kCommandBridgeCapacity; ++i) {
            if (s_command_bridge[i].created_at_us < slot->created_at_us) {
                slot = &s_command_bridge[i];
            }
        }
        evicted_oldest = true;
    }

    memset(slot, 0, sizeof(*slot));
    slot->in_use = true;
    slot->kind = kind;
    slot->endpoint = endpoint;
    slot->cluster_id = cluster_id;
    slot->attribute_id = attribute_id;
    slot->tsn = tsn;
    slot->command_id = command_id;
    slot->short_addr = short_addr;
    slot->correlation_id = correlation_id;
    slot->created_at_us = now_us;
    portEXIT_CRITICAL(&s_command_bridge_lock);

    if (evicted_oldest) {
        ESP_LOGW(
            kTag,
            "Command bridge full, evicted oldest entry to track tsn=%u correlation_id=%lu",
            (unsigned)tsn,
            (unsigned long)correlation_id);
    }
    return true;
}

static bool track_command_bridge_entry(
    uint8_t tsn,
    uint8_t command_id,
    uint16_t short_addr,
    uint32_t correlation_id) {
    return track_request(COMMAND_KIND_ON_OFF, tsn, command_id, short_addr, 0U, 0U, 0U, correlation_id);
}

// kind: NULL for an answer that any request can get.
static bool consume_command_bridge_entry(
    uint8_t tsn, const command_kind_t* kind, command_bridge_entry_t* out_entry) {
    if (out_entry == NULL) {
        return false;
    }

    memset(out_entry, 0, sizeof(*out_entry));
    const int64_t now_us = esp_timer_get_time();
    bool found = false;

    portENTER_CRITICAL(&s_command_bridge_lock);
    prune_expired_command_bridge_entries_locked(now_us);

    for (size_t i = 0; i < kCommandBridgeCapacity; ++i) {
        if (!s_command_bridge[i].in_use || s_command_bridge[i].tsn != tsn ||
            (kind != NULL && s_command_bridge[i].kind != *kind)) {
            continue;
        }

        *out_entry = s_command_bridge[i];
        memset(&s_command_bridge[i], 0, sizeof(s_command_bridge[i]));
        found = true;
        break;
    }
    portEXIT_CRITICAL(&s_command_bridge_lock);
    return found;
}

static hal_zigbee_result_t map_send_status_to_hal_result(esp_err_t status) {
    if (status == ESP_OK) {
        return HAL_ZIGBEE_RESULT_SUCCESS;
    }
    if (status == ESP_ERR_TIMEOUT) {
        return HAL_ZIGBEE_RESULT_TIMEOUT;
    }
    return HAL_ZIGBEE_RESULT_FAILED;
}

static hal_zigbee_result_t map_zcl_status_to_hal_result(esp_zb_zcl_status_t status) {
    if (status == ESP_ZB_ZCL_STATUS_SUCCESS) {
        return HAL_ZIGBEE_RESULT_SUCCESS;
    }
    if (status == ESP_ZB_ZCL_STATUS_TIMEOUT) {
        return HAL_ZIGBEE_RESULT_TIMEOUT;
    }
    return HAL_ZIGBEE_RESULT_FAILED;
}

static void notify_read_result(
    const command_bridge_entry_t* request,
    hal_zigbee_result_t result,
    const uint8_t* value,
    uint8_t value_len) {
    const hal_zigbee_read_attr_result_t answer = {
        .short_addr = request->short_addr,
        .endpoint = request->endpoint,
        .cluster_id = request->cluster_id,
        .attribute_id = request->attribute_id,
        .result = result,
        .value = value,
        .value_len = value_len,
    };
    hal_zigbee_notify_read_attribute_result(request->correlation_id, &answer);
}

// Ends a request for which there is no value: refused, not sent, or confirmed.
static void finish_request(const command_bridge_entry_t* request, hal_zigbee_result_t result) {
    switch (request->kind) {
        case COMMAND_KIND_CONFIGURE_REPORTING:
            hal_zigbee_notify_configure_reporting_result(request->correlation_id, request->short_addr, result);
            break;
        case COMMAND_KIND_READ_ATTRIBUTE:
            // Even a "success" here brought no value.
            notify_read_result(
                request,
                result == HAL_ZIGBEE_RESULT_TIMEOUT ? HAL_ZIGBEE_RESULT_TIMEOUT : HAL_ZIGBEE_RESULT_FAILED,
                NULL,
                0U);
            break;
        case COMMAND_KIND_ON_OFF:
        default:
            hal_zigbee_notify_command_result(request->correlation_id, result);
            break;
    }
}

static void zigbee_command_send_status_handler(esp_zb_zcl_command_send_status_message_t message) {
    if (message.status == ESP_OK) {
        return;
    }

    command_bridge_entry_t bridge_entry = {0};
    if (!consume_command_bridge_entry(message.tsn, NULL, &bridge_entry)) {
        ESP_LOGD(
            kTag,
            "send_status without tracked TSN tsn=%u status=%s",
            (unsigned)message.tsn,
            esp_err_to_name(message.status));
        return;
    }

    // For a question, "failed" is the device's own refusal; this one never got there.
    const hal_zigbee_result_t result = bridge_entry.kind == COMMAND_KIND_ON_OFF
                                           ? map_send_status_to_hal_result(message.status)
                                           : HAL_ZIGBEE_RESULT_TIMEOUT;
    if (was_recently_departed(bridge_entry.short_addr)) {
        ESP_LOGI(
            kTag,
            "Ignoring late send failure for departed short_addr=0x%04x tsn=%u correlation_id=%lu status=%s",
            (unsigned)bridge_entry.short_addr,
            (unsigned)message.tsn,
            (unsigned long)bridge_entry.correlation_id,
            esp_err_to_name(message.status));
    } else {
        ESP_LOGW(
            kTag,
            "Send failed short_addr=0x%04x tsn=%u correlation_id=%lu status=%s",
            (unsigned)bridge_entry.short_addr,
            (unsigned)message.tsn,
            (unsigned long)bridge_entry.correlation_id,
            esp_err_to_name(message.status));
    }
    finish_request(&bridge_entry, result);
}

// A battery device sleeps through the search after a gateway restart, but its
// own report gives it away.
static void introduce_reporting_device(uint16_t short_addr) {
    bool known = false;
    portENTER_CRITICAL(&s_known_device_identities_lock);
    for (size_t i = 0; i < kKnownDeviceIdentityCapacity && !known; ++i) {
        known = s_known_device_identities[i].in_use && s_known_device_identities[i].short_addr == short_addr;
    }
    portEXIT_CRITICAL(&s_known_device_identities_lock);
    esp_zb_ieee_addr_t ieee_addr = {0};
    if (known || esp_zb_ieee_address_by_short(short_addr, ieee_addr) != ESP_OK || !is_valid_ieee_addr(ieee_addr)) {
        return;
    }
    upsert_known_device_identity(ieee_addr, short_addr);
    hal_zigbee_notify_device_found(short_addr, ieee_addr);
}

static void handle_attribute_report(const esp_zb_zcl_report_attr_message_t* message) {
    if (message->status != ESP_ZB_ZCL_STATUS_SUCCESS || message->src_address.addr_type != ESP_ZB_ZCL_ADDR_TYPE_SHORT ||
        !is_valid_short_addr(message->src_address.u.short_addr) || message->attribute.data.value == NULL ||
        message->attribute.data.size == 0U || message->attribute.data.size > UINT8_MAX) {
        return;
    }
    const uint16_t short_addr = message->src_address.u.short_addr;
    ESP_LOGI(
        kTag,
        "Report short_addr=0x%04x ep=%u cluster=0x%04x attr=0x%04x type=0x%02x size=%u first=0x%02x",
        (unsigned)short_addr,
        (unsigned)message->src_endpoint,
        (unsigned)message->cluster,
        (unsigned)message->attribute.id,
        (unsigned)message->attribute.data.type,
        (unsigned)message->attribute.data.size,
        (unsigned)*(const uint8_t*)message->attribute.data.value);
    introduce_reporting_device(short_addr);
    const hal_zigbee_raw_attribute_report_t report = {
        .short_addr = short_addr,
        .endpoint = message->src_endpoint,
        .cluster_id = message->cluster,
        .attribute_id = message->attribute.id,
        .zcl_data_type = (uint8_t)message->attribute.data.type,
        .payload = (const uint8_t*)message->attribute.data.value,
        .payload_len = (uint8_t)message->attribute.data.size,
    };
    hal_zigbee_notify_attribute_report_raw(&report);
}

static void handle_read_response(const esp_zb_zcl_cmd_read_attr_resp_message_t* message) {
    const command_kind_t kind = COMMAND_KIND_READ_ATTRIBUTE;
    command_bridge_entry_t request = {0};
    if (!consume_command_bridge_entry(message->info.header.tsn, &kind, &request)) {
        return;
    }
    const esp_zb_zcl_read_attr_resp_variable_t* variable = message->variables;
    while (variable != NULL && variable->attribute.id != request.attribute_id) {
        variable = variable->next;
    }
    if (message->info.status != ESP_ZB_ZCL_STATUS_SUCCESS || variable == NULL ||
        variable->status != ESP_ZB_ZCL_STATUS_SUCCESS || variable->attribute.data.value == NULL ||
        variable->attribute.data.size > UINT8_MAX) {
        finish_request(&request, HAL_ZIGBEE_RESULT_FAILED);
        return;
    }
    notify_read_result(
        &request,
        HAL_ZIGBEE_RESULT_SUCCESS,
        (const uint8_t*)variable->attribute.data.value,
        (uint8_t)variable->attribute.data.size);
}

static void handle_configure_reporting_response(const esp_zb_zcl_cmd_config_report_resp_message_t* message) {
    const command_kind_t kind = COMMAND_KIND_CONFIGURE_REPORTING;
    command_bridge_entry_t request = {0};
    if (!consume_command_bridge_entry(message->info.header.tsn, &kind, &request)) {
        return;
    }
    esp_zb_zcl_status_t status = message->info.status;
    for (const esp_zb_zcl_config_report_resp_variable_t* variable = message->variables;
         status == ESP_ZB_ZCL_STATUS_SUCCESS && variable != NULL;
         variable = variable->next) {
        status = variable->status;
    }
    ESP_LOGI(
        kTag,
        "Configure reporting answer short_addr=0x%04x status=0x%02x",
        (unsigned)request.short_addr,
        (unsigned)status);
    finish_request(&request, map_zcl_status_to_hal_result(status));
}

static esp_err_t zigbee_core_action_handler(esp_zb_core_action_callback_id_t callback_id, const void* message) {
    if (message == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    switch (callback_id) {
        case ESP_ZB_CORE_REPORT_ATTR_CB_ID:
            handle_attribute_report((const esp_zb_zcl_report_attr_message_t*)message);
            return ESP_OK;
        case ESP_ZB_CORE_CMD_READ_ATTR_RESP_CB_ID:
            handle_read_response((const esp_zb_zcl_cmd_read_attr_resp_message_t*)message);
            return ESP_OK;
        case ESP_ZB_CORE_CMD_REPORT_CONFIG_RESP_CB_ID:
            handle_configure_reporting_response((const esp_zb_zcl_cmd_config_report_resp_message_t*)message);
            return ESP_OK;
        case ESP_ZB_CORE_CMD_DEFAULT_RESP_CB_ID:
            break;
        default:
            return ESP_OK;
    }

    const esp_zb_zcl_cmd_default_resp_message_t* default_resp =
        (const esp_zb_zcl_cmd_default_resp_message_t*)message;
    const uint8_t tsn = default_resp->info.header.tsn;

    command_bridge_entry_t bridge_entry = {0};
    if (!consume_command_bridge_entry(tsn, NULL, &bridge_entry)) {
        ESP_LOGD(
            kTag,
            "default_resp without tracked TSN tsn=%u cmd=0x%02x status=0x%02x",
            (unsigned)tsn,
            (unsigned)default_resp->resp_to_cmd,
            (unsigned)default_resp->status_code);
        return ESP_OK;
    }

    const hal_zigbee_result_t result = map_zcl_status_to_hal_result(default_resp->status_code);
    ESP_LOGI(
        kTag,
        "%s result short_addr=0x%04x tsn=%u correlation_id=%lu zcl_status=0x%02x",
        bridge_entry.kind == COMMAND_KIND_ON_OFF ? "On/Off" : "Request",
        (unsigned)bridge_entry.short_addr,
        (unsigned)tsn,
        (unsigned long)bridge_entry.correlation_id,
        (unsigned)default_resp->status_code);
    finish_request(&bridge_entry, result);
    return ESP_OK;
}

static void set_join_window_state(bool open, uint8_t duration_seconds) {
    portENTER_CRITICAL(&s_join_state_lock);
    s_permit_join_open = open;
    if (open && duration_seconds > 0U) {
        s_permit_join_deadline_us =
            esp_timer_get_time() + (int64_t)duration_seconds * 1000LL * 1000LL;
    } else {
        s_permit_join_deadline_us = 0;
    }
    portEXIT_CRITICAL(&s_join_state_lock);
}

static void set_explicit_join_window_expectation(bool open, uint8_t duration_seconds) {
#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
    portENTER_CRITICAL(&s_join_state_lock);
    if (open && duration_seconds > 0U) {
        s_explicit_permit_join_deadline_us =
            esp_timer_get_time() + (int64_t)duration_seconds * 1000LL * 1000LL;
    } else {
        s_explicit_permit_join_deadline_us = 0;
        s_implicit_permit_join_close_scheduled = false;
    }
    portEXIT_CRITICAL(&s_join_state_lock);
#else
    (void)open;
    (void)duration_seconds;
#endif
}

static bool should_suppress_implicit_permit_join(uint8_t duration_seconds) {
#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (duration_seconds < ESP_ZB_BDB_MIN_COMMISSIONING_TIME) {
        return false;
    }

    const int64_t now_us = esp_timer_get_time();
    bool suppress = false;

    portENTER_CRITICAL(&s_join_state_lock);
    if (s_explicit_permit_join_deadline_us > 0 && now_us >= s_explicit_permit_join_deadline_us) {
        s_explicit_permit_join_deadline_us = 0;
    }
    suppress = s_explicit_permit_join_deadline_us == 0;
    portEXIT_CRITICAL(&s_join_state_lock);

    return suppress;
#else
    (void)duration_seconds;
    return false;
#endif
}

static void close_implicit_permit_join_alarm(uint8_t param) {
#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
    (void)param;

    portENTER_CRITICAL(&s_join_state_lock);
    s_implicit_permit_join_close_scheduled = false;
    portEXIT_CRITICAL(&s_join_state_lock);

    if (!s_stack_started || !esp_zb_is_started()) {
        set_join_window_state(false, 0U);
        return;
    }

    const esp_err_t err = esp_zb_bdb_close_network();
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "Failed to suppress implicit permit-join window: %s", esp_err_to_name(err));
        return;
    }

    set_join_window_state(false, 0U);
    ESP_LOGI(kTag, "Suppressed implicit permit-join window opened by stack after authorization");
#else
    (void)param;
#endif
}

static void schedule_implicit_permit_join_close(void) {
#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
    bool schedule = false;

    portENTER_CRITICAL(&s_join_state_lock);
    if (!s_implicit_permit_join_close_scheduled) {
        s_implicit_permit_join_close_scheduled = true;
        schedule = true;
    }
    portEXIT_CRITICAL(&s_join_state_lock);

    if (schedule) {
        esp_zb_scheduler_alarm(close_implicit_permit_join_alarm, 0U, 0U);
    }
#endif
}

static void notify_join_with_source(uint16_t short_addr, const uint8_t* ieee_addr, const char* source_tag) {
    if (!is_valid_short_addr(short_addr)) {
        ESP_LOGW(kTag, "Ignore join from %s with invalid short_addr=0x%04x", source_tag, (unsigned)short_addr);
        return;
    }

    clear_recent_departure(short_addr);
    ESP_LOGI(kTag, "Join candidate from %s short_addr=0x%04x", source_tag, (unsigned)short_addr);
    hal_zigbee_notify_device_joined_with_identity(short_addr, ieee_addr);
}

static void notify_left_with_source(uint16_t short_addr, const uint8_t* ieee_addr, const char* source_tag) {
    if (!is_valid_short_addr(short_addr)) {
        ESP_LOGW(kTag, "Ignore leave from %s with invalid short_addr=0x%04x", source_tag, (unsigned)short_addr);
        return;
    }

    note_recent_departure(short_addr);
    ESP_LOGI(kTag, "Leave candidate from %s short_addr=0x%04x", source_tag, (unsigned)short_addr);
    hal_zigbee_notify_device_left_with_identity(short_addr, ieee_addr);
}

static void notify_join_with_identity(
    uint16_t short_addr,
    const esp_zb_ieee_addr_t ieee_addr,
    const char* source_tag) {
    if (!is_valid_short_addr(short_addr)) {
        return;
    }

    if (!is_valid_ieee_addr(ieee_addr)) {
        notify_join_with_source(short_addr, NULL, source_tag);
        return;
    }

    known_device_identity_t known = {0};
    if (find_known_device_by_ieee(ieee_addr, &known) &&
        is_valid_short_addr(known.short_addr) &&
        known.short_addr != short_addr) {
        ESP_LOGW(
            kTag,
            "Device short_addr remap ieee=%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x old=0x%04x new=0x%04x",
            ieee_addr[0],
            ieee_addr[1],
            ieee_addr[2],
            ieee_addr[3],
            ieee_addr[4],
            ieee_addr[5],
            ieee_addr[6],
            ieee_addr[7],
            (unsigned)known.short_addr,
            (unsigned)short_addr);
        notify_left_with_source(known.short_addr, ieee_addr, "SHORT_ADDR_REMAP");
    }

    upsert_known_device_identity(ieee_addr, short_addr);
    notify_join_with_source(short_addr, ieee_addr, source_tag);
}

static void notify_left_with_identity(
    uint16_t short_addr,
    const esp_zb_ieee_addr_t ieee_addr,
    const char* source_tag) {
    if (!is_valid_short_addr(short_addr)) {
        return;
    }

    remove_known_device_identity(ieee_addr, short_addr);
    notify_left_with_source(short_addr, ieee_addr, source_tag);
}

static uint16_t resolve_short_from_ieee(esp_zb_ieee_addr_t ieee_addr) {
    return esp_zb_address_short_by_ieee(ieee_addr);
}

static void leave_request_result_cb(esp_zb_zdp_status_t zdo_status, void* user_ctx) {
    const uint32_t raw = (uint32_t)(uintptr_t)user_ctx;
    const uint16_t short_addr = (uint16_t)(raw & 0xFFFFU);
    if (zdo_status == ESP_ZB_ZDP_STATUS_SUCCESS) {
        note_recent_departure(short_addr);
    }
    ESP_LOGI(
        kTag,
        "Mgmt_Leave response short_addr=0x%04x zdo_status=0x%02x",
        (unsigned)short_addr,
        (unsigned)zdo_status);
}

static int register_gateway_endpoint_if_needed(void) {
    if (s_endpoint_registered) {
        return 0;
    }

    esp_zb_ep_list_t* ep_list = esp_zb_ep_list_create();
    if (ep_list == NULL) {
        ESP_LOGE(kTag, "esp_zb_ep_list_create failed");
        return -1;
    }

    esp_zb_cluster_list_t* cluster_list = esp_zb_zcl_cluster_list_create();
    if (cluster_list == NULL) {
        ESP_LOGE(kTag, "esp_zb_zcl_cluster_list_create failed");
        return -1;
    }

    esp_zb_endpoint_config_t endpoint_config = {
        .endpoint = kGatewayEndpoint,
        .app_profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .app_device_id = ESP_ZB_HA_REMOTE_CONTROL_DEVICE_ID,
    };

    esp_zb_attribute_list_t* basic_cluster = esp_zb_basic_cluster_create(NULL);
    if (basic_cluster == NULL) {
        ESP_LOGE(kTag, "esp_zb_basic_cluster_create failed");
        return -1;
    }
    if (esp_zb_cluster_list_add_basic_cluster(cluster_list, basic_cluster, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE) !=
        ESP_OK) {
        ESP_LOGE(kTag, "esp_zb_cluster_list_add_basic_cluster failed");
        return -1;
    }

    esp_zb_attribute_list_t* identify_cluster = esp_zb_identify_cluster_create(NULL);
    if (identify_cluster == NULL) {
        ESP_LOGE(kTag, "esp_zb_identify_cluster_create failed");
        return -1;
    }
    if (esp_zb_cluster_list_add_identify_cluster(
            cluster_list, identify_cluster, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE) != ESP_OK) {
        ESP_LOGE(kTag, "esp_zb_cluster_list_add_identify_cluster failed");
        return -1;
    }

    esp_zb_attribute_list_t* on_off_cluster = esp_zb_on_off_cluster_create(NULL);
    if (on_off_cluster == NULL) {
        ESP_LOGE(kTag, "esp_zb_on_off_cluster_create failed");
        return -1;
    }
    if (esp_zb_cluster_list_add_on_off_cluster(cluster_list, on_off_cluster, ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE) !=
        ESP_OK) {
        ESP_LOGE(kTag, "esp_zb_cluster_list_add_on_off_cluster failed");
        return -1;
    }

    // The stack drops reports and answers of clusters the endpoint does not have.
    if (esp_zb_cluster_list_add_basic_cluster(
            cluster_list, esp_zb_zcl_attr_list_create(ESP_ZB_ZCL_CLUSTER_ID_BASIC), ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE) !=
            ESP_OK ||
        esp_zb_cluster_list_add_power_config_cluster(
            cluster_list,
            esp_zb_zcl_attr_list_create(ESP_ZB_ZCL_CLUSTER_ID_POWER_CONFIG),
            ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE) != ESP_OK ||
        esp_zb_cluster_list_add_temperature_meas_cluster(
            cluster_list,
            esp_zb_zcl_attr_list_create(ESP_ZB_ZCL_CLUSTER_ID_TEMP_MEASUREMENT),
            ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE) != ESP_OK ||
        esp_zb_cluster_list_add_occupancy_sensing_cluster(
            cluster_list,
            esp_zb_zcl_attr_list_create(ESP_ZB_ZCL_CLUSTER_ID_OCCUPANCY_SENSING),
            ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE) != ESP_OK) {
        ESP_LOGE(kTag, "Adding the client clusters failed");
        return -1;
    }

    if (esp_zb_ep_list_add_gateway_ep(ep_list, cluster_list, endpoint_config) != ESP_OK) {
        ESP_LOGE(kTag, "esp_zb_ep_list_add_gateway_ep failed");
        return -1;
    }

    if (esp_zb_device_register(ep_list) != ESP_OK) {
        ESP_LOGE(kTag, "esp_zb_device_register failed");
        return -1;
    }

    s_endpoint_registered = true;
    ESP_LOGI(kTag, "Gateway endpoint registered: ep=%u", (unsigned)kGatewayEndpoint);
    return 0;
}

static int start_zigbee_stack_if_needed(void);

static void zigbee_stack_task(void* arg) {
    (void)arg;
    ESP_LOGI(kTag, "Zigbee stack task started");

    if (start_zigbee_stack_if_needed() != 0) {
        ESP_LOGE(kTag, "Zigbee stack init/start failed in task");
        s_stack_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    esp_zb_stack_main_loop();
    ESP_LOGW(kTag, "Zigbee stack task exited unexpectedly");
    s_stack_started = false;
    s_stack_task_handle = NULL;
    vTaskDelete(NULL);
}
#endif
hal_zigbee_status_t __attribute__((weak))
hal_zigbee_stack_send_on_off(uint32_t correlation_id, uint16_t short_addr, bool on) {
    (void)correlation_id;
    (void)short_addr;
    (void)on;
    ESP_LOGE(kTag, "Real Zigbee target adapter is not linked (hal_zigbee_stack_send_on_off)");
    return HAL_ZIGBEE_STATUS_ERR;
}

hal_zigbee_status_t __attribute__((weak)) hal_zigbee_stack_open_network(uint16_t duration_seconds) {
    (void)duration_seconds;
    ESP_LOGE(kTag, "Real Zigbee target adapter is not linked (hal_zigbee_stack_open_network)");
    return HAL_ZIGBEE_STATUS_ERR;
}

hal_zigbee_status_t __attribute__((weak)) hal_zigbee_stack_close_network(void) {
    ESP_LOGE(kTag, "Real Zigbee target adapter is not linked (hal_zigbee_stack_close_network)");
    return HAL_ZIGBEE_STATUS_ERR;
}

bool __attribute__((weak)) hal_zigbee_stack_adapter_linked(void) {
    return false;
}

#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
static int start_zigbee_stack_if_needed(void) {
    if (s_stack_started) {
        return 0;
    }

    esp_zb_platform_config_t platform_cfg = {
        .radio_config =
            {
                .radio_mode = ZB_RADIO_MODE_NATIVE,
            },
        .host_config =
            {
                .host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE,
            },
    };

    const esp_err_t platform_err = esp_zb_platform_config(&platform_cfg);
    if (platform_err != ESP_OK) {
        ESP_LOGE(kTag, "esp_zb_platform_config failed: %s", esp_err_to_name(platform_err));
        return -1;
    }

    esp_zb_cfg_t zb_cfg = {
        .esp_zb_role = ESP_ZB_DEVICE_TYPE_COORDINATOR,
        .install_code_policy = false,
        .nwk_cfg = {
            .zczr_cfg = {
                .max_children = s_max_children,
            },
        },
    };

    esp_zb_init(&zb_cfg);

    const esp_err_t channel_err = esp_zb_set_primary_network_channel_set(s_primary_channel_mask);
    if (channel_err != ESP_OK) {
        ESP_LOGW(kTag, "Failed to set primary channel mask: %s", esp_err_to_name(channel_err));
    } else {
        ESP_LOGI(kTag, "Primary Zigbee channel mask set to 0x%08lx", (unsigned long)s_primary_channel_mask);
    }

    if (register_gateway_endpoint_if_needed() != 0) {
        return -1;
    }

    clear_command_bridge();
    clear_known_device_identities();
    esp_zb_core_action_handler_register(zigbee_core_action_handler);
    esp_zb_zcl_command_send_status_handler_register(zigbee_command_send_status_handler);

    const esp_err_t start_err = esp_zb_start(false);
    if (start_err != ESP_OK) {
        ESP_LOGE(kTag, "esp_zb_start(false) failed: %s", esp_err_to_name(start_err));
        return -1;
    }

    s_stack_started = true;
    ESP_LOGI(kTag, "Zigbee stack started in no-autostart mode");
    return 0;
}

#endif
#endif

hal_zigbee_status_t hal_zigbee_init(void) {
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (s_stack_task_handle == NULL) {
        s_network_formed = false;
        s_coex_enabled = false;
        set_join_window_state(false, 0U);

        // xTaskCreateStatic() + hal_alloc_internal_sram(), not plain
        // xTaskCreate(): real HIL testing found this task's stack landing
        // in LP-RAM (a ~15KB region shared with whatever else the Zigbee
        // stack itself pulls from that same capability-matched pool),
        // which then starved the stack's own "I/O buffer" allocation and
        // hit a hard `abort()` in zb_memconfig.c. Same fix, same
        // precedent as service_runtime.cpp's own real-hardware finding --
        // see hal_memory.h's header comment. `static`: the buffer/TCB
        // must outlive the task, and this is the one real call site.
        static StaticTask_t s_stack_task_tcb;
        static StackType_t* s_stack_task_stack = NULL;
        if (s_stack_task_stack == NULL) {
            s_stack_task_stack = (StackType_t*)hal_alloc_internal_sram(8192);
            if (s_stack_task_stack == NULL) {
                ESP_LOGE(kTag, "Failed to allocate Zigbee stack task stack (internal SRAM)");
                return HAL_ZIGBEE_STATUS_ERR;
            }
        }

        s_stack_task_handle = xTaskCreateStatic(
            zigbee_stack_task,
            "zigbee_main",
            8192 / sizeof(StackType_t),
            NULL,
            5,
            s_stack_task_stack,
            &s_stack_task_tcb);
        if (s_stack_task_handle == NULL) {
            ESP_LOGE(kTag, "Failed to create Zigbee stack task");
            return HAL_ZIGBEE_STATUS_ERR;
        }
    }
#else
    ESP_LOGE(kTag, "Real Zigbee target adapter is not linked (hal_zigbee_init)");
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    if (s_mock_init_failures > 0U) {
        --s_mock_init_failures;
        return HAL_ZIGBEE_STATUS_ERR;
    }
#endif
    return HAL_ZIGBEE_STATUS_OK;
}

hal_zigbee_status_t hal_zigbee_set_primary_channel_mask(uint32_t channel_mask) {
    if (channel_mask == 0U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (s_stack_started || s_stack_task_handle != NULL) {
        // Idempotent behavior: allow repeated policy apply with the same value
        // after stack/task start sequence has already been initiated.
        if (s_primary_channel_mask == channel_mask) {
            return HAL_ZIGBEE_STATUS_OK;
        }
        return HAL_ZIGBEE_STATUS_ERR;
    }
    s_primary_channel_mask = channel_mask;
    return HAL_ZIGBEE_STATUS_OK;
#else
    (void)channel_mask;
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    s_mock_primary_channel_mask = channel_mask;
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

hal_zigbee_status_t hal_zigbee_set_max_children(uint8_t max_children) {
    if (max_children == 0U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (s_stack_started || s_stack_task_handle != NULL) {
        // Idempotent behavior: allow repeated policy apply with the same value
        // after stack/task start sequence has already been initiated.
        if (s_max_children == max_children) {
            return HAL_ZIGBEE_STATUS_OK;
        }
        return HAL_ZIGBEE_STATUS_ERR;
    }
    s_max_children = max_children;
    return HAL_ZIGBEE_STATUS_OK;
#else
    (void)max_children;
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    (void)max_children;
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

hal_zigbee_status_t hal_zigbee_register_callbacks(const hal_zigbee_callbacks_t* callbacks, void* context) {
    if (callbacks == 0) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

    s_callbacks = *callbacks;
    s_context = context;
    return HAL_ZIGBEE_STATUS_OK;
}

#ifndef ESP_PLATFORM
static hal_zigbee_test_request_t s_mock_request;
static unsigned s_mock_request_count = 0U;
static bool s_mock_tuya_dp_fails = false;

void hal_zigbee_simulate_tuya_dp_failure(bool fail) {
    s_mock_tuya_dp_fails = fail;
}

static hal_zigbee_status_t record_mock_request(hal_zigbee_test_request_t request) {
    s_mock_request = request;
    ++s_mock_request_count;
    return HAL_ZIGBEE_STATUS_OK;
}

unsigned hal_zigbee_test_last_request(hal_zigbee_test_request_t* request_out) {
    if (request_out != NULL) {
        *request_out = s_mock_request;
    }
    return s_mock_request_count;
}
#endif

hal_zigbee_status_t hal_zigbee_send_on_off(uint32_t correlation_id, uint16_t short_addr, bool on) {
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!is_valid_short_addr(short_addr)) {
        ESP_LOGE(kTag, "Reject on/off command for invalid short_addr=0x%04x", (unsigned)short_addr);
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

    if (!s_stack_started || !esp_zb_is_started()) {
        ESP_LOGE(kTag, "Cannot send on/off to 0x%04x: Zigbee stack not started", (unsigned)short_addr);
        return HAL_ZIGBEE_STATUS_NOT_STARTED;
    }

    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(2000))) {
        ESP_LOGE(kTag, "Failed to acquire Zigbee lock for on/off short_addr=0x%04x", (unsigned)short_addr);
        return HAL_ZIGBEE_STATUS_ERR;
    }

    esp_zb_zcl_on_off_cmd_t cmd_req = {
        .zcl_basic_cmd = {
            .dst_addr_u.addr_short = short_addr,
            .dst_endpoint = kDefaultOnOffEndpoint,
            .src_endpoint = kGatewayEndpoint,
        },
        .address_mode = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT,
        .on_off_cmd_id = on ? ESP_ZB_ZCL_CMD_ON_OFF_ON_ID : ESP_ZB_ZCL_CMD_ON_OFF_OFF_ID,
    };
    const uint8_t tsn = esp_zb_zcl_on_off_cmd_req(&cmd_req);
    const bool tracked = track_command_bridge_entry(tsn, cmd_req.on_off_cmd_id, short_addr, correlation_id);
    esp_zb_lock_release();

    ESP_LOGI(
        kTag,
        "On/Off command sent short_addr=0x%04x dst_ep=%u cmd=%s tsn=%u correlation_id=%lu",
        (unsigned)short_addr,
        (unsigned)kDefaultOnOffEndpoint,
        on ? "ON" : "OFF",
        (unsigned)tsn,
        (unsigned long)correlation_id);

    if (!tracked) {
        ESP_LOGE(
            kTag,
            "Failed to track command result bridge short_addr=0x%04x tsn=%u correlation_id=%lu",
            (unsigned)short_addr,
            (unsigned)tsn,
            (unsigned long)correlation_id);
        hal_zigbee_notify_command_result(correlation_id, HAL_ZIGBEE_RESULT_FAILED);
        return HAL_ZIGBEE_STATUS_ERR;
    }

    // Command completion is reported asynchronously via on_command_result callback.
    // Do not emit synthetic SUCCESS on enqueue.
    return HAL_ZIGBEE_STATUS_OK;
#else
    return hal_zigbee_stack_send_on_off(correlation_id, short_addr, on);
#endif
#else
    // TEMP MOCK PATH (!ESP_PLATFORM):
    // Host-only behavior for tests; enqueue succeeds, completion is still async.
    (void)correlation_id;
    (void)short_addr;
    (void)on;
    return record_mock_request((hal_zigbee_test_request_t){
        .kind = HAL_ZIGBEE_TEST_REQUEST_ON_OFF, .correlation_id = correlation_id, .short_addr = short_addr});
#endif
}

hal_zigbee_status_t hal_zigbee_send_tuya_dp(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    uint8_t dp_id,
    uint8_t dp_type,
    const uint8_t* dp_value,
    uint8_t dp_value_len) {
    if (correlation_id == 0U || short_addr == 0xFFFFU || short_addr == 0x0000U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }
    if (dp_value == NULL || dp_value_len == 0U || dp_value_len > 32U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    /* TODO: implement Tuya 0xEF00 cluster command send via ESP Zigbee SDK.
     * Frame: seq(2) + dp_id(1) + dp_type(1) + dp_len(2 BE) + dp_value(dp_len)
     * Command: cluster 0xEF00, command_id 0x00 (set DP), client-to-server */
    ESP_LOGW(kTag, "hal_zigbee_send_tuya_dp not yet implemented for ESP target");
    (void)endpoint;
    (void)dp_id;
    (void)dp_type;
    (void)dp_value;
    (void)dp_value_len;
    (void)correlation_id;
    (void)short_addr;
    return HAL_ZIGBEE_STATUS_ERR;
#else
    (void)correlation_id;
    (void)short_addr;
    (void)endpoint;
    (void)dp_id;
    (void)dp_type;
    (void)dp_value;
    (void)dp_value_len;
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    // TEMP MOCK PATH (!ESP_PLATFORM):
    // Host-only behavior for tests; enqueue succeeds, completion is still async.
    (void)endpoint;
    (void)dp_id;
    (void)dp_type;
    (void)dp_value;
    (void)dp_value_len;
    if (s_mock_tuya_dp_fails) {
        return HAL_ZIGBEE_STATUS_ERR;
    }
    return record_mock_request((hal_zigbee_test_request_t){
        .kind = HAL_ZIGBEE_TEST_REQUEST_TUYA_DP, .correlation_id = correlation_id, .short_addr = short_addr});
#endif
}

#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
// One interview and one bind at a time; an answer to an older request does not
// carry the current correlation id and is ignored. Zigbee lock or task only.
enum { kInterviewMaxEndpoints = 8 };
static struct {
    uint32_t correlation_id;  // 0: none
    uint16_t short_addr;
    uint8_t endpoints[kInterviewMaxEndpoints];
    uint8_t count;
    uint8_t index;
    uint8_t described;
    bool timed_out;
} s_interview;
static struct {
    uint32_t correlation_id;
    uint16_t short_addr;
} s_bind;

static void* correlation_to_ctx(uint32_t correlation_id) {
    return (void*)(uintptr_t)correlation_id;
}

static bool is_current(uint32_t correlation_id, uintptr_t user_ctx) {
    return correlation_id != 0U && correlation_id == (uint32_t)user_ctx;
}

static hal_zigbee_result_t map_zdp_status(esp_zb_zdp_status_t status) {
    if (status == ESP_ZB_ZDP_STATUS_SUCCESS) {
        return HAL_ZIGBEE_RESULT_SUCCESS;
    }
    return status == ESP_ZB_ZDP_STATUS_TIMEOUT ? HAL_ZIGBEE_RESULT_TIMEOUT : HAL_ZIGBEE_RESULT_FAILED;
}

static void finish_interview(hal_zigbee_result_t result) {
    const uint32_t correlation_id = s_interview.correlation_id;
    s_interview.correlation_id = 0U;
    hal_zigbee_notify_interview_result(correlation_id, s_interview.short_addr, result);
}

static void interview_next_endpoint(void);

static void interview_simple_desc_cb(
    // The library sets the parameter types.
    // cppcheck-suppress constParameterCallback
    esp_zb_zdp_status_t zdo_status, esp_zb_af_simple_desc_1_1_t* descriptor, void* user_ctx) {
    if (!is_current(s_interview.correlation_id, (uintptr_t)user_ctx)) {
        return;
    }
    if (zdo_status != ESP_ZB_ZDP_STATUS_SUCCESS || descriptor == NULL) {
        ESP_LOGW(kTag, "Simple descriptor failed short_addr=0x%04x status=0x%02x",
                 (unsigned)s_interview.short_addr, (unsigned)zdo_status);
        // The other endpoints are still of use.
        s_interview.timed_out = s_interview.timed_out || zdo_status == ESP_ZB_ZDP_STATUS_TIMEOUT;
        hal_zigbee_notify_device_endpoint(
            s_interview.correlation_id, s_interview.short_addr, s_interview.endpoints[s_interview.index], NULL, 0U);
    } else {
        ++s_interview.described;
        hal_zigbee_notify_device_endpoint(
            s_interview.correlation_id,
            s_interview.short_addr,
            descriptor->endpoint,
            descriptor->app_cluster_list,
            descriptor->app_input_cluster_count);
    }
    ++s_interview.index;
    interview_next_endpoint();
}

static void interview_next_endpoint(void) {
    if (s_interview.index >= s_interview.count) {
        finish_interview(
            s_interview.timed_out        ? HAL_ZIGBEE_RESULT_TIMEOUT
            : s_interview.described > 0U ? HAL_ZIGBEE_RESULT_SUCCESS
                                         : HAL_ZIGBEE_RESULT_FAILED);
        return;
    }
    esp_zb_zdo_simple_desc_req_param_t request = {
        .addr_of_interest = s_interview.short_addr,
        .endpoint = s_interview.endpoints[s_interview.index],
    };
    esp_zb_zdo_simple_desc_req(&request, interview_simple_desc_cb, correlation_to_ctx(s_interview.correlation_id));
}

static void interview_active_ep_cb(
    // The library sets the parameter types.
    // cppcheck-suppress constParameterCallback
    esp_zb_zdp_status_t zdo_status, uint8_t ep_count, uint8_t* ep_id_list, void* user_ctx) {
    if (!is_current(s_interview.correlation_id, (uintptr_t)user_ctx)) {
        return;
    }
    if (zdo_status != ESP_ZB_ZDP_STATUS_SUCCESS || ep_id_list == NULL) {
        ESP_LOGW(kTag, "Endpoint list failed short_addr=0x%04x status=0x%02x",
                 (unsigned)s_interview.short_addr, (unsigned)zdo_status);
        finish_interview(
            zdo_status == ESP_ZB_ZDP_STATUS_SUCCESS ? HAL_ZIGBEE_RESULT_FAILED : map_zdp_status(zdo_status));
        return;
    }
    s_interview.count = 0U;
    s_interview.index = 0U;
    s_interview.described = 0U;
    s_interview.timed_out = false;
    for (uint8_t i = 0; i < ep_count; ++i) {
        if (ep_id_list[i] < 1U || ep_id_list[i] > 240U) {  // 242 is Green Power
            continue;
        }
        if (s_interview.count == kInterviewMaxEndpoints) {
            hal_zigbee_notify_device_endpoint(
                s_interview.correlation_id, s_interview.short_addr, ep_id_list[i], NULL, 0U);
            break;
        }
        s_interview.endpoints[s_interview.count++] = ep_id_list[i];
    }
    interview_next_endpoint();
}

static void bind_result_cb(esp_zb_zdp_status_t zdo_status, void* user_ctx) {
    if (!is_current(s_bind.correlation_id, (uintptr_t)user_ctx)) {
        return;
    }
    const uint32_t correlation_id = s_bind.correlation_id;
    s_bind.correlation_id = 0U;
    ESP_LOGI(kTag, "Bind answer short_addr=0x%04x status=0x%02x", (unsigned)s_bind.short_addr, (unsigned)zdo_status);
    hal_zigbee_notify_bind_result(
        correlation_id, s_bind.short_addr, map_zdp_status(zdo_status));
}

// The attributes the gateway asks reports for.
static bool reported_attribute_type(uint16_t cluster_id, uint16_t attribute_id, esp_zb_zcl_attr_type_t* type) {
    if (cluster_id == ESP_ZB_ZCL_CLUSTER_ID_ON_OFF && attribute_id == 0x0000U) {
        *type = ESP_ZB_ZCL_ATTR_TYPE_BOOL;
    } else if (cluster_id == ESP_ZB_ZCL_CLUSTER_ID_TEMP_MEASUREMENT && attribute_id == 0x0000U) {
        *type = ESP_ZB_ZCL_ATTR_TYPE_S16;
    } else if (cluster_id == ESP_ZB_ZCL_CLUSTER_ID_OCCUPANCY_SENSING && attribute_id == 0x0000U) {
        *type = ESP_ZB_ZCL_ATTR_TYPE_8BITMAP;
    } else if (cluster_id == ESP_ZB_ZCL_CLUSTER_ID_POWER_CONFIG && (attribute_id == 0x0020U || attribute_id == 0x0021U)) {
        *type = ESP_ZB_ZCL_ATTR_TYPE_U8;
    } else {
        return false;
    }
    return true;
}

static hal_zigbee_status_t lock_started_stack(void) {
    if (!s_stack_started || !esp_zb_is_started()) {
        return HAL_ZIGBEE_STATUS_NOT_STARTED;
    }
    return esp_zb_lock_acquire(pdMS_TO_TICKS(200)) ? HAL_ZIGBEE_STATUS_OK : HAL_ZIGBEE_STATUS_ERR;
}
#endif

hal_zigbee_status_t hal_zigbee_request_interview(uint32_t correlation_id, uint16_t short_addr) {
    if (correlation_id == 0U || short_addr == 0xFFFFU || short_addr == 0x0000U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    const hal_zigbee_status_t ready = lock_started_stack();
    if (ready != HAL_ZIGBEE_STATUS_OK) {
        return ready;
    }
    s_interview.correlation_id = correlation_id;
    s_interview.short_addr = short_addr;
    esp_zb_zdo_active_ep_req_param_t request = {.addr_of_interest = short_addr};
    esp_zb_zdo_active_ep_req(&request, interview_active_ep_cb, correlation_to_ctx(correlation_id));
    esp_zb_lock_release();
    ESP_LOGI(kTag, "Interview requested short_addr=0x%04x", (unsigned)short_addr);
    return HAL_ZIGBEE_STATUS_OK;
#else
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    return record_mock_request((hal_zigbee_test_request_t){
        .kind = HAL_ZIGBEE_TEST_REQUEST_INTERVIEW, .correlation_id = correlation_id, .short_addr = short_addr});
#endif
}

hal_zigbee_status_t hal_zigbee_request_bind(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t src_endpoint,
    uint16_t cluster_id,
    uint8_t dst_endpoint) {
    if (correlation_id == 0U || short_addr == 0xFFFFU || short_addr == 0x0000U || src_endpoint == 0U ||
        dst_endpoint == 0U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    const hal_zigbee_status_t ready = lock_started_stack();
    if (ready != HAL_ZIGBEE_STATUS_OK) {
        return ready;
    }
    esp_zb_zdo_bind_req_param_t request = {
        .src_endp = src_endpoint,
        .cluster_id = cluster_id,
        .dst_addr_mode = ESP_ZB_ZDO_BIND_DST_ADDR_MODE_64_BIT_EXTENDED,
        .dst_endp = dst_endpoint,
        .req_dst_addr = short_addr,
    };
    esp_zb_get_long_address(request.dst_address_u.addr_long);
    const bool resolved = esp_zb_ieee_address_by_short(short_addr, request.src_address) == ESP_OK &&
                          is_valid_ieee_addr(request.src_address);
    if (resolved) {
        s_bind.correlation_id = correlation_id;
        s_bind.short_addr = short_addr;
        esp_zb_zdo_device_bind_req(&request, bind_result_cb, correlation_to_ctx(correlation_id));
    }
    esp_zb_lock_release();
    ESP_LOGI(
        kTag,
        "Bind requested short_addr=0x%04x ep=%u cluster=0x%04x resolved=%d",
        (unsigned)short_addr,
        (unsigned)src_endpoint,
        (unsigned)cluster_id,
        resolved ? 1 : 0);
    return resolved ? HAL_ZIGBEE_STATUS_OK : HAL_ZIGBEE_STATUS_ERR;
#else
    (void)cluster_id;
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    return record_mock_request((hal_zigbee_test_request_t){
        .kind = HAL_ZIGBEE_TEST_REQUEST_BIND,
        .correlation_id = correlation_id,
        .short_addr = short_addr,
        .endpoint = src_endpoint,
        .cluster_id = cluster_id});
#endif
}

hal_zigbee_status_t hal_zigbee_request_configure_reporting(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    uint16_t cluster_id,
    uint16_t attribute_id,
    uint16_t min_interval_seconds,
    uint16_t max_interval_seconds,
    uint32_t reportable_change) {
    if (correlation_id == 0U || short_addr == 0xFFFFU || short_addr == 0x0000U || endpoint == 0U ||
        min_interval_seconds > max_interval_seconds) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    esp_zb_zcl_attr_type_t type = ESP_ZB_ZCL_ATTR_TYPE_NULL;
    if (!reported_attribute_type(cluster_id, attribute_id, &type)) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }
    const hal_zigbee_status_t ready = lock_started_stack();
    if (ready != HAL_ZIGBEE_STATUS_OK) {
        return ready;
    }
    uint32_t change = reportable_change;  // little endian: also right for 1 and 2 bytes
    esp_zb_zcl_config_report_record_t record = {
        .direction = ESP_ZB_ZCL_REPORT_DIRECTION_SEND,
        .attributeID = attribute_id,
        .attrType = (uint8_t)type,
        .min_interval = min_interval_seconds,
        .max_interval = max_interval_seconds,
        .reportable_change = &change,
    };
    esp_zb_zcl_config_report_cmd_t request = {
        .zcl_basic_cmd =
            {
                .dst_addr_u.addr_short = short_addr,
                .dst_endpoint = endpoint,
                .src_endpoint = kGatewayEndpoint,
            },
        .address_mode = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT,
        .clusterID = cluster_id,
        .direction = ESP_ZB_ZCL_CMD_DIRECTION_TO_SRV,
        .record_number = 1U,
        .record_field = &record,
    };
    const uint8_t tsn = esp_zb_zcl_config_report_cmd_req(&request);
    const bool tracked = track_request(
        COMMAND_KIND_CONFIGURE_REPORTING, tsn, 0U, short_addr, endpoint, cluster_id, attribute_id, correlation_id);
    esp_zb_lock_release();
    ESP_LOGI(
        kTag,
        "Configure reporting requested short_addr=0x%04x ep=%u cluster=0x%04x attr=0x%04x min=%u max=%u",
        (unsigned)short_addr,
        (unsigned)endpoint,
        (unsigned)cluster_id,
        (unsigned)attribute_id,
        (unsigned)min_interval_seconds,
        (unsigned)max_interval_seconds);
    return tracked ? HAL_ZIGBEE_STATUS_OK : HAL_ZIGBEE_STATUS_ERR;
#else
    (void)cluster_id;
    (void)attribute_id;
    (void)reportable_change;
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    return record_mock_request((hal_zigbee_test_request_t){
        .kind = HAL_ZIGBEE_TEST_REQUEST_CONFIGURE_REPORTING,
        .correlation_id = correlation_id,
        .short_addr = short_addr,
        .endpoint = endpoint,
        .cluster_id = cluster_id,
        .attribute_id = attribute_id,
        .min_interval_seconds = min_interval_seconds,
        .max_interval_seconds = max_interval_seconds,
        .reportable_change = reportable_change});
#endif
}

hal_zigbee_status_t hal_zigbee_request_read_attribute(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    uint16_t cluster_id,
    uint16_t attribute_id) {
    if (correlation_id == 0U || short_addr == 0xFFFFU || short_addr == 0x0000U || endpoint == 0U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    const hal_zigbee_status_t ready = lock_started_stack();
    if (ready != HAL_ZIGBEE_STATUS_OK) {
        return ready;
    }
    uint16_t attributes[] = {attribute_id};
    esp_zb_zcl_read_attr_cmd_t request = {
        .zcl_basic_cmd =
            {
                .dst_addr_u.addr_short = short_addr,
                .dst_endpoint = endpoint,
                .src_endpoint = kGatewayEndpoint,
            },
        .address_mode = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT,
        .clusterID = cluster_id,
        .direction = ESP_ZB_ZCL_CMD_DIRECTION_TO_SRV,
        .attr_number = 1U,
        .attr_field = attributes,
    };
    const uint8_t tsn = esp_zb_zcl_read_attr_cmd_req(&request);
    const bool tracked = track_request(
        COMMAND_KIND_READ_ATTRIBUTE, tsn, 0U, short_addr, endpoint, cluster_id, attribute_id, correlation_id);
    esp_zb_lock_release();
    ESP_LOGI(
        kTag,
        "Read attribute requested short_addr=0x%04x ep=%u cluster=0x%04x attr=0x%04x",
        (unsigned)short_addr,
        (unsigned)endpoint,
        (unsigned)cluster_id,
        (unsigned)attribute_id);
    return tracked ? HAL_ZIGBEE_STATUS_OK : HAL_ZIGBEE_STATUS_ERR;
#else
    (void)cluster_id;
    (void)attribute_id;
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    return record_mock_request((hal_zigbee_test_request_t){
        .kind = HAL_ZIGBEE_TEST_REQUEST_READ_ATTRIBUTE,
        .correlation_id = correlation_id,
        .short_addr = short_addr,
        .endpoint = endpoint,
        .cluster_id = cluster_id,
        .attribute_id = attribute_id});
#endif
}

hal_zigbee_status_t hal_zigbee_start_network_formation(void) {
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!s_stack_started || !esp_zb_is_started()) {
        ESP_LOGI(kTag, "Cannot start network formation yet: Zigbee stack not started");
        return HAL_ZIGBEE_STATUS_NOT_STARTED;
    }

    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(2000))) {
        ESP_LOGE(kTag, "Failed to acquire Zigbee lock for network formation");
        return HAL_ZIGBEE_STATUS_ERR;
    }

    const esp_err_t err = esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_FORMATION);
    esp_zb_lock_release();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to start network formation: %s", esp_err_to_name(err));
        return HAL_ZIGBEE_STATUS_ERR;
    }

    s_network_formed = false;
    ESP_LOGI(kTag, "Network formation requested");
    return HAL_ZIGBEE_STATUS_OK;
#else
    ESP_LOGE(
        kTag,
        "Zigbee disabled in Kconfig (CONFIG_ZB_ENABLED=n), cannot start network formation");
    return HAL_ZIGBEE_STATUS_ERR;
#endif
#else
    hal_zigbee_status_t status = HAL_ZIGBEE_STATUS_OK;
    if (s_mock_next_formation_status_once_armed) {
        status = s_mock_next_formation_status_once;
        s_mock_next_formation_status_once_armed = false;
    }
    if (status == HAL_ZIGBEE_STATUS_OK) {
        s_mock_network_formed = true;
    }
    return status;
#endif
}

hal_zigbee_status_t hal_zigbee_open_network(uint16_t duration_seconds) {
    if (duration_seconds == 0U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!s_stack_started || !esp_zb_is_started()) {
        ESP_LOGE(kTag, "Cannot open network: Zigbee stack not started");
        return HAL_ZIGBEE_STATUS_NOT_STARTED;
    }

    if (!s_network_formed) {
        ESP_LOGW(kTag, "Cannot open network: Zigbee network is not formed yet");
        return HAL_ZIGBEE_STATUS_NETWORK_NOT_FORMED;
    }

    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(2000))) {
        ESP_LOGE(kTag, "Failed to acquire Zigbee lock for open network");
        return HAL_ZIGBEE_STATUS_ERR;
    }

    const esp_err_t err = esp_zb_bdb_open_network((uint8_t)duration_seconds);
    esp_zb_lock_release();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to open Zigbee network: %s", esp_err_to_name(err));
        return HAL_ZIGBEE_STATUS_ERR;
    }
    set_join_window_state(true, (uint8_t)duration_seconds);
    set_explicit_join_window_expectation(true, (uint8_t)duration_seconds);
    ESP_LOGI(kTag, "Zigbee join window opened for %u seconds", (unsigned)duration_seconds);
    return HAL_ZIGBEE_STATUS_OK;
#else
    ESP_LOGE(
        kTag,
        "Zigbee disabled in Kconfig (CONFIG_ZB_ENABLED=n), fallback adapter path");
    return hal_zigbee_stack_open_network(duration_seconds);
#endif
#else
    // TEMP MOCK PATH (!ESP_PLATFORM):
    // Host-only behavior for tests; emulate success for join-window request.
    (void)duration_seconds;
    ++s_mock_open_requests;
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

hal_zigbee_status_t hal_zigbee_close_network(void) {
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!s_stack_started || !esp_zb_is_started()) {
        set_join_window_state(false, 0U);
        ESP_LOGW(kTag, "Zigbee stack not started yet, close-network treated as no-op");
        return HAL_ZIGBEE_STATUS_OK;
    }

    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(2000))) {
        ESP_LOGE(kTag, "Failed to acquire Zigbee lock for close network");
        return HAL_ZIGBEE_STATUS_ERR;
    }

    const esp_err_t err = esp_zb_bdb_close_network();
    esp_zb_lock_release();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to close Zigbee join window: %s", esp_err_to_name(err));
        return HAL_ZIGBEE_STATUS_ERR;
    }

    set_join_window_state(false, 0U);
    set_explicit_join_window_expectation(false, 0U);
    ESP_LOGI(kTag, "Zigbee join window closed by request");
    return HAL_ZIGBEE_STATUS_OK;
#else
    return hal_zigbee_stack_close_network();
#endif
#else
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

hal_zigbee_status_t hal_zigbee_remove_device(uint16_t short_addr) {
    if (short_addr == 0xFFFFU || short_addr == 0x0000U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!s_stack_started || !esp_zb_is_started()) {
        ESP_LOGE(kTag, "Cannot remove device 0x%04x: Zigbee stack not started", (unsigned)short_addr);
        return HAL_ZIGBEE_STATUS_NOT_STARTED;
    }

    if (!esp_zb_lock_acquire(kDeviceRemoveLockTimeout)) {
        ESP_LOGE(kTag, "Failed to acquire Zigbee lock for remove device 0x%04x", (unsigned)short_addr);
        return HAL_ZIGBEE_STATUS_ERR;
    }

    esp_zb_ieee_addr_t ieee_addr = {0};
    const esp_err_t ieee_err = esp_zb_ieee_address_by_short(short_addr, ieee_addr);
    if (ieee_err != ESP_OK) {
        esp_zb_lock_release();
        ESP_LOGE(
            kTag,
            "Failed to resolve IEEE for short_addr=0x%04x: %s",
            (unsigned)short_addr,
            esp_err_to_name(ieee_err));
        return HAL_ZIGBEE_STATUS_ERR;
    }

    esp_zb_zdo_mgmt_leave_req_param_t leave_req = {
        .device_address = {0},
        .dst_nwk_addr = short_addr,
        .reserved = 0U,
        .remove_children = 0U,
        .rejoin = 0U,
    };
    memcpy(leave_req.device_address, ieee_addr, sizeof(leave_req.device_address));

    esp_zb_zdo_device_leave_req(
        &leave_req,
        leave_request_result_cb,
        (void*)(uintptr_t)short_addr);
    esp_zb_lock_release();

    ESP_LOGI(kTag, "Mgmt_Leave sent short_addr=0x%04x", (unsigned)short_addr);
    return HAL_ZIGBEE_STATUS_OK;
#else
    ESP_LOGE(
        kTag,
        "Zigbee disabled in Kconfig (CONFIG_ZB_ENABLED=n), cannot remove device");
    return HAL_ZIGBEE_STATUS_ERR;
#endif
#else
    (void)short_addr;
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

hal_zigbee_status_t hal_zigbee_get_join_window_status(bool* open, uint16_t* seconds_left) {
    if (open == NULL || seconds_left == NULL) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    bool open_local = false;
    int64_t deadline_us = 0;
    const int64_t now_us = esp_timer_get_time();

    portENTER_CRITICAL(&s_join_state_lock);
    open_local = s_permit_join_open;
    deadline_us = s_permit_join_deadline_us;
    portEXIT_CRITICAL(&s_join_state_lock);

    if (open_local && deadline_us > 0 && now_us >= deadline_us) {
        set_join_window_state(false, 0U);
        open_local = false;
        deadline_us = 0;
    }

    uint16_t remaining_seconds = 0;
    if (open_local && deadline_us > now_us) {
        const int64_t remaining_us = deadline_us - now_us;
        remaining_seconds = (uint16_t)((remaining_us + 999999LL) / 1000000LL);
        if (remaining_seconds == 0U) {
            remaining_seconds = 1U;
        }
    }

    *open = open_local;
    *seconds_left = remaining_seconds;
    return HAL_ZIGBEE_STATUS_OK;
#else
    *open = false;
    *seconds_left = 0U;
    return HAL_ZIGBEE_STATUS_ERR;
#endif
#else
    *open = s_mock_join_window_seconds > 0U;
    *seconds_left = s_mock_join_window_seconds;
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

void hal_zigbee_notify_device_found(uint16_t short_addr, const uint8_t* ieee_addr) {
    if (s_callbacks.on_device_found != 0) {
        s_callbacks.on_device_found(s_context, short_addr, ieee_addr);
    }
}

#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
static void find_device_response_cb(
    esp_zb_zdp_status_t zdo_status, esp_zb_zdo_ieee_addr_rsp_t* resp, void* user_ctx) {
    (void)user_ctx;
    if (zdo_status != ESP_ZB_ZDP_STATUS_SUCCESS || resp == NULL || !is_valid_short_addr(resp->nwk_addr) ||
        !is_valid_ieee_addr(resp->ieee_addr)) {
        ESP_LOGI(kTag, "A saved device did not answer, status=0x%02x", (unsigned)zdo_status);
        return;
    }
    ESP_LOGI(kTag, "A saved device answered, short_addr=0x%04x", (unsigned)resp->nwk_addr);
    upsert_known_device_identity(resp->ieee_addr, resp->nwk_addr);
    hal_zigbee_notify_device_found(resp->nwk_addr, resp->ieee_addr);
}
#endif

#ifndef ESP_PLATFORM
static unsigned s_mock_find_requests = 0U;
static uint16_t s_mock_find_short_addr = 0U;
static uint8_t s_mock_find_ieee_addr[HAL_ZIGBEE_IEEE_ADDR_LEN];

unsigned hal_zigbee_test_find_requests(uint16_t* last_short_addr_out, uint8_t* ieee_addr_out) {
    if (last_short_addr_out != NULL) {
        *last_short_addr_out = s_mock_find_short_addr;
    }
    if (ieee_addr_out != NULL) {
        memcpy(ieee_addr_out, s_mock_find_ieee_addr, sizeof(s_mock_find_ieee_addr));
    }
    return s_mock_find_requests;
}

void hal_zigbee_simulate_device_found(uint16_t short_addr, const uint8_t* ieee_addr) {
    hal_zigbee_notify_device_found(short_addr, ieee_addr);
}
#endif

hal_zigbee_status_t hal_zigbee_find_device(const uint8_t* ieee_addr, uint16_t last_short_addr) {
    if (ieee_addr == NULL) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!s_stack_started || !esp_zb_is_started()) {
        return HAL_ZIGBEE_STATUS_NOT_STARTED;
    }
    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(200))) {
        return HAL_ZIGBEE_STATUS_ERR;
    }
    esp_zb_ieee_addr_t ieee = {0};
    memcpy(ieee, ieee_addr, sizeof(ieee));
    uint16_t short_addr = resolve_short_from_ieee(ieee);
    if (!is_valid_short_addr(short_addr)) {
        short_addr = last_short_addr;
    }
    const bool valid = is_valid_short_addr(short_addr);
    if (valid) {
        esp_zb_zdo_ieee_addr_req_param_t request = {
            .dst_nwk_addr = short_addr,
            .addr_of_interest = short_addr,
            .request_type = 0U,
            .start_index = 0U,
        };
        esp_zb_zdo_ieee_addr_req(&request, find_device_response_cb, NULL);
    }
    esp_zb_lock_release();
    if (!valid) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }
    ESP_LOGI(kTag, "Looking for a saved device, short_addr=0x%04x", (unsigned)short_addr);
    return HAL_ZIGBEE_STATUS_OK;
#else
    (void)last_short_addr;
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    ++s_mock_find_requests;
    s_mock_find_short_addr = last_short_addr;
    memcpy(s_mock_find_ieee_addr, ieee_addr, sizeof(s_mock_find_ieee_addr));
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

void hal_zigbee_notify_device_checked(uint16_t short_addr, bool answered, bool always_listens) {
    if (s_callbacks.on_device_checked != 0) {
        s_callbacks.on_device_checked(s_context, short_addr, answered, always_listens);
    }
}

void hal_zigbee_notify_device_unavailable(uint16_t short_addr) {
    if (s_callbacks.on_device_unavailable != 0) {
        s_callbacks.on_device_unavailable(s_context, short_addr);
    }
}

#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
static void check_device_response_cb(
    // The SDK gives the signature.
    // cppcheck-suppress constParameterCallback
    esp_zb_zdp_status_t zdo_status, uint16_t addr, esp_zb_af_node_desc_t* node_desc, void* user_ctx) {
    (void)addr;  // not valid without an answer
    static const uint8_t kReceiverOnWhenIdle = 0x08U;  // MAC capability flag
    const uint16_t short_addr = (uint16_t)(uintptr_t)user_ctx;
    const bool answered = zdo_status == ESP_ZB_ZDP_STATUS_SUCCESS && node_desc != NULL;
    const bool always_listens = answered && (node_desc->mac_capability_flags & kReceiverOnWhenIdle) != 0U;
    if (!answered) {
        ESP_LOGI(
            kTag, "No answer to a check short_addr=0x%04x status=0x%02x", (unsigned)short_addr, (unsigned)zdo_status);
    }
    hal_zigbee_notify_device_checked(short_addr, answered, always_listens);
}
#endif

#ifndef ESP_PLATFORM
static unsigned s_mock_check_requests = 0U;
static uint16_t s_mock_check_short_addr = 0U;
static bool s_mock_check_fails = false;

unsigned hal_zigbee_test_check_requests(uint16_t* last_short_addr_out) {
    if (last_short_addr_out != NULL) {
        *last_short_addr_out = s_mock_check_short_addr;
    }
    return s_mock_check_requests;
}

void hal_zigbee_simulate_check_failure(bool fail) {
    s_mock_check_fails = fail;
}
#endif

hal_zigbee_status_t hal_zigbee_check_device(uint16_t short_addr) {
    if (short_addr == 0x0000U || short_addr >= 0xFFF8U) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!s_stack_started || !esp_zb_is_started()) {
        return HAL_ZIGBEE_STATUS_NOT_STARTED;
    }
    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(200))) {
        return HAL_ZIGBEE_STATUS_ERR;
    }
    esp_zb_zdo_node_desc_req_param_t request = {.dst_nwk_addr = short_addr};
    esp_zb_zdo_node_desc_req(&request, check_device_response_cb, (void*)(uintptr_t)short_addr);
    esp_zb_lock_release();
    return HAL_ZIGBEE_STATUS_OK;
#else
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    if (s_mock_check_fails) {
        return HAL_ZIGBEE_STATUS_ERR;
    }
    ++s_mock_check_requests;
    s_mock_check_short_addr = short_addr;
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

bool hal_zigbee_is_network_formed(void) {
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    return s_network_formed;
#else
    return false;
#endif
#else
    return s_mock_network_formed;
#endif
}

uint8_t hal_zigbee_get_channel(void) {
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    return s_network_formed ? s_channel : 0U;
#else
    return 0U;
#endif
#else
    return s_mock_network_formed ? s_mock_channel : 0U;
#endif
}

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
static void channel_request_done(const esp_zb_zdo_mgmt_update_notify_t* notify, void* user_ctx) {
    (void)notify;  // no device answers a request to change the channel
    (void)user_ctx;
}

static void request_channel_change(uint16_t dst_addr, uint8_t channel) {
    esp_zb_zdo_mgmt_nwk_update_req_param_t request = {
        .scan_channels = 1UL << channel,
        .scan_duration = 0xFEU,  // change the channel
        .dst_addr = dst_addr,
    };
    esp_zb_zdo_mgmt_nwk_update_req(&request, channel_request_done, NULL);
}

static void check_channel_alarm(uint8_t wanted_channel) {
    s_channel = esp_zb_get_current_channel();
    ++s_channel_checks;
    if (s_channel == wanted_channel) {
        ESP_LOGI(
            kTag, "Zigbee network moved to channel %u, checks=%u", (unsigned)s_channel, (unsigned)s_channel_checks);
    } else if (s_channel_checks < kChannelCheckMax) {
        esp_zb_scheduler_alarm(check_channel_alarm, wanted_channel, kChannelCheckPeriodMs);
    } else {
        ESP_LOGW(kTag, "Zigbee network is still on channel %u, wanted %u", (unsigned)s_channel, (unsigned)wanted_channel);
    }
}

// The stack does not apply its own broadcast, so the gateway asks itself as well.
static void change_own_channel_alarm(uint8_t channel) {
    request_channel_change(esp_zb_get_short_address(), channel);
    s_channel_checks = 0U;
    esp_zb_scheduler_alarm(check_channel_alarm, channel, kChannelCheckPeriodMs);
}
#endif
#else
void hal_zigbee_simulate_channel(uint8_t channel) {
    s_mock_channel = channel;
}

unsigned hal_zigbee_test_channel_changes(uint8_t* last_channel_out) {
    if (last_channel_out != NULL) {
        *last_channel_out = s_mock_requested_channel;
    }
    return s_mock_channel_changes;
}

void hal_zigbee_simulate_join_window(uint16_t seconds_left) {
    s_mock_join_window_seconds = seconds_left;
}

unsigned hal_zigbee_test_open_requests(void) {
    return s_mock_open_requests;
}

uint32_t hal_zigbee_test_primary_channel_mask(void) {
    return s_mock_primary_channel_mask;
}
#endif

hal_zigbee_status_t hal_zigbee_change_channel(uint8_t channel) {
    if (channel < HAL_ZIGBEE_CHANNEL_MIN || channel > HAL_ZIGBEE_CHANNEL_MAX) {
        return HAL_ZIGBEE_STATUS_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (!s_network_formed) {
        return HAL_ZIGBEE_STATUS_NETWORK_NOT_FORMED;
    }
    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(200))) {
        return HAL_ZIGBEE_STATUS_ERR;
    }
    ESP_LOGI(kTag, "Zigbee network moves from channel %u to %u", (unsigned)s_channel, (unsigned)channel);
    request_channel_change(0xFFFDU, channel);  // all devices that always listen
    esp_zb_scheduler_alarm(change_own_channel_alarm, channel, kOwnChannelChangeDelayMs);
    esp_zb_lock_release();
    return HAL_ZIGBEE_STATUS_OK;
#else
    return HAL_ZIGBEE_STATUS_NOT_LINKED;
#endif
#else
    if (!s_mock_network_formed) {
        return HAL_ZIGBEE_STATUS_NETWORK_NOT_FORMED;
    }
    s_mock_requested_channel = channel;
    ++s_mock_channel_changes;
    return HAL_ZIGBEE_STATUS_OK;
#endif
}

void hal_zigbee_poll(void) {
#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
    // Main loop is driven by dedicated Zigbee task.
#endif
#endif
}

#ifdef ESP_PLATFORM
#if HAL_ZIGBEE_HAS_ESP_ZB_SDK
void esp_zb_app_signal_handler(esp_zb_app_signal_t* signal_s) {
    if (signal_s == 0 || signal_s->p_app_signal == 0) {
        ESP_LOGW(kTag, "Received empty Zigbee app signal");
        return;
    }

    const esp_zb_app_signal_type_t signal_type =
        (esp_zb_app_signal_type_t)(*signal_s->p_app_signal);
    const esp_err_t status = signal_s->esp_err_status;

    log_zigbee_app_signal(signal_type, status);

    switch (signal_type) {
        case ESP_ZB_ZDO_SIGNAL_PRODUCTION_CONFIG_READY: {
            if (status == ESP_OK) {
                ESP_LOGI(kTag, "Zigbee production config loaded from storage");
            } else {
                ESP_LOGI(kTag, "Zigbee production config absent; continuing with built-in/default settings");
            }
            return;
        }
        case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP: {
            if (status != ESP_OK) {
                ESP_LOGE(kTag, "Skip startup failed: %s", esp_err_to_name(status));
                return;
            }

#if defined(CONFIG_ESP_COEX_SW_COEXIST_ENABLE) && CONFIG_ESP_COEX_SW_COEXIST_ENABLE
            if (!s_coex_enabled) {
                const esp_err_t coex_err = esp_coex_wifi_i154_enable();
                if (coex_err == ESP_OK) {
                    s_coex_enabled = true;
                    ESP_LOGI(kTag, "Wi-Fi/802.15.4 software coexistence enabled");
                } else {
                    ESP_LOGW(kTag, "Failed to enable Wi-Fi/802.15.4 coexistence: %s", esp_err_to_name(coex_err));
                }
            }
#endif

            const esp_err_t err =
                esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_INITIALIZATION);
            if (err != ESP_OK) {
                ESP_LOGE(kTag, "BDB initialization commissioning failed: %s", esp_err_to_name(err));
            }
            return;
        }
        case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
        case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT: {
            if (status != ESP_OK) {
                ESP_LOGE(kTag, "Failed to initialize Zigbee stack: %s", esp_err_to_name(status));
                return;
            }

            if (esp_zb_bdb_is_factory_new()) {
                s_network_formed = false;
                ESP_LOGI(kTag, "Factory-new coordinator, waiting for service to request network formation");
            } else {
                s_channel = esp_zb_get_current_channel();
                s_network_formed = true;
                ESP_LOGI(kTag, "Coordinator restored existing Zigbee network, channel=%u", (unsigned)s_channel);
            }
            return;
        }
        case ESP_ZB_BDB_SIGNAL_FORMATION: {
            if (status == ESP_OK) {
                s_channel = esp_zb_get_current_channel();
                s_network_formed = true;
                ESP_LOGI(
                    kTag,
                    "Zigbee network formed pan_id=0x%04x channel=%u",
                    (unsigned)esp_zb_get_pan_id(),
                    (unsigned)esp_zb_get_current_channel());
            } else {
                s_network_formed = false;
                ESP_LOGW(kTag, "Network formation failed");
            }
            return;
        }
        case ESP_ZB_NWK_SIGNAL_PERMIT_JOIN_STATUS: {
            if (status == ESP_OK) {
                const uint8_t* permit_join_seconds =
                    (const uint8_t*)esp_zb_app_signal_get_params(signal_s->p_app_signal);
                if (permit_join_seconds != 0 && *permit_join_seconds != 0U) {
                    if (should_suppress_implicit_permit_join(*permit_join_seconds)) {
                        set_join_window_state(false, 0U);
                        schedule_implicit_permit_join_close();
                        ESP_LOGI(
                            kTag,
                            "Suppress implicit permit-join enabled for %u seconds after authorization (pan_id=0x%04x ch=%u)",
                            (unsigned)*permit_join_seconds,
                            (unsigned)esp_zb_get_pan_id(),
                            (unsigned)esp_zb_get_current_channel());
                        return;
                    }
                    set_join_window_state(true, *permit_join_seconds);
                    ESP_LOGI(
                        kTag,
                        "Network permit-join enabled for %u seconds (pan_id=0x%04x ch=%u)",
                        (unsigned)*permit_join_seconds,
                        (unsigned)esp_zb_get_pan_id(),
                        (unsigned)esp_zb_get_current_channel());
                } else {
                    set_join_window_state(false, 0U);
                    set_explicit_join_window_expectation(false, 0U);
                    ESP_LOGI(
                        kTag,
                        "Network permit-join closed (pan_id=0x%04x ch=%u)",
                        (unsigned)esp_zb_get_pan_id(),
                        (unsigned)esp_zb_get_current_channel());
                }
            }
            return;
        }
        case ESP_ZB_NWK_SIGNAL_DEVICE_ASSOCIATED: {
            if (status == ESP_OK) {
                esp_zb_nwk_signal_device_associated_params_t* params =
                    (esp_zb_nwk_signal_device_associated_params_t*)esp_zb_app_signal_get_params(
                        signal_s->p_app_signal);
                if (params != 0) {
                    const uint16_t resolved_short = resolve_short_from_ieee(params->device_addr);
                    ESP_LOGI(
                        kTag,
                        "Device associated, resolved short_addr=0x%04x",
                        (unsigned)resolved_short);
                    log_ieee_addr("Device associated ieee=", params->device_addr);
                    if (is_valid_short_addr(resolved_short)) {
                        notify_join_with_identity(resolved_short, params->device_addr, "DEVICE_ASSOCIATED");
                    } else {
                        ESP_LOGW(kTag, "DEVICE_ASSOCIATED without short_addr yet, waiting for next signal");
                    }
                }
            }
            return;
        }
        case ESP_ZB_ZDO_SIGNAL_DEVICE_ANNCE: {
            if (status == ESP_OK) {
                esp_zb_zdo_signal_device_annce_params_t* params =
                    (esp_zb_zdo_signal_device_annce_params_t*)esp_zb_app_signal_get_params(
                        signal_s->p_app_signal);
                if (params != 0) {
                    ESP_LOGI(
                        kTag,
                        "Device announce received short_addr=0x%04x capability=0x%02x",
                        (unsigned)params->device_short_addr,
                        (unsigned)params->capability);
                    log_ieee_addr("Device announce ieee=", params->ieee_addr);
                    notify_join_with_identity(params->device_short_addr, params->ieee_addr, "DEVICE_ANNCE");
                }
            }
            return;
        }
        case ESP_ZB_ZDO_SIGNAL_DEVICE_AUTHORIZED: {
            if (status == ESP_OK) {
                esp_zb_zdo_signal_device_authorized_params_t* params =
                    (esp_zb_zdo_signal_device_authorized_params_t*)esp_zb_app_signal_get_params(
                        signal_s->p_app_signal);
                if (params != 0) {
                    ESP_LOGI(
                        kTag,
                        "Device authorized short_addr=0x%04x auth_type=%u(%s) auth_status=%u(%s)",
                        (unsigned)params->short_addr,
                        (unsigned)params->authorization_type,
                        authorization_type_to_string(params->authorization_type),
                        (unsigned)params->authorization_status,
                        authorization_status_to_string(
                            params->authorization_type,
                            params->authorization_status));
                    log_ieee_addr("Device authorized ieee=", params->long_addr);
                    if (params->authorization_status == 0U) {
                        // Authorization is a later security stage for an already joined device.
                        // Re-emitting it as a join candidate re-enters the join-window policy.
                        if (is_valid_short_addr(params->short_addr)) {
                            upsert_known_device_identity(params->long_addr, params->short_addr);
                        }
                    } else {
                        ESP_LOGW(
                            kTag,
                            "DEVICE_AUTHORIZED non-success short_addr=0x%04x auth_type=%s auth_status=%s",
                            (unsigned)params->short_addr,
                            authorization_type_to_string(params->authorization_type),
                            authorization_status_to_string(
                                params->authorization_type,
                                params->authorization_status));
                        log_ieee_addr("DEVICE_AUTHORIZED failing ieee=", params->long_addr);
                    }
                }
            }
            return;
        }
        case ESP_ZB_ZDO_SIGNAL_DEVICE_UPDATE: {
            if (status == ESP_OK) {
                esp_zb_zdo_signal_device_update_params_t* params =
                    (esp_zb_zdo_signal_device_update_params_t*)esp_zb_app_signal_get_params(
                        signal_s->p_app_signal);
                if (params != 0) {
                    ESP_LOGI(
                        kTag,
                        "Device update short_addr=0x%04x status=%u(%s) tc_action=%u parent=0x%04x",
                        (unsigned)params->short_addr,
                        (unsigned)params->status,
                        device_update_status_to_string(params->status),
                        (unsigned)params->tc_action,
                        (unsigned)params->parent_short);
                    log_ieee_addr("Device update ieee=", params->long_addr);

                    if (params->status == ESP_ZB_ZDO_STANDARD_DEV_LEFT) {
                        notify_left_with_identity(params->short_addr, params->long_addr, "DEVICE_UPDATE");
                    } else {
                        notify_join_with_identity(params->short_addr, params->long_addr, "DEVICE_UPDATE");
                    }
                }
            }
            return;
        }
        case ESP_ZB_ZDO_DEVICE_UNAVAILABLE: {
            if (status == ESP_OK) {
                esp_zb_zdo_device_unavailable_params_t* params =
                    (esp_zb_zdo_device_unavailable_params_t*)esp_zb_app_signal_get_params(signal_s->p_app_signal);
                if (params != 0) {
                    if (was_recently_departed(params->short_addr)) {
                        ESP_LOGI(
                            kTag,
                            "Ignoring transient device unavailable for departed short_addr=0x%04x",
                            (unsigned)params->short_addr);
                    } else {
                        ESP_LOGW(
                            kTag,
                            "Device unavailable short_addr=0x%04x",
                            (unsigned)params->short_addr);
                        log_ieee_addr("Device unavailable ieee=", params->long_addr);
                        // Not a leave, and it may pass: the service checks the device.
                        hal_zigbee_notify_device_unavailable(params->short_addr);
                    }
                }
            }
            return;
        }
        case ESP_ZB_ZDO_SIGNAL_LEAVE_INDICATION: {
            if (status == ESP_OK) {
                esp_zb_zdo_signal_leave_indication_params_t* params =
                    (esp_zb_zdo_signal_leave_indication_params_t*)esp_zb_app_signal_get_params(
                        signal_s->p_app_signal);
                if (params != 0) {
                    ESP_LOGI(
                        kTag,
                        "Leave indication received short_addr=0x%04x rejoin=%u",
                        (unsigned)params->short_addr,
                        (unsigned)params->rejoin);
                    log_ieee_addr("Leave indication ieee=", params->device_addr);
                    notify_left_with_identity(params->short_addr, params->device_addr, "LEAVE_INDICATION");
                }
            }
            return;
        }
        default:
            return;
    }
}
#endif
#endif

void hal_zigbee_notify_device_joined(uint16_t short_addr) {
    hal_zigbee_notify_device_joined_with_identity(short_addr, NULL);
}

void hal_zigbee_notify_device_left(uint16_t short_addr) {
    hal_zigbee_notify_device_left_with_identity(short_addr, NULL);
}

void hal_zigbee_notify_device_joined_with_identity(uint16_t short_addr, const uint8_t* ieee_addr) {
    if (s_callbacks.on_device_joined != 0) {
        s_callbacks.on_device_joined(s_context, short_addr, ieee_addr);
    }
}

void hal_zigbee_notify_device_left_with_identity(uint16_t short_addr, const uint8_t* ieee_addr) {
    if (s_callbacks.on_device_left != 0) {
        s_callbacks.on_device_left(s_context, short_addr, ieee_addr);
    }
}

void hal_zigbee_notify_attribute_report(
    uint16_t short_addr,
    uint16_t cluster_id,
    uint16_t attribute_id,
    bool value_bool,
    uint32_t value_u32) {
    if (s_callbacks.on_attribute_report != 0) {
        s_callbacks.on_attribute_report(
            s_context,
            short_addr,
            cluster_id,
            attribute_id,
            value_bool,
            value_u32);
    }
}

void hal_zigbee_notify_command_result(uint32_t correlation_id, hal_zigbee_result_t result) {
    if (s_callbacks.on_command_result != 0) {
        s_callbacks.on_command_result(s_context, correlation_id, result);
    }
}

void hal_zigbee_notify_device_endpoint(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    const uint16_t* server_clusters,
    uint8_t server_cluster_count) {
    if (s_callbacks.on_device_endpoint != 0) {
        s_callbacks.on_device_endpoint(
            s_context, correlation_id, short_addr, endpoint, server_clusters, server_cluster_count);
    }
}

void hal_zigbee_notify_interview_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    hal_zigbee_result_t result) {
    if (s_callbacks.on_interview_result != 0) {
        s_callbacks.on_interview_result(s_context, correlation_id, short_addr, result);
    }
}

void hal_zigbee_notify_bind_result(uint32_t correlation_id, uint16_t short_addr, hal_zigbee_result_t result) {
    if (s_callbacks.on_bind_result != 0) {
        s_callbacks.on_bind_result(s_context, correlation_id, short_addr, result);
    }
}

void hal_zigbee_notify_configure_reporting_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    hal_zigbee_result_t result) {
    if (s_callbacks.on_configure_reporting_result != 0) {
        s_callbacks.on_configure_reporting_result(s_context, correlation_id, short_addr, result);
    }
}

void hal_zigbee_notify_attribute_report_raw(const hal_zigbee_raw_attribute_report_t* report) {
    if (report == NULL) {
        return;
    }
    if (report->payload_len > 0U && report->payload == NULL) {
        return;
    }
    if (s_callbacks.on_attribute_report_raw != 0) {
        hal_zigbee_raw_attribute_report_t normalized = *report;
        if (!normalized.has_lqi) {
            normalized.lqi = 0U;
        }
        if (!normalized.has_rssi) {
            normalized.rssi_dbm = 0;
        }
        s_callbacks.on_attribute_report_raw(s_context, &normalized);
    }
}

void hal_zigbee_notify_read_attribute_result(
    uint32_t correlation_id,
    const hal_zigbee_read_attr_result_t* result) {
    if (result == NULL) {
        return;
    }
    if (result->value_len > 0U && result->value == NULL) {
        return;
    }
    if (s_callbacks.on_read_attribute_result != 0) {
        s_callbacks.on_read_attribute_result(s_context, correlation_id, result);
    }
}

void hal_zigbee_simulate_device_joined(uint16_t short_addr) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_device_joined(short_addr);
#else
    (void)short_addr;
#endif
}

void hal_zigbee_simulate_device_joined_with_identity(uint16_t short_addr, const uint8_t* ieee_addr) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_device_joined_with_identity(short_addr, ieee_addr);
#else
    (void)short_addr;
    (void)ieee_addr;
#endif
}

void hal_zigbee_simulate_device_left_with_identity(uint16_t short_addr, const uint8_t* ieee_addr) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_device_left_with_identity(short_addr, ieee_addr);
#else
    (void)short_addr;
    (void)ieee_addr;
#endif
}

void hal_zigbee_simulate_device_left(uint16_t short_addr) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_device_left(short_addr);
#else
    (void)short_addr;
#endif
}

void hal_zigbee_simulate_attribute_report(
    uint16_t short_addr,
    uint16_t cluster_id,
    uint16_t attribute_id,
    bool value_bool,
    uint32_t value_u32) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_attribute_report(short_addr, cluster_id, attribute_id, value_bool, value_u32);
#else
    (void)short_addr;
    (void)cluster_id;
    (void)attribute_id;
    (void)value_bool;
    (void)value_u32;
#endif
}

void hal_zigbee_simulate_command_result(uint32_t correlation_id, hal_zigbee_result_t result) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_command_result(correlation_id, result);
#else
    (void)correlation_id;
    (void)result;
#endif
}

void hal_zigbee_simulate_interview_completed(uint32_t correlation_id, uint16_t short_addr) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_interview_result(correlation_id, short_addr, HAL_ZIGBEE_RESULT_SUCCESS);
#else
    (void)correlation_id;
    (void)short_addr;
#endif
}

void hal_zigbee_simulate_bind_result(uint32_t correlation_id, uint16_t short_addr, hal_zigbee_result_t result) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_bind_result(correlation_id, short_addr, result);
#else
    (void)correlation_id;
    (void)short_addr;
    (void)result;
#endif
}

void hal_zigbee_simulate_reporting_config_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    hal_zigbee_result_t result) {
#ifndef ESP_PLATFORM
    // TEMP MOCK PATH (!ESP_PLATFORM): explicit simulation helper for host tests.
    hal_zigbee_notify_configure_reporting_result(correlation_id, short_addr, result);
#else
    (void)correlation_id;
    (void)short_addr;
    (void)result;
#endif
}

void hal_zigbee_simulate_network_formed(bool formed) {
#ifndef ESP_PLATFORM
    s_mock_network_formed = formed;
#else
    (void)formed;
#endif
}

void hal_zigbee_simulate_init_failures(unsigned count) {
#ifndef ESP_PLATFORM
    s_mock_init_failures = count;
#else
    (void)count;
#endif
}

void hal_zigbee_simulate_start_network_formation_status_once(hal_zigbee_status_t status) {
#ifndef ESP_PLATFORM
    s_mock_next_formation_status_once = status;
    s_mock_next_formation_status_once_armed = true;
#else
    (void)status;
#endif
}

#if defined(SERVICE_RUNTIME_TEST_HOOKS)
void hal_zigbee_test_apply_permit_join_status(uint8_t duration_seconds) {
#if defined(ESP_PLATFORM) && HAL_ZIGBEE_HAS_ESP_ZB_SDK
    if (duration_seconds != 0U) {
        if (should_suppress_implicit_permit_join(duration_seconds)) {
            set_join_window_state(false, 0U);
            s_implicit_permit_join_close_scheduled = false;
            return;
        }
        set_join_window_state(true, duration_seconds);
        return;
    }

    set_join_window_state(false, 0U);
    set_explicit_join_window_expectation(false, 0U);
#else
    (void)duration_seconds;
#endif
}
#endif
