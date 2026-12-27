/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "core_registry.hpp"
#include "device_name_store.hpp"
#include "effect_executor.hpp"
#include "hal_nvs.h"
#include "hal_zigbee_test.h"
#include "service_runtime.hpp"
#include "utf8.hpp"

namespace {

using service::DeviceNameResult;
using service::DeviceNameStore;

const core::CoreState kNoDevices{};

core::DeviceId make_id(unsigned number) {
    char hex[17]{};
    (void)std::snprintf(hex, sizeof(hex), "00124b00%08x", number);
    core::DeviceId id{};
    assert(core::DeviceId::parse(hex, 16, &id));
    return id;
}

std::string name_of(const DeviceNameStore& store, unsigned number) {
    char name[service::kDeviceNameMaxBytes + 1U] = "old";
    const bool found = store.get(make_id(number), name, sizeof(name));
    assert(found == (name[0] != '\0'));
    return name;
}

void clear_storage() {
    (void)hal_nvs_erase_key("dname_use");
}

std::string repeat(const char* text, int count) {
    std::string result;
    for (int i = 0; i < count; ++i) {
        result += text;
    }
    return result;
}

void test_names_survive_a_restart() {
    clear_storage();
    DeviceNameStore store;
    store.load();
    assert(store.set(make_id(1), "Кухня \"біля вікна\"", kNoDevices) == DeviceNameResult::kSaved);
    assert(store.set(make_id(2), "  Bedroom ", kNoDevices) == DeviceNameResult::kSaved);
    assert(store.set(make_id(1), "Кухня", kNoDevices) == DeviceNameResult::kSaved);
    assert(name_of(store, 2) == "Bedroom");
    assert(name_of(store, 3).empty());

    DeviceNameStore restarted;
    restarted.load();
    assert(name_of(restarted, 1) == "Кухня");
    assert(name_of(restarted, 2) == "Bedroom");

    assert(restarted.set(make_id(1), "   ", kNoDevices) == DeviceNameResult::kSaved);
    assert(restarted.set(make_id(9), "", kNoDevices) == DeviceNameResult::kSaved);
    DeviceNameStore again;
    again.load();
    assert(name_of(again, 1).empty());
    assert(name_of(again, 2) == "Bedroom");
    char record[100]{};
    assert(hal_nvs_get_str("dname_n00", record, sizeof(record)) == HAL_NVS_STATUS_NOT_FOUND);
}

void test_limits_and_bad_text() {
    clear_storage();
    DeviceNameStore store;
    store.load();
    const auto set = [&store](const std::string& name) { return store.set(make_id(1), name.c_str(), kNoDevices); };
    assert(set(repeat("ї", 32)) == DeviceNameResult::kSaved);
    assert(name_of(store, 1) == repeat("ї", 32));
    assert(set(repeat("a", 33)) == DeviceNameResult::kTooLong);
    assert(set(repeat("ї", 33)) == DeviceNameResult::kTooLong);
    assert(set(repeat("\xF0\x9F\x92\xA1", 16)) == DeviceNameResult::kSaved);  // 64 bytes
    assert(set(repeat("\xF0\x9F\x92\xA1", 17)) == DeviceNameResult::kTooLong);
    for (const char* bad : {"a\nb", "a\x7F", "\xC2\x85", "\xFF", "\xD0", "\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80"}) {
        assert(set(bad) == DeviceNameResult::kInvalid);
    }
    assert(store.set(make_id(1), nullptr, kNoDevices) == DeviceNameResult::kInvalid);
    assert(store.set(core::DeviceId{}, "a", kNoDevices) == DeviceNameResult::kUnknownDevice);
    assert(name_of(store, 1) == repeat("\xF0\x9F\x92\xA1", 16));  // a refused name changes nothing

    char small[4] = "old";
    assert(!store.get(make_id(1), small, sizeof(small)) && small[0] == '\0');
}

void test_only_a_removal_by_a_person_erases_the_name() {
    clear_storage();
    DeviceNameStore store;
    store.load();
    assert(store.set(make_id(1), "Lamp", kNoDevices) == DeviceNameResult::kSaved);
    store.on_device_left(make_id(1));
    assert(name_of(store, 1) == "Lamp");

    // The removal did not happen, and the device joined again.
    store.expect_removal(make_id(1));
    store.on_device_joined(make_id(1));
    store.on_device_left(make_id(1));
    assert(name_of(store, 1) == "Lamp");

    // Named after the request: the user keeps it.
    store.expect_removal(make_id(1));
    assert(store.set(make_id(1), "Lamp", kNoDevices) == DeviceNameResult::kSaved);
    store.on_device_left(make_id(1));
    assert(name_of(store, 1) == "Lamp");

    store.expect_removal(make_id(1));
    store.expect_removal(make_id(7));  // no name: nothing to do
    store.on_device_left(make_id(7));
    store.on_device_left(make_id(1));
    assert(name_of(store, 1).empty());
    DeviceNameStore restarted;
    restarted.load();
    assert(name_of(restarted, 1).empty());
}

void test_a_full_store_forgets_only_devices_that_are_gone() {
    clear_storage();
    DeviceNameStore store;
    store.load();
    static core::CoreState known{};
    for (unsigned i = 0; i < service::kServiceMaxDevices; ++i) {
        known.devices[i].device_id = make_id(100U + i);
        assert(store.set(make_id(100U + i), "x", known) == DeviceNameResult::kSaved);
    }
    assert(store.set(make_id(1), "new", known) == DeviceNameResult::kStorageFailed);
    known.devices[5].device_id = make_id(1);
    assert(store.set(make_id(1), "new", known) == DeviceNameResult::kSaved);
    assert(name_of(store, 105).empty() && name_of(store, 104) == "x");
    DeviceNameStore restarted;
    restarted.load();
    assert(name_of(restarted, 1) == "new" && name_of(restarted, 163) == "x" && name_of(restarted, 105).empty());
}

void test_almost_full_storage_refuses_only_new_names() {
    clear_storage();
    DeviceNameStore store;
    store.load();
    assert(store.set(make_id(1), "one", kNoDevices) == DeviceNameResult::kSaved);
    hal_nvs_test_set_free_entries(100U);
    assert(store.set(make_id(2), "two", kNoDevices) == DeviceNameResult::kStorageFailed);
    assert(name_of(store, 2).empty());
    assert(store.set(make_id(1), "uno", kNoDevices) == DeviceNameResult::kSaved);
    assert(store.set(make_id(1), "", kNoDevices) == DeviceNameResult::kSaved);
    hal_nvs_test_set_free_entries(630U);
    assert(store.set(make_id(2), "two", kNoDevices) == DeviceNameResult::kSaved);
}

void test_damaged_records_are_ignored() {
    clear_storage();
    DeviceNameStore store;
    store.load();
    for (unsigned i = 0; i < 4; ++i) {
        assert(store.set(make_id(i + 1U), "ok", kNoDevices) == DeviceNameResult::kSaved);
    }
    assert(hal_nvs_set_str("dname_n00", "short") == HAL_NVS_STATUS_OK);
    assert(hal_nvs_set_str("dname_n01", "00124b0000000004twice") == HAL_NVS_STATUS_OK);
    assert(hal_nvs_set_str("dname_n02", "00124b0000000003\xFF") == HAL_NVS_STATUS_OK);
    DeviceNameStore restarted;
    restarted.load();
    assert(name_of(restarted, 1).empty() && name_of(restarted, 2).empty() && name_of(restarted, 3).empty());
    assert(name_of(restarted, 4) == "twice");  // the first record of a device counts
}

void test_runtime_keeps_the_name_when_a_device_rejoins() {
    constexpr uint8_t kAddress[8] = {0x00, 0x12, 0x4b, 0x00, 0x01, 0xaa, 0x22, 0x01};
    constexpr uint16_t kNewShortAddr = 0x3302U;
    clear_storage();
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    static service::ServiceRuntime runtime(registry, effect_executor);
    // On the board NVS opens only after the runtime is constructed.
    DeviceNameStore before_restart;
    before_restart.load();
    assert(before_restart.set(make_id(1), "Kept", kNoDevices) == DeviceNameResult::kSaved);
    assert(runtime.initialize_hal_adapter());
    char kept[service::kDeviceNameMaxBytes + 1U]{};
    assert(runtime.get_device_name("00124b0000000001", kept, sizeof(kept)) && std::strcmp(kept, "Kept") == 0);
    hal_zigbee_simulate_device_joined_with_identity(0x2201U, kAddress);
    (void)runtime.process_pending();
    char id[17]{};
    assert(runtime.resolve_device_id_for_short_addr(0x2201U).valid());
    assert(runtime.resolve_device_id_for_short_addr(0x2201U).format(id, 16U));
    char name[service::kDeviceNameMaxBytes + 1U]{};

    assert(runtime.set_device_name(id, "Lamp") == DeviceNameResult::kSaved);
    assert(runtime.set_device_name("00124b00ffffff01", "Lamp") == DeviceNameResult::kUnknownDevice);
    assert(runtime.set_device_name("nonsense", "Lamp") == DeviceNameResult::kUnknownDevice);
    assert(runtime.set_device_name(nullptr, "Lamp") == DeviceNameResult::kUnknownDevice);

    hal_zigbee_simulate_device_left_with_identity(0x2201U, kAddress);
    (void)runtime.process_pending();
    assert(runtime.state().device_count == 0U);
    hal_zigbee_simulate_device_joined_with_identity(kNewShortAddr, kAddress);
    (void)runtime.process_pending();
    assert(runtime.get_device_name(id, name, sizeof(name)) && std::strcmp(name, "Lamp") == 0);

    // Zigbee may not start yet, so this removal is refused. The device then
    // changes its address, which the radio reports as "left" and "joined".
    assert(runtime.post_remove_device(101U, kNewShortAddr, false, 0U));
    (void)runtime.process_pending();
    service::ServiceRuntime::NetworkResult refused{};
    assert(runtime.take_network_result(101U, &refused) && refused.status != service::NetworkOperationStatus::kOk);
    hal_zigbee_simulate_device_left_with_identity(kNewShortAddr, kAddress);
    hal_zigbee_simulate_device_joined_with_identity(kNewShortAddr, kAddress);
    (void)runtime.process_pending();
    assert(runtime.get_device_name(id, name, sizeof(name)) && std::strcmp(name, "Lamp") == 0);

    // Requests that do not fit in the queue are refused too.
    uint32_t request_id = 200U;
    while (runtime.post_remove_device(request_id, 0x7777U, false, 0U)) {
        ++request_id;
    }
    assert(!runtime.post_remove_device(request_id, kNewShortAddr, false, 0U));
    (void)runtime.process_pending();
    hal_zigbee_simulate_device_left_with_identity(kNewShortAddr, kAddress);
    hal_zigbee_simulate_device_joined_with_identity(kNewShortAddr, kAddress);
    (void)runtime.process_pending();
    assert(runtime.get_device_name(id, name, sizeof(name)) && std::strcmp(name, "Lamp") == 0);

    runtime.mark_wifi_credentials_available();
    assert(runtime.ensure_zigbee_started());
    assert(runtime.post_remove_device(102U, kNewShortAddr, false, 0U));
    (void)runtime.process_pending();
    hal_zigbee_simulate_device_left_with_identity(kNewShortAddr, kAddress);
    (void)runtime.process_pending();
    assert(runtime.state().device_count == 0U);
    assert(!runtime.get_device_name(id, name, sizeof(name)) && name[0] == '\0');

    // A forced removal of a device that never answers.
    hal_zigbee_simulate_device_joined_with_identity(0x4403U, kAddress);
    (void)runtime.process_pending();
    assert(runtime.set_device_name(id, "Lamp") == DeviceNameResult::kSaved);
    (void)runtime.tick(1000U);
    assert(runtime.post_remove_device(103U, 0x4403U, true, 1000U));
    (void)runtime.process_pending();
    assert(runtime.state().device_count == 1U);
    (void)runtime.tick(2100U);
    (void)runtime.process_pending();
    assert(runtime.state().device_count == 0U);
    assert(!runtime.get_device_name(id, name, sizeof(name)));
}

}  // namespace

int main() {
    assert(hal_nvs_init() == HAL_NVS_STATUS_OK);
    test_names_survive_a_restart();
    test_limits_and_bad_text();
    test_only_a_removal_by_a_person_erases_the_name();
    test_a_full_store_forgets_only_devices_that_are_gone();
    test_almost_full_storage_refuses_only_new_names();
    test_damaged_records_are_ignored();
    test_runtime_keeps_the_name_when_a_device_rejoins();
    return 0;
}
