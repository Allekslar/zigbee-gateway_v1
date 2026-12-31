<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Zigbee Gateway (ESP32-C6)

A Zigbee gateway that runs on a single ESP32-C6 board. It joins your Wi-Fi, controls Zigbee devices from its own web page and
passes them on to Home Assistant over MQTT. No cloud and no extra Zigbee stick are needed.

![The Devices page on a computer: tiles for two lamps, a temperature sensor, a motion sensor and a lamp that is not responding](docs/images/web-devices.png)

| Devices on a phone | One device | Update over the air |
|---|---|---|
| ![Device tiles on a phone](docs/images/web-devices-phone.png) | ![Details of a lamp with buttons to switch, rename and remove it](docs/images/web-device-phone.png) | ![An update being downloaded](docs/images/web-updates-phone.png) |

The pictures show the real page with sample data. The page is in English and Ukrainian.

## What It Does

- **Devices:** add, name, switch and remove Zigbee devices; see temperature, motion and battery readings.
- **Honest state:** a mains-powered device that lost power is shown as not responding within about 2 minutes and comes back by itself.
- **Home Assistant:** MQTT with automatic discovery.
- **Updates over the air:** only firmware signed with the project's key is installed; a failed update leaves the old version running.
- **Protection (production build):** HTTPS, administrator password, limited sign-in attempts, first-time setup confirmed
  with a button on the board.

## Status

This is an early version. It runs on real ESP32-C6 boards, but the [hardening plan](docs/implementation/PRODUCTION_HARDENING_PLAN.md)
is not finished, and only a few kinds of Zigbee devices have been tried so far.

Known limits:

- Commands go to endpoint 1 of a device only, so just one switch of a multi-gang switch works.
- Contact sensors that need IAS Zone enrollment do not report yet.
- Matter: the internal bridge is ready, but the Matter stack is not connected, so the gateway cannot be added to a Matter app.
- Wi-Fi and Zigbee share one radio. A report may arrive a few seconds late while the network is busy.
- Memory is tight. Keep only one or two pages open during an update.
- After a power loss of the gateway, Home Assistant shows its devices as unavailable only after about three minutes.
- A device removed on the page stays in Home Assistant as unavailable until you delete it there.
- Only one gateway can use the same MQTT broker.
- Production build: a forgotten administrator password cannot be recovered; see [ADMIN_ENROLLMENT.md](docs/security/ADMIN_ENROLLMENT.md).

## Requirements

- An ESP32-C6 board with at least 8 MB of flash.
- ESP-IDF `v5.5.x` with Python 3 and CMake 3.16 or newer.

## Quick Start

> **Warning:** the default build is a **development build**. It serves the page over plain HTTP **without a password**, so anyone on
> your network can control it. Use it only in a network you trust.

```bash
source ~/esp/esp-idf/export.sh     # path to your ESP-IDF
idf.py set-target esp32c6
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

1. The log prints the name and passphrase of the gateway's own Wi-Fi network (`Wi-Fi AP started`). Join it.
   A board that already knows a Wi-Fi network joins that one instead and does not print this line.
2. Open `http://192.168.4.1`, go to **Network** and connect the gateway to your home Wi-Fi.
3. Open `http://zigbee-gateway.local` in your home network.
4. On **Devices** press **Add**, start the search and put your Zigbee device into pairing mode.
   Right after the first connection to Wi-Fi wait about two minutes: until the gateway closes its own Wi-Fi network, Zigbee is off and
   the search fails.

If `idf.py flash` does not find the port, check the device name (`/dev/ttyACM*` or `/dev/ttyUSB*`) and your access rights.

### MQTT and Home Assistant

Set the broker address, user name and password with `idf.py menuconfig` (options `ZGW_MQTT_*`), then build and flash again. The
default address is `mqtt://homeassistant.local:1883`. Do not commit an `sdkconfig` file: it holds the password.

