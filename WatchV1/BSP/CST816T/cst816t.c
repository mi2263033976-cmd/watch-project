/**
  ******************************************************************************
  * @file    cst816t.c
  * @brief   CST816T 电容触摸驱动 —— 软件 I2C（bit-bang）实现
  *
  *  为什么用软件 I2C：
  *    硬件 I2C3 的 SCL 只能落在 PA8 / PC9；本板 PA8 焊盘损坏，而 48 脚的
  *    F411CE 没有 PC9 ⇒ 硬件方案无路可走，改用 GPIO 模拟 I2C（SCL=PB9）。
  *
  *  三条硬约束：
  *    1) 复位时序：RST 低 ≥10 ms → 高 → 等 ≥50 ms
  *    2) 读坐标必须从 0x00 连续读 7 字节（分次读会让 X、Y 来自不同时刻）
  *    3) 芯片默认会自动睡眠，睡眠时 I2C 无应答 ⇒ 调试期写 0xFE=1 禁止
  ******************************************************************************
  */
#include "cst816t.h"
#include "SEGGER_RTT.h"

static uint8_t s_inited = 0U;

/* ══════════════════════ 软件 I2C 底层 ══════════════════════ */
#define SCL_H()   HAL_GPIO_WritePin(CST816T_SCL_PORT, CST816T_SCL_PIN, GPIO_PIN_SET)
#define SCL_L()   HAL_GPIO_WritePin(CST816T_SCL_PORT, CST816T_SCL_PIN, GPIO_PIN_RESET)
#define SDA_H()   HAL_GPIO_WritePin(CST816T_SDA_PORT, CST816T_SDA_PIN, GPIO_PIN_SET)
#define SDA_L()   HAL_GPIO_WritePin(CST816T_SDA_PORT, CST816T_SDA_PIN, GPIO_PIN_RESET)
#define SDA_RD()  (HAL_GPIO_ReadPin(CST816T_SDA_PORT, CST816T_SDA_PIN) != GPIO_PIN_RESET)

/* 5~10 µs ⇒ 约 10~20 kHz，稳而不过快 */
static void bb_delay(void)
{
    volatile uint32_t i;
    for (i = 0; i < 120U; i++) { }
}

/* 两根线配成开漏输出 + 内部上拉：
   开漏才能让从机也拉低 SDA（ACK）；内部上拉让空闲时为高电平 */
static void bb_pins(void)
{
    GPIO_InitTypeDef gi = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();

    gi.Mode  = GPIO_MODE_OUTPUT_OD;
    gi.Pull  = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_HIGH;

    gi.Pin = CST816T_SCL_PIN;  HAL_GPIO_Init(CST816T_SCL_PORT, &gi);
    gi.Pin = CST816T_SDA_PIN;  HAL_GPIO_Init(CST816T_SDA_PORT, &gi);

    SCL_H(); SDA_H();
    bb_delay();
}

/* 起始条件：SCL 高电平期间，SDA 由高变低 */
static void bb_start(void)
{
    SDA_H(); bb_delay();
    SCL_H(); bb_delay();
    SDA_L(); bb_delay();
    SCL_L(); bb_delay();
}

/* 停止条件：SCL 高电平期间，SDA 由低变高 */
static void bb_stop(void)
{
    SDA_L(); bb_delay();
    SCL_H(); bb_delay();
    SDA_H(); bb_delay();
}

/* 写一个字节，返回 1 = 收到 ACK（从机把 SDA 拉低） */
static uint8_t bb_write(uint8_t b)
{
    uint8_t i, ack;

    for (i = 0U; i < 8U; i++) {
        if (b & 0x80U) { SDA_H(); } else { SDA_L(); }
        b = (uint8_t)(b << 1);
        bb_delay();
        SCL_H(); bb_delay();
        SCL_L(); bb_delay();
    }

    SDA_H(); bb_delay();          /* 释放 SDA，交给从机应答 */
    SCL_H(); bb_delay();
    ack = (uint8_t)(SDA_RD() ? 0U : 1U);
    SCL_L(); bb_delay();
    return ack;
}

