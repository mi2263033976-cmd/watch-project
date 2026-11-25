/**
  ******************************************************************************
  * @file    lcd.c
  * @brief   1.69" P169H002 (ST7789, 240x280, SPI) 最小驱动 —— W1 探路版
  * @note    ★ 本文件与教学资源 Bsp/Disp/ST7789 的写法保持一致：
  *          - COLMOD = 0x55（16bit RGB565）
  *          - MADCTL = 0x00（不镜像；0xC0 = MX|MY 是 180° 翻转）
  *          - 每次传输都包 CS（拉低→发→拉高），不常低
  *          - 偏移 X=0 / Y=20（对应 240x280 + ROTATION 0）
  *          - SPI Mode 3（CPOL=High, CPHA=2Edge）
  ******************************************************************************
  */
#include "lcd.h"
#include "spi.h"        /* CubeMX 生成：hspi1 */
#include "SEGGER_RTT.h" /* 只为打印填色耗时（W10 刷新策略会用到） */

/* ============ ① 引脚操作宏（对应 CubeMX 里的 User Label）============ */
#define CS_L()    HAL_GPIO_WritePin(LCD_CS_GPIO_Port,  LCD_CS_Pin,  GPIO_PIN_RESET)
#define CS_H()    HAL_GPIO_WritePin(LCD_CS_GPIO_Port,  LCD_CS_Pin,  GPIO_PIN_SET)
#define DC_CMD()  HAL_GPIO_WritePin(LCD_DC_GPIO_Port,  LCD_DC_Pin,  GPIO_PIN_RESET)  /* DC=0 命令 */
#define DC_DATA() HAL_GPIO_WritePin(LCD_DC_GPIO_Port,  LCD_DC_Pin,  GPIO_PIN_SET)    /* DC=1 数据 */
#define RST_L()   HAL_GPIO_WritePin(LCD_RST_GPIO_Port, LCD_RST_Pin, GPIO_PIN_RESET)
#define RST_H()   HAL_GPIO_WritePin(LCD_RST_GPIO_Port, LCD_RST_Pin, GPIO_PIN_SET)

/* ============ ② 发命令 / 发数据（各自独立包 CS，照教学资源）============ */
static void LCD_WriteCmd(uint8_t cmd)
{
    CS_L();
    DC_CMD();
    HAL_SPI_Transmit(&hspi1, &cmd, 1, 100);
    CS_H();
}

static void LCD_WriteData(const uint8_t *buf, uint16_t len)
{
    CS_L();
    DC_DATA();
    HAL_SPI_Transmit(&hspi1, (uint8_t *)buf, len, 1000);
    CS_H();
}

/* ============ ③ 设显存窗口（CASET + RASET + RAMWR）============
   ⚠️ 必须加偏移：本屏 240x280，ST7789 显存 240x320，行要 +20
   ⚠️ 分两层：_NoCs 版假定调用者已经把 CS 拉低，而且【结尾不拉高 CS】。
      原因：RAMWR(0x2C) 之后的像素数据必须紧跟着同一个 CS 帧送出去。 */
static void LCD_SetWindow_NoCs(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t p[4];

    x0 = (uint16_t)(x0 + LCD_X_OFFSET);  x1 = (uint16_t)(x1 + LCD_X_OFFSET);
    y0 = (uint16_t)(y0 + LCD_Y_OFFSET);  y1 = (uint16_t)(y1 + LCD_Y_OFFSET);

    DC_CMD();
    p[0] = 0x2A; HAL_SPI_Transmit(&hspi1, p, 1, 100);          /* CASET 定列范围 x0..x1*/
    DC_DATA();
    p[0] = (uint8_t)(x0 >> 8); p[1] = (uint8_t)x0;
    p[2] = (uint8_t)(x1 >> 8); p[3] = (uint8_t)x1;
    HAL_SPI_Transmit(&hspi1, p, 4, 1000);

    DC_CMD();
    p[0] = 0x2B; HAL_SPI_Transmit(&hspi1, p, 1, 100);          /* RASET 定行范围 y0..y1 */
    DC_DATA();
    p[0] = (uint8_t)(y0 >> 8); p[1] = (uint8_t)y0;
    p[2] = (uint8_t)(y1 >> 8); p[3] = (uint8_t)y1;
    HAL_SPI_Transmit(&hspi1, p, 4, 1000);

    DC_CMD();
    p[0] = 0x2C; HAL_SPI_Transmit(&hspi1, p, 1, 100);          /* RAMWR 开始灌像素，指针从 (x0,y0) 开始*/
    DC_DATA();                                                 /* 之后紧跟像素数据 */
}

