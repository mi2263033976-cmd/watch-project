/**
  ******************************************************************************
  * @file    cst816t.h
  * @brief   CST816T 电容触摸驱动（软件 I2C：SCL=PB9 / SDA=PB4）
  *
  *  资料依据：
  *   · AN-CST816T寄存器说明-v1.pdf            → 寄存器地址与位定义
  *   · cst78XX驱动调试V1.0.pdf P2/P6/P7/P10   → ChipID 值、复位时序、上报模式、配置值
  *   · P183B001-CTP 规格书                     → 本屏触摸 IC = CST816T，18 脚 FPC
  ******************************************************************************
  */
#ifndef __CST816T_H
#define __CST816T_H

#include "main.h"
#include <stdint.h>
#include "FreeRTOS.h"
#include "semphr.h"   // FreeRTOS 信号量

/* ---- 软件 I2C 引脚 ---- */
#define CST816T_SCL_PORT   GPIOB
#define CST816T_SCL_PIN    GPIO_PIN_9
#define CST816T_SDA_PORT   GPIOB
#define CST816T_SDA_PIN    GPIO_PIN_4

/* 7 位地址（应用模式） */
#define CST816T_ADDR7            0x15U

/* ---- 寄存器 ---- */
#define CST816T_REG_GESTURE      0x01U   /* 手势码 */
#define CST816T_REG_FINGER       0x02U   /* 手指个数 */
#define CST816T_REG_XH           0x03U
#define CST816T_REG_XL           0x04U
#define CST816T_REG_YH           0x05U
#define CST816T_REG_YL           0x06U
#define CST816T_REG_CHIPID       0xA7U   /* CST816T = 0xB5 */
#define CST816T_REG_NORSCAN      0xEEU   /* 报点周期，单位 10 ms */
#define CST816T_REG_IRQCTL       0xFAU   /* 0x60 报点 / 0x11 手势 / 0x71 报点+手势 */
#define CST816T_REG_DISAUTO      0xFEU   /* 非 0 = 禁止自动进入低功耗 */
#define CST816T_REG_SLEEP        0xE5U   /* 写 0x03 = 入睡 */

#define CST816T_CHIPID_EXPECT    0xB5U

/* ---- 手势码 ---- */
#define CST816T_G_NONE           0x00U
#define CST816T_G_SWIPE_UP       0x01U
#define CST816T_G_SWIPE_DOWN     0x02U
#define CST816T_G_SWIPE_LEFT     0x03U
#define CST816T_G_SWIPE_RIGHT    0x04U
#define CST816T_G_SINGLE_TAP     0x05U
#define CST816T_G_DOUBLE_TAP     0x0BU
#define CST816T_G_LONG_PRESS     0x0CU

typedef enum {
    CST816T_OK = 0,
    CST816T_ERR_I2C,        /* 无应答 / ACK 失败 */
    CST816T_ERR_ID,         /* ChipID 不符 */
    CST816T_ERR_NOT_INIT,   /* 没初始化就来读 */
} cst816t_err_t;

typedef struct {
    uint8_t  gesture;   /* 手势码 */
    uint8_t  fingers;   /* 0 = 抬起，1 = 按下 */
    uint16_t x;         /* 屏坐标，与屏天然一致（不翻转） */
    uint16_t y;
} cst816t_data_t;

cst816t_err_t cst816t_init(void);                   /* 复位 + 验 ID + 配置 */
cst816t_err_t cst816t_read_id(uint8_t *id_out);     /* 读 0xA7 */
cst816t_err_t cst816t_read(cst816t_data_t *out);    /* 读 0x00 起 7 字节并解析 */
/* 中断 → 任务 的事件通道（native FreeRTOS） */
void          cst816t_handler_init(void);              /* 调度器启动前调一次 */
void          cst816t_handler_notify(void);            /* ISR 里调，只 Give */
uint8_t       cst816t_wait_event(uint32_t timeout_ms); /* 任务里等，1=有事件 */
void          cst816t_poll_update(void);               /* 任务里读一次并更新快照 */
cst816t_data_t cst816t_get_snapshot(void);                 /* read_cb 用：只读内存 */

#endif /* __CST816T_H */
