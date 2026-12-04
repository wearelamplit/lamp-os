import hashlib, json, os, shutil, struct, subprocess, sys, tempfile, unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import sign_firmware  # noqa: E402
import sign_fs  # noqa: E402

FIXTURE = json.loads((Path(__file__).parent / "fixtures/image_descriptor.json").read_text())
SEED = bytes.fromhex(FIXTURE["test_seed"])
PUB = bytes.fromhex(FIXTURE["test_public_key"])
VECTORS = {v["kind"]: v for v in FIXTURE["descriptors"]}
FIRMWARE = bytes.fromhex(FIXTURE["image"]["firmware"])


def _ed25519():
    """(sign, verify) from PyNaCl or cryptography. CI installs PyNaCl from
    requirements.txt, so a missing library fails there and skips elsewhere."""
    try:
        from nacl.exceptions import BadSignatureError
        from nacl.signing import SigningKey, VerifyKey

        def verify(pub, sig, msg):
            try:
                VerifyKey(pub).verify(msg, sig)
                return True
            except BadSignatureError:
                return False

        return (lambda seed: SigningKey(seed).verify_key.encode()), verify
    except ImportError:
        pass
    try:
        from cryptography.exceptions import InvalidSignature
        from cryptography.hazmat.primitives import serialization
        from cryptography.hazmat.primitives.asymmetric import ed25519

        def verify(pub, sig, msg):
            try:
                ed25519.Ed25519PublicKey.from_public_bytes(pub).verify(sig, msg)
                return True
            except InvalidSignature:
                return False

        def public(seed):
            return ed25519.Ed25519PrivateKey.from_private_bytes(seed).public_key().public_bytes(
                serialization.Encoding.Raw, serialization.PublicFormat.Raw)

        return public, verify
    except ImportError:
        if os.environ.get("CI"):
            raise
        raise unittest.SkipTest("no ed25519 library (pip install pynacl)")


PUBLIC_OF, VERIFY = _ed25519()


def splice(message, offset, field):
    return message[:offset] + field + message[offset + len(field):]


def golden(kind):
    return bytes.fromhex(VECTORS[kind]["message"])


class FakeEnv:
    def __init__(self, **options):
        self.options = options

    def GetProjectOption(self, name, *default):
        if name in self.options:
            return self.options[name]
        if default:
            return default[0]
        raise KeyError(name)


class Signed:
    """Runs the shipped sign() in a temp tree: a VERSION file, the throwaway key
    and a firmware.bin. Returns the parsed parts of the signed output."""

    def __init__(self, firmware=FIRMWARE, version="1.2.3", channel="beta",
                 env=FakeEnv(custom_lamp_variant="standard")):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / "VERSION").write_text(version + "\n")
            key = d / "key.bin"
            key.write_bytes(SEED)
            fw = d / "firmware.bin"
            fw.write_bytes(firmware)
            out = d / "firmware-signed.bin"
            with mock.patch.object(sign_firmware, "REPO_ROOT", d, create=True), \
                 mock.patch.object(sign_firmware, "LAMP_DIR", d, create=True), \
                 mock.patch.object(sign_firmware, "PRIVATE_KEY_PATH", key), \
                 mock.patch.dict(os.environ, {"LAMP_FIRMWARE_CHANNEL": channel}), \
                 mock.patch("sys.stdout"):
                sign_firmware.sign(fw, out, env)
            self.image = out.read_bytes()
            self.overwritten_input = fw.read_bytes()
        n = len(firmware)
        self.firmware = self.image[:n]
        self.dsig = self.image[n:n + 68]
        self.lsig = self.image[n + 68:]


class GoldenVector(unittest.TestCase):
    def test_the_fixture_key_is_the_rfc8032_test_key(self):
        self.assertEqual(PUBLIC_OF(SEED), PUB)

    def test_build_descriptor_equals_each_golden_message(self):
        for kind, v in VECTORS.items():
            channel = v["channel"].encode().ljust(16, b"\0")
            got = sign_firmware.build_descriptor(
                v["kind"], channel, v["version"], v["length"],
                bytes.fromhex(v["digest"]), bytes.fromhex(v["build_id"]))
            self.assertEqual(got.hex(), v["message"], v["name"])

    def test_signer_output_equals_the_golden_image(self):
        s = Signed()
        self.assertEqual(s.image.hex(), FIXTURE["image"]["signed"])
        self.assertEqual(s.overwritten_input, s.image)

    def test_build_descriptor_refuses_malformed_fields(self):
        v = VECTORS[1]
        args = (1, v["channel"].encode().ljust(16, b"\0"), v["version"], v["length"],
                bytes.fromhex(v["digest"]))
        sign_firmware.build_descriptor(*args)
        for bad in ((4,) + args[1:], (1, b"short") + args[2:], args[:4] + (b"\0" * 31,),
                    args + (b"\0" * 7,)):
            with self.assertRaises(ValueError):
                sign_firmware.build_descriptor(*bad)


