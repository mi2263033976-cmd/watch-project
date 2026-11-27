/**
  ******************************************************************************
  * @file    w25q64.h
  * @brief   W25Q64 SPI NOR Flash 驱动（8 MB = 64 Mbit）
  *
  *  物理特性（决定了 API 的样子）：
  *    · 写只能 1→0，擦才能 0→1  ⇒ 改数据必须先擦
  *    · 擦除最小单位 = 扇区 4 KB（不是字节）
  *    · 页编程一次最多 256 B，且不能跨页（跨页会回卷到页首覆盖！）
  *    · 擦写期间芯片 BUSY，必须等状态寄存器 bit0 清零才能发下一条命令
  *
  *  硬件（CubeMX）：SPI2 = PB13(SCK)/PB14(MISO)/PB15(MOSI)，CS = PB12(GPIO)
  ******************************************************************************
  */
#ifndef __W25Q64_H
#define __W25Q64_H

#include "main.h"
#include <stdint.h>

/* ---- 几何参数 ---- */
#define W25Q64_PAGE_SIZE        256U          /* 页编程上限 */
#define W25Q64_SECTOR_SIZE      4096U         /* 擦除最小单位 */
#define W25Q64_BLOCK_SIZE       65536U        /* 大块擦除 */
#define W25Q64_TOTAL_SIZE       (8U * 1024U * 1024U)

/* ---- 命令 ---- */
#define W25Q_CMD_WRITE_ENABLE   0x06U
#define W25Q_CMD_READ_STATUS1   0x05U
#define W25Q_CMD_READ_DATA      0x03U
#define W25Q_CMD_PAGE_PROGRAM   0x02U
#define W25Q_CMD_SECTOR_ERASE   0x20U         /* 4 KB */
#define W25Q_CMD_BLOCK_ERASE    0xD8U         /* 64 KB */
#define W25Q_CMD_CHIP_ERASE     0xC7U
#define W25Q_CMD_JEDEC_ID       0x9FU         /* 读出 3 字节：厂商 + 容量 */

/* ---- 期望 ID ---- */
#define W25Q64_JEDEC_ID         0xEF4017UL    /* Winbond 0xEF / 0x40=64Mbit / 0x17 */

typedef enum {
    W25Q64_OK = 0,
    W25Q64_ERR_SPI,          /* SPI 传输失败 */
    W25Q64_ERR_ID,           /* JEDEC ID 不符 */
    W25Q64_ERR_TIMEOUT,      /* 等 BUSY 超时 */
    W25Q64_ERR_PARAM,        /* 参数非法（长度 0 / 跨页 / 未对齐） */
} w25q64_err_t;

w25q64_err_t w25q64_init(void);                  /* 上电延时 + 读 ID 校验 */
uint32_t     w25q64_read_jedec_id(void);         /* 0xEF4017 = 正常 */
uint8_t      w25q64_is_busy(void);               /* 1 = 正在擦/写 */

/* ---- 第 3、4 步 ---- */
w25q64_err_t w25q64_read(uint32_t addr, uint8_t *buf, uint16_t len);
w25q64_err_t w25q64_sector_erase(uint32_t addr);                                    /* 擦 4 KB */
w25q64_err_t w25q64_page_program(uint32_t addr, const uint8_t *data, uint16_t len); /* ≤256B 且不跨页 */
void         w25q64_selftest(void);              /* 擦/写/读比对 + AND 语义演示 */

#endif /* __W25Q64_H */
