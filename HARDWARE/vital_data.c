/**
 ******************************************************************************
 * @file    vital_data.c
 * @brief   生命体征数据模型、采样帧解析、告警判断实现
 *
 * @note 可靠性要点：
 *   1. 所有共享状态只通过同一把互斥锁读写，快照自洽；
 *   2. 生理值做范围校验，异常帧只计数不污染状态；
 *   3. 传感器失败保留旧值、累计失败、超阈值降级离线，成功才恢复；
 *   4. 数据新鲜度检查：超时未更新触发 DATA_STALE，避免显示"假正常"。
 ******************************************************************************
 */

#include "stm32f4xx.h"
#include <stdio.h>
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#include "vital_config.h"
#include "vital_types.h"
#include "vital_data.h"

/* ===================== 内部静态变量 ===================== */

static VitalData_t s_vital = {0};                 /* 全局唯一的状态档案本 */
static SemaphoreHandle_t s_dataMutex = NULL;      /* 保护档案本的门禁卡（互斥锁） */

static VitalAlarmLog_t s_alarmLog[VITAL_ALARM_LOG_SIZE];  /* 告警环形日志本 */
static uint8_t s_alarmLogWrite = 0;                       /* 日志本写指针 */
static uint8_t s_alarmLogCount = 0;                       /* 已记录的日志条数 */

/* ===================== 小工具函数 ===================== */

/**
 * @brief 安全拼接告警字符串（用 | 分隔多个告警名）
 */
static void AlarmStringAppend(char *buf, uint16_t buf_size, const char *text)
{
    uint16_t used = 0;
    uint16_t i = 0;

    if (buf == NULL || text == NULL || buf_size == 0) return;

    while (used < buf_size && buf[used] != '\0') used++;   /* 找到字符串末尾 */
    if (used > 0 && used < buf_size - 1) buf[used++] = '|'; /* 不是第一个就加分隔符 */
    while (text[i] != '\0' && used < buf_size - 1) buf[used++] = text[i++]; /* 逐字拷贝 */
    buf[used] = '\0';                                       /* 补结尾符 */
}

/**
 * @brief 记录一条告警变化日志（环形缓冲，写满就覆盖最旧的）
 * @note 调用者必须已经持有 s_dataMutex
 */
static void AlarmLogPush(uint8_t alarm_mask)
{
    s_alarmLog[s_alarmLogWrite].tick_ms = xTaskGetTickCount();
    s_alarmLog[s_alarmLogWrite].alarm_mask = alarm_mask;

    s_alarmLogWrite++;
    if (s_alarmLogWrite >= VITAL_ALARM_LOG_SIZE) s_alarmLogWrite = 0;  /* 绕回开头 */
    if (s_alarmLogCount < VITAL_ALARM_LOG_SIZE) s_alarmLogCount++;     /* 条数封顶 */
}

/* ===================== 对外接口实现 ===================== */

bool VitalData_Init(void)
{
    memset(&s_vital, 0, sizeof(VitalData_t));
    memset(s_alarmLog, 0, sizeof(s_alarmLog));
    s_alarmLogWrite = 0;
    s_alarmLogCount = 0;

    /* 合理默认值：避免未接传感器时界面全是 0 */
    s_vital.heart_rate = 72;         /* 成人静息心率典型值 */
    s_vital.spo2 = 98;               /* 正常血氧 */
    s_vital.body_temp_x10 = 365;     /* 36.5℃ */
    s_vital.perfusion = 45;          /* 灌注指数 ×10 */
    s_vital.signal_quality = 90;     /* 信号质量 */

    /* 用当前 tick 初始化时间戳，避免上电瞬间被误判"数据陈旧" */
    s_vital.timestamp_ms = xTaskGetTickCount();
    s_vital.temp_timestamp_ms = xTaskGetTickCount();
    s_vital.sensor_timestamp_ms = xTaskGetTickCount();
    s_vital.sensor_consecutive_fail = 0;
    s_vital.sensor_offline = false;

    s_dataMutex = xSemaphoreCreateMutex();
    return (s_dataMutex != NULL);
}

