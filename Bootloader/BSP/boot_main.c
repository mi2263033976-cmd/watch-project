/**
  ******************************************************************************
  * @file    boot_main.c
  * @brief   Bootloader 主流程：看条子 → 搬家 → 交班
  *
  *  这里的 main() 在 CubeMX 生成的 main.c 里，它做完全部初始化后调用 boot_run()。
  *  boot_run() 一旦调用就**不再返回**（要么跳去 App，要么进恢复模式）。
  ******************************************************************************
  */
#include "main.h"
#include "w25q64.h"
#include "SEGGER_RTT.h"
#include <stddef.h>
#include <string.h>

/* ───────────────────────── 地址与常量 ───────────────────────── */
#define APP_ADDR            0x08004000UL        /* App 的链接地址（必须与 App 工程 IROM1 一致） */
#define APP_RAM_TOP         0x20020000UL        /* 128 KB RAM 的栈顶 */

#define OTA_META_A_ADDR     0x00002000UL        /* 与 App 侧 ota.h 必须完全一致 */
#define OTA_META_B_ADDR     0x00003000UL
#define OTA_MAGIC           0x4F544131UL
#define OTA_STATE_VALID     1UL

#define FLASH_PAGE          1024U               /* 搬运时的临时块 */
#define BOOT_BUF_SIZE       1024U

#define APP_MAX_SIZE        0x7C000UL          /* 496 KB = 512K - 16K */
#define OTA_SLOT_A_ADDR     0x00100000UL
#define OTA_SLOT_B_ADDR     0x00200000UL

/* 临时：1 = 跳过搬运直接跳转（用于验证"交班"这一段，验完必须改回 0） */
#define BOOT_SKIP_COPY      0

/* ───────────────────── 元数据结构（跨工程契约） ───────────────────── */
/* 改动这里必须同步改 App 侧 ota.h，否则两边读出来的字段对不上 */
typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint32_t slot;
    uint32_t len;
    uint32_t crc;
    uint32_t state;
    uint32_t self_crc;
    uint32_t installed;     /* 0xFFFFFFFF=未装 / 0=已装；不在 self_crc 范围内 */
    uint32_t boot_count;    /* bit31=1 试启动中，低 3 位=剩余次数；0=已确认 */
} boot_meta_t;

/* 编译期检查结构大小，防止两边改歪了还浑然不知 */
typedef char boot_meta_size_check[(sizeof(boot_meta_t) == 36U) ? 1 : -1];

#define BOOT_TRIALS   0x80000007UL

/* ─────────────────────────── 元数据读取 ─────────────────────────── */
static uint32_t boot_crc16(uint32_t crc, const uint8_t *buf, uint16_t len)
{
    uint16_t c = (uint16_t)crc;
    uint16_t i;
    uint8_t  b;

    for (i = 0U; i < len; i++) {
        c ^= (uint16_t)((uint16_t)buf[i] << 8U);
        for (b = 0U; b < 8U; b++) {
            c = ((c & 0x8000U) != 0U) ? (uint16_t)((c << 1) ^ 0x1021U) : (uint16_t)(c << 1);
        }
    }
    return (uint32_t)c;
}

static uint8_t boot_meta_valid(const boot_meta_t *m)
{
    if (m->magic != OTA_MAGIC) { return 0U; }
    return (boot_crc16(0xFFFFU, (const uint8_t *)m, (uint16_t)offsetof(boot_meta_t, self_crc))
            == m->self_crc) ? 1U : 0U;
}

/* 读两份元数据，把"合法且 seq 最大"的那份返回；prefer_older=1 时改成取 seq 最小（回滚用）
   *out_addr 带出这条记录在哪个扇区；没有合法记录返回 0 */
