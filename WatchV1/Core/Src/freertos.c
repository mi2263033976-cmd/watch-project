/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * File Name          : freertos.c
  * Description        : Code for freertos applications
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "FreeRTOS.h"
#include "task.h"
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "SEGGER_RTT.h"
#include "aht21.h"
#include "aht21_handler.h"
#include "mpu6050.h"
#include "mpu6050_handler.h"
#include "soft_i2c.h"
#include "usart.h"
#include "frame.h"
#include "string.h"
#include "semphr.h"   // FreeRTOS 信号量
#include "queue.h"
#include "lvgl.h"            /* LVGL：显示 + 控件 */
#include "lv_port_disp.h"
#include "lv_port_indev.h"    /* 显示移植层：flush_cb / 注册显示设备 */
#include "gui_guider.h"      /* GuiGuider 生成的界面（setup_ui / guider_ui） */
#include "cst816t.h"        /* 触摸驱动（只为读 bit-bang 自证结果） */
#include "ota.h"            /* M3-1：串口收固件 → 外部 Flash */
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* ═══ 设备表（W9 第 4 步）════════════════════════════════════════════════
 * 目的：加一个器件 = 表里加一行 + 写一个"读一次"函数；任务代码 diff = 0。
 * 约束：表项的 read() 必须【不阻塞】——否则会拖慢同一张表里的其他器件。
 * ═══════════════════════════════════════════════════════════════════ */
typedef enum {
    DEV_OK  = 0,     /* 这次读到了   */
    DEV_ERR,         /* 这次没读到   */
} dev_result_t;

/* "读一次"。判据：里面不许 vTaskDelay / HAL_Delay / 长时间等锁。 */
typedef dev_result_t (*dev_read_fn)(void *ctx);

typedef struct {
    const char *name;       /* 调试用：日志里认得出是谁          */
    uint32_t    period_ms;  /* 采样周期                          */
    uint32_t    next_due;   /* 下次到期的【绝对时刻】(tick)       */
    uint16_t    fail_cnt;   /* 这一项连续出错次数（0 = 正常） */
    dev_read_fn read;       /* 读一次（非阻塞）                   */
    void       *ctx;        /* 该器件自己的出参缓冲/状态           */
} dev_item_t;
/* 传感器 → 界面 的交接数据（跨任务只走队列，不直接调 lv_*）
 * 用 ×10 定点而不是 float：避开 RTT %f，也避开 printf 浮点库的开销。 */
typedef struct {
    int16_t t_x10;      /* 温度 ×10（如 243 = 24.3°C） */
    int16_t h_x10;      /* 湿度 ×10 */
    uint8_t stale;      /* 0 = 本次新鲜；非 0 = handler 给的是旧缓存 */
} sensor_sample_t;
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* W9 撞车实验脚手架已于 2026-11-13 清理：
 *   实验开关 W9_RUN_MPU_TASK / 探针地址 MPU_PROBE_ADDR7 / WHO_AM_I 期望值 /
 *   耗时门限 MPU_SLOW_US —— 随 Mpu6050Task 一起删除，证据已留档在
 *   teaching/progress.md（T=1499 → 243）与 W9任务-学习笔记.md。 */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */


/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
/* USER CODE BEGIN Variables */
TaskHandle_t aht21TaskHandle = NULL;   /* Aht21Task 句柄（动态创建，失败时为 NULL） */
TaskHandle_t rxTaskHandle = NULL;       /* RxTask 句柄（动态创建，失败时为 NULL） */
TaskHandle_t sensorTaskHandle = NULL;
TaskHandle_t lvglTaskHandle = NULL;     /* LvglTask 句柄 */
TaskHandle_t touchTaskHandle = NULL;    /* TouchTask 句柄 */
/* GuiGuider 的界面对象总表（gui_guider.h 里 extern 声明，这里给定义） */
lv_ui guider_ui;
/* 深度 1 的交接窗口：界面只要最新值，不要历史 ⇒ 配合 xQueueOverwrite 覆盖写 */
QueueHandle_t sensorUiQueue = NULL;

