"""The release and signing tools, with a throw-away key and made-up images.

Run: python3 -m unittest discover -s test/tools
"""

import contextlib
import io
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "release"))
import check_release  # noqa: E402
import package  # noqa: E402
import slot_space  # noqa: E402
from partitions import first_app_slot  # noqa: E402
from signing_key import public_key_pem  # noqa: E402

VERSION = "v1.2.3"
SIGN = ROOT / "tools" / "ota" / "sign.sh"


def firmware(pem: str, extra: bytes = b"", build: int = 2612010000) -> bytes:
    marker = b"WRAITHFW" + build.to_bytes(4, "little")
    return b"\xe9" + b"code" * 100 + marker + pem.encode() + extra


def factory(app: bytes, offset: int, after: bytes = b"") -> bytes:
    return b"bootloader".ljust(offset, b"\xff") + app + after


class InTempProject(unittest.TestCase):
    """A copy of the files the tools read, in a folder of its own."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.addCleanup(os.chdir, os.getcwd())
        self.root = Path(folder.name)
        for name in ("platformio.ini", "partitions_ota.csv", "src/ota_signing.h"):
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, target)
        os.chdir(self.root)


class CheckRelease(InTempProject):
    def setUp(self):
        super().setUp()
        self.slot = first_app_slot()
        self.assets = self.root / "assets"
        self.assets.mkdir()
        self.names = package.asset_names(VERSION)
        self.write(firmware(public_key_pem()))
        (self.assets / self.names.public_key).write_text(public_key_pem())
        (self.assets / self.names.packages).write_text("NimBLE-Arduino @ 2.5.1\n")

    def write(self, app: bytes, factory_app: bytes = None, after: bytes = b""):
        (self.assets / self.names.firmware).write_bytes(app)
        (self.assets / self.names.factory).write_bytes(
            factory(app if factory_app is None else factory_app, self.slot.offset, after))

    def problems(self) -> str:
        return "; ".join(check_release.problems(self.assets, VERSION))

    def test_good_package_passes(self):
        self.assertEqual(self.problems(), "")

    def test_missing_and_extra_files(self):
        (self.assets / "extra.bin").write_bytes(b"x")
        (self.assets / self.names.factory).unlink()
        self.assertIn("unexpected file: extra.bin", self.problems())
        self.assertIn("missing file: " + self.names.factory, self.problems())

    def test_files_of_another_version(self):
        self.assertTrue(check_release.problems(self.assets, "v9.9.9"))

    def test_factory_image_with_other_firmware(self):
        good = firmware(public_key_pem())
        self.write(good, factory_app=good.replace(b"code", b"evil", 1))
        self.assertIn("doesn't contain this firmware", self.problems())

    def test_factory_image_with_something_after_the_firmware(self):
        good = firmware(public_key_pem())
        self.write(good, after=b"\xff" * 64)
        self.assertEqual(self.problems(), "")
        self.write(good, after=b"\xff" * 64 + b"second app")
        self.assertIn("something after", self.problems())

    def test_firmware_that_trusts_another_key(self):
        self.write(firmware("another key"))
        self.assertIn("doesn't embed the key", self.problems())

    def test_bench_build(self):
        self.write(firmware(public_key_pem(), extra=check_release.BENCH_MARK))
        self.assertIn("accepts unsigned updates", self.problems())

    def test_signature_check_switched_off_in_the_build_settings(self):
        ini = Path("platformio.ini")
        original = ini.read_text()
        ini.write_text(original + "\nbuild_flags = -DOTA_REQUIRE_SIGNATURE=0\n")
        self.assertIn("OTA_REQUIRE_SIGNATURE", self.problems())
        ini.write_text(original + "\n; -DOTA_REQUIRE_SIGNATURE=0 is for the bench\n")
        self.assertEqual(self.problems(), "")

    def test_two_build_markers_and_oversize(self):
        self.write(firmware(public_key_pem(), extra=b"WRAITHFW1234"))
        self.assertIn("exactly one build marker", self.problems())
        self.write(firmware(public_key_pem(), extra=b"x" * self.slot.size))
        self.assertIn("doesn't fit", self.problems())

    def test_another_public_key_file(self):
        (self.assets / self.names.public_key).write_text("another key")
        self.assertIn("ota_public_key.pem", self.problems())


class BenchMark(unittest.TestCase):
    def test_everyone_looks_for_the_same_text(self):
        mark = check_release.BENCH_MARK.decode()
        self.assertIn(mark, (ROOT / "src" / "ota.cpp").read_text())
        self.assertIn(mark, SIGN.read_text())


class Package(InTempProject):
    def test_packages_what_check_release_accepts(self):
        build = self.root / package.BUILD_DIR
        build.mkdir(parents=True)
        app = firmware(public_key_pem())
        (build / "firmware.bin").write_bytes(app)
        (build / "firmware.factory.bin").write_bytes(factory(app, first_app_slot().offset))
        pio = self.root / "bin" / "pio"
        pio.parent.mkdir()
        pio.write_text("#!/bin/sh\necho NimBLE-Arduino @ 2.5.1\n")
        pio.chmod(0o755)
        path, argv = os.environ["PATH"], sys.argv
        os.environ["PATH"], sys.argv = f"{pio.parent}:{path}", ["package.py", VERSION]
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                package.main()
        finally:
            os.environ["PATH"], sys.argv = path, argv
        self.assertEqual(check_release.problems(Path("release/assets"), VERSION), [])
        self.assertIn("2612010000", Path("release/notes.md").read_text())


class SlotSpace(unittest.TestCase):
    def test_report(self):
        slot = first_app_slot(ROOT / "partitions_ota.csv").size
        self.assertEqual(slot, 0x1C0000)
        self.assertNotIn("::", slot_space.report(slot - 100_000, slot)[0])
        self.assertIn("::warning::", slot_space.report(slot - 1000, slot)[0])
        text, fits = slot_space.report(slot + 1, slot)
        self.assertIn("::error::", text)
        self.assertFalse(fits)


class Sign(unittest.TestCase):
    """sign.sh uses the key next to it, so it is run from a copy with its own key."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.dir = Path(folder.name)
        self.script = self.dir / "sign.sh"
        shutil.copy(SIGN, self.script)
        self.key = self.dir / "ota_private_key.pem"
        subprocess.run(["openssl", "genrsa", "-out", self.key, "2048"], check=True,
                       capture_output=True)
        self.image = self.dir / "firmware.bin"
        self.image.write_bytes(b"firmware")
        self.sig = self.dir / "firmware.bin.sig"

    def sign(self) -> int:
        return subprocess.run([self.script, self.image], capture_output=True,
                              check=False).returncode

    def test_signature_verifies(self):
        self.assertEqual(self.sign(), 0)
        public, raw = self.dir / "public.pem", self.dir / "raw"
        subprocess.run(["openssl", "rsa", "-in", self.key, "-pubout", "-out", public],
                       check=True, capture_output=True)
        subprocess.run(["openssl", "base64", "-d", "-A", "-in", self.sig, "-out", raw], check=True)
        subprocess.run(["openssl", "dgst", "-sha256", "-verify", public, "-signature", raw,
                        self.image], check=True, capture_output=True)
        self.assertEqual(sorted(p.name for p in self.dir.glob("firmware.bin*")),
                         ["firmware.bin", "firmware.bin.sig"])

    def test_bench_build_is_not_signed_and_the_old_signature_goes(self):
        self.assertEqual(self.sign(), 0)
        self.image.write_bytes(b"firmware " + check_release.BENCH_MARK)
        self.assertNotEqual(self.sign(), 0)
        self.assertFalse(self.sig.exists())

    def test_failure_leaves_no_signature(self):
        self.sig.write_text("old")
        self.key.write_text("not a key")
        self.assertNotEqual(self.sign(), 0)
        self.assertEqual([p.name for p in self.dir.glob("firmware.bin?*")], [])


if __name__ == "__main__":
    unittest.main()
