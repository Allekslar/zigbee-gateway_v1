/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstring>

#include "device_descriptor_store.hpp"

int main() {
    service::DeviceDescriptorStore store{};
    service::DeviceDescriptorEntry entry{};

    /* Empty store: find fails. */
    assert(!store.find(0x1234U, &entry));

    /* Mark pending: creates entry with kPending status. */
    assert(store.mark_pending(0x1234U));
    assert(store.find(0x1234U, &entry));
    assert(entry.short_addr == 0x1234U);
    assert(entry.status == service::DeviceDescriptorStatus::kPending);
    assert(entry.manufacturer[0] == '\0');
    assert(entry.model[0] == '\0');

    /* Store manufacturer only: status stays kPending. */
    assert(store.store_manufacturer(0x1234U, "_TZ3000_abc", 11));
    assert(store.find(0x1234U, &entry));
    assert(entry.status == service::DeviceDescriptorStatus::kPending);
    assert(std::strcmp(entry.manufacturer.data(), "_TZ3000_abc") == 0);

    /* Store model: both present → auto-resolves to kResolved. */
    assert(store.store_model(0x1234U, "TS0001", 6));
    assert(store.find(0x1234U, &entry));
    assert(entry.status == service::DeviceDescriptorStatus::kResolved);
    assert(std::strcmp(entry.manufacturer.data(), "_TZ3000_abc") == 0);
    assert(std::strcmp(entry.model.data(), "TS0001") == 0);

    /* The Tuya mark is kept apart from the names. */
    assert(!entry.has_tuya_cluster);
    assert(store.mark_tuya_cluster(0x1234U));
    assert(store.find(0x1234U, &entry));
    assert(entry.has_tuya_cluster && entry.status == service::DeviceDescriptorStatus::kResolved);

    /* Whether it can be switched is unknown until all clusters were read. */
    using service::DeviceSwitchSupport;
    assert(store.switch_support(0x1234U) == DeviceSwitchSupport::kUnknown);
    assert(store.mark_clusters_complete(0x1234U));
    assert(store.switch_support(0x1234U) == DeviceSwitchSupport::kNo);
    assert(store.mark_on_off_cluster(0x1234U));
    assert(store.mark_clusters_complete(0x1234U));
    assert(store.switch_support(0x1234U) == DeviceSwitchSupport::kYes);
    assert(!store.mark_clusters_complete(0x4321U));
    assert(store.switch_support(0x4321U) == DeviceSwitchSupport::kUnknown);
    assert(store.switch_support(service::kUnknownShortAddr) == DeviceSwitchSupport::kUnknown);

    /* Mark failed overrides resolved status. */
    assert(store.mark_failed(0x1234U));
    assert(store.find(0x1234U, &entry));
    assert(entry.status == service::DeviceDescriptorStatus::kFailed);

    /* Remove entry. */
    assert(store.remove(0x1234U));
    assert(!store.find(0x1234U, &entry));
    assert(!store.remove(0x1234U));

    /* Store model first, then manufacturer → also auto-resolves. */
    assert(store.mark_pending(0x5678U));
    assert(store.store_model(0x5678U, "TS0201", 6));
    assert(store.find(0x5678U, &entry));
    assert(entry.status == service::DeviceDescriptorStatus::kPending);
    assert(store.store_manufacturer(0x5678U, "_TZE200_xyz", 11));
    assert(store.find(0x5678U, &entry));
    assert(entry.status == service::DeviceDescriptorStatus::kResolved);

    /* Invalid short_addr rejected. */
    assert(!store.mark_pending(service::kUnknownShortAddr));

    /* Storing to unknown address returns false. */
    assert(!store.store_manufacturer(0x9999U, "test", 4));
    assert(!store.store_model(0x9999U, "test", 4));
    assert(!store.mark_failed(0x9999U));

    /* Clear removes all entries. */
    store.clear();
    assert(!store.find(0x5678U, &entry));

    /* String truncation: values longer than max are truncated safely. */
    assert(store.mark_pending(0xAAAAU));
    char long_manufacturer[64]{};
    std::memset(long_manufacturer, 'X', sizeof(long_manufacturer) - 1);
    assert(store.store_manufacturer(0xAAAAU, long_manufacturer, sizeof(long_manufacturer) - 1));
    assert(store.find(0xAAAAU, &entry));
    assert(std::strlen(entry.manufacturer.data()) == service::kDeviceDescriptorManufacturerMaxLen - 1);

    return 0;
}
