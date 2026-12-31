"""Human-readable Chinese diagnostics for XIN Power V3 fault & clear codes.

Single source of truth aligned with firmware `panelFault()`, `panelCanAck()`,
and `acknowledgePanelEx()` in `Core/SRC/bench_cv.inc`.
"""

from __future__ import annotations

from typing import Any

FAULT_SPECS: dict[str, dict[str, Any]] = {
    "NONE": {
        "lcd_label": "OK",
        "title": "正常无故障",
        "severity": "ok",
        "recoverable": True,
        "auto_recover": False,
        "reason": "电源运行正常，无保护触发。",
        "action": "无需处理。",
    },
    "TEMP": {
        "lcd_label": "TMP",
        "title": "过温保护 (OTP)",
        "severity": "error",
        "recoverable": True,
        "auto_recover": True,
        "reason": "功率区 NTC 温度达到过温保护阈值，或 NTC 测温异常（断线/短路）。",
        "action": "风扇会继续全速散热；温度回落至阈值以下 5°C 后自动解除故障并回到待机（不会自动恢复输出），也可在低于阈值后手动清除。",
    },
    "VIN": {
        "lcd_label": "VIN",
        "title": "输入电压异常",
        "severity": "error",
        "recoverable": True,
        "auto_recover": True,
        "reason": "输入电源电压超出安全工作范围（10.0–31.5 V）。",
        "action": "请检查 PD 充电器或直流输入电源；恢复至安全范围并稳定 0.5 秒后会自动解除故障并回到待机。",
    },
    "OVP": {
        "lcd_label": "OVP",
        "title": "输出过压保护",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "双层过压保护触发（输出超过追踪上限或 33.5/34.8 V 绝对上限），常见于感性负载反冲或反馈异常。",
        "action": "检查负载特性并确认输出电压回落至安全范围后，手动点击「清除故障」。",
    },
    "OUTPUT": {
        "lcd_label": "OCP",
        "title": "输出过流/过功率",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "输出电流超过硬上限/持续超过限流设定，或输出功率超过当前输入档位上限。",
        "action": "检查输出端是否短路、负载是否过重，确认安全后手动清除故障。",
    },
    "INPUT": {
        "lcd_label": "INP",
        "title": "输入过流/过功率",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "输入电流或输入总功率超过当前输入档位保护上限（适配 140W PD 输入）。",
        "action": "降低输出目标电压或限流值，避免触发前端 PD 充电器掉电保护，然后手动清除故障。",
    },
    "LOW": {
        "lcd_label": "LOW",
        "title": "输出欠压保护",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "非限流状态下，输出电压持续低于 1.00 V 超过 500 ms（CC 恒流拉低不会误报）。",
        "action": "排查输出短路或适当提高限流值后，手动清除故障。",
    },
    "VI": {
        "lcd_label": "VI",
        "title": "电流采样运放异常",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "INA240 电流放大输出（VI_RAW）超出硬件安全窗口。",
        "action": "确认输出已关闭且无大电流冲击，手动清除故障；若频繁触发请检查采样电阻及 INA240。",
    },
    "REVERSE": {
        "lcd_label": "REV",
        "title": "反向电流保护",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "检测到输入侧出现剧烈或持续的反向电流（常见于外部电池/大电容倒灌）。",
        "action": "立即断开外部电源/储能负载，确认电压归零后手动清除故障。",
    },
    "TRACK": {
        "lcd_label": "TRK",
        "title": "电压跟随异常",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "实际输出电压与目标设定轨迹偏差过大。",
        "action": "检查负载是否异常或反馈环路是否受干扰，然后手动清除故障。",
    },
    "STALE": {
        "lcd_label": "ADC",
        "title": "采样数据超时",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "运行期间连续 200 ms 未拿到新的 INA226 完整采样帧。",
        "action": "排查 I2C 总线干扰或接触不良，然后手动清除故障。",
    },
    "BUS": {
        "lcd_label": "BUS",
        "title": "I2C 总线状态读取失败",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "INA226（0x40/0x45）状态寄存器连续 6 次读取失败。",
        "action": "点击「清除故障」会自动执行 I2C 总线复位并重新初始化 INA226。",
    },
    "I2C": {
        "lcd_label": "BUS",
        "title": "I2C 采样读取失败",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "INA226 电流/电压寄存器连续 6 次读取失败。",
        "action": "点击「清除故障」会自动执行 I2C 总线复位并重新初始化 INA226。",
    },
    "INA": {
        "lcd_label": "BUS",
        "title": "INA226 初始化失败",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "上电时未能成功配置输入/输出 INA226 监控芯片。",
        "action": "点击「清除故障」重新尝试 I2C 总线恢复和初始化；若仍失败请检查焊接与供电。",
    },
    "LINK": {
        "lcd_label": "LNK",
        "title": "远程控制断线保护",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "远程看门狗超时未收到上位机心跳，已自动安全关断输出。",
        "action": "确认串口连接稳定后，手动清除故障即可重新使用。",
    },
    "STOP": {
        "lcd_label": "STP",
        "title": "收到急停指令（旧协议）",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "旧版固件保留的串口急停状态码（V3.7.0 起已移除单字符急停避免杂波误触发）。",
        "action": "确认现场安全后，手动清除故障即可恢复待机。",
    },
    "COMMAND": {
        "lcd_label": "COM",
        "title": "控制指令非法",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "收到超出范围或状态不允许的控制命令。",
        "action": "检查上位机/脚本参数后，手动清除故障。",
    },
    "UART": {
        "lcd_label": "COM",
        "title": "串口接收错误",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "远程输出期间串口检测到帧错误/噪声/溢出。",
        "action": "检查 USB-C 数据线和串口波特率（115200），然后手动清除故障。",
    },
    "RX": {
        "lcd_label": "COM",
        "title": "串口缓冲溢出",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "串口指令队列已满或单行长度超限，已安全关断。",
        "action": "降低上位机指令发送频率后，手动清除故障。",
    },
    "DAC_V": {
        "lcd_label": "DAC",
        "title": "电压 DAC 写入失败",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "通过 SPI2 写入电压控制 DAC7311 失败或总线忙。",
        "action": "手动清除故障重试；若反复出现请检查 SPI2/DAC7311 供电与接线。",
    },
    "DAC_I": {
        "lcd_label": "DAC",
        "title": "电流 DAC 写入失败",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "通过 SPI2 写入限流控制 DAC7311 失败或总线忙。",
        "action": "手动清除故障重试；若反复出现请检查 SPI2/DAC7311 供电与接线。",
    },
    "DAC_STEP": {
        "lcd_label": "DAC",
        "title": "DAC 调压步进失败",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "升/降压斜坡期间 SPI2 写入 DAC7311 失败或步进超限。",
        "action": "手动清除故障；若在电压标定或大跳变时出现，可重试或检查 SPI 总线。",
    },
    "DAC_TRIM": {
        "lcd_label": "DAC",
        "title": "DAC 微调写入失败",
        "severity": "error",
        "recoverable": True,
        "auto_recover": False,
        "reason": "稳态微调输出电压时写入 DAC7311 失败。",
        "action": "手动清除故障重试。",
    },
    "DAC_SPI": {
        "lcd_label": "DAC",
        "title": "SPI2 总线恢复失败",
        "severity": "fatal",
        "recoverable": False,
        "auto_recover": False,
        "reason": "读写 W25Q256 参数存储后切回 DAC7311 SPI 模式失败，已锁定保护。",
        "action": "请断电重启电源，若仍报错请检查 W25Q256/DAC7311 共用 SPI2 总线。",
    },
    "TOUCH": {
        "lcd_label": "TCH",
        "title": "触摸屏通信离线",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": True,
        "reason": "本机运行期间 CST836U 触摸芯片连续离线超过 3.5 秒且多次自动重连失败，已安全关断输出。",
        "action": "系统会每秒自动重试恢复；触摸恢复在线后将自动解除故障回到待机（远程模式不受影响）。",
    },
    "WATCHDOG": {
        "lcd_label": "WDT",
        "title": "看门狗复位记录（旧版锁定）",
        "severity": "warning",
        "recoverable": True,
        "auto_recover": False,
        "reason": "旧版固件在 IWDG 复位后的锁定状态码（V3.7.0 起看门狗复位后直接回到安全待机）。",
        "action": "确认输入电源稳定后，手动点击「清除故障」即可恢复待机。",
    },
    "LCD": {
        "lcd_label": "LCD",
        "title": "显示屏驱动异常",
        "severity": "fatal",
        "recoverable": False,
        "auto_recover": False,
        "reason": "ST7789 显示屏初始化或状态自检失败，已禁止开启输出。",
        "action": "请断电重启并检查屏幕排线接触。",
    },
    "GATE": {
        "lcd_label": "EN",
        "title": "输出使能脚状态异常",
        "severity": "fatal",
        "recoverable": False,
        "auto_recover": False,
        "reason": "硬件使能脚 PC13 回读状态与软件开关命令不一致。",
        "action": "请立即断电检查 P_EN 控制电路是否短路或损坏。",
    },
    "INIT": {
        "lcd_label": "INI",
        "title": "上电硬件自检失败",
        "severity": "fatal",
        "recoverable": False,
        "auto_recover": False,
        "reason": "风扇、屏幕或 DAC7311 在上电初始化时未通过自检。",
        "action": "请断电排查对应外设接线和供电后重新上电。",
    },
}

