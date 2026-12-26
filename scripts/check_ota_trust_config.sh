#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/check_ota_trust_config.sh [sdkconfig-path]

Validates OTA trust-related configuration for release/local verification.

Checks:
1. One OTA TLS trust mode is selected.
2. Plain HTTP OTA URLs are not enabled unless explicitly allowed.
3. If pinned CA mode is selected, the embedded PEM file is a CA certificate
   that stays valid for at least one more year.
4. The embedded manifest public keys are two different P-256 keys, and neither
   belongs to a public test key from test/fixtures.
5. Each embedded PEM file holds exactly one block, so no private key or second
   certificate can slip in.
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  usage
  exit 0
fi

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDKCONFIG_PATH="${1:-${ROOT_DIR}/sdkconfig}"
PINNED_CA_PATH="${ROOT_DIR}/components/app_hal/ota_server_root_ca.pem"
FIXTURES_DIR="${ROOT_DIR}/test/fixtures"
MANIFEST_KEY_PATHS=(
  "${ROOT_DIR}/components/app_hal/ota_release_manifest_pub.pem"
  "${ROOT_DIR}/components/app_hal/ota_release_manifest_pub_next.pem"
)

test -f "${SDKCONFIG_PATH}" || {
  echo "sdkconfig not found: ${SDKCONFIG_PATH}" >&2
  exit 2
}

# hal_ota.c copies a manifest key into a 256-byte buffer with its terminator.
MANIFEST_KEY_MAX_BYTES=255

require_single_pem_block() {
  local path="$1"
  local expected="$2"
  local blocks
  blocks="$(grep -a -e "-----BEGIN" "${path}" || true)"
  if [[ "${blocks%$'\r'}" != "-----BEGIN ${expected}-----" ]]; then
    echo "Embedded PEM file must hold exactly one ${expected} block: ${path}" >&2
    exit 1
  fi
}

cfg_enabled() {
  local key="$1"
  grep -Eq "^${key}=y$" "${SDKCONFIG_PATH}"
}

cfg_disabled() {
  local key="$1"
  grep -Eq "^# ${key} is not set$" "${SDKCONFIG_PATH}"
}

cert_bundle_enabled=0
pinned_ca_enabled=0
allow_http_enabled=0

if cfg_enabled "CONFIG_ZGW_OTA_TLS_TRUST_CERT_BUNDLE"; then
  cert_bundle_enabled=1
fi
if cfg_enabled "CONFIG_ZGW_OTA_TLS_TRUST_PINNED_CA"; then
  pinned_ca_enabled=1
fi
if cfg_enabled "CONFIG_ZGW_OTA_ALLOW_HTTP_URLS_FOR_TESTING"; then
  allow_http_enabled=1
fi

if [[ "${cert_bundle_enabled}" -eq 1 && "${pinned_ca_enabled}" -eq 1 ]]; then
  echo "OTA TLS trust config invalid: both cert bundle and pinned CA are enabled." >&2
  exit 1
fi

if [[ "${cert_bundle_enabled}" -eq 0 && "${pinned_ca_enabled}" -eq 0 ]]; then
  echo "OTA TLS trust config invalid: no trust mode selected." >&2
  exit 1
fi

if [[ "${allow_http_enabled}" -eq 1 ]]; then
  echo "OTA trust config invalid for release: CONFIG_ZGW_OTA_ALLOW_HTTP_URLS_FOR_TESTING=y" >&2
  exit 1
fi

if [[ "${pinned_ca_enabled}" -eq 1 ]]; then
  test -f "${PINNED_CA_PATH}" || {
    echo "Pinned CA mode selected but PEM file is missing: ${PINNED_CA_PATH}" >&2
    exit 1
  }

  require_single_pem_block "${PINNED_CA_PATH}" "CERTIFICATE"
  if ! ca_extensions="$(openssl x509 -in "${PINNED_CA_PATH}" -noout -ext basicConstraints,keyUsage 2>/dev/null)"; then
    echo "Pinned CA mode selected but PEM file does not contain a certificate: ${PINNED_CA_PATH}" >&2
    exit 1
  fi
  if ! grep -q "CA:TRUE" <<<"${ca_extensions}" || ! grep -q "Certificate Sign" <<<"${ca_extensions}"; then
    echo "Pinned OTA certificate is not a CA certificate that may sign others: ${PINNED_CA_PATH}" >&2
    exit 1
  fi
  if ! openssl x509 -in "${PINNED_CA_PATH}" -noout -checkend $((365 * 24 * 3600)) >/dev/null; then
    echo "Pinned OTA CA certificate expires within a year: ${PINNED_CA_PATH}" >&2
    exit 1
  fi
fi

# Prints the public key in one canonical form, so that keys can be compared.
# Extra arguments go to openssl; without -pubin the file is a private key.
canonical_public_key() {
  local path="$1"
  shift
  openssl ec "$@" -in "${path}" -pubout -conv_form uncompressed -outform DER 2>/dev/null | openssl base64 -A
}

test_keys=()
for path in "${FIXTURES_DIR}"/*private*.pem; do
  test_key="$(canonical_public_key "${path}")" || {
    echo "Cannot read test signing key: ${path}" >&2
    exit 1
  }
  test_keys+=("${test_key}")
done

embedded_keys=()
for path in "${MANIFEST_KEY_PATHS[@]}"; do
  test -f "${path}" || {
    echo "OTA manifest public key is missing: ${path}" >&2
    exit 1
  }
  require_single_pem_block "${path}" "PUBLIC KEY"
  if [[ "$(wc -c <"${path}")" -gt "${MANIFEST_KEY_MAX_BYTES}" ]]; then
    echo "OTA manifest public key file is over ${MANIFEST_KEY_MAX_BYTES} bytes, the firmware cannot load it: ${path}" >&2
    exit 1
  fi
  embedded_key="$(canonical_public_key "${path}" -pubin)" || {
    echo "OTA manifest public key is invalid: ${path}" >&2
    exit 1
  }
  key_text="$(openssl pkey -pubin -in "${path}" -noout -text)"
  if ! grep -q "prime256v1" <<<"${key_text}"; then
    echo "OTA manifest public key is not a P-256 key: ${path}" >&2
    exit 1
  fi
  for test_key in "${test_keys[@]}"; do
    if [[ "${embedded_key}" == "${test_key}" ]]; then
      echo "OTA manifest public key belongs to a public test key: ${path}" >&2
      exit 1
    fi
  done
  embedded_keys+=("${embedded_key}")
done

if [[ "${embedded_keys[0]}" == "${embedded_keys[1]}" ]]; then
  echo "Both OTA manifest public keys are the same, so the key cannot be rotated." >&2
  exit 1
fi

echo "OTA trust config OK"
