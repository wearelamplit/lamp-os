"""Static and stubbed checks for release workflows, the release-flash cache, build cache config and docs.
Run: python3 -m unittest discover -s scripts/tests"""
import configparser, hashlib, json, os, re, shutil, signal, stat, struct, subprocess, tempfile, time, unittest, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WF = ROOT / ".github/workflows"


class ReleaseWorkflows(unittest.TestCase):
    def test_every_release_workflow_ships_the_wisp_image(self):
        paths = sorted(WF.glob("release*.yml"))
        self.assertLessEqual({"release.yml", "release-beta.yml"}, {p.name for p in paths})
        for p in paths:
            text = p.read_text()
            self.assertIn("name: wisp-firmware", text, p.name)
            self.assertIn("release/wisp-firmware-signed.bin", text.split("files:")[-1], p.name)
            self.assertRegex(text, r"mv signed/wisp/firmware-signed\.bin\s+release/wisp-firmware-signed\.bin", p.name)

    def test_every_release_workflow_ships_the_s3eth_wisp_image_under_its_own_name(self):
        for p in sorted(WF.glob("release*.yml")):
            text = p.read_text()
            self.assertRegex(text, r"name: wisp-firmware-s3eth\n\s+path: signed/wisp-s3eth\n", p.name)
            self.assertIn("release/wisp-firmware-s3eth-signed.bin", text.split("files:")[-1], p.name)
            self.assertRegex(text, r"mv signed/wisp-s3eth/firmware-signed\.bin\s+release/wisp-firmware-s3eth-signed\.bin",
                             p.name)

    def test_each_wisp_board_env_uploads_under_the_artifact_the_releases_download(self):
        build = (WF / "build.yml").read_text()
        legs = re.findall(r"- board: (\w+)\n\s+pio_env: (\w+)\n\s+artifact: ([\w-]+)\n", build)
        self.assertEqual(sorted((b, e) for b, e, _ in legs), [("c6", "seeed_xiao_esp32_c6"),
                                                              ("s3eth", "waveshare_esp32_s3_eth")])
        for p in sorted(WF.glob("release*.yml")):
            downloaded = set(re.findall(r"uses: actions/download-artifact@v4\n\s+with:\n\s+name: ([\w-]+)\n",
                                        p.read_text()))
            for board, _, artifact in legs:
                self.assertIn(artifact, downloaded, (p.name, board))
        self.assertIn("run: pio run --environment ${{ matrix.pio_env }}", build)
        self.assertIn("name: ${{ matrix.artifact }}", build)
        self.assertIn("build/${{ matrix.pio_env }}/firmware-signed.bin", build)

    def test_ci_compiles_both_wisp_boards(self):
        text = (WF / "lamp-os-ci.yml").read_text()
        self.assertIn("run: npm run wisp:build\n", text)
        self.assertIn("run: npm run wisp:build:s3eth\n", text)

    def test_a_tag_release_redeploys_the_site_from_main(self):
        text = (WF / "release.yml").read_text()
        site = re.search(r"^  site:\n((?:    .*\n|\n)*)", text, re.M)
        self.assertIsNotNone(site)
        self.assertRegex(site.group(1), r"needs: publish\n")
        self.assertRegex(site.group(1), r"actions: write\n")
        self.assertRegex(site.group(1), r"gh workflow run pages\.yml --ref main ")
        self.assertRegex((WF / "pages.yml").read_text(), r"\n  workflow_dispatch:")


GH_STUB = """#!/bin/sh
echo "$*" >> "$GH_LOG"
if [ -n "$GH_FAIL" ]; then echo "HTTP 502" >&2; exit 1; fi
echo "$GH_TAG"
"""


class SiteVersionStamp(unittest.TestCase):
    STEP = "name: Stamp stable manifest version from the Latest release"

    @classmethod
    def stamp_script(cls):
        text = (WF / "pages.yml").read_text()
        body = re.compile(r"^( +)run: \|\n((?:\1  .*\n|\n)*)", re.M).search(text, text.index(cls.STEP))
        return "".join(l[len(body.group(1)) + 2:] + "\n" for l in body.group(2).splitlines())

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        (self.tmp / "docs/update-site").mkdir(parents=True)
        (self.tmp / "runner").mkdir()
        self.manifest = self.tmp / "docs/update-site/manifest_format.json"
        shutil.copy(ROOT / "docs/update-site/manifest_format.json", self.manifest)
        self.before = self.manifest.read_bytes()
        gh = self.tmp / "bin/gh"
        gh.parent.mkdir()
        gh.write_text(GH_STUB)
        gh.chmod(0o755)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def stamp(self, tag, fail=False):
        env = dict(os.environ, PATH=f"{self.tmp / 'bin'}:{os.environ['PATH']}", GH_TAG=tag, GH_FAIL="1" if fail else "",
                   GH_LOG=str(self.tmp / "gh.log"), GITHUB_REPOSITORY="owner/repo", RUNNER_TEMP=str(self.tmp / "runner"))
        return subprocess.run(["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", self.stamp_script()],
                              cwd=self.tmp, env=env, capture_output=True, text=True)

    def test_stamps_the_latest_release_version(self):
        r = self.stamp("v2.10.0")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(self.manifest.read_text())["version"], "2.10.0")
        self.assertIn("repos/owner/repo/releases/latest", (self.tmp / "gh.log").read_text())

    def test_keeps_every_other_field(self):
        self.stamp("v2.10.0")
        before, after = json.loads(self.before), json.loads(self.manifest.read_text())
        before.pop("version"), after.pop("version")
        self.assertEqual(before, after)

    def test_a_failed_or_malformed_read_fails_and_leaves_the_manifest(self):
        for tag, fail in (("v2.10.0", True), ("", False), ("beta", False), ("v2.10.0-rc1", False), ("null", False)):
            r = self.stamp(tag, fail)
            self.assertNotEqual(r.returncode, 0, (tag, fail))
            self.assertEqual(self.manifest.read_bytes(), self.before, (tag, fail))

    def test_stamp_runs_before_the_site_is_uploaded(self):
        text = (WF / "pages.yml").read_text()
        self.assertLess(text.index("actions/checkout@"), text.index(self.STEP))
        self.assertLess(text.index(self.STEP), text.index("actions/upload-pages-artifact@"))


