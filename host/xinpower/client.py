"""Thread-safe Python SDK for XIN Power V3 Unified XP / FAN / OTA Protocol.

Works identically over USB-C (USART1) and J3 Expansion / Wireless bridge (USART2).
"""

from __future__ import annotations

import re
import threading
import time
from dataclasses import dataclass
from typing import Any, Optional

try:
    import winreg
except ImportError:
    winreg = None

import serial
import serial.tools.list_ports

from .faults import describe_clear_error, describe_fault


@dataclass
class DeviceInfo:
    version: str
    hardware: str
    proto: int
    vmin_mv: int
    vmax_mv: int
    imin_ma: int
    imax_ma: int
    bl_present: bool
    fan_start_c: int
    raw: str
    fan_stop_c: int = 35
    otp_c: int = 75
    reset_cause: str = "UNK"


@dataclass
class Telemetry:
    output_on: bool
    mode: str          # OFF | CV | CC | FAULT
    source: str        # NONE | LOCAL | USB | J3
    vset_mv: int
    iset_ma: int
    vin_mv: int
    iin_ma: int
    vout_mv: int
    iout_ma: int
    pout_mw: int
    temp_decic: int
    fan_pct: int
    fault: str
    mah: int
    mwh: int
    timestamp: float
    trip_v_mv: int = 0
    trip_i_ma: int = 0

    @property
    def temp_c(self) -> float:
        return self.temp_decic / 10.0

    def to_dict(self) -> dict:
        return {
            "output_on": self.output_on,
            "mode": self.mode,
            "source": self.source,
            "vset_v": round(self.vset_mv / 1000.0, 3),
            "iset_a": round(self.iset_ma / 1000.0, 3),
            "vin_v": round(self.vin_mv / 1000.0, 3),
            "iin_a": round(self.iin_ma / 1000.0, 3),
            "vout_v": round(self.vout_mv / 1000.0, 3),
            "iout_a": round(self.iout_ma / 1000.0, 3),
            "pout_w": round(self.pout_mw / 1000.0, 3),
            "temp_c": round(self.temp_decic / 10.0, 1),
            "fan_pct": self.fan_pct,
            "fault": self.fault,
            "fault_detail": describe_fault(self.fault, telemetry=self) if self.fault and self.fault != "NONE" else None,
            "mah": self.mah,
            "mwh": self.mwh,
            "trip_v_v": round(self.trip_v_mv / 1000.0, 3),
            "trip_i_a": round(self.trip_i_ma / 1000.0, 3),
        }


@dataclass
class FanInfo:
    mode: str          # AUTO | MANUAL
    duty_pct: int
    start_c: int
    temp_decic: int
    stop_c: int = 35
    otp_c: int = 75


@dataclass
class VcalInfo:
    ref_source: int     # 0=factory, 1=INA226, 2=DMM
    point_count: int
    gain_ppm: int
    offset_dmv: int
    raw_mv: int
    cal_mv: int
    dac: int
    hold: bool
    output_on: bool

    @property
    def source_name(self) -> str:
        return {0: "FACTORY", 1: "INA226", 2: "DMM"}.get(self.ref_source, "UNKNOWN")


@dataclass
class VcalMeasure:
    raw_mv: int
    cal_mv: int
    dac: int
    target_mv: int
    demand_mv: int
    iout_ma: int
    output_on: bool
    mode: str
    fault: str = "NONE"


def _lookup_bt_device_name(mac_hex: str) -> str:
    if winreg is None or not mac_hex:
        return ""
    key_path = rf"SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices\{mac_hex.lower()}"
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key_path) as key:
            val, _ = winreg.QueryValueEx(key, "Name")
            if isinstance(val, bytes):
                return val.decode("utf-8", errors="replace").rstrip("\x00").strip()
            if isinstance(val, str):
                return val.rstrip("\x00").strip()
    except OSError:
        return ""
    except Exception:
        return ""
    return ""


def _com_sort_num(dev: str) -> int:
    m = re.search(r"(\d+)", dev or "")
    return int(m.group(1)) if m else 9999


