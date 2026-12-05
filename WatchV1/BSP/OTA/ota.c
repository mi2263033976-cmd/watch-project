/**
  ******************************************************************************
  * @file    ota.c
  * @brief   M3-1 最小闭环 —— 地基已实现，核心拼块循环留给你填（见 TODO）
  ******************************************************************************
  */
#include "ota.h"
#include "SEGGER_RTT.h"
#include <string.h>

/* ═════════════════════════ 状态（一次接收会话） ═════════════════════════ */
static uint8_t      s_blk[OTA_BLOCK_SIZE];   /* 1 KB 拼装缓冲，static 进 .bss */
static uint16_t     s_fill;                  /* 当前块已攒多少字节 */
static uint32_t     s_addr;                  /* 下一块写到哪个地址 */
static uint32_t     s_total;                 /* 已收总字节数 */
static uint16_t     s_crc_rx;                /* 收到数据的 CRC（增量算） */
static w25q64_err_t s_err;                   /* 第一个错误；一旦出错不再往下写 */

/* CRC-16/CCITT-FALSE 增量版：初值传 0xFFFF；分段时把上一段的结果传进来 */
static uint16_t crc16_update(uint16_t crc, const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    uint8_t  b;

    for (i = 0U; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)buf[i] << 8U);
        for (b = 0U; b < 8U; b++) {
            crc = ((crc & 0x8000U) != 0U) ? (uint16_t)((crc << 1) ^ 0x1021U)
                                          : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

/* ═════════════════════════ 地基（已实现） ═════════════════════════ */

void ota_reset(void)
{
    s_fill   = 0U;
    s_addr   = OTA_BASE_ADDR;
    s_total  = 0U;
    s_crc_rx = 0xFFFFU;
    s_err    = W25Q64_OK;

    SEGGER_RTT_printf(0, "[OTA] reset, base=0x%06X\r\n", (unsigned)OTA_BASE_ADDR);
}

/* 把攒满的一块写进 Flash；块首正好落在扇区边界时先擦整扇区 */
static w25q64_err_t flush_block(void)
{
    w25q64_err_t rc;

    if ((s_addr & (W25Q64_SECTOR_SIZE - 1U)) == 0U) {
        rc = w25q64_sector_erase(s_addr);
        if (rc != W25Q64_OK) { return rc; }
    }
    return w25q64_write(s_addr, s_blk, OTA_BLOCK_SIZE);
}

/* ═════════════════════════ 步骤 1（你来写） ═════════════════════════ */
w25q64_err_t ota_feed(const uint8_t *data, uint16_t len)
{
    /* TODO：把 data 里的 len 字节攒进 s_blk，攒满 1 KB 就 flush 出去
     *
     * 【要做什么】
     *   循环：算本轮能拷多少 → memcpy 进 s_blk → 推进四个量
     *   满了就调 flush_block()，成功后 s_addr += OTA_BLOCK_SIZE、s_fill 归零
     *
     * 【注意】
     *   · 本轮能拷多少 = min(块里剩的空间, 这次还剩的数据)
     *   · 要推进的四个量：s_blk 的填充位、data、len、s_total；CRC 用 crc16_update 攒
     *   · 任一次 flush 失败 → 记进 s_err 并立刻返回，别继续攒
     *   · 越界：s_total + len > OTA_MAX_SIZE 直接返回 W25Q64_ERR_PARAM
     *
     * 【判据】8 KB 假固件收完，ota_finish 打印的 CRC 与 PC 端一致
     */
    if (s_err != W25Q64_OK) { return s_err; }
    if ((data == NULL) || (len == 0U)) { return W25Q64_ERR_PARAM; }
    if (((uint32_t)len > (OTA_MAX_SIZE - s_total))) { return W25Q64_ERR_PARAM; }

    /* ── 下面这段你来写 ── */
    while (len > 0)
    {
        uint16_t space = (uint16_t)(OTA_BLOCK_SIZE - s_fill);
        uint16_t n = (len < space) ? len : space;

        memcpy(&s_blk[s_fill],data,n);
        s_crc_rx = crc16_update(s_crc_rx, data, n);

        len     -= n;
        s_total += n;
        data    += n;
        s_fill  += n;

        if(s_fill == OTA_BLOCK_SIZE)
        {
            w25q64_err_t rc = flush_block();
            if(rc != W25Q64_OK)
            {
                s_err = rc;
                return s_err;
            }
            s_fill = 0U;
            s_addr += OTA_BLOCK_SIZE;
        }
    }
    return s_err;
}

/* ═════════════════════════ 收尾（已实现） ═════════════════════════ */
void ota_finish(void)
{
    static uint8_t rd[32];
    w25q64_err_t rc;
    uint32_t left;
    uint32_t off = 0U;
    uint16_t crc_rd = 0xFFFFU;

    if (s_err != W25Q64_OK) {
        SEGGER_RTT_printf(0, "[OTA] aborted, err=%d total=%u\r\n",
                          (int)s_err, (unsigned)s_total);
        return;
    }

    /* ① 尾块不足 1 KB 也要写出去；若它正好是一个新扇区的开头，得先擦 */
    if (s_fill > 0U) {
        if ((s_addr & (W25Q64_SECTOR_SIZE - 1U)) == 0U) {
            rc = w25q64_sector_erase(s_addr);
            if (rc != W25Q64_OK) {
                SEGGER_RTT_printf(0, "[OTA] tail erase FAIL rc=%d\r\n", (int)rc);
                return;
            }
        }
        rc = w25q64_write(s_addr, s_blk, s_fill);
        if (rc != W25Q64_OK) {
            SEGGER_RTT_printf(0, "[OTA] tail write FAIL rc=%d\r\n", (int)rc);
            return;
        }
        s_addr  += s_fill;
        s_fill   = 0U;
    }

    SEGGER_RTT_printf(0, "[OTA] recv done, total=%u, next=0x%06X\r\n",
                      (unsigned)s_total, (unsigned)s_addr);

    /* ② 从 Flash 读回来重算 CRC —— 校验的是"存进去的东西" */
    left = s_total;
    while (left > 0U) {
        uint32_t seg = (left < sizeof(rd)) ? left : (uint32_t)sizeof(rd);

        rc = w25q64_read(OTA_BASE_ADDR + off, rd, (uint16_t)seg);
        if (rc != W25Q64_OK) {
            SEGGER_RTT_printf(0, "[OTA] readback FAIL rc=%d at 0x%06X\r\n",
                              (int)rc, (unsigned)(OTA_BASE_ADDR + off));
            return;
        }
        crc_rd = crc16_update(crc_rd, rd, (uint16_t)seg);

        off  += seg;
        left -= seg;
    }

    SEGGER_RTT_printf(0, "[OTA] crc rx=0x%04X rd=0x%04X %s\r\n",
                      (unsigned)s_crc_rx, (unsigned)crc_rd,
                      (s_crc_rx == crc_rd) ? "MATCH" : "MISMATCH");
}
