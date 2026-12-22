# Simple OpenGL — 带 Agent 运行时控制接口的渲染骨架

从 `OpenMinecraft` 仓库抽取第三方依赖搭成的 OpenGL 程序。核心设计是**渲染独占一个线程**，
主线程只处理窗口消息与 Agent 控制命令，因此拖拽窗口时渲染完全不受影响。

## 文档

| 文档 | 内容 |
|---|---|
| [docs/controls.md](docs/controls.md) | **键鼠操作说明** —— 所有按键、鼠标、模式切换、手感参数 |
| [docs/gctl-reference.md](docs/gctl-reference.md) | **gctl 控制通道参考** —— Agent 用的全部命令与协议 |
| [docs/perf-notes.md](docs/perf-notes.md) | **卡顿排查笔记** —— CPU 频率、量化陷阱、GLFW 线程约束、可复用探针 |
| [docs/roadmap.md](docs/roadmap.md) | **功能候选与路线图** —— 还能做什么、现状、涉及模块与代价；**每次功能更新同步维护** |

> `gctl` = `g`（game）+ `ctl`（control），即「游戏控制」。
> 用 `ctl` 而非 `gc` 是为避开 garbage collection 的常见缩写；
> `ctl` 后缀沿用 `systemctl` / `sysctl` 这类 Unix 控制命令的惯例。
> 游戏侧服务端在 `src/gctl.h`，Agent 侧客户端在 `src/gctl_cli.cpp`。
| 本文件 | 架构、实现细节、踩过的坑 |

## 架构

```
主线程                          渲染线程
├─ glfwPollEvents / 窗口消息     ├─ 独占 GL 上下文
├─ 控制通道命令分发              ├─ 全速渲染（限速 120fps）
└─ 零 gl* 调用                  ├─ 截图（glReadPixels）
                                └─ glfwSwapBuffers
```

**关键：GL 上下文是「迁移」而非复制。** 主线程建完窗口立刻 `glfwMakeContextCurrent(nullptr)`
释放，渲染线程再接管。全程只有一个上下文，因此不需要 `wglShareLists`，
也没有 VAO 不参与共享的问题。

## 构建

```bat
build.bat
```

产出 `simplegl.exe`（游戏）、`gctl.exe`（Agent 控制客户端），并把 `libs/glfw3.dll`
复制到 exe 同级目录。

需要 **MSVC**（本机 VS 2022 Community / MSVC 14.44）。

## 运行

```bat
simplegl.exe --control              开启控制通道（默认关闭）
simplegl.exe --control --seconds 60 60 秒后自退
simplegl.exe --frames 300           300 帧后自退
simplegl.exe --capture              离屏渲染 + 自校验 + 存 .local/out/output.png
simplegl.exe --world my.db          指定存档文件（默认 world.db）
simplegl.exe --nostore              不读写存档，用于对照测试
simplegl.exe --noaudio              不启音频设备
simplegl.exe --mute                 启动即静音（游戏内按 M 切换）
simplegl.exe --volume 0.5           总音量 0..1（默认 0.8）
simplegl.exe --fps 240              渲染帧率上限（默认 120）
simplegl.exe --novsync              关垂直同步
simplegl.exe --rawmouse             原始鼠标输入（WM_INPUT，不经桌面光标）
simplegl.exe --menu settings        截图时直接显示某个菜单界面（pause/settings/worlds）
simplegl.exe --cave                 把相机放进地下洞穴截图（核对隧道形状）
```

控制通道启动后把真实端口写入 `.local/control/port.txt`，`gctl.exe` 自动读取。

### 存档

挖掉和放下的方块默认写进 `world.db`（SQLite），退出再进还在。
玩家位置一并保存，下次从原地出生。

只存**被玩家改过**的 chunk。没动过的块每次按噪声重新生成，
结果完全一致，存它只是浪费空间。

`--capture` / `--side` 是自检路径，会自动关掉存档，除非你显式
用 `--world` 指定了一个临时库。

### 防止把自己卡住

放置方块时会检查目标格是否与角色 AABB 重叠（`physics::blockOverlapsBody`），
重叠则拒绝并返回 `would_trap_player`。否则把方块放到脚下会把自己挤进方块里。

**万一真的卡住了，有三条退路：**

1. **能挖开** —— 射线起点在实心方块内部时（`raycast.h` 的特例分支），
   直接命中该方块本身（`dist=0`），所以能挖掉困住自己的那一格。
   正常情况 DDA 会跳过起点体素（避免站方块上拾取脚下），但这个特例必须保留，
   否则眼点被埋进方块后永远打不到任何东西。
2. **能走出去** —— `physics::moveAxis` 检测到「移动前已重叠」时，
   允许该步移动，不再一律回退。否则起点就重叠会导致每一步都被判非法，人锁死。
3. `gctl set` 可以瞬移脱困。

两种情况必须区分（自检里各有一条用例）：

| 情形 | 起点位置 | 行为 |
|---|---|---|
| 站在方块**上** | 空气里 | 跳过脚下，打前方 |
| 卡在方块**内** | 实心格内部 | 命中自身，可挖开 |

### 天空盒

竖向渐变，主色 `(113,163,247)`。几何是一个 `±1` 的立方体从内侧渲染，
顶点位置直接当方向用（`vDir = aPos`），片元按方向的 `y` 分量插值。

### 关键：地平线以下不渐变

```glsl
if (y <= 0.0) {
    FragColor = vec4(uHorizon, 1.0);   // 恒为地平线色
    return;
}
float t = pow(y, 0.55);
FragColor = vec4(mix(uHorizon, uZenith, t), 1.0);
```

**为什么这样设计**：雾是「距离函数」——地面在 `fogEnd` 处完全变成
`kHorizonColor`，与视线方向无关。如果天空盒在地平线以下也做渐变，
屏幕地平线附近的天空颜色就不等于雾色，地面淡出后与天空之间会出现**可见色带**。

早期版本地平线以下用 `mix(uHorizon, uGround, pow(-y, 0.6))` 渐变，
导致高飞俯视时天空出现明显的多边形硬边——**根因就是雾色与天空色不统一**，
不是几何问题。

### 颜色同源

| 用途 | 取值 |
|---|---|
| 清屏色 | `sky::kHorizonColor` |
| 雾色（立方体 / chunk 两个着色器） | `sky::kHorizonColor` |
| 天空盒地平线以下 | `sky::kHorizonColor` |

四个颜色常量都由主色派生：

| 常量 | 计算 | 实际 RGB |
|---|---|---|
| `kMainColor` | 用户指定 | `(113, 163, 247)` |
| `kZenithColor` | 主色 × `(0.55, 0.62, 0.92)` | `(62, 101, 227)` |
| `kHorizonColor` | 主色混白 62% | `(190, 214, 252)` |

> 早期还有 `kGroundColor`（地平线混深灰），随「地平线以下不渐变」一并删除。

### 实测验证 `[实测]`

沿画面竖直中线采样像素，地平线处：

```
y=584  RGB(190,214,252)   ← 天空，正好等于 kHorizonColor
y=585  RGB(175,201,211)   ← 过渡
y=586  RGB(159,188,168)
y=587  RGB(143,175,126)
y=588  RGB(128,163, 86)
y=589  RGB(114,151, 48)
y=590  RGB(109,147, 34)   ← 草地纯色
```

天空侧严格等于 `kHorizonColor`，过渡只有 5 行，无色带无硬边。
高飞俯视 40 格的多边形硬边已消失。

## 光照与体积云

- **逐面明暗**：六个面固定亮度（顶 1.0 / 底 0.5 / ±X 0.6 / ±Z 0.8），
  写进顶点第 7 个 float `aLight`，片元里 `tex.rgb * vLight`。
- **顶点 AO**：每个顶点按 3 个邻格（两侧 + 角落）算四档 `1.0 / 0.83 / 0.66 / 0.5`；
  邻居 chunk 的方块也参与（`ChunkNeighborhood` 18³ 局部块 + 27 邻居版本校验）。
  顶点格式因此从 6 float 变成 7 float，所有相关自检同步更新。
- **体积云**：全屏三角形里 ray-march 28 步（`hash31` + `valueNoise` + `fbm2`，
  高度剖面 `smoothstep` 夹在 120~168 格，风随时间平移），用深度纹理做遮挡。
  `--noclouds` 或 `gctl clouds on/off` 开关。

### 渲染顺序与状态

天空盒**最先画**，且：

- `glDepthMask(GL_FALSE)` —— 不写深度，让后续几何正常覆盖
- `gl_Position = p.xyww` —— 深度固定在远平面
- `glDisable(GL_CULL_FACE)` —— 从内侧看，必须关剔除（画完恢复 `glEnable`）

