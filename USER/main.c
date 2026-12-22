/**
 ******************************************************************************
 * @file    main.c
 * @project 基于 FreeRTOS 的便携式生命体征监护仪（健康监测原型）
 * @version 1.0.0
 * @date    2026-12-19
 *
 * @brief
 *   面向高可靠嵌入式工程实践的生命体征监测原型，实现
 *   "模拟生理数据 -> FreeRTOS 队列 -> 帧解析 -> 状态快照 -> 告警判断
 *    -> 串口仪表盘 -> 可选云端上报"的完整工程链路。
 *
 *   默认链路：
 *     软件模拟生命体征帧 -> FreeRTOS 队列 -> 生命体征帧解析
 *       -> VitalData_t 状态快照 -> 告警判断 -> USART1 串口仪表盘
 *
 *   可选链路：
 *     状态快照 -> 手写 MQTT 客户端 -> ESP8266 -> 华为云 IoTDA
 *
 * @hardware
 *   - MCU      : STM32F407ZET6 (Cortex-M4 @ 168MHz)
 *   - 调试串口 : USART1，PA9/PA10，115200bps
 *   - WiFi     : ESP8266，USART3，PB10/PB11，115200bps（云端功能默认关闭）
 *   - ADC      : PA0，扩展模拟量输入（非生命体征通道）
 *
 * @important
 *   1. 本工程默认使用软件模拟生理数据，不连接真实 MAX30102 等医疗传感器；
 *   2. 本工程是健康监测学习原型，不是医疗器械，不具备诊断/治疗用途；
 *   3. 未做医疗标定、临床验证、注册认证或量产导入；
 *   4. 云端功能默认关闭，凭据只能是占位符，不要提交真实密钥。
 ******************************************************************************
 */

#include "stm32f4xx.h"
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "queue.h"

#include "adc.h"
#include "uart.h"
#include "mqtt.h"

#include "vital_config.h"
#include "vital_types.h"
#include "vital_data.h"
#include "vital_sim.h"
#include "watchdog.h"
#include "version.h"

/* ===================== 云端相关全局缓冲区（仅云端开启时编译） ===================== */

#if VITAL_CLOUD_ENABLE

/* MQTT 发送缓冲区：组装完成后交给 USART3 发送 */
static uint8_t sendbuf[1024];              // 装"要发给云端的 MQTT 报文"的大纸箱
static uint32_t sendcont = 0;              // 计数器：纸箱里已经装了多少字节

/* ESP8266 接收缓冲区：USART3 中断写入，MQTT 任务读取 */
static uint8_t revbuf[512];                // 装"ESP8266 回话"的收件箱
static volatile uint32_t revcnt = 0;       // 计数器：收件箱里已有多少字节（volatile=中断会改它）

/* 保护 sendbuf/revbuf 的互斥锁 */
static SemaphoreHandle_t xBufMutex = NULL; // 缓冲区的"钥匙"：同一时刻只让一个任务改缓冲区

/**
 * @brief USART3 接收中断
 * @note 增加边界检查，防止 ESP8266 连续输出时 revbuf 越界。
 */
void USART3_IRQHandler(void)
{
    /* 串口来新字节了才收，没来就啥也不干 */
    if (USART_GetITStatus(USART3, USART_IT_RXNE) != RESET)
    {
        uint8_t data = (uint8_t)USART_ReceiveData(USART3);  // 从串口读到的这一个字节

        /* 收件箱还有空位就存进去，并补上字符串结尾 */
        if (revcnt < (sizeof(revbuf) - 1))
        {
            revbuf[revcnt++] = data;   // 把字节放进收件箱，计数器加一
            revbuf[revcnt] = '\0';     // 补个结束符，方便当字符串用
        }
        else
        {
            /* 缓冲区满时丢弃最新字节，等待任务层清空缓冲区 */
            revcnt = sizeof(revbuf) - 1;
        }
    }
}

/**
 * @brief 在临界区中清空 ESP8266 接收缓冲区
 */
static void ClearRxBuffer(void)
{
    taskENTER_CRITICAL();                        // 关中断进"临界区"，清空过程不被打断
    memset((char *)revbuf, 0, sizeof(revbuf));   // 收件箱整个擦干净
    revcnt = 0;                                  // 计数器归零
    taskEXIT_CRITICAL();                         // 出"临界区"，把中断还回来
}

