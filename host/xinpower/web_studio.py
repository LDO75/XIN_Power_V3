"""XIN Power V3 Studio — Modern Antigravity-grade Desktop UI Backend.

Serves a self-contained HiDPI HTML5/CSS/Canvas interface on localhost and opens
it as a clean native desktop app window via Microsoft Edge (--app mode).
Zero dependencies beyond Python stdlib + pyserial.
"""

from __future__ import annotations

import base64
import csv
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
import webbrowser
from collections import deque
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Optional

from .client import DeviceInfo, FanInfo, Telemetry, VcalInfo, XinPowerClient, list_serial_ports
from .cloud_ota import DEFAULT_COS_BASE_URL, check_cloud_update, download_and_verify_firmware, normalize_base_url, parse_semver
from .faults import describe_fault, get_fault_catalog
from .ota import OtaClient, parse_version_code

STUDIO_VERSION = "2.0.0"


def fit_dmm_linear(raw_mvs: list[int], dmm_mvs: list[int]) -> tuple[int, int]:
    """Least-squares fit: dmm_mv ≈ raw_mv * (gain_ppm / 1e6) + offset_dmv / 10."""
    n = len(raw_mvs)
    if n < 2 or n != len(dmm_mvs):
        return (1000000, 0)
    mx = sum(raw_mvs) / n
    my = sum(dmm_mvs) / n
    sxx = sum((x - mx) ** 2 for x in raw_mvs)
    if sxx <= 1e-6:
        return (1000000, 0)
    sxy = sum((x - mx) * (y - my) for x, y in zip(raw_mvs, dmm_mvs))
    gain = sxy / sxx
    offset_mv = my - gain * mx
    gain_ppm = int(round(gain * 1_000_000))
    offset_dmv = int(round(offset_mv * 10))
    gain_ppm = max(900000, min(1100000, gain_ppm))
    offset_dmv = max(-2000, min(2000, offset_dmv))
    return (gain_ppm, offset_dmv)

def _resolve_resource(*candidates: Optional[str]) -> str:
    first = ""
    for p in candidates:
        if not p:
            continue
        if not first:
            first = p
        if os.path.isfile(p):
            return p
    return first


HERE = os.path.dirname(os.path.abspath(__file__))
HOST_DIR = os.path.dirname(HERE)
BUNDLE_DIR = getattr(sys, "_MEIPASS", None)
LOG_BASE_DIR = os.path.dirname(sys.executable) if BUNDLE_DIR else HOST_DIR
UI_HTML_PATH = _resolve_resource(
    os.path.join(BUNDLE_DIR, "studio_ui.html") if BUNDLE_DIR else None,
    os.path.join(BUNDLE_DIR, "xinpower", "studio_ui.html") if BUNDLE_DIR else None,
    os.path.join(HERE, "studio_ui.html"),
)
DEFAULT_BIN_PATH = os.path.join(
    os.path.dirname(HOST_DIR),
    "XIN_Power_V3",
    "MDK-ARM",
    "Objects",
    "XIN_Power.bin",
)
ICON_PATH = _resolve_resource(
    os.path.join(BUNDLE_DIR, "xp_icon.ico") if BUNDLE_DIR else None,
    os.path.join(HOST_DIR, "xp_icon.ico"),
    os.path.join(LOG_BASE_DIR, "host", "xp_icon.ico"),
)
MCP_CONFIG_PATH = _resolve_resource(
    os.path.join(BUNDLE_DIR, "mcp_config_example.json") if BUNDLE_DIR else None,
    os.path.join(HOST_DIR, "mcp_config_example.json"),
    os.path.join(LOG_BASE_DIR, "host", "mcp_config_example.json"),
)
SETTINGS_PATH = os.path.join(
    os.environ.get("LOCALAPPDATA") or os.path.expanduser("~"),
    "XIN_Power_V3_Studio",
    "settings.json",
)
DEFAULT_SETTINGS: dict[str, Any] = {
    "auto_connect": True,
    "last_port": "",
    "auto_check_ota": True,
}


def load_settings() -> dict[str, Any]:
    out = dict(DEFAULT_SETTINGS)
    try:
        if os.path.isfile(SETTINGS_PATH):
            with open(SETTINGS_PATH, "r", encoding="utf-8") as f:
                data = json.load(f)
            if isinstance(data, dict):
                out.update({k: v for k, v in data.items() if k in DEFAULT_SETTINGS})
    except Exception:
        pass
    out["auto_connect"] = bool(out.get("auto_connect", True))
    out["auto_check_ota"] = bool(out.get("auto_check_ota", True))
    out["last_port"] = str(out.get("last_port") or "")
    return out


def save_settings(patch: dict[str, Any]) -> dict[str, Any]:
    cur = load_settings()
    if "auto_connect" in patch:
        cur["auto_connect"] = bool(patch["auto_connect"])
    if "auto_check_ota" in patch:
        cur["auto_check_ota"] = bool(patch["auto_check_ota"])
    if "last_port" in patch:
        cur["last_port"] = str(patch["last_port"] or "")
    try:
        os.makedirs(os.path.dirname(SETTINGS_PATH), exist_ok=True)
        with open(SETTINGS_PATH, "w", encoding="utf-8") as f:
            json.dump(cur, f, ensure_ascii=False, indent=2)
    except Exception:
        pass
    return cur


def build_portable_mcp_config() -> str:
    if BUNDLE_DIR:
        cfg = {
            "mcpServers": {
                "xinpower-v3": {
                    "command": sys.executable,
                    "args": ["--mcp"],
                    "env": {
                        "XINPOWER_PORT": "AUTO",
                        "XINPOWER_BAUD": "115200",
                        "XINPOWER_AI_MAX_V": "24.0",
                        "XINPOWER_AI_MAX_I": "5.0",
                    },
                }
            }
        }
    else:
        cfg = {
            "mcpServers": {
                "xinpower-v3": {
                    "command": sys.executable,
                    "args": ["-m", "xinpower.mcp_server"],
                    "env": {
                        "PYTHONPATH": HOST_DIR,
                        "XINPOWER_PORT": "AUTO",
                        "XINPOWER_BAUD": "115200",
                        "XINPOWER_AI_MAX_V": "24.0",
                        "XINPOWER_AI_MAX_I": "5.0",
                    },
                }
            }
        }
    return json.dumps(cfg, ensure_ascii=False, indent=2)


