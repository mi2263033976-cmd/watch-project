/**
  ******************************************************************************
  * @file    cst816t.c
  * @brief   CST816T 触摸驱动实现（I2C3 阻塞 API；不在中断里调用）
  *
  *  ⚠️ 三条硬约束（都是踩过/资料里明写的）：
  *   1) 复位时序：RST 低 10 ms → 高 → 等 ≥50 ms（文档：IC 复位后需 30 ms 以上初始化）
  *   2) 读坐标必须【从 0x00 连续读 7 字节】：分次读会让 X、Y 来自不同时刻（W9 学过的撕裂）
  *   3) 芯片默认会自动睡眠，睡眠时 I2C 无应答 ⇒ 调试期先写 0xFE=1 禁止自动睡眠
  ******************************************************************************
  */
#include "cst816t.h"
#include "i2c.h"        /* CubeMX 生成：hi2c3 */
#include "SEGGER_RTT.h"

static uint8_t s_inited = 0U;

/* 触摸 I2C 引脚（可切换，用于三组对照）：默认 PA8=SCL / PB4=SDA */
static GPIO_TypeDef *s_scl_port = GPIOA;
static uint16_t      s_scl_pin  = GPIO_PIN_8;
static GPIO_TypeDef *s_sda_port = GPIOB;
static uint16_t      s_sda_pin  = GPIO_PIN_4;

/* bit-bang 自证结果（存全局，稍后再打印：启动期 RTT 太密会丢） */
uint8_t g_bb_idle_scl = 0xFFU;
uint8_t g_bb_idle_sda = 0xFFU;
uint8_t g_bb_devices  = 0U;
uint8_t g_bb_first_id = 0U;
uint8_t g_bb_done     = 0U;

/* 诊断结果快照（启动期打印会被 RTT 丢，改为任务里打印） */
uint8_t g_mx_dev[5]   = {0,0,0,0,0};
uint8_t g_mx_first[5] = {0,0,0,0,0};
uint8_t g_wr_ok[3]    = {0,0,0};      /* 写是否成功 */
uint8_t g_rd_ok[3]    = {0,0,0};      /* 读是否成功 */
uint8_t g_rd_val[3]   = {0,0,0};      /* 读回的值 */
uint8_t g_br_aw = 0U, g_br_ar = 0U, g_br_arr = 0U, g_br_id = 0U;

/* ---------- 底层：单寄存器写 / burst 读 ---------- */
static cst816t_err_t wr_reg(uint8_t reg, uint8_t val)
{
    if (HAL_I2C_Mem_Write(&hi2c3, (uint16_t)(CST816T_ADDR7 << 1), reg,
                          I2C_MEMADD_SIZE_8BIT, &val, 1, 50) != HAL_OK) {
        return CST816T_ERR_I2C;
    }
    return CST816T_OK;
}

static cst816t_err_t rd_regs(uint8_t reg, uint8_t *buf, uint16_t len)
{
    if (HAL_I2C_Mem_Read(&hi2c3, (uint16_t)(CST816T_ADDR7 << 1), reg,
                         I2C_MEMADD_SIZE_8BIT, buf, len, 50) != HAL_OK) {
        return CST816T_ERR_I2C;
    }
    return CST816T_OK;
}

/* ---------- 复位：低 10ms → 高 → 等 50ms ---------- */
static void hw_reset(void)
{
    HAL_GPIO_WritePin(TP_RST_GPIO_Port, TP_RST_Pin, GPIO_PIN_RESET);
    HAL_Delay(10);
    HAL_GPIO_WritePin(TP_RST_GPIO_Port, TP_RST_Pin, GPIO_PIN_SET);
    HAL_Delay(50);
}

/* ---------- 总线引脚兜底：正确的 AF + 内部上拉 ----------
   ⚠️ 两个引脚的复用号【不一样】，这是实测踩出来的：
        PA8 = I2C3_SCL → GPIO_AF4_I2C3
        PB4 = I2C3_SDA → GPIO_AF9_I2C3   （不是 AF4！写错就整条总线不通）
   同时把 Pull 设成 PULLUP：CubeMX 的 MspInit 给的是 NOPULL（开漏无上拉）。
   内部上拉只有 30~50 kΩ，短线下够用；真上不来再补 2×4.7 kΩ。
   注意：必须在 HAL_I2C_Init() 之后调用，否则会被 MspInit 覆盖回 NOPULL。 */