/* USER CODE END Variables */
/* Definitions for defaultTask */
osThreadId_t defaultTaskHandle;
const osThreadAttr_t defaultTask_attributes = {
  .name = "defaultTask",
  .stack_size = 128 * 4,
  .priority = (osPriority_t) osPriorityIdle,   /* 占位任务给最低：CubeMX 重生成会冲回 Normal，每次都查 */
};

/* Private function prototypes -----------------------------------------------*/
/* USER CODE BEGIN FunctionPrototypes */
static void StartAht21Task(void *argument);
static void StartRxTask(void *argument);
static void StartSensorTask(void *argument);
static void StartLvglTask(void *argument);      /* LVGL 单任务（非线程安全，只能一个任务碰它） */
static void StartTouchTask(void *argument);    
/* USER CODE END FunctionPrototypes */

void StartDefaultTask(void *argument);

void MX_FREERTOS_Init(void); /* (MISRA C 2004 rule 8.1) */

/**
  * @brief  FreeRTOS initialization
  * @param  None
  * @retval None
  */
void MX_FREERTOS_Init(void) {
  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  SEGGER_RTT_printf(0, "bus_lock=%u\r\n", (unsigned)i2c_bus_lock_init());
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  cst816t_handler_init();  
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  /* 队列在调度器启动前建好：DMA 中断可能早于任何任务首次运行，
   * 句柄为 NULL 时往队列发事件 = 访问空指针。 */
  if (uart_rx_init() != HAL_OK) {
    SEGGER_RTT_printf(0, "[ERR] uart_rx_init failed (heap?)\r\n");
  }

  /* 传感器 → 界面 的交接队列：深度 1，发送端用 xQueueOverwrite（永远保留最新值） */
  sensorUiQueue = xQueueCreate(1, sizeof(sensor_sample_t));
  if (sensorUiQueue == NULL) {
    SEGGER_RTT_printf(0, "[ERR] sensorUiQueue create failed (heap?)\r\n");
  }
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* creation of defaultTask */
  defaultTaskHandle = osThreadNew(StartDefaultTask, NULL, &defaultTask_attributes);

  /* USER CODE BEGIN RTOS_THREADS */
  /* add threads, ... */
  /* ⚠️ defaultTask 的优先级写在 defaultTask_attributes（生成区），不在 USER CODE 段
   *    ⇒ CubeMX 重生成会把 osPriorityIdle 冲回 osPriorityNormal。
   *    重生成后务必检查：.priority 必须仍是 osPriorityIdle（= FreeRTOS 1），否则占位任务会高过 RxTask/Aht21Task。 */

  BaseType_t ret = xTaskCreate(StartAht21Task,       /* ① 任务函数                     */
                               "Aht21Task",          /* ② 任务名（调试用）              */
                               256,                   /* ③ 栈大小 = 256 word = 1KB      */
                               NULL,                  /* ④ 传给任务函数的参数            */
                               tskIDLE_PRIORITY + 3,  /* ⑤ 优先级 = 空闲任务优先级 + 3 .数字越大越高，< 56  */
                               &aht21TaskHandle);    /* ⑥ 返回任务句柄                 */
  if (ret != pdPASS) {
    SEGGER_RTT_printf(0, "[ERR] Aht21Task create failed, ret=%d\r\n", (int)ret);
  }

  BaseType_t ret2 = xTaskCreate(StartRxTask,       
                               "RxTask",          
                               256,                   
                               NULL,                  
                               tskIDLE_PRIORITY + 4,  
                               &rxTaskHandle);    
   if (ret2 != pdPASS) {
    SEGGER_RTT_printf(0, "[ERR] RxTask create failed, ret2=%d\r\n", (int)ret2);
  }         

  BaseType_t ret4 = xTaskCreate(StartSensorTask,       
                               "SensorTask",          
                               256,                   
                               NULL,                  
                               tskIDLE_PRIORITY + 4,  
                               &sensorTaskHandle);    
   if (ret4 != pdPASS) {
    SEGGER_RTT_printf(0, "[ERR] SensorTask create failed, ret4=%d\r\n", (int)ret4);
  }                  

  /* LVGL 任务：优先级给中档——它不是硬实时，但刷新太慢会看出卡顿。
     栈给 512 word（2 KB）：LVGL 里控件创建/绘图有较深的调用链。 */
  BaseType_t ret5 = xTaskCreate(StartLvglTask,
                               "LvglTask",
                               1024,
                               NULL,
                               tskIDLE_PRIORITY + 2,
                               &lvglTaskHandle);
   if (ret5 != pdPASS) {
    SEGGER_RTT_printf(0, "[ERR] LvglTask create failed, ret5=%d\r\n", (int)ret5);
  }

  BaseType_t ret6 = xTaskCreate(StartTouchTask,
                               "TouchTask",
                               128,
                               NULL,
                               tskIDLE_PRIORITY + 1,
                               &touchTaskHandle);
   if (ret6 != pdPASS) {
    SEGGER_RTT_printf(0, "[ERR] TouchTask create failed, ret6=%d\r\n", (int)ret6);
  }
  /* USER CODE END RTOS_THREADS */

  /* USER CODE BEGIN RTOS_EVENTS */
  /* add events, ... */
  /* USER CODE END RTOS_EVENTS */

}

