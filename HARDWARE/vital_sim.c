/**
 ******************************************************************************
 * @file    vital_sim.c
 * @brief   软件模拟生命体征数据源
 *
 * @note 为什么用模拟源：
 *   1. 没有 MAX30102 等传感器也能验证完整数据链路；
 *   2. 可以主动注入"偶发读取失败"，用来验证失败降级与恢复逻辑；
 *   3. 以后接真实传感器只需替换本文件的数据来源，上层架构不动。
 *
 *   模拟数据规律：心率 60~115 bpm、血氧 95~100%、体温 36.0~37.8℃
 *   循环变化；每 61 秒中有一段连续失败窗口，用来观察离线与数据陈旧告警。
 ******************************************************************************
 */

#include "stm32f4xx.h"
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#include "vital_config.h"
#include "vital_types.h"
#include "vital_sim.h"
#include "vital_data.h"
#include "watchdog.h"

/* ===================== 内部静态变量 ===================== */

static QueueHandle_t s_vitalQueue = NULL;            /* 队列句柄：靠它放帧、取帧 */
static volatile uint32_t s_queueFullCount = 0;       /* 小本本：记录"队列满了没送进去"的次数 */

#define VITAL_SIM_QUEUE_LENGTH  16                   /* 队列最多缓存 16 帧 */

/* ===================== 工具函数 ===================== */

/**
 * @brief 向队列投递一帧，非阻塞；满了就记账，绝不原地等待
 */
static void VitalQueueSend(const VitalSampleFrame_t *frame)
{
    if (s_vitalQueue == NULL || frame == NULL) return;

    if (xQueueSend(s_vitalQueue, frame, 0) != pdPASS)  /* 参数 0 = 队列满立刻返回 */
    {
        s_queueFullCount++;
    }
}

/**
 * @brief 判断当前相位是否处于模拟传感器失败窗口
 * @note 失败窗口内不产帧，只上报失败；用于验证 SENSOR_ERROR + DATA_STALE 链路
 */
static bool SimSensorFailed(uint32_t phase)
{
    uint32_t pos = phase % VITAL_SIM_FAIL_CYCLE;
    return (pos >= VITAL_SIM_FAIL_START) &&
           (pos < (VITAL_SIM_FAIL_START + VITAL_SIM_FAIL_COUNT));
}

/**
 * @brief 根据相位模拟心率（60~115 bpm 循环）
 */
static uint16_t SimHeartRate(uint32_t phase)
{
    return (uint16_t)(60U + (phase % 56U));
}

/**
 * @brief 根据相位模拟血氧（95~100% 循环）
 */
static uint8_t SimSpo2(uint32_t phase)
{
    return (uint8_t)(95U + ((phase / 7U) % 6U));
}

/**
 * @brief 根据相位模拟体温（36.0~37.8℃，放大 10 倍存）
 */
static int16_t SimTempX10(uint32_t phase)
{
    return (int16_t)(360 + ((phase / 5U) % 19U));
}

/**
 * @brief 模拟信号质量（60~95，偶尔掉到阈值以下模拟接触不良）
 */
static uint8_t SimSignalQuality(uint32_t phase)
{
    if ((phase % 37U) == 0) return 20;   /* 周期性模拟一次接触不良 */
    return (uint8_t)(60U + (phase % 36U));
}

/* ===================== 对外接口实现 ===================== */

bool VitalSim_CreateQueue(void)
{
    s_vitalQueue = xQueueCreate(VITAL_SIM_QUEUE_LENGTH, sizeof(VitalSampleFrame_t));
    s_queueFullCount = 0;
    return (s_vitalQueue != NULL);
}

void *VitalSim_GetQueueHandle(void)
{
    return (void *)s_vitalQueue;
}

uint32_t VitalSim_GetQueueFullCount(void)
{
    return s_queueFullCount;
}

void VitalSim_Task(void *arg)
{
    VitalSampleFrame_t frame;
    TickType_t period = pdMS_TO_TICKS(VITAL_SENSOR_PERIOD_MS);
    TickType_t lastWake = xTaskGetTickCount();
    uint32_t phase = 0;
    bool sensor_ok = false;

    (void)arg;

    /* 防御性检查：周期配置不能为 0，否则除法没有意义 */
    if (period == 0) period = 1;

    while (1)
    {
        phase = xTaskGetTickCount() / period;          /* 用节拍算"第几轮" */
        sensor_ok = !SimSensorFailed(phase);           /* 失败窗口内只读失败，不产帧 */

        memset(&frame, 0, sizeof(VitalSampleFrame_t));  /* 擦干净临时盒子 */
        frame.tick_ms = xTaskGetTickCount();            /* 盖时间戳 */

        if (sensor_ok)
        {
            /* 帧 1：心率 + 血氧 + 信号质量 */
            frame.id = VITAL_FRAME_ID_SPO2;   /* 贴标签：这是心率血氧帧 */
            frame.heart_rate = SimHeartRate(phase);
            frame.spo2 = SimSpo2(phase);
            frame.signal_quality = SimSignalQuality(phase);
            frame.perfusion = (uint8_t)(30U + (phase % 40U));  /* 灌注指数模拟 */
            VitalQueueSend(&frame);

            /* 帧 2：体温 */
            memset(&frame, 0, sizeof(VitalSampleFrame_t));
            frame.id = VITAL_FRAME_ID_TEMP;   /* 贴标签：这是体温帧 */
            frame.tick_ms = xTaskGetTickCount();
            frame.body_temp_x10 = SimTempX10(phase);
            VitalQueueSend(&frame);
        }

        /*
         * 传感器健康只在这里上报：
         * 解析任务收到旧帧也不能抵消失败，避免"明明读失败却显示在线"。
         */
        VitalData_ReportSensorResult(sensor_ok);

        Watchdog_Beat(WD_BIT_VITAL_SIM);              /* 心跳签到 */

        vTaskDelayUntil(&lastWake, period);            /* 按固定节拍运行，不累积漂移 */
    }
}