class StudioState:
    def __init__(self) -> None:
        self.lock = threading.RLock()
        self.client: Optional[XinPowerClient] = None
        self.port: str = ""
        self.info: Optional[DeviceInfo] = None
        self.telemetry: Optional[Telemetry] = None
        self.fan: Optional[FanInfo] = None
        self.history: deque[dict[str, float]] = deque(maxlen=240)
        self.polling = False
        self.poll_error: str = ""
        self.watchdog_ms: int = 0
        self.last_fault: Optional[dict[str, Any]] = None
        self._prev_fault_code: str = "NONE"
        self.last_ui_ping: float = 0.0
        self.ui_ever_seen: bool = False
        self.ui_closed_at: float = 0.0
        self._last_disconnect_at: float = 0.0
        self._last_disconnect_port: str = ""
        self._connecting: bool = False
        self._vcal_loaded: bool = False

        # CSV recording
        self.csv_file = None
        self.csv_writer = None
        self.csv_path: str = ""

        # OTA status
        self.ota_running = False
        self.ota_pct = 0
        self.ota_stage = "IDLE"   # IDLE | DOWNLOAD | UPLOAD | VERIFY | APPLY | DONE | ERROR
        self.ota_msg = "就绪：可一键检查在线固件更新，或手动选择本地固件。"
        self.ota_logs: deque[str] = deque(maxlen=60)
        self.settings: dict[str, Any] = load_settings()
        self.cloud_update: Optional[dict[str, Any]] = None
        self.cloud_checking = False
        self.cloud_error = ""

        # Voltage calibration status
        self.vcal_info: Optional[VcalInfo] = None
        self.vcal_table: list[dict[str, int]] = []
        self.vcal_active = False
        self.vcal_cancel = False
        self.vcal_source = "ina226"   # ina226 | dmm
        self.vcal_stage = "IDLE"      # IDLE | RUNNING | WAIT_DMM | COMMIT | DONE | ERROR | ABORTED
        self.vcal_pct = 0
        self.vcal_msg = "就绪：请先断开负载（空载），选择参考源后开始标定。"
        self.vcal_points: list[int] = []
        self.vcal_idx = 0
        self.vcal_results: list[dict[str, Any]] = []
        self.vcal_current: Optional[dict[str, Any]] = None
        self.vcal_logs: deque[str] = deque(maxlen=80)

    def _vcal_log(self, msg: str) -> None:
        with self.lock:
            self.vcal_msg = msg
            self.vcal_logs.append(f"[{time.strftime('%H:%M:%S')}] {msg}")

    def _refresh_vcal_locked(self) -> None:
        cli = self.client
        if not cli:
            return
        try:
            self.vcal_info = cli.get_vcal_info()
            self.vcal_table = cli.get_vcal_dump()
        except Exception:
            self.vcal_info = None
            self.vcal_table = []

    def _sync_cloud_update_locked(self) -> None:
        if not self.cloud_update or not self.cloud_update.get("manifest"):
            return
        cur = self.info.version if self.info else ""
        latest = str(self.cloud_update["manifest"].get("version") or "")
        self.cloud_update["current_version"] = cur
        self.cloud_update["has_update"] = bool(cur and latest and parse_semver(latest) > parse_semver(cur))

    def connect(self, port: str) -> dict[str, Any]:
        with self.lock:
            if self._connecting:
                raise RuntimeError("正在连接中，请稍候")
            self._connecting = True
        try:
            self.disconnect()
            with self.lock:
                same_port = bool(self._last_disconnect_port and self._last_disconnect_port.upper() == port.upper())
                elapsed = time.monotonic() - self._last_disconnect_at if self._last_disconnect_at > 0 else 999.0
            if same_port and elapsed < 0.9:
                # Give Windows Bluetooth SPP RFCOMM driver a moment to fully release the handle.
                time.sleep(0.9 - elapsed)

            cli: Optional[XinPowerClient] = None
            last_err: Optional[Exception] = None
            for attempt in range(3):
                cand = XinPowerClient(port)
                try:
                    cand.open()
                    info = cand.get_info()
                    st = cand.get_status()
                    cli = cand
                    break
                except Exception as exc:
                    last_err = exc
                    try:
                        cand.close()
                    except Exception:
                        pass
                    if attempt < 2:
                        time.sleep(0.6)
            if cli is None:
                raise last_err or RuntimeError(f"无法打开串口 {port}")

            with self.lock:
                self.client = cli
                self.port = port
                self.info = info
                self.telemetry = st
                self.fan = None
                self.poll_error = ""
                self._vcal_loaded = False
                self._sync_cloud_update_locked()
                self.settings = save_settings({"last_port": port})
                self.polling = True
                threading.Thread(target=self._poll_loop, daemon=True).start()
                return self.snapshot()
        finally:
            with self.lock:
                self._connecting = False

    def disconnect(self) -> None:
        cli: Optional[XinPowerClient] = None
        old_port = ""
        with self.lock:
            self.polling = False
            self.vcal_cancel = True
            self.vcal_active = False
            self._vcal_loaded = False
            if self.client is not None:
                cli = self.client
                old_port = self.port
                self.client = None
            self.info = None
            self.telemetry = None
            self.fan = None
            self.vcal_info = None
            self.vcal_table = []
            self.poll_error = ""
            self.watchdog_ms = 0
            self._prev_fault_code = "NONE"
            self.last_fault = None
            self.history.clear()
            self._stop_csv_locked()
        if cli is not None:
            try:
                cli.close()
            except Exception:
                pass
            with self.lock:
                self._last_disconnect_port = old_port
                self._last_disconnect_at = time.monotonic()

    def _poll_loop(self) -> None:
        tick = 0
        consec_err = 0
        while self.polling:
            if not self.ota_running and not self.vcal_active:
                cli = self.client
                if cli is None:
                    break
                try:
                    if not self._vcal_loaded:
                        try:
                            vc_info = cli.get_vcal_info()
                            vc_tbl = cli.get_vcal_dump()
                            with self.lock:
                                self.vcal_info = vc_info
                                self.vcal_table = vc_tbl
                        except Exception:
                            pass
                        self._vcal_loaded = True
                    st = cli.get_status()
                    fan = cli.get_fan_info() if (tick % 4 == 0) else None
                    tick += 1
                    consec_err = 0
                    with self.lock:
                        self.telemetry = st
                        if fan is not None:
                            self.fan = fan
                        self.poll_error = ""
                        if st.fault and st.fault != "NONE":
                            detail = describe_fault(st.fault, telemetry=st, info=self.info)
                            prev_time = self.last_fault.get("time") if (self.last_fault and self._prev_fault_code == st.fault) else None
                            self.last_fault = {
                                **detail,
                                "time": prev_time or time.strftime("%H:%M:%S"),
                                "recovered": False,
                            }
                            self._prev_fault_code = st.fault
                        elif self._prev_fault_code != "NONE":
                            if self.last_fault is not None:
                                self.last_fault["recovered"] = True
                                self.last_fault["recovered_at"] = time.strftime("%H:%M:%S")
                            self._prev_fault_code = "NONE"
                        self.history.append(
                            {
                                "t": round(st.timestamp, 3),
                                "v": round(st.vout_mv / 1000.0, 3),
                                "i": round(st.iout_ma / 1000.0, 3),
                                "p": round(st.pout_mw / 1000.0, 3),
                                "temp": round(st.temp_decic / 10.0, 1),
                            }
                        )
                        if self.csv_writer is not None:
                            self.csv_writer.writerow(
                                [
                                    f"{st.timestamp:.3f}",
                                    st.mode,
                                    st.vout_mv,
                                    st.iout_ma,
                                    st.pout_mw,
                                    st.vin_mv,
                                    st.iin_ma,
                                    st.temp_decic,
                                    st.fan_pct,
                                    st.fault,
                                ]
                            )
                            if tick % 10 == 0 and self.csv_file:
                                self.csv_file.flush()
                except Exception as exc:
                    consec_err += 1
                    with self.lock:
                        self.poll_error = str(exc)
                    if consec_err >= 8:
                        self.disconnect()
                        break
            time.sleep(0.12)

    def _stop_csv_locked(self) -> None:
        if self.csv_file is not None:
            try:
                self.csv_file.close()
            except Exception:
                pass
            self.csv_file = None
            self.csv_writer = None

    def toggle_csv(self) -> dict[str, Any]:
        with self.lock:
            if self.csv_file is not None:
                path = self.csv_path
                self._stop_csv_locked()
                return {"recording": False, "path": path}
            log_dir = os.path.join(LOG_BASE_DIR, "logs")
            os.makedirs(log_dir, exist_ok=True)
            name = time.strftime("xinpower_%Y%m%d_%H%M%S.csv")
            path = os.path.join(log_dir, name)
            self.csv_file = open(path, "w", newline="", encoding="utf-8")
            self.csv_writer = csv.writer(self.csv_file)
            self.csv_writer.writerow(
                ["timestamp", "mode", "vout_mv", "iout_ma", "pout_mw", "vin_mv", "iin_ma", "temp_decic", "fan_pct", "fault"]
            )
            self.csv_path = path
            return {"recording": True, "path": path}

    def start_ota(
        self,
        port: str,
        firmware_path: Optional[str],
        file_b64: Optional[str],
        filename: Optional[str],
        version: str,
        cleanup_path: bool = False,
        keep_logs: bool = False,
    ) -> None:
        with self.lock:
            if self.ota_running:
                raise RuntimeError("OTA 升级正在进行中")
            if not port:
                port = self.port
            if not port:
                raise ValueError("请先选择串口")

            tmp_path: Optional[str] = None
            if file_b64:
                ext = os.path.splitext(filename or "fw.bin")[1].lower() or ".bin"
                fd, tmp_path = tempfile.mkstemp(prefix="xinpower_ota_", suffix=ext)
                with os.fdopen(fd, "wb") as f:
                    f.write(base64.b64decode(file_b64))
                target_path = tmp_path
            else:
                target_path = firmware_path or DEFAULT_BIN_PATH
                if not os.path.isfile(target_path):
                    raise FileNotFoundError(f"固件文件不存在: {target_path}")
                if cleanup_path:
                    tmp_path = target_path

            active_cli = self.client
            reuse_client = (
                active_cli is not None
                and active_cli.is_open
                and self.port.upper() == port.upper()
            )
            was_connected = active_cli is not None
            if not reuse_client and active_cli is not None:
                self.disconnect()

            self.ota_running = True
            self.ota_pct = 0
            self.ota_stage = "UPLOAD"
            self.ota_msg = "正在连接设备并准备写入 W25Q256..."
            if not keep_logs:
                self.ota_logs.clear()
            mode_tag = "复用当前连接" if reuse_client else "新建连接"
            self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] 开始 OTA ({mode_tag}): {os.path.basename(target_path)} -> {port}")

        def worker() -> None:
            try:
                def on_prog(sent: int, total: int, msg: str) -> None:
                    pct = (sent * 100 // total) if total else 0
                    stage = "UPLOAD"
                    if "Verifying" in msg:
                        stage = "VERIFY"
                    elif "Staging" in msg or "Waiting" in msg or "TRIAL" in msg:
                        stage = "APPLY"
                    elif "confirmed" in msg:
                        stage = "DONE"
                    with self.lock:
                        self.ota_pct = pct
                        self.ota_stage = stage
                        self.ota_msg = msg
                        if not self.ota_logs or not self.ota_logs[-1].endswith(msg):
                            self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] {msg}")

                if reuse_client and active_cli is not None:
                    with active_cli._lock:
                        if active_cli._ser is not None and active_cli._ser.is_open:
                            active_cli._ser.reset_input_buffer()
                        with OtaClient(port, ser=active_cli._ser) as oc:
                            post = oc.flash_firmware(
                                target_path,
                                version_code=parse_version_code(version or "3.4.0"),
                                on_progress=on_prog,
                            )
                    try:
                        new_info = active_cli.get_info()
                        new_st = active_cli.get_status()
                        with self.lock:
                            self.info = new_info
                            self.telemetry = new_st
                            self._sync_cloud_update_locked()
                    except Exception:
                        pass
                else:
                    with OtaClient(port) as oc:
                        post = oc.flash_firmware(
                            target_path,
                            version_code=parse_version_code(version or "3.4.0"),
                            on_progress=on_prog,
                        )
                with self.lock:
                    if self.info is not None and getattr(post, "version", None):
                        self.info.version = post.version
                    self._sync_cloud_update_locked()
                    self.ota_pct = 100
                    self.ota_stage = "DONE"
                    self.ota_msg = f"升级并确认成功！当前固件 v{post.version}"
                    self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] 完成: v{post.version} (BL=OK)")
            except Exception as exc:
                with self.lock:
                    self.ota_stage = "ERROR"
                    self.ota_msg = f"OTA 失败: {exc}"
                    self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] 错误: {exc}")
            finally:
                if tmp_path and os.path.exists(tmp_path):
                    try:
                        os.remove(tmp_path)
                    except Exception:
                        pass
                with self.lock:
                    self.ota_running = False
                if not reuse_client and was_connected:
                    time.sleep(0.4)
                    try:
                        self.connect(port)
                    except Exception:
                        pass

        threading.Thread(target=worker, daemon=True).start()

    def check_cloud_ota(self) -> dict[str, Any]:
        with self.lock:
            self.cloud_checking = True
            self.cloud_error = ""
            cur_ver = self.info.version if self.info else ""
        try:
            res = check_cloud_update(base_url=None, current_version=cur_ver)
            with self.lock:
                self.cloud_update = res
                self.cloud_error = ""
            return res
        except Exception as exc:
            with self.lock:
                self.cloud_error = str(exc)
            raise
        finally:
            with self.lock:
                self.cloud_checking = False

    def start_cloud_ota(self, port: str = "") -> None:
        with self.lock:
            if self.ota_running:
                raise RuntimeError("OTA 升级正在进行中")
            target_port = port or self.port
            if not target_port:
                raise ValueError("请先连接设备或选择串口")
            cached = self.cloud_update
            self.ota_running = True
            self.ota_pct = 0
            self.ota_stage = "DOWNLOAD"
            self.ota_msg = "正在连接云端更新服务器获取最新版本信息..."
            self.ota_logs.clear()
            self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] 连接云端更新服务器检查固件...")

        def dl_worker() -> None:
            tmp_path: Optional[str] = None
            try:
                manifest = cached.get("manifest") if (cached and cached.get("manifest")) else None
                if not manifest:
                    cur_ver = self.info.version if self.info else ""
                    res = check_cloud_update(base_url=None, current_version=cur_ver)
                    with self.lock:
                        self.cloud_update = res
                    manifest = res["manifest"]

                ver = str(manifest["version"])
                with self.lock:
                    self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] 下载固件 v{ver} ({manifest['file']})...")

                def on_dl(done: int, total: int) -> None:
                    pct = (done * 100 // total) if total else 0
                    with self.lock:
                        self.ota_pct = pct
                        self.ota_stage = "DOWNLOAD"
                        self.ota_msg = f"正在下载固件 v{ver}... {done}/{total} B ({pct}%)"

                tmp_path = download_and_verify_firmware(manifest, base_url=None, on_progress=on_dl)
                with self.lock:
                    self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] SHA-256 / CRC32 校验通过，准备刷入设备...")
                    self.ota_running = False
                self.start_ota(
                    port=target_port,
                    firmware_path=tmp_path,
                    file_b64=None,
                    filename=str(manifest["file"]),
                    version=ver,
                    cleanup_path=True,
                    keep_logs=True,
                )
            except Exception as exc:
                if tmp_path and os.path.exists(tmp_path):
                    try:
                        os.remove(tmp_path)
                    except Exception:
                        pass
                with self.lock:
                    self.ota_running = False
                    self.ota_stage = "ERROR"
                    self.ota_msg = f"云端 OTA 失败: {exc}"
                    self.ota_logs.append(f"[{time.strftime('%H:%M:%S')}] 错误: {exc}")

        threading.Thread(target=dl_worker, daemon=True).start()

    def _vcal_wait_settled(self, cli: XinPowerClient, target_mv: int, settle_s: float = 0.35) -> tuple[int, int, int]:
        deadline = time.monotonic() + 4.5
        while time.monotonic() < deadline:
            if self.vcal_cancel:
                raise RuntimeError("用户中止标定")
            m = cli.measure_vcal()
            if not m.output_on:
                raise RuntimeError(f"输出已关闭（mode={m.mode}, fault={m.fault}），标定中止")
            if m.iout_ma > 150:
                raise RuntimeError(f"检测到负载电流 {m.iout_ma} mA > 150 mA，请断开负载后空载标定")
            if m.demand_mv == target_mv:
                break
            time.sleep(0.08)
        time.sleep(settle_s)
        raw_sum = 0
        dac = 0
        iout_sum = 0
        n = 4
        for _ in range(n):
            if self.vcal_cancel:
                raise RuntimeError("用户中止标定")
            m = cli.measure_vcal()
            if not m.output_on:
                raise RuntimeError(f"输出已关闭（mode={m.mode}, fault={m.fault}），标定中止")
            if m.iout_ma > 150:
                raise RuntimeError(f"检测到负载电流 {m.iout_ma} mA > 150 mA，请断开负载后空载标定")
            raw_sum += m.raw_mv
            dac = m.dac
            iout_sum += m.iout_ma
            time.sleep(0.06)
        return (int(round(raw_sum / n)), dac, int(round(iout_sum / n)))

    def _vcal_safe_off(self, cli: XinPowerClient) -> None:
        try:
            cli.set_vcal_hold(False)
        except Exception:
            pass
        try:
            cli.set_output(False)
        except Exception:
            pass

    def _vcal_commit_results(self, cli: XinPowerClient, src_code: int, gain_ppm: int, offset_dmv: int) -> None:
        with self.lock:
            results = list(self.vcal_results)
        if len(results) < 2:
            raise RuntimeError("有效标定点不足 2 个")
        # Ensure strictly ascending ref_mv and strictly descending dac
        ref_mvs = [int(round(r["ref_v"] * 1000)) for r in results]
        dacs = [int(r["dac"]) for r in results]
        for i in range(1, len(results)):
            if ref_mvs[i] <= ref_mvs[i - 1]:
                raise RuntimeError(f"参考电压未单调递增: {ref_mvs[i - 1]} -> {ref_mvs[i]} mV")
            if dacs[i] >= dacs[i - 1]:
                raise RuntimeError(f"DAC 码值未单调递减: {dacs[i - 1]} -> {dacs[i]}（请检查是否空载或硬件偏置）")
        with self.lock:
            self.vcal_stage = "COMMIT"
        self._vcal_log("正在写入 W25Q256 标定表...")
        cli.set_vcal_adc(gain_ppm, offset_dmv)
        for idx, (mv, dac) in enumerate(zip(ref_mvs, dacs)):
            cli.set_vcal_point(idx, mv, dac)
        cli.commit_vcal(src_code, len(results))
        with self.lock:
            self._refresh_vcal_locked()
            self.vcal_stage = "DONE"
            self.vcal_pct = 100
            self.vcal_current = None
        self._vcal_log(
            f"标定完成并已掉电保存！({len(results)} 点, gain={gain_ppm} ppm, off={offset_dmv/10.0:+.1f} mV)"
        )

    def start_vcal(self, source: str, points_v: list[float]) -> None:
        with self.lock:
            if not self.client:
                raise RuntimeError("设备未连接")
            if self.ota_running:
                raise RuntimeError("OTA 升级正在进行中")
            if self.vcal_active:
                raise RuntimeError("电压标定正在进行中")
            src = source.strip().lower()
            if src not in ("ina226", "dmm"):
                raise ValueError("参考源必须是 ina226 或 dmm")
            pts = sorted({int(round(float(v) * 1000)) for v in points_v})
            if len(pts) < 2 or len(pts) > 12:
                raise ValueError("标定点数需在 2 到 12 个之间")
            if pts[0] < 2400 or pts[-1] > 31000:
                raise ValueError("标定电压范围需在 2.40 – 31.00 V 之间")

            self.vcal_source = src
            self.vcal_points = pts
            self.vcal_idx = 0
            self.vcal_results = []
            self.vcal_current = None
            self.vcal_cancel = False
            self.vcal_active = True
            self.vcal_pct = 0
            self.vcal_stage = "RUNNING"
            self.vcal_logs.clear()
            cli = self.client

        self._vcal_log(
            f"开始电压标定：参考源={'内部 INA226' if src == 'ina226' else '外部万用表'}，共 {len(pts)} 点"
        )

        if src == "ina226":
            def worker() -> None:
                try:
                    self._vcal_safe_off(cli)
                    time.sleep(0.15)
                    cli.set_target(pts[0] / 1000.0, 0.5)
                    cli.set_output(True)
                    cli.set_vcal_hold(True)
                    for idx, target_mv in enumerate(pts):
                        if self.vcal_cancel:
                            raise RuntimeError("用户中止标定")
                        with self.lock:
                            self.vcal_idx = idx
                            self.vcal_pct = int(idx * 100 / len(pts))
                        self._vcal_log(f"[{idx + 1}/{len(pts)}] 调节至 {target_mv / 1000.0:.2f} V ...")
                        cli.set_target(target_mv / 1000.0, 0.5)
                        raw_mv, dac, _ = self._vcal_wait_settled(cli, target_mv, settle_s=0.35)
                        cur_dac = dac
                        prev_raw = raw_mv
                        for _it in range(12):
                            if self.vcal_cancel:
                                raise RuntimeError("用户中止标定")
                            err = raw_mv - target_mv
                            if abs(err) <= 6:
                                break
                            step = int(round(err * 0.124))
                            if step == 0:
                                step = 1 if err > 0 else -1
                            step = max(-12, min(12, step))
                            step = max(-cur_dac, min(4095 - cur_dac, step))
                            if step == 0:
                                self._vcal_log(f"  {target_mv / 1000.0:.2f} V 已达 DAC 边界 ({cur_dac})")
                                break
                            try:
                                cli.vcal_trim(step)
                            except RuntimeError as trim_err:
                                if "LIMIT" in str(trim_err):
                                    self._vcal_log(f"  {target_mv / 1000.0:.2f} V 已达硬件边界，使用当前收敛点")
                                    break
                                raise
                            time.sleep(0.18)
                            m1 = cli.measure_vcal()
                            if not m1.output_on:
                                raise RuntimeError(f"输出已关闭（mode={m1.mode}, fault={m1.fault}），标定中止")
                            time.sleep(0.04)
                            m2 = cli.measure_vcal()
                            if not m2.output_on:
                                raise RuntimeError(f"输出已关闭（mode={m2.mode}, fault={m2.fault}），标定中止")
                            avg_step_raw = int(round((m1.raw_mv + m2.raw_mv) / 2))
                            if abs(step) >= 6 and abs(avg_step_raw - prev_raw) <= 2:
                                self._vcal_log(f"  {target_mv / 1000.0:.2f} V 检测到硬件最小占空比平台，停止继续步进")
                                raw_mv = avg_step_raw
                                break
                            cur_dac = m2.dac
                            prev_raw = avg_step_raw
                            raw_mv = avg_step_raw
                        # Average 4 final samples
                        raw_sum = 0
                        dac_final = 0
                        for _ in range(4):
                            m = cli.measure_vcal()
                            raw_sum += m.raw_mv
                            dac_final = m.dac
                            time.sleep(0.05)
                        avg_raw = int(round(raw_sum / 4))
                        err_mv = avg_raw - target_mv
                        rec = {
                            "target_v": round(target_mv / 1000.0, 3),
                            "raw_v": round(avg_raw / 1000.0, 3),
                            "ref_v": round(avg_raw / 1000.0, 3),
                            "dac": dac_final,
                            "err_mv": err_mv,
                        }
                        with self.lock:
                            self.vcal_results.append(rec)
                        self._vcal_log(
                            f"  完成 {target_mv / 1000.0:.2f} V → INA={avg_raw / 1000.0:.3f} V, DAC={dac_final}, 偏差={err_mv:+d} mV"
                        )
                    self._vcal_safe_off(cli)
                    time.sleep(0.25)
                    self._vcal_commit_results(cli, 1, 1000000, 0)
                except Exception as exc:
                    self._vcal_safe_off(cli)
                    with self.lock:
                        self.vcal_stage = "ABORTED" if self.vcal_cancel else "ERROR"
                    self._vcal_log(f"标定终止：{exc}")
                finally:
                    with self.lock:
                        self.vcal_active = False

            threading.Thread(target=worker, daemon=True).start()
        else:
            def dmm_first() -> None:
                try:
                    self._vcal_safe_off(cli)
                    time.sleep(0.15)
                    cli.set_target(pts[0] / 1000.0, 0.5)
                    cli.set_output(True)
                    cli.set_vcal_hold(True)
                    self._vcal_log(f"[1/{len(pts)}] 输出 {pts[0] / 1000.0:.2f} V，等待万用表读数...")
                    raw_mv, dac, iout = self._vcal_wait_settled(cli, pts[0], settle_s=0.6)
                    with self.lock:
                        self.vcal_current = {
                            "idx": 0,
                            "total": len(pts),
                            "target_v": round(pts[0] / 1000.0, 3),
                            "raw_v": round(raw_mv / 1000.0, 3),
                            "dac": dac,
                            "iout_ma": iout,
                        }
                        self.vcal_stage = "WAIT_DMM"
                except Exception as exc:
                    self._vcal_safe_off(cli)
                    with self.lock:
                        self.vcal_stage = "ABORTED" if self.vcal_cancel else "ERROR"
                        self.vcal_active = False
                    self._vcal_log(f"标定终止：{exc}")

            threading.Thread(target=dmm_first, daemon=True).start()

    def submit_vcal_dmm(self, dmm_v: float) -> None:
        with self.lock:
            if not self.vcal_active or self.vcal_stage != "WAIT_DMM" or not self.vcal_current or not self.client:
                raise RuntimeError("当前不在等待万用表读数阶段")
            cur = dict(self.vcal_current)
            target_v = cur["target_v"]
            tol = max(1.5, target_v * 0.15)
            if abs(dmm_v - target_v) > tol:
                raise ValueError(f"输入读数 {dmm_v:.4f} V 与目标 {target_v:.2f} V 偏差过大（允许 ±{tol:.2f} V）")
            raw_mv = int(round(cur["raw_v"] * 1000))
            dmm_mv = int(round(dmm_v * 1000))
            rec = {
                "target_v": target_v,
                "raw_v": cur["raw_v"],
                "ref_v": round(dmm_v, 4),
                "dac": cur["dac"],
                "err_mv": round((raw_mv - dmm_mv), 1),
            }
            self.vcal_results.append(rec)
            next_idx = cur["idx"] + 1
            pts = list(self.vcal_points)
            self.vcal_idx = next_idx
            self.vcal_pct = int(next_idx * 100 / len(pts))
            self.vcal_stage = "RUNNING"
            self.vcal_current = None
            cli = self.client

        self._vcal_log(
            f"  录入 {target_v:.2f} V → DMM={dmm_v:.4f} V, INA={cur['raw_v']:.3f} V, DAC={cur['dac']}"
        )

        def worker() -> None:
            try:
                if next_idx < len(pts):
                    target_mv = pts[next_idx]
                    self._vcal_log(f"[{next_idx + 1}/{len(pts)}] 输出 {target_mv / 1000.0:.2f} V，等待万用表读数...")
                    cli.set_target(target_mv / 1000.0, 0.5)
                    raw_mv2, dac2, iout2 = self._vcal_wait_settled(cli, target_mv, settle_s=0.6)
                    with self.lock:
                        self.vcal_current = {
                            "idx": next_idx,
                            "total": len(pts),
                            "target_v": round(target_mv / 1000.0, 3),
                            "raw_v": round(raw_mv2 / 1000.0, 3),
                            "dac": dac2,
                            "iout_ma": iout2,
                        }
                        self.vcal_stage = "WAIT_DMM"
                else:
                    self._vcal_safe_off(cli)
                    time.sleep(0.25)
                    with self.lock:
                        raws = [int(round(r["raw_v"] * 1000)) for r in self.vcal_results]
                        dmms = [int(round(r["ref_v"] * 1000)) for r in self.vcal_results]
                    gain_ppm, offset_dmv = fit_dmm_linear(raws, dmms)
                    self._vcal_commit_results(cli, 2, gain_ppm, offset_dmv)
                    with self.lock:
                        self.vcal_active = False
            except Exception as exc:
                self._vcal_safe_off(cli)
                with self.lock:
                    self.vcal_stage = "ABORTED" if self.vcal_cancel else "ERROR"
                    self.vcal_active = False
                self._vcal_log(f"标定终止：{exc}")

        threading.Thread(target=worker, daemon=True).start()

    def abort_vcal(self) -> None:
        with self.lock:
            self.vcal_cancel = True
            cli = self.client
            was_wait = (self.vcal_stage == "WAIT_DMM")
            if was_wait:
                self.vcal_active = False
                self.vcal_stage = "ABORTED"
                self.vcal_current = None
        if cli:
            self._vcal_safe_off(cli)
        self._vcal_log("已发送中止标定并关闭输出。")

    def reset_vcal(self) -> None:
        with self.lock:
            if not self.client:
                raise RuntimeError("设备未连接")
            if self.vcal_active:
                raise RuntimeError("请先中止当前标定")
            cli = self.client
        cli.reset_vcal()
        with self.lock:
            self._refresh_vcal_locked()
            self.vcal_stage = "IDLE"
            self.vcal_pct = 0
            self.vcal_results = []
            self.vcal_current = None
        self._vcal_log("已恢复出厂默认电压标定。")

    def snapshot(self) -> dict[str, Any]:
        with self.lock:
            return {
                "connected": self.client is not None,
                "connecting": self._connecting,
                "port": self.port,
                "poll_error": self.poll_error,
                "info": None if not self.info else {
                    "version": self.info.version,
                    "hardware": self.info.hardware,
                    "proto": self.info.proto,
                    "bl_present": self.info.bl_present,
                    "reset_cause": self.info.reset_cause,
                    "vmin_v": self.info.vmin_mv / 1000.0,
                    "vmax_v": self.info.vmax_mv / 1000.0,
                    "imin_a": self.info.imin_ma / 1000.0,
                    "imax_a": self.info.imax_ma / 1000.0,
                    "fan_start_c": self.info.fan_start_c,
                    "fan_stop_c": self.info.fan_stop_c,
                    "otp_c": self.info.otp_c,
                },
                "telemetry": None if not self.telemetry else self.telemetry.to_dict(),
                "fault_detail": (
                    describe_fault(self.telemetry.fault, telemetry=self.telemetry, info=self.info)
                    if self.telemetry and self.telemetry.fault and self.telemetry.fault != "NONE"
                    else None
                ),
                "last_fault": dict(self.last_fault) if self.last_fault else None,
                "fan": None if not self.fan else {
                    "mode": self.fan.mode,
                    "duty_pct": self.fan.duty_pct,
                    "start_c": self.fan.start_c,
                    "stop_c": self.fan.stop_c,
                    "otp_c": self.fan.otp_c,
                    "temp_c": round(self.fan.temp_decic / 10.0, 1),
                },
                "history": list(self.history),
                "csv_recording": self.csv_file is not None,
                "csv_path": self.csv_path,
                "watchdog_ms": self.watchdog_ms,
                "default_bin": DEFAULT_BIN_PATH if os.path.isfile(DEFAULT_BIN_PATH) else "",
                "default_bin_exists": os.path.isfile(DEFAULT_BIN_PATH),
                "studio_version": STUDIO_VERSION,
                "settings": dict(self.settings),
                "ota": {
                    "running": self.ota_running,
                    "pct": self.ota_pct,
                    "stage": self.ota_stage,
                    "msg": self.ota_msg,
                    "logs": list(self.ota_logs),
                    "cloud": self.cloud_update,
                    "cloud_checking": self.cloud_checking,
                    "cloud_error": self.cloud_error,
                },
                "vcal": {
                    "active": self.vcal_active,
                    "source": self.vcal_source,
                    "stage": self.vcal_stage,
                    "pct": self.vcal_pct,
                    "msg": self.vcal_msg,
                    "current": self.vcal_current,
                    "results": list(self.vcal_results),
                    "logs": list(self.vcal_logs),
                    "info": None if not self.vcal_info else {
                        "source": self.vcal_info.source_name,
                        "ref_source": self.vcal_info.ref_source,
                        "point_count": self.vcal_info.point_count,
                        "gain_ppm": self.vcal_info.gain_ppm,
                        "offset_mv": round(self.vcal_info.offset_dmv / 10.0, 1),
                    },
                    "table": list(self.vcal_table),
                },
            }


