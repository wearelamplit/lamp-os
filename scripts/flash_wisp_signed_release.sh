#!/usr/bin/env bash
# Download the signed wisp release image and UPDATE a wisp over USB: writes only
# app0 (the signed firmware). NVS (name/config), otadata, the bootloader, and
# the partition table are never written, so they persist across the update.
#
# The wisp does not self-OTA; it always boots app0, so a plain app0 write is the
# whole update. A truly blank wisp (no valid bootloader/partitions) needs a full
# flash via pio, not this script.
#
# Usage: PORT=/dev/cu.usbmodem143401 RELEASE_TAG=beta scripts/flash_wisp_signed_release.sh
#        BOARD=s3eth PORT=/dev/cu.usbmodem112101 scripts/flash_wisp_signed_release.sh
#
# Env vars:
#   BOARD        c6 (default, the Seeed XIAO ESP32-C6, asset wisp-firmware-signed.bin)
#                or s3eth (the Waveshare ESP32-S3-ETH, asset wisp-firmware-s3eth-signed.bin)
#   PORT         esptool upload port (required if multiple boards attached)
#   RELEASE_TAG  GitHub release tag to pull from: beta (default) or a version tag such as v1.3.0
#   IMAGE        flash this local signed image for BOARD, skip the download (a
#                locally built signed image)
#
# Refuses an image whose header names another chip than BOARD's, and esptool
# (--chip per BOARD) refuses a connected board of another chip.
#
# For people WITHOUT the signing key: downloads a prebuilt image, never builds
# or signs. Requires: curl, esptool (pip install esptool).

set -euo pipefail

RELEASE_TAG="${RELEASE_TAG:-beta}"
BOARD="${BOARD:-c6}"
# CHIP_ID is the chip id field of the ESP app image header (esptool's IMAGE_CHIP_ID).
case "$BOARD" in
  c6)    ASSET="wisp-firmware-signed.bin";       CHIP="esp32c6"; CHIP_ID=13 ;;
  s3eth) ASSET="wisp-firmware-s3eth-signed.bin"; CHIP="esp32s3"; CHIP_ID=9 ;;
  *)
    echo "ERROR: BOARD=${BOARD} is not a wisp board; use c6 or s3eth." >&2
    exit 1
    ;;
esac
REPO="wearelamplit/lamp-os"
URL="https://github.com/${REPO}/releases/download/${RELEASE_TAG}/${ASSET}"
APP0_OFFSET="0x10000"
APP0_SIZE=$((0x1E0000))
TMPFILE="$(mktemp -t wisp-fw-XXXX.bin)"
# Prefer the esptool binary on PATH, else the module form (pip installs the
# module but not always the console script). Array form so a binary path with a
# space in it survives.
if command -v esptool >/dev/null 2>&1; then
  ESPTOOL=( "$(command -v esptool)" )
else
  ESPTOOL=( python3 -m esptool )
fi

cleanup() { rm -f "$TMPFILE"; }
trap cleanup EXIT

if [ -n "${IMAGE:-}" ]; then
  if [ ! -s "$IMAGE" ]; then
    echo "ERROR: IMAGE=${IMAGE} not found or empty." >&2
    exit 1
  fi
  cp "$IMAGE" "$TMPFILE"
else
  echo "[wisp:flash:release] downloading ${ASSET} from release '${RELEASE_TAG}' (${REPO})"
  if ! curl -fSL --retry 3 -o "${TMPFILE}" "${URL}"; then
    echo "ERROR: asset '${ASSET}' not found in release '${RELEASE_TAG}'." >&2
    echo "       Publish a release for tag '${RELEASE_TAG}' on GitHub, then retry." >&2
    [ "$BOARD" = c6 ] || echo "       Releases made before ${ASSET} was added carry no image for BOARD=${BOARD}." >&2
    exit 1
  fi
fi

if [ ! -s "$TMPFILE" ]; then
  echo "ERROR: downloaded file is empty." >&2
  exit 1
fi

# esp_image_header_t: magic 0xE9 at byte 0, uint16 LE chip id at bytes 12-13.
read -r MAGIC _ _ _ _ _ _ _ _ _ _ _ ID_LO ID_HI < <(od -An -v -tu1 -N14 "$TMPFILE")
if [ "${MAGIC:-}" != 233 ] || [ "$(( ID_LO + 256 * ID_HI ))" != "$CHIP_ID" ]; then
  echo "ERROR: the image is not an ${CHIP} app image (BOARD=${BOARD}); nothing written." >&2
  exit 1
fi

# A larger image would overrun app0 into app1.
IMG_SIZE="$(wc -c < "$TMPFILE")"
if [ "$IMG_SIZE" -gt "$APP0_SIZE" ]; then
  echo "ERROR: image is ${IMG_SIZE} bytes, larger than app0 (${APP0_SIZE})." >&2
  exit 1
fi

echo "[wisp:flash:release] updating firmware (app0 @${APP0_OFFSET}); NVS/config preserved..."
PORT_ARG=()
[ -n "${PORT:-}" ] && PORT_ARG=(--port "$PORT")
"${ESPTOOL[@]}" ${PORT_ARG[@]+"${PORT_ARG[@]}"} --chip "$CHIP" --baud 921600 write_flash \
  "${APP0_OFFSET}" "$TMPFILE"

echo "[wisp:flash:release] done — wisp updated to ${IMAGE:-${RELEASE_TAG}}, name/config kept."
