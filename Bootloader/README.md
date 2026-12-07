# Bootloader（M3-3）

M3 OTA 的"门卫"：上电先跑，看外部 Flash 里的元数据，决定**把哪个镜像搬进内部 Flash**，然后跳过去。

## 地址规划（与 App 工程必须对齐）

| 项 | 值 |
|---|---|
| Bootloader 链接地址 | `0x08000000`，大小 **16 KB**（Sector 0） |
| **App 链接地址** | **`0x08004000`**（Sector 1 起） |
| App 可用空间 | `0x7C000` = 496 KB |
| 元数据 A / B | 外部 Flash `0x002000` / `0x003000` |
| 镜像槽 A / B | 外部 Flash `0x100000` / `0x200000` |

> ⚠️ **两边的 `APP_ADDR` 和 IROM1 必须一致**，否则跳转必死。

## 目录说明

| 路径 | 内容 | 是否入库 |
|---|---|---|
| `BSP/boot_main.c` | 全部 boot 逻辑（看条子 / 搬家 / 交班 / 恢复模式） | ✅ |
| `BSP/W25Q64/` | 从 `WatchV1` 复制的驱动 | ✅ |
| `SEGGER_RTT/` | 从 `WatchV1` 复制的日志 | ✅ |
| `Core/`、`MDK-ARM/Bootloader.uvprojx` | CubeMX 生成，**有手工改动**（见下） | ✅ |
| `Drivers/`、`Middlewares/` | CubeMX 生成，可从 `Bootloader.ioc` 重新生成 | ❌ 已 gitignore |

**首次从仓库拉下来后**：用 CubeMX 打开 `Bootloader.ioc` → GENERATE CODE，会补回 `Drivers/` 和 `Middlewares/`。

## CubeMX 重生成后必须手工恢复的两处

1. **`Core/Src/main.c`**：删掉 `osKernelInitialize()` / `MX_FREERTOS_Init()` / `osKernelStart()` 三行
   （bootloader 不用 RTOS，但 `.ioc` 里 RTOS 还开着）
2. **`Core/Src/main.c` 的 `USER CODE 2`**：确认 `boot_run();` 还在

> 改完编译，`IROM1 Size = 0x4000` 会兜底——超过 16 KB 直接链接报错。

## 当前进度

| 阶段 | 内容 | 状态 |
|---|---|---|
| 1 | 看条子（读元数据、选最新的合法那份） | ✅ |
| 2 | 搬家（擦 Sector1~7 → 搬 → 读回校验） | ✅ |
| 3 | 交班（跳 `0x08004000`） | ⬜ 待实现 |
| 4 | 回滚（boot_count 三次失败退回旧版） | ⬜ |

## 构建

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File D:\DSH_WorkPlace\tools\stm32\build.ps1 `
  -Project D:\32_watch_project\Bootloader\MDK-ARM\Bootloader.uvprojx
```

当前占用：**Code 13,638 + RO 490 + RW 56 ≈ 14.2 KB / 16 KB**（余 2.2 KB）。