/**
 * @brief 在互斥锁保护下清空 MQTT 发送缓冲区
 */
static void ClearTxBuffer(void)
{
    xSemaphoreTake(xBufMutex, portMAX_DELAY);    // 先拿钥匙，拿到才能改纸箱
    memset((char *)sendbuf, 0, sizeof(sendbuf)); // 纸箱整个擦干净
    sendcont = 0;                                // 计数器归零
    xSemaphoreGive(xBufMutex);                   // 用完把钥匙还回去
}

#endif /* VITAL_CLOUD_ENABLE */

/* ===================== FreeRTOS 健壮性钩子 ===================== */

/**
 * @brief 栈溢出钩子
 * @note 开启 configCHECK_FOR_STACK_OVERFLOW 后，某任务栈溢出会被调用。
 *       这里打印任务名并主动系统复位，避免带着被破坏的栈继续跑飞。
 */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;                                 // 参数没用到，写上是为了消除"未使用"警告
    USART1_SendString("FATAL: stack overflow in task: ");
    /* 有任务名就把它打印出来，好定位是哪个任务的栈爆了 */
    if (pcTaskName != NULL)
    {
        USART1_SendString(pcTaskName);
    }
/* 诊断模式：停机保留现场；正式模式：直接重启 */
#if VITAL_DIAGNOSTIC_MODE
    USART1_SendString("\r\nDIAG: auto reset disabled, halted here\r\n");
    taskDISABLE_INTERRUPTS();                     // 关掉所有中断，别让它继续乱跑
    for (;;);   /* 诊断模式：停机，保留现场，方便抓取串口定位 */
#else
    USART1_SendString("\r\nSystem reset...\r\n");
    taskDISABLE_INTERRUPTS();                     // 先关中断，安安静静地去复位
    NVIC_SystemReset();                           // 让芯片整个重启，从头再来
#endif
}

/**
 * @brief 内存分配失败钩子
 * @note 堆耗尽时调用，打印错误并复位，避免 xTaskCreate/xQueueCreate 静默失败
 *       导致系统进入半初始化状态。
 */
void vApplicationMallocFailedHook(void)
{
    USART1_SendString("FATAL: malloc failed (heap exhausted)\r\n");
/* 同样是：诊断模式停机，正式模式重启 */
#if VITAL_DIAGNOSTIC_MODE
    USART1_SendString("DIAG: auto reset disabled, halted here\r\n");
    taskDISABLE_INTERRUPTS();                     // 关中断，停机
    for (;;);   /* 诊断模式：停在这里保留现场 */
#else
    USART1_SendString("System reset...\r\n");
    taskDISABLE_INTERRUPTS();                     // 关中断，准备复位
    NVIC_SystemReset();                           // 重启芯片
#endif
}

/* ===================== 任务函数 ===================== */

/**
 * @brief 生命体征帧解析任务
 *
 * 从模拟数据源队列取帧，交给数据层做范围校验与状态更新。
 * 以后替换为真实 MAX30102 驱动时，只需让驱动投递同结构帧，本任务不变。
 */
static void VitalParse_Task(void *arg)
{
    VitalSampleFrame_t frame;                                      // 装一帧数据的临时盒子
    QueueHandle_t queue = (QueueHandle_t)VitalSim_GetQueueHandle();  // 拿到队列句柄

    (void)arg;                                                     // 参数没用到，消除警告

    while (1)
    {
        /*
         * 带超时等待，而不是 portMAX_DELAY 无限阻塞：
         * 传感器暂时没数据时，本任务仍能上报心跳，证明"任务活着但无数据"。
         * 数据停滞交给 DATA_STALE 告警处理，心跳停止才触发看门狗复位。
         */
        if (queue != NULL &&
            xQueueReceive(queue, &frame, pdMS_TO_TICKS(1000)) == pdTRUE)
        {
            VitalData_UpdateFromFrame(&frame);   // 把这一帧交给数据层解析
        }

        Watchdog_Beat(WD_BIT_VITAL_PARSE);       // 无论有没有帧，都要报平安
    }
}