/* USER CODE BEGIN Header_StartDefaultTask */
/**
  * @brief  Function implementing the defaultTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartDefaultTask */
void StartDefaultTask(void *argument)
{
  /* USER CODE BEGIN StartDefaultTask */
  (void)argument;

  /* CubeMX 要求至少保留一个任务，本任务只占位，不承担业务。
   * ⚠️ 两条硬约束：
   *   1) 任务函数永不 return（返回会跳 prvTaskExitError 停机）⇒ 必须 for(;;)
   *   2) 不要在这里碰 uart_rx_*：环的读指针只能有一个消费者（StartRxTask） */
  for(;;)
  {
    osDelay(1000);
  }
  /* USER CODE END StartDefaultTask */
}

/* Private application code --------------------------------------------------*/
/* USER CODE BEGIN Application */

/* ── 器件上下文：每个器件一块自己的出参缓冲 ─────────────────────────── */
static mpu6050_data_t s_mpu_ctx;

/* ── 适配：把"裸驱动的返回值"翻译成表能看懂的 DEV_OK / DEV_ERR ─────── */
/* ⚠️ 这里【故意】用裸驱动 mpu6050_read()，不走 mpu6050_handler ——
 *    理由：设备表的硬契约是「read() 非阻塞」，而 handler 一次调用最多重试 3 次、
 *    每次隔 1 ms（MPU6050_H_MAX_TRIES / MPU6050_H_RETRY_DELAY_MS）+ 阻塞延时，
 *    20 ms 周期里塞进去会把总线挤给同一张表里的其他器件 ⇒ 等于在契约上骗人。
 *    handler 留着给将来的【计步 / 姿态】（要中断驱动 read_if_new + 新鲜度），那时才用它。
 *    代价（已知）：失败时 s_mpu_ctx 仍是上一次的值，屏上看不出“这一秒没读到”，
 *    只有 fail_cnt 在涨 ⇒ 待补一个 valid 位（记在 teaching/progress.md 的 W11 欠账）。
 *    判据备忘：需要“区分真值/旧值、重试、新鲜度、多步初始化”这四样之一时才上 handler。 */
static dev_result_t MpuAdapterRead(void *ctx)
{
    mpu6050_data_t *d = (mpu6050_data_t *)ctx;
    return (MPU6050_OK == mpu6050_read(d)) ? DEV_OK : DEV_ERR;
}

/* ── 设备表：加器件就加一行 ────────────────────────────────────────── */
/* 验收④ 测试开关：1 = 让 mpu6050 永远失败（模拟器件离线），用于验证屏上"故障标识"。
   ⚠️ 正式运行必须为 0（2026-11-26 实测过 =1 时屏上出现红色 !FAIL 且计数递增）。 */
