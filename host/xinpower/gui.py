"""XIN Power V3 PC Host Studio (Dark Theme, Live Waveform, Fan Control, One-Click OTA)."""

from __future__ import annotations

import csv
import os
import threading
import time
import tkinter as tk
from collections import deque
from tkinter import filedialog, messagebox, ttk
from typing import Optional

from .client import Telemetry, XinPowerClient, list_serial_ports
from .ota import OtaClient, parse_version_code

BG = "#0F141B"
CARD = "#171F2A"
ACCENT = "#38BDF8"
GREEN = "#22C55E"
AMBER = "#F59E0B"
RED = "#EF4444"
FG = "#E2E8F0"
MUTED = "#94A3B8"


class XinPowerStudioApp(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("XIN Power V3 Studio")
        self.geometry("920x660")
        self.configure(bg=BG)

        self.client: Optional[XinPowerClient] = None
        self.polling = False
        self.ota_running = False
        self.v_hist: deque[float] = deque(maxlen=180)
        self.i_hist: deque[float] = deque(maxlen=180)
        self.csv_file = None
        self.csv_writer = None

        self._build_ui()
        self._refresh_ports()
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    def _build_ui(self) -> None:
        style = ttk.Style(self)
        style.theme_use("clam")
        style.configure("TCombobox", fieldbackground=CARD, background=CARD, foreground=FG)
        style.configure("Horizontal.TProgressbar", background=ACCENT, troughcolor=BG)

        # Top connection bar
        top = tk.Frame(self, bg=CARD, padx=12, pady=8)
        top.pack(fill="x", padx=12, pady=(10, 6))

        tk.Label(top, text="XIN POWER V3", bg=CARD, fg=ACCENT, font=("Segoe UI", 12, "bold")).pack(side="left", padx=(0, 14))
        tk.Label(top, text="串口:", bg=CARD, fg=MUTED, font=("Segoe UI", 10)).pack(side="left")
        self.port_var = tk.StringVar()
        self.port_box = ttk.Combobox(top, textvariable=self.port_var, width=12, state="readonly")
        self.port_box.pack(side="left", padx=6)

        tk.Button(top, text="刷新", bg="#263244", fg=FG, relief="flat", padx=8, command=self._refresh_ports).pack(side="left", padx=2)
        self.btn_conn = tk.Button(top, text="连接", bg=ACCENT, fg="#0B1120", font=("Segoe UI", 9, "bold"), relief="flat", padx=14, command=self._toggle_connect)
        self.btn_conn.pack(side="left", padx=8)

        self.info_var = tk.StringVar(value="未连接")
        tk.Label(top, textvariable=self.info_var, bg=CARD, fg=MUTED, font=("Segoe UI", 9)).pack(side="left", padx=10)

        self.btn_csv = tk.Button(top, text="开始记录 CSV", bg="#263244", fg=FG, relief="flat", padx=10, command=self._toggle_csv)
        self.btn_csv.pack(side="right")

        # Main telemetry readouts
        cards = tk.Frame(self, bg=BG)
        cards.pack(fill="x", padx=12, pady=6)
        self.v_var = tk.StringVar(value="0.000 V")
        self.i_var = tk.StringVar(value="0.000 A")
        self.p_var = tk.StringVar(value="0.00 W")
        self.m_var = tk.StringVar(value="OFF")
        self.sub_var = tk.StringVar(value="VIN -- V  |  TEMP -- °C  |  FAN --%  |  FAULT NONE")

        for label, var, color in [("输出电压", self.v_var, ACCENT), ("输出电流", self.i_var, AMBER), ("输出功率", self.p_var, GREEN), ("状态", self.m_var, FG)]:
            f = tk.Frame(cards, bg=CARD, padx=14, pady=10)
            f.pack(side="left", expand=True, fill="both", padx=4)
            tk.Label(f, text=label, bg=CARD, fg=MUTED, font=("Segoe UI", 9)).pack(anchor="w")
            tk.Label(f, textvariable=var, bg=CARD, fg=color, font=("Consolas", 22, "bold")).pack(anchor="w")

        tk.Label(self, textvariable=self.sub_var, bg=BG, fg=MUTED, font=("Consolas", 10)).pack(fill="x", padx=16, pady=(2, 4))

        # Waveform canvas
        self.canvas = tk.Canvas(self, bg="#0B0F14", height=160, highlightthickness=1, highlightbackground="#263244")
        self.canvas.pack(fill="x", padx=16, pady=4)

        # Control & Fan row
        mid = tk.Frame(self, bg=BG)
        mid.pack(fill="x", padx=12, pady=6)

        # Left: Setpoint + Output
        ctrl = tk.LabelFrame(mid, text=" 电源控制 ", bg=CARD, fg=ACCENT, font=("Segoe UI", 10, "bold"), padx=12, pady=8)
        ctrl.pack(side="left", expand=True, fill="both", padx=4)

        row1 = tk.Frame(ctrl, bg=CARD)
        row1.pack(fill="x", pady=4)
        tk.Label(row1, text="电压 (V):", bg=CARD, fg=FG).pack(side="left")
        self.vset_ent = tk.Entry(row1, width=8, bg=BG, fg=FG, insertbackground=FG, relief="flat", font=("Consolas", 11))
        self.vset_ent.insert(0, "5.00")
        self.vset_ent.pack(side="left", padx=6)
        tk.Label(row1, text="限流 (A):", bg=CARD, fg=FG).pack(side="left", padx=(8, 0))
        self.iset_ent = tk.Entry(row1, width=8, bg=BG, fg=FG, insertbackground=FG, relief="flat", font=("Consolas", 11))
        self.iset_ent.insert(0, "2.00")
        self.iset_ent.pack(side="left", padx=6)
        tk.Button(row1, text="下发设定", bg=ACCENT, fg="#0B1120", relief="flat", padx=10, command=self._apply_set).pack(side="left", padx=6)

        row2 = tk.Frame(ctrl, bg=CARD)
        row2.pack(fill="x", pady=6)
        for v in (3.3, 5.0, 12.0, 24.0):
            tk.Button(row2, text=f"{v:g}V", bg="#263244", fg=FG, relief="flat", width=5, command=lambda val=v: self._quick_v(val)).pack(side="left", padx=2)
        self.btn_out = tk.Button(row2, text="开启输出", bg=GREEN, fg="#0B1120", font=("Segoe UI", 10, "bold"), relief="flat", padx=14, command=self._toggle_output)
        self.btn_out.pack(side="right", padx=4)
        tk.Button(row2, text="清故障", bg="#475569", fg=FG, relief="flat", padx=8, command=self._clear_fault).pack(side="right", padx=4)

        # Right: 2-wire Fan control
        fan = tk.LabelFrame(mid, text=" 2线风扇 PWM 温控 ", bg=CARD, fg=ACCENT, font=("Segoe UI", 10, "bold"), padx=12, pady=8)
        fan.pack(side="left", expand=True, fill="both", padx=4)

        frow1 = tk.Frame(fan, bg=CARD)
        frow1.pack(fill="x", pady=4)
        tk.Label(frow1, text="起转温度 (°C):", bg=CARD, fg=FG).pack(side="left")
        self.fan_start_ent = tk.Entry(frow1, width=5, bg=BG, fg=FG, insertbackground=FG, relief="flat", font=("Consolas", 11))
        self.fan_start_ent.insert(0, "40")
        self.fan_start_ent.pack(side="left", padx=6)
        tk.Button(frow1, text="保存起转温度", bg="#263244", fg=FG, relief="flat", padx=8, command=self._set_fan_start).pack(side="left", padx=4)
        tk.Button(frow1, text="自动温控", bg=GREEN, fg="#0B1120", relief="flat", padx=8, command=self._set_fan_auto).pack(side="right")

        frow2 = tk.Frame(fan, bg=CARD)
        frow2.pack(fill="x", pady=4)
        tk.Label(frow2, text="手动测试 %:", bg=CARD, fg=FG).pack(side="left")
        self.fan_scale = tk.Scale(frow2, from_=0, to=100, orient="horizontal", bg=CARD, fg=FG, troughcolor=BG, highlightthickness=0, length=150)
        self.fan_scale.set(50)
        self.fan_scale.pack(side="left", padx=6)
        tk.Button(frow2, text="应用手动%", bg=AMBER, fg="#0B1120", relief="flat", padx=8, command=self._set_fan_manual).pack(side="left", padx=4)

        # Bottom: Integrated One-Click OTA Updater
        ota = tk.LabelFrame(self, text=" 一键固件升级 (USB-C / J3 无线 OTA) ", bg=CARD, fg=ACCENT, font=("Segoe UI", 10, "bold"), padx=12, pady=8)
        ota.pack(fill="x", padx=16, pady=(4, 10))

        orow = tk.Frame(ota, bg=CARD)
        orow.pack(fill="x", pady=2)
        _default_fw = os.path.join(
            os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
            "XIN_Power_V3",
            "MDK-ARM",
            "Objects",
            "XIN_Power.bin",
        )
        self.fw_path_var = tk.StringVar(value=_default_fw if os.path.isfile(_default_fw) else "")
        tk.Entry(orow, textvariable=self.fw_path_var, bg=BG, fg=FG, relief="flat", font=("Consolas", 9)).pack(side="left", expand=True, fill="x", padx=(0, 6))
        tk.Button(orow, text="选择 .bin/.hex", bg="#263244", fg=FG, relief="flat", padx=8, command=self._browse_fw).pack(side="left", padx=2)
        self.btn_ota = tk.Button(orow, text="开始 OTA 升级", bg=ACCENT, fg="#0B1120", font=("Segoe UI", 9, "bold"), relief="flat", padx=12, command=self._start_ota)
        self.btn_ota.pack(side="left", padx=6)

        self.ota_bar = ttk.Progressbar(ota, mode="determinate", maximum=100)
        self.ota_bar.pack(fill="x", pady=(6, 2))
        self.ota_msg_var = tk.StringVar(value="就绪：升级时电源输出必须处于关闭状态。")
        tk.Label(ota, textvariable=self.ota_msg_var, bg=CARD, fg=MUTED, font=("Segoe UI", 9)).pack(anchor="w")

        self._last_out = False

    def _refresh_ports(self) -> None:
        ports = [p["device"] for p in list_serial_ports()]
        self.port_box["values"] = ports
        if "COM6" in ports and not self.port_var.get():
            self.port_var.set("COM6")
        elif ports and self.port_var.get() not in ports:
            self.port_var.set(ports[0])

    def _toggle_connect(self) -> None:
        if self.client is not None:
            self.polling = False
            self.client.close()
            self.client = None
            self.btn_conn.configure(text="连接", bg=ACCENT)
            self.info_var.set("已断开")
            return
        port = self.port_var.get()
        if not port:
            messagebox.showwarning("提示", "请先选择串口")
            return
        try:
            cli = XinPowerClient(port)
            cli.open()
            info = cli.get_info()
            self.client = cli
            self.polling = True
            self.btn_conn.configure(text="断开", bg=RED)
            self.info_var.set(f"已连接 {port} | v{info.version} | BL={'OK' if info.bl_present else 'NO'}")
            self.fan_start_ent.delete(0, "end")
            self.fan_start_ent.insert(0, str(info.fan_start_c))
            threading.Thread(target=self._poll_loop, daemon=True).start()
        except Exception as exc:
            messagebox.showerror("连接失败", str(exc))

    def _poll_loop(self) -> None:
        while self.polling and self.client is not None:
            if not self.ota_running:
                try:
                    st = self.client.get_status()
                    self.after(0, self._update_telemetry, st)
                except Exception:
                    pass
            time.sleep(0.15)

    def _update_telemetry(self, st: Telemetry) -> None:
        self._last_out = st.output_on
        self.v_var.set(f"{st.vout_mv / 1000.0:.3f} V")
        self.i_var.set(f"{st.iout_ma / 1000.0:.3f} A")
        self.p_var.set(f"{st.pout_mw / 1000.0:.2f} W")
        self.m_var.set(f"{st.mode}" + (f" ({st.source})" if st.output_on else ""))
        self.sub_var.set(
            f"SET {st.vset_mv/1000:.2f}V / {st.iset_ma/1000:.2f}A  |  "
            f"VIN {st.vin_mv/1000:.2f}V  |  TEMP {st.temp_c:.1f}°C  |  "
            f"FAN {st.fan_pct}%  |  FAULT {st.fault}"
        )
        self.btn_out.configure(text="关闭输出" if st.output_on else "开启输出", bg=RED if st.output_on else GREEN)
        self.v_hist.append(st.vout_mv / 1000.0)
        self.i_hist.append(st.iout_ma / 1000.0)
        self._draw_wave()
        if self.csv_writer is not None:
            self.csv_writer.writerow([f"{st.timestamp:.3f}", st.mode, st.vout_mv, st.iout_ma, st.pout_mw, st.vin_mv, st.temp_decic, st.fan_pct, st.fault])

    def _draw_wave(self) -> None:
        c = self.canvas
        c.delete("all")
        w = max(c.winfo_width(), 400)
        h = max(c.winfo_height(), 140)
        for frac in (0.25, 0.5, 0.75):
            y = int(h * frac)
            c.create_line(0, y, w, y, fill="#1E293B", dash=(2, 4))
        if len(self.v_hist) < 2:
            return
        vmax = max(max(self.v_hist) * 1.15, 5.0)
        imax = max(max(self.i_hist) * 1.15, 1.0)
        n = len(self.v_hist)
        dx = w / max(n - 1, 1)
        v_pts, i_pts = [], []
        for idx, (vv, ii) in enumerate(zip(self.v_hist, self.i_hist)):
            x = idx * dx
            v_pts.extend([x, h - 8 - (vv / vmax) * (h - 20)])
            i_pts.extend([x, h - 8 - (ii / imax) * (h - 20)])
        c.create_line(*v_pts, fill=ACCENT, width=2)
        c.create_line(*i_pts, fill=AMBER, width=2)
        c.create_text(8, 10, anchor="nw", text=f"V (max {vmax:.1f}V)", fill=ACCENT, font=("Consolas", 8))
        c.create_text(130, 10, anchor="nw", text=f"I (max {imax:.1f}A)", fill=AMBER, font=("Consolas", 8))

    def _quick_v(self, v: float) -> None:
        self.vset_ent.delete(0, "end")
        self.vset_ent.insert(0, f"{v:.2f}")
        self._apply_set()

    def _apply_set(self) -> None:
        if not self.client:
            return
        try:
            self.client.set_target(float(self.vset_ent.get()), float(self.iset_ent.get()))
        except Exception as exc:
            messagebox.showerror("设定失败", str(exc))

    def _toggle_output(self) -> None:
        if not self.client:
            return
        try:
            self.client.set_output(not self._last_out)
        except Exception as exc:
            messagebox.showerror("开关失败", str(exc))

    def _clear_fault(self) -> None:
        if not self.client:
            return
        try:
            self.client.clear_fault()
        except Exception as exc:
            messagebox.showerror("清故障失败", str(exc))

    def _set_fan_start(self) -> None:
        if not self.client:
            return
        try:
            self.client.set_fan_start_temp(int(self.fan_start_ent.get()))
        except Exception as exc:
            messagebox.showerror("设置失败", str(exc))

    def _set_fan_auto(self) -> None:
        if not self.client:
            return
        try:
            self.client.set_fan_auto()
        except Exception as exc:
            messagebox.showerror("设置失败", str(exc))

    def _set_fan_manual(self) -> None:
        if not self.client:
            return
        try:
            self.client.set_fan_manual(int(self.fan_scale.get()))
        except Exception as exc:
            messagebox.showerror("设置失败", str(exc))

    def _toggle_csv(self) -> None:
        if self.csv_file is not None:
            self.csv_file.close()
            self.csv_file = None
            self.csv_writer = None
            self.btn_csv.configure(text="开始记录 CSV", bg="#263244")
            return
        path = filedialog.asksaveasfilename(defaultextension=".csv", filetypes=[("CSV", "*.csv")])
        if not path:
            return
        self.csv_file = open(path, "w", newline="", encoding="utf-8")
        self.csv_writer = csv.writer(self.csv_file)
        self.csv_writer.writerow(["timestamp", "mode", "vout_mv", "iout_ma", "pout_mw", "vin_mv", "temp_decic", "fan_pct", "fault"])
        self.btn_csv.configure(text="停止记录 CSV", bg=AMBER)

    def _browse_fw(self) -> None:
        p = filedialog.askopenfilename(filetypes=[("Firmware", "*.bin *.hex")])
        if p:
            self.fw_path_var.set(p)

    def _start_ota(self) -> None:
        port = self.port_var.get()
        fw = self.fw_path_var.get().strip()
        if not port or not os.path.isfile(fw):
            messagebox.showwarning("提示", "请先选择有效串口与固件文件 (.bin/.hex)")
            return
        if self.ota_running:
            return
        self.ota_running = True
        self.btn_ota.configure(state="disabled")
        was_connected = self.client is not None
        if self.client is not None:
            self.polling = False
            self.client.close()
            self.client = None

        def worker() -> None:
            try:
                def prog(sent: int, total: int, msg: str) -> None:
                    pct = (sent * 100 // total) if total else 0
                    self.after(0, lambda: (self.ota_bar.configure(value=pct), self.ota_msg_var.set(msg)))

                with OtaClient(port) as oc:
                    post = oc.flash_firmware(fw, version_code=parse_version_code("3.4.0"), on_progress=prog)
                self.after(0, lambda: messagebox.showinfo("OTA 成功", f"升级并确认成功！当前固件：v{post.version}"))
            except Exception as exc:
                self.after(0, lambda: (self.ota_msg_var.set(f"OTA 失败: {exc}"), messagebox.showerror("OTA 失败", str(exc))))
            finally:
                self.ota_running = False
                self.after(0, lambda: self.btn_ota.configure(state="normal"))
                if was_connected:
                    self.after(200, self._toggle_connect)

        threading.Thread(target=worker, daemon=True).start()

    def _on_close(self) -> None:
        self.polling = False
        if self.client:
            self.client.close()
        if self.csv_file:
            self.csv_file.close()
        self.destroy()


def main() -> None:
    app = XinPowerStudioApp()
    app.mainloop()


if __name__ == "__main__":
    main()