/**
 * @brief PA0 扩展模拟量采集任务
 *
 * PA0 不是生命体征通道，只用于验证"带超时的传感器读取"可靠性模式：
 * ADC 异常时退出等待、保留旧值，绝不无限死等拖垮整个系统。
 */
static void AuxAdc_Task(void *arg)
{
    uint16_t adc_value = 0;                       // 装 ADC 转换出来的数字量（0~4095）
    uint32_t adc_timeout = 0;                     // 计数器：ADC 等结果等了多久
    TickType_t period = pdMS_TO_TICKS(VITAL_ADC_PERIOD_MS);
    TickType_t lastWake = xTaskGetTickCount();

    (void)arg;

    if (period == 0) period = 1;                  // 防御：周期不能为 0

    while (1)
    {
        adc_timeout = 0;                          // 每轮开始把超时计数器清零
        ADC_SoftwareStartConv(ADC1);              // 通知 ADC：开始转换

        /* 等 ADC 转换完成，但最多等 VITAL_ADC_EOC_TIMEOUT 次，绝不无限死等 */
        while (ADC_GetFlagStatus(ADC1, ADC_FLAG_EOC) == RESET)
        {
            if (++adc_timeout > VITAL_ADC_EOC_TIMEOUT)
            {
                break;  /* 超时退出，使用上一次的值 */
            }
        }

        /* 这次真的转换完成了，才去取新值 */
        if (ADC_GetFlagStatus(ADC1, ADC_FLAG_EOC) != RESET)
        {
            adc_value = ADC_GetConversionValue(ADC1);
            VitalData_UpdateAdcRaw(adc_value);    // 交给数据层记下来
        }

        Watchdog_Beat(WD_BIT_AUX_ADC);            // 本轮完整执行完毕，报平安

        vTaskDelayUntil(&lastWake, period);        // 固定节拍运行，不累积漂移
    }
}

/**
 * @brief 告警检测任务
 *
 * 只有告警状态发生变化时才输出提示，避免串口被刷满。
 */
static void Alarm_Task(void *arg)
{
    uint8_t alarm_now = VITAL_ALARM_NONE;   // 当前告警状态（本轮刚查出来的）
    uint8_t alarm_last = VITAL_ALARM_NONE;  // 上一次的告警状态，用来比对"有没有变化"
    char alarm_text[128];                   // 把告警编号翻译成人话后放这里

    (void)arg;                              // 参数没用到，消除"未使用"警告

    while (1)
    {
        alarm_now = VitalData_CheckAlarms(); // 去数据层查当前有没有告警

        /* 只在告警状态发生变化时才打印，避免串口被刷屏 */
        if (alarm_now != alarm_last)
        {
            VitalData_AlarmToString(alarm_now, alarm_text, sizeof(alarm_text));

            /* 从"有告警"变成"没告警"，报个平安 */
            if (alarm_now == VITAL_ALARM_NONE)
            {
                USART1_SendString("ALARM: cleared\r\n");
            }
            else
            {
                USART1_SendString("ALARM: ");
                USART1_SendString(alarm_text);
                USART1_SendString("\r\n");
            }

            alarm_last = alarm_now;           // 记下本轮状态，下轮好比对
        }

        Watchdog_Beat(WD_BIT_ALARM);          // 向看门狗报个到
        vTaskDelay(pdMS_TO_TICKS(VITAL_ALARM_PERIOD_MS)); // 休息一会儿再查
    }
}

/**
 * @brief 串口仪表盘任务
 *
 * 用 USART1 打印生命体征状态，便于没有屏幕时也能验证工程运行状态。
 */