CLEAR_REJECT_REASONS: dict[str, str] = {
    "BUSY": "设备正忙于 OTA 升级或 Flash 参数保存，请稍后再试。",
    "UNRECOVERABLE": "该故障属于硬件锁定保护，无法在线清除，请排查硬件后断电重启。",
    "RUNNING": "电源输出仍处于开启状态，请先关闭输出再清除故障。",
    "HW_FAULT": "底层硬件自检未通过（风扇/屏幕/DAC），无法清除故障。",
    "TOUCH_OFFLINE": "触摸屏 (CST836U) 仍处于离线状态，等待其自动恢复在线后再试。",
    "SAMPLE_STALE": "采样数据尚未刷新，请等待约 0.5 秒后重试。",
    "VOUT_HIGH": "输出端残余电压高于目标设定 +1.0 V，请等待电容放电或断开外部电源。",
    "CURRENT_ACTIVE": "检测到输入/输出端仍有残余电流，请确认负载状态后重试。",
    "VI_BIAS": "电流采样运放 (INA240) 零点偏置仍在异常范围。",
    "NTC_OPEN": "NTC 温度传感器读数异常（可能断线或短路），请检查测温探头。",
    "TEMP_HIGH": "当前温度仍高于或等于过温保护阈值，请等待风扇降温后再试。",
    "VIN_RANGE": "当前输入电压仍不在 10.0–31.5 V 安全范围内。",
    "I2C_FAIL": "I2C 总线复位后仍无法通信，请检查 INA226 焊接或排线。",
    "DAC_FAIL": "重新写入 DAC7311 失败，请检查 SPI2 总线或断电重启。",
    "RETRY": "状态切换冲突，请重试清除。",
    "ACTIVE": "故障触发条件仍未消除，暂时无法清除。",
}

