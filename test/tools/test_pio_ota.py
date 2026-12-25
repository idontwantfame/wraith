"""tools/ota/pio_ota.py: a plain build never signs (run with a stand-in for SCons).

Run: python3 -m unittest discover -s test/tools
"""

import contextlib
import io
import os
import tempfile
import unittest
import unittest.mock
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class FakeEnv:
    def __init__(self, project: Path):
        self.project = project
        self.after_build = []
        self.targets = {}

    def subst(self, text: str) -> str:
        return (text.replace("$PROJECT_DIR", str(self.project))
                .replace("$BUILD_DIR", str(self.project)).replace("${PROGNAME}", "firmware"))

    def GetProjectOption(self, _name, default):  # noqa: N802 (SCons name)
        return default

    def AddPostAction(self, _target, action):  # noqa: N802 (SCons name)
        self.after_build.append(action)

    def AddCustomTarget(self, name, actions, **_):  # noqa: N802 (SCons name)
        self.targets[name] = actions


class Node:
    def __init__(self, path: Path):
        self.path = path

    def get_abspath(self) -> str:
        return str(self.path)


class PioOta(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.project = Path(folder.name)
        ota = self.project / "tools" / "ota"
        ota.mkdir(parents=True)
        self.signed = self.project / "signed"
        (ota / "sign.sh").write_text(f"#!/bin/sh\necho \"$1\" >> '{self.signed}'\n")
        (ota / "sign.sh").chmod(0o755)
        self.key = ota / "ota_private_key.pem"
        self.key.write_text("stand-in")
        self.image = self.project / "firmware.bin"
        self.image.write_bytes(b"image")
        self.env = FakeEnv(self.project)
        script = ROOT / "tools" / "ota" / "pio_ota.py"
        names = {"Import": lambda _name: None, "env": self.env, "__file__": str(script)}
        exec(compile(script.read_text(), str(script), "exec"), names)  # as SCons does

    def run_actions(self, actions) -> list:
        with contextlib.redirect_stdout(io.StringIO()):
            return [action([], [Node(self.image)], self.env) for action in actions]

    def test_a_plain_build_only_drops_the_old_signature(self):
        old = self.project / "firmware.bin.sig"
        old.write_text("of the previous build")
        self.assertEqual(self.run_actions(self.env.after_build), [0])
        self.assertFalse(old.exists())
        self.assertFalse(self.signed.exists())

    def test_sign_target(self):
        self.assertEqual(self.run_actions(self.env.targets["sign"]), [0])
        self.assertEqual(self.signed.read_text().strip(), str(self.image))

    def test_ota_without_a_host_signs_and_sends_nothing(self):
        with unittest.mock.patch.dict(os.environ):
            os.environ.pop("WRAITH_HOST", None)
            self.assertEqual(self.run_actions(self.env.targets["ota"]), [1])
        self.assertFalse(self.signed.exists())

    def test_no_key(self):
        self.key.unlink()
        self.assertEqual(self.run_actions(self.env.targets["sign"]), [1])


if __name__ == "__main__":
    unittest.main()
