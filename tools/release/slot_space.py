#!/usr/bin/env python3
"""Print how much room is left in an update slot.

    python3 tools/release/slot_space.py .pio/build/esp32c3/firmware.bin

The slot size can't be changed on devices in the field, so an image that no longer
fits ends updates over Wi-Fi for good. This warns well before that.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from partitions import first_app_slot  # noqa: E402 (sibling module)

WARN_BELOW = 64 * 1024


def report(image_size: int, slot_size: int) -> tuple[str, bool]:
    """The line to print, and whether the image fits."""
    left = slot_size - image_size
    text = f"Firmware: {image_size} of {slot_size} bytes, {left} left"
    if left < 0:
        return f"::error::{text}: it doesn't fit the update slot", False
    if left < WARN_BELOW:
        return f"::warning::{text} (less than {WARN_BELOW}): time to save space", True
    return text, True


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    text, fits = report(Path(argv[1]).stat().st_size, first_app_slot().size)
    print(text)
    return 0 if fits else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