## 面剔除与顶点绕序

全局开启 `GL_CULL_FACE`（`GL_BACK` + `GL_CCW`），chunk 边缘的重复面只画朝外那一个，
**光栅化量减半**。

**绕序不能凭直觉，必须算。** 顶点顺序决定了面的正反，写反了开启剔除后
那个面会直接消失（出现破洞）。判据是纯数值的：

```
三角形 (a,b,c) 的法线 = (b-a) × (c-a)
与预期外法线点积 ≈ +1  =>  逆时针（正面）
                ≈ -1  =>  顺时针（背面，会被剔除）
```

`experiments/winding_selftest.cpp` 对 chunk 的 6 个面逐个做这个计算。

**这个自检抓到了真 bug**：`+X` 与 `-X` 两个面的绕序原本是反的（点积 -1.00），
其余 4 面正常。因为项目此前从未开启剔除，所以一直没暴露——一旦开启，
方块左右两侧就会消失。

修法是交换这两个面三角形的后两个顶点（**只反顺序，不动 UV**），
修后 6/6 全部 `dot=+1.00`。

调试立方体也单独校验（`debugcube_winding_selftest.cpp`），原本就是 6/6 正确。

> **天空盒必须单独关闭剔除**：它是从内侧观察的，按常规剔除会被整个剔掉。
> 绘制时 `glDisable(GL_CULL_FACE)`，画完 `glEnable` 恢复（不是保持关闭，
> 因为全局默认已改为开启）。

实测：开启剔除前后 `--capture` 的草地像素均为 **78.14%**，逐位一致，
证明没有任何面被误剔；从 +X / -X 两个方向看坑壁均完整无穿透。

### 区块边缘面（当前策略）

**边缘面一律生成，不查邻居。**

`chunkmesh.h` 里 `chunk.get(nx, ny, nz)` 对越界坐标返回 `kBlockAir`，
所以跨 chunk 边界时永远认为邻居是空气，无条件生成该面。

| | |
|---|---|
| ✅ 视觉无缝 | 两边都生成面，交界处不会出现缝隙 |
| ⚠️ 冗余 | 交界处两个面互相遮挡，实际只需 0 个 |
| ⚠️ 不可见几何 | 被对面挡住，画了看不见 |

开启剔除后，这对重复面只画朝外的一个，**光栅化浪费减半**，
但顶点数据仍然存在（显存没省）。

> 彻底消除需要跨 chunk 查询邻居（标准做法），但那会让 `buildChunkVertices`
> 依赖 `World`、破坏「纯函数」分层，且邻居变化时要扩散脏标记。
> 留到做地形起伏时一起处理。

## 无限地形与区块流式加载

地形不再是一次性生成的固定方块，而是跟着玩家无限延伸：
玩家走到哪，周围区块就加载到哪，走远的部分自动卸载。

### 加载形状

以玩家所在 chunk 为中心的**圆柱形**：

```
水平：圆形  dx² + dz² <= R²     —— 视距各方向等距
竖直：方形  |dy| <= R           —— 不缩，飞高处也不会看到地形边缘
卸载：半径 +1 的圆柱（迟滞带）
```

R=5 时水平 81 格/层 × 11 层 = **891 个 chunk**，比方形 11×11×11=1331 省 **33%**。

> 为什么不用真三维球体：R=5 时球体只有 515 个，但玩家飞到 y=48 时
> 相对地形的水平半径会缩到 3 chunk（48 格），小于雾距，**会露出地形边缘硬切面**。

### 渲染距离联动（唯一可调源）

只有 `renderDistance`（chunk 数）可调，其余全部派生 —— 改一个数，雾距、
远平面、加载半径自动跟随，不可能错位。

```
加载半径 = R × 16 格
雾终点   = 加载半径 - 4 格
雾起点   = 加载半径 - 12 格
远平面   = 加载半径 × 1.5
```

约束链（`RenderConfig::constraintsHold()` 断言）：

```
0 < 雾起点 < 雾终点 < 远平面
加载半径 <= 远平面        （否则远平面内出现没加载的空洞）
```

| R | 加载半径 | 雾起点 | 雾终点 | 远平面 | chunk 数 | 方块数据 | 顶点显存 |
|---|---|---|---|---|---|---|---|
| 2 | 32 格 | 20 | 28 | 48 | 65 | 0.3 MB | 0.6 MB |
| 3 | 48 格 | 36 | 44 | 72 | 203 | 0.8 MB | 1.9 MB |
| **5** | **80 格** | **68** | **76** | **120** | **891** | **3.5 MB** | **8.5 MB** |
| 8 | 128 格 | 116 | 124 | 192 | 3349 | 13.1 MB | 20.8 MB |
| 16 | 256 格 | 244 | 252 | 384 | 26301 | 103 MB | 82.1 MB |
| **32** | **512 格** | **500** | **508** | **768** | **208585** | **816 MB** | **291.4 MB** |

默认 `R = 32`。范围 `[2, 32]`。

R=32 的实测代价：208,585 个 chunk（R=16 的 8.0 倍）、5259 万实心方块、
顶点 1273 万（24 字节/顶点 = 291.4 MB）、初始加载约 32 秒；
之后 120fps 稳定，59 次采样里只有 1 次掉到 100.9（启动期最后一次大批量上传）。

注意 chunk 数按 `πR²(2R+1)` 增长——**R 翻倍不是两倍，是 8 倍**，
因为竖直方向也跟着扩。其中 92.9% 是空 chunk（竖直 ±32 层里地形只占约 5 层），
这是最明显的浪费；按地形实际高度裁剪竖直范围能砍掉绝大部分，
但会动 `WorldLoader` 的范围判定，尚未做。

> 早先版本的远平面等于加载半径，后来改成 1.5 倍留余量，这张表已按现行代码修正。

### 每帧加载预算

`kLoadBudgetPerFrame = 64`：改渲染距离时可能需一次性新建上万个 chunk，
分帧完成避免主线程冻结。正常行走一次只需 11~22 个，一帧内完成。

实测：首次加载 891 个用 **14 帧**（891/64 ≈ 13.9）。

> 这是**加载**预算，与 `kUploadBudgetPerFrame = 2`（**上传**到 GPU 的预算）
> 是两个独立机制。

### 运行期修改

```powershell
gctl renderdist              # 查当前值与派生量
gctl renderdist dist=8       # 改（自动重算雾距/远平面，分帧重载区块）
gctl renderdist dist=1       # 会被钳到 2
gctl renderdist dist=99      # 会被钳到 32
```

响应含派生量与资源估算：

```json
{"ok":true,"renderDistance":5,"changed":false,"loadRadius":80.0,
 "fogStart":68.0,"fogEnd":76.0,"farPlane":80.0,
 "expectedChunks":891,"pendingLoad":0,
 "dataMB":3.5,"vertexMB":8.5,"overSoftLimit":false}
```

### 实测数据 `[实测]`

| 项 | 数值 | 说明 |
|---|---|---|
| 启动加载 | **891** chunk | 圆柱 R=5，水平 81 格/层 × 11 层 |
| 实心方块 | **82,944** | = 81 个有内容的 chunk × 1024 |
| 空 chunk | **810** | 891 - 81，全在竖直方向上下 5 层 |
| 顶点总数 | **373,248** | = 81 × 4608 |

只有 `cy=-1` 那一层有地形（地表下 4 层），其余 810 个 chunk 是纯空气——
按用户要求保留 blocks 空间，但跳过绘制。

### 三个关键设计

**1. 空 chunk 保留空间但跳过绘制**

`Chunk::blocks[]` 固定分配（4 KB/个），810 个空 chunk 占约 3.2 MB。
但工作线程发现 `solidCount == 0` 就直接清脏标记、投一个空网格，
渲染侧跳过绘制。代价是内存，省下的是 810 个无意义的 draw call。

**2. 卸载必须防「僵尸上传」**

```
卸载 chunk → 工作线程可能还在算它的网格
          → 算完后把 MeshResult 投给渲染器
          → 渲染器为一个已卸载的 chunk 建 VAO/VBO
          → 显存泄漏
```

三层防护：`Chunk::removed` 标志（工作线程算完检查）、
`Renderer::requestUnload()` 登记 `deadPositions_`、
`processUploads()` 上传前查 `isDead()`。

**3. 重新加载必须立刻清除死亡标记**

第一版在 `processUploads()` 里「先查 `isDead` 再 `revive`」，结果
**重新加载的 chunk 其唯一一次上传被丢弃**，之后 `dirty` 已清、不再产生上传，
网格永远建不起来 —— 实测表现为走远再回原点后**地面完全消失**
（`gpuChunks=0`、`totalVertices=0`、`skipped=1452`）。

