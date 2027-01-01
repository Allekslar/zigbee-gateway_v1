<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Interfaces: HTTP API, MQTT and Matter bridge

The contracts other programs rely on. For an overview of the project see the [README](../../README.md).

In a production build every `/api` route except login and first-time setup needs a signed-in session, and every change
needs its CSRF token; see [CONTROL_PLANE_SECURITY.md](../security/CONTROL_PLANE_SECURITY.md). A development build has no login
and no `/api/v1` routes.

## `/api/devices` Snapshot Contract

`GET /api/devices` returns a consistent per-device snapshot. Each device object always includes:

- `device_id` (permanent IEEE address, 16 hex digits), `name` (given by the user, `""` if there is none)
- `short_addr`, `online`, `power_on`
- `reporting_state` (`unknown|interview_completed|binding_ready|reporting_configured|reporting_active|stale`)
- `last_report_at`, `stale`
- `temperature_c` (`number` or `null`)
- `occupancy` (`unknown|not_occupied|occupied`)
- `contact` object: `state`, `tamper`, `battery_low`
- `battery` object: `percent`, `voltage_mv` (`number` or `null`)
- `lqi` (`number` or `null`)
- `rssi` (`number` or `null`)
- `force_remove_armed`, `force_remove_ms_left`
- `identity_status`, `manufacturer`, `model`

`name`, `manufacturer` and `model` are escaped, so any text a device reports leaves the JSON valid.

After a restart a saved device has `online: false` and `short_addr: 65535` until it answers the gateway, reports something or joins again. Once its Zigbee
network is up, the gateway asks each saved device in turn whether it is there. A device that answers is online again;
the others are asked again after a pause that grows from 15 seconds to 10 minutes.
A battery device that sleeps for longer than 5 seconds at a time may miss the question and stay offline until it reports something or joins
again.

## `POST /api/devices/name` Contract

Request: `{"device_id":"00124b0001aa2201","name":"Kitchen lamp"}`. Answer: `{"saved":true}`.

- A name has up to 32 characters (64 bytes of UTF-8) and no control characters; spaces around it are dropped.
- An empty name removes the stored one.
- Errors: `400` `invalid_body|invalid_payload|invalid_name|name_too_long`, `404` `unknown_device`,
  `503` `storage_failed`.
- The name belongs to `device_id`: it survives a restart and the device joining again under a new `short_addr`.
  It is erased when the device leaves after an accepted removal request, not when the device leaves by itself.
  A removal that is answered by the device joining again under a new `short_addr` still erases the name.
- A new name is refused with `storage_failed` when the settings storage is almost full.

## Reports From Devices

After a device joins or comes back, the gateway finds its endpoints, reads its manufacturer and model, binds the
clusters it understands (on/off, temperature, occupancy, battery), asks for reports at least once an hour and reads the
present values. A device that does not answer is asked again later, or soon after it is heard. After 3 refused
or 10 unanswered rounds the gateway stops until the device joins or comes back again; a device about which nothing could
be learned is asked for ever.

- A device that agreed to report readings and then says nothing for 7500 s becomes `stale`.
- A device that always listens (mains power) is asked whether it is there when it was not heard for a minute. After 4
  questions without an answer it gets `online: false`: within 2 minutes after it lost power (longer in a large network when many devices lose it at once), sooner after a command to it
  failed. Its state, name and settings are kept. It is online again as soon as it is heard or answers the search described under `/api/devices`.
- An on/off report carries no time and may arrive after the device has obeyed a newer command. If it contradicts a command
  confirmed, or an answer given, less than 10 seconds ago, the gateway reads the state from the device and shows the answer. Without an answer
  to 2 questions, 5 seconds each, it shows what was reported.
- A battery device sleeps and is not judged by its silence: only `stale` tells about it. The same holds for a device that
  never told whether it always listens.
- Temperature, occupancy, battery and signal readings are saved to flash at most 10 minutes later; switch and contact
  states are saved at once.
- Wi-Fi and Zigbee share one radio. While the page or the network is busy, a report may arrive a few seconds late, when
  the device repeats it, and is occasionally lost. Wi-Fi modem sleep is on to leave Zigbee time to listen.
- Contact sensors (IAS Zone) are not enrolled yet, and commands go to endpoint 1 only.

## Zigbee channel

`GET /api/config` tells `zigbee_channel` (in use now, `0` while there is no network) and `zigbee_channel_chosen` (`0`:
nobody chose one). `POST /api/config` with `{"zigbee_channel":11..26}` chooses it. The same fields are in `/api/v1/config`.