class BuildCache(unittest.TestCase):
    def test_build_cache_dir_only_in_platformio_section(self):
        cp = configparser.RawConfigParser(strict=False)
        cp.read(ROOT / "software/lamp-os/platformio.ini")
        for sec in cp.sections():
            if sec != "platformio":
                self.assertFalse(cp.has_option(sec, "build_cache_dir"), sec)

    def test_no_global_build_cache(self):
        cp = configparser.RawConfigParser(strict=False)
        cp.read(ROOT / "software/lamp-os/platformio.ini")
        self.assertFalse(cp.has_option("platformio", "build_cache_dir"))

    def test_no_not_set_sentinels_in_custom_sdkconfig(self):
        text = (ROOT / "software/lamp-os/platformio.ini").read_text()
        self.assertNotRegex(text, r"(?m)^\s*# CONFIG_\w+ is not set")


class Docs(unittest.TestCase):
    def test_docs_do_not_deny_the_stable_tag(self):
        for p in (ROOT / "CLAUDE.md", ROOT / "docs/dev/environment/setup.md"):
            self.assertNotRegex(p.read_text(), r"no\s+[`\"]?stable[`\"]?\s+tag", p.name)


def partition_row(kind, subtype, offset, size, label):
    """One esp_partition_info_t: magic, type, subtype, offset, size, 16-byte label, flags."""
    return struct.pack("<HBBII16sI", 0x50AA, kind, subtype, offset, size, label, 0)


def table_sector(*rows):
    return b"".join(rows).ljust(4096, b"\xff")


def with_md5(*rows):
    body = b"".join(rows)
    return table_sector(body, b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(body).digest())


# The table sector of the published distribution-standard.bin v1.3.10, MD5 row included.
LAMP_TABLE = table_sector(bytes.fromhex(
    "aa50010200900000005000006e76730000000000000000000000000000000000"
    "aa50010000e00000002000006f74616461746100000000000000000000000000"
    "aa5000100000010000001e006170703000000000000000000000000000000000"
    "aa50001100001f0000001e006170703100000000000000000000000000000000"
    "aa50018200003d00000003007370696666730000000000000000000000000000"
    "ebebffffffffffffffffffffffffffff3e74a399f8859c234514de43eeb7924c"))
BLANK_TABLE = b"\xff" * 4096
AT_TABLE = table_sector(
    partition_row(1, 1, 0xF000, 0x1000, b"phy_init"), partition_row(1, 0, 0x10000, 0x2000, b"otadata"),
    partition_row(1, 2, 0x12000, 0xE000, b"nvs"), partition_row(0x40, 0, 0x20000, 0xE0000, b"at_customize"),
    partition_row(0, 0x10, 0x100000, 0x180000, b"ota_0"), partition_row(0, 0x11, 0x280000, 0x180000, b"ota_1"))
# Arduino's default 4 MB layout: the lamp's nvs, otadata and app0 offset, other sizes.
ARDUINO_TABLE = table_sector(
    partition_row(1, 2, 0x9000, 0x5000, b"nvs"), partition_row(1, 0, 0xE000, 0x2000, b"otadata"),
    partition_row(0, 0x10, 0x10000, 0x140000, b"app0"), partition_row(0, 0x11, 0x150000, 0x140000, b"app1"),
    partition_row(1, 0x82, 0x290000, 0x170000, b"spiffs"))


def lamp_image(fill, table=LAMP_TABLE):
    return fill * 0x8000 + table + fill * (0x400000 - 0x9000)


STUB_CURL = """#!/bin/bash
# stub: writes a 4 MiB image of $STUB_FILL around $STUB_TABLE to the -o target; STUB_GET_FAIL fails after a partial write,
# STUB_GET_SLEEP stalls after one
out=""
while [ $# -gt 0 ]; do case "$1" in -o) out="$2"; shift;; esac; shift; done
echo x >> "$STUB_LOG"
[ "${STUB_GET_FAIL:-}" = 1 ] && { echo partial > "$out"; exit 18; }
[ "${STUB_GET_SLEEP:-}" = 1 ] && { echo partial > "$out"; sleep 30; }
[ "${STUB_SHORT:-}" = 1 ] && { echo short > "$out"; exit 0; }
[ "${STUB_SHORT:-}" = 2 ] && { head -c 4194303 /dev/zero > "$out"; exit 0; }
{ head -c 32768 /dev/zero | tr '\\0' "$STUB_FILL"; cat "$STUB_TABLE"
  head -c 4157440 /dev/zero | tr '\\0' "$STUB_FILL"; } > "$out"
"""


ESPTOOL_STUB = """#!/bin/bash
# stub: logs its name and arguments; read_flash prints $ESP_SAYS and copies $ESP_BOARD to the output file;
# records the first byte of the file written at 0x10000 into $ESP_OUT and, given $ESP_KEEP, copies each
# written file there, named by its address; ESP_FAIL names a command that fails
echo "$(basename "$0") $*" >> "$ESP_LOG"
args=" $* "
for last; do :; done
case "$args" in *" read_flash "*) printf '%b' "$ESP_SAYS"; cp "$ESP_BOARD" "$last";; esac
case "$args" in *" ${ESP_FAIL:-none} "*) exit 2;; esac
while [ $# -gt 0 ]; do
  [ "$1" = 0x10000 ] && head -c1 "$2" > "$ESP_OUT"
  case "${ESP_KEEP:+$1}" in 0x*) [ -f "${2:-}" ] && cp "$2" "$ESP_KEEP/$1";; esac
  shift
done
exit 0
"""


