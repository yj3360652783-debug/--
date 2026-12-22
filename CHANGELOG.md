# 变更记录

本工程按语义化版本管理：`MAJOR.MINOR.PATCH`。

- `MAJOR`：不兼容的数据模型或接口变更；
- `MINOR`：向后兼容的新功能；
- `PATCH`：缺陷修复、文档修正与构建脚本调整。

> 本工程由车载监控模板派生，模板历史版本不属于本工程变更记录，故从 `v1.0.0` 开始。

---

## [v1.0.0] - 2026-12-19

### Added（生命监护仪工程建立）

- 新建 `16-便携式生命体征监护仪_学习工程`，从模板复制基础驱动与 FreeRTOS 配置，清理旧编译产物；
- 新增 `HARDWARE/vital_types.h`：采样帧 `VitalSampleFrame_t`、状态快照 `VitalData_t`、告警位图、告警日志结构；
- 新增 `HARDWARE/vital_config.h`：功能开关、告警阈值、可靠性参数、任务栈与优先级、模拟故障注入窗口；
- 新增 `HARDWARE/vital_data.c/.h`：按帧 ID 分派解析、范围校验、异常帧隔离、状态快照、告警判断与环形日志、传感器健康输出；
- 新增 `HARDWARE/vital_sim.c/.h`：软件模拟心率/血氧/体温数据源，非阻塞队列投递，队列满计数，周期性故障注入；
- 改造 `HARDWARE/watchdog.c/.h`：心跳位改为生命体征任务语义，监控 VSIM / VPARSE / ALARM / DISPLAY / AUXADC 五个关键任务；
- 重写 `USER/main.c`：建立模拟源、解析、ADC、告警、显示、看门狗监控任务链，可选云端任务，故障钩子与启动自检；
- 更新 `HARDWARE/version.h`：固件名 `Vital Monitor`，版本 `v1.0.0`；
- 更新 `USER/pro.uvprojx`：编译清单切换到 `vital_data.c` / `vital_sim.c`，移除旧车载源码与 DHT11；
- 补齐 README、CHANGELOG 与 7 篇工程文档，明确健康监测原型与医疗器械边界。

### Changed（可靠性设计）

- 传感器在线/离线状态只由 `VitalData_ReportSensorResult()` 决定，解析到旧帧不再抵消读取失败；
- 模拟源失败窗口内停止产帧并上报失败，使 `SENSOR_ERROR` 与 `DATA_STALE` 可重复观察；
- 告警日志读写纳入同一互斥锁保护，避免日志环形缓冲被并发访问；
- 关键任务创建失败立即停机，IWDG 在所有关键任务创建完成后才启动，避免半初始化假运行；
- 云端任务改为非关键路径，默认不创建，网络阻塞不影响本地监护链路；
- 解析任务保留 1s 超时等待与无条件心跳上报，区分“任务卡死”和“暂无数据”。

### Verification

- Keil UV4 命令行编译校验：`0 Error(s), 0 Warning(s)`；
- `OBJ/pro.axf` 与 `OBJ/pro.hex` 均生成；
- 构建脚本退出码 `0`，`BUILD VERIFY: PASS`；
- 板级长期拷机（72h）、真实传感器断线注入、云端真实网络验证与医疗合规认证尚未执行。
