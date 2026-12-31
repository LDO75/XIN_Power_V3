# XIN Power V3 串口通信协议参考

物理接口：`USART1`（USB-C `CH340N`）与 `USART2`（板载 `VG6328A` 蓝牙），默认 `115200 8N1`，每条命令以 `\n` 结尾。

## 1. 统一控制协议（`XP`）

| 命令 | 说明 | 返回示例 |
|---|---|---|
| `XP INFO` | 查询固件版本、量程、BL 状态、风扇/OTP 阈值、上次复位原因 | `@XP,INFO,ver=3.6.13,hw=PY32F403_V3,proto=1,...` |
| `XP STAT` | 查询实时遥测与故障快照（`trip_v`/`trip_i`） | `@XP,STAT,out=0,mode=OFF,src=NONE,vset=5000,...` |
| `XP SET <mv> <ma>` | 设置目标电压（2400–32000 mV）与限流（100–8000 mA） | `@XP,OK,SET,5000,2000` |
| `XP OUT <0\|1>` | 关闭 / 开启电源输出（带蜂鸣器反馈） | `@XP,OK,OUT,1` |
| `XP CLEAR` | 清除可恢复故障回到待机 | `@XP,OK,CLEAR` 或 `@XP,ERR,FAULT_ACTIVE,<reason>` |
| `XP OTP <c>` | 设置过温保护阈值（50–95 °C） | `@XP,OK,OTP,75` |
| `XP WDT <ms>` | 设置远程看门狗（`0` 关闭，或 `500–60000` ms） | `@XP,OK,WDT,3000` |
| `XP STREAM <ms>` | 定时推送遥测（`0` 关闭，或 `40–5000` ms） | `@XP,OK,STREAM,100` |
| `XP LEGACY <0\|1>` | 关闭 / 开启旧版 `V310` 周期日志 | `@XP,OK,LEGACY,0` |
| `XP PING` | 刷新远程看门狗心跳 | `@XP,OK,PONG` |

## 2. 温控风扇（`FAN`）

支持 2 线风扇纯直流 0%/100% 滞回控制（起转/停转阈值掉电保存）：
- 查询状态、设置起转/停转温度、手动开关与恢复自动（详见 [`host/xinpower/client.py`](../host/xinpower/client.py)）。

## 3. 电压标定（`CAL`）

- 支持内部 `INA226` 全自动标定与外接万用表逐点标定。
- 命令：`CAL INFO` / `CAL DUMP` / `CAL MEAS` / `CAL HOLD <0|1>` / `CAL VADC <gain> <off>` / `CAL VPT <idx> <mv> <dac>` / `CAL VCOMMIT <src> <n>` / `CAL RESET`。

## 4. 在线升级（`OTA`）

- 命令：`OTA INFO` / `OTA BEGIN <len> <crc32> <ver>` / `OTA DATA <off> <hex> <crc>` / `OTA END` / `OTA APPLY` / `OTA ABORT`。
- 完整流程：分包写入 `W25Q256` → 整包 CRC32 校验 → 重启至 32 KiB Bootloader 备份与烧写 → 新固件 2 s 自检确认或自动回滚。

## 5. 板载蓝牙 AT 桥接（`BT`）

仅待机状态下允许：
- `BT AT <cmd>`：透传 AT 指令至板载 `VG6328A`（如 `AT+ENAT`、`AT+SPNAXIN_Power_V3`、`AT+REST`）
- `BT BAUD <rate>`：临时切换 `USART2` 波特率（9600–115200）

## 6. MCP 工具清单

| 工具名 | 功能 |
|---|---|
| `xinpower_list_ports` | 列出串口（自动识别蓝牙真实设备名并置顶推荐） |
| `xinpower_get_info` | 查询设备信息与 AI 安全上限 |
| `xinpower_get_status` | 读取实时遥测与中文故障详情 |
| `xinpower_set_target` | 设定目标电压与限流 |
| `xinpower_set_output` | 开关电源输出 |
| `xinpower_clear_fault` | 清除故障 |
| `xinpower_set_fan` | 设置风扇温控或手动测试 |