_CATALOG_ORDER: list[str] = [
    "TEMP", "VIN", "OVP", "OUTPUT", "INPUT", "LOW", "VI", "REVERSE", "TRACK",
    "STALE", "BUS", "I2C", "INA", "LINK", "STOP", "COMMAND", "UART", "RX",
    "DAC_V", "DAC_I", "DAC_STEP", "DAC_TRIM", "DAC_SPI",
    "TOUCH", "WATCHDOG", "LCD", "GATE", "INIT",
]


def describe_fault(code: str, telemetry: Any = None, info: Any = None) -> dict[str, Any]:
    """Return a structured Chinese description for a firmware fault code."""
    key = (code or "NONE").strip().upper()
    spec = FAULT_SPECS.get(key)
    if spec is None:
        lcd = key if len(key) <= 3 else "FLT"
        return {
            "code": key,
            "lcd_label": lcd,
            "title": f"未知故障 ({key})",
            "severity": "error",
            "recoverable": True,
            "auto_recover": False,
            "reason": f"固件上报了未登记的故障码：{key}",
            "action": "确认安全后可尝试手动清除故障，并联系排查固件日志。",
        }

    reason = spec["reason"]
    action = spec["action"]
    if telemetry is not None:
        temp_c = getattr(telemetry, "temp_decic", 0) / 10.0
        vin_v = getattr(telemetry, "vin_mv", 0) / 1000.0
        iin_a = getattr(telemetry, "iin_ma", 0) / 1000.0
        vout_v = getattr(telemetry, "vout_mv", 0) / 1000.0
        vset_v = getattr(telemetry, "vset_mv", 0) / 1000.0
        iset_a = getattr(telemetry, "iset_ma", 0) / 1000.0
        trip_v_mv = getattr(telemetry, "trip_v_mv", 0)
        trip_i_ma = getattr(telemetry, "trip_i_ma", 0)
        otp_c = getattr(info, "otp_c", 75) if info is not None else 75

        if key == "TEMP":
            if getattr(telemetry, "temp_decic", 0) < 0:
                reason = "NTC 温度传感器读数异常（可能断线或短路，当前原始值无效）。"
                action = "请检查 NTC 探头接线与焊点；传感器恢复正常后系统才能解除保护。"
            else:
                reason = f"当前温度 {temp_c:.1f} °C 已触发过温保护（阈值 {otp_c} °C）。"
                action = f"风扇会保持全速散热；回落至 {otp_c - 5} °C 以下后将自动解除并回到待机（不自动重启输出），低于 {otp_c} °C 也可手动清除。"
        elif key == "VIN":
            if trip_v_mv > 0:
                reason = f"触发瞬间输入电压为 {trip_v_mv / 1000.0:.2f} V，超出安全范围 10.0–31.5 V（当前输入 {vin_v:.2f} V）。"
            elif 10.0 <= vin_v <= 31.5:
                reason = f"输入电压曾瞬间超出安全范围 10.0–31.5 V（当前已回落至 {vin_v:.2f} V）。"
            else:
                reason = f"当前输入电压 {vin_v:.2f} V 超出安全范围（10.0–31.5 V）。"
        elif key == "OVP":
            if trip_v_mv > 0:
                reason = f"触发瞬间输出电压冲高至 {trip_v_mv / 1000.0:.3f} V（设定 {vset_v:.2f} V，当前已关断回落至 {vout_v:.3f} V）。"
            else:
                reason = f"输出电压超过设定保护上限（设定 {vset_v:.2f} V，当前 {vout_v:.2f} V）。"
        elif key == "OUTPUT":
            if trip_i_ma > 0:
                reason = f"触发瞬间输出电流达到 {trip_i_ma / 1000.0:.3f} A（限流设定 {iset_a:.2f} A）。"
            else:
                reason = f"输出过流或超功率（当前限流设定 {iset_a:.2f} A，实测输出 {vout_v:.2f} V）。"
        elif key == "INPUT":
            reason = f"输入过流或超功率（当前输入 {vin_v:.2f} V / {iin_a:.2f} A）。"
        elif key == "LOW":
            if trip_v_mv > 0:
                reason = f"触发瞬间输出电压跌落至 {trip_v_mv / 1000.0:.3f} V（设定 {vset_v:.2f} V）。"
            else:
                reason = f"非限流状态下输出电压持续低于 1.00 V（当前 {vout_v:.2f} V，设定 {vset_v:.2f} V）。"

    return {
        "code": key,
        "lcd_label": spec["lcd_label"],
        "title": spec["title"],
        "severity": spec["severity"],
        "recoverable": spec["recoverable"],
        "auto_recover": spec["auto_recover"],
        "reason": reason,
        "action": action,
    }


def describe_clear_error(resp: str) -> str:
    """Translate `@XP,ERR,...` response from `XP CLEAR` into clear Chinese."""
    text = (resp or "").strip()
    if text.startswith("@XP,ERR,FAULT_ACTIVE,"):
        tag = text.split(",", 3)[3].strip().upper()
        msg = CLEAR_REJECT_REASONS.get(tag)
        if msg:
            return f"暂时无法清除故障：{msg}（{tag}）"
        return f"暂时无法清除故障：{tag}"
    if text == "@XP,ERR,FAULT_ACTIVE":
        return "暂时无法清除故障：触发条件仍未消除。"
    if text == "@XP,ERR,RUNNING":
        return "请先关闭电源输出再清除故障。"
    return f"清除故障被拒绝：{text}"


def get_fault_catalog() -> list[dict[str, Any]]:
    """Return ordered fault code reference list for Studio UI modal."""
    items: list[dict[str, Any]] = []
    for code in _CATALOG_ORDER:
        spec = FAULT_SPECS[code]
        items.append({"code": code, **spec})
    return items