修法：加 `Renderer::requestLoad()`，loader 加载时立刻清标记。

### 无泄漏验证 `[实测]`

跑一个 8 字路径，累计飞行 900+ 格（跨 56 个 chunk）：

> 下表是**方形加载时代**（11³=1331）的实测记录，保留作历史参考。
> 改圆柱后同样的判据由 `worldloader_selftest` 覆盖：走远再回来 891→1056，
> 重复同一路径仍为 1056（不增长）。

| 时机 | chunks |
|---|---|
| 起始 | 1452 |
| x=321 | 1452 |
| (321,-321) | 1452 |
| (0,-321) | 1452 |
| **回到原点** | **1452** |

数量全程恒定。若有泄漏，飞 900 格会涨到几万。回到原点后 `gpuChunks`
从 1339 追平到 1451，画面草地无缝延伸到地平线。

> 1452 而不是 1331，是多出 121 个迟滞带残留（12×11×11 = 1452）。
> 这是设计目的，不是泄漏——再走一遍同样路径数量不再增长。

### 分层

```
Player 移动
    ↓ 每帧询问（玩家跨 chunk 时才真正计算）
WorldLoader  ← 新增调度层：算 desired set、diff、调 World/Renderer
    ├─ World::ensureChunk()      → 创建 + 生成地形（幂等）
    ├─ World::removeChunk()      → 标 removed + 移出 map
    ├─ Renderer::requestUnload() → 释放 GPU 资源（渲染线程执行）
    └─ Renderer::requestLoad()   → 清除死亡标记
```

`WorldLoader` 独立成文件而不是塞进 `World`：加载策略是「玩家请求」，
`World` 只该管数据的增删查，符合分层原则。

### 自检

`experiments/worldloader_selftest.cpp` 覆盖：加载范围边界、单 chunk 地形
（顶层草/下方泥土与石头/实心数/空 chunk 0 方块）、移动加载、迟滞带不误卸、
走远再回来的有界性、重复路径不增长、卸载标记。

### 地形分层

一块地从上到下是：

| 位置 | 方块 | 配置字段 |
|---|---|---|
| 地表最顶层 | 草方块 | 固定 |
| 往下 1~3 层 | 泥土 | `cfg.surfaceBlock` / `cfg.dirtDepth` |
| 再往下 | 石头 | `cfg.undergroundBlock` |
| y = `bedrockY` | 基岩 | `cfg.baseBlock` |
| 以上 | 空气 | — |

实测（种子 1337，平原列）：`y=63 草 / 62~60 泥土 / 59~1 石头 / 0 基岩`。

两条容易写错的边界（都踩过）：

1. **泥土的判定必须是 `>=` 而不是 `>`**。
   泥土占 `hi-2 .. hi-1-d` 共 d 层；写成 `>` 只覆盖 `hi-2 .. hi-1-d+1`，
   正好少一层——配置 3 层实际只有 2 层。
2. **基岩必须第一个判**。低洼处 `hi` 可能低到 `hi-1-d <= bedrockY`，
   泥土的条件会先把基岩吃掉，y=0 就变成泥土了。

`selfCheckUnderground` 里的「分层正确」断言逐层核对这四条，
而不是只验「是不是实心」——全填泥土也能满足「实心」，证明不了石头出现过。

### 洞穴

地下用 3D 噪声挖出连通的隧道网络。参数集中在 `terrain::CaveConfig`
（`terrain.h`），生成入口是 `chunkgen.h` 里的 `CaveField`。

**为什么用「两张噪声的零值面求交」，而不是「一张噪声小于阈值」**：

单张噪声的 `|n| < t` 是零值面附近的一层**壳**——它是一张二维曲面，
挖出来是一片片薄饼状的裂缝，走进去会看到顶和底贴得很近。
两张独立噪声的壳相交，交集退化成一维**曲线**——这才是隧道。
`cave_selftest` 的第 4 项用 6 邻域泛洪验证这点：最大连通块占比 92.8%，
说明挖出来的是连成一气的通道，不是一堆孤立小孔。

关键参数与实测值：

| 参数 | 默认 | 说明 |
|---|---|---|
| `threshold` | 0.05 | `|n|` 小于它算「落在壳上」。调大→隧道变粗 |
| `scaleXZ` / `scaleY` | 72 / 40 | 竖直尺度更小 → 洞穴偏扁平，像岩层里的缝 |
| `secondScaleFactor` | 0.63 | 第二张噪声的尺度系数，必须 ≠1，否则两张壳平行 |
| `seedA` / `seedB` | 9001 / 9002 | 必须不同，否则交集退化成单张壳 |
| `surfaceGuard` | 4 | 地表往下 4 格不挖（草 + 3 层泥土） |
| `bedrockGuard` | 2 | 基岩上方 2 格不挖 |

实测（种子 1337，R=16）：石头区挖空率 **3.13%**，有洞穴的列占 **55.6%**，
地表被挖穿 **0 列**。全量世界实心方块 12,758,369（无洞穴时 13,209,288），
顶点数 3,586,200 → **7,605,228**（洞穴挖出新内表面，翻倍是预期的）。

性能：`draw` 0.11–0.19ms → **1.12–1.43ms**，仍在 120fps 的 8.33ms 预算内，
`stutter=0`。生成成本 0.037 → **0.076 ms/chunk**（2.1 倍）。

三处踩过的坑：

1. **别在每格重算 `heightAt`**。`isCave` 需要该列地表高度做保护层判断，
   最初让它在内部自己算，结果一个 chunk 多出 16384 次 `perlin2`，
   生成耗时从 0.038 涨到 **0.533 ms**（14 倍）。改成由调用方传入 `hi`。
2. **噪声必须按粗格点采样再插值**。逐格调 `fbm3` 是 2×3 次 `perlin3`/格。
   改成 4 格采样 + 三线性插值后回到 0.076 ms/chunk，与精确版形状差异仅 0.81%。
   格点按**世界坐标**对齐（16 是 4 的整数倍），相邻 chunk 共用格点，接缝不裂。
3. **保护层要按深度判，不要按 y 比较**。写成 `wy > surfaceH-1-guard`
   实际只护住 `guard-1` 层，第 4 层石头就被挖空了——
   `selfCheckUnderground` 的「保护层实心」当场抓到 96.6%（应为 100%）。

回归：`experiments/cave_selftest.cpp` 7 项断言全过。
`simplegl.exe --cave` 会把相机放进地下空腔截图（坐标由 `cave_deep` 离线搜出）。

## 代码结构

```
src/blocktable.h        方块表：ID → 名字 + 六面纹理层 + 染色（纯数据，唯一定义）
src/chunk.h             Chunk 数据模型与坐标换算（纯数据）
src/chunkmesh.h         顶点生成（纯函数）
src/chunkgen.h          单 chunk 地形生成（纯函数，同步/异步两条路径共用）
src/terrain.h           地形规则：基线高度、起伏参数、分层材质、某列地表高度
src/world.h             Chunk 容器、脏标记调度
src/worldloader.h       区块流式加载调度（按玩家位置算 desired set + diff）
src/storage.h           SQLite 存档（独立 I/O 线程，只存改过的 chunk）
src/audio.h             音效合成与混音（纯 DSP）
src/audio_device.cpp    miniaudio 设备封装（唯一接触 miniaudio 的地方）
src/renderconfig.h      渲染配置：渲染距离（唯一可调源）→ 派生雾距/远平面/加载半径
src/physics.h           AABB 碰撞与重力（纯函数，不认识 Player）
src/raycast.h           体素射线拾取 DDA（不认识 Player）
src/player.h            玩家：状态 + 移动 + 拾取 + 挖/放
src/viewparams.h        跨层契约：眼点 + 朝向（Player 产出，Renderer 消费）
src/debugcube.h         调试立方体：六色参照物的几何与摆放位置
src/renderer.h          渲染线程（只管 Graphics）
src/sky.h               天空盒
src/input.h             键鼠输入采集
src/menu.h              菜单状态机（纯逻辑：光标/滚动/设置项取值范围，不碰 GL）
src/worlds.h            存档目录扫描（文件名 + 大小 + 修改时间）
src/command_handler.h   控制命令的分发与协议转换
src/gctl.h / gctl_cli.cpp  控制通道服务端 / Agent 客户端
src/main.cpp            主线程编排
```

### 依赖方向是单向的

