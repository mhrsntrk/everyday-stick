#!/bin/bash
# Build, sign and publish firmware/version.txt as a GitHub release. The stick's OTA pulls
# releases/latest/download/everyday-stick.bin and installs it only if the version is newer
# and the image is signed with the same key as the firmware it is running.
set -euo pipefail
cd "$(dirname "$0")/.."
VER=$(head -1 firmware/version.txt)
TAG="v$VER"
[ -z "$(git status --porcelain)" ] || { echo "working tree not clean, commit first"; exit 1; }
[ -f firmware/signing_key.pem ] || { echo "firmware/signing_key.pem missing (see README: Signing)"; exit 1; }
git fetch -q --tags origin
git rev-parse -q --verify "refs/tags/$TAG" >/dev/null && { echo "$TAG already exists, bump firmware/version.txt"; exit 1; }
tools/build.sh
source ~/esp/esp-idf-v5.5.7/export.sh >/dev/null 2>&1
espsecure.py verify_signature --version 2 --keyfile firmware/signing_key.pem firmware/build/everyday-stick.bin | grep -q "verification successful" \
  || { echo "signature check failed"; exit 1; }
BIN=firmware/build/everyday-stick.bin
shasum -a 256 "$BIN" | sed 's#firmware/build/##' > firmware/build/everyday-stick.bin.sha256
git tag -a "$TAG" -m "everyday-stick $TAG"
git push -q origin HEAD "$TAG"
gh release create "$TAG" "$BIN" firmware/build/everyday-stick.bin.sha256 --title "everyday-stick $TAG" --notes "${NOTES:-Firmware $TAG. Install over the air (SYSTEM > OTA) or over USB (tools/flash.sh).}"
echo "released $TAG"
