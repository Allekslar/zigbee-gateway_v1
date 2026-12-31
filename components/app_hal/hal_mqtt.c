/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "hal_mqtt.h"

#ifdef ESP_PLATFORM
#include "sdkconfig.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_tls_errors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt_client.h"

#include "log_tags.h"
#endif

#define HAL_MQTT_URI_MAX_LEN 128U
#define HAL_MQTT_CLIENT_ID_MAX_LEN 64U
#define HAL_MQTT_USERNAME_MAX_LEN 64U
#define HAL_MQTT_PASSWORD_MAX_LEN 64U
#define HAL_MQTT_WILL_TOPIC_MAX_LEN 64U

typedef struct {
    hal_mqtt_callbacks_t callbacks;
    void* context;
    bool initialized;
    bool started;
    bool connected;
    volatile bool paused;
#ifdef ESP_PLATFORM
    esp_mqtt_client_handle_t client;
    esp_event_handler_instance_t event_handle;
#endif
    bool auto_reconnect;
    uint16_t keepalive_sec;
    uint32_t network_timeout_ms;
    uint32_t reconnect_timeout_ms;
    char broker_uri[HAL_MQTT_URI_MAX_LEN];
    char client_id[HAL_MQTT_CLIENT_ID_MAX_LEN];
    char username[HAL_MQTT_USERNAME_MAX_LEN];
    char password[HAL_MQTT_PASSWORD_MAX_LEN];
    char will_topic[HAL_MQTT_WILL_TOPIC_MAX_LEN];
    char will_payload[HAL_MQTT_WILL_PAYLOAD_MAX_LEN];
} hal_mqtt_state_t;

static hal_mqtt_state_t g_hal_mqtt = {0};

static void hal_mqtt_reset_runtime_flags(void);

#ifdef ESP_PLATFORM
static const char* kTag = LOG_TAG_HAL_MQTT;

// QoS 1 messages are copied to the heap until acknowledged; without a limit a
// slow or vanished broker lets a publication burst exhaust memory.
#define HAL_MQTT_OUTBOX_LIMIT_BYTES (12U * 1024U)

// Keeps the client alive while another task uses it, and serializes creation
// and destruction. Must NOT be taken on the MQTT event task (subscribe,
// callbacks): destroying the client waits for that task to finish.
static StaticSemaphore_t s_client_lock_storage;
static SemaphoreHandle_t s_client_lock = NULL;

// First called from the bridge's start(), before any other user exists.
static void hal_mqtt_client_lock(void) {
    if (s_client_lock == NULL) {
        s_client_lock = xSemaphoreCreateMutexStatic(&s_client_lock_storage);
    }
    (void)xSemaphoreTake(s_client_lock, portMAX_DELAY);
}

static void hal_mqtt_client_unlock(void) {
    (void)xSemaphoreGive(s_client_lock);
}

static void hal_mqtt_event_handler(void* handler_args, esp_event_base_t base, int32_t event_id, void* event_data);

static const char* hal_mqtt_configured_uri(void) {
    return g_hal_mqtt.broker_uri[0] != '\0' ? g_hal_mqtt.broker_uri : "<empty>";
}

static const char* hal_mqtt_username_present(void) {
    return g_hal_mqtt.username[0] != '\0' ? "yes" : "no";
}

