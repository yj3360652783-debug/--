# 便携式生命体征监护仪（健康监测原型）

> 面向高可靠嵌入式工程实践的学习工程。基于 STM32F407 + FreeRTOS，实现“模拟生理数据 → 队列流转 → 帧解析 → 状态快照 → 告警判断 → 串口仪表盘 → 可选云端上报”的完整链路，并按产品化标准补齐稳定性、容错、故障自恢复与可追溯能力。

---

## 0. 项目定位与能力边界

### 工程能力

- **完整实时数据链路**：FreeRTOS 多任务、队列缓冲、互斥锁保护共享状态、优先级调度；
- **生命体征数据建模**：心率、血氧、体温、灌注指数、信号质量、告警位图、环形日志、数据新鲜度检测；
- **高可靠设计**：范围校验、异常帧隔离、传感器失败降级、ADC 超时保护、IWDG + 心跳健康监控自恢复；
- **可观测可维护**：版本集中管理、启动自检、队列拥塞计数、传感器健康输出、一键构建校验、完整交付文档；
- **可选云端能力**：配置 WiFi 与 IoTDA 占位凭据后可启用 MQTT 属性上报，默认关闭。

### 事实边界（工程诚信）

- 默认数据源是**软件模拟生理数据**，不依赖 MAX30102 等真实传感器；
- 本项目是**健康监测学习原型 / 生命体征监测学习项目**，不是医疗器械，不具备诊断、治疗或临床决策用途；
- 尚未进行医疗标定、临床验证、注册认证、可靠性预计或量产导入；
- 板级长期拷机（72h）、真实传感器断线注入与 EMC 测试为后续验证项；
- 云端默认关闭，`mqtt.h` 中全部为占位符，不含真实设备密钥。

> 可以写“商业级高可靠嵌入式工程”“高稳定性健康监测原型”；不要写“医疗级”“医疗器械”“临床验证”“量产认证”。

简历表述（完整版见 `docs/07-简历项目条目.md`）：

```text
基于 STM32/FreeRTOS 开发便携式生命体征监护仪健康监测原型，实现模拟生理数据采集、
队列传输、帧解析、生命体征状态管理、阈值告警与数据上报；按产品化标准补齐传感器容错、
数据新鲜度检测与看门狗自恢复机制，具备高稳定性与可维护性。
```

---

## 1. 默认运行链路

```text
VitalSim_Task
  生成模拟心率/血氧/体温帧
      ↓
FreeRTOS Queue
  缓存生命体征采样帧
      ↓
VitalParse_Task
  按帧 ID 解析并做范围校验
      ↓
VitalData
  状态快照 + 互斥锁保护
      ↓
Alarm_Task
  阈值判断 + 告警环形日志
      ↓
Display_Task
  USART1 串口仪表盘
      ↓
Cloud_Task（默认关闭）
  可选 MQTT 上报
```

辅助链路：`AuxAdc_Task` 周期读取 PA0 扩展模拟量，带 EOC 超时保护，不参与生命体征判定。

健康监控：`Watchdog_MonitorTask` 检查 5 个关键任务心跳，全部正常才喂 IWDG。

---

## 2. 硬件环境

| 模块 | 配置 |
|---|---|
| MCU | STM32F407ZET6 |
| 调试串口 | USART1，PA9/PA10，115200bps |
| ESP8266 | USART3，PB10/PB11，115200bps，默认不使用 |
| ADC | PA0，扩展模拟量输入（非生命体征通道） |
| 生命体征传感器 | 默认软件模拟，不接真实硬件 |

### 串口接线

```text
STM32 PA9  (USART1_TX) → USB-TTL RX
STM32 PA10 (USART1_RX) → USB-TTL TX
STM32 GND               → USB-TTL GND
```

串口参数：

```text
Baud rate: 115200
Data bits: 8
Stop bits: 1
Parity: None
```

---

## 3. 工程目录

```text
16-便携式生命体征监护仪_学习工程/
├── USER/
│   ├── main.c                  # 多任务主程序、钩子、可选 MQTT 路径
│   ├── pro.uvprojx             # Keil MDK 工程
│   ├── FreeRTOSConfig.h        # RTOS 配置（抢占、堆、栈溢出、malloc 钩子）
│   └── stm32f4xx_it.c          # 中断服务函数
├── HARDWARE/
│   ├── adc.c / adc.h           # PA0 ADC 驱动
│   ├── uart.c / uart.h         # USART 驱动
│   ├── delay.c / delay.h       # 延时
│   ├── mqtt.h                  # MQTT 凭据与 Topic 占位符
│   ├── vital_config.h          # 功能开关、阈值、可靠性参数、任务栈/优先级
│   ├── vital_types.h           # 采样帧、状态快照、告警位、日志结构
│   ├── vital_data.c/.h         # 帧解析、状态快照、告警判断、传感器健康
│   ├── vital_sim.c/.h          # 软件模拟数据源与故障注入
│   ├── watchdog.c/.h           # 软件心跳 + IWDG 健康监控
│   └── version.h               # 固件版本与构建日期
├── docs/
│   ├── 01-系统架构.md
│   ├── 02-学习路线.md
│   ├── 03-真实传感器扩展说明.md
│   ├── 04-简历写法.md
│   ├── 05-工程化交付说明.md
│   ├── 06-稳定性与容错设计.md
│   └── 07-简历项目条目.md
├── tools/verify_build.ps1      # 一键构建校验脚本
├── CHANGELOG.md
├── .gitignore
└── README.md
```

