<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Zigbee Gateway (ESP32-C6)

`zigbee-gateway_v5` is an embedded gateway project for ESP32-C6 based on ESP-IDF 5.5.x.
Focus: stable layered architecture, business-logic isolation from HAL, host-side testability, and strict CI quality gates.

## Author

- `Alex.K.`

## What The Project Does

- starts a Zigbee gateway on ESP32-C6;
- provides a Web UI and HTTP API for control;
- uses separated layers `core -> service -> app_hal`;
- includes an active MQTT bridge transport/command/discovery path (Phase 2 completed);
- includes a Matter bridge runtime path (Phase 3 bridge/runtime contract completed; target-side Matter stack integration pending);
- includes production-grade gateway firmware OTA with signed manifests, staged packaging, and HIL validation;
- keeps `RCP update` as a separate follow-up track, not mixed into gateway OTA.

## Current Scope And Roadmap

| Phase | Repository Status | Main Protocols |
|------|-------------------|----------------|
| Phase 1 | Completed | Zigbee, HTTP, mDNS |
| Phase 2 | Completed: MQTT transport, topics, commands, status path, Home Assistant discovery, and broker HIL smoke | MQTT |
| Phase 3 | Completed for bridge/runtime contract, snapshot semantics, command/update loop, robustness gates, and host/HAL-shim checks; target-side Matter stack integration remains pending | Matter bridge runtime (future Matter-over-Thread/Wi-Fi integration) |
| Phase 4 | Completed for gateway OTA: signed manifest flow, staging bundle packaging, promotion tooling, direct-URL and staged HIL sign-off | HTTPS OTA |

## Current Status

- Gateway firmware OTA is implemented and validated on real hardware.
- Signed OTA manifests, trust anchors, key rotation scaffolding, packaging, and `staging -> production` promotion flow are in place.
- OTA HIL coverage now includes:
  - direct HTTPS firmware URL smoke
  - signed staging manifest success path
  - tampered-signature rejection path
- `RCP update` is not part of the completed gateway OTA baseline and remains a separate implementation track documented in [RCP.md](docs/implementation/RCP.md).

## Phase Closure Evidence

```bash
# 1) Full blocking local gate (includes target HAL test firmware build)
scripts/run_blocking_local_checks.sh

# 2) Focused Matter Phase 3 regression gate
scripts/run_matter_phase3_checks.sh

# 3) Real-gateway Matter bridge runtime smoke
GW_BASE_URL=http://192.168.178.171 \
JOIN_SECONDS=30 \
MATTER_LOOP_CYCLES=2 \
scripts/run_gateway_matter_hil_smoke.sh

# 4) Real-gateway OTA HIL smoke
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_URL=https://<ota-host>:8443/staging/<version>/zigbee_gateway.bin \
EXPECTED_VERSION=<version> \
scripts/run_gateway_ota_hil_smoke.sh

# 5) Real-gateway OTA staging HIL sign-off
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_MANIFEST_PATH=dist/ota/staging/<version>/ota-manifest.json \
LOG_PATH=gateway-ota-signoff.log \
scripts/run_gateway_ota_staging_hil.sh
```

## Key Documents

- [ARCHITECTURE.md](docs/architecture/ARCHITECTURE.md) - architecture, layers, design invariants.
- [CODING_GUIDELINES.md](docs/architecture/CODING_GUIDELINES.md) - C/C++ implementation rules.
- [ARCH_COMPLIANCE_MATRIX.md](docs/architecture/ARCH_COMPLIANCE_MATRIX.md) - machine-checkable architecture rules.
- [ADR_EXCEPTIONS.md](docs/architecture/ADR_EXCEPTIONS.md) - temporary rule exceptions.
- [TEAM_WORKFLOW.md](docs/process/TEAM_WORKFLOW.md) - team process and Definition of Done.
- [OTA_RELEASE.md](docs/releases/OTA_RELEASE.md) - OTA release packaging, promotion, key rotation, and operator checklist.
- [OTA_Implementation.md](docs/implementation/OTA_Implementation.md) - full staged gateway OTA implementation record.
- [RCP.md](docs/implementation/RCP.md) - separate RCP update plan and open work.
- [PRODUCTION_HARDENING_PLAN.md](docs/implementation/PRODUCTION_HARDENING_PLAN.md) - approved multi-stage plan (S0-S9) for device identity, control-plane security, versioned persistence, OTA/anti-rollback and release hardening to a verifiable production baseline.
- [check_arch_invariants.sh](check_arch_invariants.sh) - local architecture gate.

