"""Standalone MCP (Model Context Protocol) stdio server for XIN Power V3.

Zero third-party dependencies beyond pyserial. Compatible with Antigravity,
Claude Desktop, Codex, Cursor, and any MCP 2024-11-05 client.

Environment variables:
    XINPOWER_PORT       Default serial port (e.g. COM6)
    XINPOWER_BAUD       Baud rate (default 115200)
    XINPOWER_AI_MAX_V   AI soft voltage ceiling in Volts (default 24.0)
    XINPOWER_AI_MAX_I   AI soft current ceiling in Amps (default 5.0)
"""

from __future__ import annotations

import json
import os
import sys
from typing import Any, Optional

from .client import XinPowerClient, list_serial_ports

SERVER_INFO = {"name": "xinpower-v3", "version": "0.1.0"}
PROTOCOL_VERSION = "2024-11-05"

DEFAULT_PORT = os.environ.get("XINPOWER_PORT", "AUTO")
DEFAULT_BAUD = int(os.environ.get("XINPOWER_BAUD", "115200"))
AI_MAX_V = float(os.environ.get("XINPOWER_AI_MAX_V", "24.0"))
AI_MAX_I = float(os.environ.get("XINPOWER_AI_MAX_I", "5.0"))

_client: Optional[XinPowerClient] = None


def _resolve_port(requested: Optional[str]) -> str:
    ports = list_serial_ports()
    devices = {p["device"].upper(): p["device"] for p in ports}
    cand = (requested or DEFAULT_PORT).strip()
    if cand and cand.upper() != "AUTO" and cand.upper() in devices:
        return devices[cand.upper()]
    # Auto-detect XIN Power USB-Serial (CH340) or Bluetooth (XIN_Power_V3) port
    for p in ports:
        if p.get("is_xin"):
            return p["device"]
    for p in ports:
        desc = (p.get("description") or "").upper()
        if "CH340" in desc or "USB-SERIAL" in desc or "USB 串行" in desc:
            return p["device"]
    if cand and cand.upper() != "AUTO":
        return cand
    raise RuntimeError(
        "No XIN Power USB-Serial (CH340) or Bluetooth (XIN_Power_V3) port found. "
        "Connect USB-C / pair Bluetooth or pass explicit port."
    )


def _get_client(port: Optional[str] = None) -> XinPowerClient:
    global _client
    target_port = _resolve_port(port or (_client.port if _client and _client.is_open else None))
    if _client is not None and _client.port != target_port:
        _client.close()
        _client = None
    if _client is None:
        _client = XinPowerClient(
            target_port,
            baudrate=DEFAULT_BAUD,
            max_voltage_v=AI_MAX_V,
            max_current_a=AI_MAX_I,
        )
    if not _client.is_open:
        _client.open()
    return _client


def _reset_client() -> None:
    global _client
    if _client is not None:
        try:
            _client.close()
        except Exception:
            pass
        _client = None


TOOLS = [
    {
        "name": "xinpower_list_ports",
        "description": "List available Windows/USB/Bluetooth serial COM ports.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "xinpower_get_info",
        "description": "Query XIN Power V3 firmware version, hardware limits, Bootloader status, and active AI safety ceilings.",
        "inputSchema": {
            "type": "object",
            "properties": {"port": {"type": "string", "description": "Optional COM port (e.g. COM6)"}},
        },
    },
    {
        "name": "xinpower_get_status",
        "description": "Read live power supply telemetry: output state, CV/CC/FAULT mode, Vin/Iin/Vout/Iout/Pout, NTC temp, fan PWM %, and fault.",
        "inputSchema": {
            "type": "object",
            "properties": {"port": {"type": "string", "description": "Optional COM port (e.g. COM6)"}},
        },
    },
    {
        "name": "xinpower_set_target",
        "description": "Set target output voltage (2.4-32.0 V) and current limit (0.1-8.0 A), subject to AI safety ceiling.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "voltage_v": {"type": "number", "description": "Target voltage in Volts"},
                "current_a": {"type": "number", "description": "Current limit in Amps"},
                "port": {"type": "string"},
            },
            "required": ["voltage_v", "current_a"],
        },
    },
    {
        "name": "xinpower_set_output",
        "description": "Turn power supply output ON (true) or OFF (false). Turning OFF always succeeds immediately.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "enabled": {"type": "boolean", "description": "true to enable output, false to disable"},
                "port": {"type": "string"},
            },
            "required": ["enabled"],
        },
    },
    {
        "name": "xinpower_clear_fault",
        "description": "Clear a latched fault state (output must be OFF).",
        "inputSchema": {
            "type": "object",
            "properties": {"port": {"type": "string"}},
        },
    },
    {
        "name": "xinpower_set_fan",
        "description": "Configure the 2-wire pure-DC cooling fan and over-temperature protection: mode='auto' (hysteresis ON/OFF), mode='manual' (0 or 100), start_temp_c (30-65 C), stop_temp_c (25-64 C, < start_temp_c), or otp_temp_c (50-95 C).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "mode": {"type": "string", "enum": ["auto", "manual"]},
                "duty_pct": {"type": "integer", "minimum": 0, "maximum": 100},
                "start_temp_c": {"type": "integer", "minimum": 30, "maximum": 65},
                "stop_temp_c": {"type": "integer", "minimum": 25, "maximum": 64},
                "otp_temp_c": {"type": "integer", "minimum": 50, "maximum": 95},
                "port": {"type": "string"},
            },
        },
    },
    {
        "name": "xinpower_set_watchdog",
        "description": "Set remote link watchdog in ms (0 to disable, or 500-60000 ms for auto-cutoff if host stops polling).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "timeout_ms": {"type": "integer", "minimum": 0, "maximum": 60000},
                "port": {"type": "string"},
            },
            "required": ["timeout_ms"],
        },
    },
]


