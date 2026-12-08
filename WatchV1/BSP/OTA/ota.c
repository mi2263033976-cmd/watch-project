/**
  ******************************************************************************
  * @file    ota.c
  * @brief   M3-1 最小闭环 —— 地基已实现，核心拼块循环留给你填（见 TODO）
  ******************************************************************************
  */
#include "ota.h"
#include "SEGGER_RTT.h"
#include <string.h>
#include <stddef.h>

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


/* ═════════════════════════ M3-2 元数据 ═════════════════════════ */

static ota_meta_t s_meta;          /* 当前选中的记录 */
static uint8_t    s_meta_ok;       /* 1 = s_meta 可信 */
static uint32_t   s_meta_addr;     /* 这条记录存在 A 还是 B（commit 时写另一份） */

/* 前 6 个字段的 CRC16（不覆盖 self_crc 自己） */
static uint32_t meta_self_crc(const ota_meta_t *m)
{
    return (uint32_t)crc16_update(0xFFFFU, (const uint8_t *)m,
                                  (uint16_t)offsetof(ota_meta_t, self_crc));
}

/* magic 对 + self_crc 对 ⇒ 这份记录可信（空扇区全 FF 会被 magic 挡掉） */
static uint8_t meta_is_valid(const ota_meta_t *m)
{
    if (m->magic != OTA_MAGIC) { return 0U; }
    return (meta_self_crc(m) == m->self_crc) ? 1U : 0U;
}

/* 这次该往哪个槽写：正在用的那个不碰 */
uint32_t ota_target_slot(void)
{
    if ((s_meta_ok != 0U) && (s_meta.slot == OTA_SLOT_A_ADDR)) {
        return OTA_SLOT_B_ADDR;
    }
    return OTA_SLOT_A_ADDR;
}

const ota_meta_t *ota_meta_current(void)
{
    return (s_meta_ok != 0U) ? &s_meta : NULL;
}


void ota_meta_init(void)
{
    /* 读 A、读 B，取"合法且 seq 最大"的那份；都不合法就当作没有镜像 */
    s_meta_ok   = 0U;
    s_meta_addr = 0U;

    ota_meta_t meta_a, meta_b;
    uint8_t a_ok = 0U;
    uint8_t b_ok = 0U;
    uint32_t best_addr = 0U;
    const ota_meta_t *best = NULL;

    /* 读失败就当作这份不合法（a_ok/b_ok 保持 0，别让 s_meta 留随机值） */
    if (w25q64_read(OTA_META_A_ADDR, (uint8_t *)&meta_a, (uint16_t)sizeof(meta_a)) == W25Q64_OK) {
        a_ok = meta_is_valid(&meta_a);
    }
    if (w25q64_read(OTA_META_B_ADDR, (uint8_t *)&meta_b, (uint16_t)sizeof(meta_b)) == W25Q64_OK) {
        b_ok = meta_is_valid(&meta_b);
    }

    if (a_ok != 0U) {
        best      = &meta_a;
        best_addr = OTA_META_A_ADDR;
    }
    if ((b_ok != 0U) && ((best == NULL) || (meta_b.seq > best->seq))) {   /* B 更新才覆盖 */
        best      = &meta_b;
        best_addr = OTA_META_B_ADDR;
    }

    if (best != NULL) {
        s_meta      = *best;
        s_meta_addr = best_addr;
        s_meta_ok   = 1U;
        SEGGER_RTT_printf(0, "[OTA] meta: seq=%u slot=0x%06X len=%u crc=0x%04X state=%u inst=0x%08X bc=0x%08X (rec@0x%06X)\r\n",
                          (unsigned)s_meta.seq, (unsigned)s_meta.slot,
                          (unsigned)s_meta.len, (unsigned)s_meta.crc, (unsigned)s_meta.state,
                          (unsigned)s_meta.installed, (unsigned)s_meta.boot_count, (unsigned)s_meta_addr);
    } else {
        SEGGER_RTT_printf(0, "[OTA] meta: none\r\n");
    }
}

w25q64_err_t ota_meta_commit(void)
{
    /* 把"刚收完的这份镜像"写成一条新记录：写到不是当前的那份，写完读回校验 */
    uint32_t target;
    w25q64_err_t rc = W25Q64_OK;
    ota_meta_t  meta, check;

    /* 当前那份全程不动 —— 这样任何时刻都至少有一份是好的 */
    target = (s_meta_addr == OTA_META_A_ADDR) ? OTA_META_B_ADDR : OTA_META_A_ADDR;

    rc = w25q64_sector_erase(target);
    if (rc != W25Q64_OK){
        return rc;
    }

    meta.magic      = OTA_MAGIC;
    meta.seq        = ((s_meta_ok != 0U) ? s_meta.seq : 0U) + 1U;   /* 第一次提交就是 1 */
    meta.slot       = ota_target_slot();                            /* 本次镜像落在哪个槽 */
    meta.len        = s_total;
    meta.crc        = s_crc_rx;
    meta.state      = OTA_STATE_VALID;
    meta.self_crc   = meta_self_crc(&meta);                          /* 必须最后算 */
    meta.installed  = 0xFFFFFFFFUL;                                  /* 未安装：等 bootloader 搬完写 0 */
    meta.boot_count = OTA_BOOT_TRIALS;                               /* 给 3 次试启动额度 */

    rc = w25q64_write(target, (const uint8_t *)&meta, sizeof(meta));
    if (rc != W25Q64_OK){
        return rc;
    }

    rc = w25q64_read(target, (uint8_t *)&check, sizeof(check));
    if (rc != W25Q64_OK){
        return rc;
    }

    if (meta_is_valid(&check) == 0U){                                /* 写进去的和读出来的不一样 */
        return W25Q64_ERR_PARAM;
    }

    s_meta      = check;                 /* 用读回的值，不用原值 */
    s_meta_addr = target;
    s_meta_ok   = 1U;

    return W25Q64_OK;
}


