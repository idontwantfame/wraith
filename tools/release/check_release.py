#!/usr/bin/env python3
"""Check a packaged release before it is signed.

    python3 tools/release/check_release.py release/assets v1.2.0

Run by the release job that holds the key, against the checked-out source. The
package comes from another job, and a signature vouches for all of it, so this
refuses to go on unless:

- the files are exactly the expected ones,
- the firmware has one build marker, fits its slot and embeds the public key from
  src/ota_signing.h,
- the factory image contains that same firmware, and nothing after it,
- neither the firmware nor platformio.ini switches signature checking off.

The bootloader and partition table at the start of the factory image can't be
compared with anything here; they only reach a device over USB.
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from package import CHIP, MARKER_MAGIC, asset_names  # noqa: E402 (sibling modules)
from partitions import Slot, first_app_slot  # noqa: E402
from signing_key import public_key_pem  # noqa: E402

PLATFORMIO_INI = Path("platformio.ini")
BENCH_MARK = b"WRAITH-UNSIGNED-BENCH-BUILD"  # src/ota.cpp, tools/ota/sign.sh
ERASED = b"\xff"


def config_problems(platformio_ini: str) -> list[str]:
    lines = (line.split(";")[0] for line in platformio_ini.splitlines())
    if any(re.search(r"OTA_REQUIRE_SIGNATURE", line) for line in lines):
        return ["platformio.ini sets OTA_REQUIRE_SIGNATURE; releases use the default"]
    return []


def file_problems(assets: Path, version: str) -> list[str]:
    expected, found = set(asset_names(version)), {p.name for p in assets.iterdir()}
    return ([f"missing file: {name}" for name in sorted(expected - found)]
            + [f"unexpected file: {name}" for name in sorted(found - expected)])


def firmware_problems(firmware: bytes, pem: str, slot: Slot) -> list[str]:
    checks = [
        (firmware.count(MARKER_MAGIC) == 1, "the firmware must have exactly one build marker"),
        (len(firmware) <= slot.size, "the firmware doesn't fit the update slot"),
        (pem.encode() in firmware, "the firmware doesn't embed the key in src/ota_signing.h"),
        (BENCH_MARK not in firmware, "the firmware accepts unsigned updates (bench build)"),
    ]
    return [message for passed, message in checks if not passed]


def factory_problems(factory: bytes, firmware: bytes, slot: Slot) -> list[str]:
    end = slot.offset + len(firmware)
    if factory[slot.offset:end] != firmware:
        return ["the factory image doesn't contain this firmware"]
    if factory[end:].strip(ERASED):
        return ["the factory image has something after the firmware"]
    return []


def problems(assets: Path, version: str) -> list[str]:
    found = config_problems(PLATFORMIO_INI.read_text()) + file_problems(assets, version)
    if found:
        return found
    slot = first_app_slot()
    names = asset_names(version)
    firmware = (assets / names.firmware).read_bytes()
    found = firmware_problems(firmware, public_key_pem(), slot)
    found += factory_problems((assets / names.factory).read_bytes(), firmware, slot)
    if (assets / names.public_key).read_text() != public_key_pem():
        found.append(f"{names.public_key} is not the key in src/ota_signing.h")
    return found


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        found = problems(Path(argv[1]), argv[2])
    except (OSError, ValueError) as error:
        found = [str(error)]
    for problem in found:
        print(f"::error::{problem}")
    if not found:
        print(f"The {CHIP} package of {argv[2]} is what src/ and platformio.ini describe")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