static hal_mqtt_status_t hal_mqtt_create_client_from_state(void) {
    esp_mqtt_client_config_t client_config = {};
    client_config.broker.address.uri = g_hal_mqtt.broker_uri;
    client_config.credentials.client_id = g_hal_mqtt.client_id;
    if (g_hal_mqtt.username[0] != '\0') {
        client_config.credentials.username = g_hal_mqtt.username;
    }
    if (g_hal_mqtt.password[0] != '\0') {
        client_config.credentials.authentication.password = g_hal_mqtt.password;
    }
    if (g_hal_mqtt.will_topic[0] != '\0') {
        client_config.session.last_will.topic = g_hal_mqtt.will_topic;
        client_config.session.last_will.msg = g_hal_mqtt.will_payload;
        client_config.session.last_will.qos = 1;
        client_config.session.last_will.retain = 1;
    }
    client_config.session.keepalive = g_hal_mqtt.keepalive_sec;
    client_config.network.timeout_ms = g_hal_mqtt.network_timeout_ms;
    client_config.network.reconnect_timeout_ms = g_hal_mqtt.reconnect_timeout_ms;
    client_config.network.disable_auto_reconnect = !g_hal_mqtt.auto_reconnect;
    client_config.outbox.limit = HAL_MQTT_OUTBOX_LIMIT_BYTES;

    ESP_LOGI(
        kTag,
        "Initializing MQTT transport uri=%s client_id=%s keepalive_sec=%d timeout_ms=%d reconnect_backoff_ms=%d username_present=%s",
        hal_mqtt_configured_uri(),
        g_hal_mqtt.client_id,
        g_hal_mqtt.keepalive_sec,
        g_hal_mqtt.network_timeout_ms,
        g_hal_mqtt.reconnect_timeout_ms,
        hal_mqtt_username_present());

    g_hal_mqtt.client = esp_mqtt_client_init(&client_config);
    if (g_hal_mqtt.client == NULL) {
        ESP_LOGE(kTag, "MQTT client init failed uri=%s", hal_mqtt_configured_uri());
        return HAL_MQTT_STATUS_FAILED;
    }

    esp_err_t err = esp_mqtt_client_register_event(
        g_hal_mqtt.client,
        MQTT_EVENT_ANY,
        &hal_mqtt_event_handler,
        NULL);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "MQTT event registration failed uri=%s err=0x%x", hal_mqtt_configured_uri(), (unsigned int)err);
        esp_mqtt_client_destroy(g_hal_mqtt.client);
        g_hal_mqtt.client = NULL;
        return HAL_MQTT_STATUS_FAILED;
    }

    g_hal_mqtt.initialized = true;
    hal_mqtt_reset_runtime_flags();
    ESP_LOGI(kTag, "MQTT transport initialized uri=%s", hal_mqtt_configured_uri());
    return HAL_MQTT_STATUS_OK;
}
#endif

static void hal_mqtt_reset_runtime_flags(void) {
    g_hal_mqtt.started = false;
    g_hal_mqtt.connected = false;
}

static void hal_mqtt_dispatch_connected(void) {
    if (g_hal_mqtt.callbacks.on_connected != NULL) {
        g_hal_mqtt.callbacks.on_connected(g_hal_mqtt.context);
    }
}

static void hal_mqtt_dispatch_disconnected(void) {
    if (g_hal_mqtt.callbacks.on_disconnected != NULL) {
        g_hal_mqtt.callbacks.on_disconnected(g_hal_mqtt.context);
    }
}

static void hal_mqtt_dispatch_message_common(
    const char* topic,
    size_t topic_len,
    const uint8_t* payload,
    size_t payload_len) {
    if (g_hal_mqtt.callbacks.on_message != NULL) {
        g_hal_mqtt.callbacks.on_message(g_hal_mqtt.context, topic, topic_len, payload, payload_len);
    }
}

static bool hal_mqtt_copy_config_string(char* out, size_t out_size, const char* value) {
    if (out == NULL || out_size == 0U) {
        return false;
    }

    if (value == NULL) {
        out[0] = '\0';
        return true;
    }

    const size_t len = strnlen(value, out_size);
    if (len >= out_size) {
        return false;
    }
    memcpy(out, value, len);
    out[len] = '\0';
    return true;
}