def list_serial_ports() -> list[dict[str, Any]]:
    ports: list[dict[str, Any]] = []
    for p in serial.tools.list_ports.comports():
        dev = p.device
        raw_desc = (p.description or "").strip()
        raw_desc = re.sub(rf"\s*\({re.escape(dev)}\)\s*$", "", raw_desc, flags=re.IGNORECASE).strip()
        hwid = (p.hwid or "").strip()
        hwid_u = hwid.upper()
        desc_u = raw_desc.upper()

        bt_name = ""
        is_xin = False
        if "BTHENUM" in hwid_u:
            m = re.search(r"&([0-9A-Fa-f]{12})(?:_C|[^0-9A-Fa-f]|$)", hwid)
            mac = m.group(1).upper() if m else ""
            if mac and mac != "000000000000":
                bt_name = _lookup_bt_device_name(mac)
                kind = "bt_out"
                is_xin = bool(bt_name and ("XIN_POWER" in bt_name.upper() or "XINPOWER" in bt_name.upper()))
                description = f"蓝牙 · {bt_name}" if bt_name else f"蓝牙传出 ({mac[-4:]})"
                priority = 1 if is_xin else 3
            else:
                kind = "bt_in"
                description = "蓝牙传入端口（无需选择）"
                priority = 9
        elif any(k in desc_u for k in ("CH340", "USB-SERIAL", "USB 串行", "CP210", "FT232", "USB SERIAL")):
            kind = "usb"
            is_xin = any(k in desc_u for k in ("CH340", "USB-SERIAL", "USB 串行"))
            description = raw_desc
            priority = 0 if is_xin else 2
        else:
            kind = "other"
            description = raw_desc
            priority = 5

        ports.append(
            {
                "device": dev,
                "description": description,
                "kind": kind,
                "bt_name": bt_name,
                "is_xin": is_xin,
                "priority": priority,
            }
        )
    return sorted(ports, key=lambda x: (x["priority"], _com_sort_num(x["device"]), x["device"]))


