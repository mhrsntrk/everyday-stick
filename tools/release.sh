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
# The version is baked in at configure time: refuse to publish an image that does not carry it.
[ "$(strings firmware/build/everyday-stick.bin | grep -cx "$VER")" -gt 0 ] || { echo "image does not carry version $VER"; exit 1; }
source ~/esp/esp-idf-v5.5.7/export.sh >/dev/null 2>&1
espsecure.py verify_signature --version 2 --keyfile firmware/signing_key.pem firmware/build/everyday-stick.bin | grep -q "verification successful" \
  || { echo "signature check failed"; exit 1; }
BIN=firmware/build/everyday-stick.bin
# Full image (bootloader + partition table + OTA data + app) for a first install at offset 0.
FULL=firmware/build/everyday-stick-full.bin
(cd firmware/build && esptool.py --chip esp32s3 merge_bin -o everyday-stick-full.bin @flash_args >/dev/null)
(cd firmware/build && shasum -a 256 everyday-stick.bin everyday-stick-full.bin) > firmware/build/SHA256SUMS
git tag -a "$TAG" -m "everyday-stick $TAG"
git push -q origin HEAD "$TAG"
HOWTO='First install over USB: `esptool.py write_flash 0 everyday-stick-full.bin`. Already installed: SYSTEM > OTA > A on the stick (it fetches everyday-stick.bin).'
gh release create "$TAG" "$BIN" "$FULL" firmware/build/SHA256SUMS --title "everyday-stick $TAG" --notes "${NOTES:-Firmware $TAG.}

$HOWTO"
echo "released $TAG"