static uint8_t boot_meta_pick(boot_meta_t *out, uint32_t *out_addr, uint8_t prefer_older)
{
    boot_meta_t a, b;
    uint8_t a_ok = 0U;
    uint8_t b_ok = 0U;
    uint8_t take_b;

    if (w25q64_read(OTA_META_A_ADDR, (uint8_t *)&a, sizeof(a)) == W25Q64_OK) {
        a_ok = boot_meta_valid(&a);
    }
    if (w25q64_read(OTA_META_B_ADDR, (uint8_t *)&b, sizeof(b)) == W25Q64_OK) {
        b_ok = boot_meta_valid(&b);
    }

    if ((a_ok == 0U) && (b_ok == 0U)) { return 0U; }
    if (a_ok == 0U) { *out = b; *out_addr = OTA_META_B_ADDR; return 1U; }
    if (b_ok == 0U) { *out = a; *out_addr = OTA_META_A_ADDR; return 1U; }

    take_b = (prefer_older != 0U) ? (b.seq < a.seq) : (b.seq > a.seq);
    if (take_b != 0U) { *out = b; *out_addr = OTA_META_B_ADDR; }
    else              { *out = a; *out_addr = OTA_META_A_ADDR; }
    return 1U;
}

/* 往外部 Flash 的元数据记录里"写一个字段"（只能 1→0；失败返回 0） */
static uint8_t boot_set_field(uint32_t meta_addr, uint16_t offset, uint32_t value)
{
    uint32_t addr  = meta_addr + offset;
    uint32_t check = 0xFFFFFFFFUL;

    if (w25q64_write(addr, (const uint8_t *)&value, sizeof(value)) != W25Q64_OK) { return 0U; }
    if (w25q64_read(addr, (uint8_t *)&check, sizeof(check)) != W25Q64_OK)        { return 0U; }

    return (check == value) ? 1U : 0U;
}

/* ───────────────────── 搬家：外部 Flash → 内部 Flash ───────────────────── */

/**
  * @brief  把外部 Flash 里的镜像搬到内部 Flash 的 App 区
  * @param  src   外部 Flash 里的起始地址（记录的 slot 字段）
  * @param  len   镜像字节数
  * @param  crc   期望的 CRC16（来自元数据）
  * @return 1 = 成功，0 = 失败
  *
  * 判据：擦 Sector1~7 → 按 1 KB 读搬 → 写进内部（按 32 位字）→ 读回内部算 CRC 比对
  */

static uint8_t boot_copy_image(uint32_t src, uint32_t len,uint32_t crc)
{
    static uint8_t buf[BOOT_BUF_SIZE];
    uint32_t pm = 0U;                       /* 用来记住进入前的中断状态 */
    uint32_t pageError = 0U;                /* 擦除失败的页号 */ 
    FLASH_EraseInitTypeDef erase = {0};
    uint32_t word;
    uint32_t off = 0U;
    uint32_t crc_check = 0xFFFFU;           /* 计算值，初值必须和 App 侧一致 */

    if ((len == 0U) || (len > APP_MAX_SIZE - 4U))             { return 0U; }
    if ((src != OTA_SLOT_A_ADDR) && (src != OTA_SLOT_B_ADDR)) { return 0U; }
    if((uint32_t)len > (W25Q64_TOTAL_SIZE - src))             { return 0U; }

    pm = __get_PRIMASK();     // 先记住"进来之前中断是开还是关"
    __disable_irq();          // 关
    HAL_FLASH_Unlock();       // 解锁

    erase.TypeErase     = FLASH_TYPEERASE_SECTORS; // 按扇区擦
    erase.Sector        = FLASH_SECTOR_1;          // 起始扇区号,APP起点
    erase.NbSectors     = 7U;                      // 从起始扇区开始，连续擦7个
    erase.VoltageRange  = FLASH_VOLTAGE_RANGE_3;   // 电压范围 2.7~3.6V 并行位宽 32

    if (HAL_FLASHEx_Erase(&erase, &pageError) != HAL_OK) {      // 擦除 APP 区
        __set_PRIMASK(pm);
        HAL_FLASH_Lock();
        return 0U;
    }
    __set_PRIMASK(pm);     // 恢复成进入前的状态

    while (off < len)       //这一次搬多少,
    {
        //在“剩下的量”和“一个块的大小”之间取较小的那个
        uint32_t n = ((len - off) < BOOT_BUF_SIZE) ? (len - off) : BOOT_BUF_SIZE;
        uint32_t k,i;

        //从外部 Flash 读 n 字节到 buf
        if(W25Q64_OK != w25q64_read(src + off,buf,(uint16_t)n))  {
            SEGGER_RTT_printf(0, "[BOOT] read fail at 0x%06X\r\n", (unsigned)(src + off));
            HAL_FLASH_Lock();
            return 0U;
        }  
        k = n;
        while ((k & 3U) != 0U) {  // 补齐到 4 的倍数
            buf[k++] = 0xFFU;
        }

        pm = __get_PRIMASK();     // 先记住"进来之前中断是开还是关"
        __disable_irq();          // 关

         for (i = 0; i < k; i += 4)
        {
            memcpy(&word, &buf[i],4);  //把 buf 中的 4 个字节拼成一个 uint32;
            if(HAL_OK != HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD,APP_ADDR + off + i,(uint64_t)word))
            {
                __set_PRIMASK(pm);
                HAL_FLASH_Lock();
                return 0U;
            }
        }
        __set_PRIMASK(pm);     // 恢复成进入前的状态

        /* 写完这一块之后，再从内部 Flash 读回来算 CRC（必须写在写之后） */
        crc_check = boot_crc16(crc_check, (const uint8_t *)(APP_ADDR + off), (uint16_t)n);

        off += n;
    }

    HAL_FLASH_Lock();         // 锁

    return (crc_check == crc) ? 1U : 0U;  // 校验的是"写进内部 Flash 的东西"
}

