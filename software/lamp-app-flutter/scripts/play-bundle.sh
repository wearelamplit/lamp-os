#!/usr/bin/env bash
# Build the release app bundle (.aab) for Google Play.
# Version name: the repo's root VERSION (MAJOR.MINOR.PATCH).
# Version code: MAJOR*1000000 + MINOR*10000 + PATCH*100 + REBUILD, so every
# release outranks the last and REBUILD (0..99, default 0) re-uploads one VERSION.
# Usage: [REBUILD=n] play-bundle.sh
set -euo pipefail
app=$(cd "$(dirname "$0")/.." && pwd)
die() { echo "app:bundle: $*" >&2; exit 1; }

version_file=$app/../../VERSION
[ -f "$version_file" ] && [ -r "$version_file" ] || die "VERSION is missing or unreadable at the repo root"
# macOS sed aborts on a NUL byte, so refuse one before sed reads the file.
LC_ALL=C tr -d '\000' <"$version_file" | cmp -s - "$version_file" || die "VERSION holds a NUL byte"
name=$(LC_ALL=C sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' -e '/^$/d' "$version_file")
[[ $name =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]] ||
  die "VERSION '$name' is not MAJOR.MINOR.PATCH (whole numbers, no leading zeros)"
major=${BASH_REMATCH[1]} minor=${BASH_REMATCH[2]} patch=${BASH_REMATCH[3]}
# Play caps the version code at 2100000000.
((${#major} <= 4 && ${#minor} <= 2 && ${#patch} <= 2 && major <= 2099)) ||
  die "VERSION $name is out of range: MAJOR must be 0..2099, MINOR and PATCH 0..99"
rebuild=${REBUILD:-0}
[[ $rebuild =~ ^(0|[1-9][0-9]?)$ ]] || die "REBUILD '$rebuild' must be a whole number 0..99"
code=$((major * 1000000 + minor * 10000 + patch * 100 + rebuild))
((code >= 1)) || die "version code is 0; Play needs 1 or more (set REBUILD=1)"
[ -f "$app/android/key.properties" ] ||
  die "android/key.properties is missing, so the bundle would carry the debug key Play rejects. See software/lamp-app-flutter/README.md, Publishing to Play internal testing"

cd "$app"
aab="$app/build/app/outputs/bundle/release/app-release.aab"
rm -f "$aab"
./scripts/flutter-with-commit.sh build appbundle --release --build-name="$name" --build-number="$code"
[ -f "$aab" ] || die "flutter finished but $aab is missing"
# AGP signs with apksig, which names META-INF/<NAME>.* after the key alias upper-cased
# and cut to 8 characters: the debug key androiddebugkey gives ANDROIDD.
entries=$(unzip -Z1 "$aab")
[[ $entries != *META-INF/ANDROIDD.* ]] || die "$aab is signed with the debug key, which Play rejects; check android/key.properties"
echo "bundle:      $aab"
echo "versionName: $name"
echo "versionCode: $code"