STATE = StudioState()


class StudioHandler(BaseHTTPRequestHandler):
    def log_message(self, format: str, *args: Any) -> None:
        return  # Keep console clean

    def _send_json(self, obj: Any, status: int = 200) -> None:
        raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def _read_json(self) -> dict[str, Any]:
        length = int(self.headers.get("Content-Length", "0"))
        if length <= 0:
            return {}
        return json.loads(self.rfile.read(length).decode("utf-8"))

    def do_GET(self) -> None:
        try:
            path = self.path.split("?", 1)[0]
            if path in ("/", "/index.html"):
                STATE.ui_ever_seen = True
                STATE.last_ui_ping = time.monotonic()
                STATE.ui_closed_at = 0.0
                with open(UI_HTML_PATH, "rb") as f:
                    data = f.read()
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            if path == "/favicon.ico":
                if ICON_PATH and os.path.isfile(ICON_PATH):
                    with open(ICON_PATH, "rb") as f:
                        ico = f.read()
                    self.send_response(HTTPStatus.OK)
                    self.send_header("Content-Type", "image/x-icon")
                    self.send_header("Cache-Control", "public, max-age=86400")
                    self.send_header("Content-Length", str(len(ico)))
                    self.end_headers()
                    self.wfile.write(ico)
                    return
                self.send_response(HTTPStatus.NO_CONTENT)
                self.end_headers()
                return
            if path == "/api/settings":
                self._send_json({"settings": load_settings(), "studio_version": STUDIO_VERSION})
                return
            if path == "/api/ports":
                self._send_json({"ports": list_serial_ports()})
                return
            if path == "/api/state":
                STATE.ui_ever_seen = True
                STATE.last_ui_ping = time.monotonic()
                STATE.ui_closed_at = 0.0
                self._send_json(STATE.snapshot())
                return
            if path == "/api/mcp_config":
                self._send_json({"config": build_portable_mcp_config()})
                return
            if path == "/api/fault_catalog":
                self._send_json({"items": get_fault_catalog()})
                return
            self._send_json({"error": "Not found"}, 404)
        except Exception as exc:
            self._send_json({"error": str(exc)}, 500)

    def do_POST(self) -> None:
        origin = (self.headers.get("Origin") or "").strip()
        if origin:
            p = self.server.server_port
            if origin not in (f"http://127.0.0.1:{p}", f"http://localhost:{p}"):
                self._send_json({"ok": False, "error": "Forbidden origin"}, 403)
                return
        path = self.path.split("?", 1)[0]
        try:
            if path == "/api/bye":
                STATE.ui_closed_at = time.monotonic()
                self._send_json({"ok": True})
                return
            body = self._read_json()
            if path == "/api/connect":
                self._send_json(STATE.connect(str(body.get("port", ""))))
                return
            if path == "/api/disconnect":
                STATE.disconnect()
                self._send_json(STATE.snapshot())
                return
            if path == "/api/set":
                cli = STATE.client
                if not cli:
                    raise RuntimeError("设备未连接")
                reply = cli.set_target(float(body["voltage_v"]), float(body["current_a"]))
                self._send_json({"ok": True, "reply": reply})
                return
            if path == "/api/output":
                cli = STATE.client
                if not cli:
                    raise RuntimeError("设备未连接")
                reply = cli.set_output(bool(body["enabled"]))
                self._send_json({"ok": True, "reply": reply})
                return
            if path == "/api/clear_fault":
                cli = STATE.client
                if not cli:
                    raise RuntimeError("设备未连接")
                reply = cli.clear_fault()
                self._send_json({"ok": True, "reply": reply})
                return
            if path == "/api/watchdog":
                cli = STATE.client
                if not cli:
                    raise RuntimeError("设备未连接")
                ms = int(body.get("timeout_ms", 0))
                reply = cli.set_watchdog(ms)
                with STATE.lock:
                    STATE.watchdog_ms = ms
                self._send_json({"ok": True, "timeout_ms": ms, "reply": reply})
                return
            if path == "/api/fan":
                cli = STATE.client
                if not cli:
                    raise RuntimeError("设备未连接")
                replies = []
                has_start = "start_temp_c" in body and body["start_temp_c"] is not None
                has_stop = "stop_temp_c" in body and body["stop_temp_c"] is not None
                if has_start and has_stop:
                    replies.append(cli.set_fan_thresholds(int(body["start_temp_c"]), int(body["stop_temp_c"])))
                else:
                    if has_start:
                        replies.append(cli.set_fan_start_temp(int(body["start_temp_c"])))
                    if has_stop:
                        replies.append(cli.set_fan_stop_temp(int(body["stop_temp_c"])))
                if "otp_temp_c" in body and body["otp_temp_c"] is not None:
                    replies.append(cli.set_otp_temp(int(body["otp_temp_c"])))
                mode = body.get("mode")
                if mode == "auto":
                    replies.append(cli.set_fan_auto())
                elif mode == "manual":
                    replies.append(cli.set_fan_manual(int(body["duty_pct"])))
                fan = cli.get_fan_info()
                with STATE.lock:
                    STATE.fan = fan
                self._send_json({"ok": True, "replies": replies})
                return
            if path == "/api/history/clear":
                with STATE.lock:
                    STATE.history.clear()
                self._send_json({"ok": True})
                return
            if path == "/api/last_fault/dismiss":
                with STATE.lock:
                    STATE.last_fault = None
                self._send_json({"ok": True})
                return
            if path == "/api/csv/toggle":
                self._send_json(STATE.toggle_csv())
                return
            if path == "/api/settings":
                updated = save_settings(body)
                with STATE.lock:
                    STATE.settings = updated
                self._send_json({"ok": True, "settings": updated})
                return
            if path == "/api/ota/check_cloud":
                res = STATE.check_cloud_ota()
                self._send_json(res)
                return
            if path == "/api/ota/start_cloud":
                STATE.start_cloud_ota(port=str(body.get("port") or ""))
                self._send_json({"ok": True})
                return
            if path == "/api/ota/start":
                STATE.start_ota(
                    port=str(body.get("port") or ""),
                    firmware_path=body.get("firmware_path"),
                    file_b64=body.get("file_b64"),
                    filename=body.get("filename"),
                    version=str(body.get("version") or "3.6.0"),
                )
                self._send_json({"ok": True})
                return
            if path == "/api/vcal/start":
                raw_pts = body.get("points_v") or []
                pts = [float(x) for x in raw_pts]
                STATE.start_vcal(str(body.get("source") or "ina226"), pts)
                self._send_json({"ok": True})
                return
            if path == "/api/vcal/submit_dmm":
                STATE.submit_vcal_dmm(float(body["dmm_v"]))
                self._send_json({"ok": True})
                return
            if path == "/api/vcal/abort":
                STATE.abort_vcal()
                self._send_json({"ok": True})
                return
            if path == "/api/vcal/reset":
                STATE.reset_vcal()
                self._send_json({"ok": True})
                return
            self._send_json({"error": "Not found"}, 404)
        except Exception as exc:
            self._send_json({"ok": False, "error": str(exc)}, 400)


