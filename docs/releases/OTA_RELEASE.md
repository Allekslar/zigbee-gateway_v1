<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# OTA Release Operations

This document defines the operational release flow for gateway OTA bundles after `Fix4`.

## System Requirements

- `bash`
- `python3`
- `openssl`
- `curl`
- optional for local HTTPS hosting during HIL sign-off: `docker`
- ESP-IDF `idf.py` environment plus serial access for HIL reflashing

## Channels

- `staging`: signed bundles used for validation and operator sign-off
- `production`: signed bundles published after staging sign-off

Each channel uses the same bundle layout:

```text
dist/ota/<channel>/<version>/
  zigbee_gateway.bin
  project_description.json
  ota-manifest.json
  release-metadata.json
```

## Signed Manifest Key Policy

Gateway firmware now trusts two manifest public keys:

- `ota-release-v1`: current active release key
- `ota-release-v2`: next release key used for rotation

The firmware holds only the public halves:

| File in `components/app_hal/` | Contents |
|---|---|
| `ota_release_manifest_pub.pem` | public key `ota-release-v1` |
| `ota_release_manifest_pub_next.pem` | public key `ota-release-v2` |
| `ota_server_root_ca.pem` | CA certificate that signs the update server's TLS certificate |

The private keys are never committed. The release owner keeps them in a folder outside the
repository, called `$OTA_KEYS` below, with an offline backup:

- Losing the key for one key id: sign with the other one and ship an update that replaces the lost key.
- Losing both signing keys: devices in the field can only be updated over the cable.
- Losing the CA key: existing server certificates keep working, but no new ones can be issued. Ship an update with a new CA before the server address changes.
- A leaked CA key or update server key: ship an update with a new CA. The gateway does not check certificate dates or revocation, so a stolen server certificate stays accepted until the CA is replaced. The attacker still cannot install firmware without a signing key.
- A leaked signing key: ship an update, signed with the other key, that removes it.

The keys in `test/fixtures` are public and must never be trusted by firmware.
`scripts/check_ota_trust_config.sh` fails if one of them is embedded, if both key ids hold the
same key, if an embedded file holds more than one PEM block (for example a private key), or if the
CA certificate expires within a year.

### Create your own keys

A fork needs its own keys, because it cannot sign for the ones in this repository.

```bash
umask 077
OTA_KEYS="$HOME/zigbee-gateway-ota-keys"
mkdir "$OTA_KEYS"
for id in v1 v2; do
  openssl ecparam -name prime256v1 -genkey -noout -out "$OTA_KEYS/ota_release_${id}_key.pem"
done
openssl ec -in "$OTA_KEYS/ota_release_v1_key.pem" -pubout > components/app_hal/ota_release_manifest_pub.pem
openssl ec -in "$OTA_KEYS/ota_release_v2_key.pem" -pubout > components/app_hal/ota_release_manifest_pub_next.pem

openssl ecparam -name prime256v1 -genkey -noout -out "$OTA_KEYS/ota_ca_key.pem"
openssl req -x509 -new -key "$OTA_KEYS/ota_ca_key.pem" -sha256 -days 7300 \
  -subj "/CN=zigbee-gateway-ota-ca" \
  -addext "basicConstraints=critical,CA:TRUE,pathlen:0" \
  -addext "keyUsage=critical,keyCertSign,cRLSign" \
  -out "$OTA_KEYS/ota_ca_cert.pem"
cat "$OTA_KEYS/ota_ca_cert.pem" > components/app_hal/ota_server_root_ca.pem
```

To issue the update server's certificate, see [test/hil/README.md](../../test/hil/README.md).
A device that runs firmware with other keys rejects updates signed with the new ones, so the
first firmware with new keys is installed over the cable.

Rotation rules:

1. Ship firmware that trusts both `ota-release-v1` and `ota-release-v2`.
2. Sign new staging bundles with `ota-release-v2`.
3. After the fleet is updated to firmware that trusts `ota-release-v2`, start publishing production bundles signed by `ota-release-v2`.
4. Remove `ota-release-v1` only in a later maintenance release after production rollout is complete and rollback images no longer depend on it.

Failure-handling rules:

- Unknown `signature_key_id`: reject the manifest and do not retry the same package.
- Invalid signature: treat as release packaging error or tampering; regenerate the manifest and re-sign.
- Staging failure: never promote that bundle to `production`.
- Key rotation cutover must happen in `staging` first; `production` promotion is allowed only after a successful staging HIL pass.

## 1. Package A Staging Bundle

```bash
python3 ./scripts/package_ota_release.py \
  --build-dir build \
  --output-dir dist/ota \
  --artifact-base-url https://staging.example.com/ota \
  --channel staging \
  --signing-key "$OTA_KEYS/ota_release_v1_key.pem" \
  --signature-key-id ota-release-v1
```

Optional rotated-key staging package:

```bash
python3 ./scripts/package_ota_release.py \
  --build-dir build \
  --output-dir dist/ota \
  --artifact-base-url https://staging.example.com/ota \
  --channel staging \
  --signing-key "$OTA_KEYS/ota_release_v2_key.pem" \
  --signature-key-id ota-release-v2
```

## 2. Run Staging Validation

Required sign-off:

1. `scripts/run_gateway_ota_hil_smoke.sh`
2. `scripts/run_gateway_ota_staging_hil.sh` with `SCENARIO=success`
3. `scripts/run_gateway_ota_staging_hil.sh` with `SCENARIO=tampered-signature`

Promotion to `production` is allowed only after all three pass.

## 3. Promote `staging -> production`

```bash
python3 ./scripts/promote_ota_release.py \
  --input-dir dist/ota \
  --source-channel staging \
  --target-channel production \
  --version ota-hil-b \
  --artifact-base-url https://updates.example.com/ota \
  --signing-key "$OTA_KEYS/ota_release_v1_key.pem" \
  --signature-key-id ota-release-v1
```

The promotion step copies the artifact, regenerates the manifest for the production URL,
and writes fresh `release-metadata.json`.

## Operator Checklist

- Build firmware for `esp32c6`.
- Package a signed `staging` bundle.
- Verify the HTTPS artifact host is reachable from the gateway and supports HTTP Range.
- Run OTA HIL smoke from an older image.
- Run OTA staging HIL success.
- Run OTA staging HIL tampered-signature.
- Archive sign-off logs together with the release version.
- Promote the exact signed bundle to `production`.
- Publish the production bundle URL and manifest URL to operators.
