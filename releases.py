"""Stable Buddy release metadata and bounded, anonymous GitHub downloads."""

import base64
import hashlib
import json
import re
import time
from pathlib import Path
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

REPO = "niradler/orc-buddy"
LATEST = f"https://api.github.com/repos/{REPO}/releases/latest"
PUBLIC_KEY = Path(__file__).resolve().parent / "src" / "release_key.inc"
BOARDS = {"fnk0104b", "cyd", "cyd-st7789"}
MAX_IMAGE = 16 * 1024 * 1024


def release_number(board, identity):
    if board not in BOARDS or not isinstance(identity, str):
        raise ValueError("Unknown Buddy profile")
    match = re.fullmatch(rf"ORC-BUDDY/{board}/stable/([1-9][0-9]{{0,9}})", identity)
    if not match or int(match[1]) > 0xFFFFFFFF:
        raise ValueError("Missing firmware release number")
    return int(match[1])


def validate_image(image, board, capacity):
    if board not in BOARDS or type(capacity) is not int or capacity <= 0:
        raise ValueError("Install OTA-capable Buddy firmware over USB first")
    if not 256 <= len(image) <= min(capacity, MAX_IMAGE):
        raise ValueError("Image does not fit the inactive app slot")
    if (
        image[0] != 0xE9
        or image[32:36] != bytes.fromhex("3254cdab")
        or f"ORC-BUDDY/{board}/production-v1".encode() + b"\x00" not in image
        or b"compare_code" in image
    ):
        raise ValueError(f"Expected a production firmware.bin for {board}")
    if image[23] != 1 or hashlib.sha256(image[:-32]).digest() != image[-32:]:
        raise ValueError("Invalid ESP image checksum")


def describe(image, board, capacity):
    validate_image(image, board, capacity)
    markers = set(re.findall(rb"ORC-BUDDY/[a-z0-9-]+/stable/[0-9]+(?=\x00)", image))
    if len(markers) != 1:
        raise ValueError("Expected one release identity")
    return {
        "board": board,
        "release": release_number(board, markers.pop().decode()),
        "size": len(image),
        "sha256": hashlib.sha256(image).hexdigest(),
    }


def signed_bytes(info):
    return "ORC-BUDDY-OTA-V1\n{board}\n{release}\n{size}\n{sha256}\n".format(
        **info
    ).encode("ascii")


def public_key():
    encoded = json.loads(PUBLIC_KEY.read_text(encoding="ascii"))
    key = serialization.load_der_public_key(base64.b64decode(encoded, validate=True))
    if not isinstance(key, ec.EllipticCurvePublicKey) or not isinstance(
        key.curve, ec.SECP256R1
    ):
        raise TypeError("Expected a P-256 release key")
    return key


def verify(info, board, capacity):
    if (
        not isinstance(info, dict)
        or set(info) != {"board", "release", "size", "sha256", "signature"}
        or info["board"] != board
        or board not in BOARDS
        or type(info["release"]) is not int
        or not 1 <= info["release"] <= 0xFFFFFFFF
        or type(info["size"]) is not int
        or type(capacity) is not int
        or not 256 <= info["size"] <= min(capacity, MAX_IMAGE)
        or not isinstance(info["sha256"], str)
        or not re.fullmatch("[0-9a-f]{64}", info["sha256"])
        or not isinstance(info["signature"], str)
        or len(info["signature"]) > 96
    ):
        raise ValueError("Invalid Buddy release")
    public_key().verify(
        base64.b64decode(info["signature"], validate=True),
        signed_bytes(info),
        ec.ECDSA(hashes.SHA256()),
    )


class GitHubRedirects(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        target = urlsplit(newurl)
        if target.scheme != "https" or target.netloc not in {
            "github.com",
            "release-assets.githubusercontent.com",
            "objects.githubusercontent.com",
        }:
            raise ValueError("Unexpected release redirect")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def download(url, limit):
    request = Request(url, headers={"User-Agent": "orc-buddy-bridge"})
    deadline = time.monotonic() + 60
    with build_opener(GitHubRedirects()).open(request, timeout=10) as response:
        data = bytearray()
        while len(data) <= limit:
            if time.monotonic() >= deadline:
                raise TimeoutError("Release download timed out")
            chunk = response.read1(min(65536, limit + 1 - len(data)))
            if not chunk:
                return bytes(data)
            data.extend(chunk)
    raise ValueError("Oversized release asset")


def latest(status):
    board = status["board"]
    running = release_number(board, status["firmware_id"])
    attempted = status["ota_attempt"]
    if type(attempted) is not int or not 0 <= attempted <= 0xFFFFFFFF:
        raise ValueError("Invalid OTA history")
    try:
        release = json.loads(download(LATEST, 512 * 1024))
    except HTTPError as exc:
        if exc.code == 404:
            return None
        raise
    if release["draft"] is not False or release["prerelease"] is not False:
        return None
    tag = release["tag_name"]
    if not re.fullmatch(r"v?[0-9]+\.[0-9]+\.[0-9]+", tag):
        return None
    stem = f"buddy-{board}"
    names = {a["name"] for a in release["assets"]}
    if not {stem + ".json", stem + ".bin"} <= names:
        return None
    base = f"https://github.com/{REPO}/releases/download/{tag}/{stem}"
    info = json.loads(download(base + ".json", 2048))
    verify(info, board, status["ota_size"])
    if info["release"] <= max(running, attempted):
        return None
    image = download(base + ".bin", info["size"])
    if describe(image, board, status["ota_size"]) != {
        k: v for k, v in info.items() if k != "signature"
    }:
        raise ValueError("Release does not match its signed manifest")
    return image, dict(info, cmd="auto_update")