class SignerFields(unittest.TestCase):
    """P1: each input the signer reads lands in its descriptor field, and the
    DSIG signature covers exactly that descriptor."""

    def assertDsigCovers(self, s, message):
        self.assertEqual(s.dsig[:4], b"LDSG")
        self.assertTrue(VERIFY(PUB, s.dsig[4:], message))

    def test_dsig_signs_the_golden_descriptor(self):
        self.assertDsigCovers(Signed(), golden(1))

    def test_a_new_version_changes_the_signed_descriptor(self):
        s = Signed(version="1.2.4")
        self.assertDsigCovers(s, splice(golden(1), 36, struct.pack("<I", 0x010204)))
        self.assertFalse(VERIFY(PUB, s.dsig[4:], golden(1)))

    def test_the_channel_env_is_stripped_like_the_compiled_channel(self):
        s = Signed(channel=" beta\n")
        self.assertDsigCovers(s, golden(1))
        self.assertEqual(s.lsig[4:20], b"standard-beta\0\0\0")

    def test_a_new_channel_changes_the_signed_descriptor(self):
        s = Signed(channel="stable")
        self.assertDsigCovers(s, splice(golden(1), 20, b"standard-stable\0"))
        self.assertFalse(VERIFY(PUB, s.dsig[4:], golden(1)))
        self.assertEqual(s.lsig[4:20], b"standard-stable\0")

    def test_a_new_image_length_changes_the_signed_descriptor(self):
        firmware = FIRMWARE + b"\x5a"
        s = Signed(firmware=firmware)
        expected = splice(golden(1), 40, struct.pack("<I", 301))
        expected = splice(expected, 52, hashlib.sha256(firmware).digest())
        self.assertDsigCovers(s, expected)
        self.assertFalse(VERIFY(PUB, s.dsig[4:], golden(1)))


class Kinds(unittest.TestCase):
    """P2: the kind comes from the project option, FS descriptors are kind 2,
    and the two signatures over one image never coincide."""

    def test_the_wisp_option_signs_kind_3(self):
        s = Signed(env=FakeEnv(custom_image_kind="wisp"))
        expected = bytes.fromhex(VECTORS[3]["message"])
        self.assertEqual(expected[16], 3)
        self.assertTrue(VERIFY(PUB, s.dsig[4:], expected))

    def test_no_option_and_the_lamp_option_sign_kind_1(self):
        for env in (FakeEnv(custom_lamp_variant="standard"),
                    FakeEnv(custom_lamp_variant="standard", custom_image_kind="lamp")):
            self.assertTrue(VERIFY(PUB, Signed(env=env).dsig[4:], golden(1)))

    def test_an_unknown_kind_option_fails_the_build(self):
        with self.assertRaises(SystemExit), mock.patch("sys.stderr"):
            Signed(env=FakeEnv(custom_image_kind="lampp"))

    def test_fs_descriptor_is_kind_2_with_the_suffix_and_build_id(self):
        v = VECTORS[2]
        with mock.patch.object(sign_firmware, "REPO_ROOT", ROOT, create=True), \
             mock.patch.object(sign_firmware, "build_id",
                               return_value=bytes.fromhex(v["build_id"])), \
             mock.patch.dict(os.environ, {"LAMP_FIRMWARE_CHANNEL": "beta"}):
            got = sign_fs.fs_descriptor(bytes.fromhex(v["digest"]), v["version"])
        self.assertEqual(got.hex(), v["message"])
        self.assertEqual(got[16], 2)

    def test_lsig_and_dsig_signatures_differ(self):
        s = Signed()
        self.assertNotEqual(s.dsig[4:], s.lsig[32:96])


class BothVerifiers(unittest.TestCase):
    """P7: the descriptor signature verifies over the 84-byte message and the
    legacy footer verifies the whole image as a current lamp and app check it."""

    def test_descriptor_and_legacy_signatures_never_verify_as_each_other(self):
        s = Signed()
        legacy_digest = hashlib.sha256(s.image[:len(s.image) - 96]).digest()
        self.assertTrue(VERIFY(PUB, s.dsig[4:], golden(1)))
        self.assertFalse(VERIFY(PUB, s.dsig[4:], legacy_digest))
        self.assertFalse(VERIFY(PUB, s.lsig[32:], golden(1)))

    def test_legacy_footer_verifies_the_whole_image(self):
        s = Signed()
        footer = s.image[-96:]
        self.assertEqual(footer[:4], b"LSIG")
        (signed_len,) = struct.unpack_from("<I", footer, 24)
        self.assertEqual(signed_len, len(s.image) - 96)
        self.assertEqual(signed_len, len(FIRMWARE) + 68)
        self.assertEqual(struct.unpack_from("<I", footer, 20)[0], 0x010203)
        self.assertEqual(footer[4:20], b"standard-beta\0\0\0")
        self.assertTrue(VERIFY(PUB, footer[32:], hashlib.sha256(s.image[:signed_len]).digest()))


