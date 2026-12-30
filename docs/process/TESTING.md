<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Tests and checks

Run all commands from the root of the repository.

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

Web page tests (Node.js 22, a fake gateway in jsdom):

```bash
npm install --no-save --prefix /tmp/zgw-jsdom jsdom@26.1.0
NODE_PATH=/tmp/zgw-jsdom/node_modules node --test test/web_ui/*.test.js
```

Target HAL build:

```bash
idf.py -C test/target -B build-target-tests set-target esp32c6
idf.py -C test/target -B build-target-tests build
```

The `run_gateway_*` scripts do not sign in, so they work only with a **development build**. A production build answers them
with `401`. `run_gateway_mqtt_hil_smoke.sh` still uses the old topics with a short address and fails until it is moved to the
[present ones](../architecture/INTERFACES.md#mqtt-topic-contract).

Gateway Zigbee HIL smoke:

```bash
GW_BASE_URL=http://<gateway> scripts/run_gateway_zigbee_smoke.sh
```

Gateway Matter bridge runtime HIL smoke:

```bash
GW_BASE_URL=http://<gateway> \
JOIN_SECONDS=30 \
MATTER_LOOP_CYCLES=2 \
scripts/run_gateway_matter_hil_smoke.sh
```

Gateway OTA HIL smoke:

```bash
GATEWAY_BASE_URL=http://<gateway> \
OTA_URL=https://<ota-host>:8443/staging/ota-hil-b/zigbee_gateway.bin \
EXPECTED_VERSION=ota-hil-b \
scripts/run_gateway_ota_hil_smoke.sh
```

Gateway OTA staging HIL:

```bash
GATEWAY_BASE_URL=http://<gateway> \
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
- Full OTA HIL setup details, including local HTTPS hosting, are documented in [test/hil/README.md](../../test/hil/README.md).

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

Main pipeline: [.github/workflows/ci.yml](../../.github/workflows/ci.yml)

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