def _find_free_port(preferred: int = 18765) -> int:
    for port in (preferred, 0):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            try:
                s.bind(("127.0.0.1", port))
                return s.getsockname()[1]
            except OSError:
                continue
    return preferred


def _wait_server_ready(url: str, timeout_s: float = 3.0) -> None:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            with urllib.request.urlopen(f"{url}/api/ports", timeout=0.5) as resp:
                if resp.status == 200:
                    return
        except Exception:
            time.sleep(0.05)


def _create_server(preferred: int = 18765) -> ThreadingHTTPServer:
    for port in (preferred, 0):
        try:
            return ThreadingHTTPServer(("127.0.0.1", port), StudioHandler)
        except OSError:
            continue
    return ThreadingHTTPServer(("127.0.0.1", 0), StudioHandler)


def _launch_desktop_window(url: str) -> tuple[Optional[subprocess.Popen], Optional[str]]:
    candidates = [
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        shutil.which("msedge"),
        shutil.which("chrome"),
    ]
    for exe in candidates:
        if exe and os.path.isfile(exe):
            # Unique per-session profile guarantees a dedicated child process
            # that never hands off to an existing browser or exits prematurely.
            profile_dir = tempfile.mkdtemp(prefix="xinpower_studio_")
            proc = subprocess.Popen(
                [
                    exe,
                    f"--app={url}",
                    "--window-size=1220,780",
                    f"--user-data-dir={profile_dir}",
                    "--disable-extensions",
                    "--disable-default-apps",
                    "--disable-sync",
                    "--disable-background-mode",
                    "--no-service-autorun",
                    "--no-first-run",
                    "--no-default-browser-check",
                    "--disable-component-extensions-with-background-pages",
                    "--disable-features=msEdgeSidebarV2,msEdgeDiscover,EdgeSidebar",
                ]
            )
            return proc, profile_dir
    webbrowser.open(url)
    return None, None