/* 对外版：自成一套 CS 帧（只设窗口、不灌像素时用得上） */
void LCD_SetWindow(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    CS_L();
    LCD_SetWindow_NoCs(x0, y0, x1, y1);
    CS_H();
}

/* ============ ④ 初始化（顺序/数值完全照教学资源 st7789_init）============ */
void LCD_Init(void)
{
    uint8_t d1[1];
    uint8_t d2[2];
    uint8_t d5[5];
    uint8_t d14[14];

    /* --- 硬件复位：低10ms → 高后等20ms（照教学资源）--- */
    RST_H(); HAL_Delay(10);
    RST_L(); HAL_Delay(10);
    RST_H(); HAL_Delay(20);

    d1[0] = 0x55; LCD_WriteCmd(0x3A); LCD_WriteData(d1, 1);   /* COLMOD: 16bit RGB565 */

    d5[0]=0x0C; d5[1]=0x0C; d5[2]=0x00; d5[3]=0x33; d5[4]=0x33;
    LCD_WriteCmd(0xB2); LCD_WriteData(d5, 5);                 /* PORCTRL */

    d1[0] = 0x00; LCD_WriteCmd(0x36); LCD_WriteData(d1, 1);   /* MADCTL: 0x00 = 不镜像（原 0xC0=MX|MY 是 180° 翻转，导致触摸与显示错位） */

    d1[0]=0x35; LCD_WriteCmd(0xB7); LCD_WriteData(d1, 1);     /* GCTRL   */
    d1[0]=0x19; LCD_WriteCmd(0xBB); LCD_WriteData(d1, 1);     /* VCOMS   */
    d1[0]=0x2C; LCD_WriteCmd(0xC0); LCD_WriteData(d1, 1);     /* LCMCTRL */
    d1[0]=0x01; LCD_WriteCmd(0xC2); LCD_WriteData(d1, 1);     /* VDVVRHEN */
    d1[0]=0x12; LCD_WriteCmd(0xC3); LCD_WriteData(d1, 1);     /* VRHS    */
    d1[0]=0x20; LCD_WriteCmd(0xC4); LCD_WriteData(d1, 1);     /* VDVS    */
    d1[0]=0x0F; LCD_WriteCmd(0xC6); LCD_WriteData(d1, 1);     /* FRCTRL2 */
    d2[0]=0xA4; d2[1]=0xA1; LCD_WriteCmd(0xD0); LCD_WriteData(d2, 2);  /* PWCTRL1 */

    d14[0]=0xD0; d14[1]=0x04; d14[2]=0x0D; d14[3]=0x11; d14[4]=0x13;
    d14[5]=0x2B; d14[6]=0x3F; d14[7]=0x54; d14[8]=0x4C; d14[9]=0x18;
    d14[10]=0x0D; d14[11]=0x0B; d14[12]=0x1F; d14[13]=0x23;
    LCD_WriteCmd(0xE0); LCD_WriteData(d14, 14);               /* PVGAMCTRL */

    d14[0]=0xD0; d14[1]=0x04; d14[2]=0x0C; d14[3]=0x11; d14[4]=0x13;
    d14[5]=0x2C; d14[6]=0x3F; d14[7]=0x44; d14[8]=0x51; d14[9]=0x2F;
    d14[10]=0x1F; d14[11]=0x1F; d14[12]=0x20; d14[13]=0x23;
    LCD_WriteCmd(0xE1); LCD_WriteData(d14, 14);               /* NVGAMCTRL */

    LCD_WriteCmd(0x21);                                       /* INVON  反显 */
    LCD_WriteCmd(0x11);                                       /* SLPOUT 退出睡眠 */
    HAL_Delay(120);                                           /* ★ ST7789 要求 SLPOUT 后 ≥120ms 才能发后续命令 */
    LCD_WriteCmd(0x13);                                       /* NORON  常规显示 */
    LCD_WriteCmd(0x29);                                       /* DISPON 开显示 */
    HAL_Delay(50);
}

