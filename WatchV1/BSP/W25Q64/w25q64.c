/**
  ******************************************************************************
  * @file    w25q64.c
  * @brief   W25Q64 驱动 —— 地基部分已实现，5 个核心函数留给你填（见每个 TODO）
  ******************************************************************************
  */
#include "w25q64.h"
#include "spi.h"          /* hspi2 */
#include "SEGGER_RTT.h"
#include <string.h>

/* ═════════════════════════ 地基（已实现，直接用） ═════════════════════════ */

/* CS 低有效：拉低 = 选中，拉高 = 结束 */
#define CS_LOW()   HAL_GPIO_WritePin(W25Q64_CS_GPIO_Port, W25Q64_CS_Pin, GPIO_PIN_RESET)
#define CS_HIGH()  HAL_GPIO_WritePin(W25Q64_CS_GPIO_Port, W25Q64_CS_Pin, GPIO_PIN_SET)

/* 发 len 字节，同时收回 len 字节（SPI 全双工：不发就不收） */
static w25q64_err_t spi_txrx(const uint8_t *tx, uint8_t *rx, uint16_t len)
{
    if (HAL_SPI_TransmitReceive(&hspi2, (uint8_t *)tx, rx, len, 100) != HAL_OK) {
        return W25Q64_ERR_SPI;
    }
    return W25Q64_OK;
}

/* 只发不收（回收的字节丢掉） */
static w25q64_err_t spi_send(const uint8_t *tx, uint16_t len)
{
    if (HAL_SPI_Transmit(&hspi2, (uint8_t *)tx, len, 100) != HAL_OK) {
        return W25Q64_ERR_SPI;
    }
    return W25Q64_OK;
}

/* 命令 + 24 位地址 一次发出（调用前 CS 必须已拉低）
   帧格式：[cmd][A23..A16][A15..A8][A7..A0] */
static w25q64_err_t cmd_addr24(uint8_t cmd, uint32_t addr)
{
    uint8_t b[4];

    b[0] = cmd;
    b[1] = (uint8_t)(addr >> 16);
    b[2] = (uint8_t)(addr >> 8);
    b[3] = (uint8_t)addr;
    return spi_send(b, 4);
}

/* 写使能：每次"擦/写"之前都必须发一次，否则命令被芯片忽略（内部 WEL 位） */
static w25q64_err_t write_enable(void)
{
    uint8_t cmd = W25Q_CMD_WRITE_ENABLE;
    w25q64_err_t rc;

    CS_LOW();
    rc = spi_send(&cmd, 1);
    CS_HIGH();
    return rc;
}

/* 等 BUSY 清零；超时返回错误 */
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

/* 读状态寄存器 1 的 bit0（已实现，等你实现步骤2后可复用） */
uint8_t w25q64_is_busy(void)
{
    uint8_t cmd = W25Q_CMD_READ_STATUS1;
    uint8_t st  = 0U;
    uint8_t dummy = 0xFFU;

    CS_LOW();
    (void)spi_send(&cmd, 1);
    (void)spi_txrx(&dummy, &st, 1);
    CS_HIGH();

    return (uint8_t)(st & 0x01U);
}


uint32_t w25q64_read_jedec_id(void)
{
    uint8_t cmd = W25Q_CMD_JEDEC_ID;
    uint8_t id[3] = {0U, 0U, 0U};
    CS_LOW();
    do {
        if(W25Q64_OK != spi_send(&cmd,1)) {
            break;
        }                               
        if(W25Q64_OK != spi_txrx((const uint8_t *)"\xFF\xFF\xFF",id,3))  {
            break;
        }
    } while (0);
    CS_HIGH();
    return ((uint32_t)id[0] << 16)
            | ((uint32_t)id[1] << 8) 
            | (uint32_t)id[2];  

}

/* ═════════════════════════ DMA 读（已完成） ═════════════════════════ */

/* DMA 完成标志：中断置 1、任务等待；volatile 不能省 */
static volatile uint8_t  s_dma_done;
static volatile uint32_t s_dma_err;