> 注：`HARDWARE/` 中从模板复制来的 `vehicle_*`、`can_sim.*`、`DHT11.*`、`mqtt.c` 均**不参与 Keil 构建**（见第 9 节发布前清理清单），上传公开仓库前建议删除，避免混淆。

---

## 4. 构建与验证

环境：Keil MDK（ARMCC V5）、Device Pack `Keil.STM32F4xx_DFP.2.15.0`、FreeRTOS V9.0.0。

打开 `USER/pro.uvprojx` 直接编译，或使用脚本复现交付验证：

```powershell
Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass -Force; & ".\tools\verify_build.ps1"; "SCRIPT_EXITCODE=$LASTEXITCODE"
```

通过标准：

```text
UV4 exit code: 0
Keil summary: 0 Error(s), 0 Warning(s)
AXF exists: True
HEX exists: True
BUILD VERIFY: PASS
SCRIPT_EXITCODE=0
```

HEX 版本串校验：`HAS_VITAL_NAME=True`、`HAS_V100=True`。

---

## 5. 启动输出示例

```text
Vital Monitor Booting...
FIRMWARE: Vital Monitor v1.0.0 (build 2026-12-19)
CONFIG: CLOUD=OFF, SENSOR=1000ms, DISPLAY=1000ms, ALARM=1000ms
BOOT CHECK: heap free=xxxxx bytes, diag=OFF
Vital Monitor Started

============ VITAL MONITOR ============
HR= 72 bpm   SPO2= 98 %   TEMP=36.5 C
PI=45   SIGNAL= 90   ADC=   0   ALARM=NONE
FRAMES=2   FRAME_ERR=0   QFULL=0   SENSOR_ERR=0   TICK=1000
SENSOR_HEALTH: fail=0, offline=NO, last_ok=0
LAST_ALARM: tick=0, mask=0x01
```

`FRAMES` 持续增长说明数据链路活着；`QFULL` 增长说明消费者处理不过来；`SENSOR_ERR` 与 `offline=YES` 说明传感器读取连续失败。

---

## 6. 可靠性与故障注入

本工程内置可重复的可靠性演示窗口，便于验证“失败—降级—恢复”闭环：

- 每 61 秒中的第 40~45 秒，模拟传感器连续失败 6 次，期间不产帧；
- 连续 3 次失败后触发 `SENSOR_ERROR`；
- 停帧超过 5 秒后触发 `DATA_STALE`；
- 第 46 秒自动恢复，串口打印 `ALARM: cleared`。

其他可靠性机制：

- 非法帧只计数不污染状态；
- 传感器失败保留旧值，避免界面跳变；
- 解析任务带 1s 超时等待，无论有无帧都上报心跳；
- ADC 等待 EOC 有超时上限，绝不无限死等；
- 关键任务创建失败即停机，不进入半初始化状态；
- IWDG 只在所有关键任务心跳新鲜时喂狗，否则自动复位；
- 栈溢出与堆分配失败钩子将隐蔽故障转化为可观测事件；
- `VITAL_DIAGNOSTIC_MODE=1` 可关闭看门狗与自动复位，保留现场。

详见 `docs/06-稳定性与容错设计.md`。

---

## 7. 云端上报（默认关闭）

`HARDWARE/vital_config.h` 中 `VITAL_CLOUD_ENABLE` 默认为 `0`。开启前需要在 `HARDWARE/mqtt.h` 中替换：

```text
YOUR_WIFI_SSID
YOUR_WIFI_PASSWORD
YOUR_IOTDA_SERVER
YOUR_DEVICE_ID
YOUR_DEVICE_SECRET
```

这些值当前均为占位符。不要将真实凭据提交到公开仓库。

---

## 8. 后续可扩展方向

1. 用真实 MAX30102 + 温度传感器替换 `vital_sim.c`；
2. 增加信号质量差/运动伪影的过滤与置信度输出；
3. 增加板级 72h 拷机与断线注入记录；
4. 增加上位机曲线与 CSV 回放（当前工程未集成）；
5. 做医疗合规设计前，必须补齐法规、标定、临床与质量管理流程。

详见 `docs/03-真实传感器扩展说明.md` 与 `docs/05-工程化交付说明.md`。

---

## 9. 发布到 GitHub 前检查清单

- [x] `.gitignore` 已忽略 `OBJ/`、`LIST/`、`build_log.txt` 与 `*.axf / *.hex`，不会上传编译产物；
- [x] 已删除模板遗留且未参与编译的文件：`HARDWARE/DHT11.c/.h`、`HARDWARE/can_sim.c/.h`、`HARDWARE/mqtt.c`、`HARDWARE/vehicle_config.h`、`HARDWARE/vehicle_data.c/.h`、`HARDWARE/vehicle_types.h`；保留 `HARDWARE/mqtt.h`（`main.c` 使用其占位符与字节宏）；
- [ ] 确认 `HARDWARE/mqtt.h` 与 `USER/main.c` 中仍为占位符，无任何真实 WiFi 密码、设备密钥或手机号；
- [ ] 首次打开若提示缺失 Device Pack，安装 `Keil.STM32F4xx_DFP.2.15.0`；
- [ ] 建议补充运行截图、串口日志与故障注入窗口记录到 `docs/`，便于复现。

---

## 10. License

MIT License. See `LICENSE`.
