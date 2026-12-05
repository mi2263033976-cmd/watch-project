/**
  ******************************************************************************
  * @file    ota.h
  * @brief   M3-1 最小闭环：串口收固件 → 写外部 Flash → 读回校验
  *
  *  数据流：PC 打帧(AA55+LEN+DATA+CRC16) → frame_poll 出整帧 → ota_feed 攒块
  *          → 每满 1 KB 写一次 w25q64_write → ota_finish 刷尾块 + 读回算 CRC
  ******************************************************************************
  */
#ifndef __OTA_H
#define __OTA_H

#include <stdint.h>
#include "w25q64.h"

/* 外部 Flash 里给固件留的起始地址：0x00080000（512 KB 处，避开 0 / 0x1000 自检区） */
#define OTA_BASE_ADDR    0x00080000UL
#define OTA_BLOCK_SIZE   1024U                  /* 攒够 1 KB 写一次，不是每帧都写 */
#define OTA_MAX_SIZE     (1024UL * 1024UL)      /* 第一版先卡 1 MB 上限 */

/* 1 = 把所有串口整帧都当 OTA 数据（M3-1 验收用）；平时 0，不影响帧统计 */
#define OTA_RECV_ENABLE  1

void         ota_reset(void);                        /* 开始一次接收：清游标 */
w25q64_err_t ota_feed(const uint8_t *data, uint16_t len);  /* 喂一段数据 */
void         ota_finish(void);                        /* 收尾：刷尾块 + 读回算 CRC */

#endif /* __OTA_H */