## Repository Structure (Short)

```text
docs/                 - architecture, process, release, and implementation docs
main/                 - app_main and firmware entry point
components/core/      - event bus, reducer, registry, commands
components/service/   - use-case managers, orchestration
components/app_hal/   - adapters to ESP-IDF/stacks (C ABI)
components/web_ui/    - web server, routes, handlers, assets
components/mqtt_bridge/   - MQTT bridge (Phase 2)
components/matter_bridge/ - Matter bridge (Phase 3 bridge/runtime path)
test/host/            - core/service unit tests on host
test/integration/     - integration host tests for web/platform shims
test/target/          - target HAL tests for ESP32-C6
```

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
- A battery device sleeps and is not judged by its silence: only `stale` tells about it. The same holds for a device that
  never told whether it always listens.
- Temperature, occupancy, battery and signal readings are saved to flash at most 10 minutes later; switch and contact
  states are saved at once.
- Wi-Fi and Zigbee share one radio. While the page or the network is busy, a report may arrive a few seconds late, when
  the device repeats it, and is occasionally lost. Wi-Fi modem sleep is on to leave Zigbee time to listen.
- Contact sensors (IAS Zone) are not enrolled yet, and commands go to endpoint 1 only.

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

## MQTT Topic Contract (Phase 2)

Stable topic naming under root `zigbee-gateway`:

- `zigbee-gateway/devices`
- `zigbee-gateway/state`
- `zigbee-gateway/devices/<short_addr>/state`
- `zigbee-gateway/devices/<short_addr>/telemetry`
- `zigbee-gateway/devices/<short_addr>/availability`
- `zigbee-gateway/devices/<short_addr>/config`
- `zigbee-gateway/devices/<short_addr>/power/set`

Implementation API: `components/mqtt_bridge/include/mqtt_topics.hpp`.

Current broker-facing policy:

- device publish QoS: `1` (`at least once`)
- retained publish: `true` for `availability`, `state`, and `telemetry`
- subscribed command topics:
  - `zigbee-gateway/devices/+/config`
  - `zigbee-gateway/devices/+/power/set`

Home Assistant MQTT Discovery:

- Discovery prefix: `homeassistant`
- Discovery payloads are published by `components/mqtt_bridge/mqtt_discovery.cpp`
- Retained discovery entities are generated per online device for:
  - power switch
  - temperature sensor (if available)
  - occupancy binary sensor (if available)
  - contact binary sensor (if available)
  - battery sensor (if available)

Telemetry payload serializer contract:

- `temperature_c` (`number` or `null`)
- `occupancy` (`unknown|not_occupied|occupied`)
- `contact` object: `state`, `tamper`, `battery_low`
- `battery` object: `percent`, `voltage_mv` (`number` or `null`)
- `lqi` (`number` or `null`)
- `rssi` (`number` or `null`)
- `stale` (`boolean`)
- `timestamp_ms` (`number`)

Implementation API: `components/mqtt_bridge/include/mqtt_serializer.hpp`.

Device sync publish behavior:

- `MqttBridge::sync_snapshot(...)` publishes only relevant deltas.
- New online device: publishes `availability=online` + `state` + `telemetry`.
- Snapshot field change: publishes only changed topic (`state` or `telemetry`).
- Device removed/offline: publishes `availability=offline`.
- Publications can be drained via `MqttBridge::drain_publications(...)`.

MQTT config command ingress:

- Topic: `zigbee-gateway/devices/<short_addr>/config`
- Payload fields:
  - `endpoint`, `cluster_id`
  - `min_interval_seconds`, `max_interval_seconds`
  - optional: `reportable_change`, `capability_flags`
- Bridge maps payload to `CoreCommandType::kUpdateReportingProfile` and submits via `ServiceRuntime`.
- Input bounds are validated; repeated identical command is idempotent (no extra queued write).

MQTT power command ingress:

- Topic: `zigbee-gateway/devices/<short_addr>/power/set`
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

## Requirements

- ESP-IDF `v5.5.x` ([`docs/architecture/ARCHITECTURE.md`](docs/architecture/ARCHITECTURE.md) pins `v5.5.2`);
- target: `esp32c6`;
- CMake `>=3.16`;
- Python 3 and `idf.py`;
- for host coverage: `gcovr`.

Minimum target hardware requirement: ESP32-C6 with at least 8 MB flash.

## Quick Start (Firmware Build/Flash)

```bash
# 1) Activate ESP-IDF environment (example path)
source ~/esp/esp-idf/export.sh

# 2) Set target and build firmware
idf.py set-target esp32c6
idf.py build

# 3) Flash and monitor (change port if needed)
idf.py -p /dev/ttyACM0 flash monitor
```

## Local Checks Before Push (Required)

```bash
# Canonical blocking local verification bundle
scripts/run_blocking_local_checks.sh
```

Strict local mode:

```bash
scripts/run_blocking_local_checks.sh --strict
```

Manual equivalent:

```bash
# Architecture invariants (blocking: high+medium)
bash ./check_arch_invariants.sh

# Host unit tests
cmake -S test/host -B build-host
cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure

# Required migration smoke
ctest --test-dir build-host --output-on-failure -R test_config_manager_migration

# Target HAL build verification
idf.py -C test/target -B build-target-tests build
```

## Test Matrix

- Host unit tests (`test/host`): core/service business logic.
- Host integration tests (`test/integration`): web handlers/routes and platform shims.
- Target HAL tests (`test/target`): HAL verification on ESP32-C6.
- HIL smoke/full: run in CI on a self-hosted runner.
- Gateway Zigbee HIL smoke (`test/hil`): real gateway reboot/join/on-off/remove scenario.
- Gateway MQTT HIL smoke (`test/hil`): real broker publish/subscribe + join/power/remove scenario.
- Gateway Matter bridge runtime HIL smoke (`test/hil`): real join/command loop/remove path through Zigbee + HTTP with Matter bridge runtime feed active; this is not a target-side Matter stack smoke.

Host integration:

```bash
cmake -S test/integration -B build-integration
cmake --build build-integration --parallel
ctest --test-dir build-integration --output-on-failure
```

Target HAL build:

```bash
idf.py -C test/target -B build-target-tests set-target esp32c6
idf.py -C test/target -B build-target-tests build
```

Gateway Zigbee HIL smoke:

```bash
GW_BASE_URL=http://192.168.178.171 scripts/run_gateway_zigbee_smoke.sh
```

Gateway Matter bridge runtime HIL smoke:

```bash
GW_BASE_URL=http://192.168.178.171 \
JOIN_SECONDS=30 \
MATTER_LOOP_CYCLES=2 \
scripts/run_gateway_matter_hil_smoke.sh
```

Gateway OTA HIL smoke:

```bash
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_URL=https://192.168.178.84:8443/staging/ota-hil-b/zigbee_gateway.bin \
EXPECTED_VERSION=ota-hil-b \
scripts/run_gateway_ota_hil_smoke.sh
```

Gateway OTA staging HIL:

```bash
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_MANIFEST_PATH=dist/ota/staging/ota-hil-b/ota-manifest.json \
LOG_PATH=gateway-ota-signoff.log \
scripts/run_gateway_ota_staging_hil.sh
```