/* ============ ⑤ 全屏填色 ============ */
void LCD_FillScreen(uint16_t color)
{
    static uint8_t line[LCD_WIDTH * 2];   /* 一行像素（RGB565 = 2 字节/像素）*/
    uint16_t i, y;
    uint32_t t0;

    for (i = 0U; i < LCD_WIDTH; i++) {
        line[i * 2U]      = (uint8_t)(color >> 8);
        line[i * 2U + 1U] = (uint8_t)(color & 0xFFU);
    }

    t0 = HAL_GetTick();

    /* 关键：窗口 + RAMWR + 所有像素，全程一个 CS 低电平，中间不松 CS */
    CS_L();
    LCD_SetWindow_NoCs(0, 0, LCD_WIDTH - 1, LCD_HEIGHT - 1);
    for (y = 0U; y < LCD_HEIGHT; y++) {
        HAL_SPI_Transmit(&hspi1, line, (uint16_t)sizeof(line), 1000);
    }
    CS_H();

    SEGGER_RTT_printf(0, "[LCD] fill 0x%04X took %u ms\r\n",
                      (unsigned)color, (unsigned)(HAL_GetTick() - t0));
}

/* 背光开关（PWM 以后替换本函数实现） */
void LCD_Backlight(uint8_t on)
{
    if (on) {
        HAL_GPIO_WritePin(LCD_BLK_GPIO_Port, LCD_BLK_Pin, GPIO_PIN_SET);
    } else {
        HAL_GPIO_WritePin(LCD_BLK_GPIO_Port, LCD_BLK_Pin, GPIO_PIN_RESET);
    }
}

/* 画一个 8x16 字符：(x,y) 是这个字符格子的左上角
   bit=1 → 写前景色；bit=0 → 写背景色（整片重写，旧内容会被盖掉） */
void LCD_DrawGlyph(uint16_t x, uint16_t y, const uint8_t *glyph,
                   uint16_t fg, uint16_t bg)
{
    static uint8_t buf[8 * 16 * 2];        /* 8×16 像素 × 2 字节 = 256 B，复用 */
    uint16_t row, col, idx, c;             /* 行号、列号、字节下标、当前颜色 */

    for (row = 0U; row < 16U; row++) {
        for (col = 0U; col < 8U; col++) {
            uint8_t bit = (uint8_t)((glyph[row] >> (7U - col)) & 0x01U);    //取第 col 个点是不是亮的
            c   = bit ? fg : bg;                        // 点亮前景色，不亮就填背景色
            idx = (uint16_t)((row * 8U + col) * 2U);    //塞颜色
            buf[idx]      = (uint8_t)(c >> 8);
            buf[idx + 1U] = (uint8_t)(c & 0xFFU);
        }
    }

    CS_L();
    LCD_SetWindow_NoCs(x, y, (uint16_t)(x + 7U), (uint16_t)(y + 15U));
    HAL_SPI_Transmit(&hspi1, buf, (uint16_t)sizeof(buf), 1000);
    CS_H();
}

/* ============ ⑥ 最小字模表（只要能显示"25.6"「12:30」这类读数）============
   8x16、逐行、MSB 在最左 —— 与 LCD_DrawGlyph 的取位方式一致。
   只放要用的 13 个字符；以后要扩到整张 ASCII，用 95 项 × 16 B 的表替换即可，
   下面的 LCD_DrawString 一行都不用改（它只认"给我一张 8x16 的图"）。 */

/* 全 0 字模：专门用来"只刷背景色"，防残影 */
static const uint8_t glyph_blank[16] = { 0 };

static const uint8_t glyph_digit[10 * 16] = {
    /* '0' */ 0x00, 0x00, 0x00, 0x00, 0x3C, 0x42, 0x46, 0x4A, 0x52, 0x62, 0x42, 0x42, 0x42, 0x3C, 0x00, 0x00,
    /* '1' */ 0x00, 0x00, 0x00, 0x00, 0x18, 0x28, 0x48, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x3F, 0x00, 0x00,
    /* '2' */ 0x00, 0x00, 0x00, 0x00, 0x3C, 0x42, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x40, 0x7E, 0x00, 0x00,
    /* '3' */ 0x00, 0x00, 0x00, 0x00, 0x3C, 0x42, 0x02, 0x02, 0x1C, 0x02, 0x02, 0x02, 0x42, 0x3C, 0x00, 0x00,
    /* '4' */ 0x00, 0x00, 0x00, 0x00, 0x0C, 0x14, 0x24, 0x44, 0x44, 0x7E, 0x04, 0x04, 0x04, 0x04, 0x00, 0x00,
    /* '5' */ 0x00, 0x00, 0x00, 0x00, 0x7E, 0x40, 0x40, 0x7C, 0x02, 0x02, 0x02, 0x42, 0x42, 0x3C, 0x00, 0x00,
    /* '6' */ 0x00, 0x00, 0x00, 0x00, 0x1C, 0x20, 0x40, 0x40, 0x7C, 0x42, 0x42, 0x42, 0x42, 0x3C, 0x00, 0x00,
    /* '7' */ 0x00, 0x00, 0x00, 0x00, 0x7E, 0x02, 0x04, 0x08, 0x10, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00,
    /* '8' */ 0x00, 0x00, 0x00, 0x00, 0x3C, 0x42, 0x42, 0x42, 0x3C, 0x42, 0x42, 0x42, 0x42, 0x3C, 0x00, 0x00,
    /* '9' */ 0x00, 0x00, 0x00, 0x00, 0x3C, 0x42, 0x42, 0x42, 0x3E, 0x02, 0x02, 0x02, 0x42, 0x3C, 0x00, 0x00
};