def _set_win32_app_id() -> None:
    if sys.platform != "win32":
        return
    try:
        import ctypes

        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("XINPower.V3.Studio")
    except Exception:
        pass


def _apply_win32_window_icon(title: str, icon_path: str) -> None:
    if sys.platform != "win32" or not icon_path or not os.path.isfile(icon_path):
        return
    try:
        import ctypes

        user32 = ctypes.windll.user32
        IMAGE_ICON = 1
        LR_LOADFROMFILE = 0x0010
        LR_DEFAULTSIZE = 0x0040
        WM_SETICON = 0x0080
        ICON_SMALL = 0
        ICON_BIG = 1

        hwnd = user32.FindWindowW(None, title)
        if not hwnd:
            return
        hicon_big = user32.LoadImageW(None, icon_path, IMAGE_ICON, 48, 48, LR_LOADFROMFILE)
        hicon_small = user32.LoadImageW(None, icon_path, IMAGE_ICON, 16, 16, LR_LOADFROMFILE)
        if not hicon_big:
            hicon_big = user32.LoadImageW(None, icon_path, IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE)
        if not hicon_small:
            hicon_small = hicon_big
        if hicon_big:
            user32.SendMessageW(hwnd, WM_SETICON, ICON_BIG, hicon_big)
        if hicon_small:
            user32.SendMessageW(hwnd, WM_SETICON, ICON_SMALL, hicon_small)
    except Exception:
        pass


