# ExistOS for HP 39gII — 项目交接文档 (`refactor/hardening`)

> **最后更新**：2026-12-12\
> **重构说明**：本分支由 **Gemini + GPT** 协同完成架构重构、安全加固、交叉代码审计与文档编写  
> **代码仓库**：`<workspace>/ExistOS-For-HP39GII`  
> **工作分支**：`refactor/hardening`（基于上游 `main` @ `af62335`，未改动 `main`）  
> **目标硬件**：HP 39gII（STMP3770 / ARM926EJ-S @ 432 MHz 适度超频 / 216 MHz HCLK，512 KB 片上 SRAM，128 MB SLC NAND，256×127 8-bit 灰阶 LCD，49 键矩阵键盘）

---

## 1. 当前状态与里程碑总览

四曲线交互与变量恢复复核已完成。最新工作区已通过两套 ARM 工具链构建、镜像校验、ARM926 模拟和宿主机回归，尚未刷入设备。最近一次真机记录对应 2026-12-11 的 Phase 7。详见 [本轮指标与限制](#27-2026-12-12-性能复核与回归) 及 [历史真机记录](HARDENING_GUIDE.md#61-2026-12-11-真机刷写与复位冒烟phase-7)。

### 主要提交里程碑（`refactor/hardening`）

| 里程碑 | 核心内容 |
| :--- | :--- |
| `fa3d7f8`..`86f935e` | Phase 0–5 全链路安全加固：宿主机工具（`sbtools`/`edb-unix`/`sysigner`）修复、NAND 逐页写后回读校验、引导元数据备份/主副本双写、FTL/FatFs/MSC 刷盘错误传播、`F3` 开机维护模式写保护、双槽交替 JSON 配置（`existos_config.json`/`.bak`）、USB 充电默认编译关闭、键盘列线上拉/鬼键修复、`TinyUSB` 栈溢出消除与真机首次冷启动验收。 |
| `99c51f1` | KhiCAS 崩溃与退出修复：捕获实机 `SYS StackOverflowHook:KhiCAS` 根因（原版 `giac_yyparse` 40.5 KB 栈帧），OSLoader VM 池重平衡为 `128 KB VROM + 40 KB VRAM + 104 KB ZRAM`（`312 KB` 片上逻辑 RAM），修复 `__malloc_lock()` 嵌套解锁与 `file_exists()` 栈上 `FIL`，实现零堆 `UI_CrashScreen()` 及 `existos_kcas_main()` 修复 `HOME` 菜单退出误报 `memory error`。 |
| `e8f83c8` | 输入/显示加速 + 现代灰阶 UI + 静态栈防碎片里程碑：OSLoader 10 ms 键盘轮询 + 32 槽 FIFO + Fast SWI（`POP_KEY` / `IS_KEY_DOWN`）+ 零 `malloc` 显示队列；KhiCAS 16 行查表脏区条带刷屏（光标闪烁 127→1 SWI，空闲 0 缺页）+ 260/45 ms 长按连发 + `BUSY` 指示灯；ExistOS 现代灰阶桌面（单次 DMA 帧缓冲、文件预览器、交互终端、系统仪表盘、统一设置页）；全部 KhiCAS 任务静态化 + `Bfile_CloseAll()` 句柄回收。 |
| `9015afc` | Giac `YYINITDEPTH=200` 栈瘦身 + 原生现代灰阶 `Calc` 计算器与 2D 绘图器 + 长期内存/VRAM 稳定化：覆盖编译 `input_parser.cc` 将 `giac_yyparse` 栈帧从 40.5 KB 降至 ~2.4 KB；分离 31.75 KB 永久 `g_ui_framebuffer` 与 40 KB 共享静态 `g_cas_stack`（净增 **+24.1 KB** 连续动态堆）；新增原生 `CalcEngine` + `CalcApp`（异步 Giac CAS + `<2ms` 纯 C RPN 2D 绘图器 + `ON/C` 实时中断）；局部 16 行光标闪烁消除空闲 VRAM 缺页；`Calc` 状态改用非致命 `malloc`/`std::nothrow`。 |
| **Phase 1（已验证）** | **OSLoader 物理 SRAM 压榨、Seg-0 缓存、VM/ZRAM/NAND/LCDIF/WFI 全面升级**：移除死区 `VM_SYS_ROM` 4 张 L2 页表并将 `VM_RAM` 收缩至 1 MB（7 段完美契合 STMP3770 硬件 DFLPT 7 槽，消除 MPTE 槽位抖动）；12 个子库补齐 `-ffunction-sections -fdata-sections` + `SORT_BY_ALIGNMENT` 消除 6.3 KB 对齐空洞；纯 C 切 `-mthumb` + 消除软浮点 `__aeabi_f*` + TLSF 改 ARM `CLZ` & 缩表（ZRAM 内立省 2.35 KB）；压缩 `CachePageInfo_t` 32→8 B & `ZRAMOffset_Tab` 16-bit + 全零页 0 字节存储 + `free+malloc` 替代 `tlsf_realloc`；合并 `GPMI_DataBuffer` 到 `MTD_PageBuffer` 并启用 1 页 NAND 读缓存；合并 4 个杂项任务 + 收缩异常栈 + `stdout` 零缓冲；`TOTAL_MEM_PAGE` 由 272 扩至 **324 KB**（`128 VROM + 64 VRAM + 132 ZRAM = 396 KB` 片上逻辑 RAM，**+84 KB**）；启用 OSLoader Seg-0 Coarse L2 局部 I/D-Cache（`.text` + `.cached_bss`）；修复双重 WFI 功耗 Bug（`LL_FAST_SWI_SYSTEM_IDLE` 改 `vTaskDelayInSWI(1)` + 无条件 `WFI`）；键盘 10× 空闲快速扫描；LCDIF 258× 指示灯 DMA 合并、820 ms 初始化并行化与新增 `LL_SWI_DISPLAY_FLUSH_4BPP` / `LL_SWI_DISPLAY_SET_CONTRAST` / `LL_SWI_PWR_RESET` 接口。 |
| **Phase 2（已验证）** | **彻底移除老式 KhiCAS UI、System 内存/体积深度压榨与核心稳定性修复**：删除 `System/applications/user/khicas/`、`System/utils/test.cpp`、`System/graphics/GuiLite.h` 并断链 `libkcasgui.libcpp` 与 `tjpgd`，新建 `CasStubs.cpp` 接管 Giac 28 KB Slab（`0x02000000..0x02006FFF`，回收 4 KB `screen_1bpp`）与全部运行时桩函数；`System` 启用 `--specs=nano.specs`、`-mthumb -mthumb-interwork`、`--gc-sections`、`-fno-exceptions -fno-rtti -fno-use-cxa-atexit`（补齐 GCC 14 `newlib-nano` 弱宽字符桩）；帧缓冲改 4bpp（`16,256 B`，减半）+ 2D 脏矩形刷屏 + `orp_Ascii_6x12` 字体；`g_cas_stack` 缩至 28 KB、`FF_FS_TINY=1` + `FF_MIN_SS=2048`、非递归 `FS_DeleteIntFile()`、`CrashLog` 延迟建目录；`sys.elf` `.text` 暴降 **-794 KB**、`.bss` 暴降 **-54.4 KB**、片上连续动态堆由 `154.1 KB` 跃升至 **`302.8 KB`（近翻倍）**；修复 `CalcApp` 输入/BUSY 局部重绘、1 Hz 顶栏无变化零刷屏、历史落盘、`CalcEngine` 并发安全与整数幂快路径、设置页 LCD 对比度/自动关机与低电保护、终端 `reboot`/`ps`/4 条历史、文本预览器 GBK16 与 4 KB 截断提示。 |
| **Phase 3（已验证）** | **原生现代 CAS 全面超越老式 KhiCAS & 中英双语精修**：新增 12×12 UI 汉字点阵表（`ui_hanzi12.c`，176 字仅 `4.5 KB .rodata`、0 B RAM），12px 顶栏/底栏/列表中文零裁切；`Calc` 异步冷启动（`<30 ms` 首帧秒开，`CalcEval` 后台初始化 Giac）；新增可搜索 CAS 命令目录（`CalcCatalog`，125 条常用指令、8 分类、直打字母实时筛选）、`VARS` 变量管理与 `/calc_vars.txt` 跨会话持久化、2D 数学公式自然排版查看器（`CalcPretty`，分式/上标/根号/绝对值/希腊符号/2D 矩阵 + 方向键平移）、双函数 `f1(x)`/`f2(x)` 同图绘制（实线/虚线区分）+ 数值求根/极值/交点 + `NUM` 函数值表格（`MODE_TABLE`）。GCC 10.3.1 与 14.2.1 双工具链全量通过，`__HEAP_START = 0x020174B0`（Phase 3 全套新功能仅增 +16 B 静态 RAM）。 |
| **Phase 4（已验证）** | **UTF-8 `π` 丢失、Python 兼容模式 `x**2` / `x+x` 未化简、定积分 `at_int` 修复、全场景 2D 排版与全局 UI 对齐/矢量品牌焕新**：① 修复 `CalcEngine` UTF-8 数学符号规范化、`python_compat(0)` + `autosimplify("regroup")`、`wrapAutoSimplify()`（含 2 元 `at_sto` 右值，`factor`/`expand`/`diff` 豁免）、`at_int` 定积分化简（`int(sqrt(1-x^2),x,0,1)` -> `pi/4`）及 `CalcPretty`/RPN 对 `^`/`**` 双支持；扩展全场景 2D 自然数学排版（`∫`/`∑`/`∏`/`lim`/`d/dx`/`ⁿ√`/`e^u`/二项式/下标/`{}`/`!`/`'`/矩阵/括号）、默认行内 2D 历史卡片、全屏查看器（`Both`/`Res`/`In` + `<Prev`/`Next>` + `SHIFT+F4`）、`([{}])` 栈补全与 125 条 `CalcCatalog`。② **全局 12px 字体基线对齐与移除旧版栅格 `Exist` 图标**：排查 `vgafont.c`（`orp_Ascii_6x12` 大写行 `3..9`、中心 `6.0`）与 `ui_hanzi12.c`（全 176 字第 11 行为空、行 `0..10` 偏高 `1 px`），在 `UICore.h` 将 `draw_char_GBK12()` 字模下移 `1 px` 使中英 12px 视觉中心严丝合缝于 `6.0`，同步修正桌面/文件/`Calc`/`Plot`/`Table`/`Storage` 顶栏（`y=0`，使 `"Apps"`/`"Calc"`/`"应用"` 与 `"RAD"`/`"4.2V"`/`"22:31"` 同轴对齐）、底部软键栏（`y=UI_SOFTKEY_Y+1`）、主屏 `Calc` Hero 与均分 `6 px` 间距 2×2 瓷砖、文件列表、设置页（对齐开关与时钟编辑胶囊）、`CalcMenu`/`Plot Analysis` 弹出菜单行高（`12→13 px` 杜绝汉字触框）及 `ExistOS CAS` 欢迎卡；彻底删除老旧模糊栅格 `System/graphics/ExistOSlogo.h` 与 `OSLoader/Include/logo.h`（节省 2×1,250 B `.rodata` 并扩大 `OSLoader` SRAM 堆 +4 KB），在 `Info`、`Shutdown` 与 `OSLoader` 引导/恢复屏改为纯矢量计算器标志、`IEC` 电源图标与极简居中排版/进度条。 |
| **CAS 输出安全与 2D 缓存优化（已验证）** | **确保 Giac CAS 语义回传安全并修复 `list[]`/`set[]`/`matrix[]`/`oo`/`∠` 排版与历史重绘分配**：① `CalcEngine` 保持原始 `list[...]` / `matrix[...]` / `set[...]` / `poly1[...]` / `oo` / `-oo` 语义完整（保证 `CopyR`、`SHIFT+ENTER` 及 `/calc_vars.txt` 重载时 `+oo` 不变成 `unsigned_inf`、`set[...]` 不变成 `xcas_mode=0` `{...}` 语句块）；新增 `formatGiacSafe()` 将极坐标复数（`_CPLX` / `_VECT` 嵌套）输出为 Giac 原生可解析的 `polar_complex(r,theta)`，并在 `calcNormalizeMathUtf8()` 中保留 `∠`/`∡`（映射为 `polar` 角分隔符）与 4 字节 UTF-8 虚数 `𝐢`（映射为 `i`），不再静默丢弃。② `CalcPretty` 支持词边界识别 `oo`（`∞`）、`list[`（`allow_matrix=false`，保留多元求解元组列表分隔逗号）、`matrix[`（2D `NK_MATRIX`）、`set[` / `set[ ]`（`{}` / `{ }`）、`polar_complex(r,theta)`（6×10 `∠` 字模）、`NK_INDEX` 无缝后缀下标（`poly1[...]`、`seq[...]`、`a[0]`）与顶层逗号序列 `,`，并复用单块按需堆分配的 `PrettyCtx` 缓冲（退出 `Calc` 时 `calcPrettyReleaseCache()` 释放）。③ `CalcApp` 为每条历史卡片缓存 `CalcHistCardLayout`（按 `layout_valid` 与 `layout_inner_w` 失效），消除重绘/滚动时的重复解析与 4.2 KB `malloc/free` 抖动。宿主机 ASan/UBSan 双套件与 GCC 10.3.1/14.2.1 交叉构建通过，`__HEAP_START = 0x020174C0`。 |
| **Phase 5（已验证编译/单测与真机热修复）** | **全栈深度性能优化（Fast SVC SWI + 混合分页 MMU + 流式双缓冲 LCDIF DMA + ARM 热路径/VROM 聚类 + 1D/极坐标输出补齐）**：① **原位 SVC 快路径**：新增 `mmu_is_user_range_mapped()` 与 ARM 模式 `llapi_try_fast_swi_in_svc()`，将 `LL_SWI_ENABLE_IRQ`（消除每次 `malloc`/`free` 触发的 4 次 OSLoader 上下文切换）、`GET_CONTEXT`/`SET_CONTEXT`/`RESTORE_CONTEXT`（L2 驻留校验 + 缺页安全回退 `LLAPI_Task`）及 `SWI 0`/`0xAC` 全部原位完成，100% 兼容原有 SWI ABI；同步移除 `MTD_Task` 与 `waitIRQ` 中默认 `'S'` 模式触发的 10× 降频陷阱。② **混合 ARMv5 MMU 与 O(1) 缓存区 VM**：VROM 6 段改 **4 KB Coarse L2**（回收 **18 KB** 页表 SRAM，直接 GPMI DMA 零拷贝读入 2×2 KB、4× TLB 覆盖、固定钉住首 16 KB 超热核），VRAM 保留 **1 KB Fine L2** 并扩至 **`76 KB`**（`TOTAL_MEM_PAGE = 336`：`128 KB VROM + 76 KB VRAM + 132 KB ZRAM = 396 KB` 逻辑 RAM）；新增 O(1) 直接索引表 `VromVaToCache`/`VramVaToCache`、`.cached_bss` 1 KB `zram_staging_buf` 缓存中转 MiniLZO、VRAM Clock 二手机会置换；`vmmgr`/`vmmgr_mmu`/`minilzo` 切 `-marm -O2/-O3`。③ **流式乒乓 LCDIF DMA 与实机死锁修复**：重写 `portDispFlushAreaBuf4bpp()`（`-marm -O2`）为单次 `0x2A/0x2B/0x2C` 窗口 + 3 像素列对齐零 `0x2E` 读改写 + 双缓冲 `lineBuffers[2][288]` 乒乓 DMA 与查表成对解包；**真机排查修复**：首刷时发现行间仅等 APBH DMA 完成会在 `TXFIFO_EMPTY == 0` / `HW_LCDIF_CTRL.B.RUN == 1` 期间覆盖写 `HW_LCDIF_CTRL`，导致第 0 行后 APBH CH0 永久死锁停在引导页，现已将 `LCDIF_checkSendFinish()` 补齐 `HW_LCDIF_CTRL.B.RUN == 0U`、行间改为统一等待 `LCDIF_WaitIdleFast()`（DMA + TXFIFO + `RUN == 0`）并新增超时自恢复 `LCDIF_RecoverStall()`。④ **System 热路径 ARM `-O2` 与 VROM 三层聚类**：`SysIRQ`/FreeRTOS/`newlib_stub`/`CalcPretty` 切 `-marm -O2`、`CalcEngine::evalRpnAt()` 切 ARM `-O2`；`sys_ld.script` 将内核/软浮点精确聚类在首 16 KB 钉住区（实证 `IRQ_ISR`/`SWI_ISR`/`SysIRQ_Handler`/`xTaskIncrementTick`/`vTaskSwitchContext`/`__malloc_lock`/`__aeabi_dmul` 全落 `0x00100000..0x00103FFF`）。⑤ **CAS 输出收尾**：`formatGiacSafe()` 改用 `rewritePolarComplex()`（经 `giac::at_polar_complex` 递归覆盖 `_CPLX`/`_VECT`/`_SYMB`），新增零堆 `calcFormatPlainDisplay()` 接入 1D 历史/`CalcPretty` 回退/`VARS` 预览。宿主机 ASan/UBSan 14+22 项单测与 GCC 10.3.1/14.2.1 双工具链全通过，`rom.elf` `__HEAP_START = 0x00077000`（GCC 14 为 `0x00076000`）、`sys.elf` `__HEAP_START = 0x020174C0`（`0 B` 静态 RAM 增量）。 |
| **Phase 6（已完成真机刷写与 CDC 复位遥测）** | **Giac 源码裁剪重编与安全适度超频**：从源码构建 `tommath_hp39` 与裁剪 9 模块后的 `giac_cas`，断链无用 `libgmp.libcpp` 与预编译归档；修正 Giac 源码层 `identificateur.cc`/`global.cc`/`gen.cc`/`rpn.cc` 输出根因（`pi`、`python_compat=0`、`polar_complex`）；`--stub-group-size=65536` 局部化跨模式跳板；`POWER_VDDD_TARGET_MV=1475 mV` + `CPUFRAC=20`（`432 MHz` CPU / `216 MHz` HCLK）；2026-12-11 联合刷入 HP 39gII 真机并实测 `432 MHz / 216 MHz`、`Core Temp 26–27 C`、`Flash ECC 0`、`PWD_BATTCHRG 1`、`RO=1`（见 [加固指南 §6.1](HARDENING_GUIDE.md#61-2026-12-11-真机刷写与复位冒烟phase-5--phase-6--lcdif-死锁修复)）。 |
| **Phase 7（已完成真机双刷与 CDC 复位遥测）** | **根治符号计算 VROM 抖动 + 零 SWI 堆解锁 + 热微核 ARM / 紧凑 Giac Thumb 混编**：针对 Phase 5/6 实机反馈“部分符号计算反而变慢”，定位两大真因：① 4 KB Coarse VROM 将可驱逐槽位从 128 压至 28 槽（FIFO、每次缺页串行读 2×2 KB NAND）在分散调用图上严重抖动；② 大体积 `giac_cas` 切 ARM 膨胀 `+500 KB` 加剧 128 KB VROM 与 16 KB I-Cache 压力。现已完成四项根治改造：① **1 KB Fine L2 VROM + 10 KB 独占 L2 Victim/预取缓存**：`VM_ROM_SIZE` 收缩为 `4 MB`（4 段 Fine L2）、`VROM_PAGE_SIZE=1024U` 恢复 **128 × 1 KB** L1 槽位（首 16 KB 钉住 + 112 可驱逐槽）并新增 `.cached_bss` **`10 KB`（10 × 1 KB）独占 LRU L2 Victim + 2 KB 同页另一半（`page_va ^ 1024`）预取缓存**（片上可同时驻留 **138 个独立 1 KB 代码页**，冷缺页仅 1 次单页 2 KB 直接 GPMI DMA 读入非缓存 `vrom_dma_buf[2048]`）；同步将 `NUM_CACHEPAGE_VRAM=68U`、`ZRAM=112 KB`（`336 KB` 片上逻辑 RAM，~`241.7 KB` 连续动态堆），并修复 `OSLoader/start.c` 中 `vMainThread_thumb_entry()` `setCPUDivider(2)` 覆盖 `System` 432 MHz 时钟的竞态。② **零 SWI 堆解锁**：在 `tasks.c`（Tier 1 ARM `-O2`）新增 `vTaskResumeAllFast()` 并接入 `newlib_stub.c` `__malloc_unlock()`，配合 `prvSchedulerEffectivelySuspended()` 在 ~99.9%+ 堆分配中完全跳过 SVC 临界区，同时保持重检/回退窗口内的 tick 与上下文切换安全，仅在窗口内发生节拍/唤醒竞态时回退完整 `xTaskResumeAll()`。③ **紧凑 Thumb `-Os` `giac_cas` + 热微核 ARM `-O2`**：将全部 40 个裁剪后 `giac_cas` 模块与 `calc_engine`（保留 `CalcEngine::evalRpnAt` 显式 ARM `-O2`）切回 `-Os -mthumb -mthumb-interwork`（`.text` 立减 **`-515 KB`**），保留 `tommath_hp39`（119 `.c`）、`SysIRQ`/`newlib_stub`/FreeRTOS/`CalcPretty` 为 `-marm -O2`，并在 `sys_ld.script` 将 `vmROM` 设为 `4M` 且把 `libtommath_hp39` 提升至 Tier 2 紧随 `ui_hanzi12`。④ 宿主机 ASan/UBSan（`5/5` VROM L1+L2、`4/4` `vTaskResumeAllFast`、`14/14`+`22/22`+`31/31` CAS/排版）与 GCC 10.3.1/14.2.1 双工具链全通过，`OSLoader.sb = 98,304 B`（`__HEAP_START = 0x00076000`，`36.31 KB` 堆）、`ExistOS.sys = 3,658,332 B`（`3.49 MiB`，4 MB 内余 `536 KB`，`__HEAP_START = 0x02017910`），并于 2026-12-11 完成 HP 39gII 真机单会话双刷与复位 CDC 遥测验收（`432 MHz / 216 MHz`、`Core Temp 28 C`、`Free PhyMem 18,696 B`、`Flash ECC 0`、`PWD_BATTCHRG 1`、`RO=1`，见 [加固指南 §6.1](HARDENING_GUIDE.md#61-2026-12-11-真机刷写与复位冒烟phase-7)）。 |
| **原生 2D 通用方程绘图补齐（已编译/宿主机 ASan 验证，待真机实测）** | **在不引入 Giac `plotimplicit` 巨型 2D `vector` 网格碎片的前提下补齐 `F(x,y)=G(x,y)` 通用方程绘图**：① 新增 [CalcPlotRpn.h](System/applications/user/calc/CalcPlotRpn.h)，`preparePlotEquation()` 自动识别显式（`f(x)`、`y=RHS` 且 RHS 不含独立 `y` → 零回退保持 `<2 ms` 256 列极速路径）与通用方程（`LHS=RHS` / 含独立 `y` 隐式式 → 归一为 `(LHS)-(RHS)=0` 并扩充 `OP_VAR_Y`）。② 实现流式单行缓存在内（旧版栈帧 `1,176 B`，本轮已迁移至 `CalcEval`）的 **ARM `-O2` 二级自适应 Marching Squares（`64×24` 粗网格 → 活跃 `4×4 px` 细分 `2×2 px` 子格）**：自带格心鞍点消歧（Case 5/10）、局部 `NaN` 定义域边界二分、网格零值线保持，以及**边中点极点跳变过滤**（`|fm| > 1.6·min(|fa|,|fb|)` 抑制 `y=tan(x)`/`1/x` 渐近线误连）；`CalcPlotData` 内嵌 `3,136 B` 1-bit 位图（`implicit_bits`，按需 32-bit 跳过空字 + 方向性 2 px 加粗绘制 `f1`），不含不支持算符时自动回退至 Giac `32×12` 二维采样（`ON/C` 可中断）。③ 补全交互闭环：`f1/f2` 编辑器 `F3/F4` 软键一键输入 `y` / `=`；`Trace` 沿列扫描分支并用 `16` 步二分精修 `y`（无 `f2` 时 `UP/DOWN` 切换上下分支）；`Pan`/`Auto`/`1:1` 重绘自动刷新隐式位图；`Root` 支持求解 `F(x,0)=0`；`NUM` 对方程槽位显示 `eq`。 |
| **根式矩阵 `rref` 崩溃/泄漏根治 + 2D 矩阵布局 + `Auto↔1:1` 刷新修复（已验证）** | ① **根治含根号矩阵 `rref` 极慢、卡死与崩溃**：修复 `ALLOCSMALL && IMMEDIATE_VECTOR`（ARM32 启用）下 `gen.cc` `delete_ref_vecteur()` 仅调用 `imvector::clear()` 却未释放 `_begin_immediate_vect`（宿主机 LeakSanitizer 实测单次 4×5 3 根号 `rref` 泄漏 `~1.42 MB` → 现 `0 B`）及 `exact_div()` 堆漏 `polynome`；防护 `mrref_impl` 等处因 `>=4` 独立根号超 `MAX_COMMON_ALG_EXT_ORDER_SIZE=16` 返回错误串时的空 `_VECTptr` 解引用并安全回退 `RREF_GAUSS_JORDAN`（数值预筛 + 有界 `normal` 零主元判定）；`factor_shared_int_sqrts()` 按互素基分解 `sqrt(6)/sqrt(10)/sqrt(15)` 等合数根式、`divide_pivots_in_field()` 在 `_EXT` 域内完成枢轴归一化；为 `rref`/`common_EXT`/`common_minimal_POLY`/`Tsqff_char0`/`TDivRem`/`TDivRem1`/`ducos_e1`/`subresultant`/`egcdpsr`/`cantor_zassenhaus`/`subst`/`proot` 补齐 `control_c()` 轮询与中断边界安全防护（宿主机 `15×47` 异步 `SIGALRM` 中断扫频、LSan、12 项边界与 10 项微基准全部通过）。② **2D 矩阵历史显示完整性**：`CalcPretty` 对 `>=3` 行矩阵收紧行距 `2 px` 与括号留白 `+2 px`；`CalcApp` 对高 2D 结果（`rb.height > 34`）采用紧凑 `10 px` 单行输入头并将卡片上限延展至 `77 px`（结果区最高 `63 px`），实测 `3×3`/`4×4` 及 `3×3` 分式根号矩阵完整显示无裁切。③ **`KEY_F4` 二次切换 `Auto → 1:1` 消失修复**：返回 `1:1`（`st->plot_y_fitted`）及进入 `Auto` 含隐式 `f2` 时显式调用 `resamplePlot(st, false)`，消除隐式曲线因 Y 区间失配而空白直到缩放才复现的问题。④ **GCC 10.3.1 验证**：`ExistOS.sys = 3,687,044 B`（签名 `311f46c8`，`__HEAP_START = 0x02017910` 未增静态 RAM），待真机刷写实测。 |
| **低电开机自适应 DVFS 与欠压保护（已通过双工具链构建，待真机实测）** | **根治低电量下开机画面中途卡死及电池供电隐性电源缺陷**：① **三档自适应 DVFS + 平滑步进升压**：`stmp_power.c` 新增 `HIGH`（`432 MHz / 1475 mV`，USB 5V 或 `>=1220 mV`）、`MID`（`288 MHz / 1375 mV`，`1080..1219 mV`）、`LOW`（`144 MHz / 1300 mV`，`<1080 mV`）三档（带 `1180/1050 mV` 降档与 `1130/1260 mV` 升档迟滞），`VDDD` 按 `+25 mV / 100 µs` 分步爬升（爬升期间临时屏蔽 `ENIRQ_VDDD_BO` 防电容充电误触发）并重算匹配 `DCFUNCV`、`BO_OFFSET=4`（100 mV 预警），严格遵守降频→降压、升压→200 µs 稳定与无 BO 校验→升频顺序。② **开机中频护航与集中式分频下限**：`stmp_clkctrl.c` 在 `setCPUDivider_locked()` 内统一强制 `max(1, boot_floor, power_floor, brownout_floor)`，引导期间（FTL + ST7586S 8× 电荷泵上电 + System 启动 + 1 s 稳态）保持 `DIV_CPU >= 2`（216/144 MHz），消除 `start.c`/`System` 过早拉满 432 MHz 叠加 LCD 上电浪涌。③ **欠压中断即时降频 + 5 s 冷却恢复 + 安全低电关机**：`VDDD/VDDIO/VDDA/BATT` 欠压中断内 `<2 µs` 拉高 `DIV_CPU`（`2→3→4`），100 ms 服务任务降档并在电源稳定 5 s 后重武装 `*_BO` 中断，持续深度欠压或无 5V 连续 `<880 mV` 自动 `FTL_Sync()` 并安全关机。④ **修复两处隐性硬件缺陷**：`battery_mon_step()` 无条件触发 `portLRADCConvCh(7, 2)`（修复纯电池供电时 `BATT_VAL` 冻结导致 `EN_BATADJ` 失准）；USB 5V 热拔出时立即清 `DISABLE_FET=0`、置 `ENABLE_DCDC=1` 并临时 `DIV_CPU>=2` 平滑切回电池。GCC 10.3.1 `rom.elf` `__HEAP_START = 0x00077000`（`32.31 KiB` 堆，0 软浮点），GCC 14.2.1 `__HEAP_START = 0x00076000`（`36.31 KiB` 堆，0 软浮点）。 |

### 明确的范围约束（交接须知）
- **暂不启用/重构模块**：`System/emu48`、`System/gb`、`clockman.c` 保持禁用状态，未纳入本次变更。
- **USB 充电安全策略**：默认编译选项 `EXISTOS_ENABLE_USB_CHARGING=OFF`（`CONFIG_ENABLE_USB_CHARGING=0`），防止用户装入碱性电池时误充；仅在显式 `-DEXISTOS_ENABLE_USB_CHARGING=ON` 时编译启用，且保持硬件保护逻辑完整。
- **预编译归档与源码构建说明**：保留仓库内历史预编译归档 `Libs/libcas.libcpp`、`Libs/libgmp.libcpp`、`Libs/libtommath.libcpp` 原样不动，自 Phase 6 起 `System/CMakeLists.txt` 改为直接从 `Libs/src/khicas`（裁剪 9 个无用模块）与 `Libs/src/libtommath-0.39` 源码编译 `giac_cas` 与 `tommath_hp39` 并静态链接（`HP39` 模式下自动生效 `input_parser.cc` 的 `YYINITDEPTH=200`）；已删除废弃的 `libkcasgui.libcpp`/`libgiac.libcpp`/`libmpy.libc`、`System/KLib/`、`System/disable/` 与 `Libs/src/micropython-master/`，并将 `tools/edb-unix` 内置为常规源码目录。

---

## 2. 内存架构与长期运行稳定性审计结论

### 2.1 SRAM 与虚拟内存布局（GCC 10.3.1 发布基线）

- **OSLoader（512 KB 物理 SRAM，含 Phase 7 1 KB Fine L2 VROM + 10 KB 独占 L2 缓存与低电自适应 DVFS/欠压保护）**：
  - `rom.elf`（GCC 10.3.1）为 `98,499 / 2,024 / 386,896 B`（text / data / bss），`OSLoader.sb` 为 `100,752 B`，`__HEAP_START = 0x00077000`（`32.31 KiB` 运行时堆，`HEAP_END = 0x0007F140`），零软浮点；GCC 14.2.1 为 `96,706 / 2,008 / 384,608 B`（`OSLoader.sb = 98,944 B`，`__HEAP_START = 0x00076000`，`36.31 KiB` 运行时堆）。真机验收需复测空闲物理堆低水位与低电量开机稳态。
  - Seg-0 缓存布局（Coarse L2 4 KB 页）：`.text` 与 `.cached_bss`（`ZRAM` / `MiniLZO` / `zram_staging_buf` / `10 KB` 独占 L2 VROM Victim+预取缓存 / O(1) `VromVaToCache` & `VramVaToCache` / VM 元数据）启用 `C=1, B=1`；`.rodata`/`.data`/常规 `.bss`（含 32 B 对齐的 2 KiB `vm_dma_buf`）/DMA 缓冲/`CachePageTotal`/`mmu_tables`/堆保持 `C=0, B=0`。
  - 4 MB Fine L2 VROM + 10 KB 独占 L2 缓存与 `TOTAL_MEM_PAGE = 308` 内存池：`VM_ROM_SIZE` 精确匹配 4 MB（4 段 1 KB Fine L2 = 16 KB + VRAM 1 段 1 KB Fine L2 = 4 KB + Seg-0 = 1 KB），主缓冲池为 **`128 KB VROM L1（128×1 KB，首 16 KB 固定钉住 + 112 可驱逐槽）` + `10 KB .cached_bss 独占 L2 Victim/预取缓存（10×1 KB，单次 2 KB 直接 GPMI DMA 预取同页另一半，共 138 个独立 1 KB 代码页驻留片上）` + `68 KB VRAM（68×1 KB，Clock 二手机会置换）` + `112 KB ZRAM`** → 向 `System` 提供 **`336 KB` 片上逻辑 RAM**（开启 Flash Swap 后总上限为 1 MiB）。
- **System（虚拟内存 `0x02000000` 起，当前 GCC 10.3.1 发布基线）**：
  - `0x02000000..0x02006FFF`（28 KB）：Giac 固定快速小块分配表 `tab16` / `tab24` / `tab32`（由 `CasStubs.cpp` 中 `giac_ensure_slab_init()` 幂等初始化；原 4 KB `screen_1bpp` 已彻底回收）。
  - `0x02007000..0x02016928` 含 1,700 B `.data`、4 B 对齐与 62,080 B `.bss`。主要对象如下。
    - `g_cas_stack`（`0x020078E0`）：**28 KB**（`7 * 1024` words）静态栈，专供 `CalcEval` 工作线程使用。
    - `g_ui_framebuffer`（`0x0200E9A0`）：**15.88 KB**（`16,256 B`，`256 × 127` 4bpp 打包 16 级灰阶帧缓冲，空间与 VRAM 占用减半，配合 2D 脏矩形刷屏）。
  - `0x02016928..0x02017930`：4 KB 系统异常/IRQ/SVC 栈（`.sys_stack`）及堆对齐。
  - `0x02017930..0x02054000`：**`~241.7 KB` 连续逻辑堆上限**（在 `336 KB` 片上逻辑 RAM 内，相较 `9015afc` 的 `154.1 KB` 仍净增加 **+87.6 KB**，开启 Flash Swap 后总上限为 1 MiB；GCC 14.2.1 下 `__HEAP_START = 0x020179D0`，产物详见加固指南 §4.3）。

### 2.2 早期原生 Calc 的真机遥测

早期 312 KiB 逻辑 RAM、104 KiB ZRAM、40 KiB CalcEval 栈的构建，在 HP 39gII 上运行了 16 分钟以上，覆盖符号计算、绘图、桌面与设置。下表为当时通过 `/dev/ttyACM0` 采集的结果。

| 指标 | 实机稳态实测值 | 评估 |
| :--- | :--- | :--- |
| 桌面动态堆占用 (`Allocate MEM`) | `19 / 312 KB` | 极低，退出 `Calc` 后自动回落 |
| `Calc` 运行期动态堆占用 (`Allocate MEM`) | `33 / 312 KB`（含 `~13.5 KB` `CalcState` + Giac 上下文） | 持续稳态不漂移，片上动态堆余量 **`~121 KB`** |
| `SRAM Heap Pre-allocated` (`_sbrk` 水位) | `38 KB`（持续平坦无上涨） | 采样期间水位保持稳定 |
| `Swap Heap Pre-allocated` | `0 KB` | 完全无需触发 Flash 交换 |
| ZRAM 物理占用 | `27 / 104 KB`（压缩率 `0.38`） | 仅占用 26%，裕量充裕 |
| `UICore` 任务栈最低余量 | `747 / 1024 words`（约 `3.0 KB` 空闲） | 当次操作最低余量约 3 KiB |
| `CalcEval` 任务栈最低余量 | `10,150 / 10,240 words`（仅用 ~360 B 基础栈，解析峰值 ~2.4 KB） | 较 `YYINITDEPTH=4000` 时代拥有 **10 倍以上余量** |
| NAND ECC 错误 | `Flash ECC Count: 0` / `FATAL: 0` | 闪存健康无错误 |

### 2.3 早期版本的运行优化
1. **空闲光标闪烁导致 VRAM 缺页率偏高（已修复）**：
   - 实机遥测发现 `Calc` 空闲静置时 `VRAM PageFault` 每 30 秒增加约 +612 次；定位为 500 ms 光标闪烁触发全屏 `renderScreen()`（重绘全部 127 行 / 9 个 4 KB VRAM 页）。
   - 已改为仅局部重绘 16 行编辑框（`drawEditorBox()`，仅 1–2 个热页），空闲 LCD DMA 带宽与功耗下降 **8 倍**，空闲 VRAM 缺页趋近于 `0`。
2. **极端碎片下 `Calc` 入口触发致命 OOM 钩子（已修复）**：
   - `RunNativeCalc()` 与历史读写原先调用 `pvPortMalloc()`（分配失败会触发 `vApplicationMallocFailedHook()` 直接锁死到 OOM 屏）；`CalcEngine` 原先使用普通 `new giac::context()`。
   - 已全部改为线程安全的非致命 `malloc`/`free` 及 `new (std::nothrow)`，避免直接触发分配失败钩子。后台初始化失败后的任务收尾见 §2.4。
3. **跨应用切换与泄漏边界验证**：
   - `Calc` 正常退出时停止求值任务、以双槽保存历史并释放 `CalcState`。文件校验及恢复路径见 §2.4。
   - `Files` 与文本预览器离开页面时全量释放；`Term` 仅分配固定 ~616 B `SimpShell` 结构体无动态增长。
   - **超大符号对象**：若用户在单次 `Calc` 会话中刻意构造超大符号对象（如 `expand((x+y+z)^20)` 或 `10000!`），可按 `ON/C` 立即中断，或按 `F5: Menu -> Restart CAS` 一键重置上下文释放堆内存；如需常态处理超大符号表达式，可在 `F5 Set -> Memory Swap` 开启 Flash 交换，将虚拟 RAM 总上限提高至 1 MiB。

### 2.4 Calc 复核修复与验证

| 修复 | 当前行为 |
| :--- | :--- |
| 自然排版的任务栈 | 语法递归计数和排版树深各限制为 12。超限公式使用可横向平移的文本显示。GCC 10.3.1 的 ARM 测量、绘制栈帧分别为 48 B 和 120 B。 |
| CAS 任务退出 | 工作任务在释放 Giac、文件等资源后发出完成信号。UI 统一删除任务并释放静态栈。异步初始化分配失败时显示 `CAS unavailable` 并返回桌面。 |
| 变量和历史保存 | `/calc_vars.txt` 与 `/calc_vars.bak`、`/calc_history.txt` 与 `/calc_history.bak` 分别交替保存。记录头保存代次和 CRC32，加载时选择最新的有效记录。支持读取旧版纯文本，旧版 `.tmp` 仅作恢复来源。备份时保留同一组的两个文件。 |
| 自然排版的完整性 | 最多八列的规则矩阵使用二维矩阵排版。更宽或不等长的矩阵使用可平移的完整列表。三参数积分及字符串进制转换保留函数调用的全部参数。 |
| 绘图求根和交点 | CAS 工作任务使用 RPN 或 Giac 直接求值，候选点通过有限值和残差检查后才显示。 |
| 化简和 `ans` | `ans` 取当前 CAS 会话的最后一个有效结果。超过 256 个树节点的结果报告 `Result too large` 并清空续算值，重启 CAS 也会清空续算值。 |

- 宿主机回归覆盖普通分式、幂、积分和宽矩阵的显示，以及平坦函数、边界根、极点和跳跃点的求根行为。文件故障注入检查了 325 个短写位置及读、同步、关闭失败。
- ARM926 QEMU 使用项目自带的 Giac 和实际 Calc 求值代码，确认 `x+x → 2*x`、`int(sqrt(1-x^2),x,0,1) → 1/4*pi`、分数续算、256/257 节点边界和 Giac 绘图求根。模拟 FreeRTOS 调度检查了初始化内存不足、重复停止、初始化期间停止与静态栈重入。
- 历史版本已完成真机 NAND 刷写和复位冒烟。LCD、按键、断电冷启动与 Calc 交互待验收。[构建结果](HARDENING_GUIDE.md#43-工具链实测对照gcc-1031-vs-gcc-1421)

### 2.5 Calc 交互、绘图与文件浏览复核

| 路径 | 行为变化 |
| :--- | :--- |
| 编辑与历史 | 后台结果到达时保留用户后来编辑的内容。历史保留最多 191 字节的输入。浏览历史时，标量有已保存的另一种表示才可用 `S<>D` 切换，切换不会重新求值或改写 `ans`。旧格式记录仍可打开。普通文本结果直接排版，浏览时每张卡片只测量一次。 |
| 绘图与 `NUM` | 四个槽分别排队，平移、缩放和角度变化后只显示与当前设置一致的样本。每个槽在 `SYMB` 中独立编辑，`ENTER` 或 `F5` 保存当前槽。RPN 表值在指定横坐标直接计算，Giac 采样的插值标为 `~`，采样窗之外为 `--`。Auto-Y 对有限样本排序，合并启用的显式曲线范围。 |
| 存储与 Files | Calc 快照校验时逐字节比较已有内容，内容未变化时跳过写盘。Files 用单个有界缓冲保存当前路径，过长路径和读写失败会显示提示。FatFs 长文件名工作区或预览分配失败时返回错误。递归删除在操作前拒绝超过 255 字节的目录路径。 |

宿主机回归覆盖历史格式兼容、20 条满长度记录、后台编辑保留、双槽短写和空快照、曲线切窗与取消、`NUM` 插值、Auto-Y 内存不足、Files 长路径和预览错误释放。ARM926 模拟使用项目自带 Giac，覆盖 `1/3`、`sqrt(2)` 和 `pi/4` 的两种显示，并重跑 §2.4 的化简、续算和任务退出检查。

### 2.6 Calc 输出安全与 2D 排版/缓存优化验证

- **根因定位（`list[...]` 与容器语法）**：[CalcEngine.cpp](System/applications/user/calc/CalcEngine.cpp) 已设置 `python_compat(0, ctx)`；`csolve` / `solve` 输出 `list[...]`、`matrix[...]`、`set[...]`、`poly1[...]`、`oo`/`-oo` 均来自预编译 [libcas.libcpp](Libs/libcas.libcpp) 中 `giac::os_shell = true` 与 `-DKHICAS` 默认格式，而非 Python 模式。直接切换 `os_shell=false` 会连带使虚数单位变为 4 字节 UTF-8 `"𝐢"`、科学计数法变为 `*10^`；而在存储层剥离 `set[...]`/`oo` 会破坏 `CopyR` 或 `/calc_vars.txt` 回传语义（`xcas_mode=0` 下 `{...}` 为语句块而非集合，`infinity` 为 `unsigned_inf` 而非 `oo` `plus_inf`）。
- **验证方式**：宿主机 `g++ -Wall -Wextra -Werror -fsanitize=address,undefined` 回归覆盖 `CalcPretty.cpp` 全部既有 39+7+5 用例与新增用例：`list[-i,i]`/`list[]`/`list[[1,1],[-1,-1]]`/`matrix[[1,2],[3,4]]`/`set[1,2]`/`set[ ]`/`poly1[1,0,1]`/`a[0]^2`/`2[1,2]`/`oo`/`-oo`/`int(exp(-x^2),x,-oo,oo)`/`polar_complex(2,pi/4)`/`2|_pi/4`/顶层逗号序列、`"floor(3.5)"`/`"bool(x)"`/`"my_list[0]"` 防误判、以及多轮 `PrettyCtx` 复用与 `calcPrettyReleaseCache()` 释放后重入（无内存泄漏/UB）；GCC 10.3.1 与 GCC 14.2.1 双工具链 `EXISTOS_ENABLE_USB_CHARGING=OFF` 全量编译与 `sbtoelf`/`nm`/`objdump` 二进制核对全通过。待上真机实测 UI/Calc 交互。

### 2.7 2026-12-12 性能复核与回归

#### 四曲线操作与稳定性复核（当前工作区）

本次以四曲线工作区 `d04be850` 对照最新 GCC 10.3.1 镜像 `b0bdc647`。以下数字来自宿主机和 ARM926 模拟。真机仍需验证 4bpp 局部刷新、按键连发、低内存、断电恢复及真实 NAND 时序。此前的多轮基线保留在下文。

| 同一测试条件 | 本次接手时的四曲线镜像 `d04be850` | 最新 `b0bdc647` |
| --- | ---: | ---: |
| 35 项 CAS 模拟 VROM 缺页 | 21,194 | 17,360 |
| 35 项模拟 2 KiB 读页 | 15,747 | 12,576 |
| 去掉两题根式矩阵的其余 33 项读页 | 12,630 | 10,780 |
| 前十项读页 | 7,109 | 5,220 |
| 两题根式矩阵分别读页 | 974 / 2,143 | 576 / 1,220 |
| `factor(x^4-1)` / `diff(sin(x)^2,x)` 读页 | 453 / 263 | 421 / 232 |
| `factor(1234567)` 读页 | 164 | 183 |
| OSLoader 运行时堆上限 | 32.31 KiB | 36.31 KiB |
| `RunNativeCalc` 入口堆申请 | 27,696 B | 27,552 B |

- **SRAM 布局**。[引导器链接脚本](Script/ldr_ld.script) 在页表之后放置 32 B 对齐的 `vm_dma_buf`，两套 ELF 均为 `[0x53440, 0x53C40)`，完整落在缓存区起点 `0x54000` 之前。分页池大小与 DMA 请求长度不变。
- **布局与架构**。保留单个 28 KiB CAS 工作栈、四槽合并队列、紧凑 Thumb 主体及 ARM 热函数。对比多组临时链接布局后，在 [链接脚本](Script/sys_ld.script) 中集中放置 Giac 高频构造、比较、上下文访问函数，并让常用运算符指针与别名从 1 KiB 页边界开始。35 项输出一致，模拟读页下降 20.1%，去掉两题根式矩阵后下降 14.6%。整数分解一项增加 19 页。增益取决于工作负载和链接位置，未更改缓存容量、时钟、电压或充电策略。
- **交互与刷新**。[按键与帧缓冲回归](tests/ui/ui.cpp) 使用固件的按键分发、排版、字形和 4bpp 渲染器，以模拟工作任务控制返回时机。水平 Trace 保存 11×11 光标底图，单独提交顶栏和光标脏区。四曲线从左到右再返回的 510 次移动与强制全量重绘逐帧一致，提交矩形面积合计 16,581,120 → 1,895,168 像素（−88.6%）。这是驱动入口面积，未计 LCD 窗口命令及 DMA 开销。终端 79 字符调入和清行各刷新一次，跨行清除后恢复原帧。
- **绘图状态**。切换视图合并同槽、同版本、同角度和同视窗的在途请求。改变角度后重新采样，求值和删除变量后失效依赖 Giac 的曲线。切换视图或移动光标后忽略迟到的求根定位。跳转保留原始 X 值，移动时恢复逐列追踪。已发布的隐式图直接移交位图所有权，省去每次接收时的 3,136 B 复制和额外分配。四条隐式曲线仍需要四张位图，重采样期间还可能有一张临时位图。
- **变量与历史**。Giac 符号表的键是借用的字符指针。旧加载器释放快照后，变量名可能失效。现经词法器的符号表保留名字，并识别普通等号对已有变量的改写。两套 ARM 固件均模拟了加载、`a=4`、退出、重新加载、函数和矩阵恢复以及无修改退出。两份 4,096 B 有效快照的 [FatFs 模拟](tests/storage/storage.cpp) 中，变量读取含校验由 35 次、8,242 B 降至 3 次、4,146 B。损坏或短读时校验另一槽。历史继续分块读取以控制峰值。变量快照保存至多 24 项，正文限 4 KiB，只保存小型可打印值（打印长度不超过 96 B）。恢复时 Giac 会求值，外部导入请使用可信备份。
- **边界修复**。修复 TLSF 非对齐池尾、超大 `realloc`、写保护故障排队期间原页被驱逐、重复初始化 ZRAM、单行矩阵被拆成参数及 Unicode 负指数丢位。精确消元增加分数与三因子乘积，例如 `rref([[1/2,-3*sqrt(2)/4,1/3]])` 得 `[[1,-3/2*sqrt(2),2/3]]`。中间值越界仍回退 Giac。RPN 拒绝残缺小数、非有限中间值和 `0^0`，修复保存过 `x`、`y` 后回退求根时的变量遮蔽。
- **回归**。`tests/run.sh` 共八组，ASan、UBSan 和独立 LSan 运行通过。包含 336 组光栅结果与范围对照、5,000 组随机矩阵（4,417 组完成快路比较、583 组触发回退），以及取消、跨视图、输入超限、确认窗口与按键状态。ARM 求值测试与 VROM 回放仍需单独运行，命令见本节末。LSan 只覆盖宿主测试中的对象。

#### 前期性能复核记录

保留 1 KiB 细页、首 16 KiB 固定驻留、10 KiB 二级缓存和现有时钟。实际访问轨迹中，两个小型根式矩阵占原十项工作负载约 87% 的模拟读页。先减少代数扩域和分配次数，再把 Giac 高频对象操作与常量集中链接。现有样本不足以认定这套缓存容量对所有应用最优。继续调整缓存策略前，需要测量真机冷启动、连续运算、滚动历史及双曲线平移，记录时间、缺页、二级命中与读页增量。

- **Giac** 的 16 / 24 / 48 字节池改用两级位图，32 字节向量复用 48 字节槽。默认精确 `rref` 对至多 5 行、6 列的整数和简单正整数平方根矩阵尝试无分数消元。每个根号内的整数上限为 32767，共用至多四个不同的素因子。按独立根式乘积表示系数，零判定不依赖浮点容差。中间值超界、非支持表达式、指定其他算法或要求显示步骤均保留 Giac 路径。结果的等价根式写法可能改变。
- **绘图** 的显式 RPN 保留同步重采样。隐式重绘交给 28 KiB 的 `CalcEval` 执行，允许取消，按窗口合并待处理请求。可分离的方程按轴计算 129 个 X 值及 49 个 Y 值，边界细化仍用完整表达式。修复 Giac 回退丢失方程类型、鞍点连线方向、过大 Auto-Y 范围倒置、异步发布与过期 Trace。显式样本及排序工作区与位图互斥，结果只复制一次。GCC 10 的 `RunNativeCalc` 入口堆申请由 38,288 B 降至 28,704 B，减少 9,584 B。系统静态堆起点上移 16 B。
- **2026-12-12 四曲线更新记录（对照版本 `d04be850`）**：
  - **OSLoader VM & TLSF**：`tlsf` 切 `-marm -O2` 并内联 ARM `CLZ`；拦截 `size == 0 || size >= (1U<<MAX_FLI)`、`fl >= REAL_FLI` 与 `calloc_ex` 乘法溢出；`vmMgr_ReleaseAllPage()` 在 `zram_lock()` 下重置 `ZRAMOffset_Tab`/`ZRAMSize_Tab` 并重建 ZRAM TLSF 池；修复 `save_cache_page()` Swap 写回 `VRAM_PAGE_SIZE`；对未脏只读 VRAM 页驱逐改为仅 `mmu_invalidate_dcache()`。
  - **Giac Slab (`tab32`) & `small_rref`**：将 `0x02004000..0x02006FFF`（12 KB）由 `tab48`（256×48 B）升级为 **`tab32`（`ALLOC32=384`×32 B，向量槽位 +50%、0 B 额外 RAM、`offset>>5`）**；修复 `vecteur.cc:7523`（走 `tab32` 池）、`vecteur.cc:7209` `is_undef(factor_gj)` 校验与 `input_lexer.cc:5725/5729` `i+1<l` 边界检查；扩展 `try_small_rref()` 支持 `c*sqrt(n)` 与整分数行（行 LCM 缩放 + `INT32_MAX` 溢出防护）并在 `_rref()` 合并单遍 `lvar` 扫描。
  - **`CalcPretty` 4 KB 栈安全与单遍加速**：递归上限 `16 -> 12`、`noinline` 抽离 `renderPrettyPlainFallback()`（消除 256 B 栈缓冲）与 `measureMatrix()`/`drawMatrix()`（`PrettyCtx::measure = 48 B`、`PrettyCtx::draw = 120 B`），修正 `NK_DIFF` 高阶导数高度，重写 `calcPrettyHasRichMath()` 为单遍线性扫描并补齐 `"mu"`；`drawHistPlainResult()` 零栈缓冲复用 `st->scratch`。
  - **4 曲线实线 16 级灰阶绘图 & 紧凑内存**：扩展至 4 条曲线槽位（`f1..f4` 分别使用 `0 / 68 / 119 / 153` 四阶纯实线 2 px 灰阶，取消虚线掩码，淡化网格/坐标轴并带底部色块图例）；`CalcPlotData::implicit_bits` 改为按需堆指针 + RPN 紧凑常量池（24 项去重），`sizeof(CalcState)` 反而由 `28,704 B` 降至 **`27,696 B`**、`sizeof(CalcEngine) = 5,776 B`；`CalcPlotRpn.h` 新增括号深度 `>=32` 防护、粗格边中点缓存（`sin(x*y)=0.2` `191.5 -> 173.1 us`、`x^2+y^2=1` `42.4 -> 33.4 us`）与 `calcEvalSimpleNumeric()`；`CalcEngine.cpp` 新增 `PlotVarGuard` 防止用户变量 `x`/`y` 遮蔽绘图求值、支持已存方程变量后置隐式识别及显式+隐式曲线交点（`beginPlotRootForSlots`）。
  - **HP 39gII 原生操作体系与全键盘激活**：完整启用 `SYMB`/`PLOT`/`NUM` 三位一体视图（新增全屏 `MODE_SYMB` 4 行 `f1..f4` 勾选/色块/编辑页、非破坏性 `enterPlotMode`、8 项 `Plot Analysis` 含斜率 `dy/dx` 与 `Jump to x`、多列 `NUM` 表格），以及 `SHIFT+4`（5×5 矩阵编辑器）、`SHIFT+7`（24 项列表/统计编辑器）、`SHIFT+Vars`（20 项特殊符号）、`SHIFT+PLOT`/`SHIFT+NUM`（视窗/表格设置）、`SHIFT+(`/`)`（剪贴板复制/粘贴）、`SHIFT+HOME`/`SHIFT+SYMB`（模式与实时对比度 `20..110`）、`SHIFT+VIEWS`/`SHIFT+0`（2 页键位帮助）、`SHIFT+1`（`:=`）、`SHIFT+(-)`（`abs()`）、`SHIFT++`（`sum()`）、`SHIFT+-`（`|_`）、`SHIFT+a b/c`（`*pi/180`）、`SHIFT+,`（剩余内存）与终端 `PAGE_TERM`（`ON` 清行、`LEFT` 退格、移位 `?`/`%`/`\`）。
  - **验证结果**：宿主机 7 组测试与 `ASAN_OPTIONS=detect_leaks=1 tests/run.sh` 全绿（`0` 泄漏，`rref` 4,417 组对照 + 583 组回退，`plot` 288/288 位一致）；GCC 10.3.1（`OSLoader.sb = 98,640 B`，`rom.elf __HEAP_START = 0x00077000`，`ExistOS.sys = 3,712,716 B` / `3.54 MiB`，签名 `d04be850`）与 GCC 14.2.1（`OSLoader.sb = 95 KB`，`__HEAP_START = 0x00077000`，`ExistOS.sys = 3.6 MB`）双工具链零警告通过；ARM926 `tests/arm/calc.py` 全通过（含 `rref([[2*sqrt(3),1/2],[1,sqrt(3)]])`、`PlotVarGuard`、变量隐式绘图与显式+隐式交点），`tests/arm/vrom.py` 21,194 缺页 / 15,747 读扇区（在预算内）。

#### 前期第二轮复核

- **解析和报错**。Flex 扫描器在解析期间持有诊断文本，销毁时清空引用。修复 UTF-8 短串检查、括号回退边界与错误后虚数模式恢复。输入 `1+*2` 可看到出错位置，原 `ans` 保留。普通 Xcas 单行输入跳过无关的 Python 转换，不含虚数标识符的 ASCII 输入省去整树搜索。
- **历史和编辑**。[CalcHistory.h](System/applications/user/calc/CalcHistory.h) 用 20 个槽号维护逻辑顺序，满历史追加只挪 19 B 索引。每条结果占 256 B，只有原值与转换值各自小于 64 B 时才共用缓冲，保留旧文件格式。输入仍限 191 B，结果可完整保留 255 B。复制超长结果时保留原输入并提示，超长变量名在 VARS 中用省略号标记且禁止按截断名插入或删除。公式查看器平移可直接复用同一字号和内容的布局，原文保存在节点区未用的尾部。矩阵行距改为单次测量后计算。
- **持久化**。双槽先读两份头，再校验较新候选，CRC 不符时回退另一份。两槽各 4,096 B 正文时，打开或保存的正常校验阶段从 66 次读取降至 34 次，8,242 B 降至 4,146 B。此值不含调用方读取选中正文。未变更时零写入。故障注入覆盖两种槽状态各 325 个短写位置及读、定位、同步与关闭失败。同一路径的写入仍由调用方串行处理，未做真机断电测试。
- **布局选择**。对照九种链接布局，保留集中放置常用运算符常量的方案。模拟给刚被逐出的 VROM 页额外保留机会，只在部分序列获益，且个别任务的读页数增加。本轮保留已有一级缓存置换规则，未调整页数或频率。

#### 测量方法

以接手时未提交工作区的 GCC 10.3.1 镜像（系统符号哈希 `311f46c8`）为基线。用 [ARM 测试](tests/arm/calc.py) 在 Unicorn ARM926 上执行已链接的 `sys.elf`，保留 Giac、Newlib、RPN 和工作任务栈，模拟调度、文件与平台调用。按 [固定顺序](tests/arm/vrom.py) 在初始化后从空缓存开始，跨任务保留缓存。跟踪翻译块所跨的代码页和 VROM 数据读取，按 128 页一级缓存、固定前 16 页、10 页独占二级缓存及 2 KiB 同页预取估算读页。模型不含中断、UI、TLB、真实 NAND 时序或 VRAM 争用。以下为模型计数，不能直接换算为耗时。

| GCC 10.3.1 同一任务序列 | 接手时 `311f46c8` | 首轮 `5411d2e0` | 前期第二轮 `cc879c28` |
| --- | ---: | ---: | ---: |
| 全部 35 项 VROM 缺页 | 61,885 | 22,088 | 20,490 |
| 全部 35 项 2 KiB 读页 | 46,050 | 16,821 | 15,183 |
| 前十项 VROM 缺页 | 49,242 | 10,600 | 9,978 |
| 前十项 2 KiB 读页 | 36,182 | 7,632 | 6,968 |
| `rref([[sqrt(2),sqrt(3),sqrt(6)],[1,2,3]])` 读页 | 13,629 | 1,066 | 928 |
| `rref([[sqrt(2),sqrt(3),sqrt(5),sqrt(7)],[1,2,3,4]])` 读页 | 17,806 | 2,294 | 2,166 |
| 除上述两题外的 33 项合计读页 | 14,615 | 13,461 | 12,089 |
| `factor(x^4-1)` 读页 | 488 | 495 | 462 |
| `diff(sin(x)^2,x)` 读页 | 265 | 272 | 262 |

前期第二轮相比 `311f46c8`，35 项模拟读页下降 67.0%，去掉两题根式矩阵后下降 17.3%。此固定序列含重复计算，输入分布和链接地址会影响结果。GCC 10.3.1 和 14.2.1 均通过 ARM 求值、语法错误恢复、变量名边界、溢出回退、绘图、取消恢复与 Giac 回退求根测试。64 位宿主机直接编译的 HP39 Giac 在解析器和矩阵上出现与 ARM 不同的行为，因此完整 CAS 测试直接运行 ARM 二进制。

宿主机 ASan/UBSan 与 LeakSanitizer 回归覆盖 20 万轮槽位操作、2 万次历史增删、排版缓存、双槽故障注入、168 页压力、288 组位图与范围逐项比较。5,000 组随机矩阵中，4,419 组由精确内核完成并通过独立浮点消元对照，581 组返回回退信号。ARM 测试另验代表性回退输入。宿主机 `-O2` 以同一光栅器切换按轴缓存，300 次变窗的单次均值，圆方程约 42.4 → 12.4 μs，`sin(x)+cos(y)=0.5` 约 126.3 → 41.9 μs，非分离式 `sin(x*y)=0.2` 约 191.5 → 191.5 μs。公式显示的宿主模拟测试中，同文平移单次约 459 → 92 ns，测量后绘制约 824 → 513 ns。交替绘制不同表达式时因缓存未命中，约 456 → 496 ns。尚未测量真机延迟。

[构建工作流](.github/workflows/build.yml) 已接入宿主机回归和 ELF 段权限检查。ARM 模拟需单独运行。仅在非 ptrace 环境下打开 LeakSanitizer。

```bash
tests/run.sh
ASAN_OPTIONS=detect_leaks=1 tests/run.sh
c++ -std=c++11 -O2 tests/plot/plot.cpp -o /tmp/hp39-plot
/tmp/hp39-plot bench
# Python 环境需安装 unicorn 2 与 pyelftools
python3 tests/arm/calc.py build/System/sys.elf
python3 tests/arm/vrom.py build/System/sys.elf
```

---

## 3. 核心代码目录导航

### 新增与核心模块（原生现代灰阶 `Calc` + 12×12 中文 UI）
- `System/applications/user/calc/CasStubs.cpp`：轻量级 Giac 运行时与平台桩层（彻底取代 `libkcasgui.libcpp` 与 `System/applications/user/khicas/`），初始化 28 KB `tab16/24/32`、接管 `back_key_pressed()` 中断与 `dConsolePut()` 输出。
- `System/applications/user/calc/CalcEngine.h` / `CalcEngine.cpp` / `CalcPlotRpn.h`：异步非阻塞启动 Giac CAS 工作线程（28 KB 静态栈、`ON/C` 即时中断、自动 `ans`、`python_compat(0)` + `autosimplify("regroup")`、`wrapAutoSimplify()` 自动合并代数项并保留 `factor`/`expand` 等 58 条指令不化简、`at_int`/`at_integrate`/`at_sum`/`at_limit` 精确结果后化简、`formatGiacSafe()` 极坐标复数转 `polar_complex(r,theta)`、`calcNormalizeMathUtf8()` 完整映射希腊/数学/极坐标/4 字节 `𝐢` 符号且保持 `oo`/容器标签回传语义完整、`VARS` 双槽持久化）+ 四槽（`f1..f4`）RPN 2D 绘图器引擎（支持显式 `f(x)`/`y=...` 极速路径与 `OP_VAR_Y` + ARM `-O2` 自适应 Marching Squares 通用方程 `(LHS)-(RHS)=0` 光栅化、极点跳变过滤与 Giac 1D/2D 回退）。
- `System/applications/user/calc/CalcCatalog.h` / `CalcCatalog.cpp`：125 条常用 Giac CAS 命令目录（8 分类，`.rodata` 零 RAM 占用，支持大小写无关前缀优先筛选）。
- `System/applications/user/calc/CalcPretty.h` / `CalcPretty.cpp`：192 节点 2D 数学公式自然排版渲染器（同时兼容 `^` 与 `**` 幂运算、积分 `∫`、求和 `∑`、连乘 `∏`、极限 `lim`、微分 `d/dx`、n 次根号、分式、上标、下标 `NK_INDEX`、`e^u`、二项式、绝对值、`list[...]`/`matrix[...]`/`set[...]`/`set[ ]` 无前缀容器、`oo`/`-oo` 转 `∞`、`polar_complex`/`|_` 转 6×10 `∠`、顶层逗号序列 `,`、阶乘/撇号、希腊/数学符号、2D 矩阵、隐式乘法与自适应圆括号，复用按需堆分配 `PrettyCtx` 并在退出时由 `calcPrettyReleaseCache()` 释放）。
- `System/applications/user/calc/CalcApp.h` / `CalcApp.cpp`：16 级灰阶现代计算器/绘图器/函数表格一体化 UI（脏区位掩码局部刷新、1 Hz 顶栏缓存、按 `layout_inner_w` 缓存历史卡片 2D 布局避免重复 AST 解析、自动 `ans` 续算、`([{}])` 栈式自动补全括号、历史双槽落盘与旧 UTF-8 历史读入兼容、默认开启的行内自适应 2D 自然排版历史卡片与 2D/1D 切换、可搜索 CAS 目录、`VARS` 管理器、`Both`/`Res`/`In` + `<Prev`/`Next>` 全屏 2D 公式查看器、`f1..f4` 灰阶绘制、矩阵与列表编辑 + 数值求根/极值/交点 + `NUM` 函数值表格、中英双语界面）。
- `System/graphics/ui_hanzi12.h` / `ui_hanzi12.c`：176 字 12×12 UI 汉字点阵表（`4,576 B .rodata`，0 B RAM），由 `UICore.h` 在 `fontSize==12` 时优先匹配渲染。

### 关键修改文件
- `Libs/src/khicas/`（`input_parser.cc` / `identificateur.cc` / `global.cc` / `gen.cc` / `rpn.cc` / `vecteur.cc` / `sym2poly.cc` / `alg_ext.cc` / `gausspol.cc` / `modfactor.cc` / `subst.cc` / `poly.h`）：`input_parser.cc` 启用 `YYINITDEPTH=200`；`identificateur.cc` 停止在 `HP39` 下返回 UTF-8 `"π"`；`global.cc` 默认 `_python_compat_=false`；`gen.cc`/`rpn.cc` 修复极坐标复数 `polar_complex(r,theta)` 并解决 `delete_ref_vecteur()` 中 `imvector` 动态缓冲区泄漏与 `symgcd` 中断空向量崩溃；`vecteur.cc` 补齐 `mrref_impl` 越界防护、合数根式互素分解、`RREF_GAUSS_JORDAN` 安全回退与 `_EXT` 域内枢轴归一化；`sym2poly.cc` / `alg_ext.cc` / `gausspol.cc` / `modfactor.cc` / `subst.cc` / `poly.h` 补齐 `control_c()` 轮询及中断期间空多项式/零分母死循环防护。
- `System/CMakeLists.txt` & `Script/sys_ld.script`：源码构建 `tommath_hp39`（119 `.c` `-marm -O2`）与裁剪 9 模块后的 `giac_cas`（全部 40 `.cc` 紧凑 `-mthumb -Os`，保留 `SysIRQ`/`newlib_stub`/FreeRTOS/`CalcPretty`/`CalcEngine::evalRpnAt` 为 `-marm -O2`），断链预编译归档与无用 `libgmp.libcpp`，启用 `--specs=nano.specs`、`--gc-sections`、`--stub-group-size=65536`、`-fno-exceptions -fno-rtti`，`vmROM` 收缩为 `4M` 并将 `libtommath_hp39` 提升至 Tier 2、`*(.glue_7 .glue_7t)` 提前至 Tier 1、`vmRAM` 起始 `0x02007000`。
- `System/kernel/scheduler/freertos/core/tasks.c` & `System/utils/newlib_stub.c`：新增零 SWI 堆解锁快路径 `vTaskResumeAllFast()`，在 ~99.9%+ `malloc`/`free` 中跳过 SVC 临界区。
- `OSLoader/Config/SystemConfig.h` / `OSLoader/VmMgr/{mmu.c,vmMgr.c}` / `OSLoader/start.c`：4 MB 1 KB Fine L2 VROM（128×1 KB L1 槽位，首 16 KB 钉住）+ `.cached_bss` 10 KB 独占 LRU L2 Victim/预取缓存 + 非缓存 `vm_dma_buf[2048]` 单次 2 KB 直接 DMA + `68 KB VRAM` + `112 KB ZRAM`；修复 `vMainThread_thumb_entry()` `setCPUDivider(CPU_DIVIDE_NORMAL)` 时钟竞态。
- `OSLoader/drivers/stmp_power.c` & `stmp_clkctrl.c`：`POWER_VDDD_TARGET_MV=1475U`（`TRG=27`）与 `setCPUFracDivider(20)`（432 MHz CPU / 216 MHz HCLK 适度超频）。
- `System/core/main.c` & `System/third_party/freertos/include/SysConf.h`：4bpp `g_ui_framebuffer`（`16,256 B`）与 28 KB `g_cas_stack`，移除旧 `KhiCAS` / `PrintTask`，`main_thread` 初始化后自毁释放栈。
- `System/core/SystemConfig.h` / `SystemConfig.c`：两档开机自启（`Off` / `Calc`，兼容旧 JSON）、持久化 `contrast` / `auto_off_min` / `calc_deg` / `calc_approx` / `calc_pretty`、脏标志延迟落盘。
- `System/graphics/UICore.cpp` / `UICore.h` / `UI_English.h` / `UI_Chinese.h`：4bpp + 2D 脏矩形 + `orp_Ascii_6x12` + 下移 `1 px` 基线对齐的 12×12 UI 汉字；移除旧版栅格 `ExistOSlogo.h` 改为纯矢量计算器标志与 `IEC` 电源图标；顶栏/软键/瓷砖/文件/设置/弹窗全局视觉居中对齐；主屏 Hero `Calc` + 均分 `6 px` 间距 2×2 磁贴（`Files` / `Term` / `Sys` / `Set`）；设置页对比度/自动关机/低电保护；终端 `reboot`/`ps`/4 条历史；文本预览器 GBK16 与 4 KB 截断提示。

---

## 4. 真机操作速查

### 全局快捷键
| 按键 | 功能 |
| :--- | :--- |
| `F1`–`F6` | 桌面顶层直达切换：`Apps` / `Files` / `Term` / `Sys` / `Set` / `Info` |
| `HOME` | 关闭弹窗，或从绘图相关视图回到计算页。在计算页返回桌面，`APPS` 可从 Calc 直接退出。开机按住可跳过自启 |
| `VIEWS` | 上下文返回 / 关闭弹窗 / 退出预览器或 `Plot` |
| `SHIFT + ON` | 自动保存配置与历史并同步闪存后安全关机 |
| `ON + [+]` / `ON + [-]` | 实时调节 LCD 对比度 |
| `ON + F5` | 进入 OSLoader 恢复菜单（含全盘格式化回退原厂入口） |
| `ON + F6` | 硬件强制重启 |
| 开机按住 `F2` | 进入 USB 大容量存储数据模式（退出前在电脑安全弹出再按 `VIEWS`） |
| 开机按住 `F3` | 进入 `USB EDB Maintenance` 可写刷机模式（`RO=0`） |

### 原生 `Calc`、2D 公式、绘图器与函数表格快捷键

| 场景 | 操作 |
| --- | --- |
| 计算页 | `F1` 常用 CAS，`F2` 函数，`F3` 或空编辑栏的 `a b/c` 切换精确/近似，`F4` 切角度，`F5` 菜单，`F6` 绘图。`MATH` 查目录，`VARS` 查变量，`SHIFT+VARS` 选符号。 |
| 编辑与退出 | `SHIFT+(` 复制编辑栏，空栏尝试复制最近结果。`SHIFT+)` 粘贴，`SHIFT+ENTER` 输入 `ans`。剪贴板限本次 Calc 会话。超长时原内容保留。`ON/C` 优先取消进行中的任务，其次关闭弹窗或退回编辑。`SHIFT+ON` 关机。 |
| 矩阵和列表 | `SHIFT+4` 打开矩阵，`F1/F2` 循环调整行列（1–5），空单元格按 0。`SHIFT+7` 打开列表，`F1/F2` 增删行，最多 24 行，空行跳过，零值需输入 0。两者用 `ENTER` 前进，`SHIFT+BACKSPACE` 清单元，`F3` 选运算，`F4` 插入，`F5` 求值，`F6` 放弃。提交超长、编辑栏满或 CAS 忙时保留草稿。 |
| 模式和帮助 | `SHIFT+HOME` 或 `SHIFT+SYMB` 打开模式页，可改行内 2D、语言、对比度等。`SHIFT+VIEWS` 或计算页 `SHIFT+0` 看帮助。`F5` 菜单中清空历史、重启 CAS 清变量均需用 `ENTER/F5` 确认，`F6` 取消。 |
| 历史与全屏公式 | `UP` 进入历史，左右滚动，`F1/F2` 复制算式/结果，`F3` 切换已缓存的表示，`F4` 全屏，`F5/BACKSPACE` 删除当前条，`F6/ON` 返回。全屏用方向键平移，`F2` 切 Both/Res/In，`F4/F5` 翻条目。计算页 `SHIFT+F4` 看最近一条。 |
| `SYMB` | 方向键选槽，`ENTER/F1` 编辑，`F2` 启停，`F3/BACKSPACE` 清槽，`F4` 视窗，`F5` 绘图。编辑中用 `F3/F4` 插入 y 和等号，`ENTER/F5` 保存。四槽全关时绘图、表格均提示先启用。 |
| `PLOT` | 从计算页导入编辑栏或选中历史的算式，优先复用相同曲线，其次空槽。满槽回到 `SYMB`，保留全部槽位和编辑栏内容。`F1` 切 Trace/Pan，左右追踪，`SHIFT+左右` 走 10 列，上下切分支和曲线，`1..4` 直选。`F2/F3` 缩放，`F4` 切 Auto/1:1，退格重置。`MATH` 或 `SHIFT+F4` 打开分析，交点取当前和下一条启用曲线，至少一条须显式。`SHIFT+PLOT` 设置视窗。 |
| `NUM` | 每页 6 行、最多两条曲线，`F5` 在多于两条时换列。上下逐行，`F1/F2` 翻页，`F3` 回零，左右或 `F4` 换步长，`SHIFT+NUM` 改起点和正步长。`eq` 表示隐式方程，`~` 表示插值，`--` 表示没有可用样本。 |

---

## 5. 编译、验证与刷机运维手册

### 5.1 本机独立交叉工具链目录（不污染系统）
- **发布与刷机基线（GCC 10.3.1）**：`<workspace>/toolchains/gcc-arm-none-eabi-10.3-2021.10/bin`
- **新版兼容验证（GCC 14.2.1）**：`<workspace>/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin`
- **已编译宿主机工具**：`tools/edb`、`tools/sysigner`、`tools/sbtools/{elftosb,sbloader,sbtoelf}`
- **udev 规则**：本机已部署 `/etc/udev/rules.d/60-hp39gii.rules`（覆盖 `03f0:d507`、`066f:3770` 及 `power/control="on"`）。

### 5.2 标准构建命令（默认关闭 USB 充电）
```bash
cd <workspace>/ExistOS-For-HP39GII
export PATH="<workspace>/toolchains/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH"
cmake -S . -B build -DEXISTOS_ENABLE_USB_CHARGING=OFF
cmake --build build -j"$(nproc)"
```
- 输出镜像（GCC 10.3.1 基线，本轮含引导器与主系统改动，完整验证应配套使用 `OSLoader.sb` 与 `ExistOS.sys`）：
  - `build/OSLoader/OSLoader.sb`（`100,752 B`，1 KB Fine L2 VROM + 10 KB 独占 L2 Victim/预取缓存 + 低电自适应 DVFS/欠压保护与引导中频护航 + Fast SVC SWI + 流式双缓冲 LCDIF DMA 与时钟竞态修复）
  - `build/System/ExistOS.sys`（`3,722,340 B` / `~3.55 MiB`，符号哈希 `27795c4d`）。两套工具链的尺寸与堆地址见[加固指南](HARDENING_GUIDE.md#43-工具链实测对照gcc-1031-vs-gcc-1421)。
- 关键二进制验证命令：
  ```bash
  ./tools/sbtools/sbtoelf -n -z -d build/OSLoader/OSLoader.sb
  arm-none-eabi-nm -S build/System/sys.elf | grep -E " (__HEAP_START|g_ui_framebuffer|g_cas_stack|ui_find_hanzi12|RunNativeCalc|IRQ_ISR|SWI_ISR|vTaskResumeAllFast)$"
  arm-none-eabi-objdump -d build/System/sys.elf | grep -A 10 "<_ZN4giac12giac_yyparseEPv>:"
  ```
  正常预期：`__HEAP_START = 0x02017930`（`336 KB` 逻辑 RAM 内片上连续动态堆 `~241.7 KB`），`IRQ_ISR`/`SWI_ISR`/`vTaskResumeAllFast` 为偶数 ARM 地址，零旧版 KhiCAS/`tjpgd` 符号，且 `giac_yyparse` 含 `movs r3, #200`。

### 5.3 真机刷写命令

通过 `F3` 进入 EDB 维护模式后，先确认 `EOSRECDISK` 为 128 KiB 且 `RO=0`。若同步升级两件镜像，先刷引导器再刷主系统。支持逐页回读的 EDB 可按下列方式在同一次会话完成写入，成功后自动复位。

```bash
./tools/edb -r -s -f build/OSLoader/OSLoader.sb 1408 b -f build/System/ExistOS.sys 1984
```

仅更新主系统且设备上的 OSLoader 已兼容时，可执行 `./tools/edb -r -s -f build/System/ExistOS.sys 1984`。2026-12-11 已实测组合命令。复位后应重新枚举为 `cafe:4003`，并恢复只读 EDB 卷。[完整刷写流程](HARDENING_GUIDE.md#54-步骤-3刷入-nand-flash确认步骤-2-正常后执行) · [当前真机记录](HARDENING_GUIDE.md#61-2026-12-11-真机刷写与复位冒烟)

### 5.4 实时串口遥测（14400 bps `/dev/ttyACM0`）
OSLoader 的 USB CDC-ACM 读取路径使用 14400 bps，输出空闲堆、缺页计数、压缩率和 NAND ECC 等统计。Linux 可通过 `TCSETS2`（`BOTHER`）设置 14400 bps，置 `DTR=1, RTS=0` 后发送无行尾的 `getstatus`。

---

## 6. 后续可选演进方向
1. **真机交互验收**。按[加固指南 §5.5](HARDENING_GUIDE.md#55-步骤-4首次开机与核心功能验收清单) 复测四曲线、矩阵/列表和变量重载，记录 CAS 耗时、最小空闲堆、栈余量和显示残影。
2. **真机电池端 USB PHY 动态功耗验证**：在实机热插拔测试下进一步压低电池待机电流。
3. **刷回原厂 / 救砖路径**：任何时候拔电池 + 按住 `ON/C` 插 USB 可进硬件不可变 `066f:3770` HID 恢复模式，用 `./tools/sbtools/sbloader build/OSLoader/OSLoader.sb -d` 即可恢复。
