/**
  ******************************************************************************
  * @file    ota.h
  * @brief   OTA：M3-1 通道（收固件→写外部 Flash→校验）+ M3-2 元数据
  *
  *  外部 Flash 8 MB 布局（与 06-产品级优化清单 / 状态卡一致）：
  *    0x000000~0x001FFF  自检区（selftest 用，正式版要挪走）
  *    0x002000           元数据 A（24 B，占一个扇区）
  *    0x003000           元数据 B（24 B，占一个扇区）
  *    0x010000~0x0FFFFF  资源区（图片/字库，960 KB）
  *    0x100000~0x1FFFFF  OTA 槽 A（1 MB）
  *    0x200000~0x2FFFFF  OTA 槽 B（1 MB）
  ******************************************************************************
  */
#ifndef __OTA_H
#define __OTA_H

#include <stdint.h>
#include "w25q64.h"

/* ---- 槽位与元数据地址 ---- */
#define OTA_META_A_ADDR   0x00002000UL
#define OTA_META_B_ADDR   0x00003000UL

#define OTA_SLOT_A_ADDR   0x00100000UL          /* 镜像槽 A */
#define OTA_SLOT_B_ADDR   0x00200000UL          /* 镜像槽 B */
#define OTA_SLOT_SIZE     (1024UL * 1024UL)     /* 每个槽 1 MB */

#define OTA_BASE_ADDR     OTA_SLOT_A_ADDR       /* 兼容 M3-1 的旧名字 */
#define OTA_BLOCK_SIZE    1024U                 /* 攒够 1 KB 写一次 */
#define OTA_MAX_SIZE      OTA_SLOT_SIZE         /* 单个镜像上限 */

/* ---- 元数据取值 ---- */
#define OTA_MAGIC         0x4F544131UL          /* "OTA1"，不能是 0 或 0xFFFFFFFF */
#define OTA_STATE_INVALID 0U                    /* 无效：没传完 / 校验没过 */
#define OTA_STATE_VALID   1U                    /* 有效：可以搬去内部 Flash */

/* ---- 元数据记录（36 B，9 个 uint32，无填充） ---- */
typedef struct {
    uint32_t magic;        /* 必须等于 OTA_MAGIC */
    uint32_t seq;          /* 单调递增，越大越新 */
    uint32_t slot;         /* 这份镜像在哪个槽（OTA_SLOT_A_ADDR / B） */
    uint32_t len;          /* 镜像字节数 */
    uint32_t crc;          /* 镜像 CRC16（CCITT-FALSE，初值 0xFFFF） */
    uint32_t state;        /* OTA_STATE_INVALID / OTA_STATE_VALID */
    uint32_t self_crc;     /* 前 6 个字段（24 B）的 CRC16；不覆盖自己 */
    uint32_t installed;    /* 0xFFFFFFFF=未装（扇区擦完天然如此）0=已装；不在 self_crc 范围内 */
    uint32_t boot_count;   /* bit31=1 表示"试启动中"，低 3 位 = 剩余试启动次数；0 = 已确认 */
} ota_meta_t;

/* 新装时的初始 boot_count = bit31 | 3 次额度 */
#define OTA_BOOT_TRIALS   0x80000007UL

/* 1 = 把所有串口整帧都当 OTA 数据（验收用）；平时 0，不影响帧统计 */
#define OTA_RECV_ENABLE  1

/* 1 = 元数据提交成功后自动重启进入安装（一键升级）；调试时可改 0 */
#define OTA_AUTO_REBOOT  1

/* 1 = 开机先擦掉元数据 B 扇区，用来验证"一份坏了能否从另一份恢复"（验收专用，平时 0） */
#define OTA_META_ERASE_B_TEST  0

/* ---- M3-1 接收 ---- */
void         ota_reset(void);
w25q64_err_t ota_feed(const uint8_t *data, uint16_t len);
void         ota_finish(void);

/* ---- M3-2 元数据 ---- */
void                ota_meta_init(void);                 /* 上电读一次，选出当前有效记录 */
const ota_meta_t *  ota_meta_current(void);              /* NULL = 没有可用镜像 */
w25q64_err_t        ota_meta_commit(void);               /* 接收成功后写一次元数据（内部用） */
void                ota_boot_confirm(void);              /* App 启动成功后清 boot_count（一次写，无需擦） */

#endif /* __OTA_H */