void VitalData_UpdateFromFrame(const VitalSampleFrame_t *frame)
{
    bool valid = false;

    if (frame == NULL || s_dataMutex == NULL) return;

    /* 上锁：take 到 give 之间只有我一个任务能改档案本 */
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return;

    /* 按帧 ID 分派：不同帧装的数据含义不同，先看清标签再决定怎么解析 */
    switch (frame->id)
    {
        case VITAL_FRAME_ID_SPO2:
            /* 心率血氧帧：逐字段范围校验，任一字段非法则整帧丢弃 */
            if (frame->heart_rate >= VITAL_HR_MIN && frame->heart_rate <= VITAL_HR_MAX &&
                frame->spo2 >= VITAL_SPO2_MIN && frame->spo2 <= VITAL_SPO2_MAX)
            {
                s_vital.heart_rate = frame->heart_rate;
                s_vital.spo2 = frame->spo2;
                s_vital.perfusion = frame->perfusion;
                s_vital.signal_quality = frame->signal_quality;
                s_vital.timestamp_ms = frame->tick_ms;   /* 刷新保鲜时间 */
                valid = true;
            }
            break;

        case VITAL_FRAME_ID_TEMP:
            /* 体温帧：单独校验体温范围，避免空字段污染心率 */
            if (frame->body_temp_x10 >= VITAL_TEMP_MIN_X10 &&
                frame->body_temp_x10 <= VITAL_TEMP_MAX_X10)
            {
                s_vital.body_temp_x10 = frame->body_temp_x10;
                s_vital.temp_timestamp_ms = frame->tick_ms;
                valid = true;
            }
            break;

        case VITAL_FRAME_ID_STATUS:
            /* 状态帧：只更新故障码，不碰生理值和保鲜时间 */
            s_vital.fault_code = (uint8_t)(frame->signal_quality & 0xFFU);
            valid = true;
            break;

        default:
            /* 未知 ID：不更新状态，只记账（异常报文不污染数据） */
            break;
    }

    if (valid)
    {
        s_vital.frame_count++;
    }
    else
    {
        s_vital.frame_error_count++;  /* 异常帧只记账，绝不写进状态 */
    }

    /*
     * 注意：这里不再因为"解析到有效帧"就清除传感器失败计数。
     * 传感器在线/离线只由 VitalData_ReportSensorResult() 决定，
     * 否则队列里残留的旧帧会把刚刚发生的读取失败悄悄抵消。
     */
    xSemaphoreGive(s_dataMutex);   /* 还钥匙 */
}

void VitalData_UpdateTemp(int16_t temp_x10, bool valid)
{
    if (s_dataMutex == NULL) return;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return;

    if (valid &&
        temp_x10 >= VITAL_TEMP_MIN_X10 &&
        temp_x10 <= VITAL_TEMP_MAX_X10)
    {
        s_vital.body_temp_x10 = temp_x10;
        s_vital.temp_timestamp_ms = xTaskGetTickCount();
    }
    /* 失败或超范围时保留旧体温值，避免界面跳变 */

    xSemaphoreGive(s_dataMutex);
}

void VitalData_UpdateAdcRaw(uint16_t adc_raw)
{
    if (s_dataMutex == NULL) return;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return;
    s_vital.adc_raw = adc_raw;
    xSemaphoreGive(s_dataMutex);
}

/**
 * @brief 更新传感器读取结果（成功/失败）
 * @note 这是模拟器在读取失败时调用的降级入口，真实传感器驱动也可复用。
 *       只有这里能清除连续失败计数，保证失败状态不会被旧帧掩盖。
 */
void VitalData_ReportSensorResult(bool success)
{
    if (s_dataMutex == NULL) return;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return;

    if (success)
    {
        s_vital.sensor_consecutive_fail = 0;
        s_vital.sensor_offline = false;
        s_vital.sensor_timestamp_ms = xTaskGetTickCount();
    }
    else
    {
        s_vital.sensor_error_count++;
        if (s_vital.sensor_consecutive_fail < 0xFF) s_vital.sensor_consecutive_fail++;
        if (s_vital.sensor_consecutive_fail >= VITAL_SENSOR_FAIL_OFFLINE_THRESHOLD)
            s_vital.sensor_offline = true;   /* 连续失败超阈值，判定离线降级 */
    }

    xSemaphoreGive(s_dataMutex);
}

void VitalData_GetSnapshot(VitalData_t *snapshot)
{
    if (snapshot == NULL || s_dataMutex == NULL) return;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return;
    memcpy(snapshot, &s_vital, sizeof(VitalData_t));  /* 整本拷贝，读时不被改乱 */
    xSemaphoreGive(s_dataMutex);
}

