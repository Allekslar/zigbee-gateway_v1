/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstring>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_nvs.h"
#include "hal_ota.h"
#include "hal_wifi.h"
#include "service_runtime.hpp"
#include "version.hpp"

namespace {

hal_ota_https_status_t g_next_status = HAL_OTA_HTTPS_STATUS_OK;
char g_last_url[service::kOtaManifestUrlMaxLen]{};
char g_last_expected_version[service::kOtaManifestVersionMaxLen]{};
char g_last_expected_project[service::kOtaManifestProjectMaxLen]{};
uint32_t g_last_timeout_ms = 0U;
bool g_last_allow_plain_http = false;
service::ServiceRuntime* g_tick_during_download = nullptr;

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
    assert(std::strcmp(request->expected_sha256_hex, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef") == 0);
    assert(out_result != nullptr);

    std::memset(g_last_url, 0, sizeof(g_last_url));
    std::memset(g_last_expected_version, 0, sizeof(g_last_expected_version));
    std::memset(g_last_expected_project, 0, sizeof(g_last_expected_project));
    std::strncpy(g_last_url, request->url, sizeof(g_last_url) - 1U);
    if (request->expected_version != nullptr) {
        std::strncpy(g_last_expected_version, request->expected_version, sizeof(g_last_expected_version) - 1U);
    }
    if (request->expected_project_name != nullptr) {
        std::strncpy(g_last_expected_project, request->expected_project_name, sizeof(g_last_expected_project) - 1U);
    }
    g_last_timeout_ms = request->timeout_ms;
    g_last_allow_plain_http = request->allow_plain_http;

    std::memset(out_result, 0, sizeof(*out_result));
    out_result->status = g_next_status;
    out_result->bytes_read = 1024U;
    out_result->image_size = 2048U;
    out_result->image_size_known = true;
    out_result->last_esp_err = 0x9001U;
    out_result->last_tls_error = 0x8006U;
    out_result->esp_tls_error_code = 0x7100;
    out_result->esp_tls_flags = 0;
    out_result->socket_errno = 11;
    out_result->http_status_code = 200;
    out_result->failure_stage = 3U;
    std::strncpy(out_result->discovered_version, "2.0.1", sizeof(out_result->discovered_version) - 1U);
    if (progress_cb != nullptr) {
        progress_cb(512U, 2048U, true, user_ctx);
        progress_cb(1024U, 2048U, true, user_ctx);
    }

    if (g_tick_during_download != nullptr) {
        // The runtime task goes on while the update worker downloads.
        for (uint32_t now_ms = 1000U; now_ms <= 40000U; now_ms += 1000U) {
            (void)g_tick_during_download->tick(now_ms);
        }
        assert(!g_tick_during_download->zigbee_started());
    }

    out_result->reboot_required = (g_next_status == HAL_OTA_HTTPS_STATUS_OK);
    return g_next_status == HAL_OTA_HTTPS_STATUS_OK ? 0 : -1;
}

service::OtaStartRequest make_request(uint32_t request_id, const char* url, const char* version) {
    service::OtaStartRequest request{};
    request.request_id = request_id;
    std::strncpy(request.manifest.url.data(), url, request.manifest.url.size() - 1U);
    if (version != nullptr) {
        std::strncpy(request.manifest.version.data(), version, request.manifest.version.size() - 1U);
    }
    std::strncpy(request.manifest.sha256.data(), "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", request.manifest.sha256.size() - 1U);
    std::strncpy(request.manifest.signature_algo.data(), "ecdsa-p256-sha256", request.manifest.signature_algo.size() - 1U);
    std::strncpy(request.manifest.signature_key_id.data(), "ota-release-v1", request.manifest.signature_key_id.size() - 1U);
    std::strncpy(request.manifest.signature.data(), "900d", request.manifest.signature.size() - 1U);
    return request;
}

hal_wifi_mode_t wifi_mode() {
    hal_wifi_mode_t mode = HAL_WIFI_MODE_NULL;
    assert(hal_wifi_get_mode(&mode) == HAL_WIFI_STATUS_OK);
    return mode;
}

// An update needs the memory of the provisioning AP, but must not cut off a
// client or the only way into an offline gateway.
void test_update_closes_unused_provisioning_ap() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    g_next_status = HAL_OTA_HTTPS_STATUS_DOWNLOAD_FAILED;
    uint32_t request_id = 60U;
    const auto update = [&] {
        service::OtaResult result{};
        ++request_id;
        assert(runtime.post_ota_start(make_request(request_id, "https://updates.local/x.bin", "2.0.1")) ==
               service::OtaSubmitStatus::kAccepted);
        (void)runtime.process_pending();
        assert(runtime.take_ota_result(request_id, &result));
    };

    assert(runtime.start_provisioning_ap("setup", "password"));
    update();
    assert(wifi_mode() == HAL_WIFI_MODE_AP);

    hal_wifi_simulate_network_up();
    (void)runtime.process_pending();
    assert(runtime.state().network_connected);
    hal_wifi_simulate_ap_client_count(1U);
    update();
    assert(wifi_mode() == HAL_WIFI_MODE_AP);

    hal_wifi_simulate_ap_client_count(0U);
    update();
    assert(wifi_mode() == HAL_WIFI_MODE_STA);
}

// The memory of the closed AP is for the update, so Zigbee starts afterwards.
void test_zigbee_waits_for_update() {
    assert(hal_nvs_init() == HAL_NVS_STATUS_OK);
    assert(hal_nvs_set_str("wifi_ssid", "Home_AP") == HAL_NVS_STATUS_OK);
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    assert(runtime.initialize_hal_adapter());
    assert(runtime.autoconnect_from_saved_credentials() ==
           service::ServiceRuntime::BootAutoconnectResult::kConnectStarted);
    (void)runtime.process_pending();
    assert(runtime.state().network_connected);
    assert(runtime.start_provisioning_ap("setup", "password"));
    assert(!runtime.ensure_zigbee_started());

    g_next_status = HAL_OTA_HTTPS_STATUS_DOWNLOAD_FAILED;
    g_tick_during_download = &runtime;
    assert(runtime.post_ota_start(make_request(70U, "https://updates.local/x.bin", "2.0.1")) ==
           service::OtaSubmitStatus::kAccepted);
    (void)runtime.process_pending();
    g_tick_during_download = nullptr;
    assert(wifi_mode() == HAL_WIFI_MODE_STA);

    (void)runtime.tick(60000U);
    assert(runtime.zigbee_started());
}

}  // namespace