void ota_reset(void)
{
    s_fill   = 0U;
    s_addr   = ota_target_slot();          /* 写到"当前没用"的那个槽 */
    s_total  = 0U;
    s_crc_rx = 0xFFFFU;
    s_err    = W25Q64_OK;

    SEGGER_RTT_printf(0, "[OTA] reset, target slot=0x%06X\r\n", (unsigned)s_addr);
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

/* ═════════════════════════ 步骤 1（已完成） ═════════════════════════ */
w25q64_err_t ota_feed(const uint8_t *data, uint16_t len)
{
    /* 攒进 1 KB 箱，满了就写出去；判据：8 KB 收完 CRC 与 PC 端一致 */
    if (s_err != W25Q64_OK) { return s_err; }
    if ((data == NULL) || (len == 0U)) { return W25Q64_ERR_PARAM; }
    if (((uint32_t)len > (OTA_MAX_SIZE - s_total))) { return W25Q64_ERR_PARAM; }

    while (len > 0)
    {
        uint16_t space = (uint16_t)(OTA_BLOCK_SIZE - s_fill);   /* 箱子还剩多少 */
        uint16_t n = (len < space) ? len : space;               /* 本轮拷多少 */

        memcpy(&s_blk[s_fill], data, n);
        s_crc_rx = crc16_update(s_crc_rx, data, n);             /* 必须在 data 前进之前算 */

        len     -= n;
        s_total += n;
        data    += n;
        s_fill  += n;

        if (s_fill == OTA_BLOCK_SIZE)          /* 箱子满了：写出去，开下一箱 */
        {
            w25q64_err_t rc = flush_block();
            if (rc != W25Q64_OK)
            {
                s_err = rc;                     /* 记错并收手，别带着错继续攒 */
                return s_err;
            }
            s_fill  = 0U;
            s_addr += OTA_BLOCK_SIZE;
        }
    }
    return s_err;
}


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

        rc = w25q64_read(ota_target_slot() + off, rd, (uint16_t)seg);
        if (rc != W25Q64_OK) {
            SEGGER_RTT_printf(0, "[OTA] readback FAIL rc=%d at 0x%06X\r\n",
                              (int)rc, (unsigned)(ota_target_slot() + off));
            return;
        }
        crc_rd = crc16_update(crc_rd, rd, (uint16_t)seg);

        off  += seg;
        left -= seg;
    }

    SEGGER_RTT_printf(0, "[OTA] crc rx=0x%04X rd=0x%04X %s\r\n",
                      (unsigned)s_crc_rx, (unsigned)crc_rd,
                      (s_crc_rx == crc_rd) ? "MATCH" : "MISMATCH");

    /* ③ 校验通过 → 写元数据，这份镜像才算"可用" */
    if (s_crc_rx == crc_rd) {
        rc = ota_meta_commit();
        SEGGER_RTT_printf(0, "[OTA] meta commit: %s\r\n", (rc == W25Q64_OK) ? "OK" : "FAIL");

#if OTA_AUTO_REBOOT
        if (rc == W25Q64_OK) {
            SEGGER_RTT_printf(0, "[OTA] reboot to install...\r\n");
            HAL_Delay(300);                 /* 让日志先出去 */
            NVIC_SystemReset();             /* 重启后由 bootloader 搬运安装 */
        }
#endif
    }
}

/* App 启动成功后调用一次：把 boot_count 清 0（确认这次启动是好的）。
   Flash 只能 1→0，而"清 0"正好是清位，所以一次写完成，不用擦扇区。 */
void ota_boot_confirm(void)
{
    static uint8_t s_done = 0U;
    uint32_t addr;
    uint32_t zero  = 0U;
    uint32_t check = 0xFFFFFFFFUL;

    if ((s_done != 0U) || (s_meta_ok == 0U)) { return; }
    if (s_meta.boot_count == 0U) { s_done = 1U; return; }   /* 早就确认过 */

    addr = s_meta_addr + (uint32_t)offsetof(ota_meta_t, boot_count);
    if (w25q64_write(addr, (const uint8_t *)&zero, sizeof(zero)) != W25Q64_OK) { return; }
    if (w25q64_read(addr, (uint8_t *)&check, sizeof(check)) != W25Q64_OK)      { return; }

    if (check == 0U) {
        s_meta.boot_count = 0U;
        s_done = 1U;
        SEGGER_RTT_printf(0, "[OTA] boot confirmed\r\n");
    }
}