static void bus_gpio_fix(void)
{
    GPIO_InitTypeDef gi = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    gi.Mode  = GPIO_MODE_AF_OD;
    gi.Pull  = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_HIGH;

    gi.Alternate = GPIO_AF4_I2C3;
    gi.Pin = s_scl_pin;  HAL_GPIO_Init(s_scl_port, &gi);   /* I2C3_SCL */

    gi.Alternate = GPIO_AF9_I2C3;
    gi.Pin = s_sda_pin;  HAL_GPIO_Init(s_sda_port, &gi);   /* I2C3_SDA */
}

/* ---------- 电平探针：把 PA8/PB4 临时切成输入上拉，读真实电平 ----------
   用途：区分"线被拉低/短路/虚接" 和 "线正常但没设备应答"。
   判据：两根都读到 1 ⇒ 线路本身能拉高（问题在设备端）；
         读到 0 ⇒ 线被拉死在低电平（短路 / 接错 / 上拉完全缺失）。
   读完立刻恢复成 I2C 功能。 */
void cst816t_bus_probe(void)
{
    GPIO_InitTypeDef gi = {0};

    gi.Mode = GPIO_MODE_INPUT;
    gi.Pull = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_HIGH;
    gi.Pin = s_scl_pin;  HAL_GPIO_Init(s_scl_port, &gi);
    gi.Pin = s_sda_pin;  HAL_GPIO_Init(s_sda_port, &gi);
    HAL_Delay(2);

    SEGGER_RTT_printf(0, "[I2C3-PROBE] SCL(PA8)=%u SDA(PB4)=%u  (1=拉得高, 0=被拉低)\r\n",
                      (unsigned)HAL_GPIO_ReadPin(s_scl_port, s_scl_pin),
                      (unsigned)HAL_GPIO_ReadPin(s_sda_port, s_sda_pin));

    bus_gpio_fix();       /* 恢复成 I2C 功能 */
}

/* ---------- 寄存器直读：确认 PA8/PB4 真的被切到 AF4(I2C3) ----------
   为什么要看这个：PB4 是 NJTRST（JTAG 复位脚）。若 JTAG 没关，写 MODER 不生效，
   SDA 仍是输入 ⇒ 起始条件发不出去 ⇒ 表现为 TIMEOUT（而不是 NACK）。
   MODER 期望值 2 = 复用功能；AFR 期望值 4 = AF4。
   读法：MODER 每脚 2 bit；AFR[0] 管 pin0~7、AFR[1] 管 pin8~15，每脚 4 bit。 */
void cst816t_pin_dump(void)
{
    uint32_t pa8_mode  = (GPIOA->MODER >> (8U * 2U)) & 0x3U;
    uint32_t pa8_af    = (GPIOA->AFR[1] >> ((8U - 8U) * 4U)) & 0xFU;
    uint32_t pb4_mode  = (GPIOB->MODER >> (4U * 2U)) & 0x3U;
    uint32_t pb4_af    = (GPIOB->AFR[0] >> (4U * 4U)) & 0xFU;

    SEGGER_RTT_printf(0, "[PIN] PA8: mode=%u(2=AF) af=%u(4=I2C3) | PB4: mode=%u af=%u  (PB4 若是 0/1 说明 JTAG 没关)\r\n",
                      (unsigned)pa8_mode, (unsigned)pa8_af,
                      (unsigned)pb4_mode, (unsigned)pb4_af);
    SEGGER_RTT_printf(0, "[PIN] I2C3 时钟使能位=%u  CR1_SPE=%u  SR2_BUSY=%u\r\n",
                      (unsigned)((RCC->APB1ENR >> 23) & 0x1U),
                      (unsigned)((I2C3->CR1 >> 0) & 0x1U),
                      (unsigned)((I2C3->SR2 >> 1) & 0x1U));
}

/* ---------- 复位极性探针：TRST 拉低/拉高各试一次 ----------
   用途：确认这颗模组的复位是"低有效"还是"高有效"。
   判据：哪一态能读到 ChipID，另一态就是复位态。 */
