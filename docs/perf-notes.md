# 卡顿排查笔记

记录已经踩过的坑与验证过的方法。按"症状 → 怎么查 → 结论"组织。

---

## 一、突然变慢：先查 CPU 频率，再查代码

### 症状

游戏运行一段时间后整体变慢，帧率不稳、操作发滞。改代码、换版本都无效。

### 怎么查

```powershell
# 基准频率（MHz）
Get-Counter '\Processor Information(_Total)\Processor Frequency'

# 相对基准频率的倍数
Get-Counter '\Processor Information(_Total)\% Processor Performance'
```

两个数相乘就是当前实际频率。例如：

```
Processor Frequency      = 2,501 MHz   (基准)
% Processor Performance  = 171.6%
→ 实际频率 ≈ 4,292 MHz
```

如果 `% Processor Performance` 长期在 100% 附近，说明 CPU 卡在基准频率、**完全没有睿频**。

### 为什么

Windows 默认的"平衡"电源方案里，`PROCTHROTTLEMIN`（最小处理器状态）是 **5%**。
部分驱动或后台进程会把频率偏好压到最低，而 `powercfg` 表面上仍显示"平衡"，
看不出异常。

实测数据：基准频率下单线程性能约为睿频时的 **58%**。
主循环的每一段都会同比变慢，原本 4ms 的帧变成 7ms，直接掉出预算。

### 怎么恢复

切一次电源方案再切回来即可重新触发睿频：

```powershell
# 切到高性能
powercfg /setactive SCHEME_HIGH_PERFORMANCE
# 再切回平衡（不必常驻高性能）
powercfg /setactive SCHEME_BALANCED
```

实测这一步之后频率从 2.5GHz 回到 4.3GHz，卡顿消失。

### 教训

**先同步采集环境变量（电源方案、CPU 主频、负载），再动代码。**
本次排查在代码上耗了很久，而真正的变量一直在环境里。

---

## 二、两态读数相同的量不是根因

### 症状

"甩鼠标就卡"。逐帧录制后发现长帧的 99.6% 耗时落在 `glfwPollEvents()` 里。

### 踩的坑

当时得出"每事件 2.1ms"的结论，并据此追查这个数字的来源。
但后来在一次**不卡**的录制里，同一指标仍有 1.7ms/事件。

**卡与不卡，这个量几乎不变。** 它只是被放大的放大器，不是根因。

### 更严重的错误：单位成本算法本身是错的

第一版分析脚本这样算"每事件成本"：

```
档内 p95(loopMs) / 档内平均事件数
```

但同一档位（31+）里事件数从 31 波动到 420，p95 除以均值**没有物理意义**。

用聚合总量一验就露馅：

```
事件总数        = 9,693
pollMs 总和     = 6,343 ms
若按 1.744ms/事件推算 → 需要 16,904 ms
```

推算值是实际的 **2.7 倍**，自相矛盾。真实加权平均是 **0.654 ms/事件**。

### 规则

**任何"每单位成本"的数字，必须用聚合总量交叉验算：**

```
总成本 ≈ Σ(单项成本)
```

对不上就说明算法错了，不要拿它往下推。

---

## 三、事件多通常是症状，不是病因

### 现象

录制数据里偶尔出现一帧 57 个鼠标事件（正常是 1~3 个，占 90%）。

### 真相

看前后帧就清楚了：

```
[4352] ev=  1  loopMs=   4.431
[4353] ev=  1  loopMs=   1.148
[4354] ev=  1  loopMs=   0.693
[4355] ev= 49  loopMs=  95.639   <<< 一次 49 个
[4356] ev=  1  loopMs=   0.444
[4357] ev=  3  loopMs=   3.903
[4358] ev= 57  loopMs= 103.252   <<< 一次 57 个
[4359] ev= 16  loopMs=  28.465
```

这是**积压排空**：主线程被别的原因卡住了 95ms，期间鼠标一直在报事件，
消息堆在队列里，等主线程回到 poll 时一次全取走。

所以"一帧很多事件"是**长帧的结果**，不是长帧的原因。

### 附带发现：WM_MOUSEMOVE 会被 Windows 合并

窗口不及时处理时，队列里的旧 `WM_MOUSEMOVE` 会被新位置覆盖。
所以**统计到的回调次数低于鼠标真实回报率**，不能从录制数据反推鼠标 DPI/轮询率。

---

## 四、GLFW 的线程约束

### glfwPollEvents 只能主线程调用

`src/third_party/GLFW/glfw3.h` 中 `glfwPollEvents` 的声明块（L4524）：

```c
 *  @thread_safety This function must only be called from the main thread.
```

**不能把它挪到独立线程。** 这是 GLFW 的硬约束，不是建议。

### 为什么