static hal_mqtt_status_t hal_mqtt_apply_config(const hal_mqtt_config_t* config) {
    if (config == NULL || config->broker_uri == NULL || config->client_id == NULL ||
        config->broker_uri[0] == '\0' || config->client_id[0] == '\0' ||
        config->keepalive_sec == 0U || config->network_timeout_ms == 0U ||
        config->reconnect_timeout_ms == 0U) {
        return HAL_MQTT_STATUS_INVALID_ARG;
    }

    if (!hal_mqtt_copy_config_string(g_hal_mqtt.broker_uri, sizeof(g_hal_mqtt.broker_uri), config->broker_uri) ||
        !hal_mqtt_copy_config_string(g_hal_mqtt.client_id, sizeof(g_hal_mqtt.client_id), config->client_id) ||
        !hal_mqtt_copy_config_string(g_hal_mqtt.username, sizeof(g_hal_mqtt.username), config->username) ||
        !hal_mqtt_copy_config_string(g_hal_mqtt.password, sizeof(g_hal_mqtt.password), config->password) ||
        !hal_mqtt_copy_config_string(g_hal_mqtt.will_topic, sizeof(g_hal_mqtt.will_topic), config->will_topic) ||
        !hal_mqtt_copy_config_string(
            g_hal_mqtt.will_payload, sizeof(g_hal_mqtt.will_payload), config->will_payload)) {
        return HAL_MQTT_STATUS_INVALID_ARG;
    }

    g_hal_mqtt.keepalive_sec = config->keepalive_sec;
    g_hal_mqtt.network_timeout_ms = config->network_timeout_ms;
    g_hal_mqtt.reconnect_timeout_ms = config->reconnect_timeout_ms;
    g_hal_mqtt.auto_reconnect = config->auto_reconnect;
    return HAL_MQTT_STATUS_OK;
}

#ifdef ESP_PLATFORM
static void hal_mqtt_dispatch_message(const esp_mqtt_event_handle_t event) {
    if (event == NULL) {
        return;
    }

    if (event->topic == NULL || event->topic_len <= 0 || event->data == NULL || event->data_len < 0) {
        return;
    }

    hal_mqtt_dispatch_message_common(
        event->topic,
        (size_t)event->topic_len,
        (const uint8_t*)event->data,
        (size_t)event->data_len);
}

static void hal_mqtt_event_handler(void* handler_args, esp_event_base_t base, int32_t event_id, void* event_data) {
    (void)handler_args;
    (void)base;

    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            g_hal_mqtt.connected = true;
            ESP_LOGI(kTag, "MQTT connected uri=%s", hal_mqtt_configured_uri());
            hal_mqtt_dispatch_connected();
            break;
        case MQTT_EVENT_DISCONNECTED:
            if (g_hal_mqtt.connected) {
                ESP_LOGW(
                    kTag,
                    "MQTT session dropped after established connection uri=%s keepalive_sec=%d",
                    hal_mqtt_configured_uri(),
                    g_hal_mqtt.keepalive_sec);
            }
            g_hal_mqtt.connected = false;
            ESP_LOGW(kTag, "MQTT disconnected uri=%s", hal_mqtt_configured_uri());
            hal_mqtt_dispatch_disconnected();
            break;
        case MQTT_EVENT_DATA:
            hal_mqtt_dispatch_message(event);
            break;
        case MQTT_EVENT_ERROR:
            g_hal_mqtt.connected = false;
            if (event != NULL && event->error_handle != NULL) {
                const unsigned int last_esp_err = (unsigned int)event->error_handle->esp_tls_last_esp_err;
                const unsigned int stack_err = (unsigned int)event->error_handle->esp_tls_stack_err;
                const int sock_errno = event->error_handle->esp_transport_sock_errno;
                if (event->error_handle->esp_tls_last_esp_err == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT) {
                    ESP_LOGW(
                        kTag,
                        "MQTT broker connect timeout uri=%s timeout_ms=%d reconnect_backoff_ms=%d esp_tls_stack_err=0x%x",
                        hal_mqtt_configured_uri(),
                        g_hal_mqtt.network_timeout_ms,
                        g_hal_mqtt.reconnect_timeout_ms,
                        stack_err);
                } else if (last_esp_err == 0U && sock_errno == 11) {
                    ESP_LOGW(
                        kTag,
                        "MQTT transport write stalled uri=%s reconnect_backoff_ms=%d transport_sock_errno=%d",
                        hal_mqtt_configured_uri(),
                        g_hal_mqtt.reconnect_timeout_ms,
                        sock_errno);
                } else {
                    ESP_LOGE(
                        kTag,
                        "MQTT error uri=%s error_type=%d esp_tls_last_esp_err=0x%x esp_tls_stack_err=0x%x transport_sock_errno=%d",
                        hal_mqtt_configured_uri(),
                        (int)event->error_handle->error_type,
                        last_esp_err,
                        stack_err,
                        sock_errno);
                }
            } else {
                ESP_LOGE(kTag, "MQTT error uri=%s", hal_mqtt_configured_uri());
            }
            break;
        default:
            break;
    }
}