class CurrentLampVerifier(unittest.TestCase):
    """Inert on current lamps: the lamp's own C++ verifySignedFirmware and
    discoverSignedImageLength accept the image, and the recorded ed25519 calls
    verify here against the test key. Gap: FirmwareDistributor::begin and
    computeShaPrefixOnce are device-only, so the harness repeats their self-check
    steps; bench B1 covers the shipped code ([fwdist] online, sha256 prefix)."""

    @classmethod
    def setUpClass(cls):
        cxx = os.environ.get("CXX", "c++")
        if not shutil.which(cxx):
            if os.environ.get("CI"):
                raise RuntimeError(f"no C++ compiler {cxx!r}")
            raise unittest.SkipTest(f"no C++ compiler {cxx!r}")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = Path(cls.tmp.name) / "harness"
        lamp = ROOT / "software/lamp-os"
        subprocess.run([cxx, "-std=c++2a", "-I", str(lamp / "src"),
                        "-I", str(lamp / "test/native_stubs"),
                        str(Path(__file__).parent / "legacy_verify_harness.cpp"),
                        "-o", str(cls.exe)], check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_lamp(self, image, partition=4096):
        f = Path(self.tmp.name) / "image.bin"
        f.write_bytes(image)
        out = subprocess.run([str(self.exe), str(f), str(partition)],
                             check=True, capture_output=True, text=True).stdout
        fields, calls = {}, []
        for line in out.splitlines():
            k, v = line.split("=", 1)
            if k == "call_sig":
                calls.append([bytes.fromhex(v)])
            elif k == "call_msg":
                calls[-1].append(bytes.fromhex(v))
            else:
                fields[k] = v
        return fields, calls

    def test_a_current_lamp_accepts_the_dual_signed_image(self):
        s = Signed()
        fields, calls = self.run_lamp(s.image)
        self.assertEqual(fields["verify"], "1")
        self.assertEqual(fields["channel"], "standard-beta")
        self.assertEqual(int(fields["version"]), 0x010203)
        self.assertEqual(int(fields["discovered"]), len(FIRMWARE) + 68 + 96)
        self.assertEqual(fields["selfcheck"], "1")
        region_digest = hashlib.sha256(FIRMWARE + s.dsig).digest()
        self.assertEqual(bytes.fromhex(fields["digest"]), region_digest)
        self.assertEqual(len(calls), 2)
        for sig, msg in calls:
            self.assertEqual(msg, region_digest)
            self.assertTrue(VERIFY(PUB, sig, msg))

    def test_the_harness_rejects_a_footer_that_skips_the_dsig_block(self):
        s = Signed()
        lsig = bytearray(s.lsig)
        struct.pack_into("<I", lsig, 24, len(FIRMWARE))
        fields, calls = self.run_lamp(s.firmware + s.dsig + bytes(lsig))
        self.assertEqual(fields["discovered"], "-1")
        self.assertFalse(any(VERIFY(PUB, sig, msg) for sig, msg in calls))


class BuildId(unittest.TestCase):
    def commit(self, d):
        env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        g = lambda *a: subprocess.run(["git", "-C", str(d), *a], check=True,
                                      capture_output=True, text=True, env=env).stdout.strip()
        g("init", "-q")
        g("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "--allow-empty", "-m", "x")
        return g("log", "-1", "--format=%H")

    def test_build_id_is_the_first_8_bytes_of_head(self):
        with tempfile.TemporaryDirectory() as d:
            sha = self.commit(d)
            self.assertEqual(sign_firmware.build_id(Path(d)), bytes.fromhex(sha)[:8])

    def test_build_id_fails_without_a_commit(self):
        with tempfile.TemporaryDirectory() as d, mock.patch("sys.stderr"):
            with self.assertRaises(SystemExit):
                sign_firmware.build_id(Path(d))

    def test_inject_version_defines_the_same_build_id(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            sha = self.commit(d)
            (d / "VERSION").write_text("1.2.3\n")
            (d / "scripts").mkdir()
            shutil.copy(ROOT / "scripts/sign_firmware.py", d / "scripts")
            project = d / "software/lamp-os"
            project.mkdir(parents=True)

            class Env:
                defines = []

                def subst(self, s):
                    assert s == "$PROJECT_DIR"
                    return str(project)

                def Append(self, CPPDEFINES):
                    self.defines.extend(CPPDEFINES)

            env = Env()
            src = (ROOT / "scripts/inject_version.py").read_text()
            saved, saved_path = sys.modules.pop("sign_firmware"), list(sys.path)
            try:
                with mock.patch("sys.stdout"):
                    exec(compile(src, "inject_version.py", "exec"),
                         {"Import": lambda name: None, "env": env, "__name__": "inject_version"})
            finally:
                sys.path[:] = saved_path
                sys.modules["sign_firmware"] = saved
            self.assertIn(("LAMP_FW_BUILD_ID", f"0x{sha[:16]}ULL"), env.defines)
            self.assertIn(("LAMP_FW_PATCH", 3), env.defines)


if __name__ == "__main__":
    unittest.main()