- Without a choice an existing network stays where it is, and a new one starts on channel 13.
- The gateway tells the devices to move, moves itself 3 seconds later, and tries again every 30 seconds until it is on the
  chosen channel. It waits while the join window is open. A window
  requested during a move opens after it; until then it is already reported as open, with its full time left.
- After a restart the Zigbee stack may come back on the old channel. The gateway compares it with the choice and moves again.
- A device that did not hear the request looks for the network by itself, if it can. Otherwise it has to be joined again.
- A device that did move can still be lost at its next restart: some search only the channels they were joined with. Seen
  with an ESP Zigbee end device whose channel mask held only channel 13. Its firmware has to search all channels
  (`esp_zb_set_channel_mask()` before it tries again).

## `POST /api/config/reporting` Contract

Per-device reporting override is updated asynchronously via ingress queue.

Request JSON fields:
- `short_addr` (`1..65534`)
- `endpoint` (`1..255`)
- `cluster_id` (`1..65535`)
- `min_interval_seconds` (`0..65535`)
- `max_interval_seconds` (`1..65535`, must be `>= min_interval_seconds`)
- optional: `reportable_change` (`uint32`)
- optional: `capability_flags` (`0..255`)

Behavior:
- invalid key/range payload is rejected with `400`;
- accepted payload returns `{"accepted":true}` and is stored during runtime queue drain;
- the device gets the new intervals the next time it is set up: after it joins or comes back, or after a gateway restart;
- a `max_interval_seconds` above 3600 is sent to the device as 3600, so that a healthy device does not look silent.

## MQTT Topic Contract

`<device_id>` is the 16-digit lowercase IEEE address, the same as `device_id` in `/api/devices`.

Published, retained, QoS 1:

- `zigbee-gateway/v1/devices/<device_id>/state`
- `zigbee-gateway/v1/devices/<device_id>/telemetry`
- `zigbee-gateway/v1/devices/<device_id>/availability`
- `zigbee-gateway/v1/gateway/state`

Subscribed:

- `zigbee-gateway/v1/devices/+/config/set`
- `zigbee-gateway/v1/devices/+/power/set`

The older topics with a short address (`zigbee-gateway/devices/<short_addr>/...`) are no longer used. The gateway only sends
empty retained messages to them, to clear what older firmware left on the broker.

Implementation API: `components/mqtt_bridge/include/mqtt_topics_v1.hpp`. Design and reasons:
[MQTT_API_V1.md](MQTT_API_V1.md).

Home Assistant MQTT Discovery:

- Discovery prefix: `homeassistant`
- Discovery payloads are published by `components/mqtt_bridge/mqtt_discovery.cpp`
- The device name is the name given on the page, or `Zigbee device <last 6 digits>`. A new name is announced within a second or two,
  for an offline device when it is heard again.
- An entity is available when the gateway and the device are both online (`availability_mode: all`).
- Retained discovery entities are generated per online device for:
  - power switch, once the device is known to have the on/off cluster (`0x0006`). A device known not to have it gets an empty
    message instead, which removes a switch that older firmware announced.
  - temperature sensor (if available)
  - occupancy binary sensor (if available)
  - contact binary sensor (if available)
  - battery sensor (if available)

The gateway state has `schema_version` (`1`), `gateway_id` and `online`. `true` is published after every connect. `false` is the last
will: the broker publishes it when the connection breaks, after a power loss within about one and a half times
`CONFIG_ZGW_MQTT_KEEPALIVE_SEC`. The gateway sends it itself before it closes the connection on purpose, for example for an update.

Every other published payload has `schema_version` (`1`), `gateway_id`, `device_id` and `revision`, and in addition:

- state: `observed_at_ms`, `power_on` (`boolean`)
- availability: `observed_at_ms`, `online` (`boolean`)
- telemetry:
  - `temperature_c` (`number` or `null`)
  - `occupancy` (`unknown|not_occupied|occupied`)
  - `contact` object: `state`, `tamper`, `battery_low`
  - `battery` object: `percent`, `voltage_mv` (`number` or `null`)
  - `lqi` (`number` or `null`)
  - `rssi` (`number` or `null`)
  - `stale` (`boolean`)
  - `timestamp_ms` (`number`)

Implementation API: `components/mqtt_bridge/include/mqtt_serializer_v1.hpp`.

Device sync publish behavior:

- `MqttBridge::sync_snapshot(...)` publishes only relevant deltas.
- New online device: publishes `availability` with `online: true` + `state` + `telemetry`.
- Snapshot field change: publishes only changed topic (`state` or `telemetry`).
- Device removed/offline: publishes `availability` with `online: false`. After a restart this includes the saved devices that have not
  been heard yet. The entities of a removed device stay in Home Assistant as unavailable until they are deleted there.
