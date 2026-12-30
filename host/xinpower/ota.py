"""Reusable Dual-UART OTA client for XIN Power V3 (USB-C USART1 / J3 USART2).

Designed to be embedded directly in the PC Host GUI as well as invoked from CLI:
    python -m xinpower.ota --port COM6 --firmware XIN_Power.bin
"""

from __future__ import annotations

import argparse
import os
import struct
import time
import zlib
from dataclasses import dataclass
from typing import Callable, Optional

import serial

OTA_APP_BASE = 0x08008000
OTA_APP_MAX_SIZE = 0x00058000
OTA_HW_ID_V3 = "F4030003"
OTA_CHUNK_SIZE = 128


@dataclass
class OtaDeviceInfo:
    version: str
    hw_id: str
    bl_present: bool
    app_base: int
    max_len: int
    active: bool
    trial: bool
    raw: str


def load_firmware_image(path: str) -> bytes:
    """Load a raw .bin or Intel .hex image starting at OTA_APP_BASE."""
    ext = os.path.splitext(path)[1].lower()
    if ext == ".bin":
        with open(path, "rb") as f:
            data = f.read()
    elif ext == ".hex":
        data = _parse_intel_hex(path, OTA_APP_BASE)
    else:
        raise ValueError(f"Unsupported firmware file type: {ext} (use .bin or .hex)")

    if len(data) < 8 or len(data) > OTA_APP_MAX_SIZE:
        raise ValueError(f"Firmware size {len(data)} out of range [8, {OTA_APP_MAX_SIZE}]")

    sp, reset = struct.unpack_from("<II", data, 0)
    if not (0x20000000 <= sp <= 0x20010000 and (sp & 7) == 0):
        raise ValueError(f"Invalid initial SP 0x{sp:08X} in firmware image")
    if not ((reset & 1) == 1 and OTA_APP_BASE <= (reset & ~1) < OTA_APP_BASE + len(data)):
        raise ValueError(
            f"Invalid Reset_Handler 0x{reset:08X} (expected inside 0x{OTA_APP_BASE:08X}..0x{OTA_APP_BASE + len(data):08X})"
        )
    return data


def _parse_intel_hex(path: str, base_addr: int) -> bytes:
    ext_linear = 0
    mem: dict[int, int] = {}
    with open(path, "r", encoding="ascii") as f:
        for line in f:
            line = line.strip()
            if not line or not line.startswith(":"):
                continue
            count = int(line[1:3], 16)
            addr = int(line[3:7], 16)
            rtype = int(line[7:9], 16)
            payload = bytes.fromhex(line[9 : 9 + count * 2])
            if rtype == 0x00:
                full = (ext_linear << 16) | addr
                for i, b in enumerate(payload):
                    mem[full + i] = b
            elif rtype == 0x04:
                ext_linear = int.from_bytes(payload, "big")
            elif rtype == 0x01:
                break
    if not mem:
        raise ValueError("Empty Intel HEX file")
    min_a, max_a = min(mem), max(mem)
    if min_a < base_addr:
        raise ValueError(f"HEX starts at 0x{min_a:08X}, below OTA_APP_BASE 0x{base_addr:08X}")
    length = (max_a - base_addr) + 1
    out = bytearray(b"\xff" * length)
    for a, b in mem.items():
        out[a - base_addr] = b
    return bytes(out)


def parse_version_code(ver_str: str) -> int:
    """Encode '3.3.0' into 0x00030300."""
    parts = [int(x) for x in ver_str.strip().lstrip("vV").split(".")]
    while len(parts) < 3:
        parts.append(0)
    return ((parts[0] & 0xFF) << 16) | ((parts[1] & 0xFF) << 8) | (parts[2] & 0xFF)


