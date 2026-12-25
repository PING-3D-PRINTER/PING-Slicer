#!/bin/bash
# PING: sign, notarize and verify the macOS release. Shared by build_orca.yml (rc/*) and sign_smoke_mac.yml.
#
#   sign_macos.sh preflight          secrets present, certificate usable, Apple accepts the login (seconds)
#   sign_macos.sh app  <X.app>       sign an app bundle
#   sign_macos.sh dmg  <X.dmg>       sign, notarize and staple a dmg, then verify it
#   sign_macos.sh verify <X.dmg>     verify only
#
# Needs env: BUILD_CERTIFICATE_BASE64 P12_PASSWORD KEYCHAIN_PASSWORD MACOS_CERTIFICATE_ID
#            APPLE_DEV_ACCOUNT TEAM_ID APP_PWD   (verify needs only TEAM_ID)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ENTITLEMENTS="$ROOT/scripts/disable_validation.entitlements"
WORK="${RUNNER_TEMP:?RUNNER_TEMP is not set}"
KEYCHAIN="$WORK/ping-signing.keychain-db"

die() { echo "::error::$*"; exit 1; }

need() {
  local n missing=""
  for n in "$@"; do [ -n "${!n:-}" ] || missing="$missing $n"; done
  [ -z "$missing" ] || die "missing secrets:$missing"
}

setup_keychain() {
  if [ -f "$KEYCHAIN" ]; then
    security unlock-keychain -p "$KEYCHAIN_PASSWORD" "$KEYCHAIN"
    return 0
  fi
  local p12="$WORK/ping-signing.p12"
  (umask 077; printf '%s' "$BUILD_CERTIFICATE_BASE64" | base64 --decode > "$p12")
  security create-keychain -p "$KEYCHAIN_PASSWORD" "$KEYCHAIN"
  security set-keychain-settings -lut 21600 "$KEYCHAIN"
  security unlock-keychain -p "$KEYCHAIN_PASSWORD" "$KEYCHAIN"
  # default keychain: stops codesign from asking the locked login keychain
  security default-keychain -s "$KEYCHAIN"
  security import "$p12" -P "$P12_PASSWORD" -A -t cert -f pkcs12 -k "$KEYCHAIN"
  rm -f "$p12"
  security list-keychain -d user -s "$KEYCHAIN"
  # -k is the KEYCHAIN password (upstream passes the p12 password here, which only works when both are equal)
  security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$KEYCHAIN_PASSWORD" "$KEYCHAIN" > /dev/null
  # -v lists only identities whose chain is valid, so a missing Apple intermediate is caught here
  security find-identity -v -p codesigning "$KEYCHAIN" | grep -F "$MACOS_CERTIFICATE_ID" \
    || die "certificate '$MACOS_CERTIFICATE_ID' is not usable on this machine"
}

notary() {
  xcrun notarytool "$@" --apple-id "$APPLE_DEV_ACCOUNT" --team-id "$TEAM_ID" --password "$APP_PWD"
}

sign_app() {
  codesign --deep --force --verbose --options runtime --timestamp \
    --entitlements "$ENTITLEMENTS" --sign "$MACOS_CERTIFICATE_ID" "$1"
  codesign --verify --deep --strict --verbose=2 "$1"
}

notarize() {
  # notarytool exits 0 even when Apple answers "Invalid", so read the status itself
  local out="$WORK/notary.json" id status
  notary submit "$1" --wait --timeout 60m --output-format json > "$out" || { cat "$out"; die "notarytool submit failed: $1"; }
  cat "$out"; echo
  id=$(plutil -extract id raw -o - "$out")
  status=$(plutil -extract status raw -o - "$out")
  if [ "$status" != "Accepted" ]; then
    notary log "$id" || true
    die "Apple notarization status is '$status' for $1"
  fi
}

check_signature() {
  local info
  codesign --verify --deep --strict "$1" || return 1
  info=$(codesign -dvvv "$1" 2>&1) || return 1
  echo "$info" | grep -E '^(Authority|TeamIdentifier|Timestamp)=' || true
  echo "$info" | grep -qxF "TeamIdentifier=$TEAM_ID" || { echo "wrong team: $1"; return 1; }
  echo "$info" | grep -q '^Authority=Developer ID Application: ' || { echo "not a Developer ID signature: $1"; return 1; }
  # without a secure timestamp the signature dies with the certificate
  echo "$info" | grep -q '^Timestamp=' || { echo "no secure timestamp: $1"; return 1; }
}

verify_dmg() {
  local mnt="$WORK/ping-verify-mnt" app found=0 rc=0
  check_signature "$1" || die "bad dmg signature: $1"
  xcrun stapler validate "$1" || die "no notarization ticket stapled: $1"
  spctl --assess --type open --context context:primary-signature --verbose=2 "$1" || die "Gatekeeper rejects $1"
  # check the app the customer really gets, not the one left in the build folder
  mkdir -p "$mnt"
  hdiutil attach "$1" -nobrowse -readonly -mountpoint "$mnt" > /dev/null
  for app in "$mnt"/*.app; do
    [ -d "$app" ] || continue
    found=1
    check_signature "$app" || { rc=1; break; }
    spctl --assess --type execute --verbose=2 "$app" || { rc=1; break; }
  done
  hdiutil detach "$mnt" -force > /dev/null || true
  [ "$found" = 1 ] || die "no app inside $1"
  [ "$rc" = 0 ] || die "the app inside $1 failed verification"
  echo "VERIFIED $1"
}

ALL="BUILD_CERTIFICATE_BASE64 P12_PASSWORD KEYCHAIN_PASSWORD MACOS_CERTIFICATE_ID APPLE_DEV_ACCOUNT TEAM_ID APP_PWD"
mode="${1:-}"; target="${2:-}"
case "$mode" in
  preflight)
    need $ALL
    setup_keychain
    notary history --output-format json > /dev/null || die "Apple rejected the notarization login (APPLE_DEV_ACCOUNT / TEAM_ID / APP_PWD)"
    echo "preflight ok"
    ;;
  app)
    need $ALL
    [ -d "$target" ] || die "no such app: $target"
    setup_keychain
    sign_app "$target"
    ;;
  dmg)
    need $ALL
    [ -f "$target" ] || die "no such dmg: $target"
    setup_keychain
    codesign --force --verbose --timestamp --sign "$MACOS_CERTIFICATE_ID" "$target"
    notarize "$target"
    xcrun stapler staple "$target"
    verify_dmg "$target"
    ;;
  verify)
    need TEAM_ID
    [ -f "$target" ] || die "no such dmg: $target"
    verify_dmg "$target"
    ;;
  *) die "usage: sign_macos.sh preflight | app <X.app> | dmg <X.dmg> | verify <X.dmg>" ;;
esac
