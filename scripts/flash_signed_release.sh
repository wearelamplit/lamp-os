#!/usr/bin/env bash
# Flash a release image over USB onto an existing lamp or a new board. The
# partition table on the board, read before anything is written, picks which:
#
#   matches the image's table        update: app0 (firmware) + spiffs (web config
#                                    UI) only, so NVS (name/colors/adoption) stays
#   blank, or Espressif's factory AT full install: the whole image at 0x0, which
#                                    replaces everything on the board
#   anything else                    stop, nothing written; FULL=1 wipes it
#
# An update also erases otadata. Mesh OTA is A/B: it writes the inactive app
# slot and flips otadata (app0<->app1), so a lamp that last OTA-booted app1
# would keep booting app1 and never see the new app0. The erase forces the
# bootloader back to ota_0. otadata (@0xE000) is separate from nvs (@0x9000).
#
# Usage: VARIANT=standard PORT=/dev/cu.usbserial-0 RELEASE_TAG=beta scripts/flash_signed_release.sh
#
# Env vars:
#   VARIANT      lamp variant: standard (default) or snafu
#   PORT         esptool upload port (set it if multiple boards are attached;
#                unset, esptool picks one and the whole run stays on it)
#   BAUD         esptool baud rate (default 460800)
#   FULL         1 forces a full install, wiping whatever the board holds
#   RELEASE_TAG  GitHub release tag to pull from: beta (default), stable or a version tag such as v1.3.0
#   IMAGE        flash this local distribution.bin, skip the download (used for
#                a locally-built signed variant with no release asset, e.g. loaf)
#   CACHE_DIR    where version-tag downloads are cached, one file per variant and
#                tag: release-<variant>-<tag>.bin, any "/" in the tag becomes "_"
#                (default ~/.cache/lamp-os). The name stays clear of the
#                distribution-*.bin local builds that flash_prebuilt.sh picks.
#   REFRESH      set to re-download a cached version-tag image; a failed refresh
#                errors and keeps the cached image
#
# Rolling tags (anything not starting with v and a digit, e.g. beta and stable) are downloaded on every
# run into a temporary file that is deleted on exit, and never fall back to an old
# copy, so offline they fail. A vX.Y.Z image is immutable, so it is cached.
#
# For people WITHOUT the signing key: downloads a prebuilt image, never builds
# or signs. Requires: curl, dd, esptool (on PATH, as a python3 module or in
# PlatformIO's penv).

set -euo pipefail

VARIANT="${VARIANT:-standard}"
RELEASE_TAG="${RELEASE_TAG:-beta}"
ASSET="distribution-${VARIANT}.bin"
REPO="wearelamplit/lamp-os"
URL="https://github.com/${REPO}/releases/download/${RELEASE_TAG}/${ASSET}"
CACHE_DIR="${CACHE_DIR:-$HOME/.cache/lamp-os}"
CACHED="$CACHE_DIR/release-${VARIANT}-${RELEASE_TAG//\//_}.bin"
ROLLING=1
case "$RELEASE_TAG" in v[0-9]*) ROLLING="" ;; esac
DOWNLOAD=""
WORK="$(mktemp -d "${TMPDIR:-/tmp}/lamp-flash-XXXXXX")"
cleanup() { rm -rf "$WORK" ${DOWNLOAD:+"$DOWNLOAD"}; }
trap cleanup EXIT

# Array form so a binary path with a space in it survives.
PIO_ESPTOOL="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/penv/bin/esptool"
if command -v esptool >/dev/null 2>&1; then
  ESPTOOL=( "$(command -v esptool)" )
elif python3 -c 'import esptool' >/dev/null 2>&1; then
  ESPTOOL=( python3 -m esptool )
elif [ -x "$PIO_ESPTOOL" ]; then
  ESPTOOL=( "$PIO_ESPTOOL" )
else
  echo "ERROR: esptool not found on PATH, as a python3 module or at ${PIO_ESPTOOL}." >&2
  echo "       Install it with: pip install esptool" >&2
  exit 1
fi

# otadata offset+size from the partition table, not hardcoded, so a repartition
# can't silently desync this erase.
PARTITIONS_CSV="$(cd "$(dirname "${BASH_SOURCE[0]}")/../software/lamp-os" && pwd)/partitions.csv"
read -r OTADATA_OFF OTADATA_SIZE < <(
  awk -F',' '{gsub(/[ \t]/,"")} $3=="ota" && $2=="data" { print $4, $5 }' "$PARTITIONS_CSV"
)
if [ -z "${OTADATA_OFF:-}" ] || [ -z "${OTADATA_SIZE:-}" ]; then
  echo "ERROR: could not derive otadata offset/size from ${PARTITIONS_CSV}." >&2
  exit 1