static void Display_Task(void *arg)
{
    VitalData_t snap;            // 生命体征状态快照：某一瞬间所有数据的"合影"
    VitalAlarmLog_t log;         // 告警日志条目
    char line[160];              // 临时拼装一行要打印的串口文字
    char alarm_text[96];         // 告警位图翻译后的文字
    uint32_t queue_full = 0;     // 记"队列满导致丢帧"的次数
    uint8_t sensor_fail = 0;     // 传感器连续失败次数
    bool sensor_offline = false; // 传感器是否离线
    uint32_t sensor_last_ok = 0; // 传感器上一次成功读取的时间戳
    int temp_whole = 0;          // 体温整数部分
    int temp_frac = 0;           // 体温小数部分（×10）

    (void)arg;                   // 参数没用到，消除"未使用"警告

    while (1)
    {
        VitalData_GetSnapshot(&snap); // 拍一张当前状态的"快照"
        VitalData_AlarmToString(snap.alarm_mask, alarm_text, sizeof(alarm_text));

        temp_whole = snap.body_temp_x10 / 10;
        temp_frac = snap.body_temp_x10 % 10;
        if (temp_frac < 0) temp_frac = -temp_frac;   // 支持负温度显示

        USART1_SendString("\r\n============ VITAL MONITOR ============\r\n");

        /* 第一行：核心生命体征 */
        sprintf(line,
                "HR=%3u bpm   SPO2=%3u %%   TEMP=%2d.%d C\r\n",
                (unsigned int)snap.heart_rate,
                (unsigned int)snap.spo2,
                temp_whole, temp_frac);
        USART1_SendString(line);

        /* 第二行：信号质量、灌注、ADC、告警 */
        sprintf(line,
                "PI=%2u   SIGNAL=%3u   ADC=%4u   ALARM=%s\r\n",
                (unsigned int)snap.perfusion,
                (unsigned int)snap.signal_quality,
                (unsigned int)snap.adc_raw,
                alarm_text);
        USART1_SendString(line);

        queue_full = VitalSim_GetQueueFullCount(); // 取"队列满丢帧"的计数

        /* 第三行：链路健康计数 */
        sprintf(line,
                "FRAMES=%u   FRAME_ERR=%u   QFULL=%u   SENSOR_ERR=%u   TICK=%u\r\n",
                (unsigned int)snap.frame_count,
                (unsigned int)snap.frame_error_count,
                (unsigned int)queue_full,
                (unsigned int)snap.sensor_error_count,
                (unsigned int)snap.timestamp_ms);
        USART1_SendString(line);

        /* 传感器健康状态：把可靠性数据显式输出，便于验证失败降级逻辑 */
        VitalData_GetSensorHealth(&sensor_fail, &sensor_offline, &sensor_last_ok);
        sprintf(line,
                "SENSOR_HEALTH: fail=%u, offline=%s, last_ok=%u\r\n",
                (unsigned int)sensor_fail,
                sensor_offline ? "YES" : "NO",
                (unsigned int)sensor_last_ok);
        USART1_SendString(line);

        /* 最近一次告警变化（index=0 表示最新一条） */
        if (VitalData_GetAlarmLog(0, &log))
        {
            sprintf(line, "LAST_ALARM: tick=%u, mask=0x%02X\r\n",
                    (unsigned int)log.tick_ms, (unsigned int)log.alarm_mask);
            USART1_SendString(line);
        }

        Watchdog_Beat(WD_BIT_DISPLAY);            // 向看门狗报个到
        vTaskDelay(pdMS_TO_TICKS(VITAL_DISPLAY_PERIOD_MS)); // 休息一会儿再刷屏
    }
}

/* ===================== MQTT 云端上报（默认关闭） ===================== */

#if VITAL_CLOUD_ENABLE

/**
 * @brief 建立 MQTT 连接
 * @return true=连接成功，false=连接失败
 */
