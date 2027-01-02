#!/usr/bin/env python3
"""Create private credentials for one Pixoo64 without replacing existing keys."""

import base64
import os
from pathlib import Path
import secrets


def main():
    path = Path(__file__).resolve().parents[1] / "esphome" / "secrets.yaml"
    password = secrets.token_hex(16)
    key = base64.b64encode(secrets.token_bytes(32)).decode("ascii")
    os.umask(0o077)
    try:
        with path.open("x", encoding="ascii") as output:
            output.write(f'fallback_ap_password: "{password}"\n')
            output.write(f'api_encryption_key: "{key}"\n')
    except FileExistsError:
        raise SystemExit(f"Refusing to overwrite {path}") from None


if __name__ == "__main__":
    main()