class FlashStubs(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.TemporaryDirectory()
        d = Path(self.d.name)
        (d / "bin").mkdir()
        for n, body in (("curl", STUB_CURL), ("esptool", ESPTOOL_STUB)):
            f = d / "bin" / n
            f.write_text(body)
            f.chmod(f.stat().st_mode | stat.S_IEXEC)
        self.cache = d / "cache"
        self.log = d / "curl.log"
        self.log.write_text("")
        self.esp_log, self.board, self.img_table = d / "esp.log", d / "board.bin", d / "table.bin"
        self.esp_log.write_text("")
        self.board.write_bytes(LAMP_TABLE)
        self.img_table.write_bytes(LAMP_TABLE)

    def tearDown(self):
        self.d.cleanup()

    def env(self, fill, tag, **extra):
        knobs = ("PORT", "BAUD", "FULL", "IMAGE", "VARIANT", "REFRESH", "PLATFORMIO_CORE_DIR")
        env = {k: v for k, v in os.environ.items() if k not in knobs}
        env.update(PATH=f"{self.d.name}/bin:{env['PATH']}", HOME=self.d.name, CACHE_DIR=str(self.cache),
                   STUB_FILL=fill, STUB_LOG=str(self.log), STUB_TABLE=str(self.img_table),
                   ESP_OUT=str(Path(self.d.name) / "flashed"), ESP_LOG=str(self.esp_log), ESP_BOARD=str(self.board),
                   ESP_SAYS="Serial port /stub/a:\\n", RELEASE_TAG=tag)
        return dict(env, **extra)

    def run_flash(self, fill, tag="beta", ok=True, **extra):
        r = subprocess.run(["bash", str(ROOT / "scripts/flash_signed_release.sh")], env=self.env(fill, tag, **extra),
                           capture_output=True, text=True)
        self.assertEqual(r.returncode == 0, ok, r.stderr)
        return r


class FlashCache(FlashStubs):
    def cache_files(self):
        return sorted(p.name for p in self.cache.iterdir()) if self.cache.exists() else []

    def curl_calls(self):
        return len(self.log.read_text().split())

    def flashed(self):
        return (Path(self.d.name) / "flashed").read_bytes()

    def seed(self, tag, byte=b"O"):
        self.cache.mkdir(exist_ok=True)
        f = self.cache / f"release-standard-{tag}.bin"
        f.write_bytes(lamp_image(byte))
        return f

    def test_rolling_tag_downloads_despite_cached_file(self):
        old = self.seed("beta")
        self.run_flash("N")
        self.assertEqual(self.curl_calls(), 1)
        self.assertEqual(old.read_bytes()[:1], b"O")
        self.assertEqual(self.flashed(), b"N")

    def test_rolling_tag_flashes_the_fresh_download(self):
        self.seed("beta")
        self.run_flash("N")
        self.assertEqual(self.flashed(), b"N")

    def test_rolling_tag_leaves_no_file_after_success(self):
        self.run_flash("N", tag="stable")
        self.assertEqual(self.cache_files(), [])

    def test_rolling_tag_failure_errors_and_leaves_no_file(self):
        r = self.run_flash("N", ok=False, STUB_GET_FAIL="1")
        self.assertIn("not downloaded", r.stderr)
        self.assertEqual(self.cache_files(), [])

    def test_rolling_tag_failure_never_falls_back_to_cache(self):
        self.seed("beta")
        self.run_flash("N", ok=False, STUB_GET_FAIL="1")

    def test_version_tag_downloads_once_then_reuses_cache(self):
        self.run_flash("A", tag="v1.3.0")
        self.assertEqual(self.cache_files(), ["release-standard-v1.3.0.bin"])
        self.run_flash("B", tag="v1.3.0")
        self.assertEqual(self.curl_calls(), 1)
        self.assertEqual((self.cache / "release-standard-v1.3.0.bin").read_bytes()[:1], b"A")
        self.assertEqual(self.flashed(), b"A")

    def test_short_download_is_rejected_and_never_cached(self):
        img = self.seed("v1.3.0", b"A")
        r = self.run_flash("B", tag="v1.3.0", REFRESH="1", ok=False, STUB_SHORT="1")
        self.assertIn("expected at least 4 MiB", r.stderr)
        self.assertEqual(self.cache_files(), [img.name])
        self.assertEqual(img.read_bytes()[:1], b"A")

    def test_image_one_byte_short_of_4_mib_is_rejected(self):
        self.run_flash("B", tag="v1.3.0", STUB_SHORT="2", ok=False)

    def test_short_first_download_is_not_cached(self):
        self.run_flash("B", tag="v1.3.0", STUB_SHORT="1", ok=False)
        self.assertEqual(self.cache_files(), [])

    def test_version_tag_refresh_replaces_cache(self):
        self.run_flash("A", tag="v1.3.0")
        self.run_flash("B", tag="v1.3.0", REFRESH="1")
        self.assertEqual((self.cache / "release-standard-v1.3.0.bin").read_bytes()[:1], b"B")
        self.assertEqual(len(self.cache_files()), 1)

    def test_failed_version_refresh_keeps_cache_and_errors(self):
        self.run_flash("A", tag="v1.3.0")
        r = self.run_flash("B", tag="v1.3.0", REFRESH="1", ok=False, STUB_GET_FAIL="1")
        self.assertIn("cached image was kept", r.stderr)
        self.assertEqual(self.cache_files(), ["release-standard-v1.3.0.bin"])
        self.assertEqual((self.cache / "release-standard-v1.3.0.bin").read_bytes()[:1], b"A")

    def test_failed_first_version_download_errors_and_leaves_no_file(self):
        r = self.run_flash("A", tag="v1.3.0", ok=False, STUB_GET_FAIL="1")
        self.assertIn("not downloaded", r.stderr)
        self.assertEqual(self.cache_files(), [])

    def test_local_image_makes_no_curl_call_and_touches_nothing(self):
        img = Path(self.d.name) / "local.bin"
        img.write_bytes(lamp_image(b"L"))
        sibs = [Path(str(img) + e) for e in (".part", ".hdr", ".etag", ".dl")]
        for q in sibs:
            q.write_text("keep")
        before = sorted(os.listdir(self.d.name))
        for extra in ({}, {"REFRESH": "1"}):
            self.run_flash("B", IMAGE=str(img), **extra)
        self.assertEqual(img.read_bytes()[:1], b"L")
        self.assertEqual(self.curl_calls(), 0)
        self.assertFalse(self.cache.exists())
        self.assertEqual(sorted(os.listdir(self.d.name)), sorted(before + ["flashed"]))
        for q in sibs:
            self.assertEqual(q.read_text(), "keep", q.name)

    def test_interrupted_download_leaves_no_temp_file_and_keeps_cache(self):
        img = self.seed("v1.3.0", b"A")
        p = subprocess.Popen(["bash", str(ROOT / "scripts/flash_signed_release.sh")],
                             env=self.env("B", "v1.3.0", STUB_GET_SLEEP="1", REFRESH="1"),
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        for _ in range(100):
            if len(self.cache_files()) > 1:
                break
            time.sleep(0.1)
        self.assertEqual(len(self.cache_files()), 2)
        os.killpg(p.pid, signal.SIGTERM)
        p.wait(timeout=10)
        self.assertEqual(self.cache_files(), [img.name])
        self.assertEqual(img.read_bytes()[:1], b"A")

    def test_interrupted_rolling_download_leaves_no_temp_file(self):
        p = subprocess.Popen(["bash", str(ROOT / "scripts/flash_signed_release.sh")],
                             env=self.env("B", "beta", STUB_GET_SLEEP="1"),
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        for _ in range(100):
            if self.cache_files():
                break
            time.sleep(0.1)
        self.assertEqual(len(self.cache_files()), 1)
        os.killpg(p.pid, signal.SIGTERM)
        p.wait(timeout=10)
        self.assertEqual(self.cache_files(), [])


class FlashBoard(FlashStubs):
    """Which install the board's own partition table selects."""

    def setUp(self):
        super().setUp()
        self.img = Path(self.d.name) / "local.bin"
        self.img.write_bytes(lamp_image(b"L"))

    def flash(self, table=LAMP_TABLE, ok=True, **extra):
        self.board.write_bytes(table)
        self.esp_log.write_text("")
        return self.run_flash("L", ok=ok, **{"IMAGE": str(self.img), **extra})

    def calls(self):
        """(port, baud, command, operands) of each esptool call."""
        out = []
        for line in self.esp_log.read_text().splitlines():
            m = re.fullmatch(r"\S+ (?:--port (\S+) )?--chip esp32 --baud (\d+) (\w+) (.*)", line)
            self.assertTrue(m, line)
            out.append(m.groups())
        return out

    def assertUpdated(self):
        read, write, erase = self.calls()
        self.assertEqual((read[2], read[3].split()[:2]), ("read_flash", ["0x8000", "4096"]))
        self.assertEqual(write[2], "write_flash")
        self.assertEqual(write[3].split()[::2], ["0x10000", "0x3d0000"])
        self.assertEqual((erase[2], [int(n, 16) for n in erase[3].split()]), ("erase_region", [0xE000, 0x2000]))

    def assertInstalled(self, r):
        self.assertEqual([c[2] for c in self.calls()], ["read_flash", "write_flash"])
        self.assertEqual(self.calls()[1][3], f"0x0 {self.img}")
        self.assertIn("replaces everything on the board", r.stdout)

    def assertCommands(self, commands=("read_flash",)):
        self.assertEqual([c[2] for c in self.calls()], list(commands))

    def test_a_matching_lamp_is_updated_and_keeps_its_nvs(self):
        r = self.flash()
        self.assertUpdated()
        self.assertNotIn("replaces everything", r.stdout)

    def test_an_update_writes_the_images_own_app0_and_spiffs(self):
        blocks = b"".join(i.to_bytes(2, "little") * 2048 for i in range(1024))
        image = blocks[:0x8000] + LAMP_TABLE + blocks[0x9000:]
        self.img.write_bytes(image)
        kept = Path(self.d.name) / "kept"
        kept.mkdir()
        self.flash(ESP_KEEP=str(kept))
        self.assertEqual(sorted(p.name for p in kept.iterdir()), ["0x10000", "0x3d0000"])
        self.assertTrue((kept / "0x10000").read_bytes() == image[0x10000:0x1F0000])
        self.assertTrue((kept / "0x3d0000").read_bytes() == image[0x3D0000:0x400000])

    def test_the_md5_row_does_not_decide_a_match(self):
        self.flash(LAMP_TABLE.replace(b"\xeb\xeb", b"\xff\xff").replace(LAMP_TABLE[0xB0:0xC0], b"\xff" * 16))
        self.assertUpdated()

    def test_a_blank_board_gets_the_full_image(self):
        self.assertInstalled(self.flash(BLANK_TABLE))

    def test_a_factory_at_board_gets_the_full_image(self):
        self.assertInstalled(self.flash(AT_TABLE))

    def test_any_other_table_stops_with_nothing_written(self):
        tables = {
            "arduino": ARDUINO_TABLE,
            "one byte off blank": BLANK_TABLE[:-1] + b"\xfe",
            "zeroes": bytes(4096),
            "only an md5 row": table_sector(LAMP_TABLE[0xA0:0xC0]),
            "resized spiffs": LAMP_TABLE[:0x89] + b"\x01" + LAMP_TABLE[0x8A:],
            "missing row": table_sector(LAMP_TABLE[:0x80]),
            "extra row": table_sector(LAMP_TABLE[:0xA0], partition_row(1, 3, 0x3F0000, 0x10000, b"coredump")),
            "lamp rows then garbage": table_sector(LAMP_TABLE[:0xC0], b"\x5a" * 32),
            "at_customize outside a label": table_sector(b"at_customize".ljust(32, b"\0")),
            "at_customize in a row with a bad magic": table_sector(
                AT_TABLE[:0x60], b"\xab" + AT_TABLE[0x61:0xC0]),
            "at_customize as a label's prefix": table_sector(partition_row(1, 2, 0x9000, 0x5000, b"at_customize2")),
        }
        for name, table in tables.items():
            with self.subTest(name):
                r = self.flash(table, ok=False)
                self.assertCommands()
                self.assertIn("FULL=1 wipes the board", r.stderr)
                self.assertIn("settings", r.stderr)

    def test_only_full_1_forces_a_full_install(self):
        for value in ("0", ""):
            self.flash(ARDUINO_TABLE, ok=False, FULL=value)
            self.assertCommands()

    def test_full_forces_the_full_image_on_any_readable_board(self):
        for table in (LAMP_TABLE, ARDUINO_TABLE, bytes(4096)):
            self.assertInstalled(self.flash(table, FULL="1"))

    def test_a_failed_or_short_table_read_writes_nothing(self):
        for table, extra in ((BLANK_TABLE, {"ESP_FAIL": "read_flash"}), (BLANK_TABLE[:-1], {}), (b"", {}),
                             (LAMP_TABLE[:0xC00], {})):
            for full in ("", "1"):
                with self.subTest(len=len(table), full=full, **extra):
                    r = self.flash(table, ok=False, FULL=full, **extra)
                    self.assertCommands()
                    self.assertIn("could not read", r.stderr)

    def test_every_call_stays_on_the_port_that_answered_the_read(self):
        for eol in ("\\n", ":\\n", ":\\r\\n"):
            says = f"Found 2 serial ports...{eol}Serial port /stub/a{eol}Connecting...{eol}Serial port /stub/b{eol}Connected{eol}"
            for table, n in ((LAMP_TABLE, 3), (BLANK_TABLE, 2)):
                self.flash(table, ESP_SAYS=says)
                self.assertEqual([c[0] for c in self.calls()], [None] + ["/stub/b"] * (n - 1))

    def test_a_given_port_is_used_for_every_call(self):
        self.flash(PORT="/stub/c")
        self.assertEqual([c[0] for c in self.calls()], ["/stub/c"] * 3)

    def test_an_unknown_port_stops_with_nothing_written(self):
        for full in ("", "1"):
            r = self.flash(BLANK_TABLE, ok=False, ESP_SAYS="Connected\\n", FULL=full)
            self.assertCommands()
            self.assertIn("Set PORT", r.stderr)

    def test_an_image_without_the_lamp_table_is_refused_before_esptool_runs(self):
        rows = LAMP_TABLE[:0xA0]

        def edited(old, new):
            self.assertEqual(rows.count(bytes.fromhex(old)), 1)
            return with_md5(rows.replace(bytes.fromhex(old), bytes.fromhex(new)))

        self.assertEqual(with_md5(rows), LAMP_TABLE)
        moved_otadata = edited("00e00000", "00d00000")
        moved_app0 = edited("aa50001000000100", "aa50001000000200")
        small_spiffs = edited("00003d0000000300", "00003d0000000200")
        bad_nvs = LAMP_TABLE[:5] + b"\x91" + LAMP_TABLE[6:]
        bad_md5 = LAMP_TABLE[:0xB0] + b"\x3f" + LAMP_TABLE[0xB1:]
        for table in (b"L" * 4096, BLANK_TABLE, bytes(4096), with_md5(AT_TABLE[:0xC0]), with_md5(ARDUINO_TABLE[:0xA0]),
                      moved_otadata, moved_app0, small_spiffs, with_md5(rows, b"\x5a\x5a" + rows[2:32]),
                      bad_nvs, bad_md5, table_sector(rows), table_sector(LAMP_TABLE[:0xC0], LAMP_TABLE[0xA0:0xC0]),
                      with_md5(rows, partition_row(1, 3, 0x3F0000, 0x11000, b"coredump")),
                      with_md5(rows, rows[:32] * 90)):
            self.img.write_bytes(lamp_image(b"L", table))
            for full in ("", "1"):
                r = self.flash(BLANK_TABLE, ok=False, FULL=full)
                self.assertCommands(())
                self.assertIn("nothing written", r.stderr)

    def test_a_failed_write_is_reported(self):
        for table, says in ((LAMP_TABLE, ""), (BLANK_TABLE, "did not finish")):
            r = self.flash(table, ok=False, ESP_FAIL="write_flash")
            self.assertCommands(("read_flash", "write_flash"))
            self.assertIn(says, r.stderr)
            self.assertNotIn("done", r.stdout)

    def test_a_failed_otadata_erase_fails_the_run(self):
        r = self.flash(ok=False, ESP_FAIL="erase_region")
        self.assertCommands(("read_flash", "write_flash", "erase_region"))
        self.assertNotIn("done", r.stdout)

    def test_baud(self):
        for extra, baud in (({}, "460800"), ({"BAUD": "115200"}, "115200")):
            self.flash(**extra)
            self.assertEqual({c[1] for c in self.calls()}, {baud})

    def test_no_temp_files_are_left(self):
        tmp = Path(self.d.name) / "tmp"
        tmp.mkdir()
        self.flash(TMPDIR=str(tmp))
        self.flash(ARDUINO_TABLE, ok=False, TMPDIR=str(tmp))
        self.assertEqual(list(tmp.iterdir()), [])

    def link_tools(self):
        """Fills bin with the tools the script needs, so a test can run with nothing else on PATH."""
        d = Path(self.d.name)
        for tool in "bash awk basename cat cp cut dd dirname fold grep head mktemp od printf rm sed tail tee tr wc".split():
            (d / "bin" / tool).symlink_to(shutil.which(tool))
        md5 = shutil.which("md5sum") or shutil.which("md5")
        (d / "bin" / Path(md5).name).symlink_to(md5)

    def test_esptool_lookup_order(self):
        d = Path(self.d.name)
        self.link_tools()
        (d / "bin/esptool").unlink()

        def put(path, body):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(body)
            path.chmod(0o755)

        def used(**extra):
            self.flash(PATH=str(d / "bin"), **extra)
            return {line.split()[0] for line in self.esp_log.read_text().splitlines()}

        r = self.flash(ok=False, PATH=str(d / "bin"))
        self.assertIn("pip install esptool", r.stderr)
        put(d / ".platformio/penv/bin/esptool", ESPTOOL_STUB.replace('$(basename "$0")', "penv"))
        self.assertEqual(used(), {"penv"})
        put(d / "pio dir/penv/bin/esptool", ESPTOOL_STUB.replace('$(basename "$0")', "core-dir"))
        self.assertEqual(used(PLATFORMIO_CORE_DIR=str(d / "pio dir")), {"core-dir"})
        put(d / "bin/python3", "#!/bin/bash\nexit 1\n")
        self.assertEqual(used(), {"penv"})
        module = ESPTOOL_STUB.replace('echo "$(basename "$0") $*"', '[ "$1" = -c ] && exit 0\nshift 2\necho "module $*"')
        put(d / "bin/python3", module)
        self.assertEqual(used(), {"module"})
        put(d / "bin/esptool", ESPTOOL_STUB)
        self.assertEqual(used(), {"esptool"})

    def test_macos_md5_stands_in_for_md5sum(self):
        d = Path(self.d.name)
        self.link_tools()
        (d / "bin/md5sum").unlink(missing_ok=True)
        (d / "bin/md5").unlink(missing_ok=True)
        (d / "bin/md5").write_text('#!/bin/bash\n[ "$*" = -q ] || exit 1\ncat > /dev/null\n'
                                   f'echo {LAMP_TABLE[0xB0:0xC0].hex()}\n')
        (d / "bin/md5").chmod(0o755)
        self.flash(PATH=str(d / "bin"))
        self.assertUpdated()


WISP_CURL_STUB = """#!/bin/bash
# stub: logs the URL and writes $STUB_IMAGE to the -o target
out=""; url=""
while [ $# -gt 0 ]; do case "$1" in -o) out="$2"; shift;; http*) url="$1";; esac; shift; done
echo "$url" >> "$STUB_LOG"
cp "$STUB_IMAGE" "$out"
"""

WISP_ESPTOOL_STUB = """#!/bin/bash
# stub: logs its arguments
echo "$*" >> "$ESP_LOG"
"""


def esp_image(chip_id, magic=0xE9):
    """An app image whose esp_image_header_t carries chip_id (uint16 LE at byte 12)."""
    return bytes([magic]) + bytes(11) + chip_id.to_bytes(2, "little") + bytes(4096)


# esptool's IMAGE_CHIP_ID for each chip (targets/esp32c6.py, targets/esp32s3.py).
ESP32C6_ID, ESP32S3_ID = 13, 9


class WispFlashBoards(unittest.TestCase):
    def setUp(self):
        self.d = Path(tempfile.mkdtemp())
        (self.d / "bin").mkdir()
        for n, body in (("curl", WISP_CURL_STUB), ("esptool", WISP_ESPTOOL_STUB)):
            f = self.d / "bin" / n
            f.write_text(body)
            f.chmod(0o755)
        self.curl_log, self.esp_log = self.d / "curl.log", self.d / "esp.log"

    def tearDown(self):
        shutil.rmtree(self.d)

    def flash(self, image, ok, **extra):
        img = self.d / "image.bin"
        img.write_bytes(image)
        env = dict(os.environ, PATH=f"{self.d}/bin:{os.environ['PATH']}", STUB_IMAGE=str(img),
                   STUB_LOG=str(self.curl_log), ESP_LOG=str(self.esp_log), **extra)
        r = subprocess.run(["bash", str(ROOT / "scripts/flash_wisp_signed_release.sh")], env=env,
                           capture_output=True, text=True)
        self.assertEqual(r.returncode == 0, ok, r.stderr)
        return r

    def esptool_calls(self):
        return self.esp_log.read_text().splitlines() if self.esp_log.exists() else []

    def test_default_board_is_the_c6_with_its_existing_asset(self):
        self.flash(esp_image(ESP32C6_ID), ok=True)
        self.assertTrue(self.curl_log.read_text().strip().endswith("/beta/wisp-firmware-signed.bin"))
        [call] = self.esptool_calls()
        self.assertIn("--chip esp32c6 ", call)

    def test_s3eth_board_downloads_its_own_asset_and_flashes_as_an_s3(self):
        self.flash(esp_image(ESP32S3_ID), ok=True, BOARD="s3eth", RELEASE_TAG="v1.4.0")
        self.assertTrue(self.curl_log.read_text().strip().endswith("/v1.4.0/wisp-firmware-s3eth-signed.bin"))
        [call] = self.esptool_calls()
        self.assertIn("--chip esp32s3 ", call)
        self.assertRegex(call, r"write_flash 0x10000 \S+$")

    def test_an_image_for_the_other_chip_is_refused_before_esptool_runs(self):
        for board, chip_id in (("c6", ESP32S3_ID), ("s3eth", ESP32C6_ID), ("c6", ESP32C6_ID + 256)):
            r = self.flash(esp_image(chip_id), ok=False, BOARD=board)
            self.assertIn("nothing written", r.stderr, board)
        self.assertEqual(self.esptool_calls(), [])

    def test_a_local_image_for_the_other_chip_is_refused(self):
        r = self.flash(esp_image(ESP32C6_ID), ok=False, BOARD="s3eth", IMAGE=str(self.d / "image.bin"))
        self.assertIn("not an esp32s3 app image", r.stderr)
        self.assertFalse(self.curl_log.exists())
        self.assertEqual(self.esptool_calls(), [])

    def test_a_file_without_the_image_magic_is_refused(self):
        self.flash(esp_image(ESP32C6_ID, magic=0xE8), ok=False)
        self.assertEqual(self.esptool_calls(), [])

    def test_an_unknown_board_is_refused(self):
        r = self.flash(esp_image(ESP32C6_ID), ok=False, BOARD="c3")
        self.assertIn("not a wisp board", r.stderr)
        self.assertFalse(self.curl_log.exists())


class BuildLock(unittest.TestCase):
    WRAP = ROOT / "scripts/with_pio_lock.sh"

    def test_concurrent_builds_never_overlap(self):
        with tempfile.TemporaryDirectory() as d:
            log = Path(d) / "log"
            job = f'echo start >> {log}; sleep 0.5; echo end >> {log}'
            env = dict(os.environ, LAMP_PIO_LOCK=str(Path(d) / "lock"))
            first = subprocess.Popen(["bash", str(self.WRAP), "sh", "-c", job], env=env)
            for _ in range(100):
                if log.exists():
                    break
                time.sleep(0.05)
            ps = [subprocess.Popen(["bash", str(self.WRAP), "sh", "-c", job], env=env,
                                   stderr=subprocess.PIPE, text=True) for _ in range(2)]
            errs = [p.communicate(timeout=30)[1] for p in ps]
            first.wait(timeout=30)
            self.assertEqual(log.read_text().split(), ["start", "end"] * 3)
            for e in errs:
                self.assertIn("waiting for another firmware build", e)
                self.assertNotIn("already locked", e)

    def stub_run(self, name):
        with tempfile.TemporaryDirectory() as d:
            argv = Path(d) / "argv"
            stub = Path(d) / name
            stub.write_text(f'#!/bin/sh\necho "$@" >> {argv}\n'
                            'for a; do shift; [ "$a" = "$LAMP_PIO_LOCK" ] && break; done\n'
                            '[ "$1" = true ] && exit 0\nexec "$@"\n')
            stub.chmod(0o755)
            path = f"{d}:{os.environ['PATH']}"
            if name == "lockf":
                tools = Path(d) / "tools"
                tools.mkdir()
                for tool in ("mkdir", "dirname"):
                    (tools / tool).symlink_to(shutil.which(tool))
                path = f"{d}:{tools}"
            env = dict(os.environ, PATH=path, LAMP_PIO_LOCK=str(Path(d) / "lock"))
            subprocess.run([shutil.which("bash"), str(self.WRAP), "true"], env=env, check=True)
            return argv.read_text().split("\n")[:-1]

    def test_flock_branch_closes_the_fd_for_the_child(self):
        for line in self.stub_run("flock"):
            self.assertIn("-o", line.split())

    def test_lockf_branch_is_silent_and_keeps_the_file(self):
        tries, hold = self.stub_run("lockf")
        self.assertTrue({"-s", "-k"} <= set(tries.split()))
        self.assertIn("-k", hold.split())

    def test_wrapper_passes_exit_status_and_args(self):
        with tempfile.TemporaryDirectory() as d:
            env = dict(os.environ, LAMP_PIO_LOCK=str(Path(d) / "lock"))
            r = subprocess.run(["bash", str(self.WRAP), "sh", "-c", 'test "$0" = a && exit 7', "a"], env=env)
            self.assertEqual(r.returncode, 7)

    def test_every_firmware_pio_run_goes_through_the_lock(self):
        lines = []
        for name, text in [("package.json", (ROOT / "package.json").read_text())] + [
                (p.name, p.read_text()) for p in (ROOT / "scripts").glob("*.sh")]:
            lines += [(name, l) for l in text.splitlines() if re.search(r"\bpio run\b", l)]
        lamp = [(n, l) for n, l in lines if not l.lstrip().startswith("#")]
        self.assertGreaterEqual(len(lamp), 7)
        for n, l in lamp:
            self.assertRegex(l, r"with_pio_lock\.sh\"? pio run", f"{n}: {l.strip()}")


class AppCommitDefine(unittest.TestCase):
    SCRIPT = ROOT / "software/lamp-app-flutter/scripts/flutter-with-commit.sh"

    def run_script(self, dirty=False, tracked_edit=False):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / "scripts").mkdir()
            shutil.copy(self.SCRIPT, d / "scripts")
            (d / "scripts/note").write_text("tracked")
            (d / "bin").mkdir()
            stub = d / "bin/flutter"
            stub.write_text('#!/bin/sh\necho "$@"\n')
            stub.chmod(0o755)
            env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
            env["PATH"] = f"{d / 'bin'}:{os.environ['PATH']}"
            g = lambda *a: subprocess.run(["git", "-C", str(d), *a], check=True, capture_output=True, text=True)
            g("init", "-q")
            g("add", "-A")
            g("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "--allow-empty", "-m", "x")
            sha = g("rev-parse", "--short", "HEAD").stdout.strip()
            if dirty:
                (d / "f").write_text("x")
            if tracked_edit:
                (d / "scripts/note").write_text("edited")
            r = subprocess.run([str(d / "scripts/flutter-with-commit.sh"), "build", "apk"],
                               capture_output=True, text=True, env=env)
            return r, sha

    def test_defines_the_head_commit(self):
        r, sha = self.run_script()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), f"build apk --dart-define=APP_COMMIT={sha}")

    def test_marks_a_dirty_tree(self):
        r, sha = self.run_script(dirty=True)
        self.assertEqual(r.stdout.strip(), f"build apk --dart-define=APP_COMMIT={sha}-dirty")

    def test_marks_an_edited_tracked_file(self):
        r, sha = self.run_script(tracked_edit=True)
        self.assertEqual(r.stdout.strip(), f"build apk --dart-define=APP_COMMIT={sha}-dirty")

    def test_define_name_matches_the_app(self):
        app = ROOT / "software/lamp-app-flutter"
        self.assertIn("APP_COMMIT=", (app / "scripts/flutter-with-commit.sh").read_text())
        self.assertIn("String.fromEnvironment('APP_COMMIT')",
                      (app / "lib/features/lamp_shell/presentation/info_screen.dart").read_text())

    def test_build_number_stays_one(self):
        self.assertRegex((ROOT / "software/lamp-app-flutter/pubspec.yaml").read_text(),
                         r"(?m)^version: \d+\.\d+\.\d+\+1$")

    def test_every_app_build_task_uses_the_wrapper(self):
        tasks = json.loads((ROOT / "package.json").read_text())["scripts"]
        for name, cmd in tasks.items():
            if re.search(r"(^|[\s&;|(])flutter\s+(-\S+\s+)*(run|build)\b", cmd):
                self.fail(f"{name} calls flutter directly; use flutter-with-commit.sh")
            self.assertNotRegex(cmd, r"--build-(number|name)", name)
        for name in ("app:run", "app:bridge", "app:bridge:ios", "app:install"):
            self.assertIn("flutter-with-commit.sh", tasks[name], name)

class PlayBundle(unittest.TestCase):
    SCRIPT = ROOT / "software/lamp-app-flutter/scripts/play-bundle.sh"
    WRAPPER_STUB = """#!/bin/sh
echo "$@" > "$WRAPPER_LOG"
[ -z "$STUB_AAB" ] || { mkdir -p build/app/outputs/bundle/release && cp "$STUB_AAB" build/app/outputs/bundle/release/app-release.aab; }
"""
    AAB = "software/lamp-app-flutter/build/app/outputs/bundle/release/app-release.aab"

    def bundle(self, version, rebuild=None, key=True, signer="UPLOAD", stale=False):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            app = d / "software/lamp-app-flutter"
            (app / "scripts").mkdir(parents=True)
            (app / "android").mkdir()
            env = {k: v for k, v in os.environ.items() if k != "REBUILD"}
            env["STUB_AAB"] = ""
            def aab(path, signer):
                path.parent.mkdir(parents=True, exist_ok=True)
                with zipfile.ZipFile(path, "w") as z:
                    z.writestr("base/manifest/AndroidManifest.xml", "")
                    z.writestr(f"META-INF/{signer}.RSA", "")
            if signer:
                aab(d / "built.aab", signer)
                env["STUB_AAB"] = str(d / "built.aab")
            if stale:
                aab(d / self.AAB, "UPLOAD")
            shutil.copy(self.SCRIPT, app / "scripts")
            stub = app / "scripts/flutter-with-commit.sh"
            stub.write_text(self.WRAPPER_STUB)
            stub.chmod(0o755)
            if isinstance(version, bytes):
                (d / "VERSION").write_bytes(version)
            elif version is not None:
                (d / "VERSION").write_text(version)
            if key:
                (app / "android/key.properties").write_text("storeFile=x\n")
            log = d / "wrapper.log"
            env["WRAPPER_LOG"] = str(log)
            if rebuild is not None:
                env["REBUILD"] = rebuild
            r = subprocess.run(["bash", str(app / "scripts/play-bundle.sh")], capture_output=True, text=True, errors="replace", env=env)
            return r, (log.read_text().strip() if log.exists() else None)

    def assertBuilds(self, version, rebuild, name, code):
        r, args = self.bundle(version, rebuild)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(args, f"build appbundle --release --build-name={name} --build-number={code}")
        self.assertIn(f"versionCode: {code}", r.stdout)
        self.assertIn(f"versionName: {name}", r.stdout)
        self.assertIn("build/app/outputs/bundle/release/app-release.aab", r.stdout)

    def assertRefuses(self, version, rebuild=None, key=True, says=""):
        r, args = self.bundle(version, rebuild, key)
        self.assertNotEqual(r.returncode, 0, (version, rebuild))
        self.assertIsNone(args, "flutter ran despite the refusal")
        self.assertIn(says, r.stderr)

    def assertRejectsBuild(self, says, **kw):
        r, args = self.bundle("1.3.10", **kw)
        self.assertNotEqual(r.returncode, 0)
        self.assertIsNotNone(args, "flutter never ran")
        self.assertIn(says, r.stderr)
        self.assertNotIn("versionCode:", r.stdout)

    def test_version_code_packs_major_minor_patch_and_rebuild(self):
        self.assertBuilds("1.3.10\n", None, "1.3.10", 1031000)
        self.assertBuilds(" 1.3.10 \r\n", None, "1.3.10", 1031000)
        self.assertBuilds("\n1.3.10\n\n", None, "1.3.10", 1031000)
        self.assertBuilds("\r\n1.3.10\r\n", None, "1.3.10", 1031000)
        self.assertBuilds("1.3.10", "7", "1.3.10", 1031007)
        self.assertBuilds("2.0.0", "0", "2.0.0", 2000000)
        self.assertBuilds("1.99.99", "99", "1.99.99", 1999999)
        self.assertBuilds("0.0.1", None, "0.0.1", 100)
        self.assertBuilds("2099.99.99", "99", "2099.99.99", 2099999999)

    def test_refuses_without_key_properties(self):
        self.assertRefuses("1.3.10", key=False, says="key.properties")

    def test_refuses_a_version_that_does_not_parse(self):
        for v in ("1.3", "1.3.10.1", "1.3.x", "v1.3.10", "1.03.10", "", "1.-3.10", "1. 3.10", "1.3 .10",
                  "1.3.10\n1.3.11"):
            self.assertRefuses(v, says="MAJOR.MINOR.PATCH")
        self.assertRefuses(b"1.3.10\xe9\n", says="MAJOR.MINOR.PATCH")

    def test_refuses_a_missing_or_binary_version_file(self):
        self.assertRefuses(None, says="app:bundle: VERSION is missing")
        self.assertRefuses("1.3.10\x00\n", says="app:bundle: VERSION holds a NUL byte")

    def test_refuses_a_version_out_of_range(self):
        for v in ("1.100.0", "1.3.100", "2100.0.0", "10000.0.0", "18446744073709551616.0.1"):
            self.assertRefuses(v, says="out of range")

    def test_refuses_rebuild_out_of_range(self):
        for rb in ("100", "-1", "abc", "07", "1.5", " 3"):
            self.assertRefuses("1.3.10", rebuild=rb, says="REBUILD")

    def test_refuses_when_flutter_writes_no_bundle(self):
        self.assertRejectsBuild("is missing", signer=None)

    def test_a_stale_bundle_does_not_pass_for_a_new_one(self):
        self.assertRejectsBuild("is missing", signer=None, stale=True)

    def test_refuses_a_debug_signed_bundle(self):
        self.assertRejectsBuild("debug key", signer="ANDROIDD")

    def test_refuses_a_zero_version_code(self):
        self.assertRefuses("0.0.0", says="version code is 0")

    def test_npm_task_runs_the_script(self):
        tasks = json.loads((ROOT / "package.json").read_text())["scripts"]
        self.assertIn("software/lamp-app-flutter/scripts/play-bundle.sh", tasks["app:bundle"])


if __name__ == "__main__":
    unittest.main()