static bool mqtt_connect(void)
{
    uint32_t wait_ms = 0;      // 计数器：等服务器回复等了多少毫秒
    uint32_t client_len = 0;   // 客户端 ID 的长度
    uint32_t username_len = 0; // 用户名长度
    uint32_t passwd_len = 0;   // 密码长度
    uint32_t remain_len = 0;   // MQTT 报文的"剩余长度"字段
    uint32_t encoded = 0;      // 临时变量：把剩余长度按 MQTT 规则编成一个字节

    ClearTxBuffer();           // 发件纸箱先擦干净
    ClearRxBuffer();           // 收件箱子也擦干净

    client_len = strlen(CLIENT);       // 量一下客户端 ID 有多长
    username_len = strlen(USERNAME);   // 量一下用户名有多长
    passwd_len = strlen(PASSWD);       // 量一下密码有多长

    remain_len = 10 + 2 + client_len + 2 + username_len + 2 + passwd_len; // 算出"还要发多少字节"

    xSemaphoreTake(xBufMutex, portMAX_DELAY); // 拿钥匙，准备往发件纸箱里装报文

    sendbuf[sendcont++] = 0x10; // 报文类型 0x10 = CONNECT（我要握手了）

    /* 把剩余长度按 MQTT 规则编成 1~4 个字节：每满 128 就往前进一位 */
    do
    {
        encoded = remain_len % 128;    // 取低位 7 位
        remain_len /= 128;             // 高位留着下一轮
        if (remain_len > 0)
        {
            encoded |= 0x80;           // 还有后续字节，最高位标 1
        }
        sendbuf[sendcont++] = (uint8_t)encoded; // 把一个字节装进报文
    } while (remain_len > 0);

    sendbuf[sendcont++] = 0x00;   // 协议名长度高字节
    sendbuf[sendcont++] = 0x04;   // 协议名长度低字节 = 4
    sendbuf[sendcont++] = 'M';    // 协议名 "MQTT" 的四个字母
    sendbuf[sendcont++] = 'Q';
    sendbuf[sendcont++] = 'T';
    sendbuf[sendcont++] = 'T';
    sendbuf[sendcont++] = 0x04;   // 协议级别：MQTT 3.1.1
    sendbuf[sendcont++] = 0xC2;   // 连接标志：清理会话 + 需要用户名密码
    sendbuf[sendcont++] = 0x00;   // 保活时间高字节
    sendbuf[sendcont++] = 0x6E;   // 保活时间低字节：110 秒

    /* 客户端 ID：先写 2 字节长度，再写内容 */
    sendbuf[sendcont++] = BYTE1(client_len);
    sendbuf[sendcont++] = BYTE0(client_len);
    memcpy(&sendbuf[sendcont], CLIENT, client_len);
    sendcont += client_len;

    /* 用户名：同样先长度后内容 */
    sendbuf[sendcont++] = BYTE1(username_len);
    sendbuf[sendcont++] = BYTE0(username_len);
    memcpy(&sendbuf[sendcont], USERNAME, username_len);
    sendcont += username_len;

    /* 密码：同样先长度后内容 */
    sendbuf[sendcont++] = BYTE1(passwd_len);
    sendbuf[sendcont++] = BYTE0(passwd_len);
    memcpy(&sendbuf[sendcont], PASSWD, passwd_len);
    sendcont += passwd_len;

    USART3_SendByte((char *)sendbuf, sendcont); // 把整包报文通过 ESP8266 发出去
    xSemaphoreGive(xBufMutex);                  // 发完把钥匙还回去

    /* 最多等 3 秒，看服务器有没有回"连接成功"的答复 */
    while (wait_ms < 3000)
    {
        /* 收到 0x20 0x02 ... 0x00 这样的答复，就是连上了 */
        if (revcnt >= 4 &&
            revbuf[0] == 0x20 &&
            revbuf[1] == 0x02 &&
            revbuf[3] == 0x00)
        {
            USART1_SendString("MQTT: connected\r\n");
            return true;
        }

        vTaskDelay(1); // 等 1 个节拍再看看
        wait_ms++;     // 等待时间加一
    }

    USART1_SendString("MQTT: connect failed\r\n");
    return false;
}

/**
 * @brief 上报生命体征状态
 */
