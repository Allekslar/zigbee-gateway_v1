/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HAL_ZIGBEE_RESULT_SUCCESS = 0,
    HAL_ZIGBEE_RESULT_TIMEOUT = 1,
    HAL_ZIGBEE_RESULT_FAILED = 2,
} hal_zigbee_result_t;

typedef enum {
    HAL_ZIGBEE_STATUS_OK = 0,
    HAL_ZIGBEE_STATUS_ERR = -1,
    HAL_ZIGBEE_STATUS_NETWORK_NOT_FORMED = -2,
    HAL_ZIGBEE_STATUS_INVALID_ARG = -3,
    HAL_ZIGBEE_STATUS_NOT_STARTED = -4,
    HAL_ZIGBEE_STATUS_NOT_LINKED = -5,
} hal_zigbee_status_t;

typedef struct {
    uint16_t short_addr;
    uint8_t endpoint;
    uint16_t cluster_id;
    uint16_t attribute_id;
    uint8_t zcl_data_type;
    bool has_lqi;
    uint8_t lqi;
    bool has_rssi;
    int8_t rssi_dbm;
    const uint8_t* payload;
    uint8_t payload_len;
} hal_zigbee_raw_attribute_report_t;

typedef struct {
    uint16_t short_addr;
    uint8_t endpoint;
    uint16_t cluster_id;
    uint16_t attribute_id;
    hal_zigbee_result_t result;
    const uint8_t* value;
    uint8_t value_len;
} hal_zigbee_read_attr_result_t;

// Length in bytes of a Zigbee IEEE/EUI-64 address as carried across the HAL
// boundary. Byte order matches whatever the underlying stack (or, on host
// builds, the test-supplied mock) provides; callers normalize to canonical
// order when constructing a core::DeviceId (FD-01/FD-02).
#define HAL_ZIGBEE_IEEE_ADDR_LEN 8

typedef struct {
    // ieee_addr is NULL when the stack/mock cannot supply a resolved EUI-64
    // for this event (identity remains unresolved for this occurrence); when
    // non-NULL it points to exactly HAL_ZIGBEE_IEEE_ADDR_LEN bytes, valid
    // only for the duration of the callback.
    void (*on_device_joined)(void* context, uint16_t short_addr, const uint8_t* ieee_addr);
    void (*on_device_left)(void* context, uint16_t short_addr, const uint8_t* ieee_addr);
    // A device answered hal_zigbee_find_device(). ieee_addr is never NULL here.
    void (*on_device_found)(void* context, uint16_t short_addr, const uint8_t* ieee_addr);
    // The end of hal_zigbee_check_device(). always_listens is false for a
    // device that sleeps, and when there was no answer.
    void (*on_device_checked)(void* context, uint16_t short_addr, bool answered, bool always_listens);
    // The stack could not deliver something. It may be a passing trouble.
    void (*on_device_unavailable)(void* context, uint16_t short_addr);
    void (*on_attribute_report)(
        void* context,
        uint16_t short_addr,
        uint16_t cluster_id,
        uint16_t attribute_id,
        bool value_bool,
        uint32_t value_u32);
    void (*on_attribute_report_raw)(void* context, const hal_zigbee_raw_attribute_report_t* report);
    void (*on_command_result)(void* context, uint32_t correlation_id, hal_zigbee_result_t result);
    // Once for each endpoint found by an interview, before on_interview_result.
    // server_clusters may be unaligned and is valid only during the callback.
    // NULL: the device has this endpoint, but its clusters could not be read.
    void (*on_device_endpoint)(
        void* context,
        uint32_t correlation_id,
        uint16_t short_addr,
        uint8_t endpoint,
        const uint16_t* server_clusters,
        uint8_t server_cluster_count);
    void (*on_interview_result)(
        void* context,
        uint32_t correlation_id,
        uint16_t short_addr,
        hal_zigbee_result_t result);
    void (*on_bind_result)(
        void* context,
        uint32_t correlation_id,
        uint16_t short_addr,
        hal_zigbee_result_t result);
    void (*on_configure_reporting_result)(
        void* context,
        uint32_t correlation_id,
        uint16_t short_addr,
        hal_zigbee_result_t result);
    void (*on_read_attribute_result)(
        void* context,
        uint32_t correlation_id,
        const hal_zigbee_read_attr_result_t* result);
} hal_zigbee_callbacks_t;