/* 读一个字节；nack_last=1 时在最后一位回 NACK（表示"我不要了"） */
static uint8_t bb_read_byte(uint8_t nack_last)
{
    uint8_t i, v = 0U;

    SDA_H();                      /* 释放 SDA，由从机驱动 */

    for (i = 0U; i < 8U; i++) {
        bb_delay();
        SCL_H(); bb_delay();
        v = (uint8_t)(v << 1);
        if (SDA_RD()) { v |= 1U; }
        SCL_L(); bb_delay();
    }

    if (nack_last) { SDA_H(); } else { SDA_L(); }
    bb_delay(); SCL_H(); bb_delay(); SCL_L(); bb_delay();
    SDA_H();
    return v;
}

/* ══════════════════════ 寄存器读写 ══════════════════════ */
static cst816t_err_t wr_reg(uint8_t reg, uint8_t val)
{
    bb_start();
    if (!bb_write((uint8_t)(CST816T_ADDR7 << 1))) { bb_stop(); return CST816T_ERR_I2C; }
    if (!bb_write(reg))                           { bb_stop(); return CST816T_ERR_I2C; }
    if (!bb_write(val))                           { bb_stop(); return CST816T_ERR_I2C; }
    bb_stop();
    return CST816T_OK;
}

static cst816t_err_t rd_regs(uint8_t reg, uint8_t *buf, uint16_t len)
{
    uint16_t i;

    bb_start();
    if (!bb_write((uint8_t)(CST816T_ADDR7 << 1))) { bb_stop(); return CST816T_ERR_I2C; }
    if (!bb_write(reg))                           { bb_stop(); return CST816T_ERR_I2C; }

    /* 重复起始：SCL 高时 SDA 由高变低 */
    SDA_H(); bb_delay(); SCL_H(); bb_delay();
    SDA_L(); bb_delay(); SCL_L(); bb_delay();

    if (!bb_write((uint8_t)((CST816T_ADDR7 << 1) | 1U))) { bb_stop(); return CST816T_ERR_I2C; }

    for (i = 0U; i < len; i++) {
        buf[i] = bb_read_byte((uint8_t)((i + 1U == len) ? 1U : 0U));
    }
    bb_stop();
    return CST816T_OK;
}

/* ══════════════════════ 对外接口 ══════════════════════ */
/* 硬件复位 —— 严格按数据手册「表 3 上电与复位时序说明」：
 *   Trst  复位脉冲时间          ≥ 0.1 ms  → 这里给 10 ms（有余量）
 *   Tron  复位后芯片重新初始化  ≥ 100 ms  → 这里给 120 ms（留 20% 余量）
 *   ⚠️ 原来只等 50 ms，是跑在规格之外的"侥幸能通"，换批次/低温会偶发失败。
 *   Tpor（上电后 ≥100 ms）由前面的 LCD_Init 自然满足，这里不用再等。 */
static void hw_reset(void)
{
    HAL_GPIO_WritePin(TP_RST_GPIO_Port, TP_RST_Pin, GPIO_PIN_RESET);
    HAL_Delay(10);      /* Trst：只要求 ≥0.1 ms */
    HAL_GPIO_WritePin(TP_RST_GPIO_Port, TP_RST_Pin, GPIO_PIN_SET);
    HAL_Delay(120);     /* Tron：手册要求 ≥100 ms，给 120 ms 余量 */
}

cst816t_err_t cst816t_read_id(uint8_t *id_out)
{
    return rd_regs(CST816T_REG_CHIPID, id_out, 1);
}