GLFW 内部对窗口/事件队列没有加锁保护。从非主线程调用会让
Win32 消息循环与 GLFW 内部状态产生数据竞争。Windows 上还可能
触发 `SetWindowsHookEx` 相关断言。

### 本项目的现状

```
主线程                        渲染线程
├─ glfwInit / 创建窗口        ├─ glfwMakeContextCurrent(window_)
├─ glfwPollEvents             ├─ gladLoadGLLoader
├─ glad 加载函数指针           ├─ 独占 GL 上下文
├─ 玩家物理 / chunk 加载       ├─ 上传 / 绘制 / swap
└─ 零 gl* 调用                └─ 截图
```

上下文由主线程创建，创建后**立刻 `glfwMakeContextCurrent(nullptr)`**，
再交给渲染线程接管（`renderer.h:420`）。同一上下文不能同时 current 在两个线程。

`glfwSwapInterval` 是**上下文绑定**的状态。线程迁移后必须在新线程重新设置，
否则 vsync 失效、帧率失控空转（实测未设置时冲到 5700+ fps）。

### 渲染线程允许调什么

GLFW 3.4 头文件里逐个函数都标了 `@thread_safety`。实测核对结果：

| 函数 | 线程约束 |
|---|---|
| `glfwMakeContextCurrent` | may be called from any thread |
| `glfwSwapBuffers` | may be called from any thread |
| `glfwSwapInterval` | may be called from any thread |
| `glfwGetTime` | may be called from any thread |
| `glfwPollEvents` | **must only be called from the main thread** |
| `glfwGetFramebufferSize` | **must only be called from the main thread** |
| `glfwGetWindowSize` / `GetKey` / `SetInputMode` / 所有回调注册 | **must only be called from the main thread** |

标"main thread only"的有 **90 多个**，涵盖窗口、显示器、输入、剪贴板、手柄的
绝大部分接口。**能把 GL 上下文交给渲染线程，不等于能把窗口操作也交过去。**

### 已知的违规调用（待修）

`src/renderer.h:643` 在渲染线程里调了 `glfwGetFramebufferSize`：

```cpp
// renderFrame() 每帧执行，运行在渲染线程
int fbw = 0, fbh = 0;
glfwGetFramebufferSize(window_, &fbw, &fbh);
```

Win32 后端下这个函数本质是 `GetClientRect`，实测没有崩溃或数据竞争迹象，
但它属于**文档明确不支持的用法**，换平台或换 GLFW 版本都可能出问题。

正确做法：主线程在 `glfwSetFramebufferSizeCallback` 里更新一对
`std::atomic<int>`，渲染线程只读原子值。回调本来就必须在主线程执行，
尺寸变化事件天然在那里。**当前未修，记为待办。**

---

## 五、限帧的取舍

### 240fps 的问题

一帧预算只有 **4.17ms**。这台机器上主循环任何一次 5ms 的抖动都会直接掉一帧。

### 降到 120

预算翻倍到 **8.33ms**，而 240 与 120 在视觉上几乎无法分辨。
留出的裕度比多出来的 120 帧有用得多。

```
默认              119.9 ~ 120.1 fps
--fps 240         234.0 ~ 240.1 fps   (可临时覆盖)
```

**改全局默认值时留运行时开关**（这里是 `--fps N`），
新旧行为免重编译即可对比，也能随时回退。

---

## 六、提交前核对产物

`git add -A` 曾把探针用的 `glfw3.dll`（232KB）带进提交。
`experiments/` 下的探针 exe、临时 CSV、日志都属于脏产物。

**不要靠"记得删"来防误提交**，靠两张网：

1. 提交前 `git status --short` 逐项核对变更清单
2. `.gitignore` 兜底（`experiments/*.exe`、`fps_*.csv` 等）

误入的单独提交移除，不要 amend 到原提交里掩盖过去。

---

## 七、可复用探针

`experiments/` 下三个独立探针，都不依赖游戏本体：

| 文件 | 用途 |
|---|---|
| `cursor_probe.cpp` | 测 Win32 光标系统调用耗时（`SetCursorPos`/`GetCursorPos`） |
| `glfw_poll_probe.cpp` | 裸 GLFW 测 `glfwPollEvents` 每事件成本，三种光标模式对照 |
| `contention_probe.cpp` | 加忙等线程，测 CPU 争抢对 poll 耗时的影响 |

实测基准（本机，32 逻辑核）：

```
GetCursorPos        0.0034 ms/次
SetCursorPos        0.0029 ms/次
PostMessage+Pump    0.0149 ms/次
glfwPollEvents (裸) 0.0156 ms/事件
```

游戏内同一指标约 0.65 ms/事件，比裸探针高约 40 倍。
**这一项尚未归因**，但因为量级上只影响 0.15% 的帧，不构成可感知卡顿，暂记为已知项。