def _call_tool(name: str, args: dict[str, Any]) -> dict[str, Any]:
    port = args.get("port")
    if name == "xinpower_list_ports":
        return {"ports": list_serial_ports(), "default_port": DEFAULT_PORT}

    cli = _get_client(port)
    if name == "xinpower_get_info":
        info = cli.get_info()
        return {
            "port": cli.port,
            "version": info.version,
            "hardware": info.hardware,
            "proto": info.proto,
            "bl_present": info.bl_present,
            "hw_range_v": [info.vmin_mv / 1000.0, info.vmax_mv / 1000.0],
            "hw_range_a": [info.imin_ma / 1000.0, info.imax_ma / 1000.0],
            "fan_start_c": info.fan_start_c,
            "fan_stop_c": info.fan_stop_c,
            "otp_c": info.otp_c,
            "ai_safety_ceiling": {"max_v": cli.max_voltage_v, "max_a": cli.max_current_a},
        }
    if name == "xinpower_get_status":
        return cli.get_status().to_dict()
    if name == "xinpower_set_target":
        resp = cli.set_target(float(args["voltage_v"]), float(args["current_a"]))
        return {"ok": True, "reply": resp, "status": cli.get_status().to_dict()}
    if name == "xinpower_set_output":
        resp = cli.set_output(bool(args["enabled"]))
        return {"ok": True, "reply": resp, "status": cli.get_status().to_dict()}
    if name == "xinpower_clear_fault":
        resp = cli.clear_fault()
        return {"ok": True, "reply": resp}
    if name == "xinpower_set_fan":
        replies = []
        has_start = "start_temp_c" in args and args["start_temp_c"] is not None
        has_stop = "stop_temp_c" in args and args["stop_temp_c"] is not None
        if has_start and has_stop:
            replies.append(cli.set_fan_thresholds(int(args["start_temp_c"]), int(args["stop_temp_c"])))
        else:
            if has_start:
                replies.append(cli.set_fan_start_temp(int(args["start_temp_c"])))
            if has_stop:
                replies.append(cli.set_fan_stop_temp(int(args["stop_temp_c"])))
        if "otp_temp_c" in args and args["otp_temp_c"] is not None:
            replies.append(cli.set_otp_temp(int(args["otp_temp_c"])))
        mode = args.get("mode")
        if mode == "auto":
            replies.append(cli.set_fan_auto())
        elif mode == "manual":
            if "duty_pct" not in args:
                raise ValueError("duty_pct is required when mode='manual'")
            replies.append(cli.set_fan_manual(int(args["duty_pct"])))
        fi = cli.get_fan_info()
        return {
            "ok": True,
            "replies": replies,
            "fan": {
                "mode": fi.mode,
                "duty_pct": fi.duty_pct,
                "start_c": fi.start_c,
                "stop_c": fi.stop_c,
                "otp_c": fi.otp_c,
                "temp_c": fi.temp_decic / 10.0,
            },
        }
    if name == "xinpower_set_watchdog":
        resp = cli.set_watchdog(int(args["timeout_ms"]))
        return {"ok": True, "reply": resp}
    raise ValueError(f"Unknown tool: {name}")


def _write_msg(msg: dict[str, Any]) -> None:
    sys.stdout.write(json.dumps(msg, ensure_ascii=False) + "\n")
    sys.stdout.flush()


def main() -> None:
    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except json.JSONDecodeError:
            continue

        req_id = req.get("id")
        method = req.get("method", "")
        params = req.get("params") or {}

        if method == "initialize":
            _write_msg(
                {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {
                        "protocolVersion": PROTOCOL_VERSION,
                        "capabilities": {"tools": {}},
                        "serverInfo": SERVER_INFO,
                    },
                }
            )
        elif method == "notifications/initialized":
            continue
        elif method == "ping":
            _write_msg({"jsonrpc": "2.0", "id": req_id, "result": {}})
        elif method == "tools/list":
            _write_msg({"jsonrpc": "2.0", "id": req_id, "result": {"tools": TOOLS}})
        elif method == "tools/call":
            tool_name = params.get("name", "")
            tool_args = params.get("arguments") or {}
            try:
                result = _call_tool(tool_name, tool_args)
                _write_msg(
                    {
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "result": {
                            "content": [{"type": "text", "text": json.dumps(result, ensure_ascii=False, indent=2)}],
                            "isError": False,
                        },
                    }
                )
            except Exception as exc:
                _reset_client()
                _write_msg(
                    {
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "result": {
                            "content": [{"type": "text", "text": f"Error: {exc}"}],
                            "isError": True,
                        },
                    }
                )
        elif req_id is not None:
            _write_msg(
                {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "error": {"code": -32601, "message": f"Method not found: {method}"},
                }
            )


if __name__ == "__main__":
    main()