static bool hal_mqtt_transport_enabled(void) {
#ifdef CONFIG_ZGW_MQTT_TRANSPORT_ENABLED
    return true;
#else
    return false;
#endif
}
#endif

static hal_mqtt_status_t hal_mqtt_copy_broker_endpoint_summary(char* out, size_t out_size) {
    if (out == NULL || out_size == 0U) {
        return HAL_MQTT_STATUS_INVALID_ARG;
    }

    const size_t uri_len = strnlen(g_hal_mqtt.broker_uri, out_size);
    if (uri_len >= out_size) {
        return HAL_MQTT_STATUS_INVALID_ARG;
    }

    memcpy(out, g_hal_mqtt.broker_uri, uri_len);
    out[uri_len] = '\0';
    return HAL_MQTT_STATUS_OK;
}

hal_mqtt_status_t hal_mqtt_init(const hal_mqtt_config_t* config) {
#ifdef ESP_PLATFORM
    if (!hal_mqtt_transport_enabled()) {
        ESP_LOGI(kTag, "MQTT transport disabled");
        return HAL_MQTT_STATUS_DISABLED;
    }

    hal_mqtt_client_lock();
    hal_mqtt_status_t status = g_hal_mqtt.paused ? HAL_MQTT_STATUS_FAILED : hal_mqtt_apply_config(config);
    if (status == HAL_MQTT_STATUS_OK && !g_hal_mqtt.initialized) {
        status = hal_mqtt_create_client_from_state();
    }
    hal_mqtt_client_unlock();
    return status;
#else
    const hal_mqtt_status_t config_status = hal_mqtt_apply_config(config);
    if (config_status != HAL_MQTT_STATUS_OK) {
        return config_status;
    }
    g_hal_mqtt.initialized = true;
    return HAL_MQTT_STATUS_OK;
#endif
}

hal_mqtt_status_t hal_mqtt_register_callbacks(const hal_mqtt_callbacks_t* callbacks, void* context) {
    if (callbacks == NULL) {
        return HAL_MQTT_STATUS_INVALID_ARG;
    }

    g_hal_mqtt.callbacks = *callbacks;
    g_hal_mqtt.context = context;
    return HAL_MQTT_STATUS_OK;
}

hal_mqtt_status_t hal_mqtt_start(void) {
#ifdef ESP_PLATFORM
    if (!hal_mqtt_transport_enabled()) {
        ESP_LOGI(kTag, "MQTT start skipped because transport is disabled uri=%s", hal_mqtt_configured_uri());
        return HAL_MQTT_STATUS_DISABLED;
    }
    hal_mqtt_status_t status = HAL_MQTT_STATUS_OK;
    hal_mqtt_client_lock();
    if (g_hal_mqtt.client == NULL) {
        status = HAL_MQTT_STATUS_NOT_INITIALIZED;
    } else if (!g_hal_mqtt.started) {
        ESP_LOGI(kTag, "Starting MQTT transport uri=%s", hal_mqtt_configured_uri());
        if (esp_mqtt_client_start(g_hal_mqtt.client) == ESP_OK) {
            g_hal_mqtt.started = true;
        } else {
            ESP_LOGE(kTag, "MQTT start failed uri=%s", hal_mqtt_configured_uri());
            status = HAL_MQTT_STATUS_FAILED;
        }
    }
    hal_mqtt_client_unlock();
    return status;
#else
    if (!g_hal_mqtt.initialized) {
        return HAL_MQTT_STATUS_NOT_INITIALIZED;
    }
    g_hal_mqtt.started = true;
    g_hal_mqtt.connected = true;
    hal_mqtt_dispatch_connected();
    return HAL_MQTT_STATUS_OK;
#endif
}

