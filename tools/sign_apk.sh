#!/usr/bin/env bash
# Signs a v3 release APK with the existing PocketKeys key, so v3 installs over v2.x with data kept.
# Usage: tools/sign_apk.sh <unsigned.apk> <out.apk>
# Key: $PK_KEYSTORE (default ../pocketkeys-midi/android/keystore/pocketkeys.jks).
# Password: $PK_KS_PASS or keystore/password.txt next to the key. Never commit either.
set -euo pipefail
IN="$1"; OUT="$2"
SDK="${ANDROID_HOME:-/opt/homebrew/share/android-commandlinetools}"
BT="$SDK/build-tools/35.0.0"; [ -d "$BT" ] || BT="$SDK/build-tools/34.0.0"
KS="${PK_KEYSTORE:-$(cd "$(dirname "$0")/.." && pwd)/../pocketkeys-midi/android/keystore/pocketkeys.jks}"
[ -f "$KS" ] || { echo "keystore not found: $KS"; exit 1; }
PASS="${PK_KS_PASS:-$(cat "$(dirname "$KS")/password.txt" 2>/dev/null)}"
[ -n "$PASS" ] || { echo "Set PK_KS_PASS or create password.txt next to the keystore"; exit 1; }
if [ -z "${JAVA_HOME:-}" ] && [ -d /opt/homebrew/opt/openjdk@17 ]; then export JAVA_HOME=/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home; fi
TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT
"$BT/zipalign" -f -p 4 "$IN" "$TMP/aligned.apk"
"$BT/apksigner" sign --ks "$KS" --ks-key-alias pocketkeys --ks-pass "pass:$PASS" --key-pass "pass:$PASS" --out "$OUT" "$TMP/aligned.apk"
"$BT/apksigner" verify --print-certs "$OUT" | grep -i "SHA-256"
