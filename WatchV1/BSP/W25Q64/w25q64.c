/**
  ******************************************************************************
  * @file    w25q64.c
  * @brief   W25Q64 驱动（第 2 步：只实现"读 JEDEC ID"与 BUSY 查询）
  *
  *  SPI 要点：W25Q64 是"命令 + 地址 + 数据"三段式，全部包在一次 CS 低电平里。
  *  ⚠️ CS 中途抬起同 LCD 一样，会让后续字节被当新命令解析 —— 所以收发一律走
  *     下面这套 cs_low() / ... / cs_high() 的封装。
  ******************************************************************************
  */
#include "w25q64.h"
#include "spi.h"          /* CubeMX 生成：hspi2 */
#include "SEGGER_RTT.h"

/* ---------- CS 控制（低有效） ---------- */
#define CS_LOW()   HAL_GPIO_WritePin(W25Q64_CS_GPIO_Port, W25Q64_CS_Pin, GPIO_PIN_RESET)
#define CS_HIGH()  HAL_GPIO_WritePin(W25Q64_CS_GPIO_Port, W25Q64_CS_Pin, GPIO_PIN_SET)

/* ---------- 底层：单字节收发（发一个字节同时收回一个字节） ---------- */
static w25q64_err_t spi_txrx(const uint8_t *tx, uint8_t *rx, uint16_t len)
{
    if (HAL_SPI_TransmitReceive(&hspi2, (uint8_t *)tx, rx, len, 100) != HAL_OK) {
        return W25Q64_ERR_SPI;
    }
    return W25Q64_OK;
}

static w25q64_err_t spi_send(const uint8_t *tx, uint16_t len)
{
    if (HAL_SPI_Transmit(&hspi2, (uint8_t *)tx, len, 100) != HAL_OK) {
        return W25Q64_ERR_SPI;
    }
    return W25Q64_OK;
}

/* ---------- 读 JEDEC ID：CS低 → 0x9F → 读3字节 → CS高 ---------- */
uint32_t w25q64_read_jedec_id(void)
{
    uint8_t cmd = W25Q_CMD_JEDEC_ID;
    uint8_t id[3] = {0U, 0U, 0U};

    CS_LOW();
    (void)spi_send(&cmd, 1);
    (void)spi_txrx((const uint8_t *)"\xFF\xFF\xFF", id, 3);   /* 发哑字节把数据顶出来 */
    CS_HIGH();

    return ((uint32_t)id[0] << 16) | ((uint32_t)id[1] << 8) | (uint32_t)id[2];
}

/* ---------- 状态寄存器 bit0 = BUSY ---------- */
uint8_t w25q64_is_busy(void)
{
    uint8_t cmd = W25Q_CMD_READ_STATUS1;
    uint8_t st  = 0U;

    CS_LOW();
    (void)spi_send(&cmd, 1);
    (void)spi_txrx((const uint8_t *)"\xFF", &st, 1);
    CS_HIGH();

    return (uint8_t)(st & 0x01U);
}

w25q64_err_t w25q64_init(void)
{
    uint32_t id;

    CS_HIGH();            /* 先确保 CS 是高（不选中） */
    HAL_Delay(10);        /* 上电稳定（数据手册 tPUW 量级 5 ms） */

    id = w25q64_read_jedec_id();
    SEGGER_RTT_printf(0, "[W25Q] JEDEC ID = 0x%06X (expect 0xEF4017)\r\n", (unsigned)id);

    if (id != W25Q64_JEDEC_ID) {
        SEGGER_RTT_printf(0, "[W25Q] ID mismatch -> check wiring / CS / 3V3\r\n");
        return W25Q64_ERR_ID;
    }

    SEGGER_RTT_printf(0, "[W25Q] init OK, busy=%u\r\n", (unsigned)w25q64_is_busy());
    return W25Q64_OK;
}
/* ══════════════════ 第 3、4 步：擦 / 写 / 读 ══════════════════ */

/* 命令 + 24 位地址 一次发出（CS 必须已拉低） */
static w25q64_err_t cmd_addr24(uint8_t cmd, uint32_t addr)
{
    uint8_t b[4];

    b[0] = cmd;
    b[1] = (uint8_t)(addr >> 16);
    b[2] = (uint8_t)(addr >> 8);
    b[3] = (uint8_t)addr;
    return spi_send(b, 4);
}

/* 写使能：每次"擦/写"之前都必须发，否则命令被忽略（芯片内部 WEL 位） */
static w25q64_err_t write_enable(void)
{
    uint8_t cmd = W25Q_CMD_WRITE_ENABLE;

    CS_LOW();
    (void)spi_send(&cmd, 1);
    CS_HIGH();
    return W25Q64_OK;
}

/* 等 BUSY 清零；超时返回错误（擦一个扇区典型 ~45 ms，整片擦可达几十秒） */
static w25q64_err_t wait_busy(uint32_t timeout_ms)
{
    uint32_t t0 = HAL_GetTick();

    while (w25q64_is_busy()) {
        if ((HAL_GetTick() - t0) > timeout_ms) {
            return W25Q64_ERR_TIMEOUT;
        }
    }
    return W25Q64_OK;
}