/* ─────────────────── 跳转：交给 App ─────────────────── */

/**
  * @brief  跳到 App（0x08004000 处的 Reset_Handler）
  *
  * 跳之前必须做齐：sp 合法 → 关中断 → 停 SysTick → 清 NVIC → 换 VTOR → 换 MSP
  * 跳过去不会返回；sp / pc 非法则 return，由调用方进恢复模式
  */
static void boot_jump_to_app(void)
{
    uint32_t sp = *(volatile uint32_t *)APP_ADDR;
    uint32_t pc = *(volatile uint32_t *)(APP_ADDR + 4U);
    uint32_t i;

    /* 栈顶必须落在 SRAM 里；App 没烧时这里是 0xFFFFFFFF */
    if ((sp < 0x20000000UL) || (sp > 0x20020000UL)) { return; }

    /* 入口地址必须落在 App 区内 */
    if ((pc < APP_ADDR) || (pc >= 0x08080000UL)) { return; }

    __disable_irq();
    SysTick->CTRL = 0U;                     /* 停计数器 */
    SysTick->LOAD = 0U;                     /* 重装载值 */
    SysTick->VAL  = 0U;                     /* 当前计数值 */

    /* 关掉全部外部中断，并清掉"已经发生但还没处理"的挂起标志 */
    for (i = 0U; i < 8U; i++)               /* 8 = CMSIS 上限（8×32 = 256 个中断号） */
    {
        NVIC->ICER[i] = 0xFFFFFFFFUL;
        NVIC->ICPR[i] = 0xFFFFFFFFUL;
    }

    SCB->VTOR = APP_ADDR;

    __set_MSP(sp);

    /* 恢复"刚复位"的现场：PRIMASK 在擦写 Flash 时被关掉过，App 不会主动打开它。
       放在最后一步 —— 此时 NVIC 已全关、SysTick 已停，开中断不会立刻进任何 ISR。 */
    __set_PRIMASK(0U);

    __DSB();                                /* 等前面的写落地 */
    __ISB();                                /* 清流水线，后面的取指用新状态 */

    ((void (*)(void))pc)();
    for (;;) { }                            /* 走不到这里 */
}

