#ifndef __VITAL_DATA_H
#define __VITAL_DATA_H

#include "stm32f4xx.h"
#include <stdbool.h>
#include "vital_types.h"

/**
 ******************************************************************************
 * @file    vital_data.h
 * @brief   生命体征数据模型、采样帧解析、告警判断接口
 * @note 本层不关心数据来自模拟源还是真实传感器，只负责把合法帧转换成
 *       统一的 VitalData_t 状态快照，并计算告警。以后换真实传感器不用改这里。
 ******************************************************************************
 */

#define VITAL_ALARM_LOG_SIZE  16   /* 告警环形日志容量 */

bool   VitalData_Init(void);
void   VitalData_UpdateFromFrame(const VitalSampleFrame_t *frame);
void   VitalData_UpdateTemp(int16_t temp_x10, bool valid);
void   VitalData_UpdateAdcRaw(uint16_t adc_raw);
void   VitalData_ReportSensorResult(bool success);  /* 上报传感器读取结果，驱动失败降级用 */
void   VitalData_GetSnapshot(VitalData_t *snapshot);
uint8_t VitalData_CheckAlarms(void);
void   VitalData_AlarmToString(uint8_t alarm_mask, char *buf, uint16_t buf_size);
bool   VitalData_GetAlarmLog(uint8_t index, VitalAlarmLog_t *log);
void   VitalData_ClearAlarmLog(void);
void   VitalData_GetSensorHealth(uint8_t *consecutive_fail,
                                 bool *offline,
                                 uint32_t *last_ok_tick);

#endif
