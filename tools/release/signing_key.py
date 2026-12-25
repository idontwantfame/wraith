#!/usr/bin/env python3
"""The OTA public key the firmware trusts, read from src/ota_signing.h.

    python3 tools/release/signing_key.py public-key    # print it (PEM)

The release workflow reads it from the checked-out source, not from the build, and
checks the signing key and the package against it (check_release.py).
"""

import re
import sys
from pathlib import Path

SIGNING_HEADER = Path("src/ota_signing.h")


def public_key_pem(header: Path = SIGNING_HEADER) -> str:
    source = header.read_text()
    match = re.search(r"kOtaPublicKeyPem\[\]\s*=(.*?);", source, re.S)
    if not match:
        raise ValueError(f"kOtaPublicKeyPem not found in {header}")
    pem = "".join(re.findall(r'"([^"]*)"', match.group(1))).replace("\\n", "\n")
    if "BEGIN PUBLIC KEY" not in pem or "PRIVATE" in pem:
        raise ValueError(f"kOtaPublicKeyPem in {header} is not a public key")
    return pem


def main(argv: list[str]) -> int:
    try:
        pem = public_key_pem()
    except (OSError, ValueError) as error:
        print(f"signing_key.py: {error}", file=sys.stderr)
        return 1
    if argv[1:] == ["public-key"]:
        sys.stdout.write(pem)
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
