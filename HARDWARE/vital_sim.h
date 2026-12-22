#ifndef __VITAL_SIM_H
#define __VITAL_SIM_H

#include "stm32f4xx.h"
#include <stdbool.h>

/**
 ******************************************************************************
 * @file    vital_sim.h
 * @brief   软件模拟生命体征数据源
 * @note 周期生成心率/血氧/体温帧并通过队列发送。以后接真实 MAX30102 时，
 *       只需把本文件替换成硬件采集任务，解析层和显示层都不用改。
 ******************************************************************************
 */

bool     VitalSim_CreateQueue(void);        /* 创建采样帧队列 */
void    *VitalSim_GetQueueHandle(void);     /* 获取队列句柄（给解析任务取帧用） */
uint32_t VitalSim_GetQueueFullCount(void);  /* 获取队列满（丢帧）次数，观测拥塞 */
void     VitalSim_Task(void *arg);          /* 模拟数据源任务 */

#endif