/* ──────────────────────── 恢复模式（最后一道防线） ──────────────────────── */
static void boot_recovery_mode(void)
{
    SEGGER_RTT_printf(0, "[BOOT] recovery mode: no usable image\r\n");
    
    for (;;) {
        HAL_Delay(500);                       /* 正式版这里等串口/BLE 收新固件 */
        SEGGER_RTT_printf(0, "[BOOT] waiting for firmware...\r\n");
    }
}

/* ─────────────────────────── 主流程 ─────────────────────────── */
void boot_run(void)
{
    boot_meta_t meta;
    uint32_t    meta_addr = 0U;

    SEGGER_RTT_printf(0, "[BOOT] start, app_addr=0x%08X\r\n", (unsigned)APP_ADDR);

    /* ① 看条子 */
    if ((boot_meta_pick(&meta, &meta_addr, 0U) == 0U) || (meta.state != OTA_STATE_VALID)) {
        boot_recovery_mode();                 /* 没有合法记录 → 不冒险跳 */
    }

    SEGGER_RTT_printf(0, "[BOOT] meta seq=%u slot=0x%06X len=%u crc=0x%04X inst=0x%08X bc=0x%08X\r\n",
                      (unsigned)meta.seq, (unsigned)meta.slot, (unsigned)meta.len,
                      (unsigned)meta.crc, (unsigned)meta.installed, (unsigned)meta.boot_count);

#if BOOT_SKIP_COPY
    SEGGER_RTT_printf(0, "[BOOT] SKIP_COPY=1, 不搬，直接跳\n");
#else
    /* ② 搬家：只有"未安装"才搬（已装则秒起） */
    if (meta.installed != 0x00000000UL) {
        if (boot_copy_image(meta.slot, meta.len, meta.crc) == 0U) {
            SEGGER_RTT_printf(0, "[BOOT] copy FAILED -> recovery\r\n");
            boot_recovery_mode();
        }
        (void)boot_set_field(meta_addr, (uint16_t)offsetof(boot_meta_t, installed), 0U);
        SEGGER_RTT_printf(0, "[BOOT] installed OK\r\n");
    }

    /* ③ 试启动计数：bit31=1 表示还没被 App 确认；低 3 位是剩余次数 */
    if ((meta.boot_count & 0x80000000UL) != 0UL) {
        if ((meta.boot_count & 0x07UL) != 0UL) {
            (void)boot_set_field(meta_addr, (uint16_t)offsetof(boot_meta_t, boot_count),
                                 meta.boot_count & (meta.boot_count - 1UL));   /* 清最低置位 = 用掉一次 */
            SEGGER_RTT_printf(0, "[BOOT] trial, left=0x%X\r\n", (unsigned)(meta.boot_count & 0x07UL));
        } else {
            /* 额度耗尽 → 回滚：装另一槽（seq 更小的那份），并把坏的这条作废 */
            boot_meta_t old;
            uint32_t    old_addr = 0U;

            SEGGER_RTT_printf(0, "[BOOT] boot count exhausted -> rollback\r\n");
            if ((boot_meta_pick(&old, &old_addr, 1U) == 0U) ||
                (old.state != OTA_STATE_VALID) || (old_addr == meta_addr)) {
                boot_recovery_mode();
            }
            if (boot_copy_image(old.slot, old.len, old.crc) == 0U) { boot_recovery_mode(); }
            (void)boot_set_field(old_addr, (uint16_t)offsetof(boot_meta_t, installed), 0U);
            /* 把"跑不起来"的那条记录 state 写成 0（INVALID）：1→0 合法，且会顺带破坏它的 self_crc */
            (void)boot_set_field(meta_addr, (uint16_t)offsetof(boot_meta_t, state), 0U);
            SEGGER_RTT_printf(0, "[BOOT] rolled back to seq=%u\r\n", (unsigned)old.seq);
        }
    }
#endif

    /* ③ 交班 */
    SEGGER_RTT_printf(0, "[BOOT] jumping to app\r\n");
    boot_jump_to_app();

    /* 正常情况下走不到这里 */
    boot_recovery_mode();
}