static void mqtt_report_vital(void)
{
    VitalData_t snap;        // 生命体征状态快照
    uint8_t payload[256];    // 装要上报的 JSON 数据的"信封"
    uint32_t topic_len = 0;  // 主题名长度
    uint32_t payload_len = 0;// JSON 内容长度
    uint32_t remain_len = 0; // MQTT 报文的"剩余长度"字段
    uint32_t encoded = 0;    // 临时变量：把剩余长度编成一个字节
    int temp_whole = 0;
    int temp_frac = 0;

    VitalData_GetSnapshot(&snap); // 先拍一张状态快照

    temp_whole = snap.body_temp_x10 / 10;
    temp_frac = snap.body_temp_x10 % 10;
    if (temp_frac < 0) temp_frac = -temp_frac;

    /* 把生命体征状态拼成一段 JSON（云端能看懂的格式） */
    sprintf((char *)payload,
            "{\"services\":[{\"service_id\":\"vital_monitor\","
            "\"properties\":{\"hr\":%u,\"spo2\":%u,\"temp\":%d.%d,"
            "\"pi\":%u,\"signal\":%u,\"alarm\":%u}}]}",
            (unsigned int)snap.heart_rate,
            (unsigned int)snap.spo2,
            temp_whole, temp_frac,
            (unsigned int)snap.perfusion,
            (unsigned int)snap.signal_quality,
            (unsigned int)snap.alarm_mask);

    ClearTxBuffer(); // 发件纸箱擦干净
    ClearRxBuffer(); // 收件箱子擦干净

    topic_len = strlen(TOPIC);                 // 量一下主题名多长
    payload_len = strlen((char *)payload);     // 量一下 JSON 多长
    remain_len = 2 + topic_len + payload_len;  // 算出还要发多少字节

    xSemaphoreTake(xBufMutex, portMAX_DELAY);  // 拿钥匙，开始装报文

    sendbuf[sendcont++] = 0x30; // 报文类型 0x30 = PUBLISH（我要发数据了）

    /* 把剩余长度按 MQTT 规则编成 1~4 个字节 */
    do
    {
        encoded = remain_len % 128;
        remain_len /= 128;
        if (remain_len > 0)
        {
            encoded |= 0x80;
        }
        sendbuf[sendcont++] = (uint8_t)encoded;
    } while (remain_len > 0);

    /* 主题名：先写 2 字节长度，再写内容 */
    sendbuf[sendcont++] = BYTE1(topic_len);
    sendbuf[sendcont++] = BYTE0(topic_len);
    memcpy(&sendbuf[sendcont], TOPIC, topic_len);
    sendcont += topic_len;

    /* 紧接着放 JSON 数据内容 */
    memcpy(&sendbuf[sendcont], payload, payload_len);
    sendcont += payload_len;

    USART3_SendByte((char *)sendbuf, sendcont); // 整包发出去
    xSemaphoreGive(xBufMutex);                  // 还钥匙

    USART1_SendString("MQTT: vital data reported\r\n"); // 串口报一句"已上报"
}

/**
 * @brief 云端通信任务
 *
 * 只有当 vital_config.h 中 VITAL_CLOUD_ENABLE=1 时才会创建。
 * 云端属于非关键路径：网络阻塞不影响本地采集、告警和显示。
 */
static void Cloud_Task(void *arg)
{
    bool connected = false; // 开关：当前 MQTT 连上没有（false=没连，要先去连）

    (void)arg;              // 参数没用到，消除"未使用"警告

    while (1)
    {
        /* 没连上就先走一遍配网 + 握手流程 */
        if (!connected)
        {
            /* 退出透传模式 */
            USART3_SendString("+++");
            vTaskDelay(pdMS_TO_TICKS(1000));

            USART3_SendString("AT+CWMODE=1\r\n"); // 让 ESP8266 工作在 Station 模式
            vTaskDelay(pdMS_TO_TICKS(2000));
            ClearRxBuffer();

            /* 使用前请替换为你自己的 WiFi 信息 */
            USART3_SendString("AT+CWJAP=\"YOUR_WIFI_SSID\",\"YOUR_WIFI_PASSWORD\"\r\n");
            vTaskDelay(pdMS_TO_TICKS(3000));
            ClearRxBuffer();

            /* 使用前请替换为你自己的华为云 IoTDA 接入域名 */
            USART3_SendString("AT+CIPSTART=\"TCP\",\"YOUR_IOTDA_SERVER\",1883\r\n");
            vTaskDelay(pdMS_TO_TICKS(3000));
            ClearRxBuffer();

            USART3_SendString("AT+CIPMODE=1\r\n"); // 开启透传
            vTaskDelay(pdMS_TO_TICKS(2000));
            ClearRxBuffer();

            USART3_SendString("AT+CIPSEND\r\n");   // 进入发送模式
            vTaskDelay(pdMS_TO_TICKS(2000));
            ClearRxBuffer();

            connected = mqtt_connect();            // 用 MQTT 协议跟服务器握手
            /* 连不上就歇 3 秒，下一轮再试 */
            if (!connected)
            {
                vTaskDelay(pdMS_TO_TICKS(3000));
                continue;
            }
        }

        mqtt_report_vital(); // 连上了就把生命体征状态报给云端

        /* 简单心跳：等待 PINGRESP 判断连接是否仍然存活 */
        ClearTxBuffer();
        ClearRxBuffer();

        xSemaphoreTake(xBufMutex, portMAX_DELAY); // 拿钥匙，装心跳包
        sendbuf[sendcont++] = 0xC0;               // 报文类型 0xC0 = PINGREQ
        sendbuf[sendcont++] = 0x00;               // 心跳包没有内容，长度 0
        USART3_SendByte((char *)sendbuf, sendcont); // 发心跳包
        xSemaphoreGive(xBufMutex);                // 还钥匙

        vTaskDelay(pdMS_TO_TICKS(3000));

        /* 收到 0xD0 0x00 就是 PINGRESP，说明连接还活着 */
        if (!(revcnt >= 2 && revbuf[0] == 0xD0 && revbuf[1] == 0x00))
        {
            USART1_SendString("MQTT: heartbeat timeout, reconnect\r\n");
            connected = false; // 心跳超时，标记掉线，下轮重连
        }

        vTaskDelay(pdMS_TO_TICKS(VITAL_CLOUD_PERIOD_MS));
    }
}

