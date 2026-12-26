import argparse
import base64
import getpass
import json
import re
import subprocess
import sys
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

import releases

SERVICE = "orc-buddy-release"
CAPACITY = {"fnk0104b": 6553600, "cyd": 1310720, "cyd-st7789": 1310720}


def load_key(encoded):
    key = serialization.load_der_private_key(
        base64.b64decode(encoded, validate=True), password=None
    )
    if not isinstance(key, ec.EllipticCurvePrivateKey) or not isinstance(
        key.curve, ec.SECP256R1
    ):
        raise TypeError("Expected a P-256 release key")
    return key


def public_text(key):
    return base64.b64encode(
        key.public_key().public_bytes(
            serialization.Encoding.DER,
            serialization.PublicFormat.SubjectPublicKeyInfo,
        )
    ).decode()


def pinned():
    return json.loads(releases.PUBLIC_KEY.read_text(encoding="ascii"))


def find_secret(keychain):
    result = subprocess.run(
        ["/usr/bin/security", "find-generic-password", "-s", SERVICE, "-w", *keychain],
        check=False,
        capture_output=True,
        text=True,
    )
    if result.returncode == 44:
        return None
    if result.returncode:
        raise ValueError(result.stderr.strip() or "Keychain access failed")
    return result.stdout.strip()


def store_secret(encoded, keychain):
    if find_secret(keychain) is not None:
        raise ValueError("The Keychain already has a Buddy release key")
    if not re.fullmatch(r"[A-Za-z0-9+/]+={0,2}", encoded):
        raise ValueError("Expected Base64-encoded PKCS#8 DER")
    target = "".join(f' "{path}"' for path in keychain)
    subprocess.run(
        ["/usr/bin/security", "-i"],
        check=False,
        input=f"add-generic-password -a buddy -s {SERVICE} -w {encoded}{target}\n",
        capture_output=True,
        text=True,
    )
    if find_secret(keychain) != encoded:
        raise ValueError("The Keychain did not save the release key")


def initialize(keychain):
    if pinned():
        raise ValueError("A release public key is already pinned. Use --import-key")
    key = ec.generate_private_key(ec.SECP256R1())
    private = key.private_bytes(
        serialization.Encoding.DER,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption(),
    )
    store_secret(base64.b64encode(private).decode(), keychain)
    releases.PUBLIC_KEY.write_text(json.dumps(public_text(key)) + "\n", "ascii")
    print("Pinned the public key. Rebuild firmware before signing a release.")


def import_key(encoded, keychain):
    if public_text(load_key(encoded)) != pinned():
        raise ValueError("Signing key does not match the pinned key")
    store_secret(encoded, keychain)
    print("Saved the release key in the Keychain.")


def sign(board, keychain, folder):
    encoded = find_secret(keychain)
    if encoded is None:
        raise ValueError("No release key in the Keychain. Run --import-key first")
    key = load_key(encoded)
    if public_text(key) != pinned():
        raise ValueError("Signing key does not match the pinned key")
    image = (folder / "firmware.bin").read_bytes()
    info = releases.describe(image, board, CAPACITY[board])
    if pinned().encode("ascii") not in image:
        raise ValueError("Rebuild with the pinned public key")
    signature = key.sign(releases.signed_bytes(info), ec.ECDSA(hashes.SHA256()))
    info["signature"] = base64.b64encode(signature).decode()
    releases.verify(info, board, CAPACITY[board])
    (folder / f"buddy-{board}.bin").write_bytes(image)
    (folder / f"buddy-{board}.json").write_text(
        json.dumps(info, separators=(",", ":")), "ascii"
    )
    print(f"Prepared buddy-{board}.bin and buddy-{board}.json in {folder}")


def main():
    parser = argparse.ArgumentParser(
        description="Sign Buddy releases on macOS with a key kept in the Keychain."
    )
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument(
        "--initialize", action="store_true", help="Create and pin a new publisher key"
    )
    mode.add_argument(
        "--import-key",
        action="store_true",
        help="Save the existing Base64 PKCS#8 key, read from a prompt or stdin",
    )
    mode.add_argument("--board", choices=CAPACITY, help="Sign this production build")
    parser.add_argument(
        "--keychain", type=Path, help="Keychain file (default: your login keychain)"
    )
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("Use sign-release.ps1 on Windows")
    keychain = [str(args.keychain.resolve())] if args.keychain else []
    try:
        if args.initialize:
            initialize(keychain)
        elif args.import_key:
            encoded = (
                getpass.getpass("Base64 PKCS#8 key: ")
                if sys.stdin.isatty()
                else sys.stdin.read()
            )
            import_key(encoded.strip(), keychain)
        else:
            root = Path(__file__).resolve().parent
            sign(args.board, keychain, root / ".pio" / "build" / args.board)
    except (OSError, TypeError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
