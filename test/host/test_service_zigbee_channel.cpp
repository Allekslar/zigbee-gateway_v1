/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdint>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "hal_nvs.h"
#include "hal_zigbee.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"
#include "service_runtime_test_access.hpp"

namespace {

struct Gateway {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime{registry, effect_executor};
    uint32_t now_ms{0};

    Gateway() {
        assert(runtime.initialize_hal_adapter());
        assert(runtime.ensure_zigbee_started());
        now_ms = service::ServiceRuntimeTestAccess::monotonic_now_ms(runtime);
    }

    void after(uint32_t ms) {
        now_ms += ms;
        runtime.tick(now_ms);
    }

    void choose(uint8_t channel) {
        service::ConfigWriteRequest request{};
        request.set_zigbee_channel = true;
        request.zigbee_channel = channel;
        assert(runtime.post_config_write(request));
        runtime.process_pending();
    }

    service::ConfigApiSnapshot config() {
        service::ConfigApiSnapshot snapshot{};
        assert(runtime.build_config_api_snapshot(&snapshot));
        return snapshot;
    }
};

unsigned changes(uint8_t* channel = nullptr) {
    return hal_zigbee_test_channel_changes(channel);
}

}  // namespace

int main() {
    assert(hal_nvs_init() == HAL_NVS_STATUS_OK);
    assert(hal_nvs_set_str("wifi_ssid", "Saved_AP") == HAL_NVS_STATUS_OK);
    assert(hal_nvs_set_str("wifi_password", "saved-pass") == HAL_NVS_STATUS_OK);
    hal_zigbee_simulate_network_formed(true);
    hal_zigbee_simulate_channel(20U);
    uint8_t asked = 0U;

    {
        // Nobody chose a channel: the network stays, wherever it is.
        static Gateway gateway;  // stays: the storage keeps calling it
        assert(hal_zigbee_test_primary_channel_mask() == (1UL << 13));
        gateway.after(60000U);
        assert(changes() == 0U);
        assert(gateway.config().zigbee_channel == 20U);
        assert(gateway.config().zigbee_channel_chosen == 0U);

        gateway.choose(25U);
        gateway.after(1000U);
        assert(changes(&asked) == 1U && asked == 25U);
        assert(gateway.config().zigbee_channel == 20U);
        assert(gateway.config().zigbee_channel_chosen == 25U);

        // Not asked again while the move is under way, also not for another channel.
        gateway.after(5000U);
        gateway.choose(15U);
        gateway.after(5000U);
        assert(changes() == 1U);

        hal_zigbee_simulate_channel(25U);
        gateway.after(1000U);
        assert(changes(&asked) == 2U && asked == 15U);
        hal_zigbee_simulate_channel(15U);
        gateway.after(1000U);
        gateway.after(60000U);
        assert(changes() == 2U);
        assert(gateway.config().zigbee_channel == 15U);

        // The move did not work: once more after half a minute.
        gateway.choose(25U);
        gateway.after(1000U);
        assert(changes() == 3U);
        gateway.after(29000U);
        assert(changes() == 3U);
        gateway.after(2000U);
        assert(changes() == 4U);

        // "Add a device" during a move waits for its end, also if it failed.
        const unsigned opened = hal_zigbee_test_open_requests();
        assert(gateway.runtime.post_open_join_window(1U, 60U));
        gateway.runtime.process_pending();
        gateway.after(1000U);
        assert(hal_zigbee_test_open_requests() == opened);
        gateway.after(31000U);
        hal_zigbee_simulate_join_window(60U);  // the board reports it as soon as it is opened
        gateway.after(1000U);
        assert(hal_zigbee_test_open_requests() == opened + 1U);
        // And no move starts while the window is open.
        const unsigned before = changes();
        gateway.after(1000U);
        gateway.after(40000U);
        assert(changes() == before);
        hal_zigbee_simulate_join_window(0U);
        gateway.after(1000U);
        assert(changes() == before + 1U);
        assert(before == 4U);

        // The usual case: the move ends after a few seconds.
        assert(gateway.runtime.post_open_join_window(1U, 60U));
        gateway.runtime.process_pending();
        gateway.after(1000U);
        assert(hal_zigbee_test_open_requests() == opened + 1U);
        // The page must not take the search for finished before it began.
        uint16_t seconds_left = 0U;
        assert(gateway.runtime.get_join_window_status(&seconds_left) && seconds_left == 60U);
        // A device that comes back during the move does not end the waiting.
        const uint8_t known[8] = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U};
        hal_zigbee_simulate_device_joined_with_identity(0x1234U, known);
        gateway.runtime.process_pending();
        gateway.after(1000U);
        assert(gateway.runtime.get_join_window_status(&seconds_left) && seconds_left == 60U);
        hal_zigbee_simulate_channel(25U);
        gateway.after(1000U);
        gateway.after(1000U);
        assert(hal_zigbee_test_open_requests() == opened + 2U);
    }

    {
        // After a restart the stack came back on the old channel.
        hal_zigbee_simulate_channel(13U);
        static Gateway gateway;  // stays: the storage keeps calling it
        assert(hal_zigbee_test_primary_channel_mask() == (1UL << 25));
        gateway.after(1000U);
        assert(changes(&asked) == 6U && asked == 25U);
        hal_zigbee_simulate_channel(25U);
        gateway.after(1000U);

        // No network yet: nothing to move.
        hal_zigbee_simulate_network_formed(false);
        assert(hal_zigbee_change_channel(20U) == HAL_ZIGBEE_STATUS_NETWORK_NOT_FORMED);
        hal_zigbee_simulate_network_formed(true);
        assert(hal_zigbee_change_channel(10U) == HAL_ZIGBEE_STATUS_INVALID_ARG);
        assert(hal_zigbee_change_channel(27U) == HAL_ZIGBEE_STATUS_INVALID_ARG);
        assert(changes() == 6U);
    }

    {
        // A damaged value counts as no choice.
        assert(hal_nvs_set_u32("cfg_zb_channel", 99U) == HAL_NVS_STATUS_OK);
        static Gateway gateway;  // stays: the storage keeps calling it
        assert(hal_zigbee_test_primary_channel_mask() == (1UL << 13));
        gateway.after(60000U);
        assert(changes() == 6U);
        assert(gateway.config().zigbee_channel_chosen == 0U);
    }
    return 0;
}