fi

# A short image would dd garbage past its end into the flashed regions.
require_full_image() {
  local size
  size="$(wc -c < "$1")"
  if [ "$size" -lt $((0x400000)) ]; then
    echo "ERROR: image is ${size} bytes, expected at least 4 MiB (0x400000)." >&2
    exit 1
  fi
}

if [ -n "${IMAGE:-}" ]; then
  if [ ! -s "$IMAGE" ]; then
    echo "ERROR: IMAGE=${IMAGE} not found or empty." >&2
    exit 1
  fi
  IMG="$IMAGE"
  echo "[flash:release] using local image ${IMG}"
elif [ -z "$ROLLING" ] && [ -s "$CACHED" ] && [ -z "${REFRESH:-}" ]; then
  IMG="$CACHED"
  echo "[flash:release] using cached image ${IMG} (release '${RELEASE_TAG}'; REFRESH=1 to re-download)"
else
  mkdir -p "$CACHE_DIR"
  DOWNLOAD="$(mktemp "$CACHE_DIR/.download-XXXXXX")"
  echo "[flash:release] downloading ${ASSET} from release '${RELEASE_TAG}' (${REPO})"
  if ! curl -fSL --retry 3 -o "$DOWNLOAD" "$URL"; then
    if [ -z "$ROLLING" ] && [ -n "${REFRESH:-}" ] && [ -s "$CACHED" ]; then
      echo "ERROR: REFRESH download failed; the cached image was kept." >&2
    else
      echo "ERROR: asset '${ASSET}' not downloaded from release '${RELEASE_TAG}'." >&2
      echo "       Publish a release for tag '${RELEASE_TAG}' on GitHub, check the network, then retry." >&2
    fi
    exit 1
  fi
  require_full_image "$DOWNLOAD"
  IMG="$DOWNLOAD"
  if [ -z "$ROLLING" ]; then
    mv "$DOWNLOAD" "$CACHED"
    DOWNLOAD=""
    IMG="$CACHED"
  fi
fi

if [ ! -s "$IMG" ]; then
  echo "ERROR: image is empty." >&2
  exit 1
fi

require_full_image "$IMG"

TABLE_SIZE=4096
IMG_TABLE="$WORK/image-table.bin"
BOARD_TABLE="$WORK/board-table.bin"
dd if="$IMG" of="$IMG_TABLE" bs=4096 skip=8 count=1 2>/dev/null

# The table's 32-byte entries as hex, one per line, minus the MD5 row and blank
# rows. Garbage rows stay, so a table holding any never equals a clean one.
entries() {
  od -An -v -tx1 "$1" | tr -d ' \n' | fold -w 64 | sed -e '/^ebeb/d' -e '/^f*$/d'
}

le32() {
  local h
  h="$(printf '%08x' "$1")"
  printf '%s' "${h:6:2}${h:4:2}${h:2:2}${h:0:2}"
}

IMG_ENTRIES="$(entries "$IMG_TABLE")"

# type+subtype, offset and size of a partition the update writes or erases.
require_partition() {
  if ! grep -q "^aa50$1$(le32 "$2")$(le32 "$3")" <<<"$IMG_ENTRIES"; then
    echo "ERROR: image has no valid lamp partition table at 0x8000 (no partition at $2, size $3); nothing written." >&2
    exit 1
  fi
}

# A valid table is at most 94 rows (the bootloader reads 0xC00 bytes), a row
# holding their MD5, then 0xFF to the end.
IMG_ROWS_SIZE=$((32 * $(grep -c '' <<<"$IMG_ENTRIES")))
if command -v md5sum >/dev/null 2>&1; then MD5=( md5sum ); else MD5=( md5 -q ); fi
IMG_MD5="$(head -c "$IMG_ROWS_SIZE" "$IMG_TABLE" | "${MD5[@]}" | cut -c 1-32)"
IMG_MD5_ROW="$(od -An -v -tx1 -j "$IMG_ROWS_SIZE" -N 32 "$IMG_TABLE" | tr -d ' \n')"
IMG_TAIL="$(tail -c +$((IMG_ROWS_SIZE + 33)) "$IMG_TABLE" | LC_ALL=C tr -d '\377' | wc -c)"
# True when a row ends past the lamp's 4 MiB of flash.
past_flash_end() {
  local e
  while read -r e; do
    [ $((0x${e:14:2}${e:12:2}${e:10:2}${e:8:2} + 0x${e:22:2}${e:20:2}${e:18:2}${e:16:2})) -le $((0x400000)) ] || return 0
  done <<<"$IMG_ENTRIES"
  return 1
}
if grep -qv '^aa50' <<<"$IMG_ENTRIES" || [ "$IMG_TAIL" -ne 0 ] || [ "$IMG_ROWS_SIZE" -gt $((94 * 32)) ] || past_flash_end ||
   [ "$IMG_MD5_ROW" != "ebebffffffffffffffffffffffffffff${IMG_MD5}" ]; then
  echo "ERROR: image has no valid partition table at 0x8000; nothing written." >&2
  exit 1