void cst816t_probe_reset_polarity(void)
{
    uint8_t id = 0U;

    /* —— 状态 A：TRST = 低 —— */
    HAL_GPIO_WritePin(TP_RST_GPIO_Port, TP_RST_Pin, GPIO_PIN_RESET);
    HAL_Delay(50);
    if (rd_regs(CST816T_REG_CHIPID, &id, 1) == CST816T_OK) {
        SEGGER_RTT_printf(0, "[TP-POL] TRST=LOW  -> ACK, ChipID=0x%02X\r\n", (unsigned)id);
    } else {
        SEGGER_RTT_printf(0, "[TP-POL] TRST=LOW  -> no ack (hal_err=0x%02X)\r\n", (unsigned)hi2c3.ErrorCode);
    }
    cst816t_scan();

    /* —— 状态 B：TRST = 高 —— */
    HAL_GPIO_WritePin(TP_RST_GPIO_Port, TP_RST_Pin, GPIO_PIN_SET);
    HAL_Delay(50);
    if (rd_regs(CST816T_REG_CHIPID, &id, 1) == CST816T_OK) {
        SEGGER_RTT_printf(0, "[TP-POL] TRST=HIGH -> ACK, ChipID=0x%02X\r\n", (unsigned)id);
    } else {
        SEGGER_RTT_printf(0, "[TP-POL] TRST=HIGH -> no ack (hal_err=0x%02X)\r\n", (unsigned)hi2c3.ErrorCode);
    }
    cst816t_scan();
}
/* ══════════════════════════════════════════════════════════════════════
 * 软件 I2C（bit-bang）自证：不用 I2C3 外设，纯 GPIO 拉时序再扫一遍
 *   目的：把"MCU 侧（外设/时钟/复用）"和"从机侧（芯片/供电/接线）"彻底分开
 *   判据：能扫到 0x15 ⇒ 硬件 I2C 有问题；也扫不到 ⇒ 从机侧问题
 *   做法：PA8=SCL、PB4=SDA，开漏输出 + 内部上拉（开漏时读 IDR 就是读总线电平）
 * ══════════════════════════════════════════════════════════════════════ */
/* 引脚可配置（为做 A/B/C 三组对照）：默认 PA8=SCL / PB4=SDA */

#define BB_SCL_H()   HAL_GPIO_WritePin(s_scl_port, s_scl_pin, GPIO_PIN_SET)
#define BB_SCL_L()   HAL_GPIO_WritePin(s_scl_port, s_scl_pin, GPIO_PIN_RESET)
#define BB_SDA_H()   HAL_GPIO_WritePin(s_sda_port, s_sda_pin, GPIO_PIN_SET)
#define BB_SDA_L()   HAL_GPIO_WritePin(s_sda_port, s_sda_pin, GPIO_PIN_RESET)
#define BB_SDA_RD()  (HAL_GPIO_ReadPin(s_sda_port, s_sda_pin) != GPIO_PIN_RESET)

static void bb_delay(void)
{
    volatile uint32_t i;
    for (i = 0; i < 120U; i++) { }     /* 约 5~10 µs，10~20 kHz，够慢够稳 */
}

static void bb_pins(void)
{
    GPIO_InitTypeDef gi = {0};
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    gi.Mode  = GPIO_MODE_OUTPUT_OD;
    gi.Pull  = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_HIGH;
    gi.Pin = s_scl_pin;  HAL_GPIO_Init(s_scl_port, &gi);
    gi.Pin = s_sda_pin;  HAL_GPIO_Init(s_sda_port, &gi);
    BB_SCL_H(); BB_SDA_H();
    bb_delay();
}

static void bb_start(void)
{
    BB_SDA_H(); bb_delay();
    BB_SCL_H(); bb_delay();
    BB_SDA_L(); bb_delay();     /* SCL 高时 SDA 下降 = START */
    BB_SCL_L(); bb_delay();
}

static void bb_stop(void)
{
    BB_SDA_L(); bb_delay();
    BB_SCL_H(); bb_delay();
    BB_SDA_H(); bb_delay();     /* SCL 高时 SDA 上升 = STOP */
}

