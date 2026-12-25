"""Everything a build downloads is named by an exact version, commit or hash.

Run: python3 -m unittest discover -s test/tools
"""

import configparser
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXACT_LIBRARY = re.compile(r"^[\w-]+/[\w-]+ @ \d+\.\d+\.\d+$")


def platformio_ini() -> configparser.ConfigParser:
    ini = configparser.ConfigParser(inline_comment_prefixes=(";",), interpolation=None)
    ini.read(ROOT / "platformio.ini")
    return ini


class Pins(unittest.TestCase):
    def test_libraries(self):
        ini, seen = platformio_ini(), []
        for section in ini.sections():
            seen += ini.get(section, "lib_deps", fallback="").split("\n")
        libraries = [line.strip() for line in seen if line.strip()]
        self.assertGreaterEqual(len(libraries), 5)
        for library in libraries:
            self.assertRegex(library, EXACT_LIBRARY)

    def test_the_tests_use_the_firmware_s_versions(self):
        ini = platformio_ini()
        firmware = ini.get("env:esp32c3", "lib_deps").split("\n")
        for library in filter(None, ini.get("env:native", "lib_deps").split("\n")):
            self.assertIn(library, firmware)

    def test_no_second_tcp_library(self):
        # Installed first, the web server brings the newest AsyncTCP along.
        libraries = platformio_ini().get("env:esp32c3", "lib_deps")
        self.assertLess(libraries.index("/AsyncTCP"), libraries.index("/ESPAsyncWebServer"))

    def test_platform_is_a_commit(self):
        self.assertRegex(platformio_ini().get("env:esp32c3", "platform"), r"\.git#[0-9a-f]{40}$")

    def test_python_tools_have_hashes(self):
        wanted = (ROOT / "tools/ci/requirements.in").read_text()
        locked = (ROOT / "tools/ci/requirements.txt").read_text()
        for line in re.findall(r"^\w.*$", wanted, re.M):
            self.assertRegex(line, r"^[\w-]+==[\d.]+$")
            self.assertIn(f"\n{line} \\\n    --hash=sha256:", locked)
        for entry in re.split(r"\n(?=[a-z])", locked)[1:]:
            self.assertIn("--hash=sha256:", entry)

    def test_ci_uses_only_pinned_downloads(self):
        files = [*ROOT.glob(".github/workflows/*.yml"), *ROOT.glob(".github/actions/*/action.yml")]
        self.assertGreaterEqual(len(files), 3)
        for file in files:
            text = file.read_text()
            for action in re.findall(r"uses:\s*(\S+)", text):
                if not action.startswith("./"):
                    self.assertRegex(action, r"@[0-9a-f]{40}$", file.name)
            for command in re.findall(r"pip install.*", text):
                self.assertIn("--require-hashes", command, file.name)


if __name__ == "__main__":
    unittest.main()
