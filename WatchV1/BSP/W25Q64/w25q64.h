/**
  ******************************************************************************
  * @file    w25q64.h
  * @brief   W25Q64 SPI NOR Flash（8 MB / 64 Mbit）
  *
  *  物理铁律（决定了 API 的形状）：
  *    1. 写只能 1→0（写 = 按位与），擦才能 0→1  ⇒ 改数据必须先擦
  *    2. 擦除最小单位 = 扇区 4 KB
  *    3. 页编程一次 ≤256 B，且不能跨页（跨页会回卷覆盖页首）
  *    4. 擦/写期间芯片 BUSY，必须等状态寄存器 bit0 清零才能发下一条命令
  *
  *  硬件（CubeMX）：SPI2 = PB13(SCK)/PB14(MISO)/PB15(MOSI)，CS = PB12(GPIO)
  ******************************************************************************
  */
#ifndef __W25Q64_H
#define __W25Q64_H

#include "main.h"
#include <stdint.h>

/* ---- 几何参数 ---- */
#define W25Q64_PAGE_SIZE        256U
#define W25Q64_SECTOR_SIZE      4096U
#define W25Q64_BLOCK_SIZE       65536U
#define W25Q64_TOTAL_SIZE       (8U * 1024U * 1024U)

/* ---- 命令码 ---- */
#define W25Q_CMD_WRITE_ENABLE   0x06U
#define W25Q_CMD_READ_STATUS1   0x05U
#define W25Q_CMD_READ_DATA      0x03U
#define W25Q_CMD_PAGE_PROGRAM   0x02U
#define W25Q_CMD_SECTOR_ERASE   0x20U   /* 4 KB */
#define W25Q_CMD_BLOCK_ERASE    0xD8U   /* 64 KB */
#define W25Q_CMD_CHIP_ERASE     0xC7U
#define W25Q_CMD_JEDEC_ID       0x9FU

/* ---- 期望 ID ---- */
#define W25Q64_JEDEC_ID         0xEF4017UL   /* Winbond | 64Mbit | 8MB */

typedef enum {
    W25Q64_OK = 0,
    W25Q64_ERR_SPI,          /* SPI 传输失败 */
    W25Q64_ERR_ID,           /* JEDEC ID 不符 */
    W25Q64_ERR_TIMEOUT,      /* 等 BUSY 超时 */
    W25Q64_ERR_PARAM,        /* 参数非法（长度 0 / 跨页 / 越界） */
} w25q64_err_t;

/* ══════════ 已实现（地基，直接用） ══════════ */
w25q64_err_t w25q64_init(void);          /* 上电延时 + 读 ID 校验 */
uint8_t      w25q64_is_busy(void);       /* 1 = 正在擦/写 */

/* ══════════ 已实现（步骤 1~5，2026-11-30 验收全绿） ══════════ */
uint32_t     w25q64_read_jedec_id(void);
w25q64_err_t w25q64_read(uint32_t addr, uint8_t *buf, uint16_t len);
w25q64_err_t w25q64_sector_erase(uint32_t addr);
w25q64_err_t w25q64_page_program(uint32_t addr, const uint8_t *data, uint16_t len);
void         w25q64_selftest(void);

/* ══════════ 待你实现 ══════════ */
w25q64_err_t w25q64_write(uint32_t addr, const uint8_t *data, uint16_t len); /* 自动拆页 */
w25q64_err_t w25q64_update(uint32_t addr, const uint8_t *data, uint16_t len);/* 读-改-写，自动拆页 */
#endif /* __W25Q64_H */
