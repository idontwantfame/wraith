"""tools/library_fixes.py: applies its changes exactly, once, or stops the build.

What the changes do is tested by test/test_async_tcp.
Run: python3 -m unittest discover -s test/tools
"""

import contextlib
import io
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "tools" / "library_fixes.py"


class FakeEnv:
    def __init__(self, libraries: Path):
        self.libraries = libraries

    def subst(self, _text: str) -> str:
        return str(self.libraries)

    def Exit(self, code: int):  # noqa: N802 (SCons name)
        raise SystemExit(code)


class LibraryFixes(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.libraries = Path(folder.name)
        source = self.libraries / "AsyncTCP" / "src"
        source.mkdir(parents=True)
        (source.parent / "library.json").write_text("{}")
        self.header, self.code = source / "AsyncTCP.h", source / "AsyncTCP.cpp"

    def run_script(self) -> dict:
        names = {"Import": lambda _name: None, "env": FakeEnv(self.libraries)}
        with contextlib.redirect_stdout(io.StringIO()):
            exec(compile(SCRIPT.read_text(), str(SCRIPT), "exec"), names)  # as SCons does
        return names

    def names(self) -> dict:
        """The script's values, without running its last part."""
        text = SCRIPT.read_text().split("\ntry:\n    libraries")[0]
        names = {"Import": lambda _name: None}
        exec(compile(text, str(SCRIPT), "exec"), names)
        return names

    def write_library(self, header, source):
        self.header.write_text("".join(f"{old}\n" for old, _ in header))
        self.code.write_text("".join(f"{old}\n" for old, _ in source))

    def test_changes_everything_once(self):
        with self.assertRaises(SystemExit):  # no library there yet
            self.run_script()
        names = self.names()
        self.write_library(names["HEADER"], names["SOURCE"])
        self.run_script()
        first = (self.header.read_text(), self.code.read_text())
        for text, changes in zip(first, (names["HEADER"], names["SOURCE"])):
            self.assertTrue(text.startswith(names["MARK"]))
            for _, new in changes:
                self.assertEqual(text.count(new), 1)
        self.run_script()
        self.assertEqual((self.header.read_text(), self.code.read_text()), first)

    def test_a_second_copy_of_the_library_stops_the_build(self):
        names = self.names()
        self.write_library(names["HEADER"], names["SOURCE"])
        self.run_script()
        second = self.libraries / "AsyncTCP@3.5.0"
        second.mkdir()
        (second / "library.json").write_text("{}")
        with self.assertRaises(SystemExit):
            self.run_script()

    def test_changes_of_an_older_script_stop_the_build(self):
        for path in (self.header, self.code):
            path.write_text("// Changed by Wraith, see tools/library_fixes.py (0123456789ab)\n")
        with self.assertRaises(SystemExit):
            self.run_script()

    def test_another_version_of_the_library_stops_the_build(self):
        self.header.write_text("class AsyncClient {};\n")
        self.code.write_text("// 4.0\n")
        with self.assertRaises(SystemExit):
            self.run_script()
        self.assertEqual(self.code.read_text(), "// 4.0\n")


if __name__ == "__main__":
    unittest.main()