```
viewparams.h             跨层数据契约（只依赖 glm）
blocktable.h             方块定义（只依赖 cstdint，谁都能用）
      ↑        ↑
  physics / raycast      不知道有 Player，只接受 Body / 起点+方向
      ↑
  player                 知道 world/physics/raycast/viewparams
      ↑
  worldloader            知道 world/renderer，按玩家位置调度加载卸载
      ↑
  renderer               只收 view::Params（眼点+朝向），不知道有 Player
      ↑
main / command_handler   只做编排与协议转换
```

`ViewParams` 定义在 `src/viewparams.h`，而不是放在 `player.h` 或 `renderer.h`：

- 这份数据由 Player 产生（它有位置与朝向），被 Renderer 消费（它算 view 矩阵）
- 若定义在 `player.h`，`renderer.h` 就要依赖它；反之亦然
- 提到最底层独立定义后，**两边互不依赖**，都只依赖 `viewparams.h`
- `main.cpp` 里不再需要逐字段转换，直接 `renderer.setView(player.view())`

> 之前是两份字段完全相同的 struct 各自定义，main 里手工拷贝字段。
> 加一个字段就要改两处结构体 + 两行转换，漏一处会静默丢数据（编译不报错）。

**判据是「谁请求，逻辑就放在谁那里」**：

- 挖/放是玩家发起的 → 逻辑在 `Player::dig()` / `Player::place()`
- 射线起点/方向/拾取距离是玩家属性 → 在 `Player::pick()`
- 物理推进是玩家运动 → 在 `Player::update()`
- `renderer` 拿到的只有 `ViewParams{eye, yaw, pitch, roll}`，**不含 vy/onGround/fly**
  这类运动状态，也不做任何物理
- `command_handler` 只把参数解析成调用、把结果转成 JSON，不自己算物理量

`Player` 刻意不复用 `input::State`，而是自定义 `PlayerInput`，
这样 `player.h` 不依赖输入采集层，依赖保持单向。

## 重力与碰撞

角色是 0.6 × 1.8 × 0.6 的 AABB（MC 玩家尺寸），有重力、跳跃和方块碰撞。

### 坐标语义（重要）

`CameraState.x/y/z` 是**脚底中心**，不是眼睛位置。眼睛 = `y + physics::kEyeHeight`(1.62)。

带碰撞后必须用脚底做判定，所以这个语义是基础约定。`gctl state` 会同时返回
`cam.y`（脚底）和 `cam.eyeY`（眼睛）便于读数。

**射线必须从眼睛出发，不是脚底。** `pick` / `dig` / `place` 三处统一走
`eyePosOf(cam)`（内部 `cam.y + kEyeHeight`）。改动坐标语义时若漏掉射线起点，
准星与实际命中会差一个眼高（1.62 格），而这种错位看着「差不多对」很难发现。

判据可以手算核对：眼高 1.62，低头 60° 打地面，斜距应为 `1.62/sin60° = 1.870`；
实测 1.871。悬停在 y=2 垂直下看，距离应为 `3.62`；若从脚点发出会是 `2.0`，
两者差一个眼高，可据此区分。

### 物理参数

| 参数 | 值 | 说明 |
|---|---|---|
| 重力 | 32 格/s² | MC 约 32 |
| 跳跃初速 | 9.0 格/s | 实测最高点 1.23 格 |
| 终端速度 | 50 格/s | 防高速穿透 |
| 单子步最大位移 | 0.45 格 | 位移超限自动拆子步，防穿透 |

### 逐轴分离碰撞（关键）

**不能**一次算完总位移再统一判断——那样斜着撞墙会「粘住」。正确做法是
X → Z → Y 逐轴试探，每个轴单独判重叠、重叠则回退并清零该轴速度。

实测：斜向（W+D）撞一堵长墙，`z` 稳定停在 **-1.6997**（墙正面 -2 + 半宽 0.3，
理论值 -1.7），同时 `x` 沿墙滑行了 6 格。这就是逐轴分离生效的证据。

### 自由飞行

按 **F** 切换（或 `gctl fly on/off`）。

**飞行模式无碰撞箱**：不受重力、不撞方块，可穿过地形自由观察。
水平移动按 yaw，前后同时带视线俯仰分量（看向上下时按 W 会沿视线飞）。

### 速度倍率

| 键 | 效果 |
|---|---|
| `-` | 速度 ×0.5 |
| `=` | 速度 ×2 |
| `0` | 恢复默认 |

倍率范围 `[0.125, 32]`（钳制），作用于基础移动速度。

> 三个键都用**按下沿**检测（`GLFW_PRESS` 时置标志，主循环取走即清），
> 所以按住不放只生效一次，不会每帧都乘。
> 当前倍率可在 `gctl state` 的 `speedScale` / `effectiveSpeed` 看到，
> 或用 `gctl speed up=1|down=1|reset=1` 模拟按键。

### 操作

| 输入 | 动作 |
|---|---|
| **W / S / A / D** | 水平移动（不受俯仰影响） |
| **Space** | 跳跃（重力模式，按下沿触发）/ 上升（飞行模式） |
| **Shift** | 下降（仅飞行模式） |
| **Ctrl** | 加速 3 倍（临时，与速度倍率相乘） |
| **F** | 切换飞行模式（飞行时无碰撞） |
| **-** / **=** / **0** | 速度 ×0.5 / ×2 / 恢复默认（按下沿） |
| **鼠标左键 / 右键** | 挖 / 放方块 |
| **Tab** | 切换鼠标捕获 |

### 命令

```powershell
gctl fly on|off     # 切换自由飞行
gctl speed up=1     # 速度 ×2（等价按 =）
gctl speed down=1   # 速度 ×0.5（等价按 -）
gctl speed reset=1  # 恢复默认（等价按 0）
gctl jump           # 请求一次跳跃
gctl debugcube off  # 隐藏调试立方体（默认开，省一次 draw call）
gctl state          # 返回 vy / onGround / fly / eyeY / debugcube
```

### 实测 `[实测]`

| 场景 | 结果 |
|---|---|
| 站立 | `y=0, vy=0, onGround=true`，不下陷 |
| 从 y=10 自由落体 | 落地 `y≈0, vy=0, onGround=true` |
| 跳跃 | 最高点 **1.2877**（自检 1.228，理论 1.266） |
| 飞行悬停 | `y=10` 一秒不动，`vy=0` |
| 飞行上升 0.8 秒 | `y: 10 → 16.7` |
| 关闭飞行 | 立刻下落，`vy=-19.868` |
| 正面撞墙 | 停在 `z=-1.6989`（理论 -1.7） |
| 斜向撞墙 | `z=-1.6997` 被挡，`x` 滑行 6 格 |
| 低头 89° 朝脚前放置 | `would_trap_player`，拒绝 |
| 眼点埋进方块后 pick | 命中自身 `dist=0.000`，能挖开脱困 |
| 身体被方块包住后走 | `z: 5 → 2.4765`，成功脱困 |

`experiments/physics_selftest.cpp` 覆盖：自由落体落地、跳跃高度、站立稳定性、
落地后 vy 归零、逐轴分离滑行、走出边缘掉落、高速不穿透、飞行无重力。

## 挖方块 / 放方块

准星指向哪个方块就挖哪个。用**体素射线 DDA**（Amanatides & Woo）从相机沿视线
逐格前进，每步只跨一个体素边界，因此不会漏格。

### 操作

| 输入 | 动作 |
|---|---|
| **鼠标左键** | 挖掉准星指向的方块 |
| **鼠标右键** | 在命中面的外侧放一个草方块 |

拾取距离 **5 格**（`game::kReachDistance`）。

### 关键实现点

**1. 拾取方向必须与渲染方向同一公式**

`raycast.h` 的 `forwardFromAngles(yaw, pitch)` 返回 `(sy·cp, sp, -cy·cp)`，
与 `renderer.h` 里构造 view 矩阵用的公式完全一致。两处若不一致，
准星指向和实际挖到的方块会错位。

**2. DDA 而不是采样**

采样（沿射线每隔 0.1 格取点）会漏掉薄墙；DDA 每步只跨一个边界，不会漏。
`experiments/raycast_selftest.cpp` 里专门用一堵 1 格厚的墙验证这点。

**3. 跳过起点所在体素**

站在方块里时不应拾取到自己脚下，所以循环从第一次跨边界开始。

**4. 放置位置 = 命中方块 + 面法线**

挖是去掉 `block`，放是往 `block + normal` 写。法线在 DDA 里由跨越方向取反得到。

**5. 放置会自动创建缺失的 chunk**

地面只生成了 `cy=-1` 那一层 chunk。往地面上方（`y=0`）放方块需要 `cy=0` 的 chunk，
它一开始不存在——若"目标 chunk 不存在就拒绝"，玩家永远没法在地面上搭东西。
`place` 用 `World::setBlockAt()`（内部 `getOrCreateLocked`）自动创建，
响应里用 `newChunk` 字段标明是否新建。