/* 正常传完 */
void HAL_SPI_TxRxCpltCallback(SPI_HandleTypeDef *hspi)
{
    if (hspi->Instance == SPI2) {
        s_dma_done = 1U;
    }
}

/* 传输出错：记真因并叫醒等待方，否则会被误判成超时 */
void HAL_SPI_ErrorCallback(SPI_HandleTypeDef *hspi)
{
    if (hspi->Instance == SPI2) {
        s_dma_err  = hspi->ErrorCode;
        s_dma_done = 1U;
    }
}

w25q64_err_t w25q64_read(uint32_t addr, uint8_t *buf, uint16_t len)
{
    /* 命令+地址照旧轮询发；数据段整段交给 DMA
     * 判据：T2/T4/T6/T9/T10 全绿 + T11 ≥700 KB/s
     */
    w25q64_err_t rc = W25Q64_OK;
    uint32_t t0;

    /* ① 参数检查放在 CS 之前：参数错不用碰总线 */
    if ((buf == NULL) || (len == 0U)) {
        return W25Q64_ERR_PARAM;
    }
    if ((addr >= W25Q64_TOTAL_SIZE) || ((uint32_t)len > (W25Q64_TOTAL_SIZE - addr))) {
        return W25Q64_ERR_PARAM;
    }

    CS_LOW();
    do {
        /* ② 命令 + 24 位地址：必须在 CS 拉低之后发 */
        rc = cmd_addr24(W25Q_CMD_READ_DATA, addr);
        if (rc != W25Q64_OK) { break; }

        /* ③ 清掉发命令期间残留的 RXNE/OVR，否则 DMA 把陈旧字节当第 1 个 ⇒ 整体错位 */
        __HAL_SPI_CLEAR_OVRFLAG(&hspi2);

        /* ④ 2 线全双工没有"只收"路径 ⇒ 只能 TransmitReceive，收发同缓冲 */
        s_dma_done = 0U;
        s_dma_err  = 0U;
        if (HAL_OK != HAL_SPI_TransmitReceive_DMA(&hspi2, buf, buf, len)) {
            rc = W25Q64_ERR_SPI;
            break;
        }

        /* ⑤ 等完成，100 ms 上限（4 KB 理论只需 5.2 ms） */
        t0 = HAL_GetTick();
        while (s_dma_done == 0U) {
            if ((HAL_GetTick() - t0) > 100U) {
                (void)HAL_SPI_Abort(&hspi2);
                rc = W25Q64_ERR_TIMEOUT;
                break;
            }
        }

        /* ⑥ 出错回调也会置完成位，必须再判一次，否则错误被当成成功 */
        if (s_dma_err != 0U) {
            rc = W25Q64_ERR_SPI;
            break;
        }
    } while (0);

    CS_HIGH();                        /* 单一出口：CS 一定被拉高 */
    return rc;
}

w25q64_err_t w25q64_sector_erase(uint32_t addr)
{
    /* 擦除 addr 所在的 4 KB 扇区（0x20）；判据 = 擦完读回全 0xFF */
    w25q64_err_t rc = W25Q64_OK;

    /* ① 越界检查：8 MB 外没有存储单元，早退好过让芯片静默处理 */
    if (addr >= W25Q64_TOTAL_SIZE) {
        return W25Q64_ERR_PARAM;
    }

    /* ② 向下对齐 4 KB：芯片只用 bit23..bit12 选扇区，低 12 位丢弃 */
    addr &= ~(W25Q64_SECTOR_SIZE - 1U);

    /* ③ 写使能：0x06 必须单独一次 CS，否则 0x20 被忽略且不报错 */
    rc = write_enable();
    if (rc != W25Q64_OK) {
        return rc;
    }

    /* ④ 发命令：0x20 只是下指令，芯片立即返回，擦除在 CS 拉高后才开始 */
    CS_LOW();
    rc = cmd_addr24(W25Q_CMD_SECTOR_ERASE, addr);
    CS_HIGH();

    if (rc != W25Q64_OK) {
        return rc;
    }

    /* ⑤ 等擦除完成：典型 45 ms、最大 400 ms，超时必须原样传出 */
    return wait_busy(500);
}

