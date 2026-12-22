#ifndef __VITAL_TYPES_H
#define __VITAL_TYPES_H

#include "stm32f4xx.h"
#include <stdbool.h>

/**
 ******************************************************************************
 * @file    vital_types.h
 * @brief   生命体征监护仪的数据类型定义
 *
 * @note 本文件只定义"数据长什么样"，不涉及任何采集或显示逻辑。
 *       所有任务通过这些统一的结构打交道，便于以后把模拟数据源换成真实传感器。
 ******************************************************************************
 */

/* ===================== 告警位定义 ===================== */

/* 每个告警占一个 bit，这样一个 uint8_t 就能同时表示多个告警 */
#define VITAL_ALARM_NONE          0x00   /* 无告警：一切正常 */
#define VITAL_ALARM_HR_HIGH       0x01   /* 心率过高 */
#define VITAL_ALARM_HR_LOW        0x02   /* 心率过低 */
#define VITAL_ALARM_SPO2_LOW      0x04   /* 血氧过低 */
#define VITAL_ALARM_TEMP_HIGH     0x08   /* 体温过高（发热） */
#define VITAL_ALARM_TEMP_LOW      0x10   /* 体温过低 */
#define VITAL_ALARM_SENSOR_ERROR  0x20   /* 传感器连续失败，判定离线 */
#define VITAL_ALARM_DATA_STALE    0x40   /* 数据陈旧：长时间没有新数据 */

/**
 * @brief 生命体征采样帧结构
 * @note 模拟数据源（或未来的 MAX30102 驱动）把一帧数据整理成这个结构，
 *       通过队列交给解析任务。真实传感器接入后也用这个结构，上层无需改动。
 */
typedef struct
{
    uint32_t id;             /* 帧 ID：标明这帧装的是什么（心率血氧/体温/状态） */
    uint32_t tick_ms;        /* 这帧的"出生时间"（FreeRTOS 节拍），用来判断数据新不新鲜 */
    uint16_t heart_rate;     /* 心率，单位 bpm（次/分钟） */
    uint8_t  spo2;           /* 血氧饱和度，单位 %，正常 95~100 */
    int16_t  body_temp_x10;  /* 体温，放大 10 倍存（365 = 36.5℃），用 int16 支持负数 */
    uint8_t  perfusion;      /* 灌注指数 PI，反映血流信号强弱，放大 10 倍，越大信号越好 */
    uint8_t  signal_quality; /* 信号质量 0~100，低于阈值说明探头接触不良/运动干扰 */
} VitalSampleFrame_t;

/**
 * @brief 生命体征状态快照
 * @note 全局只有一份，所有任务通过互斥锁读写它的"快照"，
 *       保证任一任务看到的数据是自洽的（不会读到改到一半的值）。
 */
typedef struct
{
    uint32_t timestamp_ms;         /* 最近一次生命体征数据更新的时间（保鲜时间） */
    uint32_t temp_timestamp_ms;    /* 最近一次体温传感器成功读取的时间 */

    uint16_t heart_rate;           /* 心率 bpm */
    uint8_t  spo2;                 /* 血氧 % */
    int16_t  body_temp_x10;        /* 体温（×10，365=36.5℃） */
    uint8_t  perfusion;            /* 灌注指数 ×10 */
    uint8_t  signal_quality;       /* 信号质量 0~100 */

    uint16_t adc_raw;              /* PA0 ADC 原始值，预留给扩展模拟量 */

    uint8_t  fault_code;           /* 设备自检故障码，0=正常 */
    uint8_t  alarm_mask;           /* 当前告警位图（多个告警位或在一起） */

    uint32_t frame_count;          /* 累计解析成功的帧数：持续增加说明数据链路活着 */
    uint32_t frame_error_count;    /* 累计异常帧数（非法值/超范围） */
    uint32_t sensor_error_count;   /* 累计传感器读取失败次数 */

    /* ===== 可靠性字段：失败降级与数据新鲜度判断用 ===== */
    uint32_t sensor_timestamp_ms;      /* 最近一次传感器成功读取的时间戳 */
    uint8_t  sensor_consecutive_fail;  /* 传感器连续失败次数（成功即清零） */
    bool     sensor_offline;           /* 连续失败超阈值后标记为离线 */
} VitalData_t;

/**
 * @brief 告警日志记录项
 */
typedef struct
{
    uint32_t tick_ms;      /* 告警发生时的时间戳 */
    uint8_t  alarm_mask;   /* 当时的告警位图 */
} VitalAlarmLog_t;

#endif