uint8_t VitalData_CheckAlarms(void)
{
    uint8_t alarm = VITAL_ALARM_NONE;
    uint8_t old_alarm = VITAL_ALARM_NONE;

    if (s_dataMutex == NULL) return VITAL_ALARM_NONE;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return VITAL_ALARM_NONE;

    old_alarm = s_vital.alarm_mask;

    /* 逐条阈值判断：|= 只点亮对应 bit，不影响其他告警位 */
    if (s_vital.heart_rate > VITAL_HR_HIGH_BPM)   alarm |= VITAL_ALARM_HR_HIGH;
    if (s_vital.heart_rate < VITAL_HR_LOW_BPM)    alarm |= VITAL_ALARM_HR_LOW;
    if (s_vital.spo2 < VITAL_SPO2_LOW_PERCENT)    alarm |= VITAL_ALARM_SPO2_LOW;
    if (s_vital.body_temp_x10 >= VITAL_TEMP_HIGH_X10) alarm |= VITAL_ALARM_TEMP_HIGH;
    if (s_vital.body_temp_x10 <= VITAL_TEMP_LOW_X10)  alarm |= VITAL_ALARM_TEMP_LOW;
    if (s_vital.sensor_offline)                   alarm |= VITAL_ALARM_SENSOR_ERROR;

    /* 数据新鲜度：生理数据或体温长时间没更新，说明数据源可能卡死/断线 */
    {
        uint32_t now = xTaskGetTickCount();
        TickType_t stale_ticks = pdMS_TO_TICKS(VITAL_DATA_STALE_MS);
        if ((now - s_vital.timestamp_ms) > stale_ticks)
            alarm |= VITAL_ALARM_DATA_STALE;
        if ((now - s_vital.temp_timestamp_ms) > stale_ticks)
            alarm |= VITAL_ALARM_DATA_STALE;
    }

    s_vital.alarm_mask = alarm;
    if (alarm != old_alarm) AlarmLogPush(alarm);   /* 只在状态变化时记日志，避免刷屏 */

    xSemaphoreGive(s_dataMutex);
    return alarm;
}

void VitalData_AlarmToString(uint8_t alarm_mask, char *buf, uint16_t buf_size)
{
    if (buf == NULL || buf_size == 0) return;
    buf[0] = '\0';

    if (alarm_mask == VITAL_ALARM_NONE)
    {
        strncpy(buf, "NONE", buf_size - 1);
        buf[buf_size - 1] = '\0';
        return;
    }
    if (alarm_mask & VITAL_ALARM_HR_HIGH)      AlarmStringAppend(buf, buf_size, "HR_HIGH");
    if (alarm_mask & VITAL_ALARM_HR_LOW)       AlarmStringAppend(buf, buf_size, "HR_LOW");
    if (alarm_mask & VITAL_ALARM_SPO2_LOW)     AlarmStringAppend(buf, buf_size, "SPO2_LOW");
    if (alarm_mask & VITAL_ALARM_TEMP_HIGH)    AlarmStringAppend(buf, buf_size, "TEMP_HIGH");
    if (alarm_mask & VITAL_ALARM_TEMP_LOW)     AlarmStringAppend(buf, buf_size, "TEMP_LOW");
    if (alarm_mask & VITAL_ALARM_SENSOR_ERROR) AlarmStringAppend(buf, buf_size, "SENSOR_ERROR");
    if (alarm_mask & VITAL_ALARM_DATA_STALE)   AlarmStringAppend(buf, buf_size, "DATA_STALE");
}

bool VitalData_GetAlarmLog(uint8_t index, VitalAlarmLog_t *log)
{
    uint8_t start = 0;
    uint8_t pos = 0;
    bool found = false;

    if (log == NULL || s_dataMutex == NULL) return false;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return false;

    if (s_alarmLogCount == 0 || index >= s_alarmLogCount || index >= VITAL_ALARM_LOG_SIZE)
    {
        xSemaphoreGive(s_dataMutex);
        return false;
    }

    /* 环形缓冲：写指针指向下一个写入位置，最新一条在 write-1 */
    start = (s_alarmLogWrite == 0) ? (VITAL_ALARM_LOG_SIZE - 1) : (s_alarmLogWrite - 1);
    pos = (uint8_t)((start + VITAL_ALARM_LOG_SIZE - index) % VITAL_ALARM_LOG_SIZE);

    log->tick_ms = s_alarmLog[pos].tick_ms;
    log->alarm_mask = s_alarmLog[pos].alarm_mask;
    found = true;

    xSemaphoreGive(s_dataMutex);
    return found;
}

void VitalData_ClearAlarmLog(void)
{
    if (s_dataMutex == NULL) return;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return;

    memset(s_alarmLog, 0, sizeof(s_alarmLog));
    s_alarmLogWrite = 0;
    s_alarmLogCount = 0;

    xSemaphoreGive(s_dataMutex);
}

void VitalData_GetSensorHealth(uint8_t *consecutive_fail,
                               bool *offline,
                               uint32_t *last_ok_tick)
{
    if (s_dataMutex == NULL) return;
    if (xSemaphoreTake(s_dataMutex, portMAX_DELAY) != pdTRUE) return;
    if (consecutive_fail != NULL) *consecutive_fail = s_vital.sensor_consecutive_fail;
    if (offline != NULL) *offline = s_vital.sensor_offline;
    if (last_ok_tick != NULL) *last_ok_tick = s_vital.sensor_timestamp_ms;
    xSemaphoreGive(s_dataMutex);
}
