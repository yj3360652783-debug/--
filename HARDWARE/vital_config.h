#ifndef __VITAL_CONFIG_H
#define __VITAL_CONFIG_H

#include "stm32f4xx.h"

/**
 ******************************************************************************
 * @file    vital_config.h
 * @brief   生命体征监护仪的全局配置开关、阈值与可靠性参数
 *
 * @note 所有"可调参数"集中在这里，改参数不用翻遍源码。
 *       本工程默认使用"软件模拟生理数据源"，不依赖 MAX30102 等真实传感器
 *       即可验证完整链路。真实传感器扩展见 docs/03。
 ******************************************************************************
 */

/* ===================== 功能开关 ===================== */

/* 云端上报默认关闭：需要真实 WiFi 和 IoTDA 凭据，初学阶段先跑通本地闭环 */
#define VITAL_CLOUD_ENABLE          0

/* 显示/采集/告警周期，单位 ms */
#define VITAL_DISPLAY_PERIOD_MS     1000   /* 每 1 秒刷新一次显示 */
#define VITAL_SENSOR_PERIOD_MS      1000   /* 每 1 秒采集一次生理数据（心率 1Hz 是典型值） */
#define VITAL_ADC_PERIOD_MS         1000   /* 每 1 秒采集一次 PA0 扩展模拟量 */
#define VITAL_ALARM_PERIOD_MS       1000   /* 每 1 秒检查一次告警 */
#define VITAL_CLOUD_PERIOD_MS       5000   /* 每 5 秒上报一次云端 */

/* ===================== 告警阈值 ===================== */

/* 心率阈值，单位 bpm */
#define VITAL_HR_HIGH_BPM           120   /* 心率 > 120 触发心动过速告警 */
#define VITAL_HR_LOW_BPM            50    /* 心率 < 50 触发心动过缓告警 */

/* 血氧阈值，单位 % */
#define VITAL_SPO2_LOW_PERCENT      95    /* 血氧 < 95% 触发低血氧告警 */

/* 体温阈值，放大 10 倍存（365 = 36.5℃） */
#define VITAL_TEMP_HIGH_X10         380   /* 体温 ≥ 38.0℃ 触发发热告警 */
#define VITAL_TEMP_LOW_X10          350   /* 体温 ≤ 35.0℃ 触发体温过低告警 */

/* 信号质量阈值：低于此值认为探头接触不良，数据不可信 */
#define VITAL_SIGNAL_QUALITY_MIN    40

/* ===================== 可靠性与容错配置 ===================== */

/* 传感器连续失败达到该次数后判定为离线，触发降级（保留旧值） */
#define VITAL_SENSOR_FAIL_OFFLINE_THRESHOLD   3

/* 传感器读取重试次数：偶发失败先重试，避免一次干扰就报故障 */
#define VITAL_SENSOR_READ_RETRY               2

/* ADC 转换等待 EOC 的循环超时上限：防止 ADC 异常时无限死等 */
#define VITAL_ADC_EOC_TIMEOUT                 100000UL

/* 数据陈旧阈值（ms）：超过该时间未更新数据，触发 DATA_STALE 告警 */
#define VITAL_DATA_STALE_MS                   5000   /* 生理数据 5 秒没更新就报警 */

/* 独立看门狗溢出时间（ms）与喂狗/心跳参数 */
#define VITAL_WATCHDOG_TIMEOUT_MS             3000   /* 看门狗 3 秒没人喂就复位 */
#define VITAL_WATCHDOG_FEED_MS                500    /* 健康任务每 0.5 秒检查一次 */
#define VITAL_TASK_HEARTBEAT_TIMEOUT_MS       5000   /* 某任务 5 秒不报平安就判定卡死 */

/* 生理值合法性范围：解析时做范围校验，异常帧隔离计数，不污染状态 */
#define VITAL_HR_MAX                          250    /* 心率上限，超过视为干扰 */
#define VITAL_HR_MIN                          20     /* 心率下限 */
#define VITAL_SPO2_MAX                        100
#define VITAL_SPO2_MIN                        50
#define VITAL_TEMP_MAX_X10                    450    /* 45.0℃ */
#define VITAL_TEMP_MIN_X10                    250    /* 25.0℃ */

/* ===================== 模拟数据源 ID ===================== */

/*
 * 学习用私有协议 ID，不对应任何真实医疗设备协议。
 * 真实 MAX30102 通过 I2C 读取，整理成这些帧交给解析层即可。
 */
#define VITAL_FRAME_ID_SPO2     0x201   /* 心率 + 血氧 + 信号质量 */
#define VITAL_FRAME_ID_TEMP     0x202   /* 体温 */
#define VITAL_FRAME_ID_STATUS   0x203   /* 设备状态/故障码 */

/* ===================== 模拟源故障注入窗口 ===================== */

/*
 * 每 61 秒中的第 40~45 秒模拟传感器连续失败 6 次：
 *   - 连续 3 次失败后触发 SENSOR_ERROR；
 *   - 停帧 5 秒后触发 DATA_STALE；
 *   - 第 46 秒自动恢复，用于验证告警清除路径。
 * 这不是真实生理规律，只是可重复的可靠性演示脚本。
 */
#define VITAL_SIM_FAIL_CYCLE     61U
#define VITAL_SIM_FAIL_START     40U
#define VITAL_SIM_FAIL_COUNT     6U

/* ===================== 任务栈大小（单位 word，不是 byte） ===================== */

/* sprintf 是栈消耗大户，调用它的任务栈必须留足余量 */
#define VITAL_STACK_SENSOR      768
#define VITAL_STACK_PARSE       512
#define VITAL_STACK_ADC         512
#define VITAL_STACK_ALARM       512
#define VITAL_STACK_DISPLAY     1024
#define VITAL_STACK_CLOUD       768
#define VITAL_STACK_WATCHDOG    512

/* ===================== 诊断模式 ===================== */

/*
 * 1 = 调试模式：不开硬件看门狗、故障钩子停机保现场；
 * 0 = 商业可靠性模式：看门狗 + 故障自动复位（正常交付必须为此值）。
 */
#define VITAL_DIAGNOSTIC_MODE       0

/* ===================== 任务优先级（数值越大优先级越高） ===================== */

#define VITAL_PRIO_SENSOR       3    /* 模拟生命体征采集任务 */
#define VITAL_PRIO_PARSE        3    /* 解析任务，和采集同级 */
#define VITAL_PRIO_ADC          2    /* PA0 扩展模拟量采集 */
#define VITAL_PRIO_ALARM        2    /* 告警任务 */
#define VITAL_PRIO_DISPLAY      1    /* 显示任务，慢点无所谓 */
#define VITAL_PRIO_CLOUD        1    /* 云端任务最低，网络阻塞不影响本地 */
#define VITAL_PRIO_WATCHDOG     4    /* 看门狗监控最高优先级，保命用 */

#endif