def _run_pywebview(url: str) -> bool:
    try:
        import webview
    except Exception:
        return False

    title = "XIN Power V3 Studio"
    _set_win32_app_id()
    win = webview.create_window(
        title,
        url,
        width=1240,
        height=800,
        min_size=(1020, 680),
        background_color="#0b0f17",
    )

    def on_shown() -> None:
        # Apply crisp XP icon on both title bar and Windows taskbar.
        def _apply() -> None:
            for delay in (0.05, 0.25, 0.8):
                time.sleep(delay)
                _apply_win32_window_icon(title, ICON_PATH)

        threading.Thread(target=_apply, daemon=True).start()

    try:
        win.events.shown += on_shown
    except Exception:
        pass

    webview.start(
        debug=False,
        gui="edgechromium" if sys.platform == "win32" else None,
        icon=ICON_PATH if (ICON_PATH and os.path.isfile(ICON_PATH)) else None,
    )
    return True


def _run_self_test() -> int:
    if not os.path.isfile(UI_HTML_PATH):
        return 1
    server = ThreadingHTTPServer(("127.0.0.1", 0), StudioHandler)
    port = server.server_address[1]
    t = threading.Thread(target=server.serve_forever, daemon=True)
    t.start()
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/", timeout=5) as resp:
            if resp.status != 200:
                return 1
            html = resp.read().decode("utf-8", "replace")
            for marker in ("纯直流", "fanStopRange", "page-settings", "page-ota", "otpRange", "faultBanner", "portDropdown", "checkCloudOta"):
                if marker not in html:
                    return 1
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/favicon.ico", timeout=5) as resp:
            if resp.status not in (200, 204):
                return 1
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/ports", timeout=5) as resp:
            if resp.status != 200:
                return 1
            pdata = json.loads(resp.read().decode("utf-8"))
            if not isinstance(pdata.get("ports"), list):
                return 1
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/settings", timeout=5) as resp:
            if resp.status != 200:
                return 1
            sdata = json.loads(resp.read().decode("utf-8"))
            if "auto_connect" not in (sdata.get("settings") or {}):
                return 1
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/fault_catalog", timeout=5) as resp:
            if resp.status != 200:
                return 1
            cat = json.loads(resp.read().decode("utf-8"))
            if len(cat.get("items", [])) < 18:
                return 1
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/mcp_config", timeout=5) as resp:
            if resp.status != 200:
                return 1
            cfg = json.loads(resp.read().decode("utf-8"))
            if not cfg.get("config"):
                return 1
        req = urllib.request.Request(
            f"http://127.0.0.1:{port}/api/history/clear",
            data=b"{}",
            headers={"Origin": "https://evil.example", "Content-Type": "text/plain"},
            method="POST",
        )
        try:
            urllib.request.urlopen(req, timeout=5)
            return 1
        except urllib.error.HTTPError as exc:
            if exc.code != 403:
                return 1
        return 0
    except Exception:
        return 1
    finally:
        server.shutdown()
        server.server_close()