w25q64_err_t w25q64_page_program(uint32_t addr, const uint8_t *data, uint16_t len)
{
    w25q64_err_t rc = W25Q64_OK;

    /* ① 三道检查：长度 / 跨页 / 越界，任一不过都不碰总线 */
    if ((data == NULL) || (len == 0U) || (len > W25Q64_PAGE_SIZE)) {
        return W25Q64_ERR_PARAM;
    }
    if (((addr & 0xFFU) + len) > W25Q64_PAGE_SIZE) {
        return W25Q64_ERR_PARAM;
    }
    if ((addr >= W25Q64_TOTAL_SIZE) || ((uint32_t)len > (W25Q64_TOTAL_SIZE - addr))) {
        return W25Q64_ERR_PARAM;
    }

    /* ② 写使能：0x02 前必须 WEL=1，同擦除 */
    rc = write_enable();
    if (rc != W25Q64_OK) {
        return rc;
    }

    /* ③ 命令 + 地址；失败就别发数据了 */
    CS_LOW();
    rc = cmd_addr24(W25Q_CMD_PAGE_PROGRAM, addr);
    if (rc == W25Q64_OK) {
        rc = spi_send(data, len);   /* 一次发完，SPI 是流式的 */
    }
    CS_HIGH();

    if (rc != W25Q64_OK) {
        return rc;
    }

    /* ④ 等写完：典型 0.7 ms、最大 3 ms，超时照传 */
    return wait_busy(100);
}