/* 写一个字节，返回 1 = 有 ACK */
static uint8_t bb_write(uint8_t b)
{
    uint8_t i, ack;
    for (i = 0U; i < 8U; i++) {
        if (b & 0x80U) { BB_SDA_H(); } else { BB_SDA_L(); }
        b <<= 1;
        bb_delay();
        BB_SCL_H(); bb_delay();
        BB_SCL_L(); bb_delay();
    }
    BB_SDA_H(); bb_delay();      /* 释放 SDA 交给从机 */
    BB_SCL_H(); bb_delay();
    ack = (uint8_t)(BB_SDA_RD() ? 0U : 1U);   /* 被拉低 = ACK */
    BB_SCL_L(); bb_delay();
    return ack;
}

/* ---------- 三组对照扫描（一次烧录问清"哪两个脚上才有芯片"）----------
   A: PA8/PB4  = 我们按载板 J14 飞的线
   B: PB6/PB4  = OV_Watch 成品工程的接法（SCL 在 PB6）
   C: PB6/PB7  = 已知传感器总线（AHT21 0x38 + MPU6050 0x68）← 对照组，验证 bit-bang 代码本身
   判据：C 扫到 0x38/0x68 ⇒ 代码正确；A/B 都空 ⇒ 触摸侧确实无芯片应答。 */
void cst816t_scan_matrix(void)
{
    struct { const char *name; GPIO_TypeDef *sclp; uint16_t sclpin; GPIO_TypeDef *sdap; uint16_t sdapin; } combo[5] = {
        { "A PA8+PB4", GPIOA, GPIO_PIN_8, GPIOB, GPIO_PIN_4 },
        { "B PB6+PB4", GPIOB, GPIO_PIN_6, GPIOB, GPIO_PIN_4 },
        { "C PB6+PB7", GPIOB, GPIO_PIN_6, GPIOB, GPIO_PIN_7 },
        { "D PB4+PA8 swap", GPIOB, GPIO_PIN_4, GPIOA, GPIO_PIN_8 },
        { "E PB4+PB6 swap", GPIOB, GPIO_PIN_4, GPIOB, GPIO_PIN_6 },
    };
    uint8_t k;

    for (k = 0U; k < 5U; k++) {
        s_scl_port = combo[k].sclp; s_scl_pin = combo[k].sclpin;
        s_sda_port = combo[k].sdap; s_sda_pin = combo[k].sdapin;
        bb_pins();
        HAL_Delay(2);
        g_bb_idle_scl = (uint8_t)HAL_GPIO_ReadPin(s_scl_port, s_scl_pin);
        g_bb_idle_sda = (uint8_t)HAL_GPIO_ReadPin(s_sda_port, s_sda_pin);

        {
            uint8_t a, n = 0U, first = 0U;
            for (a = 0x08U; a < 0x78U; a++) {
                bb_start();
                if (bb_write((uint8_t)(a << 1))) { if (n == 0U) { first = a; } n++; }
                bb_stop();
            }
            g_mx_dev[k] = n; g_mx_first[k] = first;
            SEGGER_RTT_printf(0, "[MATRIX] %s idle=%u/%u devices=%u first=0x%02X\r\n",
                              combo[k].name, (unsigned)g_bb_idle_scl, (unsigned)g_bb_idle_sda,
                              (unsigned)n, (unsigned)first);
        }
    }

    /* 复原成触摸总线 + 硬件 I2C */
    s_scl_port = GPIOA; s_scl_pin = GPIO_PIN_8;
    s_sda_port = GPIOB; s_sda_pin = GPIO_PIN_4;
    bus_gpio_fix();
    (void)HAL_I2C_Init(&hi2c3);
    bus_gpio_fix();
}
/* ---------- 软件 I2C：完整读 ChipID，逐位打印 ACK ----------
   序列：START → 地址W → 寄存器 0xA7 → 重启 → 地址R → 读 1 字节 → NACK → STOP
   用途：扫描只验"地址 ACK"；这里把每一步的 ACK 都打出来，能定位卡在哪。 */
static uint8_t bb_read_byte(uint8_t nack_last)
{
    uint8_t i, v = 0U;

    for (i = 0U; i < 8U; i++) {
        BB_SDA_H(); bb_delay();          /* 释放 SDA，交给从机驱动 */
        BB_SCL_H(); bb_delay();
        v = (uint8_t)(v << 1);
        if (BB_SDA_RD()) { v |= 1U; }
        BB_SCL_L(); bb_delay();
    }
    if (nack_last) { BB_SDA_H(); } else { BB_SDA_L(); }
    bb_delay(); BB_SCL_H(); bb_delay(); BB_SCL_L(); bb_delay();
    BB_SDA_H();
    return v;
}