**6. 真机与 Agent 走同一条链路**

鼠标点击经 `input::Controller` 累积计数，主循环取出后调用同一个
`handler.doDig()/doPlace()`；Agent 用 `gctl dig` / `gctl place` 调同样方法。

### 命令

```powershell
gctl pick                     # 查准星指向：返回 block 坐标、法线、类型、距离
gctl dig                      # 挖掉指向的方块
gctl place                    # 在命中面外侧放方块（可加 block=2 指定类型）
```

### 实测 `[实测]`

| 场景 | 结果 |
|---|---|
| 眼高 1.6 低头 60° pick | 命中 `(0,-1,-1)`，法线 `+Y`，距离 1.848 |
| 平视 pick | `hit:false`（地面在脚下，射不到） |
| dig | `old:1 → new:0`，getblock 确认变空气 |
| 挖后重 pick | 射线穿过空洞命中更远的 `(0,-1,-2)`，法线 `+Z` |
| place | 放在 `(0,-1,-2)+(0,0,1)` = `(0,-1,-1)`，填回原处 |
| 挖 3×3 坑 | 坑壁草边 + 泥土、坑底泥土纹理，`built` 正常递增 |
| 往地面上方搭方块 | `newChunk:true`，`chunks 16→17`，`solid +1`，能连续叠 3 层 |

> 注意 `gpuChunks` 会比 `chunks` 滞后一帧（每帧限量上传 2 个），
> 等一帧即追平，不是 bug。

`experiments/raycast_selftest.cpp` 覆盖：轴向命中与法线、斜射不漏格、
超出 reach、跳过起点、视线方向与渲染器一致。

## 存档

挖掉和放下的方块写进 SQLite（`world.db`），退出再进还在。
玩家位置一并保存，下次从原地出生。

| 文件 | 职责 |
|---|---|
| `src/storage.h` | `ChunkStorage`：独立 I/O 线程，队列交换，不碰 World |
| `src/chunkgen.h` | 库里没有的 chunk 由存储线程现生成 |

### 只存改过的 chunk

`Chunk` 有 `modified` 标志。地形生成和存档载入都不置位，
只有 `World::setBlockAt`（玩家挖放路径）置位。

默认 R=32 时有 208585 块 × 4096 字节 = 816 MB。全存等于把噪声地形复制一份，
而它每次生成结果完全一致。实测挖一个方块后退出，只提交 1 个 chunk，
库文件 16 KB。

**为什么不用「和生成结果比对」代替标志位**：玩家挖了又放回原位，
内容与生成结果相同，但这次改动仍需记录——否则以后调地形参数，
这块会被重新生成成别的东西，而玩家明明定过它。这个区别只有
写入时才知道，事后比不出来。

### 三条写入时机

| 时机 | 路径 |
|---|---|
| chunk 卸载（走远了） | `WorldLoader::onUnload` 回调里先快照再 `removeChunk` |
| 程序退出 | `saveAllModified()` 遍历所有 `isModified` 的块 |
| 玩家位置 | 退出时写进 `meta` 表 |

顺序不能反：`onUnload` 必须在 `removeChunk` **之前**，否则数据已丢。
退出流程是「先落盘 → 停工作线程 → 停渲染器」。

### 实测 `[实测]`

| 场景 | 结果 |
|---|---|
| 挖 (0,63,0) 后退出 | `提交 1 个改动过的 chunk，全部完成` |
| 重启后 getblock | `block=0`，旁边 (0,63,1) 仍是 1 |
| solid 计数 | 13209288 → 13209287（正好少一个） |
| 第二次退出 | `提交 0 个`（dirty 已清，不重复写） |
| 传送到 (40,80,-30) 后重启 | 恢复到 (40,79.99,-30)，日志 `从存档恢复玩家位置` |
| 库文件大小 | 16 KB（1 个 chunk + meta） |

`experiments/persistence_selftest.cpp` 走真实链路（真启动存储线程、
真写库、真读回），三段：写入→重开→未改块不写库。

## 音效

挖、放、脚步、起跳、落地各有独立音效，**全部由代码合成，没有任何音频文件**。

| 文件 | 职责 |
|---|---|
| `src/audio.h` | 波形合成 + 混音器（纯 DSP，不碰设备） |
| `src/audio_device.cpp` | miniaudio 设备封装（唯一接触 miniaudio 的地方） |

### 为什么分成两个文件

`miniaudio.h` 4.16 MB。把它 include 进 `audio.h` 会让每个包含 `audio.h`
的翻译单元都编译一遍这 4 MB。所以 `MA_IMPLEMENTATION` 只放在
`audio_device.cpp` 里，`audio.h` 只留声明。

好处是 `audio_selftest` 只包含 `audio.h` 就能测波形，不需要声卡、
不需要链接任何音频库，约 2 秒编译完。

### 程序化合成

| 音效 | 时长 | 做法 |
|---|---|---|
| Dig | 140 ms | 白噪声过低通做碎裂感 + 150 Hz 低频土体 |
| Place | 100 ms | 更低截止（1.1 kHz）+ 95 Hz，比 dig 钝 |
| Step | 70 ms | 极短噪声，触发时 gain 给 0.32 |
| Jump | 160 ms | 240→520 Hz 指数滑音 |
| Land | 160 ms | 80 Hz 闷响 + 少量灰尘噪声 |

零版权风险、零体积。参数都在代码里，改一个数字就换手感。

两个细节决定了它们不会听起来像电子合成器：

- **包络有 attack**（2–4 ms 线性起音）。直接用 `exp` 起音会从 0 突跳到 1，
  听感上是「咔」的一声爆音。自检里断言首样本 < 0.02。
- **音高交替**。连续挖方块时同一个样本反复播会像复读机，
  所以每次触发在 0.95/1.05 之间交替。

### 混音与限幅

16 个 voice，全忙时抢占「进度最靠后」的那个——快速连点时玩家想听的是
最新一下，而被抢的那个本来也快播完了。

软限幅分段：`|x| <= 0.8` 原样通过，超过后渐近到 1.0。
第一版用了 `x/(1+|x|)`，实测把 0.9 峰值压到 0.47，动态范围全丢
（gain=1.0 与 gain=0.25 的峰值只差 1.4 倍，听起来毫无区别）。

### 采样率换算

clip 自带 `sampleRate`（48000），播放时步进 = `clip.rate / device.rate × pitch`。
所以设备开成 44100 甚至蓝牙耳机的 16000 都不用重新合成素材。

### 线程模型

```
主线程  audio::play()     → 加锁写 voice 槽位
回调线程 mixer.render()   → 取走、混音、写设备缓冲
```

主线程绝不调用会阻塞的同步接口，游戏逻辑不会被声卡卡住；
回调线程也绝不碰 World / Player，只处理 float。

### 实测 `[实测]`

| 项目 | 结果 |
|---|---|
| 后端 | WASAPI 48000 Hz |
| 设备回调速率 | 5.439 秒涨 261600 帧 = **48096.8 Hz**，误差 0.2% |
| 触发 → voice | `voices:0 → 1`，`triggered` 累加 |
| 静音时 | `played:false` 且 `triggered` 不增加（能区分静音和故障） |
| exe 体积 | 380 KB → 1.72 MB（miniaudio 编进去） |
| 首次构建 | audio_device.obj 约 15 秒，之后缓存复用 |

**判断音频是否真的在跑，看 `gctl sfx status=1` 的 `frames` 字段，
不要只看 `started`。** `started:true` 只说明 `ma_device_start` 返回成功，
驱动仍可能接受启动却不给回调；`frames` 每 10 ms 应该涨 480。

`experiments/audio_selftest.cpp` 覆盖 69 项：时长/峰值/起音无爆音、
合成可重现、五个音效两两相关系数 < 0.8、未触发时纯静音、
播完自动回收、采样率换算、pitch、voice 抢占上限、gain 线性度、
空素材与越界枚举不崩。

## 方块表与材质

方块不再写死在代码里，而是由 `src/blocktable.h` 一张表驱动。

### 表结构

```cpp
struct BlockDef {
    const char* name;      // "stone"
    int   faces[6];        // 六面各用哪一层：0=+Y 1=-Y 2=+X 3=-X 4=+Z 5=-Z
    float tint[3];         // 染色，只有草方块顶面非白
};
inline constexpr BlockDef kBlockDefs[kBlockTypeCount];
```

