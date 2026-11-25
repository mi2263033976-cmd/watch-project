/**
  ******************************************************************************
  * @file    lv_port_indev.c
  * @brief   LVGL 输入设备移植层（触摸）
  *
  *  分工：
  *    TouchTask（中断驱动）负责"读芯片" → 写 s_touch_snap（全局快照）
  *    本文件的 read_cb 只负责"搬内存" → 填 LVGL 的坐标与按下状态，零 I2C
  *
  *  为什么 read_cb 里绝不能读 I2C：
  *    它跑在 lv_timer_handler() 的调用栈里（LvglTask），默认每 30 ms 被调一次。
  *    软件 I2C 读 7 字节约 1.3 ms，会直接把刷新节奏（我们现在 max 15 ms）拖垮。
  ******************************************************************************
  */
#include "lv_port_indev.h"
#include "cst816t.h"
#include "lcd.h"
#include "lvgl.h"

static void touch_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    cst816t_data_t s;

    (void)drv;

    s = cst816t_get_snapshot();                 /* 只读内存 */

    /* 防御：坐标超出屏幕就夹住，避免 LVGL 内部按越界处理 */
    if (s.x >= LCD_WIDTH)  { s.x = LCD_WIDTH  - 1U; }
    if (s.y >= LCD_HEIGHT) { s.y = LCD_HEIGHT - 1U; }

    data->point.x = (lv_coord_t)s.x;
    data->point.y = (lv_coord_t)s.y;
    data->state   = (s.fingers != 0U) ? LV_INDEV_STATE_PRESSED
                                      : LV_INDEV_STATE_RELEASED;
}

void lv_port_indev_init(void)
{
    static lv_indev_drv_t indev_drv;            /* 必须是静态：驱动注册后要长期有效 */

    lv_indev_drv_init(&indev_drv);
    indev_drv.type    = LV_INDEV_TYPE_POINTER;  /* 触摸属于"指针类"设备 */
    indev_drv.read_cb = touch_read_cb;
    lv_indev_drv_register(&indev_drv);
}