void w25q64_selftest(void)
{
    static uint8_t wr[W25Q64_PAGE_SIZE];    /* 写图案，static 避免占栈 */
    static uint8_t rd[W25Q64_PAGE_SIZE];    /* 读回比对 */
    const uint32_t addr = 0x000000UL;       /* 固定用 0 号扇区 */
    w25q64_err_t rc;
    uint16_t i;
    uint16_t bad = 0U;
    uint16_t mismatch = 0U;

    /* ① 擦扇区 0 */
    rc = w25q64_sector_erase(addr);
    SEGGER_RTT_printf(0, "[T1] erase      : %s\r\n", (rc == W25Q64_OK) ? "OK" : "FAIL");
    if (rc != W25Q64_OK) { return; }        /* 擦不掉，后面全是白跑 */

    /* ② 读回 256 B，数不是 0xFF 的字节 */
    rc = w25q64_read(addr, rd, W25Q64_PAGE_SIZE);
    if (rc != W25Q64_OK) {
        SEGGER_RTT_printf(0, "[T2] read       : FAIL (rc=%d)\r\n", (int)rc);
        return;
    }
    for (i = 0U; i < W25Q64_PAGE_SIZE; i++) {
        if (rd[i] != 0xFFU) { bad++; }
    }
    SEGGER_RTT_printf(0, "[T2] erased=FF  : non-FF=%u/256 %s\r\n",
                      (unsigned)bad, (bad == 0U) ? "OK" : "FAIL");
    if (bad != 0U) { return; }

    /* ③ 写 256 B 递增图案 0x00..0xFF */
    for (i = 0U; i < W25Q64_PAGE_SIZE; i++) { wr[i] = (uint8_t)i; }
    rc = w25q64_page_program(addr, wr, W25Q64_PAGE_SIZE);
    SEGGER_RTT_printf(0, "[T3] program    : %s\r\n", (rc == W25Q64_OK) ? "OK" : "FAIL");
    if (rc != W25Q64_OK) { return; }

    /* ④ 读回逐字节比对 */
    rc = w25q64_read(addr, rd, W25Q64_PAGE_SIZE);
    if (rc != W25Q64_OK) {
        SEGGER_RTT_printf(0, "[T4] read-back  : FAIL (rc=%d)\r\n", (int)rc);
        return;
    }
    for (i = 0U; i < W25Q64_PAGE_SIZE; i++) {
        if (rd[i] != wr[i]) { mismatch++; }
    }
    SEGGER_RTT_printf(0, "[T4] read-back  : mismatch=%u/256 %s\r\n",
                      (unsigned)mismatch, (mismatch == 0U) ? "OK" : "FAIL");
    if (mismatch != 0U) { return; }

    /* ⑤ AND 语义：写 0x00 → 不擦直接写 0xFF → 应仍是 0x00 */
    wr[0] = 0x00U;
    (void)w25q64_page_program(addr, wr, 1U);
    wr[0] = 0xFFU;
    (void)w25q64_page_program(addr, wr, 1U);
    rc = w25q64_read(addr, rd, 1U);
    SEGGER_RTT_printf(0, "[T5] AND 0xFF   : read=0x%02X (expect 0x00) %s\r\n",
                      (unsigned)rd[0],
                      ((rc == W25Q64_OK) && (rd[0] == 0x00U)) ? "OK" : "FAIL");

    /* ⑥ 通用写层：0x1080 起写 600 B（页不对齐 + 跨 3 页，单扇区内） */
    {
        static uint8_t big_wr[600];
        static uint8_t big_rd[600];
        const uint32_t base = 0x1080UL;
        uint16_t k;
        uint16_t bad6 = 0U;

        for (k = 0U; k < 600U; k++) { big_wr[k] = (uint8_t)(k * 7U + 3U); }
        rc = w25q64_sector_erase(0x1000UL);
        if (rc == W25Q64_OK) { rc = w25q64_write(base, big_wr, 600U); }
        SEGGER_RTT_printf(0, "[T6] write 600B : %s\r\n", (rc == W25Q64_OK) ? "OK" : "FAIL");
        if (rc != W25Q64_OK) {
            SEGGER_RTT_printf(0, "[W25Q] selftest done, busy=%u\r\n",
                              (unsigned)w25q64_is_busy());
            return;
        }

        rc = w25q64_read(base, big_rd, 600U);
        if (rc == W25Q64_OK) {
            for (k = 0U; k < 600U; k++) {
                if (big_rd[k] != big_wr[k]) { bad6++; }
            }
        }
        SEGGER_RTT_printf(0, "[T6] read-back  : mismatch=%u/600 %s\r\n",
                          (unsigned)bad6,
                          ((rc == W25Q64_OK) && (bad6 == 0U)) ? "OK" : "FAIL");
    }

    /* ⑦ update 空白段（同扇区改空白处，不许擦掉邻居） */
    {
        static uint8_t a[512];
        static uint8_t b[16];
        static uint8_t c[16];
        static uint8_t r[512];
        uint16_t k;
        uint16_t bad7 = 0U;
        uint16_t bad8 = 0U;
        uint16_t bad9 = 0U;

        for (k = 0U; k < 512U; k++) { a[k] = (uint8_t)(k * 3U + 0x11U); }
        for (k = 0U; k < 16U;  k++) { b[k] = (uint8_t)(0xF0U + k); }
        for (k = 0U; k < 16U;  k++) { c[k] = (uint8_t)(0x20U + k); }

        rc = w25q64_sector_erase(0x1000UL);
        if (rc == W25Q64_OK) { rc = w25q64_write(0x1000UL, a, 512U); }
        if (rc == W25Q64_OK) { rc = w25q64_update(0x1800UL, b, 16U); }  /* 同扇区空白段 */
        SEGGER_RTT_printf(0, "[T7] update blank: %s\r\n", (rc == W25Q64_OK) ? "OK" : "FAIL");

        if (rc == W25Q64_OK) {
            rc = w25q64_read(0x1000UL, r, 512U);
            for (k = 0U; k < 512U; k++) { if (r[k] != a[k]) { bad7++; } }
        }
        SEGGER_RTT_printf(0, "[T7] neighbor    : diff=%u/512 %s\r\n",
                          (unsigned)bad7, ((rc == W25Q64_OK) && (bad7 == 0U)) ? "OK" : "FAIL");

        /* ⑧ update 非空白段（走 RMW：读 4KB → 改 → 擦 → 写回） */
        if (rc == W25Q64_OK) {
            rc = w25q64_read(0x1800UL, r, 16U);
            for (k = 0U; k < 16U; k++) { if (r[k] != b[k]) { bad8++; } }
        }
        SEGGER_RTT_printf(0, "[T8] blank write : diff=%u/16 %s\r\n",
                          (unsigned)bad8, ((rc == W25Q64_OK) && (bad8 == 0U)) ? "OK" : "FAIL");

        if (rc == W25Q64_OK) { rc = w25q64_update(0x1080UL, c, 16U); }  /* 非空白段 */
        if (rc == W25Q64_OK) { rc = w25q64_read(0x1000UL, r, 512U); }
        for (k = 0U; (rc == W25Q64_OK) && (k < 512U); k++) {
            uint8_t want = ((k >= 0x80U) && (k < 0x90U)) ? c[k - 0x80U] : a[k];
            if (r[k] != want) { bad9++; }
        }
        SEGGER_RTT_printf(0, "[T9] rmw 16B     : diff=%u/512 %s\r\n",
                          (unsigned)bad9, ((rc == W25Q64_OK) && (bad9 == 0U)) ? "OK" : "FAIL");

        /* ⑨ RMW 擦过整扇区后，之前写的空白段数据必须还在 */
        if (rc == W25Q64_OK) { rc = w25q64_read(0x1800UL, r, 16U); }
        {
            uint16_t bad10 = 0U;
            for (k = 0U; (rc == W25Q64_OK) && (k < 16U); k++) {
                if (r[k] != b[k]) { bad10++; }
            }
            SEGGER_RTT_printf(0, "[T10] kept b     : diff=%u/16 %s\r\n",
                              (unsigned)bad10, ((rc == W25Q64_OK) && (bad10 == 0U)) ? "OK" : "FAIL");
        }
    }

    /* ⑪ 读吞吐实测：4 KB 连续读，DWT 周期计数（100 MHz ⇒ 1 µs = 100 拍） */
    {
        static uint8_t blk[4096];
        uint32_t c0, c1, us;

        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;   /* 重复开是幂等的，别处已开也无妨 */
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

        c0  = DWT->CYCCNT;
        rc  = w25q64_read(0x1000UL, blk, 4096U);
        c1  = DWT->CYCCNT;

        us = (c1 - c0) / (SystemCoreClock / 1000000U);
        SEGGER_RTT_printf(0, "[T11] read 4KB   : %u us, %u KB/s (DMA) %s\r\n",
                          (unsigned)us,
                          (us != 0U) ? (unsigned)(4096000U / us) : 0U,
                          (rc == W25Q64_OK) ? "OK" : "FAIL");
    }

    SEGGER_RTT_printf(0, "[W25Q] selftest done, busy=%u\r\n",
                      (unsigned)w25q64_is_busy());
}