class OtaClient:
    """Stateful OTA client over a pyserial port (USB-C or J3 wireless bridge)."""

    def __init__(
        self,
        port: str,
        baudrate: int = 115200,
        timeout: float = 0.2,
        ser: Optional[serial.Serial] = None,
    ):
        self.port = port
        self.baudrate = baudrate
        self.timeout = timeout
        self._ser: Optional[serial.Serial] = ser
        self._borrowed_ser: bool = ser is not None

    def open(self) -> None:
        if self._ser is None or not self._ser.is_open:
            self._ser = serial.Serial(
                self.port,
                baudrate=self.baudrate,
                timeout=self.timeout,
                write_timeout=1.0,
            )
            self._borrowed_ser = False
        self._ser.reset_input_buffer()

    def close(self) -> None:
        if self._ser is not None and not self._borrowed_ser:
            try:
                self._ser.close()
            finally:
                self._ser = None

    def __enter__(self) -> "OtaClient":
        self.open()
        return self

    def __exit__(self, *_exc) -> None:
        self.close()

    def _send_and_wait(self, cmd: str, prefix: str = "@OTA,", timeout_s: float = 2.0) -> str:
        assert self._ser is not None
        self._ser.reset_input_buffer()
        self._ser.write((cmd + "\n").encode("ascii"))
        self._ser.flush()
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            raw = self._ser.readline()
            if not raw:
                continue
            line = raw.decode("ascii", errors="ignore").strip()
            if line.startswith(prefix):
                return line
        raise TimeoutError(f"Timed out waiting for {prefix} response to '{cmd[:40]}'")

    def query_info(self, timeout_s: float = 2.0) -> OtaDeviceInfo:
        line = self._send_and_wait("OTA INFO", "@OTA,INFO,", timeout_s=timeout_s)
        kv = {}
        for item in line[len("@OTA,INFO,") :].split(","):
            if "=" in item:
                k, v = item.split("=", 1)
                kv[k] = v
        return OtaDeviceInfo(
            version=kv.get("ver", "?"),
            hw_id=kv.get("hw", "?"),
            bl_present=kv.get("bl", "0") == "1",
            app_base=int(kv.get("app_base", "0"), 16),
            max_len=int(kv.get("max_len", "0")),
            active=kv.get("active", "0") == "1",
            trial=kv.get("trial", "0") == "1",
            raw=line,
        )

    def abort(self) -> str:
        return self._send_and_wait("OTA ABORT", "@OTA,", timeout_s=2.0)

    def flash_firmware(
        self,
        firmware_path: str,
        version_code: int = 0x00030300,
        chunk_size: int = OTA_CHUNK_SIZE,
        max_retries: int = 3,
        wait_confirm: bool = True,
        on_progress: Optional[Callable[[int, int, str], None]] = None,
    ) -> OtaDeviceInfo:
        data = load_firmware_image(firmware_path)
        total = len(data)
        img_crc = zlib.crc32(data) & 0xFFFFFFFF

        def report(sent: int, msg: str) -> None:
            if on_progress:
                on_progress(sent, total, msg)

        info = self.query_info()
        if info.hw_id != OTA_HW_ID_V3:
            raise RuntimeError(f"Hardware ID mismatch: device={info.hw_id}, expected={OTA_HW_ID_V3}")
        if not info.bl_present:
            raise RuntimeError("V3 Bootloader not detected on device (bl=0)")
        if info.active:
            self.abort()

        report(0, f"Connected v{info.version}, starting OTA ({total} B, CRC32={img_crc:08X})")
        resp = self._send_and_wait(f"OTA BEGIN {total} {img_crc:08X} {version_code:08X}", timeout_s=3.0)
        if not resp.startswith("@OTA,OK,BEGIN"):
            raise RuntimeError(f"OTA BEGIN failed: {resp}")

        try:
            offset = 0
            while offset < total:
                chunk = data[offset : offset + chunk_size]
                ccrc = zlib.crc32(chunk) & 0xFFFFFFFF
                cmd = f"OTA DATA {offset:06X} {chunk.hex().upper()} {ccrc:08X}"
                expected = f"@OTA,OK,DATA,{offset:06X}"
                last_err: Optional[Exception] = None
                for _attempt in range(max_retries):
                    try:
                        resp = self._send_and_wait(cmd, timeout_s=2.5)
                        if resp == expected:
                            last_err = None
                            break
                        last_err = RuntimeError(f"Unexpected reply at 0x{offset:06X}: {resp}")
                    except TimeoutError as exc:
                        last_err = exc
                if last_err is not None:
                    raise last_err
                offset += len(chunk)
                report(offset, f"Uploading {offset}/{total} B ({offset * 100 // total}%)")

            report(total, "Verifying full image CRC32 in W25Q256...")
            resp = self._send_and_wait("OTA END", timeout_s=6.0)
            if not resp.startswith("@OTA,OK,END"):
                raise RuntimeError(f"OTA END failed: {resp}")

            report(total, "Staging update and rebooting into V3 Bootloader...")
            resp = self._send_and_wait("OTA APPLY", timeout_s=3.0)
            if not resp.startswith("@OTA,OK,APPLY"):
                raise RuntimeError(f"OTA APPLY failed: {resp}")
        except Exception:
            try:
                self.abort()
            except Exception:
                pass
            raise

        if not wait_confirm:
            return info

        # Bootloader runs at HSI 8 MHz, backs up 352 KiB to W25Q256 + programs App + 2 s trial
        report(total, "Waiting for Bootloader backup, flash & trial confirmation...")
        time.sleep(3.0)
        deadline = time.monotonic() + 90.0
        confirmed: Optional[OtaDeviceInfo] = None
        while time.monotonic() < deadline:
            try:
                post = self.query_info(timeout_s=1.0)
                if not post.trial:
                    confirmed = post
                    break
                report(total, f"New firmware v{post.version} booted in TRIAL, waiting confirm...")
            except Exception:
                pass
            time.sleep(0.6)

        if confirmed is None:
            raise TimeoutError("Device did not confirm new firmware after OTA APPLY")
        report(total, f"OTA confirmed! Running v{confirmed.version} (bl={int(confirmed.bl_present)})")
        return confirmed


def main() -> None:
    parser = argparse.ArgumentParser(description="XIN Power V3 Dual-UART OTA Updater")
    parser.add_argument("--port", required=True, help="Serial port (e.g. COM6)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default 115200)")
    parser.add_argument("--firmware", help="Path to .bin or .hex firmware image")
    parser.add_argument("--version", default="3.3.0", help="Version string (default 3.3.0)")
    parser.add_argument("--info", action="store_true", help="Only query OTA INFO")
    args = parser.parse_args()

    with OtaClient(args.port, args.baud) as client:
        if args.info or not args.firmware:
            info = client.query_info()
            print(info.raw)
            return

        last_pct = [-1]

        def on_prog(sent: int, total: int, msg: str) -> None:
            pct = (sent * 100 // total) if total else 0
            if pct != last_pct[0] or sent in (0, total):
                last_pct[0] = pct
                print(f"[{pct:3d}%] {msg}", flush=True)

        client.flash_firmware(
            args.firmware,
            version_code=parse_version_code(args.version),
            on_progress=on_prog,
        )


if __name__ == "__main__":
    main()
