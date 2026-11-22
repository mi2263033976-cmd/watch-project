/**
  ******************************************************************************
  * @file    cst816t.h
  * @brief   CST816T 电容触摸驱动（I2C3，7 位地址 0x15）
  *
  *  资料依据（都在 D:\32watchProjectData\P169H002-CTP资料 (1)\P169H002-CTP资料\）：
  *   · 触摸芯片AN-CST816T寄存器说明-v1.pdf        → 寄存器地址与位定义
  *   · 触摸芯片cst78XX驱动调试V1.0.pdf  P2/P6/P7/P10 → ChipID 值、复位时序、两种上报模式、配置值
  *
  *  分工：本文件只管"跟芯片说话"。INT 中断、任务、LVGL 都在别处。
  ******************************************************************************
  */
#ifndef __CST816T_H
#define __CST816T_H

#include "main.h"
#include <stdint.h>

/* 7 位地址：应用模式 0x15（引导模式 0x6A，那是升级固件时才用） */
#define CST816T_ADDR7        0x15U

/* 触摸诊断总开关：0 = 关（正式版，开机不多花时间）；1 = 开（全套排障：
   背光对比 / 极性 / bit-bang / 写读比对 / 五组引脚矩阵 / 完整读序列） */
#ifndef TP_DIAG
#define TP_DIAG 0
#endif

/* 寄存器（依据 AN-CST816T寄存器说明-v1 P1~P7） */
#define CST816T_REG_GESTURE  0x01U   /* 手势码 */
#define CST816T_REG_FINGER   0x02U   /* 手指个数 */
#define CST816T_REG_XH       0x03U
#define CST816T_REG_XL       0x04U
#define CST816T_REG_YH       0x05U
#define CST816T_REG_YL       0x06U
#define CST816T_REG_CHIPID   0xA7U   /* CST816T = 0xB5 */
#define CST816T_REG_NORSCAN  0xEEU   /* 报点周期，单位 10 ms */
#define CST816T_REG_IRQCTL   0xFAU   /* 0x60 报点 / 0x11 手势 / 0x71 报点+手势 */
#define CST816T_REG_DISAUTO  0xFEU   /* 非 0 = 禁止自动进入低功耗 */
#define CST816T_REG_SLEEP    0xE5U   /* 写 0x03 = 入睡 */

/* 期望的 ChipID（驱动文档 P2：816T = 0xB5） */
#define CST816T_CHIPID_EXPECT 0xB5U

/* 手势码（AN 文档 P1） */
#define CST816T_G_NONE       0x00U
#define CST816T_G_SWIPE_UP   0x01U
#define CST816T_G_SWIPE_DOWN 0x02U
#define CST816T_G_SWIPE_LEFT 0x03U
#define CST816T_G_SWIPE_RIGHT 0x04U
#define CST816T_G_SINGLE_TAP 0x05U
#define CST816T_G_DOUBLE_TAP 0x0BU
#define CST816T_G_LONG_PRESS 0x0CU

typedef enum {
    CST816T_OK = 0,
    CST816T_ERR_I2C,        /* 总线无应答 / 传输失败 */
    CST816T_ERR_ID,         /* ChipID 不符 */
    CST816T_ERR_NOT_INIT,   /* 没初始化就来读 */
} cst816t_err_t;

typedef struct {
    uint8_t gesture;   /* 手势码 */
    uint8_t fingers;   /* 0 = 抬起，1 = 按下 */
    uint16_t x;        /* 屏坐标 */
    uint16_t y;
} cst816t_data_t;

cst816t_err_t cst816t_init(void);                              /* 复位 + 验 ID + 配置 */
cst816t_err_t cst816t_read_id(uint8_t *id_out);
cst816t_err_t cst816t_read(cst816t_data_t *out);                /* 读 0x00 起 7 字节并解析 */
void cst816t_scan(void);                                       /* 扫 I2C3 上 0x08~0x77 有谁应答 */
void cst816t_bus_probe(void);                                  /* 读 SCL/SDA 实际电平（区分短路 vs 无应答） */
void cst816t_pin_dump(void);                                   /* 直读 MODER/AFR：确认 PA8/PB4 切到了 AF4 */
void cst816t_probe_reset_polarity(void);                       /* TRST 低/高 各试一次，判断复位极性 */
void cst816t_bitbang_scan(void);                               /* 软件 I2C 自证：绕过 I2C3 外设再扫一遍 */
void cst816t_bitbang_readid(void);                             /* 软件 I2C 完整读 ChipID，逐步打印 ACK */
void cst816t_write_read_test(void);                            /* 写—读—比对：判断通信是否真的建立 */
void cst816t_scan_matrix(void);                                /* 三组引脚对照扫描（A PA8/PB4 · B PB6/PB4 · C PB6/PB7 对照） */

/* bit-bang 自证结果（启动期 RTT 会丢，由任务稍后打印） */
extern uint8_t g_bb_idle_scl;
extern uint8_t g_bb_idle_sda;
extern uint8_t g_bb_devices;
extern uint8_t g_bb_first_id;
extern uint8_t g_bb_done;
extern uint8_t g_mx_dev[5];
extern uint8_t g_mx_first[5];
extern uint8_t g_wr_ok[3];
extern uint8_t g_rd_ok[3];
extern uint8_t g_rd_val[3];
extern uint8_t g_br_aw, g_br_ar, g_br_arr, g_br_id;

#endif /* __CST816T_H */