OTA HIL test dependencies:
- operator machine: `bash`, `curl`, `python3`
- for local HTTPS artifact hosting: `docker` and `openssl`
- for reflashing the gateway back to the base test image: ESP-IDF `idf.py` environment plus serial access to the board, typically `/dev/ttyACM0`
- OTA artifact host reachable from the gateway over HTTPS on the same LAN
- HTTPS server with HTTP Range support; the documented local setup uses `nginx`, not Python `http.server`
- OTA server certificate whose SAN matches the exact host IP or hostname used in `OTA_URL` or in the staging manifest

OTA HIL run order:
1. Flash the base image to the device, for example `ota-hil-a`.
2. Run `run_gateway_ota_hil_smoke.sh` to validate direct URL download, reboot, and version switch.
3. Flash the base image again.
4. Run `run_gateway_ota_staging_hil.sh` with `SCENARIO=success` to validate the signed manifest flow.
5. Run `run_gateway_ota_staging_hil.sh` with `SCENARIO=tampered-signature` to validate manifest rejection.

OTA HIL notes:
- For the success path, start from an older image on the device, for example `ota-hil-a`, and only then update to `ota-hil-b`.
- If the gateway is already running the target version, rerunning the same OTA package is not a meaningful success validation.
- The artifact host must be reachable from the gateway over HTTPS from the same LAN; validating the URL in a desktop browser alone is not sufficient.
- The server certificate must match the exact OTA host used by the device, including the IP or hostname in SAN.
- `run_gateway_ota_hil_smoke.sh` validates the direct firmware URL path; it needs a lab build with `CONFIG_ZGW_OTA_ALLOW_HTTP_URLS_FOR_TESTING=y`, other builds require a signed manifest.
- `run_gateway_ota_staging_hil.sh` validates the signed packaged manifest path and is the preferred release-signoff flow.
- Full OTA HIL setup details, including local HTTPS hosting, are documented in [test/hil/README.md](test/hil/README.md).

Matter Phase 3 focused local gate:

```bash
scripts/run_matter_phase3_checks.sh
```

## Code Coverage (Core + Service)

```bash
cmake -S test/host -B build-host \
  -DCMAKE_CXX_FLAGS="--coverage" \
  -DCMAKE_C_FLAGS="--coverage" \
  -DCMAKE_EXE_LINKER_FLAGS="--coverage"
cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure

gcovr --root . --object-directory build-host \
  --filter 'components/core/.*' \
  --filter 'components/service/.*' \
  --exclude '.*CMakeFiles.*' \
  --gcov-ignore-errors=no_working_dir_found \
  --print-summary
```

HTML report (local):

```bash
mkdir -p coverage-report
gcovr --root . --object-directory build-host \
  --filter 'components/core/.*' \
  --filter 'components/service/.*' \
  --exclude '.*CMakeFiles.*' \
  --gcov-ignore-errors=no_working_dir_found \
  --html-details coverage-report/index.html
```

## CI

Main pipeline: [.github/workflows/ci.yml](.github/workflows/ci.yml)

Blocking jobs for merge:
- `firmware-build`
- `host-tests`
- `reporting-regression`
- `target-hal-tests-build`
- `target-hal-tests-hil-smoke`
- `architecture-invariants`
- `static-analysis`

### Reporting Regression Gate

`reporting-regression` is a dedicated blocking CI job for reporting lifecycle stability.

It runs the host regression subset:
- `test_service_reporting_manager`
- `test_service_reporting_retry`
- `test_service_reporting_stale`
- `test_service_reporting_flow`
- `test_service_reporting_profiles`
- `test_service_reporting_semantics`
- `test_service_reporting_faults`

## Typical Issues

```bash
# Full host test rebuild if incremental build is broken
rm -rf build-host
cmake -S test/host -B build-host
cmake --build build-host --parallel
```

If `idf.py flash` does not see the port, check the current serial device (`/dev/ttyACM*` or `/dev/ttyUSB*`) and access permissions.

## License

This project is licensed under **GNU Affero General Public License v3.0** (`AGPL-3.0-only`).

Full text: [LICENSE](LICENSE).