#define W9_FAKE_FAIL  0

#if W9_FAKE_FAIL
static dev_result_t MpuAdapterRead_Fake(void *ctx)
{
  (void)ctx;
  return DEV_ERR;              /* 永远失败 ⇒ fail_cnt 一路涨 */
}
#endif

static dev_item_t s_dev_table[] = {
    /* name        period_ms   next_due   fail_cnt      read             ctx        */
#if W9_FAKE_FAIL
    {  "mpu6050",   20,         0,         0,          MpuAdapterRead_Fake, &s_mpu_ctx  },
#else
    {  "mpu6050",   20,         0,         0,          MpuAdapterRead,  &s_mpu_ctx  },
#endif
};

//s_dev_table 的设备项数，由表总字节数除以单个表项字节数自动得出
#define DEV_COUNT   ((uint8_t)(sizeof s_dev_table / sizeof s_dev_table[0]))

/* 查一项的健康状况：找到返回 1，没这个器件返回 0。
 * 判据：按【名字】查，不按表下标 —— 下标会随加行/删行变化，调用方写死下标就脆。
 * 只读，且 fail_cnt 是 16 位对齐 ⇒ 单条指令原子，不需要加锁。
 * ⚠️ 当前【无调用方】：留给验收④（屏/LVGL 显示"传感器离线"）用的接口，别当死代码删。 */
uint8_t SensorFailCount(const char *name, uint16_t *fail_out)
{
  for (uint8_t i = 0; i < DEV_COUNT; i++)
  {
    if(0 == strcmp(s_dev_table[i].name, name))
    {
      if(NULL != fail_out)  {*fail_out = s_dev_table[i].fail_cnt;}
      return 1;
    }
  }
  return 0;
}

/* ── 表驱动采样任务：mpu6050 ─────────────────────────────────── */
static void StartSensorTask(void *argument)
{
  (void)argument;

  for(;;)
  {
    uint32_t now = xTaskGetTickCount();
    uint32_t wait = portMAX_DELAY;
    uint8_t i;
    for (i = 0; i < DEV_COUNT; i++)
    {
      dev_item_t *it = &s_dev_table[i];

      if((int32_t)(now - it->next_due) >= 0)    //到期了
      {
        if(NULL != it->read)    
        {
          if (DEV_OK != it->read(it->ctx)) { if(it->fail_cnt < UINT16_MAX) it->fail_cnt++; }   /* 记到本人头上 */
          else                             { it->fail_cnt = 0; } /* 成功就清零 */
        }
        it->next_due += it->period_ms;             //累加一个周期 
      }
      uint32_t d = it->next_due - now;          //离下次到期还有多久 
      if ((int32_t)d < (int32_t)wait) { wait = d; }
    }

    if((int32_t)wait <= 0)  wait = 1;       //已过期：至少睡 1 tick
    vTaskDelay(wait);
  }
}

/* 传感器任务：先初始化一次，然后每 1 s 取一次（handler 内部有缓存，不碰总线以外的逻辑）。
 * 为什么初始化也放这里：aht21.c 内部用 vTaskDelay，调度器启动后才能调。 */