void cst816t_bitbang_readid(void)
{
    uint8_t ack_w, ack_reg, ack_r, id;

    s_scl_port = GPIOA; s_scl_pin = GPIO_PIN_8;
    s_sda_port = GPIOB; s_sda_pin = GPIO_PIN_4;
    bb_pins();
    HAL_Delay(2);

    bb_start();
    ack_w   = bb_write((uint8_t)(CST816T_ADDR7 << 1));            /* 写地址 */
    ack_reg = bb_write(CST816T_REG_CHIPID);                       /* 寄存器 0xA7 */
    /* 重复起始条件 */
    BB_SDA_H(); bb_delay(); BB_SCL_H(); bb_delay();
    BB_SDA_L(); bb_delay(); BB_SCL_L(); bb_delay();
    ack_r = bb_write((uint8_t)((CST816T_ADDR7 << 1) | 1U));       /* 读地址 */
    id    = bb_read_byte(1U);                                     /* 读 1 字节 + NACK */
    bb_stop();

    g_br_aw = ack_w; g_br_ar = ack_reg; g_br_arr = ack_r; g_br_id = id;
    SEGGER_RTT_printf(0, "[BB-RD] addrW=%s reg=%s addrR=%s id=0x%02X\r\n",
                      ack_w ? "ACK" : "NACK",
                      ack_reg ? "ACK" : "NACK",
                      ack_r ? "ACK" : "NACK",
                      (unsigned)id);

    bus_gpio_fix();
    (void)HAL_I2C_Init(&hi2c3);
    bus_gpio_fix();
}
void cst816t_bitbang_scan(void)
{
    uint8_t a;
    uint8_t n = 0U;

    bb_pins();

    /* 先报告空闲电平：两根都应为 1（上拉） */
    g_bb_idle_scl = (uint8_t)HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_8);
    g_bb_idle_sda = (uint8_t)HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_4);
    SEGGER_RTT_printf(0, "[BB] idle SCL=%u SDA=%u\r\n",
                      (unsigned)g_bb_idle_scl, (unsigned)g_bb_idle_sda);

    for (a = 0x08U; a < 0x78U; a++) {
        bb_start();
        if (bb_write((uint8_t)(a << 1))) {
            SEGGER_RTT_printf(0, "[BB] found 0x%02X\r\n", (unsigned)a);
            if (n == 0U) { g_bb_first_id = a; }
            n++;
        }
        bb_stop();
    }
    g_bb_devices = n;
    g_bb_done = 1U;
    SEGGER_RTT_printf(0, "[BB] bitbang scan done, %u device(s)\r\n", (unsigned)n);

    bus_gpio_fix();     /* 还回硬件 I2C 引脚 */
    (void)HAL_I2C_Init(&hi2c3);
    bus_gpio_fix();
}
/* ---------- 写—读—比对：验证"通信是否真的建立" ----------
   每个寄存器：写一个可辨识的值 → 读回 → 比对。
   三层判据：
     · 写就 NACK       ⇒ 地址阶段没 ACK，通信未建立
     · 写 OK、读 NACK  ⇒ 半通（地址能被认，但读流程有问题）
     · 写 OK、读回相同 ⇒ 通信建立，芯片在正常工作
   ⚠️ 注意：0xFA/0xEE/0xFE 这三个寄存器可写（AN 文档 P7/P10）。 */