- Publications can be drained via `MqttBridge::drain_publications(...)`.

MQTT config command ingress:

- Topic: `zigbee-gateway/v1/devices/<device_id>/config/set`
- Payload fields:
  - `endpoint`, `cluster_id`
  - `min_interval_seconds`, `max_interval_seconds`
  - optional: `reportable_change`, `capability_flags`
- Bridge maps payload to `CoreCommandType::kUpdateReportingProfile` and submits via `ServiceRuntime`.
- Input bounds are validated; repeated identical command is idempotent (no extra queued write).

MQTT power command ingress:

- Topic: `zigbee-gateway/v1/devices/<device_id>/power/set`
- Payload:
  - `{"power_on":true}`
  - `{"power_on":false}`
- Bridge maps payload to `CoreCommandType::kSetDevicePower` and submits through the normal async ServiceRuntime command path.
- Invalid payloads are rejected before entering runtime ingress.

MQTT transport/config contract:

- Kconfig gate: `CONFIG_ZGW_MQTT_TRANSPORT_ENABLED`
- Broker URI: `CONFIG_ZGW_MQTT_BROKER_URI`
- Client id: `CONFIG_ZGW_MQTT_CLIENT_ID`
- Optional auth:
  - `CONFIG_ZGW_MQTT_USERNAME`
  - `CONFIG_ZGW_MQTT_PASSWORD`
- Keepalive:
  - `CONFIG_ZGW_MQTT_KEEPALIVE_SEC`

MQTT runtime/read-model observability:

- Web/API exposes MQTT transport status through `GET /api/network`
- `mqtt` object fields:
  - `enabled`
  - `connected`
  - `last_connect_error` (`none|disabled|init_failed|start_failed|subscribe_failed`)
  - `broker_endpoint`
- This status is service-owned read model data, not a direct HAL/web coupling.

Matter endpoint mapping contract:

- Device classes map to stable endpoints:
  - `temperature -> 10`
  - `occupancy -> 11`
  - `contact -> 12`
- Explicit per-device mapping overrides class default mapping.

Implementation API: `components/matter_bridge/include/matter_endpoint_map.hpp`.

Matter snapshot-to-attribute bridge contract:

- `MatterBridge::set_endpoint_map(...)` installs a bounded endpoint mapping table.
- `MatterRuntimeApi::build_matter_bridge_snapshot(...)` is the narrow service-owned read-model contract consumed by Matter bridge.
- `ServiceRuntimeApi` extends `MatterRuntimeApi`, so bootstrap wiring still uses one runtime instance without exposing the full service surface to Matter bridge code.
- `MatterBridge::sync_snapshot(const service::MatterBridgeSnapshot&)` translates normalized Matter bridge snapshot devices to attribute updates.
- Snapshot identity is `short_addr`; bridge deltas are field-based and deterministic.
- Revision-only snapshot changes do not emit attribute deltas if payload fields are unchanged.
- First active device appearance emits `availability=true` and `stale` status plus class-specific attributes present in snapshot payload.
- Device disappearance emits `availability=false`.
- `MatterBridge::drain_attribute_updates(...)` returns deterministic, bounded deltas for publishing.
- Per-sync update production is bounded by `kMatterMaxUpdatesPerSync`; overflow is truncated (with warning on target) to keep runtime stable under pressure.
- Translation keeps Matter-specific transport logic out of Core; Core layout does not leak directly into Matter consumers.

Matter command ingress contract:

- `MatterBridge::post_power_command(...)` forwards power commands through `MatterRuntimeApi` (`next_operation_request_id()` + `post_command(...)`).
- Matter bridge must not mutate Core/Registry directly and must not synthesize Core events by itself.
- Attribute deltas are emitted only from snapshot payload changes, not directly from command enqueueing.

Implementation API: `components/matter_bridge/include/matter_bridge.hpp`.

Matter HAL C ABI contract:

- `hal_matter_publish_attribute_update(const hal_matter_attribute_update_t*)` is the thin C boundary for normalized sensor attribute updates.
- `hal_matter_attribute_update_t` carries only transport data (`endpoint_id`, attribute kind, scalar value fields) and contains no business policy/state machine.
- `hal_matter.c` exposes only weak-hook transport seam for platform adapters; domain lifecycle policy stays out of HAL.

Implementation API: `components/app_hal/include/hal_matter.h`.
Module notes: `components/matter_bridge/README.md`.