static const uint8_t glyph_dot[16]   = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x00, 0x00, 0x00, 0x00, 0x30, 0x30, 0x00, 0x00 };
static const uint8_t glyph_colon[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x30, 0x30, 0x00, 0x00, 0x30, 0x30, 0x00, 0x00 };
static const uint8_t glyph_dash[16]  = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };

/* 字符 → 字模指针；表里没有的返回"全 0 字模"（照样刷一次背景，防残影） */
static const uint8_t *LCD_FindGlyph(char c)
{
    switch (c) {
        case '.': return glyph_dot;
        case ':': return glyph_colon;
        case '-': return glyph_dash;
        case ' ': return glyph_blank;
        default:  break;
    }
    if ((c >= '0') && (c <= '9')) {
        return &glyph_digit[(uint16_t)(c - '0') * LCD_FONT_H];
    }
    return glyph_blank;          /* 表外字符 / 中文 / \r 等：只擦不画 */
}

/* ============ ⑦ 区域块写（LVGL flush 用的底层原语）============
   只管"把这一片像素原样搬进这块矩形"，不认识字符、不认识 LVGL。
   pixels 指向 RGB565 数据，长度必须 ≥ 宽 × 高 × 2 字节。
   两个细节：
     · 长度不够 ⇒ 直接返回，宁可不画，也不越界读（越界读会读到别的变量，屏幕乱码甚至 HardFault）；
     · HAL_SPI_Transmit 的 Size 是 uint16_t（上限 65535），所以按 16 KB 分块送。 */
void LCD_BlitArea(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,
                  const uint8_t *pixels, uint32_t len)
{
    uint32_t need;
    uint32_t sent = 0U;

    if ((pixels == NULL) || (x1 < x0) || (y1 < y0)) {
        return;
    }
    need = ((uint32_t)(x1 - x0) + 1U) * ((uint32_t)(y1 - y0) + 1U) * 2U;
    if (len < need) {
        return;                                   /* 数据不够一片，宁可少画 */
    }

    CS_L();
    LCD_SetWindow_NoCs(x0, y0, x1, y1);
    while (sent < len) {
        uint32_t left  = len - sent;
        uint16_t chunk = (uint16_t)((left > 16384U) ? 16384U : left);
        if (HAL_SPI_Transmit(&hspi1, (uint8_t *)pixels + sent, chunk, 1000) != HAL_OK) {
            break;
        }
        sent += chunk;
    }
    CS_H();
}

/* ============ ⑧ 画一行字 ============
   (x,y) = 第一个字符的左上角；返回画完之后的 x（方便接着画别的）。
   两种"收尾"行为，都是课上定过的：
     · 装不下（x + 字宽 > 屏宽，或 y 出界）⇒ 直接停，不再往下画（截断）；
     · 表里没有的字符 ⇒ 用全 0 字模刷一次背景，位置照常前进一格（防残影）。 */
uint16_t LCD_DrawString(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg)
{
    if ((uint16_t)(y + LCD_FONT_H) > LCD_HEIGHT) {
        return x;                                    /* 整行都在屏外，直接不画 */
    }

    while (*s != '\0') {
        if ((uint16_t)(x + LCD_FONT_W) > LCD_WIDTH) {
            break;                                   /* 截断：剩下的字符不画 */
        }
        LCD_DrawGlyph(x, y, LCD_FindGlyph(*s), fg, bg);
        x = (uint16_t)(x + LCD_FONT_ADV);
        s++;
    }
    return x;
}