#endif /* VITAL_CLOUD_ENABLE */

/* ===================== 主函数 ===================== */

int main(void)
{
    BaseType_t ret = pdFAIL; // 装"任务创建结果"的返回值（pdPASS=成功）
    char line[128];          // 临时拼装一行开机打印信息
    bool critical_ok = true; // 汇总关键任务是否全部创建成功

/* 根据配置决定开机信息里显示 CLOUD=ON 还是 OFF */
#if VITAL_CLOUD_ENABLE
    const char *cloud_state = "ON";  // 云端功能开了
#else
    const char *cloud_state = "OFF"; // 云端功能关了（默认）
#endif

    /* 初始化外设 */
    USART1_Config(115200); // 调试串口：打印信息用
#if VITAL_CLOUD_ENABLE
    USART3_Config(115200); // 连 ESP8266 的串口
#endif
    ADC1_config();         // 初始化 ADC（PA0 扩展模拟量）

    USART1_SendString("\r\nVital Monitor Booting...\r\n");

    sprintf(line, "FIRMWARE: %s %s (build %s)\r\n", // 拼一行固件版本信息
            VITAL_FW_NAME, VITAL_FW_VERSION_STRING, VITAL_FW_BUILD_DATE);
    USART1_SendString(line);

    sprintf(line,
            "CONFIG: CLOUD=%s, SENSOR=%ums, DISPLAY=%ums, ALARM=%ums\r\n",
            cloud_state,
            (unsigned int)VITAL_SENSOR_PERIOD_MS,
            (unsigned int)VITAL_DISPLAY_PERIOD_MS,
            (unsigned int)VITAL_ALARM_PERIOD_MS);
    USART1_SendString(line);

#if VITAL_CLOUD_ENABLE
    /* 云端互斥锁：只有开启云端才需要，避免默认配置浪费堆 */
    xBufMutex = xSemaphoreCreateMutex(); // 造一把保护缓冲区的"钥匙"
    if (xBufMutex == NULL)
    {
        USART1_SendString("FATAL: xBufMutex create failed\r\n");
        taskDISABLE_INTERRUPTS();
        for (;;);
    }
#endif

    /* 初始化生命体征数据模型和模拟数据源队列 */
    if (!VitalData_Init())
    {
        USART1_SendString("FATAL: VitalData_Init failed\r\n");
        taskDISABLE_INTERRUPTS();
        for (;;);
    }

    if (!VitalSim_CreateQueue())
    {
        USART1_SendString("FATAL: vital queue create failed\r\n");
        taskDISABLE_INTERRUPTS();
        for (;;);
    }

    /* 任务 1：模拟生命体征数据源 */
    ret = xTaskCreate(VitalSim_Task,           // 要跑的任务函数
                      "VSIM",                  // 任务名字，方便调试
                      VITAL_STACK_SENSOR,      // 栈大小：给这个任务分多少内存
                      NULL,                    // 传给任务的参数，这里不需要
                      VITAL_PRIO_SENSOR,       // 优先级：数字越大越优先
                      NULL);                   // 任务句柄，这里用不到
    if (ret != pdPASS)
    {
        USART1_SendString("WARN: VSIM task create failed\r\n");
        critical_ok = false;
    }

    /* 任务 2：生命体征帧解析 */
    ret = xTaskCreate(VitalParse_Task,
                      "VPARSE",
                      VITAL_STACK_PARSE,
                      NULL,
                      VITAL_PRIO_PARSE,
                      NULL);
    if (ret != pdPASS)
    {
        USART1_SendString("WARN: VPARSE task create failed\r\n");
        critical_ok = false;
    }

    /* 任务 3：PA0 扩展模拟量采集（带超时保护） */
    ret = xTaskCreate(AuxAdc_Task,
                      "AUXADC",
                      VITAL_STACK_ADC,
                      NULL,
                      VITAL_PRIO_ADC,
                      NULL);
    if (ret != pdPASS)
    {
        USART1_SendString("WARN: AUXADC task create failed\r\n");
        critical_ok = false;
    }

    /* 任务 4：告警检测 */
    ret = xTaskCreate(Alarm_Task,
                      "ALARM",
                      VITAL_STACK_ALARM,
                      NULL,
                      VITAL_PRIO_ALARM,
                      NULL);
    if (ret != pdPASS)
    {
        USART1_SendString("WARN: ALARM task create failed\r\n");
        critical_ok = false;
    }

    /* 任务 5：串口仪表盘 */
    ret = xTaskCreate(Display_Task,
                      "DISPLAY",
                      VITAL_STACK_DISPLAY,
                      NULL,
                      VITAL_PRIO_DISPLAY,
                      NULL);
    if (ret != pdPASS)
    {
        USART1_SendString("WARN: DISPLAY task create failed\r\n");
        critical_ok = false;
    }

    /* 关键任务没建全就停机，不进入"半初始化还假装正常"的状态 */
    if (!critical_ok)
    {
        USART1_SendString("FATAL: critical task create failed\r\n");
        taskDISABLE_INTERRUPTS();
        for (;;);
    }

    /*
     * 看门狗放在所有关键任务创建成功之后再启动：
     * 避免初始化失败停机时 IWDG 反复复位，掩盖真正的错误现场。
     */
#if !VITAL_DIAGNOSTIC_MODE
    if (!Watchdog_Init())
    {
        USART1_SendString("FATAL: watchdog init failed\r\n");
        taskDISABLE_INTERRUPTS();
        for (;;);
    }

    ret = xTaskCreate(Watchdog_MonitorTask,
                      "WDMON",
                      VITAL_STACK_WATCHDOG,
                      NULL,
                      VITAL_PRIO_WATCHDOG,
                      NULL);
    if (ret != pdPASS)
    {
        USART1_SendString("FATAL: watchdog monitor task create failed\r\n");
        taskDISABLE_INTERRUPTS();
        for (;;);
    }
#else
    USART1_SendString("DIAG: watchdog disabled (diagnostic mode)\r\n");
#endif

/* 云端任务默认不创建，避免没有配置 WiFi 时反复打印连接失败 */
#if VITAL_CLOUD_ENABLE
    ret = xTaskCreate(Cloud_Task,
                      "CLOUD",
                      VITAL_STACK_CLOUD,
                      NULL,
                      VITAL_PRIO_CLOUD,
                      NULL);
    if (ret != pdPASS)
    {
        /* 云端是非关键路径：创建失败只告警，不影响本地监护链路 */
        USART1_SendString("WARN: CLOUD task create failed\r\n");
    }
#endif

    /* 启动自检：打印剩余堆，用于判断任务/栈是否创建成功、堆是否耗尽 */
    sprintf(line, "BOOT CHECK: heap free=%u bytes, diag=%s\r\n",
            (unsigned int)xPortGetFreeHeapSize(),
#if VITAL_DIAGNOSTIC_MODE
            "ON");
#else
            "OFF");
#endif
    USART1_SendString(line);

    USART1_SendString("Vital Monitor Started\r\n");

    vTaskStartScheduler(); // 启动调度器：从这一刻起 FreeRTOS 接管，各任务开始跑

    /* 正常情况下不会执行到这里 */
    while (1); // 真跑到这里，说明调度器没起来
}