| ID | 名字 | 说明 |
|---|---|---|
| 0 | `air` | 占位，不渲染 |
| 1 | `grass_block` | 顶=草顶（染色）、侧=草侧、底=泥土 |
| 2 | `dirt` | 六面同图 |
| 3 | `stone` | 六面同图 |
| 4 | `cobblestone` | 六面同图 |
| 5 | `sand` | 六面同图 |
| 6 | `gravel` | 六面同图 |
| 7 | `oak_log` | 顶/底=年轮、侧=树皮 |
| 8 | `oak_planks` | 六面同图 |
| 9 | `bedrock` | 六面同图 |
| 10 | `sandstone` | 顶=平滑、底=粗纹、侧=层理 |
| 11 | `coal_ore` / 12 `iron_ore` | 六面同图 |
| 13 | `snow` | 六面同图 |
| 14 | `bricks` / 15 `stone_bricks` | 六面同图 |
| 16 | `bed` | 六面同图（`assets/textures/bed.png`）；放下后把重生点设为床顶 |

23 个纹理层（`kLayerCount`；19 个方块贴图 + 床 + 木/石/铁镐图标），顶点格式 `pos(3) + uv(2) + layer(1)` = 6 float，
`layer` 指向纹理层。加方块只需在 `kBlockDefs` 末尾追加一行，
**`chunkmesh.h` 一行都不用动**。

### ID 只追加，不复用、不重排

方块 ID 原样写进存档（`chunk.blocks[]` 是 `uint8_t` 落盘）。
一旦把 2 号从泥土改成石头，所有老存档的地下都会变石头。
新方块一律拿「当前最大值 + 1」，中间有空号也不回收。

### 染色在加载贴图时预乘

MC 的 `grass_block_top.png` 是**灰度图**（实测 256 像素全部 R==G==B，
R 范围 112~195），靠 colormap 染色。本项目的做法：

1. 加载时逐像素乘 `kGrassTint`（`#91BD59`，取自 MC `colormap/grass.png`
   在 (50,170) 处的实测值，对应平原 temp=0.8 / downfall=0.4）
2. 顶点仍是 6 个 float，不进颜色属性

**前提**：同一层不会被要求染成两种颜色。当前满足（只有草顶需要染）。
将来做生物群系（同一张图按位置换成不同绿）时这个前提就不成立，
要把 tint 挪进顶点属性（每顶点多 3 float，顶点数据涨 50%）。

### 侧面不需要染色

MC 1.20.6 的 `grass_block_side.png` **本身就是绿色的**（首像素 `#74B44A`），
不是灰度。模型 JSON 里只有 `top` 和 `overlay` 带 `tintindex`，`side` 没有。
所以侧面直接拿来用，不需要染色。

`grass_block_side_overlay.png` 是灰度 + alpha 的高光层，跳过它只少一点层次，
不影响正确性——本项目没有 alpha blending，加了反而会画成实心色块。

### 必须用最近邻过滤

```cpp
glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
```

否则 16×16 像素图会被线性插值糊成一片，失去像素风。

### 上下文必须是 4.2+

`glTexStorage3D` 是 **GL 4.2** 的函数。用 3.3 上下文时 GLAD 不会加载它的入口点
（`glad.c` 里 `if(!GLAD_GL_VERSION_4_2) return;`），函数指针保持 NULL，
**调用会直接访问空指针崩溃**（`0xC0000005`，无任何输出）。

所以 `main.cpp` 请求 **4.6 Core**。这是 GLAD 与这块显卡共同支持的上限。

### 验证 `[实测]`

两个自检 + 一张截图：

- `blocktable_selftest`：ID 与下标对齐、层索引不越界、每层都被用到且连续、
  只有草染色、越界 ID 安全回落、名字反查唯一、六面语义正确
- `blockrender_selftest`：走真实链路 `setBlock -> buildChunkVertices -> 解出层号`，
  断言 17 种方块每面用的层都等于表里写的；并检查「没有方块回落泥土层」
  （旧行为已消失）、相邻方块隐藏面剔除仍正确
- `--showcase`：相机前摆一排全部 17 种方块，肉眼核对名字/ID/贴图三者一致
- `--cave`：把相机放进地下洞穴空腔截图，肉眼核对隧道形状（数字自检证明不了形状）
- `cave_selftest`：洞穴存在性、地表/基岩保护层完整、隧道连通性（泛洪）、
  纯函数性、开关生效、插值版与精确版形状一致

## Chunk 系统

地形由 16×16×16 的 Chunk 组成，取代了早期的整体地面网格。

| 文件 | 职责 |
|---|---|
| `src/chunk.h` | 数据模型与坐标换算（纯数据，不碰 GL） |
| `src/chunkmesh.h` | 由 Chunk 生成顶点（纯函数，可单测） |
| `src/chunkgen.h` | 由坐标生成方块数据（纯函数，同步/异步两条路径共用） |
| `src/world.h` | Chunk 容器、脏标记调度 |
| `src/storage.h` | SQLite 存档，独立 I/O 线程 |

### 坐标换算必须用向下取整

C++ 的整数除法对负数**向零截断**：`-1 / 16 == 0`，但方块 y=-1 属于 chunk `cy=-1`。
必须用 `floorDiv` / `floorMod`。这个错误只在负坐标出现，只测正半轴发现不了，
所以 `experiments/chunk_selftest.cpp` 里专门有负坐标用例。

### 网格策略：隐藏面剔除 + 边缘可见

- 邻居在**本 chunk 内**：是空气才生成该面
- 邻居**越出本 chunk**：一律生成（按约定「边缘面暂时可见」，不查邻居区块）

顶点计数规则（容易算错）：

| 部位 | 顶点数 |
|---|---|
| 顶面 | 6（1 个四边形） |
| 底面 | 6（1 个四边形） |
| 侧面 | 12（草边 + 泥土各 1 个四边形） |

所以**六面全可见的方块是 60 顶点，不是 36**。一个 16×16 满层 = 3840 顶点。

代价：因为边缘一律出面，每个 chunk 会多出底面和内部边界的侧面。
64×64 地面 4×4=16 个 chunk，共 98,304 顶点（4 层实心时）。等以后做跨 chunk
邻居查询会降下来。

### 脏标记 + 异步重建

```
主线程                    网格工作线程              渲染线程
  │                           │                       │
  ├─ setBlock 标脏            │                       │
  │                           ├─ 取脏 chunk            │
  │                           ├─ 加锁拷贝 4096 字节     │
  │                           ├─ 算顶点（不碰 GL）      │
  │                           └─ 推入 uploadQueue ────►│
  │                                                   ├─ 每帧限量上传（默认 2）
  │                                                   └─ 绘制
```

四条约束：

1. **工作线程绝不碰 GL**，只算 `std::vector<float>`，上传由渲染线程做。
2. **拷贝后再算**：加锁只做 `memcpy(4096B)`，算顶点在锁外，避免长时间持锁。
3. **版本号防过期**：算完比对 `version`，期间内容又变了就丢弃，避免旧数据覆盖新数据。
4. **每帧限量上传**：默认 2 个 chunk，避免一次性上传造成掉帧。

退出顺序：**先停工作线程，再停渲染器**，否则工作线程可能往已销毁的对象投递数据。

### 控制命令

```powershell
gctl chunks                                    # chunk 数、实心方块数、顶点数、重建统计
gctl setblock x=2 y=-1 z=2 block=0             # 改方块（block=0 是空气）
```

> `setblock` 的方块 id 用 `block=` 而不是 `id=`：命令 JSON 里已有 `id`（命令序号），
> 用 `id` 会被解析成命令序号，导致设置错误的方块类型。这个坑实际踩到过。

实测 `[实测]`（4 层地面，16 chunk，16384 方块）：

| 操作 | 结果 |
|---|---|
| 初始 | `solid:16384`，`built:16`，`uploaded:16`，98,304 顶点 |
| 挖掉 16 个方块 | `solid:16368`，`built:32`，`uploaded:32` |
| 帧率 | 240 fps 不掉 |

## 天空盒

包裹相机的大立方体，从内侧渲染，片元着色器按视线方向的 y 分量做垂直渐变。
不用 6 张天空贴图——纯色渐变用几何更简单，也省掉纹理资源。

主色调 **`(113,163,247)`**，三档配色：

| 位置 | 颜色 | 说明 |
|---|---|---|
| 天顶 | 主色 × `(0.55,0.62,0.92)` | 压暗偏紫，制造纵深 |
| 地平线 | 主色混白 62% | 泛白，接近雾霾 |
| 地面下 | 地平线混深灰 45% | 低头时露出的部分 |

渐变曲线用 `pow(y, 0.55)`，让过渡集中在地平线附近、天顶更均匀。

### 关键：雾色与清屏色必须等于地平线色

`sky::kHorizonColor` 是**单一来源**，同时供三处使用：