int main() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);

    service::OtaApiSnapshot snapshot{};
    assert(runtime.build_ota_api_snapshot(&snapshot));
    assert(std::strcmp(snapshot.current_version.data(), "host-test") == 0);
    assert(snapshot.stage == service::OtaStage::kIdle);
    assert(snapshot.debug_request_id == 0U);

    const service::OtaStartRequest first_request =
        make_request(41U, "https://updates.local/gateway-v2.bin", "2.0.1");
    assert(runtime.post_ota_start(first_request) == service::OtaSubmitStatus::kAccepted);
    assert(runtime.get_ota_poll_status(first_request.request_id) == service::OtaPollStatus::kQueued);
    assert(runtime.post_ota_start(make_request(42U, "https://updates.local/other.bin", "2.0.2")) ==
           service::OtaSubmitStatus::kBusy);

    assert(runtime.process_pending() == 0U);
    assert(std::strcmp(g_last_url, first_request.manifest.url.data()) == 0);
    assert(std::strcmp(g_last_expected_version, "2.0.1") == 0);
    assert(std::strcmp(g_last_expected_project, common::kProjectName) == 0);
    assert(g_last_timeout_ms == 15000U);
    assert(!g_last_allow_plain_http);
    assert(runtime.get_ota_poll_status(first_request.request_id) == service::OtaPollStatus::kReady);

    assert(runtime.build_ota_api_snapshot(&snapshot));
    assert(snapshot.stage == service::OtaStage::kSwitchPending);
    assert(!snapshot.busy);
    assert(snapshot.downloaded_bytes == 1024U);
    assert(snapshot.image_size == 2048U);
    assert(snapshot.debug_request_id == first_request.request_id);
    assert(std::strcmp(snapshot.target_version.data(), "2.0.1") == 0);

    service::OtaResult result{};
    assert(runtime.take_ota_result(first_request.request_id, &result));
    assert(result.status == service::OtaOperationStatus::kOk);
    assert(result.reboot_required);
    assert(result.image_size_known);
    assert(result.transport_last_esp_err == 0x9001U);
    assert(std::strcmp(result.target_version.data(), "2.0.1") == 0);
    assert(runtime.get_ota_poll_status(first_request.request_id) == service::OtaPollStatus::kNotReady);

    g_next_status = HAL_OTA_HTTPS_STATUS_DOWNLOAD_FAILED;
    const service::OtaStartRequest failed_request =
        make_request(43U, "https://updates.local/gateway-v3.bin", "");
    assert(runtime.post_ota_start(failed_request) == service::OtaSubmitStatus::kAccepted);
    assert(runtime.process_pending() == 0U);
    assert(runtime.take_ota_result(failed_request.request_id, &result));
    assert(result.status == service::OtaOperationStatus::kDownloadFailed);
    assert(result.transport_tls_error_code == 0x7100);
    assert(result.transport_socket_errno == 11);
    assert(std::strcmp(result.target_version.data(), "2.0.1") == 0);

    assert(runtime.build_ota_api_snapshot(&snapshot));
    assert(snapshot.stage == service::OtaStage::kFailed);
    assert(snapshot.last_error == service::OtaOperationStatus::kDownloadFailed);
    assert(snapshot.transport_failure_stage == 3U);
    assert(std::strcmp(snapshot.target_version.data(), "2.0.1") == 0);

    test_update_closes_unused_provisioning_ap();
    test_zigbee_waits_for_update();
    return 0;
}