cst816t_err_t cst816t_init(void)
{
    uint8_t id = 0U;
    cst816t_err_t err;

    s_inited = 0U;
    bb_pins();
    hw_reset();

    err = cst816t_read_id(&id);
    if (err != CST816T_OK) {
        SEGGER_RTT_printf(0, "[TP] read ChipID failed (I2C no ack)\r\n");
        return err;
    }
    if (id != CST816T_CHIPID_EXPECT) {
        SEGGER_RTT_printf(0, "[TP] ChipID=0x%02X, expect 0xB5\r\n", (unsigned)id);
        return CST816T_ERR_ID;
    }

    /* 报点 + 手势模式：坐标能跟上手，手势码也能用（左右滑切页） */
    if (wr_reg(CST816T_REG_IRQCTL, 0x71) != CST816T_OK)  { return CST816T_ERR_I2C; }
    /* 报点周期 20 ms（单位 10 ms） */
    if (wr_reg(CST816T_REG_NORSCAN, 0x02) != CST816T_OK) { return CST816T_ERR_I2C; }
    /* 禁止自动睡眠，否则过几秒 I2C 无应答 */
    if (wr_reg(CST816T_REG_DISAUTO, 0x01) != CST816T_OK) { return CST816T_ERR_I2C; }

    s_inited = 1U;
    SEGGER_RTT_printf(0, "[TP] CST816T init OK (ChipID=0xB5)\r\n");
    return CST816T_OK;
}

cst816t_err_t cst816t_read(cst816t_data_t *out)
{
    uint8_t b[7];

    if ((out == NULL) || (s_inited == 0U)) {
        return CST816T_ERR_NOT_INIT;
    }

    /* 从 0x00 连续读 7 字节：b[1]=手势 b[2]=手指 b[3..6]=XY */
    if (rd_regs(0x00U, b, 7) != CST816T_OK) {
        return CST816T_ERR_I2C;
    }

    out->gesture = b[1];
    out->fingers = b[2];
    out->x = (uint16_t)(((uint16_t)(b[3] & 0x0FU) << 8) | b[4]);
    out->y = (uint16_t)(((uint16_t)(b[5] & 0x0FU) << 8) | b[6]);
    return CST816T_OK;
}

/* 建二值信号量,中断服务程序：事件发生时发出通知*/    
static SemaphoreHandle_t s_touch_sem = NULL;
static volatile cst816t_data_t s_touch_snap;   /* 触摸事件快照：只写内存，不碰 LVGL */

void cst816t_handler_init(void)
{
  s_touch_sem  = xSemaphoreCreateBinary(); 
  if(s_touch_sem == NULL)
  {
    SEGGER_RTT_printf(0, "[ERR] s_touch_sem create failed (heap?)\r\n");
    configASSERT(s_touch_sem != NULL);    //检查 s_touch_sem 这个信号量句柄不是 NULL
  }
}

void cst816t_handler_notify(void)          /* ISR 里调 */
{
    BaseType_t woken = pdFALSE;

    if (s_touch_sem != NULL) {
        xSemaphoreGiveFromISR(s_touch_sem, &woken);
        portYIELD_FROM_ISR(woken);         /* ← 如果唤醒了更高优先级任务，立刻切 */
    }
}
uint8_t cst816t_wait_event(uint32_t time_ms)
{
    if (s_touch_sem == NULL)    return 0;
    return (xSemaphoreTake(s_touch_sem, pdMS_TO_TICKS(time_ms)) == pdTRUE) ? 1U : 0U ;
}

/* 临时验证开关：1 = 每收到一次中断事件打一行（验完改 0） */
#define TP_TRACE 0

void cst816t_poll_update(void)
{
    cst816t_data_t d;

    if (cst816t_read(&d) == CST816T_OK) {
        s_touch_snap = d;                           /* 只写内存，不碰 LVGL */
#if TP_TRACE
        SEGGER_RTT_printf(0, "[TP-IRQ] x=%u y=%u f=%u g=0x%02X\r\n",
                          (unsigned)d.x, (unsigned)d.y,
                          (unsigned)d.fingers, (unsigned)d.gesture);
#endif
    }
}

cst816t_data_t cst816t_get_snapshot(void)
{
    return s_touch_snap;                            /* 只读内存，不碰 LVGL */
}