/* 通用写入：自动按页拆分，可跨页 / 跨扇区；不做擦除，调用方负责 */
w25q64_err_t w25q64_write(uint32_t addr, const uint8_t *data, uint16_t len)
{
    /* 把 len 字节按页拆成若干段写下去，每段都不跨页
     * 判据：从 0x1080 写 600 字节，读回逐字节一致
     */
    w25q64_err_t rc = W25Q64_OK;
    uint16_t done = 0U;                 /* 缓冲侧：已搬走的字节数 */
    uint16_t seg;                       /* 本轮这一段写多少 */
    uint16_t seg_page;
    uint16_t seg_buf;

    /* ① 参数检查（地基，已给）：空指针 / 零长度 / 越界 */
    if ((data == NULL) || (len == 0U)) {
        return W25Q64_ERR_PARAM;
    }
    if ((addr >= W25Q64_TOTAL_SIZE) || ((uint32_t)len > (W25Q64_TOTAL_SIZE - addr))) {
        return W25Q64_ERR_PARAM;
    }

    /* ② 主循环：每轮只写到本页页尾为止 */
    while (done < len) {
        seg_page = W25Q64_PAGE_SIZE - (addr & 0xFFU);   /* 本页还剩多少：恒 1~256 */
        seg_buf  = len - done;                          /* 缓冲还剩多少：恒 ≥1 */
        seg = (seg_page < seg_buf) ? seg_page : seg_buf;/* 两个上限取小，故 seg 必 ≥1 */

        rc = w25q64_page_program(addr, data + done, seg);   /* flash 从 addr，缓冲从 data+done */
        if (rc != W25Q64_OK) {
            return rc;                  /* 一段失败就收手，别往错的地方写 */
        }

        done += seg;                    /* 缓冲侧游标前进 */
        addr += seg;                    /* flash 侧游标前进；addr == 起始地址 + done 恒成立 */
    }

    return rc;
}