```cpp
glClearColor(kHorizonColor...)   // 清屏
glUniform3fv(uFogColor_, ...)    // 距离雾
// 天空盒自身的地平线色
```

否则地面远处会淡出成深灰，而天空是蓝的，接缝一眼可见。自校验的背景色基准
也从这个常量推导，不再写死颜色值。

### 渲染顺序

天空盒**最先画**，且关深度写入（`glDepthMask(GL_FALSE)`）、
用 `gl_Position = p.xyww` 让它恒在远平面，后续几何正常覆盖它。
天空盒从内侧看，绘制时需临时关闭面剔除。

## 显示参数

窗口 **1920×1080**，垂直视场角 **70°**。两者集中定义在 `renderer.h` 顶部：

```cpp
inline constexpr int   kWindowWidth  = 1920;
inline constexpr int   kWindowHeight = 1080;
inline constexpr float kFovYDegrees  = 70.0f;
```

`main.cpp` 与 `renderer.h` 都从这里取值，避免两处投影矩阵不一致。

自校验的覆盖率判据也随 FOV 自动推导（`可视高 = 2·d·tan(fovY/2)`），
不写死百分比——否则从 45° 改到 70° 时立方体占比从 8% 掉到 2.8%，固定阈值会误判。

### HUD 上的 draw 耗时

左上角状态面板第二行是 `DRAW x.xxMS`，即**本帧 `drawChunks` 阶段的耗时**。
它与 `--prof` 输出的 `draw=` 是同一处测量，区别只在口径：

- `--prof` 的 `draw=` 是 60 帧窗口的**算术平均**，每窗口末尾才输出一次；
- HUD 的 `DRAW` 是**逐帧指数滑动平均**（α=0.1，约 10 帧收敛）。

为什么不直接把窗口均值搬到 HUD：`drawMsAcc_` 是窗口内累加、末尾清零的，
中途读到的值是「窗口内总和」，会从 0 一路涨到 60 倍，看起来像剧烈抖动。
EMA 则每帧都成立，数字稳定又跟得上变化。

实测两者对得上（同一时刻采样 6 次，偏差 ≤ 0.13ms）：

| 窗口均值 `draw=` | HUD `drawEma=` |
|---|---|
| 1.12 | 1.26 |
| 1.15 | 1.14 |
| 1.14 | 1.25 |
| 1.18 | 1.11 |
| 1.15 | 1.18 |
| 1.13 | 1.13 |

`drawMsEma_` 是 `std::atomic<float>`，渲染线程写、主线程经 `renderer.drawMs()`
读一份快照塞进 `HudState::drawMs`，和其余 HUD 字段走同一条路径。

## 键鼠操控

第一人称自由移动。真实键盘与 Agent 虚拟输入写进**同一个输入状态**，
因此沙箱里没有焦点、`SendInput` 不可用时，仍可用控制通道完整验证移动逻辑。

| 按键 | 动作 |
|---|---|
| **W / S** | 前进 / 后退（沿视线水平方向，不受俯仰影响） |
| **A / D** | 左移 / 右移 |
| **Space / Shift** | 上升 / 下降 |
| **Ctrl** | 加速（3 倍） |
| **鼠标移动** | 转视角（灵敏度 0.12 度/像素，俯仰夹紧 ±89°） |
| **Tab** | 切换鼠标捕获（释放后才能拖窗口标题栏） |
| **左键**（未捕获时） | 重新捕获鼠标 |
| **ESC** | 打开 / 关闭暂停菜单（设置也在这里） |
| **↑↓ ←→ Enter** | 在菜单里选择与调值 |
| **1-9 / 滚轮** | 选物品栏格子 |
| **E** | 打开 / 关闭背包界面（36 格，64 堆叠，左键拿放、右键拿一半） |

移动速度默认 **3.0 单位/秒**，可用 `gctl movespeed speed=5` 调整。

### Agent 侧验证移动

```powershell
gctl input key=W action=press      # 按住前进
gctl state                          # 观察 cam.z 变化
gctl input key=W action=release    # 松开
gctl mouse 100,0                    # 鼠标右移 100px（yaw +12°）
gctl clearinput                     # 清空所有虚拟按键
```

实测 `[实测]`（速度 3.0，各按 1 秒）：

| 操作 | 位移 | 结论 |
|---|---|---|
| W 前进 | z: 3.2 → 0.109 | 3.09 单位，符合 |
| D 右移 | x: 0 → 3.085 | 符合 |
| Space 上升 | y: 0 → 3.092 | 符合 |
| Ctrl+W | z: 10 → 0.766 | 9.23 单位，3 倍速符合 |
| 鼠标 100px | yaw: 0° → 12.0° | 100×0.12，精确 |
| 鼠标 50px | pitch: 0° → −6.0° | 50×0.12，精确 |

## 菜单

启动时若有**两个以上存档**且没显式 `--world`，会先出一个选档界面；
只有一个就直接进，没有就新建 `world.db`。日常开发和自检路径不受影响。

游戏里按 **Esc** 打开暂停菜单：Resume / Settings / Save and Quit。
设置项包含渲染距离、帧率上限、鼠标灵敏度、总音量、静音、HUD、垂直同步，
**改完立刻生效**（改渲染距离会重算雾距与远平面）。

菜单是模态的：打开时释放鼠标、整段跳过游戏输入。
实测菜单关闭时按住 W 一秒移动 3.094 格，打开后再按两秒位置不变。

分层：`src/menu.h` 是纯状态机（光标、滚动窗口、取值范围），
不碰 GL 也不碰 World，因此能写自检；`src/renderer.h` 的 `drawMenu()`
只按快照画；主循环取走 `SettingChange` 才真正应用。
这样「改了什么」和「怎么生效」是两件事，设置项增减不必改渲染代码。

Agent 侧用 `gctl menu key=esc|up|down|left|right|enter [count=N]` 驱动，
`gctl state` 会返回 `menu:{open,screen,cursor,scroll,blocksGameplay}`。

## Agent 操控（不需要任何引号）

PowerShell / bash / cmd 对 JSON 双引号的转义规则不同，实测反复踩坑。
因此 `gctl.exe` 提供**无引号简洁语法**，客户端自己翻译成 JSON：

```powershell
gctl state                      # 查状态（fps / 帧号 / 角度 / 相机 / 输入）
gctl set yaw=45 pitch=-20 z=4   # 设位姿（也支持 yaw=45,pitch=-20 逗号写法）
gctl set roll=10                # 单独设 roll
gctl capture shots/a.png        # 截图
gctl input key=W action=press   # 按键 press / release / tap
gctl mouse 120,-40              # 鼠标增量（等价于移动鼠标）
gctl clearinput                 # 清空所有虚拟按键
gctl movespeed speed=5          # 设移动速度
gctl spin speed=180             # 改自转速度（度/秒，负值反向，0 暂停）
gctl spin angle=90              # 跳到指定角度
gctl quit                       # 让游戏自己退出
```

响应示例：

```json
{"ok":true,"id":1,"fps":240.0,"frame":1826,"angle":45.0,"speed":45.0,
 "mainLoops":4305,"cam":{"yaw":45.0,"pitch":-20.0,"roll":0.0,"x":0.0,"y":0.0,"z":4.0}}
{"ok":true,"id":1,"path":"shots/a.png","w":960,"h":720,"frame":1829}
```

`ok:false` 时进程退出码为 5。

## 自转

默认 **45 度/秒**，绕 `(0.5, 1, 0)` 轴，按**绝对时间**累加（与帧率无关）。
转速可实时调节：

| 设置 | 实测 | 结论 |
|---|---|---|
| speed=45 | +23.8°/500ms | 符合 |
| speed=180 | 91° → 276° | +185°，符合 |
| speed=-90 | 279° → 187° | 反向正确 |
| speed=0 | 184.45° → 184.45° | 完全静止 |

## 实测数据

| 指标 | 数值 | 说明 |
|---|---|---|
| 渲染帧率 | **240.0 fps** | 程序内限速，稳定 |
| 主线程阻塞时渲染 | **240.9 fps** | 探针实测，主线程卡死 2 秒 |
| TCP 往返 | 0.4 – 0.8 ms | 控制通道 |
| 单次完整调用 | 13.6 ms | 进程启动+连接+往返+退出 |

## 程序内自校验

`--capture` **走真实渲染路径**（World + 渲染线程 + chunk 网格 + 纹理数组），
只是把窗口设成不可见，渲染几帧后截图并自校验，全程不依赖任何外部工具。

> 早期版本另起了一套只画调试立方体的平行代码，验证的其实是「GL 能画三角形」，
> 不是「游戏画面对不对」。现已改为渲染真实地形。

它跑三条校验链：

