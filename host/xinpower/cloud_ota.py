"""Tencent Cloud COS cloud OTA manifest checker and verified downloader."""

from __future__ import annotations

import hashlib
import json
import os
import re
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib
from typing import Any, Callable, Optional

DEFAULT_COS_BASE_URL = os.environ.get(
    "XINPOWER_OTA_URL",
    "https://xin-power-v3-ota-1553544051.cos.ap-guangzhou.myqcloud.com",
)
DEFAULT_CHANNEL = "power-ota"
EXPECTED_HW_ID = "PY32F403_V3"


def parse_semver(ver: str) -> tuple[int, int, int]:
    """Parse '3.6.12' / 'v3.6.12' into a comparable 3-tuple."""
    nums = [int(x) for x in re.findall(r"\d+", str(ver or ""))]
    while len(nums) < 3:
        nums.append(0)
    return (nums[0], nums[1], nums[2])


def normalize_base_url(base_url: Optional[str]) -> str:
    url = (base_url or DEFAULT_COS_BASE_URL).strip().rstrip("/")
    if not url:
        return DEFAULT_COS_BASE_URL
    if not (url.startswith("https://") or url.startswith("http://")):
        url = "https://" + url
    return url


def _manifest_url(base_url: str, channel: str = DEFAULT_CHANNEL) -> str:
    base = normalize_base_url(base_url)
    return f"{base}/{channel.strip('/')}/latest.json?t={int(time.time())}"


def _firmware_url(base_url: str, filename: str, channel: str = DEFAULT_CHANNEL) -> str:
    if filename.startswith("https://") or filename.startswith("http://"):
        return filename
    base = normalize_base_url(base_url)
    safe = filename.lstrip("/")
    if safe.startswith(channel.strip("/") + "/"):
        return f"{base}/{safe}"
    return f"{base}/{channel.strip('/')}/{safe}"


def check_cloud_update(
    base_url: Optional[str] = None,
    current_version: str = "",
    channel: str = DEFAULT_CHANNEL,
    timeout_s: float = 8.0,
) -> dict[str, Any]:
    """Fetch latest.json from Tencent Cloud COS and compare versions."""
    url = _manifest_url(base_url or DEFAULT_COS_BASE_URL, channel)
    req = urllib.request.Request(
        url,
        headers={
            "User-Agent": "XIN-Power-V3-Studio/2.0",
            "Cache-Control": "no-cache",
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout_s) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            raise RuntimeError("云端尚未发布可用固件（404）")
        if exc.code == 403:
            raise RuntimeError("云端更新服务访问受限（403）")
        raise RuntimeError(f"云端检查失败（HTTP {exc.code}）")
    except Exception as exc:
        raise RuntimeError(f"无法连接云端更新服务器：{exc}")

    try:
        manifest = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise RuntimeError(f"latest.json 格式错误：{exc}")

    if not isinstance(manifest, dict) or not manifest.get("version") or not manifest.get("file"):
        raise RuntimeError("latest.json 缺少必要字段（version / file）")

    latest_ver = str(manifest["version"]).lstrip("vV").strip()
    cur_ver = str(current_version or "").lstrip("vV").strip()
    manifest_out = {
        "hw": str(manifest.get("hw", EXPECTED_HW_ID)),
        "version": latest_ver,
        "min_bl": int(manifest.get("min_bl", 1)),
        "size": int(manifest.get("size", 0)),
        "crc32": str(manifest.get("crc32", "")).upper(),
        "sha256": str(manifest.get("sha256", "")).lower(),
        "file": str(manifest["file"]),
        "notes": str(manifest.get("notes", "")),
        "released_at": str(manifest.get("released_at", "")),
    }
    has_update = bool(parse_semver(latest_ver) > parse_semver(cur_ver)) if cur_ver else False
    dl_url = _firmware_url(base_url or DEFAULT_COS_BASE_URL, manifest_out["file"], channel)
    return {
        "ok": True,
        "has_update": has_update,
        "current_version": cur_ver,
        "manifest": manifest_out,
        "download_url": dl_url,
        "checked_at": time.strftime("%H:%M:%S"),
    }


def download_and_verify_firmware(
    manifest: dict[str, Any],
    base_url: Optional[str] = None,
    channel: str = DEFAULT_CHANNEL,
    on_progress: Optional[Callable[[int, int], None]] = None,
    timeout_s: float = 30.0,
) -> str:
    """Download firmware binary to a temp file and verify size, SHA-256, and CRC32."""
    hw = str(manifest.get("hw") or EXPECTED_HW_ID)
    if hw != EXPECTED_HW_ID:
        raise RuntimeError(f"固件硬件型号不匹配：{hw}（需要 {EXPECTED_HW_ID}）")

    dl_url = _firmware_url(base_url or DEFAULT_COS_BASE_URL, str(manifest["file"]), channel)
    expected_size = int(manifest.get("size") or 0)
    expected_sha256 = str(manifest.get("sha256") or "").lower().strip()
    expected_crc32 = str(manifest.get("crc32") or "").upper().strip()

    req = urllib.request.Request(
        dl_url,
        headers={
            "User-Agent": "XIN-Power-V3-Studio/2.0",
            "Cache-Control": "no-cache",
        },
    )
    ext = os.path.splitext(str(manifest["file"]))[1].lower() or ".bin"
    fd, tmp_path = tempfile.mkstemp(prefix="xinpower_cos_", suffix=ext)
    hasher = hashlib.sha256()
    crc = 0
    done = 0
    try:
        with urllib.request.urlopen(req, timeout=timeout_s) as resp, os.fdopen(fd, "wb") as f:
            total = expected_size or int(resp.headers.get("Content-Length") or 0)
            while True:
                chunk = resp.read(16384)
                if not chunk:
                    break
                f.write(chunk)
                hasher.update(chunk)
                crc = zlib.crc32(chunk, crc)
                done += len(chunk)
                if on_progress:
                    on_progress(done, total)

        if expected_size > 0 and done != expected_size:
            raise RuntimeError(f"固件大小校验失败：实得 {done} B，预期 {expected_size} B")

        actual_sha256 = hasher.hexdigest().lower()
        if expected_sha256 and actual_sha256 != expected_sha256:
            raise RuntimeError("固件 SHA-256 校验失败，文件可能已损坏")

        actual_crc32 = f"{crc & 0xFFFFFFFF:08X}"
        if expected_crc32 and actual_crc32 != expected_crc32:
            raise RuntimeError(f"固件 CRC32 校验失败：实得 {actual_crc32}，预期 {expected_crc32}")

        return tmp_path
    except Exception:
        if os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except Exception:
                pass
        raise