static void StartAht21Task(void *argument)
{
  (void)argument;

  aht21_err_t init_err = aht21_init();
  if (init_err != AHT21_OK)
  {
    SEGGER_RTT_printf(0, "AHT21 init FAIL = %d\r\n", init_err);
    /* 故意不 return：任务函数一旦返回就停机（port.c 的 prvTaskExitError），
     * 且器件坏掉时 handler 会自动降级成 H_OFFLINE，不需要在这里退出。 */
  }

  for(;;)
  {
    float t = 0.0f;
    float h = 0.0f;
    aht21_handler_status_t st = aht21_handler_read(&t,&h);  

    /* RTT 的 printf 不支持 %f → 用定点整数（×10） */
    SEGGER_RTT_printf(0, "T=%d H=%d st=%d\r\n",
                      (int)(t * 10.0f), (int)(h * 10.0f), (int)st);

    UBaseType_t hw = uxTaskGetStackHighWaterMark(NULL);   /* NULL = 当前任务 */
    SEGGER_RTT_printf(0, "stack_hw=%u word\r\n", (unsigned)hw);

    /* 交给界面：写队列，不碰 lv_*（跨任务调 lv_* 会抢 LVGL 内部状态） */
    if (sensorUiQueue != NULL) {
      sensor_sample_t s;
      s.t_x10 = (int16_t)(t * 10.0f);
      s.h_x10 = (int16_t)(h * 10.0f);
      s.stale = (st == AHT21_H_OK) ? 0U : 1U;
      (void)xQueueOverwrite(sensorUiQueue, &s);          /* 深度 1 专用 API */
    }

    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
/* 栈溢出钩子：覆盖 CMSIS 的 __WEAK 版（cmsis_os2.c）。
 * 打印任务名后关中断停机 —— 便于用 Ozone 接上抓现场，别让它继续踩内存。 */
void vApplicationStackOverflowHook(TaskHandle_t xTask, signed char *pcTaskName)
{
    (void)xTask;
    SEGGER_RTT_printf(0, "\r\n[FATAL] STACK OVERFLOW: %s\r\n", (char *)pcTaskName);
    taskDISABLE_INTERRUPTS();
    for (;;) { }        /* 停在这里，等 Ozone 接上 */
}

static void StartRxTask(void *argument)
{
  (void)argument;
  static uint32_t total = 0;
  static uint8_t out[32];        /* 一帧数据区最大 32 */
  uint32_t last_dump = 0;       /* 记“上次打总账的时刻”（tick）*/

  /* 检查返回值：启动失败时 total 会一直是 0，光看接线找不到原因 */
  HAL_StatusTypeDef rx_st = uart_rx_start();
  if (rx_st != HAL_OK) {
    SEGGER_RTT_printf(0, "[ERR] uart_rx_start st=%d\r\n", (int)rx_st);
  }

  QueueHandle_t q = uart_rx_queue();
  while (NULL == q)                 /* 队列没建好就等 */
  {
    vTaskDelay(pdMS_TO_TICKS(10));
    q = uart_rx_queue();
  }

  for(;;)
  {
    uint16_t evt = 0;       /*evt 只当"叫醒服务"*/
    (void)xQueueReceive(q, &evt, pdMS_TO_TICKS(5));   /* 结果不参与判断 */
         
      uint32_t prog = 0, okn = 0, guard = 0; //丢掉的字节/成功交付的帧数/死循环保险
      
      for(;;)
      {
        uint8_t len = 0;
        frame_err_t r = frame_poll(xTaskGetTickCount() * portTICK_PERIOD_MS, out, &len);
        
        /* 解析一步：等 / 丢 1 字节 / 交整帧 */
        if (r == FRAME_OK)    //收到一帧
        { 
          okn ++; total += len; 
#if OTA_RECV_ENABLE
          /* M3-1：LEN=0 的空帧 = 结束信号；其余整帧都是固件数据 */
          if (len == 0U) {
            ota_finish();
            ota_reset();
          } else {
            w25q64_err_t _rc = ota_feed(out, len);
            if (_rc != W25Q64_OK) { SEGGER_RTT_printf(0, "[OTA] feed err=%d\r\n", (int)_rc); }
          }
#endif
          // SEGGER_RTT_printf(0, "  FRAME len=%u d0=%02X dlast=%02X\r\n",
          //             len, out[0], len ? out[len-1] : 0);
        } 
        else if (r == FRAME_PROGRESS)   {prog ++;}     //有进展，再来一次
        else break;                                    //FRAME_WAIT：没进展，等下次唤醒
        
        /* 保险：防止环里有垃圾数据，poll 永远进不去 FRAME_WAIT，死循环。 */
        if(++guard > 2000)
        { SEGGER_RTT_printf(0, "[W] poll guard!\r\n"); break; }
      }
      
      /* 每次唤醒最多一行，避免 RTT 堵塞（OTA 接收期间静音，否则 RTT 1 KB 缓冲被冲爆，[OTA] 日志会丢） */
#if !OTA_RECV_ENABLE
      if(prog || okn)     
      SEGGER_RTT_printf(0, "wake evt=%u prog=%u ok=%u total=%u\r\n",
                          (unsigned)evt, (unsigned)prog, (unsigned)okn, (unsigned)total);
#else
      (void)prog; (void)okn;
#endif
      
      uint32_t now = xTaskGetTickCount();            /* 每秒一行总账 */
      if ((now - last_dump) >= pdMS_TO_TICKS(1000)) 
      { last_dump = now; frame_print_counters(); }        
  }
}

/* ═══════════════════════════════════════════════════════════════════════
 * LVGL 任务（单任务模型）
 *   · LVGL 不是线程安全的，所以【只有这个任务】能调用 lv_* 系列函数；
 *     别的任务要更新界面，只能写全局变量 / 发队列，由这里自己去取。
 *   · lv_init() 放在任务里而不是 main 里：保证"初始化"和"使用"永远在同一个上下文。
 * ═══════════════════════════════════════════════════════════════════════ */
/* ═══════════════════════════════════════════════════════════════════════
 * LVGL 定时器回调：每秒把"时间"那一格 +1
 *   它跑在 lv_timer_handler() 的上下文里（= LvglTask），所以可以安全调 lv_*
 *   ⚠️ 现在显示的是"运行秒数"，不是真实时间（时间源推到 Block B 的 BLE 对时）
 * ═══════════════════════════════════════════════════════════════════════ */
static void ui_tick_cb(lv_timer_t *t)
{
    static uint32_t ticks = 0U;
    (void)t;

    ticks++;
    lv_label_set_text_fmt(guider_ui.screen_label_1, "%02u:%02u",
                          (unsigned)(ticks / 60U), (unsigned)(ticks % 60U));
}

static void StartLvglTask(void *argument)
{
    (void)argument;

    lv_init();                    /* ① LVGL 内核初始化（必须先于一切 lv_* 调用） */
    lv_port_disp_init();          /* ② 注册显示设备：屏幕尺寸 + flush 回调 + 缓冲 */
    lv_port_indev_init();         /* ②b 注册输入设备：触摸（read_cb 只搬快照，零 I2C） */

    /* ③ 界面交给 GuiGuider：setup_ui 建屏幕/控件并 lv_scr_load 切过去
          —— 手写的 label 全部删除，界面定义在 GUI_Guider/setup_scr_screen.c */
    setup_ui(&guider_ui);         /* 建第 1 页并加载 */

    /* ★ 两页常驻（2026-11-25）：
       GuiGuider 默认把 *_del 设成 true，导致【每次切页都在事件回调里重建整页】
       —— 后果：栈峰值过高（曾 FATAL STACK OVERFLOW）+ 堆反复分配（按多了会白屏）。
       这里预建第 2 页并把两个标记清掉，切页只做 lv_scr_load_anim，不再重建。 */
    setup_scr_screen_1(&guider_ui);
    guider_ui.screen_del   = false;
    guider_ui.screen_1_del = false;
    lv_scr_load(guider_ui.screen);

    /* ④ 时间格：挂在 LVGL 自己的定时器上，1 s 一次。
         为什么不用 for(;;){osDelay(1000); 改 label}：那会把 lv_timer_handler()
         一起拖慢 1 秒，动画和刷新全卡住。挂定时器不影响主循环节奏。 */
    lv_timer_create(ui_tick_cb, 1000, NULL);

    /* ⑤ MPU6050 借用 GuiGuider 里那行"日期"（screen_label_2，本来没人给它赋值）。
         这样界面干净，不用另开第 4 行。
         ⚠️ 格式必须塞得进那格：它只有 100 px 宽、16 号字 ≈ 12 个 ASCII 字符，
            所以只显示 ax/ay 两个原始计数（az 留 RTT，倾斜时看 ax/ay 最直观）。 */

    SEGGER_RTT_printf(0, "[LVGL] init done (GuiGuider UI)\r\n");

    /* UI 起来了 + 刷过至少一帧 = 这次启动算成功，清掉试启动计数（只写一次，之后不再碰 Flash） */
    for (uint8_t warm = 0U; warm < 2U; warm++) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ota_boot_confirm();

    for (;;) {
        sensor_sample_t s;

        lv_timer_handler();       /* ⑤ 处理 LVGL 的定时/刷新逻辑，必须周期调用 */

        /* ⑥ 取温湿度：超时给 0 = 非阻塞。LvglTask 绝不能被队列卡住。 */
        if ((sensorUiQueue != NULL) && (xQueueReceive(sensorUiQueue, &s, 0) == pdTRUE)) {
            /* 写到 GuiGuider 生成的"温湿度"标签上（对象名来自 setup_scr_screen.c） */
            lv_label_set_text_fmt(guider_ui.screen_label_3, "T %d.%d C  H %d.%d %%",
                                  s.t_x10 / 10, (s.t_x10 < 0 ? -(s.t_x10 % 10) : (s.t_x10 % 10)),
                                  s.h_x10 / 10, (s.h_x10 % 10));
            SEGGER_RTT_printf(0, "[UI] T=%d H=%d stale=%u\r\n",
                              (int)s.t_x10, (int)s.h_x10, (unsigned)s.stale);
        }

        /* ⑦ MPU6050：1 s 刷一次。
              数据由 SensorTask 的设备表每 20 ms 刷新进 s_mpu_ctx（同文件全局）。
              这里【直接读全局】是可容忍的：显示用途，撕裂窗口微秒级，
              最坏情况是偶尔显示一帧混了新旧值 —— 肉眼看不出。
              ⚠️ 若将来拿它做姿态控制/计步，必须改成队列交接（和温湿度同一套）。 */
        {
            static uint32_t mpu_dump = 0U;
            uint32_t now = HAL_GetTick();
            if ((now - mpu_dump) >= 1000U) {
                mpu_dump = now;
                /* 验收④：传感器离线 ⇒ 屏上出现故障标识（红字 "!FAIL n"） */
                {
                    uint16_t f_mpu = 0U;
                    if (SensorFailCount("mpu6050", &f_mpu) && (f_mpu > 0U)) {
                        lv_label_set_text_fmt(guider_ui.screen_label_2, "!FAIL %u", (unsigned)f_mpu);
                        lv_obj_set_style_text_color(guider_ui.screen_label_2, lv_color_hex(0xFF0000),
                                                    LV_PART_MAIN | LV_STATE_DEFAULT);
                        goto mpu_label_done;
                    }
                    lv_obj_set_style_text_color(guider_ui.screen_label_2, lv_color_hex(0x2F35DA),
                                                LV_PART_MAIN | LV_STATE_DEFAULT);
                }
                lv_label_set_text_fmt(guider_ui.screen_label_2, "A %d,%d,%d",
                                      (int)s_mpu_ctx.raw.ax,
                                      (int)s_mpu_ctx.raw.ay,
                                      (int)s_mpu_ctx.raw.az);
                SEGGER_RTT_printf(0, "[MPU] ax=%d ay=%d az=%d  |  g=%d,%d,%d x1e3\r\n",
                                  (int)s_mpu_ctx.raw.ax, (int)s_mpu_ctx.raw.ay, (int)s_mpu_ctx.raw.az,
                                  (int)(s_mpu_ctx.conv.ax_g * 1000.0f),
                                  (int)(s_mpu_ctx.conv.ay_g * 1000.0f),
                                  (int)(s_mpu_ctx.conv.az_g * 1000.0f));
            mpu_label_done: ;
            }
        }

        osDelay(5);               /* 5 ms 一轮：太小空转浪费 CPU，太大动画卡 */
    }
}

void StartTouchTask(void *argument)
{
  (void)argument;

  for(;;)
  {
    /* 等中断敲门；100 ms 超时 = 兜底，防止漏中断后永久失效 */
    if(cst816t_wait_event(100)){
      cst816t_poll_update();
    }
  }
}

/* USER CODE END Application */

