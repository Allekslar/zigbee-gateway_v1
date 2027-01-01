/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#if !defined(SERVICE_RUNTIME_TEST_HOOKS)
#error "hal_zigbee_test.h is test-only and requires SERVICE_RUNTIME_TEST_HOOKS"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "hal_zigbee.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HAL_ZIGBEE_TEST_REQUEST_NONE = 0,
    HAL_ZIGBEE_TEST_REQUEST_INTERVIEW,
    HAL_ZIGBEE_TEST_REQUEST_BIND,
    HAL_ZIGBEE_TEST_REQUEST_CONFIGURE_REPORTING,
    HAL_ZIGBEE_TEST_REQUEST_READ_ATTRIBUTE,
    HAL_ZIGBEE_TEST_REQUEST_ON_OFF,
    HAL_ZIGBEE_TEST_REQUEST_TUYA_DP,
} hal_zigbee_test_request_kind_t;

typedef struct {
    hal_zigbee_test_request_kind_t kind;
    uint32_t correlation_id;
    uint16_t short_addr;
    uint8_t endpoint;
    uint16_t cluster_id;
    uint16_t attribute_id;
    uint16_t min_interval_seconds;
    uint16_t max_interval_seconds;
    uint32_t reportable_change;
} hal_zigbee_test_request_t;

// The last request sent by the mock, and how many there were.
unsigned hal_zigbee_test_last_request(hal_zigbee_test_request_t* request_out);

void hal_zigbee_notify_device_joined(uint16_t short_addr);
void hal_zigbee_notify_device_left(uint16_t short_addr);
// Identity-aware variants (ieee_addr: HAL_ZIGBEE_IEEE_ADDR_LEN bytes, or NULL
// for unresolved identity). The plain variants above remain unchanged and
// simply forward with ieee_addr=NULL, so every existing caller keeps working.
void hal_zigbee_notify_device_joined_with_identity(uint16_t short_addr, const uint8_t* ieee_addr);
void hal_zigbee_notify_device_left_with_identity(uint16_t short_addr, const uint8_t* ieee_addr);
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
void hal_zigbee_notify_device_endpoint(
    uint32_t correlation_id,
    uint16_t short_addr,
    uint8_t endpoint,
    const uint16_t* server_clusters,
    uint8_t server_cluster_count);
void hal_zigbee_notify_read_attribute_result(
    uint32_t correlation_id,
    const hal_zigbee_read_attr_result_t* result);
void hal_zigbee_notify_attribute_report_raw(const hal_zigbee_raw_attribute_report_t* report);

void hal_zigbee_simulate_device_joined(uint16_t short_addr);
void hal_zigbee_simulate_device_left(uint16_t short_addr);
// Identity-aware simulate variants for tests that need a resolved EUI-64 to
// flow through to Core (ieee_addr: HAL_ZIGBEE_IEEE_ADDR_LEN bytes).
void hal_zigbee_simulate_device_joined_with_identity(uint16_t short_addr, const uint8_t* ieee_addr);
void hal_zigbee_simulate_device_left_with_identity(uint16_t short_addr, const uint8_t* ieee_addr);
void hal_zigbee_simulate_device_found(uint16_t short_addr, const uint8_t* ieee_addr);
// How many times hal_zigbee_find_device() was called, and for which device last.
unsigned hal_zigbee_test_find_requests(uint16_t* last_short_addr_out, uint8_t* ieee_addr_out);
// The same for hal_zigbee_check_device(). Its answer is given by the notify functions.
unsigned hal_zigbee_test_check_requests(uint16_t* last_short_addr_out);
void hal_zigbee_simulate_check_failure(bool fail);
void hal_zigbee_notify_device_checked(uint16_t short_addr, bool answered, bool always_listens);
void hal_zigbee_notify_device_unavailable(uint16_t short_addr);
void hal_zigbee_simulate_attribute_report(
    uint16_t short_addr,
    uint16_t cluster_id,
    uint16_t attribute_id,
    bool value_bool,
    uint32_t value_u32);
void hal_zigbee_simulate_command_result(uint32_t correlation_id, hal_zigbee_result_t result);
void hal_zigbee_simulate_interview_completed(uint32_t correlation_id, uint16_t short_addr);
void hal_zigbee_simulate_bind_result(uint32_t correlation_id, uint16_t short_addr, hal_zigbee_result_t result);
void hal_zigbee_simulate_reporting_config_result(
    uint32_t correlation_id,
    uint16_t short_addr,
    hal_zigbee_result_t result);
void hal_zigbee_simulate_network_formed(bool formed);
void hal_zigbee_simulate_channel(uint8_t channel);
// How many times hal_zigbee_change_channel() was called, and with which channel last.
unsigned hal_zigbee_test_channel_changes(uint8_t* last_channel_out);
uint32_t hal_zigbee_test_primary_channel_mask(void);
void hal_zigbee_simulate_join_window(uint16_t seconds_left);
unsigned hal_zigbee_test_open_requests(void);  // successful calls to hal_zigbee_open_network()
void hal_zigbee_simulate_start_network_formation_status_once(hal_zigbee_status_t status);
// The board cannot send Tuya data points yet.
void hal_zigbee_simulate_tuya_dp_failure(bool fail);
void hal_zigbee_simulate_init_failures(unsigned count);

void hal_zigbee_test_apply_permit_join_status(uint8_t duration_seconds);

#ifdef __cplusplus
}
#endif
