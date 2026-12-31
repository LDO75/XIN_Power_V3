# XIN Power V3

![XIN Power V3](docs/xin_power_v3_hero_banner.jpg)

一款基于 **PY32F403C1DT6 + SC8701** 的开源程控升降压直流可调电源，支持 **2.4–32.0 V / 0.1–8.0 A** 输出、双路 **INA226** 计量、外置模拟恒流环、**W25Q256** 防变砖 Bootloader 与无线/有线 OTA、板载蓝牙双模通信、原生桌面端上位机 **XIN Power V3 Studio 2.0**、云端固件更新以及 **AI MCP 协议**。

> 硬件工程（嘉立创 EDA）已在 **立创开源硬件平台 (OSHWHub)** 同步开源：[https://oshwhub.com/dzdldiyzj/project_kctlkkif](https://oshwhub.com/dzdldiyzj/project_kctlkkif)

---

## 整机外观与系统架构

| 顶视屏幕 UI 特写 | 45° 整机外观 | 底部 3010 风扇底座 |
| :---: | :---: | :---: |
| ![顶视屏幕UI特写](docs/showcase/06_顶视屏幕UI特写.jpg) | ![45度整机立体图](docs/showcase/05_45度整机立体图.jpg) | ![底部3010风扇底座](docs/showcase/07_底部3010风扇底座.jpg) |

![系统架构全景图](docs/xin_power_v3_architecture.jpg)

---

## 核心特性

### 硬件架构
- **主控与功率级**：`PY32F403C1DT6` + `SC8701`（200 kHz 同步四管升降压）
- **采样与恒流**：双路 `INA226`（`0x40` 输入 / `0x45` 输出）+ `INA240A2` + `OPA2388` 模拟恒流环 + 双 `DAC7311`
- **人机交互**：320×240 ST7789 IPS 彩屏 + CST836U 电容触摸 + 蜂鸣器（本地/上位机统一操作反馈）
- **存储与散热**：`W25Q256` SPI Flash（OTA 备份/回滚、用户参数与多点标定表掉电保存）+ 2 线风扇纯直流 0%/100% 滞回温控
- **双通道通信**：`CH340N` USB-C（`USART1`）+ 板载 `VG6328A` 蓝牙模块（`USART2`，`XIN_Power_V3`）

### 固件能力（`v3.7.0`）
- **本地 + 上位机协同控制**：触摸屏与 PC / 蓝牙 / MCP 任意顺序操作实时同步（统一蜂鸣器反馈），互不锁定
- **双层追踪保护与自愈**：
  - 双层追踪 OVP：降压/卸载提供 1.5 s 电容泄放宽限不误报，同时守住低压安全边界（`+1.0 V / 60 ms`、瞬时 `+2.5 V`、`33.5 V / 34.8 V` 硬顶）
  - CC 恒流/带载期间屏蔽 `LOW` 欠压误报、输出反灌防抖（`-1.5 A / 50 ms`）、OPP/VI 防抖、OTP（50–95 °C / 5 °C 滞回恢复）、`10.0–31.5 V` 宽输入
  - 无实体按键下的触摸连续离线 3.5 s 安全兜底、约 3 s 看门狗复位自动回安全 `OFF` 待机（不锁死屏幕）、200 ms 采样容错与 `INA226` 读数冻结自愈复位
- **防变砖 Bootloader + OTA**：32 KiB Bootloader（`0x08000000`，擦写循环补齐 IWDG 喂狗）+ App（`0x08008000`），升级前全片备份至 `W25Q256`，新固件带 2 秒试运行自检与自动回滚

### 上位机与 AI 生态（Studio 2.0）
- **原生独立窗口**：基于 `pywebview`（Windows WebView2）与专属 `XP` 图标，单文件免安装分发（约 13 MB）
- **完整功能收口**：极简主控台（实时 V/I 波形、CSV 记录、本机触摸/MCP 调压时输入框无抢焦点同步）+ 独立「固件更新」页（在线检查/SHA-256/CRC32 校验 + 离线本地刷入）+ 独立「设置」页（连接偏好、风扇温控曲线、OTP `50–95 °C`、INA226/万用表多点标定、MCP 配置、故障速查表），本地 HTTP 服务含 `Origin` 校验防跨站误触
- **智能蓝牙串口识别**：自动从 Windows 注册表解析配对蓝牙设备真实名称，置顶并推荐 `XIN_Power_V3` 与 `CH340`
- **AI / MCP 协议**：内置标准 `MCP 2024-11-05` stdio 服务端，打包后的 `.exe` 支持 `--mcp` 免 Python 直接接入 Antigravity / Claude Desktop / Cursor / Codex

---

## 目录结构

```text
XIN_Power_V3/
├── XIN_Power_V3/        # 主控固件工程（Keil MDK-ARM，链接地址 0x08008000）
├── XIN_Power_V3_BL/     # 32 KiB Bootloader 工程（0x08000000，支持 W25Q256 备份回滚）
├── host/                # 上位机 Studio 2.0、Python SDK、云端 OTA 与 MCP 服务端
│   ├── xinpower/        # client.py / cloud_ota.py / faults.py / ota.py / web_studio.py / mcp_server.py
│   ├── build_release.py # 一键生成云端 OTA 发版清单 (latest.json + versioned .bin)
│   ├── studio_entry.py  # PyInstaller 入口（GUI + --mcp）
│   └── requirements.txt
├── 原理图/              # 控制板 V2 / 功率板 V3 PDF 原理图
├── 外壳3D/              # 3D 打印外壳文件（STEP / STL / 3MF，含 3010 风扇底座）
├── docs/                # 串口协议、OSHWHub 开源说明、精修实物图与示波器 PNG 波形（waveforms/）
└── 纹波测试/            # 环路稳定性与纹波实测原始记录（BMP / CSV）
```

---

## 快速开始

### 1. 使用上位机 Studio 2.0（推荐）
直接从 **GitHub Releases** 下载单文件 `XIN_Power_V3_Studio.exe`，无需安装 Python，Win10/11 双击即可运行。

从源码运行：
```bash
cd host
pip install -r requirements.txt
python -m xinpower.web_studio
```

### 2. 接入 AI（MCP 协议）
在上位机 **设置 → AI / MCP** 中点击「复制配置」，或参考 [host/mcp_config_example.json](host/mcp_config_example.json)：
```json
{
  "mcpServers": {
    "xinpower-v3": {
      "command": "C:\\path\\to\\XIN_Power_V3_Studio.exe",
      "args": ["--mcp"],
      "env": {
        "XINPOWER_PORT": "AUTO",
        "XINPOWER_BAUD": "115200",
        "XINPOWER_AI_MAX_V": "24.0",
        "XINPOWER_AI_MAX_I": "5.0"
      }
    }
  }
}
```

### 3. 编译固件与 Bootloader
使用 **Keil MDK-ARM（ArmClang V6）**：
1. Bootloader：`XIN_Power_V3_BL/MDK-ARM/`（烧录于 `0x08000000`）
2. 主控 App：`XIN_Power_V3/MDK-ARM/XIN_Power.uvprojx`（链接于 `0x08008000`，编译后自动生成 `Objects/XIN_Power.bin`）

生成云端 OTA 发版包：
```bash
python host/build_release.py --notes "版本更新说明"
```
输出文件位于 `release/power-ota/`（含 `latest.json` 与 `XIN_Power_vX.Y.Z.bin`）。

---

## 协议文档

详见 [docs/PROTOCOL.md](docs/PROTOCOL.md)。

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。涉及大功率与升降压开关电源调试，请做好过流与散热防护并注意用电安全。
