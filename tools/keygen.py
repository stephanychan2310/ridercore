#!/usr/bin/env python3
"""keygen.py - create the RiderCore device key used to seal the black box (HMAC-SHA256).

Writes 32 random bytes as hex to keys/device.key, which is git-ignored. The key
itself is never printed - only a short fingerprint (first 8 bytes of SHA-256 of
the key), so you can check the QNX target holds the same key: recorder prints the
same fingerprint when it starts.

  python tools/keygen.py                 create keys/device.key (refuses to overwrite)
  python tools/keygen.py --fingerprint   show the fingerprint of the existing key
  python tools/keygen.py --force         replace it (logs sealed with the old key
                                         then only verify with the old key!)

Then copy it to the target (as root) to /data/ridercore/device.key and chmod 600 it.
In production this key would live in a secure element and never leave it.
"""
import argparse
import hashlib
import os
import secrets
import sys

KEY_BYTES = 32
DEFAULT_PATH = os.path.join("keys", "device.key")


def fingerprint(key: bytes) -> str:
    return hashlib.sha256(key).digest()[:8].hex()


def read_key(path):
    with open(path) as f:
        return bytes.fromhex(f.read().strip())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=DEFAULT_PATH)
    ap.add_argument("--force", action="store_true", help="replace an existing key")
    ap.add_argument("--fingerprint", action="store_true", help="only show the existing key's fingerprint")
    a = ap.parse_args()

    if a.fingerprint:
        if not os.path.exists(a.out):
            sys.exit(f"no key at {a.out} - run without --fingerprint to create one")
        print(f"{a.out}: fingerprint {fingerprint(read_key(a.out))}")
        return

    if os.path.exists(a.out) and not a.force:
        sys.exit(f"{a.out} already exists (fingerprint {fingerprint(read_key(a.out))}). "
            f"Use --force to replace it.")

    os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
    key = secrets.token_bytes(KEY_BYTES)          # cryptographically secure random bytes
    fd = os.open(a.out, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)  # owner-only where supported
    with os.fdopen(fd, "w") as f:
        f.write(key.hex() + "\n")
    print(f"wrote {a.out} ({KEY_BYTES} bytes, fingerprint {fingerprint(key)}) - git-ignored, never commit it")
    print("copy it to the target as /data/ridercore/device.key and chmod 600 it there")


if __name__ == "__main__":
    main()