def main() -> None:
    if "--self-test" in sys.argv:
        sys.exit(_run_self_test())

    _set_win32_app_id()
    server = _create_server(18765)
    port = server.server_address[1]
    url = f"http://127.0.0.1:{port}"
    srv_thread = threading.Thread(target=server.serve_forever, daemon=True)
    srv_thread.start()
    _wait_server_ready(url, timeout_s=3.0)

    if "--edge" not in sys.argv:
        try:
            used_native = _run_pywebview(url)
            if used_native:
                STATE.disconnect()
                server.shutdown()
                return
        except Exception:
            pass

    proc, profile_dir = _launch_desktop_window(url)
    launched_at = time.monotonic()
    try:
        while True:
            time.sleep(0.25)
            if proc is not None and proc.poll() is None:
                continue
            now = time.monotonic()
            if not STATE.ui_ever_seen:
                if (now - launched_at) >= 20.0:
                    break
                continue
            if (
                STATE.ui_closed_at > 0.0
                and (now - STATE.ui_closed_at) >= 1.5
                and STATE.last_ui_ping < STATE.ui_closed_at
            ):
                break
            if proc is not None and (now - STATE.last_ui_ping) >= 15.0:
                break
    except KeyboardInterrupt:
        pass
    finally:
        STATE.disconnect()
        server.shutdown()
        if profile_dir:
            shutil.rmtree(profile_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