// Target path contract:
// On ESP target builds (ESP_PLATFORM), these APIs must be backed by a real
// Zigbee stack adapter implementation.
//
// Host/test path contract:
// Under !ESP_PLATFORM this module intentionally uses a temporary mock path
// to keep host tests deterministic and independent from ESP Zigbee runtime.

hal_zigbee_status_t hal_zigbee_init(void);
hal_zigbee_status_t hal_zigbee_set_primary_channel_mask(uint32_t channel_mask);
hal_zigbee_status_t hal_zigbee_set_max_children(uint8_t max_children);
enum { HAL_ZIGBEE_CHANNEL_MIN = 11, HAL_ZIGBEE_CHANNEL_MAX = 26 };
// The channel the network uses, 0 while there is no network.
uint8_t hal_zigbee_get_channel(void);
// Tells the devices to move, then moves the gateway itself a few seconds later.
// OK means the request was sent: hal_zigbee_get_channel() shows when it is done.
hal_zigbee_status_t hal_zigbee_change_channel(uint8_t channel);
hal_zigbee_status_t hal_zigbee_register_callbacks(const hal_zigbee_callbacks_t* callbacks, void* context);
hal_zigbee_status_t hal_zigbee_send_on_off(uint32_t correlation_id, uint16_t short_addr, bool on);
hal_zigbee_status_t hal_zigbee_send_tuya_dp(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    uint8_t dp_id,
    uint8_t dp_type,
    const uint8_t* dp_value,
    uint8_t dp_value_len);
// The requests below are answered through the matching on_..._result callback,
// unless they return an error. A device that is asleep or gone may never
// answer: the caller has to give up by itself. One interview and one bind can
// be under way; a new one replaces it. Reports can be asked for the state of a
// switch, temperature, occupancy and battery only.
hal_zigbee_status_t hal_zigbee_request_interview(uint32_t correlation_id, uint16_t short_addr);
hal_zigbee_status_t hal_zigbee_request_bind(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t src_endpoint,
    uint16_t cluster_id,
    uint8_t dst_endpoint);
hal_zigbee_status_t hal_zigbee_request_configure_reporting(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    uint16_t cluster_id,
    uint16_t attribute_id,
    uint16_t min_interval_seconds,
    uint16_t max_interval_seconds,
    uint32_t reportable_change);
hal_zigbee_status_t hal_zigbee_request_read_attribute(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    uint16_t cluster_id,
    uint16_t attribute_id);
hal_zigbee_status_t hal_zigbee_start_network_formation(void);
hal_zigbee_status_t hal_zigbee_open_network(uint16_t duration_seconds);
hal_zigbee_status_t hal_zigbee_close_network(void);
hal_zigbee_status_t hal_zigbee_remove_device(uint16_t short_addr);
// Asks a device that joined earlier whether it is still there. A device that
// never left the network sends no join signal after the gateway restarts.
// Only an answer is reported, through on_device_found. last_short_addr is used
// when the stack does not remember the address of ieee_addr.
hal_zigbee_status_t hal_zigbee_find_device(const uint8_t* ieee_addr, uint16_t last_short_addr);
// Asks a device of the network whether it is there and whether it always
// listens. Answered through on_device_checked, unless it returns an error.
hal_zigbee_status_t hal_zigbee_check_device(uint16_t short_addr);
hal_zigbee_status_t hal_zigbee_get_join_window_status(bool* open, uint16_t* seconds_left);
bool hal_zigbee_is_network_formed(void);
void hal_zigbee_poll(void);

#ifdef __cplusplus
}
#endif