w25q64_err_t w25q64_update(uint32_t addr, const uint8_t *data, uint16_t len)
{
    static uint8_t buf[W25Q64_SECTOR_SIZE];     /* 4 KB 扇区副本，必须 static */
    w25q64_err_t rc = W25Q64_OK;
    uint32_t sector_base;
    uint32_t room;
    uint16_t seg;
    uint16_t i;
    uint8_t  all_ff;

    if ((data == NULL) || (len == 0U)) {
        return W25Q64_ERR_PARAM;
    }
    if ((addr >= W25Q64_TOTAL_SIZE) || ((uint32_t)len > (W25Q64_TOTAL_SIZE - addr))) {
        return W25Q64_ERR_PARAM;
    }

    while (len > 0U) {
        sector_base = addr & ~(W25Q64_SECTOR_SIZE - 1U);        /* 每轮重算 */
        room = (sector_base + W25Q64_SECTOR_SIZE) - addr;       /* 本扇区还能写多少 */
        seg = (uint16_t)((room < len) ? room : len);

        rc = w25q64_read(addr, buf, seg);                       /* 先读这一段 */
        if (rc != W25Q64_OK) { return rc; }

        all_ff = 1U;                                            /* 每轮重置 */
        for (i = 0U; i < seg; i++) {
            if (buf[i] != 0xFFU) { all_ff = 0U; break; }
        }

        if (all_ff) {
            rc = w25q64_write(addr, data, seg);                 /* 空白段直接写 */
            if (rc != W25Q64_OK) { return rc; }
        } else {
            rc = w25q64_read(sector_base, buf, W25Q64_SECTOR_SIZE);
            if (rc != W25Q64_OK) { return rc; }

            memcpy(buf + (addr - sector_base), data, seg);      /* 偏移每轮重算 */

            rc = w25q64_sector_erase(sector_base);
            if (rc != W25Q64_OK) { return rc; }                 /* 擦失败就别写 */

            rc = w25q64_write(sector_base, buf, W25Q64_SECTOR_SIZE);
            if (rc != W25Q64_OK) { return rc; }
        }

        addr += seg; data += seg; len -= seg;
    }

    return rc;
}    



/* ═════════════════════════ 已实现：初始化 ═════════════════════════ */
w25q64_err_t w25q64_init(void)
{
    uint32_t id;

    CS_HIGH();
    HAL_Delay(10);                 /* 上电稳定（tPUW 量级 5 ms） */

    id = w25q64_read_jedec_id();
    SEGGER_RTT_printf(0, "[W25Q] JEDEC ID = 0x%06X (expect 0xEF4017)\r\n", (unsigned)id);

    if (id != W25Q64_JEDEC_ID) {
        SEGGER_RTT_printf(0, "[W25Q] ID mismatch -> check wiring / CS / 3V3\r\n");
        return W25Q64_ERR_ID;
    }
    SEGGER_RTT_printf(0, "[W25Q] init OK, busy=%u\r\n", (unsigned)w25q64_is_busy());
    return W25Q64_OK;
}
