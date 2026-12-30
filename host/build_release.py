"""Generate Tencent Cloud COS OTA release bundle (latest.json + versioned .bin).

Usage:
    python build_release.py
    python build_release.py --notes "优化蓝牙 OTA 与双端协同控制"
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import time
import zlib

ROOT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION_H = os.path.join(ROOT_DIR, "XIN_Power_V3", "Core", "INC", "firmware_version.h")
FW_BIN = os.path.join(ROOT_DIR, "XIN_Power_V3", "MDK-ARM", "Objects", "XIN_Power.bin")
OUT_DIR = os.path.join(ROOT_DIR, "release", "power-ota")


def read_firmware_version(path: str) -> str:
    with open(path, "r", encoding="utf-8") as f:
        text = f.read()
    major = re.search(r"#define\s+XIN_POWER_FIRMWARE_MAJOR\s+(\d+)", text)
    minor = re.search(r"#define\s+XIN_POWER_FIRMWARE_MINOR\s+(\d+)", text)
    patch = re.search(r"#define\s+XIN_POWER_FIRMWARE_PATCH\s+(\d+)", text)
    if not (major and minor and patch):
        raise RuntimeError(f"Cannot parse firmware version from {path}")
    return f"{major.group(1)}.{minor.group(1)}.{patch.group(1)}"


def main() -> None:
    parser = argparse.ArgumentParser(description="Build XIN Power V3 COS OTA release bundle.")
    parser.add_argument(
        "--notes",
        default="支持上位机与本地触摸屏同时控制；修复 INA226 读数冻结自愈；优化蓝牙 OTA 与串口识别。",
        help="Release notes shown inside XIN Power V3 Studio.",
    )
    parser.add_argument("--bin", dest="bin_path", default=FW_BIN, help="Path to compiled XIN_Power.bin")
    parser.add_argument("--out", dest="out_dir", default=OUT_DIR, help="Output directory")
    args = parser.parse_args()

    if not os.path.isfile(args.bin_path):
        raise FileNotFoundError(f"Firmware binary not found: {args.bin_path}")

    version = read_firmware_version(VERSION_H)
    with open(args.bin_path, "rb") as f:
        data = f.read()

    size = len(data)
    crc32 = f"{zlib.crc32(data) & 0xFFFFFFFF:08X}"
    sha256 = hashlib.sha256(data).hexdigest().lower()
    out_filename = f"XIN_Power_v{version}.bin"

    os.makedirs(args.out_dir, exist_ok=True)
    for name in os.listdir(args.out_dir):
        if name.startswith("XIN_Power_v") and name.endswith(".bin") and name != out_filename:
            try:
                os.remove(os.path.join(args.out_dir, name))
            except OSError:
                pass
    out_bin = os.path.join(args.out_dir, out_filename)
    shutil.copy2(args.bin_path, out_bin)

    manifest = {
        "hw": "PY32F403_V3",
        "version": version,
        "min_bl": 1,
        "size": size,
        "crc32": crc32,
        "sha256": sha256,
        "file": out_filename,
        "notes": args.notes,
        "released_at": time.strftime("%Y-%m-%d %H:%M:%S"),
    }
    manifest_path = os.path.join(args.out_dir, "latest.json")
    with open(manifest_path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
        f.write("\n")

    print(f"Release bundle ready: {args.out_dir}")
    print(f"  version : {version}")
    print(f"  file    : {out_filename} ({size} bytes)")
    print(f"  crc32   : {crc32}")
    print(f"  sha256  : {sha256}")
    print(f"  manifest: {manifest_path}")


if __name__ == "__main__":
    main()
