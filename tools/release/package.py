#!/usr/bin/env python3
"""Collect a built firmware into release assets (no secrets involved).

Run from the repo root after `pio run`:

    python3 tools/release/package.py v1.2.0            # -> release/

Writes release/assets/ (file names carry the chip, e.g. esp32c3):
  wraith-<version>-<chip>-firmware.bin  app image (web UI included), for
                                        updates over Wi-Fi (gets a .sig)
  wraith-<version>-<chip>-factory.bin   complete image for a first install at
                                        offset 0 (bootloader, partitions, app)
  ota_public_key.pem                    the key the firmware trusts, to verify
                                        .sig files
  wraith-<version>-<chip>-packages.txt  every package the build used, with its
                                        exact version
and release/notes.md (build number, files, install commands). Signing happens
later, in the release job that holds the private key.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parent))
from signing_key import public_key_pem  # noqa: E402 (sibling module)

CHIP = "esp32c3"  # the PlatformIO env and esptool's --chip name
CHIP_NAME = "ESP32-C3"
BUILD_DIR = Path(".pio/build") / CHIP
MARKER_MAGIC = b"WRAITHFW"  # fw_marker.h: magic + uint32 build, little-endian
VERSION_PATTERN = re.compile(r"^[0-9A-Za-z][0-9A-Za-z._-]{0,63}$")


class AssetNames(NamedTuple):
    firmware: str
    factory: str
    public_key: str
    packages: str


def fail(message: str) -> None:
    sys.exit(f"package.py: {message}")


def read_build(firmware: bytes) -> int:
    if firmware.count(MARKER_MAGIC) != 1:
        fail("firmware.bin must contain exactly one build marker")
    start = firmware.find(MARKER_MAGIC) + len(MARKER_MAGIC)
    return int.from_bytes(firmware[start:start + 4], "little")


def asset_prefix(version: str) -> str:
    return f"wraith-{version}-{CHIP}"


def asset_names(version: str) -> AssetNames:
    """Every file of a release, before signing (check_release.py accepts no others)."""
    prefix = asset_prefix(version)
    return AssetNames(f"{prefix}-firmware.bin", f"{prefix}-factory.bin", "ota_public_key.pem",
                      f"{prefix}-packages.txt")


def used_packages() -> str:
    """What the build was made of: platformio.ini pins the platform and the
    libraries, and the platform brings its own list of tools."""
    result = subprocess.run(["pio", "pkg", "list", "-e", CHIP], capture_output=True, text=True,
                            check=False)
    if result.returncode != 0 or not result.stdout.strip():
        fail(f"`pio pkg list` failed: {result.stderr.strip()}")
    return result.stdout


def notes(version: str, build: int) -> str:
    name = asset_prefix(version)
    return f"""For **{CHIP_NAME}** boards with 4 MB flash. Build number **{build}** (the UTC
build time, `yymmddHHMM`). The web UI is built into the firmware, so one image
updates both.

| File | Use |
|---|---|
| `{name}-firmware.bin` + `.sig` | Update over Wi-Fi: Settings → Firmware update (pick both files) |
| `{name}-factory.bin` | First install over USB, at offset `0x0`. **Erases saved settings.** |
| `ota_public_key.pem` | The key the firmware trusts; verifies the `.sig` files |
| `{name}-packages.txt` | The exact versions this was built from |
| `SHA256SUMS` + `.sig` | Checksums of every file, signed with the same key |

First install (esptool 5; with esptool 4 use `write_flash`):

```
esptool --chip {CHIP} write-flash 0x0 {name}-factory.bin
```

Verify a download:

```
openssl base64 -d -A -in SHA256SUMS.sig -out SHA256SUMS.sig.raw
openssl dgst -sha256 -verify ota_public_key.pem -signature SHA256SUMS.sig.raw SHA256SUMS
sha256sum -c SHA256SUMS
```
"""


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("version", help="release version, e.g. v1.2.0")
    parser.add_argument("--out", type=Path, default=Path("release"))
    args = parser.parse_args()
    if not VERSION_PATTERN.fullmatch(args.version):
        fail(f"'{args.version}' is not a usable version (letters, digits, . _ -)")

    inputs = {name: BUILD_DIR / name for name in ("firmware.bin", "firmware.factory.bin")}
    missing = [str(p) for p in inputs.values() if not p.is_file()]
    if missing:
        fail(f"missing {', '.join(missing)}; run `pio run` first")

    build = read_build(inputs["firmware.bin"].read_bytes())
    names = asset_names(args.version)

    assets = args.out / "assets"
    shutil.rmtree(args.out, ignore_errors=True)
    assets.mkdir(parents=True)
    shutil.copyfile(inputs["firmware.bin"], assets / names.firmware)
    shutil.copyfile(inputs["firmware.factory.bin"], assets / names.factory)
    (assets / names.packages).write_text(used_packages())
    try:
        (assets / names.public_key).write_text(public_key_pem())
    except ValueError as error:
        fail(str(error))
    (args.out / "notes.md").write_text(notes(args.version, build))

    print(f"Packaged {asset_prefix(args.version)} (build {build}) into {assets}:")
    for asset in sorted(assets.iterdir()):
        print(f"  {asset.name}  {asset.stat().st_size} bytes")
    github_output = os.environ.get("GITHUB_OUTPUT")
    if github_output:
        with open(github_output, "a") as f:
            f.write(f"build={build}\n")


if __name__ == "__main__":
    main()