fi
require_partition 0010 0x10000 0x1e0000
require_partition 0182 0x3d0000 0x30000
require_partition 0100 "$OTADATA_OFF" "$OTADATA_SIZE"

PORT_ARG=()
[ -n "${PORT:-}" ] && PORT_ARG=(--port "$PORT")
esp() {
  "${ESPTOOL[@]}" ${PORT_ARG[@]+"${PORT_ARG[@]}"} --chip esp32 --baud "${BAUD:-460800}" "$@"
}

echo "[flash:release] reading the board's partition table..."
if ! esp read_flash 0x8000 "$TABLE_SIZE" "$BOARD_TABLE" | tee "$WORK/read.log" ||
   ! [ "$(wc -c < "$BOARD_TABLE")" -eq "$TABLE_SIZE" ]; then
  echo "ERROR: could not read the board's partition table; nothing written." >&2
  echo "       Check the cable and PORT, or try a lower BAUD (e.g. BAUD=115200)." >&2
  exit 1
fi

# Autodetect prints one "Serial port <path>" line per port it tries (esptool v5
# adds a colon) and stops at the first that connects.
if [ -z "${PORT:-}" ]; then
  PORT="$(tr -d '\r' < "$WORK/read.log" | sed -n -e 's/:$//' -e 's/^Serial port //p' | tail -n 1)"
  if [ -z "$PORT" ]; then
    echo "ERROR: could not tell which port esptool used; nothing written. Set PORT and retry." >&2
    exit 1
  fi
  PORT_ARG=(--port "$PORT")
fi

BOARD_ENTRIES="$(entries "$BOARD_TABLE")"
NONBLANK="$(LC_ALL=C tr -d '\377' < "$BOARD_TABLE" | wc -c)"
AT_CUSTOMIZE="61745f637573746f6d697a65"
if [ "${FULL:-}" = 1 ]; then
  WHY="FULL=1"
elif [ "$BOARD_ENTRIES" = "$IMG_ENTRIES" ]; then
  WHY=""
elif [ "$NONBLANK" -eq 0 ]; then
  WHY="new board, blank partition table"
elif grep -Eq "^aa50.{20}${AT_CUSTOMIZE}(00)+" <<<"$BOARD_ENTRIES"; then
  WHY="new board, Espressif factory AT firmware"
else
  echo "ERROR: the board on ${PORT} holds a partition table this image does not match; nothing written." >&2
  echo "       It may be an older lamp or other firmware with settings on it." >&2
  echo "       FULL=1 wipes the board, settings included, and does a full install." >&2
  exit 1
fi

SRC_DESC="${IMAGE:-${VARIANT}/${RELEASE_TAG}}"
if [ -n "$WHY" ]; then
  echo "[flash:release] FULL INSTALL on ${PORT} (${WHY}): this replaces everything on the board, settings included."
  if ! esp write_flash 0x0 "$IMG"; then
    echo "ERROR: the full install did not finish. Rerun with FULL=1." >&2
    exit 1
  fi
  echo "[flash:release] done: ${SRC_DESC} installed on a clean board."
  exit 0
fi

# Carve app0 (0x10000, len 0x1e0000) and spiffs (0x3d0000, len 0x30000) out of
# the merged image, in 4096-byte blocks.
dd if="$IMG" of="$WORK/app0.bin"   bs=4096 skip=16  count=480 2>/dev/null
dd if="$IMG" of="$WORK/spiffs.bin" bs=4096 skip=976 count=48  2>/dev/null

echo "[flash:release] updating firmware (app0 @0x10000) + spiffs (@0x3d0000) on ${PORT}; NVS preserved..."
esp write_flash 0x10000 "$WORK/app0.bin" 0x3d0000 "$WORK/spiffs.bin"

echo "[flash:release] resetting otadata (${OTADATA_OFF}+${OTADATA_SIZE}) so the bootloader boots ota_0 (app0)..."
esp erase_region "$OTADATA_OFF" "$OTADATA_SIZE"

echo "[flash:release] done: lamp updated to ${SRC_DESC}, name/colors/adoption kept."