void cst816t_write_read_test(void)
{
    static const uint8_t regs[3] = { CST816T_REG_IRQCTL, CST816T_REG_NORSCAN, CST816T_REG_DISAUTO };
    uint8_t i;

    for (i = 0U; i < 3U; i++) {
        const uint8_t wr_val[3] = { 0x71U, 0x02U, 0x01U };
        uint8_t rd_val = 0U;
        HAL_StatusTypeDef w, r;

        w = HAL_I2C_Mem_Write(&hi2c3, (uint16_t)(CST816T_ADDR7 << 1), regs[i],
                              I2C_MEMADD_SIZE_8BIT, (uint8_t *)&wr_val[i], 1, 50);
        r = HAL_I2C_Mem_Read(&hi2c3, (uint16_t)(CST816T_ADDR7 << 1), regs[i],
                             I2C_MEMADD_SIZE_8BIT, &rd_val, 1, 50);

        g_wr_ok[i] = (uint8_t)(w == HAL_OK);
        g_rd_ok[i] = (uint8_t)(r == HAL_OK);
        g_rd_val[i] = rd_val;
        SEGGER_RTT_printf(0, "[TP-WR] reg=0x%02X wr=0x%02X(%s) rd=0x%02X(%s) match=%u err=0x%02X\r\n",
                          (unsigned)regs[i], (unsigned)wr_val[i],
                          (w == HAL_OK) ? "OK" : "FAIL",
                          (unsigned)rd_val,
                          (r == HAL_OK) ? "OK" : "FAIL",
                          (uint8_t)((r == HAL_OK) && (rd_val == wr_val[i])),
                          (unsigned)hi2c3.ErrorCode);
    }
}
/* ---------- 总线扫描：找 0x08~0x77 里有谁应答 ---------- */
void cst816t_scan(void)
{
    uint8_t a;
    uint8_t n = 0U;

    for (a = 0x08U; a < 0x78U; a++) {
        if (HAL_I2C_IsDeviceReady(&hi2c3, (uint16_t)((uint16_t)a << 1), 2, 10) == HAL_OK) {
            SEGGER_RTT_printf(0, "[I2C3] found 0x%02X\r\n", (unsigned)a);
            n++;
        }
    }
    SEGGER_RTT_printf(0, "[I2C3] scan done, %u device(s); hal_err=0x%02X\r\n",
                      (unsigned)n, (unsigned)hi2c3.ErrorCode);
}

/* ---------- 以指定速率读一次 ChipID（诊断用）----------
   用途：区分"上拉弱/速率太高" 和 "接线方向错"。
   判据：100 kHz 超时、10 kHz 能读 ⇒ 上拉弱（补 4.7kΩ）；
         两个速率都超时        ⇒ 更可能是 SCL/SDA 接反 或 芯片没供电。 */
static cst816t_err_t read_id_at_speed(uint32_t hz, uint8_t *id_out)
{
    hi2c3.Init.ClockSpeed = hz;
    if (HAL_I2C_Init(&hi2c3) != HAL_OK) {
        return CST816T_ERR_I2C;
    }
    bus_gpio_fix();          /* Init 之后补 Pull（MspInit 会把它设回 NOPULL） */
    HAL_Delay(2);
    return rd_regs(CST816T_REG_CHIPID, id_out, 1);
}

/* ---------- 总线恢复：把卡住的 BUSY 标志清掉 ----------
   背景（实测）：SR2_BUSY=1 而 SCL/SDA 都是高电平 ⇒ 外设误判"总线忙"，
   之后每次传输都在等 STOP，全部超时（hal_err=0x20）。
   做法（I2C 标准的 bus recovery）：
     1) 关掉 I2C 外设，交出引脚
     2) SCL 当开漏输出、SDA 当输入，看从机有没有把它拉低
     3) 打 9 个时钟脉冲（最多能让从机吐完一个字节并释放 SDA）
     4) 补一个 STOP（SCL 高时 SDA 低→高）
     5) 重新初始化 I2C
   判据：恢复前后打印 SR2_BUSY，应从 1 变 0。 */