def _parse_kv(payload: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for item in payload.split(","):
        if "=" in item:
            k, v = item.split("=", 1)
            out[k.strip()] = v.strip()
    return out


class XinPowerClient:
    """Thread-safe serial client with optional software safety limits."""

    def __init__(
        self,
        port: str,
        baudrate: int = 115200,
        timeout: float = 0.2,
        max_voltage_v: float = 32.0,
        max_current_a: float = 8.0,
    ):
        self.port = port
        self.baudrate = baudrate
        self.timeout = timeout
        self.max_voltage_v = max_voltage_v
        self.max_current_a = max_current_a
        self._lock = threading.RLock()
        self._ser: Optional[serial.Serial] = None

    @property
    def is_open(self) -> bool:
        return self._ser is not None and self._ser.is_open

    def open(self) -> None:
        with self._lock:
            if not self.is_open:
                self._ser = serial.Serial(
                    self.port,
                    baudrate=self.baudrate,
                    timeout=self.timeout,
                    write_timeout=1.0,
                )
                self._ser.reset_input_buffer()
                try:
                    self._command("XP LEGACY 0", "@XP,", timeout_s=0.25, retries=0)
                except Exception:
                    pass

    def close(self) -> None:
        with self._lock:
            if self._ser is not None:
                try:
                    if self._ser.is_open:
                        self._ser.write_timeout = 0.2
                        self._ser.write(b"XP LEGACY 1\n")
                except Exception:
                    pass
                try:
                    self._ser.close()
                finally:
                    self._ser = None

    def __enter__(self) -> "XinPowerClient":
        self.open()
        return self

    def __exit__(self, *_exc) -> None:
        self.close()

    def _command(self, cmd: str, prefix: str, timeout_s: float = 1.5, retries: int = 1) -> str:
        last_err: Optional[Exception] = None
        for _ in range(retries + 1):
            with self._lock:
                if not self.is_open:
                    raise RuntimeError("Serial port is not open")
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
                last_err = TimeoutError(f"Timeout waiting for {prefix} response to '{cmd}'")
        assert last_err is not None
        raise last_err

    def get_info(self) -> DeviceInfo:
        line = self._command("XP INFO", "@XP,INFO,")
        kv = _parse_kv(line[len("@XP,INFO,") :])
        fan_start_c = int(kv.get("fan_start", "40"))
        fan_stop_c = int(kv.get("fan_stop", str(max(25, fan_start_c - 5))))
        return DeviceInfo(
            version=kv.get("ver", "?"),
            hardware=kv.get("hw", "?"),
            proto=int(kv.get("proto", "0")),
            vmin_mv=int(kv.get("vmin", "2400")),
            vmax_mv=int(kv.get("vmax", "32000")),
            imin_ma=int(kv.get("imin", "100")),
            imax_ma=int(kv.get("imax", "8000")),
            bl_present=kv.get("bl", "0") == "1",
            fan_start_c=fan_start_c,
            fan_stop_c=fan_stop_c,
            otp_c=int(kv.get("otp", "75")),
            reset_cause=kv.get("rst", "UNK"),
            raw=line,
        )

    def get_status(self) -> Telemetry:
        line = self._command("XP STAT", "@XP,STAT,")
        kv = _parse_kv(line[len("@XP,STAT,") :])
        return Telemetry(
            output_on=kv.get("out", "0") == "1",
            mode=kv.get("mode", "OFF"),
            source=kv.get("src", "NONE"),
            vset_mv=int(kv.get("vset", "0")),
            iset_ma=int(kv.get("iset", "0")),
            vin_mv=int(kv.get("vin", "0")),
            iin_ma=int(kv.get("iin", "0")),
            vout_mv=int(kv.get("vout", "0")),
            iout_ma=int(kv.get("iout", "0")),
            pout_mw=int(kv.get("pout", "0")),
            temp_decic=int(kv.get("temp", "0")),
            fan_pct=int(kv.get("fan", "0")),
            fault=kv.get("fault", "NONE"),
            mah=int(kv.get("mah", "0")),
            mwh=int(kv.get("mwh", "0")),
            timestamp=time.time(),
            trip_v_mv=int(kv.get("trip_v", "0")),
            trip_i_ma=int(kv.get("trip_i", "0")),
        )

    def set_target(self, voltage_v: float, current_a: float) -> str:
        if voltage_v < 2.4 or voltage_v > self.max_voltage_v:
            raise ValueError(
                f"Requested {voltage_v:.3f} V outside safe range [2.400, {self.max_voltage_v:.3f}] V"
            )
        if current_a < 0.1 or current_a > self.max_current_a:
            raise ValueError(
                f"Requested {current_a:.3f} A outside safe range [0.100, {self.max_current_a:.3f}] A"
            )
        mv = int(round(voltage_v * 1000.0))
        ma = int(round(current_a * 1000.0))
        resp = self._command(f"XP SET {mv} {ma}", "@XP,", retries=0)
        if not resp.startswith("@XP,OK,SET"):
            raise RuntimeError(f"XP SET rejected: {resp}")
        return resp

    def set_output(self, enabled: bool) -> str:
        resp = self._command(f"XP OUT {1 if enabled else 0}", "@XP,", retries=0)
        if not resp.startswith("@XP,OK,OUT"):
            raise RuntimeError(f"XP OUT rejected: {resp}")
        return resp

    def clear_fault(self) -> str:
        resp = self._command("XP CLEAR", "@XP,")
        if not resp.startswith("@XP,OK,CLEAR"):
            raise RuntimeError(describe_clear_error(resp))
        return resp

    def ping(self) -> str:
        resp = self._command("XP PING", "@XP,")
        if not resp.startswith("@XP,OK,PONG"):
            raise RuntimeError(f"XP PING failed: {resp}")
        return resp

    def set_watchdog(self, timeout_ms: int) -> str:
        resp = self._command(f"XP WDT {int(timeout_ms)}", "@XP,")
        if not resp.startswith("@XP,OK,WDT"):
            raise RuntimeError(f"XP WDT rejected: {resp}")
        return resp

    def set_legacy_telemetry(self, enabled: bool) -> str:
        resp = self._command(f"XP LEGACY {1 if enabled else 0}", "@XP,")
        if not resp.startswith("@XP,OK,LEGACY"):
            raise RuntimeError(f"XP LEGACY rejected: {resp}")
        return resp

    def get_fan_info(self) -> FanInfo:
        line = self._command("FAN INFO", "@FAN,INFO,")
        kv = _parse_kv(line[len("@FAN,INFO,") :])
        start_c = int(kv.get("start_c", "40"))
        stop_c = int(kv.get("stop_c", str(max(25, start_c - 5))))
        return FanInfo(
            mode=kv.get("mode", "AUTO"),
            duty_pct=int(kv.get("duty", "0")),
            start_c=start_c,
            stop_c=stop_c,
            otp_c=int(kv.get("otp_c", "75")),
            temp_decic=int(kv.get("temp_decic", "0")),
        )

    def set_fan_auto(self) -> str:
        resp = self._command("FAN AUTO", "@FAN,")
        if not resp.startswith("@FAN,OK,AUTO"):
            raise RuntimeError(f"FAN AUTO failed: {resp}")
        return resp

    def set_fan_manual(self, duty_pct: int) -> str:
        resp = self._command(f"FAN SET {int(duty_pct)}", "@FAN,")
        if not resp.startswith("@FAN,OK,SET"):
            raise RuntimeError(f"FAN SET failed: {resp}")
        return resp

    def set_fan_start_temp(self, start_c: int) -> str:
        resp = self._command(f"FAN START {int(start_c)}", "@FAN,")
        if not resp.startswith("@FAN,OK,START"):
            raise RuntimeError(f"FAN START failed: {resp}")
        return resp

    def set_fan_stop_temp(self, stop_c: int) -> str:
        resp = self._command(f"FAN STOP {int(stop_c)}", "@FAN,")
        if not resp.startswith("@FAN,OK,STOP"):
            raise RuntimeError(f"FAN STOP failed: {resp}")
        return resp

    def set_fan_thresholds(self, start_c: int, stop_c: int) -> str:
        resp = self._command(f"FAN RANGE {int(start_c)} {int(stop_c)}", "@FAN,")
        if not resp.startswith("@FAN,OK,RANGE"):
            raise RuntimeError(f"FAN RANGE failed: {resp}")
        return resp

    def set_otp_temp(self, otp_c: int) -> str:
        resp = self._command(f"XP OTP {int(otp_c)}", "@XP,")
        if not resp.startswith("@XP,OK,OTP"):
            raise RuntimeError(f"XP OTP failed: {resp}")
        return resp

    def get_vcal_info(self) -> VcalInfo:
        line = self._command("CAL INFO", "@CAL,INFO,")
        kv = _parse_kv(line[len("@CAL,INFO,") :])
        return VcalInfo(
            ref_source=int(kv.get("src", "0")),
            point_count=int(kv.get("pts", "0")),
            gain_ppm=int(kv.get("gain_ppm", "1000000")),
            offset_dmv=int(kv.get("offset_dmv", "0")),
            raw_mv=int(kv.get("raw_mv", "0")),
            cal_mv=int(kv.get("cal_mv", "0")),
            dac=int(kv.get("dac", "0")),
            hold=kv.get("hold", "0") == "1",
            output_on=kv.get("out", "0") == "1",
        )

    def get_vcal_dump(self) -> list[dict[str, int]]:
        line = self._command("CAL DUMP", "@CAL,DUMP,")
        kv = _parse_kv(line[len("@CAL,DUMP,") :])
        pairs_str = kv.get("pairs", "").strip()
        pts: list[dict[str, int]] = []
        if pairs_str:
            for item in pairs_str.split(";"):
                if ":" in item:
                    mv_s, dac_s = item.split(":", 1)
                    pts.append({"mv": int(mv_s), "dac": int(dac_s)})
        return pts

    def measure_vcal(self) -> VcalMeasure:
        line = self._command("CAL VMEAS", "@CAL,VMEAS,")
        kv = _parse_kv(line[len("@CAL,VMEAS,") :])
        return VcalMeasure(
            raw_mv=int(kv.get("raw_mv", "0")),
            cal_mv=int(kv.get("cal_mv", "0")),
            dac=int(kv.get("dac", "0")),
            target_mv=int(kv.get("target", "0")),
            demand_mv=int(kv.get("demand", "0")),
            iout_ma=int(kv.get("iout", "0")),
            output_on=kv.get("out", "0") == "1",
            mode=kv.get("mode", "OFF"),
            fault=kv.get("fault", "NONE"),
        )

    def set_vcal_hold(self, enabled: bool) -> str:
        resp = self._command(f"CAL HOLD {1 if enabled else 0}", "@CAL,")
        if not resp.startswith("@CAL,OK,HOLD"):
            raise RuntimeError(f"CAL HOLD rejected: {resp}")
        return resp

    def vcal_trim(self, delta: int) -> int:
        resp = self._command(f"CAL VTRIM {int(delta)}", "@CAL,")
        if not resp.startswith("@CAL,OK,VTRIM,"):
            raise RuntimeError(f"CAL VTRIM rejected: {resp}")
        return int(resp.rsplit(",", 1)[-1])

    def set_vcal_adc(self, gain_ppm: int, offset_dmv: int) -> str:
        resp = self._command(f"CAL VADC {int(gain_ppm)} {int(offset_dmv)}", "@CAL,")
        if not resp.startswith("@CAL,OK,VADC"):
            raise RuntimeError(f"CAL VADC rejected: {resp}")
        return resp

    def set_vcal_point(self, idx: int, mv: int, code: int) -> str:
        resp = self._command(f"CAL VPT {int(idx)} {int(mv)} {int(code)}", "@CAL,")
        if not resp.startswith("@CAL,OK,VPT"):
            raise RuntimeError(f"CAL VPT rejected: {resp}")
        return resp

    def commit_vcal(self, src: int, count: int) -> str:
        last = ""
        for _ in range(4):
            last = self._command(f"CAL VCOMMIT {int(src)} {int(count)}", "@CAL,", timeout_s=3.0)
            if last.startswith("@CAL,OK,VCOMMIT"):
                return last
            if "BUSY" in last:
                time.sleep(0.3)
                continue
            break
        raise RuntimeError(f"CAL VCOMMIT rejected: {last}")

    def reset_vcal(self) -> str:
        last = ""
        for _ in range(4):
            last = self._command("CAL RESET", "@CAL,", timeout_s=3.0)
            if last.startswith("@CAL,OK,RESET"):
                return last
            if "BUSY" in last:
                time.sleep(0.3)
                continue
            break
        raise RuntimeError(f"CAL RESET rejected: {last}")