#ifdef ESP_PLATFORM
// Destroying also stops a running client. A client whose task already exited by
// itself cannot be "stopped", so stop is deliberately not a precondition.
static hal_mqtt_status_t hal_mqtt_destroy_client_locked(void) {
    if (g_hal_mqtt.client != NULL) {
        // A broker drops the will of a client that says goodbye. QoS 0: sent at once.
        if (g_hal_mqtt.connected && g_hal_mqtt.will_topic[0] != '\0') {
            (void)esp_mqtt_client_publish(g_hal_mqtt.client, g_hal_mqtt.will_topic, g_hal_mqtt.will_payload, 0, 0, 1);
        }
        if (esp_mqtt_client_destroy(g_hal_mqtt.client) != ESP_OK) {
            return HAL_MQTT_STATUS_FAILED;
        }
        g_hal_mqtt.client = NULL;
        ESP_LOGI(kTag, "MQTT transport resources released uri=%s", hal_mqtt_configured_uri());
    }
    g_hal_mqtt.initialized = false;
    hal_mqtt_reset_runtime_flags();
    return HAL_MQTT_STATUS_OK;
}
#endif

hal_mqtt_status_t hal_mqtt_release_resources(void) {
#ifdef ESP_PLATFORM
    if (!hal_mqtt_transport_enabled()) {
        return HAL_MQTT_STATUS_DISABLED;
    }
    hal_mqtt_client_lock();
    const hal_mqtt_status_t status = hal_mqtt_destroy_client_locked();
    hal_mqtt_client_unlock();
    return status;
#else
    g_hal_mqtt.initialized = false;
    hal_mqtt_reset_runtime_flags();
    return HAL_MQTT_STATUS_OK;
#endif
}

void hal_mqtt_pause(void) {
#ifdef ESP_PLATFORM
    if (!hal_mqtt_transport_enabled()) {
        return;
    }
    hal_mqtt_client_lock();
    g_hal_mqtt.paused = true;
    (void)hal_mqtt_destroy_client_locked();
    hal_mqtt_client_unlock();
#else
    g_hal_mqtt.paused = true;
#endif
    // esp-mqtt reports no event for a local stop.
    hal_mqtt_dispatch_disconnected();
}

void hal_mqtt_resume(void) {
    g_hal_mqtt.paused = false;
}

bool hal_mqtt_is_paused(void) {
    return g_hal_mqtt.paused;
}

bool hal_mqtt_is_connected(void) {
    return g_hal_mqtt.connected;
}

bool hal_mqtt_is_enabled(void) {
#ifdef ESP_PLATFORM
    return hal_mqtt_transport_enabled();
#else
    return true;
#endif
}

hal_mqtt_status_t hal_mqtt_get_broker_endpoint_summary(char* out, size_t out_size) {
    return hal_mqtt_copy_broker_endpoint_summary(out, out_size);
}

hal_mqtt_status_t hal_mqtt_publish(const char* topic, const char* payload, bool retain, int qos) {
    if (topic == NULL || payload == NULL || qos < 0 || qos > 2) {
        return HAL_MQTT_STATUS_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
    if (!hal_mqtt_transport_enabled()) {
        return HAL_MQTT_STATUS_DISABLED;
    }
    hal_mqtt_status_t status = HAL_MQTT_STATUS_NOT_INITIALIZED;
    hal_mqtt_client_lock();
    if (g_hal_mqtt.client != NULL) {
        const int message_id = esp_mqtt_client_publish(g_hal_mqtt.client, topic, payload, 0, qos, retain ? 1 : 0);
        status = (message_id >= 0) ? HAL_MQTT_STATUS_OK : HAL_MQTT_STATUS_FAILED;
    }
    hal_mqtt_client_unlock();
    return status;
#else
    (void)retain;
    return HAL_MQTT_STATUS_OK;
#endif
}

hal_mqtt_status_t hal_mqtt_subscribe(const char* topic_filter, int qos) {
    if (topic_filter == NULL || topic_filter[0] == '\0' || qos < 0 || qos > 2) {
        return HAL_MQTT_STATUS_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
    if (!hal_mqtt_transport_enabled()) {
        return HAL_MQTT_STATUS_DISABLED;
    }
    if (!g_hal_mqtt.initialized || g_hal_mqtt.client == NULL) {
        return HAL_MQTT_STATUS_NOT_INITIALIZED;
    }

    const int message_id = esp_mqtt_client_subscribe(g_hal_mqtt.client, topic_filter, qos);
    return (message_id >= 0) ? HAL_MQTT_STATUS_OK : HAL_MQTT_STATUS_FAILED;
#else
    return HAL_MQTT_STATUS_OK;
#endif
}
