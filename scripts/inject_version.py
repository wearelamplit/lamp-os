#!/usr/bin/env python3
"""PIO pre-build hook: inject the firmware version from the root VERSION file.

Single version source for both lamp and wisp firmware. The root VERSION file
holds one `MAJOR.MINOR.PATCH` line; this hook parses it and injects
`-D LAMP_FW_MAJOR/MINOR/PATCH`, which both version.hpp files derive
FIRMWARE_VERSION from. Bumping a release = edit one file.

It also injects `-D LAMP_FW_BUILD_ID=0x<16 hex>ULL`, the build id the signers
put in FS image descriptors (sign_firmware.build_id: the first 8 bytes of the
HEAD commit SHA, big-endian in the literal).

Wired from each component's platformio.ini as:
  extra_scripts =
    pre:../../scripts/inject_version.py
"""

import sys
from pathlib import Path

Import("env")  # SCons / PIO global

# `__file__` isn't defined when SCons execs this script, so derive the repo
# root from $PROJECT_DIR (software/<component>; its parent's parent is repo).
REPO_ROOT = Path(env.subst("$PROJECT_DIR")).resolve().parent.parent
VERSION_PATH = REPO_ROOT / "VERSION"

if not VERSION_PATH.exists():
    sys.exit(f"[inject_version] FATAL: VERSION file not found at {VERSION_PATH}")

raw = VERSION_PATH.read_text().strip()
parts = raw.split(".")
if len(parts) != 3 or not all(p.isdigit() for p in parts):
    sys.exit(
        f"[inject_version] FATAL: malformed VERSION {raw!r} in {VERSION_PATH} "
        f"(expected MAJOR.MINOR.PATCH)"
    )

major, minor, patch = (int(p) for p in parts)
sys.path.insert(0, str(REPO_ROOT / "scripts"))
import sign_firmware  # noqa: E402

build_id = sign_firmware.build_id(REPO_ROOT).hex()

env.Append(CPPDEFINES=[
    ("LAMP_FW_MAJOR", major),
    ("LAMP_FW_MINOR", minor),
    ("LAMP_FW_PATCH", patch),
    ("LAMP_FW_BUILD_ID", f"0x{build_id}ULL"),
])
print(f"[inject_version] LAMP_FW={major}.{minor}.{patch} LAMP_FW_BUILD_ID={build_id}")