1. **PNG 往返校验** — 用 `stb_image_write` 写 `.local/out/output.png`，再用 `stb_image` 读回，
   与内存像素逐字节比对，要求零差异。
2. **场景自校验** — 统计画面里的草地与天空像素：
   - 草地（偏绿）占比 ≥ 35%（相机俯视 25°，地面应占主要部分）
   - 天空（地平线色）必须存在，且 ≥ 60% 出现在上半部
   - 两种颜色必须共存（否则说明地形没画出来）
3. **退出码** — 全 PASS 返回 0，否则返回 5。

实测输出：

```
[verify] 截图: 1920x1080 frame=577
[verify] 逐像素比对: 不同 0 / 6220800 (0.0000%), 最大差值 0
[verify] PNG 往返校验 = PASS
[scene] 背景基准 (地平线色) = (190,214,252)
[scene] 草地像素 58.18%  天空像素 34.63%  其中上半部 100.0%
[scene] 判据: 草地>=35% = 是, 天空在上半部 = 是, 两色共存 = 是
[scene] 结论 = PASS
[exit] 截图模式 PASS
```

判据全部可由几何与常量推导（俯视角决定地面占比、清屏色决定天空基准），
不写死阈值，改 FOV 或视角时不会误判。

## 日志

低频关键节点写入 `.local/log/*.log`，高频逐帧输出保留控制台。

| 类型 | 去向 | 例子 |
|---|---|---|
| 低频关键节点 | `LOG_INFO` → 文件 | 启动、世界初始加载、渲染线程就绪/退出、纹理数组创建、退出 |
| 错误分支 | `LOG_ERROR`/`LOG_WARN` → 文件 | 着色器编译链接失败、GL 初始化失败、socket 失败、贴图校验失败 |
| 高频逐帧 | 保留 `printf` + `fflush` | `[FPS]`（每 0.5 秒一次） |

> 判据是**写盘开销 vs 排障收益**：每帧或每半秒写一次文件，开销大于收益。
> `logger.h` 内部用 `std::mutex` 保护，渲染线程写日志是安全的。

日志文件实测非空且含各模块节点：

```
[INFO] [renderer.h:801] 开始创建纹理数组，层数=3
[INFO] [renderer.h:842] 纹理数组: 3 层 16x16
[INFO] [renderer.h:369] 渲染线程就绪，GL=4.6.0 NVIDIA 591.86
[INFO] [main.cpp:420] 世界初始加载: 1,331 个 chunk, 123,904 个实心方块...
[INFO] [renderer.h:428] 渲染线程退出
```

### 控制通道的分层

`gctl.h` 只管「收包 → 入队 → 等结果 → 回包」这套机制，**不知道** `set`、`capture`
是什么意思。命令语义全在 `CommandHandler` 里，`main()` 只做编排：

```cpp
for (const auto& cmd : batch.commands) {
    std::string result = handler.handle(cmd);
    if (!result.empty()) ctl.complete(cmd.id, result);   // 空串 = 延迟回包
}
```

新增命令只需在 `CommandHandler` 加一个方法 + 一行分发，不必碰 `main()`。
若该命令属于玩家行为（挖/放/移动），逻辑应放 `Player`，Handler 只做协议转换。
新增命令只需在 `CommandHandler` 加一个方法 + 一行分发，不必碰 `main()`。

## 已知限制

| 问题 | 原因 | 处理 |
|---|---|---|
| CMake 在本机沙箱段错误 | VS/Ninja 生成器在编译器探测阶段崩溃（exit 139），连 `project(NONE)` 都崩 | 用 `build.bat` 直接调 `cl.exe`；`CMakeLists.txt` 保留作跨平台参考 |
| `vcvars64.bat` 不设 PATH | 内部 `vswhere` / `dir` 调用失败 | `build.bat` 手动设 `PATH`/`INCLUDE`/`LIB` |
| 窗口无法被外部截图 | 窗口不进可见桌面会话，`MainWindowHandle` 为 0 | 程序内 `glReadPixels` 自证 |
| 外部 `timeout` 杀不掉窗口 | GLFW 事件循环不处理 SIGTERM | `--seconds` / `--frames` / `gctl quit` |
| `SendInput` 不可用 | 窗口拿不到焦点 | 虚拟输入状态，控制通道直接写 |
| `glfwSwapInterval` 不生效 | 窗口不可见时驱动忽略 vsync，实测空转 6000+ fps | 程序内主动限速 + `timeBeginPeriod(1)` |
| `timeBeginPeriod` 需 `winmm.lib` | 否则链接失败 | `build.bat` 已链接 |
| bash 沙箱间歇崩溃 | `CreateFileMapping ... Win32 error 5` | 换 pwsh 执行同一 exe |
| 只支持 MSVC | `glfw3dll.lib` 是 MSVC 格式 | 按需换 GLFW 源构建 |
| 无 alpha blending | 渲染只有一次不透明 pass，无深度排序 | 玻璃/树叶/水等半透明方块**暂不纳入**方块表；要加需先做第二渲染 pass（先画不透明，再按距离从远到近画半透明） |
| 无光照/AO | 顶点只有 pos+uv+layer，无亮度信息 | 面亮度与 AO 需扩顶点格式；上一版试过并回滚 |
| 生物群系未做 | 染色在加载时预乘进像素，是全局单一颜色 | 同一张图要按位置变色时，tint 必须挪进顶点属性（顶点数据涨 50%）；路口说明写在 `blocktable.h` 顶部 |
| `water_still.png` 是 16×512 | MC 的流体贴图是 32 帧竖向拼条 | 加水前要先切单帧，不能直接塞进纹理数组（`uploadAtlasLocked` 会因尺寸不一致拒绝） |

## 踩过的坑（均已修复，留作参考）

1. **截图必须在 `glfwSwapBuffers` 之前**，否则读到已交换的后备缓冲，只有纯背景色。
2. **动画用绝对时间基准**，逐帧累加 `deltaTime` 会在卡顿后永久丢失角度。
3. **不要直接替换窗口过程**，必须保存原过程并用 `CallWindowProcA` 链回，否则输入全废。
4. **上下文迁移前必须 `MakeCurrent(nullptr)`**，否则同一上下文在两线程 current 是未定义行为。
5. **退出顺序**：先停渲染线程并交还上下文，再 `glfwDestroyWindow`。
6. **STB 实现只在一处定义**（main.cpp），`renderer.h` 通过回调注入 PNG 编码器，避免重复定义。
7. **`.bat` 文件必须 CRLF**，纯 LF 会让 cmd 解析错乱。

## 素材来源

### 第三方库与早期贴图

从 `C:\Users\Lizo\Documents\GitHub\OpenMinecraft` 抽取：
`src/graphics/glad/`、`src/graphics/GLFW/`、`src/graphics/glm/`、`stb_image.h`、
`src/libs/glfw3/`、`assets/textures/`。`stb_image_write.h` 来自 nothings/stb（MIT）。
ASIO 为 standalone 版本（Boost Software License 1.0）。
各库许可原文在 `src/third_party/` 下对应目录，汇总见仓库根 `LICENSE`。

### 方块贴图

`assets/textures/` 下的 19 张方块贴图取自 Minecraft Java Edition **1.20.6**
的客户端 jar（`assets/minecraft/textures/block/`），由用户提供。

来源文件对照：

| 项目内文件 | MC 原路径 |
|---|---|
| `grass_block_top.png` | `block/grass_block_top.png` |
| `grass_block_side.png` | `block/grass_block_side.png` |
| `dirt.png` | `block/dirt.png` |
| `stone.png` / `cobblestone.png` | `block/stone.png` / `block/cobblestone.png` |
| `sand.png` / `gravel.png` | `block/sand.png` / `block/gravel.png` |
| `oak_log.png` / `oak_log_top.png` / `oak_planks.png` | 同名 |
| `bedrock.png` / `snow.png` / `bricks.png` / `stone_bricks.png` | 同名 |
| `sandstone.png` / `sandstone_top.png` / `sandstone_bottom.png` | 同名 |
| `coal_ore.png` / `iron_ore.png` | 同名 |

> **许可提示**：Minecraft 的素材版权归 Mojang / Microsoft 所有，
> 其使用受 [Minecraft EULA](https://www.minecraft.net/eula) 约束。
> 本项目是个人学习项目、不分发；若要公开发布，这 19 张图应替换为
> 自绘或明确可商用的替代素材。代码部分仍是 MIT（见根 `LICENSE`），
> 贴图不在 MIT 覆盖范围内。

早期那套 `grass_top.png` / `grass_side.png` / `grass_bottom.png` 仍保留在目录里
（自检与旧截图对照用），代码已不再引用。