static void bus_recover(void)
{
    GPIO_InitTypeDef gi = {0};
    uint8_t i;
    uint32_t busy_before = (I2C3->SR2 >> 1) & 0x1U;

    HAL_I2C_DeInit(&hi2c3);

    /* SCL：开漏输出，先释放为高 */
    gi.Mode  = GPIO_MODE_OUTPUT_OD;
    gi.Pull  = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_HIGH;
    gi.Pin   = GPIO_PIN_8;
    HAL_GPIO_Init(GPIOA, &gi);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8, GPIO_PIN_SET);

    /* SDA：输入上拉，先观察它是不是被从机拉低 */
    gi.Mode = GPIO_MODE_INPUT;
    gi.Pull = GPIO_PULLUP;
    gi.Pin  = GPIO_PIN_4;
    HAL_GPIO_Init(GPIOB, &gi);
    HAL_Delay(1);

    /* 9 个时钟：SCL 低 → 高，循环 */
    for (i = 0U; i < 9U; i++) {
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8, GPIO_PIN_RESET);
        HAL_Delay(1);
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8, GPIO_PIN_SET);
        HAL_Delay(1);
    }

    /* 补 STOP：SCL 保持高，SDA 由低→高 */
    gi.Mode = GPIO_MODE_OUTPUT_OD;
    gi.Pin  = GPIO_PIN_4;
    HAL_GPIO_Init(GPIOB, &gi);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_4, GPIO_PIN_RESET);
    HAL_Delay(1);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8, GPIO_PIN_SET);
    HAL_Delay(1);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_4, GPIO_PIN_SET);
    HAL_Delay(1);

    /* 恢复成 I2C 引脚并重新初始化外设（顺序：先 Init 再修 GPIO，否则被 MspInit 覆盖） */
    (void)HAL_I2C_Init(&hi2c3);
    bus_gpio_fix();

    SEGGER_RTT_printf(0, "[I2C3] bus_recover: BUSY %u -> %u\r\n",
                      (unsigned)busy_before, (unsigned)((I2C3->SR2 >> 1) & 0x1U));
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
    bus_gpio_fix();       /* 先给总线上拉，再复位 */
    hw_reset();
    bus_recover();          /* 清掉可能卡住的 BUSY（实测上电后 BUSY=1） */

    err = cst816t_read_id(&id);
    if (err != CST816T_OK) {
        uint8_t id10 = 0U;
        cst816t_err_t e10;

        SEGGER_RTT_printf(0, "[TP] 100kHz read fail (addr7=0x%02X) hal_err=0x%02X\r\n",
                          CST816T_ADDR7, (unsigned)hi2c3.ErrorCode);

        /* 第二步：降到 10 kHz 再试一次 —— 这一条决定"是速率/上拉问题，还是接线方向问题" */
        e10 = read_id_at_speed(10000U, &id10);
        if (e10 == CST816T_OK) {
            SEGGER_RTT_printf(0, "[TP] 10kHz OK, ChipID=0x%02X\r\n", (unsigned)id10);
            SEGGER_RTT_printf(0, "[TP] => 上拉太弱（内部40k不够）：补 2x4.7k 到 3V3\r\n");
            id = id10;                                  /* 让后面的校验继续走 */
        } else {
            SEGGER_RTT_printf(0, "[TP] 10kHz also fail, hal_err=0x%02X\r\n",
                              (unsigned)hi2c3.ErrorCode);
            SEGGER_RTT_printf(0, "[TP] => 两档都超时：查 SCL/SDA 是否接反、触摸板 VCC 是否有 3.3V\r\n");
            cst816t_pin_dump();      /* 先确认 MCU 侧引脚真的切到 AF4 */
            cst816t_bus_probe();     /* 再看线的电平 */
            cst816t_scan();          /* 最后扫一遍总线，看看到底谁在 */
            return err;
        }
    }
    if (id != CST816T_CHIPID_EXPECT) {
        SEGGER_RTT_printf(0, "[TP] ChipID=0x%02X expect 0xB5\r\n", (unsigned)id);
        return CST816T_ERR_ID;
    }

    /* 报点 + 手势模式：坐标能跟上手（做界面跟随），手势码也能用（左右滑切页） */
    if (wr_reg(CST816T_REG_IRQCTL, 0x71) != CST816T_OK) { return CST816T_ERR_I2C; }
    /* 报点周期 20 ms（单位 10 ms）。默认 1 = 10 ms，这里放慢一点，省一点总线 */
    if (wr_reg(CST816T_REG_NORSCAN, 0x02) != CST816T_OK) { return CST816T_ERR_I2C; }
    /* 调试期禁止自动睡眠：否则过几秒 I2C 无应答，看起来像"触摸坏了" */
    if (wr_reg(CST816T_REG_DISAUTO, 0x01) != CST816T_OK) { return CST816T_ERR_I2C; }

    /* 写回读校验：确认配置真的生效（资料没写默认值，只能读回比对） */
    {
        uint8_t chk = 0U;
        if (rd_regs(CST816T_REG_IRQCTL, &chk, 1) != CST816T_OK) { return CST816T_ERR_I2C; }
        if (chk != 0x71U) {
            SEGGER_RTT_printf(0, "[TP] IRQCTL readback=0x%02X (write 0x71)\r\n", (unsigned)chk);
        }
    }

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