In Home Assistant add the **MQTT** integration with the same broker. The devices then appear by themselves, with the names you gave
them on the page.

### Production build

> **Warning:** a production build turns on Secure Boot and flash encryption. This burns fuses in the chip and **cannot be undone**. A
> mistake can make the board unusable. Read the documents below first and try it on a spare board.

```bash
ZGW_PRODUCTION_BUILD=1 idf.py set-target esp32c6 build
```

- **Run `set-target` each time you change between the two kinds of build.** The choice stays in `sdkconfig`, so without it a plain
  `idf.py build` after a production build would still burn fuses on the next board. `set-target` creates `sdkconfig` anew, so your
  `menuconfig` settings are lost.
- To return to a development build, unset the variable (`=0` does not turn it off) and run `idf.py set-target esp32c6`.
- Before you flash, look for `CONFIG_ZGW_PRODUCTION_PROFILE` in `sdkconfig`: `=y` means production.

The bootloader and the firmware must be signed with your own Secure Boot key. The board also needs a TLS certificate with its
private key and CA, a device code and its identity record. Without them the web page does not start or the first password cannot be
created. There is no ready tool for storing them yet.

- [PRODUCTION_HARDENING.md](docs/security/PRODUCTION_HARDENING.md): Secure Boot, flash encryption and protected storage
- [ADMIN_ENROLLMENT.md](docs/security/ADMIN_ENROLLMENT.md): first-time setup and the administrator password
- [CONTROL_PLANE_SECURITY.md](docs/security/CONTROL_PLANE_SECURITY.md): HTTPS, sign-in and sessions

### Updates over the air

The firmware trusts only the keys in this repository. To send updates to your own boards, create your own signing
keys and server CA before the first flash. [OTA_RELEASE.md](docs/releases/OTA_RELEASE.md) describes keys, packaging and release.

## Documentation

| Topic | Document |
|---|---|
| HTTP API, MQTT topics, Matter bridge | [INTERFACES.md](docs/architecture/INTERFACES.md) |
| Architecture and layers | [ARCHITECTURE.md](docs/architecture/ARCHITECTURE.md) |
| Coding rules | [CODING_GUIDELINES.md](docs/architecture/CODING_GUIDELINES.md) |
| Automatically checked rules and exceptions | [ARCH_COMPLIANCE_MATRIX.md](docs/architecture/ARCH_COMPLIANCE_MATRIX.md), [ADR_EXCEPTIONS.md](docs/architecture/ADR_EXCEPTIONS.md) |
| Tests, coverage and CI | [TESTING.md](docs/process/TESTING.md) |
| Team process | [TEAM_WORKFLOW.md](docs/process/TEAM_WORKFLOW.md) |
| Updates over the air: how they were built | [OTA_Implementation.md](docs/implementation/OTA_Implementation.md) |
| Separate Zigbee co-processor update (planned) | [RCP.md](docs/implementation/RCP.md) |

Before a push run `scripts/run_blocking_local_checks.sh`.

## Repository Structure (Short)

```text
docs/                 - architecture, process, release, and implementation docs
main/                 - app_main and firmware entry point
components/core/      - event bus, reducer, registry, commands
components/service/   - use-case managers, orchestration
components/app_hal/   - adapters to ESP-IDF/stacks (C ABI)
components/web_ui/    - web server, routes, handlers, assets
components/mqtt_bridge/   - MQTT bridge
components/matter_bridge/ - Matter bridge (no Matter stack yet)
test/host/            - core/service unit tests on host
test/integration/     - integration host tests for web/platform shims
test/target/          - target HAL tests for ESP32-C6
test/hil/             - scenarios for a real board
test/web_ui/          - tests of the web page
```

## Author

- `Alex.K.`

## License

This project is licensed under **GNU Affero General Public License v3.0** (`AGPL-3.0-only`).

Full text: [LICENSE](LICENSE).