/* 读任意长度（0x03 read data，地址自动递增，无长度限制） */
w25q64_err_t w25q64_read(uint32_t addr, uint8_t *buf, uint16_t len)
{
    static const uint8_t dummy = 0xFFU;
    uint16_t i;

    if ((buf == NULL) || (len == 0U)) { return W25Q64_ERR_PARAM; }
    if ((addr + len) > W25Q64_TOTAL_SIZE) { return W25Q64_ERR_PARAM; }

    CS_LOW();
    (void)cmd_addr24(W25Q_CMD_READ_DATA, addr);
    for (i = 0U; i < len; i++) {
        (void)spi_txrx(&dummy, &buf[i], 1);       /* 发哑字节顶出时钟 */
    }
    CS_HIGH();
    return W25Q64_OK;
}

/* 擦一个 4 KB 扇区：擦完该扇区全 0xFF */
w25q64_err_t w25q64_sector_erase(uint32_t addr)
{
    w25q64_err_t e;

    addr &= ~(W25Q64_SECTOR_SIZE - 1U);           /* 地址必须落在扇区首，向下对齐 */
    (void)write_enable();

    CS_LOW();
    (void)cmd_addr24(W25Q_CMD_SECTOR_ERASE, addr);
    CS_HIGH();

    e = wait_busy(500U);                         /* 实测几十 ms，给 500 ms 余量 */
    return e;
}

/* 页编程：长度 ≤256 且不得跨页（跨页会回卷到页首覆盖！） */
w25q64_err_t w25q64_page_program(uint32_t addr, const uint8_t *data, uint16_t len)
{
    w25q64_err_t e;

    if ((data == NULL) || (len == 0U) || (len > W25Q64_PAGE_SIZE)) { return W25Q64_ERR_PARAM; }
    if (((addr & (W25Q64_PAGE_SIZE - 1U)) + len) > W25Q64_PAGE_SIZE)  { return W25Q64_ERR_PARAM; }
    if ((addr + len) > W25Q64_TOTAL_SIZE) { return W25Q64_ERR_PARAM; }

    (void)write_enable();

    CS_LOW();
    (void)cmd_addr24(W25Q_CMD_PAGE_PROGRAM, addr);
    (void)spi_send(data, len);
    CS_HIGH();

    e = wait_busy(100U);                         /* 写一页典型 ~0.7 ms */
    return e;
}

/* ══════════════════ 自检：擦 → 读回全 FF → 写 → 读回比对 → AND 演示 ══════════════════ */
void w25q64_selftest(void)
{
    static uint8_t wr[W25Q64_PAGE_SIZE];
    static uint8_t rd[W25Q64_PAGE_SIZE];
    uint16_t i;
    uint8_t bad = 0U;
    w25q64_err_t e;

    SEGGER_RTT_printf(0, "\r\n[W25Q] === selftest start ===\r\n");

    /* ① 擦扇区 0 */
    e = w25q64_sector_erase(0U);
    SEGGER_RTT_printf(0, "[W25Q] erase: %s\r\n", (e == W25Q64_OK) ? "OK" : "FAIL");
    if (e != W25Q64_OK) { return; }

    /* ② 擦完应全 0xFF */
    (void)w25q64_read(0U, rd, W25Q64_PAGE_SIZE);
    for (i = 0U; i < W25Q64_PAGE_SIZE; i++) {
        if (rd[i] != 0xFFU) { bad++; }
    }
    SEGGER_RTT_printf(0, "[W25Q] after erase: %u byte(s) != 0xFF (expect 0)\r\n", (unsigned)bad);

    /* ③ 写一页递增图案 0x00..0xFF */
    for (i = 0U; i < W25Q64_PAGE_SIZE; i++) { wr[i] = (uint8_t)i; }
    e = w25q64_page_program(0U, wr, W25Q64_PAGE_SIZE);
    SEGGER_RTT_printf(0, "[W25Q] page program: %s\r\n", (e == W25Q64_OK) ? "OK" : "FAIL");
    if (e != W25Q64_OK) { return; }

    /* ④ 读回逐字节比对 */
    bad = 0U;
    (void)w25q64_read(0U, rd, W25Q64_PAGE_SIZE);
    for (i = 0U; i < W25Q64_PAGE_SIZE; i++) {
        if (rd[i] != wr[i]) { bad++; }
    }
    SEGGER_RTT_printf(0, "[W25Q] readback: %u byte(s) mismatch (expect 0)\r\n", (unsigned)bad);

    /* ⑤ AND 语义演示：不擦，直接把 0x00 写 0xFF ⇒ 结果仍是 0x00 */
    {
        uint8_t z = 0x00U, f = 0xFFU, back = 0xAAU;

        (void)w25q64_page_program(0U, &z, 1U);        /* addr0 写成 0x00 */
        (void)w25q64_page_program(0U, &f, 1U);        /* 不擦，硬写 0xFF */
        (void)w25q64_read(0U, &back, 1U);
        SEGGER_RTT_printf(0, "[W25Q] AND demo: 0x00 then write 0xFF -> read 0x%02X (expect 0x00)\r\n",
                          (unsigned)back);
    }

    SEGGER_RTT_printf(0, "[W25Q] === selftest done ===\r\n\r\n");
}