# gctl 控制通道参考手册

> **关于名字**：`gctl` = `g`（game）+ `ctl`（control），即「游戏控制」。
> 用 `ctl` 而非 `gc` 是为了避开 `gc` = garbage collection 这个常见缩写；
> `ctl` 后缀沿用 `systemctl` / `sysctl` 这类 Unix 控制命令的惯例。
> 两端分工：`gctl::Server`（`src/gctl.h`）是游戏侧服务端，
> `gctl.exe`（`src/gctl_cli.cpp`）是 Agent 侧客户端。

Agent 在**运行时**操控游戏的完整接口。所有命令都经过实测（`[实测]` 标注），
以仓库当前 `HEAD` 为准（文档不写死提交号，避免每次改动都要维护）。

---

## 一、快速开始

```powershell
# 1. 启动游戏并开启控制通道
.\simplegl.exe --control --seconds 300

# 2. 查询状态（gctl.exe 自动从 .local/control/port.txt 读端口）
.\gctl.exe state

# 3. 改位姿 + 截图
.\gctl.exe set yaw=45 pitch=-20
.\gctl.exe capture shots/a.png
```

单次调用约 **13.6 ms**（含进程启动），纯 socket 往返 **0.4–0.8 ms**，
足够支撑「看一眼、动一下」的实时迭代。

---

## 二、连接与发现

### 端口自动发现

游戏启动时绑定 `127.0.0.1:0`（系统分配端口），把真实端口写进：

```
.local/control/port.txt  ← 一行纯数字
```

`gctl.exe` 按以下顺序查找端口：

1. `--port <数字>`
2. `--port-file <路径>`
3. `.local/control/port.txt`
4. `../.local/control/port.txt`

### 安全边界

- **只绑回环 `127.0.0.1`**，局域网其他机器访问不到
- 控制通道**默认关闭**，必须显式加 `--control` 才监听
- 不提供任何远程访问方式；如需远程，请自行走 SSH 端口转发

> 开放执行服务等于交出执行权，所以默认关闭且只绑回环。

---

## 三、命令行语法

### 无引号语法（推荐）

各 shell 对 JSON 双引号转义规则不同，反复踩坑。因此客户端提供**不需要引号**的语法：

```powershell
gctl set yaw=45 pitch=-20 z=4      # 空格分隔
gctl set yaw=45,pitch=-20,z=4      # 逗号分隔（等价）
```

客户端自己翻译成 JSON 发出。**日常用这个，完全不用处理引号。**

### 参数类型自动判断

`k=v` 中的 `v` 若是纯数字则按数字发送，否则按字符串加引号：

```powershell
gctl setblock x=3 y=0 z=-3 block=1     # x/y/z/block 都按数字
gctl capture shots/a.png               # 路径是位置参数，不用 key=
```

### 其它选项

| 选项 | 作用 |
|---|---|
| `--port <n>` | 直接指定端口 |
| `--port-file <path>` | 从指定文件读端口 |
| `--verbose` | 把实际发送的 JSON 和 RTT 打到 stderr |
| `--json '<json>'` | 原样发送，自己负责引号（调试用） |

`--verbose` 实测输出：

```
[gctl] send: {"id":1,"cmd":"set","yaw":5}
[gctl] rtt=1.866 ms port=58417
```

### 退出码

| 码 | 含义 |
|---|---|
| `0` | 成功（响应里没有 `"ok":false`） |
| `2` | 参数/端口文件错误（`port_not_found` / `no_command` / socket 失败） |
| `3` | 连接失败（游戏没运行或端口不对） |
| `4` | 响应为空 |
| `5` | 命令执行失败（响应含 `"ok":false`） |

`[实测]` 成功=0、`ok:false`=5、连接失败=3。

---

## 四、协议格式

### JSON Lines，一问一答

每行一条 JSON 命令，服务端回一行 JSON。连接即用即断（客户端每次启动新建连接）。

**请求**（`id` 可省略，客户端会自动补 1）：

```json
{"id":1,"cmd":"set","yaw":45,"pitch":-20}
```

**响应**：必含 `ok` 和 `id`。

```json
{"ok":true,"id":1,"frame":2706,"cam":{...}}
```

### 延迟回包约定

`capture` 需要等渲染线程画完才能回包，因此服务端**不立即响应**，
而是等截图完成后再发响应。客户端的行为是阻塞等待（超时 3 秒）。

对使用者透明，但要知道：`capture` 的延迟比其它命令高（约一帧）。

### 一次连接可发多条

服务端按 `\n` 分帧，同一连接可连续发多行、收多行响应。
但 `gctl.exe` 目前是「一进程一命令」，需要批量请用脚本循环。

---

## 五、命令清单

### 5.1 状态与位姿

#### `state` — 查询运行状态

```powershell
gctl state
```

响应字段：

| 字段 | 说明 |
|---|---|
| `fps` | 渲染帧率 |
| `frame` | 已渲染帧数 |
| `angle` / `speed` | 调试立方体的自转角度与速度（度/秒） |
| `mainLoops` | 主循环迭代次数 |
| `moveSpeed` | 玩家移动速度（格/秒） |
| `input` | 当前输入状态（fwd/back/left/right/up/down/fast/captured） |
| `cam` | 见下方说明 |

`cam` 子对象：

| 字段 | 说明 |
|---|---|
| `yaw` / `pitch` / `roll` | 朝向（度） |
| `x` / `y` / `z` | **脚底中心**位置（不是眼睛） |
| `eyeY` | 眼睛高度 = `y + 1.62` |
| `vy` | 竖直速度（格/秒） |
| `onGround` | 是否踩在地面上 |
| `fly` | 是否自由飞行 |
| `hp` / `maxHp` | 当前 / 最大生命值（20 HP = 10 颗心） |
| `dead` | 是否已死亡（等待按 R 重生） |

实测：

```json
{"ok":true,"id":1,"fps":239.99,"frame":2596,"angle":138.73,"speed":45.00,
 "mainLoops":5549,"moveSpeed":3.00,
 "input":{"fwd":0,"back":0,"left":0,"right":0,"up":0,"down":0,"fast":0,"captured":0},
 "cam":{"yaw":0.0,"pitch":0.0,"roll":0.0,"x":0.0,"y":-0.0001,"z":0.0,
        "eyeY":1.6199,"vy":0.000,"onGround":true,"fly":false}}
```

#### `set` — 设位姿

```powershell
gctl set yaw=45 pitch=-20 roll=0 x=0 y=0 z=0
```

| 参数 | 说明 |
|---|---|
| `yaw` / `pitch` / `roll` | 朝向（度）。`pitch` 会夹紧到 ±89 |
| `x` / `y` / `z` | **脚底中心**位置 |

**`y` 的语义是脚底，不是眼睛高度。** 想让眼睛位于高度 2，传 `y=0.38`（2 - 1.62）。

传送时会清零竖直速度并重置 `onGround`，避免带着下落速度继续掉。

实测：

```powershell
gctl set y=2        →  cam.y=2.0000, eyeY=3.6200
```

#### `movespeed` — 设移动速度

```powershell
gctl movespeed speed=4.3
```

单位是格/秒。Minecraft 走路约 4.3 格/秒，本项目默认 3.0。加速键（Ctrl）会再乘 3。

---

### 5.2 移动与视角

#### `input` — 虚拟按键 / 鼠标

```powershell
gctl input key=W action=press      # 按下
gctl input key=W action=release    # 抬起
gctl input key=SPACE action=tap    # 短按（一帧后自动抬起）
gctl input mdx=50 mdy=0            # 鼠标增量
```

**两类键名**：

1. **持续键**（`W` `A` `S` `D` `SPACE` `SHIFT` `CTRL`；别名 `FORWARD` `BACK`
   `LEFT` `RIGHT` `UP` `DOWN` `FAST`）——用 `press`/`release` 改变按住状态，
   `tap` 按一帧后自动抬起。写进与真实键盘相同的输入状态。
2. **按下沿键**——`F`（飞行）`G`（HUD）`M`（静音）`TAB`（捕获）`ESC`（菜单）
   `E`（背包）`UP/DOWN/LEFT/RIGHT`（菜单导航）`ENTER` `BACKSPACE` `MINUS`/`EQUAL`（速度）
   `0`（恢复速度）`1`–`9`（选物品栏）`N/C/R/D`（世界管理快捷键）。
   只认 `tap`，走的是**与真机按键完全相同的 `applyKeyPress` 路径**——
   所以模拟按键能真正验证按键绑定，而不是绕过它。

> 未知键返回 `{"ok":false,"error":"unknown_key","key":"..."}`。
> 大小写不敏感：`f`、`F` 等价。

#### `mouse` — 鼠标增量的简写

```powershell
gctl mouse 50,0        # 等价于 input mdx=50 mdy=0
```

灵敏度 0.12 度/像素，即 `mouse 100,0` → yaw +12°。

#### `clearinput` — 清空所有虚拟按键

```powershell
gctl clearinput
```

防止某个键卡在按下状态。

#### `jump` — 请求一次跳跃

```powershell
gctl jump
```

只在重力模式有效。跳跃初速 9 格/秒，最高点约 1.23~1.29 格（理论 1.266）。

#### `health` — 查询 / 修改生命值

```powershell
gctl health              # 只查询
gctl health damage=7     # 扣 7 HP
gctl health heal=5       # 回 5 HP（不超过 20）
gctl health set=12       # 直接设为 12
gctl health respawn=1    # 请求重生（等价按 R，在出生点满血重生）
```

响应：`{"ok":true,"hp":13.0,"maxHp":20.0,"dead":false}`。
坠落伤害由玩家物理自动触发（超过 3 格后每多 1 格扣 1 HP），不需要手动调用。

#### `fly` — 切换/设置飞行模式

```powershell
gctl fly on         # 开启（无重力、无碰撞，可穿过方块）
gctl fly off        # 关闭（恢复重力与碰撞）
gctl fly            # 不传参数则切换
```

`on` / `off` 也可写成 `on=1` / `on=0`，效果相同。

**飞行模式无碰撞箱**：不受重力、不撞方块。切换时无论开关都会清零竖直速度。

#### `speed` — 速度倍率（等价于 - / = / 0 键）

```powershell
gctl speed              # 只查询
gctl speed up           # 等价按一次 =  （×2），也可写 up=1
gctl speed down         # 等价按一次 -  （×0.5），也可写 down=1
gctl speed reset        # 等价按一次 0  （恢复默认），也可写 reset=1
```

倍率范围 `[0.125, 32]`（钳制）。响应：

```json
{"ok":true,"action":"up","speedScale":2.0,"baseSpeed":3.0,"effectiveSpeed":6.0}
```

真机上这三个键都用**按下沿**检测，按住不放只生效一次。

> 裸词（`on` / `off` / `up` / `down` / `reset`）由客户端特判翻译成 JSON 参数。
> 客户端只自动收集 `k=v` 形式，裸词不会进 JSON —— 早期版本因此出现
> 「`gctl fly on` 实际是切换」的问题，现已修正。

---

### 5.3 方块交互

#### `pick` — 查询准星指向

```powershell
gctl pick
```

射线从**眼睛**出发，沿视线方向，最远 **5 格**。

命中时：

```json
{"ok":true,"id":1,"hit":true,"block":[0,-1,-1],"normal":[0,1,0],"type":1,"dist":1.871}
```

| 字段 | 说明 |
|---|---|
| `hit` | 是否命中 |
| `block` | 命中方块的世界坐标 |
| `normal` | 命中面的外法线（用于放置定位） |
| `type` | 方块 ID（0=空气 1=草 2=泥土） |
| `dist` | 从眼睛到命中点的距离 |

未命中时返回 `hit:false` 并附带 `eye`、`dir`、`reach` 便于排查：

```json
{"ok":true,"id":1,"hit":false,"eye":[0.0,1.62,0.0],"dir":[0.0,0.0,-1.0],"reach":5.0}
```

**距离可以手算核对**（判据自证）：

- 站立（眼高 1.62）低头 60° 打地面 → `1.62 / sin(60°) = 1.870`，实测 **1.871**
- 飞行悬停 `y=2` 垂直下看 → `2 + 1.62 = 3.62`，实测 **3.621**

#### `dig` — 挖掉准星指向的方块

```powershell
gctl dig
```

```json
{"ok":true,"id":1,"block":[0,-1,-1],"old":1,"new":0,"dist":1.871}
```

失败时：

```json
{"ok":false,"id":1,"error":"no_target"}
```

#### `place` — 在命中面外侧放方块

```powershell
gctl place                 # 默认放草方块
gctl place block=2         # 指定方块 ID
```

放置位置 = 命中方块坐标 + 面法线。

成功：

```json
{"ok":true,"id":1,"block":[0,0,-2],"placed":1,"newChunk":true}
```

`newChunk:true` 表示为此新建了一个 chunk（往地面上方搭东西时常见）。

失败可能：

| error | 原因 |
|---|---|
| `no_target` | 射线没打到东西 |
| `occupied` | 目标格已被占 |
| `would_trap_player` | 目标格与角色 AABB 重叠，放下去会把自己卡住 |

> `would_trap_player` 是刻意加的防护。早期没有这个检查，把方块放到脚下会把自己埋进方块，
> 而且当时「起始已重叠导致任何移动都被回退」，人就彻底锁死了。

#### `setblock` / `getblock` / `blocks` — 直接读写方块

```powershell
gctl setblock x=3 y=0 z=-3 block=1          # 按 ID
gctl setblock x=3 y=0 z=-3 block=stone      # 按名字
gctl getblock x=3 y=0 z=-3
gctl blocks                                 # 列出全部方块 ID 与名字
```

`block` 支持两种写法：

| 写法 | 用途 |
|---|---|
| `block=3` | 数字 ID，脚本与自检里按编号循环最方便 |
| `block=stone` | 名字，人手动敲时不用背 ID |

名字解析失败会返回 `unknown block name`，**不会静默当空气**——
否则「敲错一个字母」的表现是「方块凭空消失」，比报错难查得多。
ID 越界同样拒绝（`block id out of range` 并带上 `max`）。

`setblock` 会自动创建缺失的 chunk（`newChunk` 字段标明），返回里同时给名字：

```json
{"ok":true,"id":1,"chunk":[0,0,-1],"local":[3,0,13],"old":0,"new":1,
 "oldName":"air","newName":"grass_block",
 "newChunk":true,"version":1,"dirty":true}
```

`getblock` 读任意坐标，chunk 不存在视为空气，返回 `block`（ID）与 `name`。
未加载区块返回 `chunk_not_found`。

`blocks` 返回全部 16 项（含 `air`）：

```json
{"ok":true,"id":1,"count":16,
 "blocks":[{"id":0,"name":"air"},{"id":1,"name":"grass_block"}, ...]}
```

> **方块 ID 的键名是 `block` 而不是 `id`。** 命令 JSON 里已有 `id`（命令序号），
> 同名会被解析成序号，导致设错方块类型。这个坑实际踩过。

---

### 5.4 渲染与调试

#### `capture` — 截图

```powershell
gctl capture                 # 自动命名 .local/shots/f001234.png
gctl capture shots/a.png     # 指定路径
```

```json
{"ok":true,"id":1,"path":"shots/a.png","w":1920,"h":1080,"frame":2603}
```

截图由**渲染线程**在 `glfwSwapBuffers` 之前回读像素，用 `stb_image_write` 编码为 PNG。
放在 swap 之后会读到已交换的后备缓冲，只剩纯背景色。

#### `spin` — 调试立方体自转

```powershell
gctl spin speed=90      # 度/秒，负值反向，0 暂停
gctl spin angle=45      # 直接跳到指定角度
```

只影响画面中央那个六色立方体（调试参照物），与地形无关。

#### `debugcube` — 调试立方体显示开关

```powershell
gctl debugcube          # 不传参数则切换
gctl debugcube on       # 显示（默认就是开）
gctl debugcube off      # 隐藏，省掉一次 draw call
```

`on` / `off` 也可写成 `on=1` / `on=0`。当前状态可在 `gctl state` 的
`debugcube` 字段看到。

> 地形填实到 y=0 后，立方体默认位置 `(0, 0, -7)` 埋在地下、玩家又出生在
> y≈64，正常游玩看不见它。默认仍为开启（它是排查渲染管线问题最直接的
> 参照物——六种颜色能一眼看出某个面或某个轴出了问题），不需要时关掉即可。

#### `renderdist` — 区块渲染距离

```powershell
gctl renderdist                # 查当前值与派生量
gctl renderdist dist=8         # 改成 8（自动重算雾距/远平面，分帧重载区块）
```

渲染距离是**唯一可调源**，雾距、远平面、加载半径全部由它派生：

```
加载半径 = R × 16 格
雾终点   = 加载半径 - 4 格
雾起点   = 加载半径 - 12 格
远平面   = 加载半径
```

范围 `[2, 32]`，超出会被钳制。超过 `R=16` 会在日志里警告资源开销。

响应：

```json
{"ok":true,"renderDistance":5,"changed":false,"loadRadius":80.0,
 "fogStart":68.0,"fogEnd":76.0,"farPlane":80.0,
 "expectedChunks":891,"pendingLoad":0,
 "dataMB":3.5,"vertexMB":8.5,"overSoftLimit":false}
```

| 字段 | 说明 |
|---|---|
| `changed` | 本次是否真的改了（钳制后相同则 false） |
| `loadRadius` | 加载半径（格） |
| `fogStart` / `fogEnd` | 雾起止（格） |
| `farPlane` | 投影远平面（格） |
| `expectedChunks` | 该半径下圆柱范围的 chunk 数 |
| `pendingLoad` | 仍待加载（>0 说明分帧加载未完成） |
| `dataMB` / `vertexMB` | 资源估算 |
| `overSoftLimit` | 是否超过软上限 R=16 |

> 改渲染距离需要重载区块，受每帧加载预算（64 chunk/帧）限制会分帧完成。
> `pendingLoad` 降到 0 表示完成。R=5→8 需补约 2458 个，约 38 帧。

#### `clouds` — 体积云开关

```powershell
gctl clouds on      # 开启体积云
gctl clouds off     # 关闭（只剩固定渐变天空）
gctl clouds         # 不带参数 = 切换
```

响应：

```json
{"ok":true,"id":1,"clouds":true}
```

启动参数 `--noclouds` 可在开局直接关闭体积云。云层是渲染侧的全屏 ray-march，
与地形无关，不写存档。

#### `chunks` — Chunk 与网格统计

```powershell
gctl chunks
```

```json
{"ok":true,"id":1,"chunks":17,"solid":16385,"gpuChunks":16,"uploadPending":0,
 "totalVertices":73728,"built":17,"dropped":0,"uploaded":17,"skipped":0}
```

| 字段 | 说明 |
|---|---|
| `chunks` | 世界中的 chunk 总数 |
| `solid` | 非空气方块总数 |
| `gpuChunks` | 已建立 GPU 资源的 chunk 数 |
| `uploadPending` | 等待上传的网格数 |
| `totalVertices` | 全部 chunk 的顶点总数 |
| `built` | 工作线程累计重建次数 |
| `dropped` | 因版本过期被丢弃的重建次数 |
| `uploaded` | 累计上传次数 |
| `skipped` | 上传时因版本过期跳过的次数 |

> **`gpuChunks`/`uploaded` 会比 `chunks`/`built` 滞后一帧**，因为每帧限量上传 2 个 chunk。
> 等一帧即追平，不是 bug。判断方块改动是否生效，应看 `solid` / `built` / `chunks`。

#### `sfx` — 音效播放与音频状态

```powershell
gctl sfx status=1             # 只查状态，不触发
gctl sfx name=dig             # 触发一个音效
gctl sfx name=dig gain=0.5 pitch=1.2
gctl sfx mute=1               # 静音
gctl sfx mute=0               # 取消静音
```

```json
{"ok":true,"id":1,"started":true,"backend":"WASAPI","rate":48000,
 "muted":false,"voices":1,"triggered":7,"frames":505920,"played":true}
```

| 字段 | 说明 |
|---|---|
| `started` | 音频设备是否已启动 |
| `backend` | miniaudio 实际选中的后端名 |
| `rate` | 设备采样率（可能不是 48000，蓝牙耳机常见 44100/16000） |
| `muted` | 是否静音 |
| `voices` | 当前正在混音的 voice 数 |
| `triggered` | 累计触发次数（含被抢占的） |
| `frames` | **设备回调累计拉走的帧数** |
| `played` | 本次是否真的进了混音（静音时为 false） |

**用 `frames` 判活，不要只看 `started`。** `started:true` 只说明
`ma_device_start` 返回成功，驱动仍可能接受启动却不给回调。
`frames` 每 10 ms 应该涨 480（@48k），停止增长就是设备卡死或被抢占。

实测：间隔 5.439 秒，`frames` 涨 261600，折算 **48096.8 Hz**，误差 0.2%。

已知音效名：`dig` / `place` / `step` / `jump` / `land`。

> 静音时 `played` 返回 `false` 且 `triggered` 不增加——这样就能区分
> 「静音了所以没声」和「音频坏了所以没声」，不必靠猜。

#### `quit` — 让游戏自己退出

```powershell
gctl quit
```

走正常清理路径（停工作线程 → 停渲染线程 → 销毁窗口），无残留进程。

#### `menu` — 模拟菜单按键

```powershell
gctl menu key=esc                  # 开 / 关暂停菜单
gctl menu key=down                 # 光标下移
gctl menu key=down count=3         # 连按 3 次（同一帧内累加）
gctl menu key=right count=5        # 设置项增值 5 次
gctl menu key=enter                # 确认
```

`key` 可取 `esc` / `up` / `down` / `left` / `right` / `enter`，`count` 取 1..50。

为什么需要它：菜单是键盘交互，Agent 没法真按键，但必须能客观验证
「Esc 真的打开了菜单」「菜单开着时角色真的不动」这类行为。
`gctl input key=...` 模拟不了这些键——虚拟按键只写 `input::State`
的布尔字段，不触发 GLFW 键盘回调；菜单走的是回调。

配套读数是 `gctl state` 里的 `menu` 字段：

```json
"menu":{"open":true,"screen":"settings","cursor":2,"scroll":0,"blocksGameplay":true}
```

`screen` 取值 `none` / `pause` / `worlds` / `settings`。
`blocksGameplay` 为 `true` 时主循环整段跳过游戏输入。

实测（`--world test.db --control`，用 `menu key=...` 驱动）：

| 步骤 | menu.open | screen | cursor |
|---|---|---|---|
| 初始 | false | none | 0 |
| `menu key=esc` | **true** | pause | 0 |
| `menu key=down count=2` | true | pause | **2** |
| `menu key=enter` | true | **settings** | 0 |
| `menu key=esc` | true | pause | 0 |
| `menu key=esc` | **false** | none | 0 |

移动屏蔽实测：菜单关闭时按住 W 一秒，`z` 从 0 变到 -3.094；
打开菜单后再按住 W 两秒，`z` 仍是 -3.094（完全不动）。

**鼠标点击注入**：`menu key=click x=.. y=..` 左键、`menu key=rclick x=.. y=..` 右键。
坐标是屏幕像素（左上原点），命中矩形由渲染线程发布，所以要先等一帧。
选档界面与背包界面都用它做点击测试；背包的格子坐标可从 `gctl inv` 的
`hit.{x,y,w,h}` 读到（布局只由渲染线程算一次，主线程与测试共用同一份）。

#### `inv` — 查询物品栏与掉落物（验收用）

```powershell
gctl inv
```

返回示例：

```json
{"ok":true,"id":1,"open":false,"selected":0,
 "slots":[[1,64,0],[2,64,0],[3,64,0], ... 共 36 格 [id,count,durability]],
 "drops":[[1,1,-29.685,61,44.411,0.63,-1.00]],
 "hit":{"valid":false,"w":80,"h":80,"x":[...36],"y":[...36]}}
```

- `slots[i]` 的 `[id,count,durability]`：id 0 表示空；非空时 count 1..64（工具为 1）；
  durability 是工具剩余耐久（方块为 0），工具物品 ID 17=木镐 / 18=石镐 / 19=铁镐，16=床。
- `drops` 每项 `[id,count,x,y,z,age,pickupT]`，位置是掉落物底部中心；
  `pickupT=-1` 表示还没被拾取，`0..1` 表示正在播放吸附动画（物品此时已入包）。
- `hit` 是背包界面 36 格的命中矩形，只在 `open=true` 且渲染过一帧后有效。
- 打开背包：`gctl input key=E action=tap`；关闭也是 E（或 `menu key=esc`）。

#### `give` — 发放物品（方块或工具）

```powershell
gctl give item=wooden_pickaxe            # 给一把满耐久木镐
gctl give item=stone_pickaxe durability=10
gctl give item=bed count=2
gctl give item=dirt count=64
```

返回 `{"ok":true,"item":17,"name":"wooden_pickaxe","added":1,"left":0}`：
`added` 是真正放进物品栏的数量，`left` 是放不下的剩余（物品栏满时 >0）。
工具按把占格（不可堆叠），方块按 64 堆叠；`item` 也可用 `id=` 传数字。

---

## 六、典型用法

### 看一眼，动一下

```powershell
gctl state                          # 我在哪、朝哪
gctl set yaw=0 pitch=-30            # 低头
gctl pick                           # 准星指向哪
gctl dig                            # 挖掉它
gctl getblock x=0 y=-1 z=-1         # 回读确认变空气
```

### 搭一个柱状结构

```powershell
gctl fly on
gctl set y=3 pitch=-89              # 悬停，垂直向下
for ($i = 0; $i -lt 5; $i++) {
    gctl pick
    gctl place
}
gctl fly off
```

### 验证移动速度

```powershell
gctl set x=0 y=0 z=0 yaw=0 pitch=0
gctl input key=W action=press
Start-Sleep -Milliseconds 1000
gctl input key=W action=release
gctl state        # 看 cam.z 位移是否接近 moveSpeed × 1 秒
```

### 截图对比位姿

```powershell
gctl set yaw=15 pitch=-10 z=4
gctl capture shots/pose_a.png
gctl set yaw=-35 pitch=25 z=5
gctl capture shots/pose_b.png
# 两张图 SHA256 应不同，否则说明位姿没生效
```

---

## 七、注意事项与已知限制

### 必须注意

1. **`set` 的 `y` 是脚底，不是眼睛。** 眼睛 = `y + 1.62`。这是带碰撞后的必然约定。
2. **射线从眼睛出发。** `pick`/`dig`/`place` 都用 `eyePos()`。若从脚底出，准星与实际命中会差 1.62 格。
3. **方块 ID 键名是 `block`**，不是 `id`。
4. **`setblock` 的坐标是整数格**，不是浮点。
5. 命令通过端口文件自动发现端口，**游戏没启动时会报 `connect_failed`**（退出码 3）。

### 已知限制

| 限制 | 说明 |
|---|---|
| 一次进程一条命令 | `gctl.exe` 每次启动只发一条，批量请用脚本循环 |
| 等待超时 3 秒 | 服务端延迟回包（`capture`）若超时会返回 `timeout` |
| `capture` 路径不能含空格 | 位置参数解析是最朴素的切分 |
| 无认证 | 依赖「只绑回环 + 默认关闭」这个边界，不适合对外暴露 |
| 不支持 https | 纯 TCP + 明文 JSON |

### 排错

| 现象 | 排查 |
|---|---|
| `port_not_found` | 游戏没加 `--control`，或 `control/port.txt` 不存在 |
| `connect_failed` | 端口文件过期（上次运行的残留），或游戏已退出 |
| `unknown_cmd` | 命令名拼错，用 `--verbose` 看实际发送的内容 |
| `timeout` | 该命令是延迟回包（`capture`），或渲染线程卡住 |
| 方块没变化 | 看 `chunks` 的 `solid`/`built`，不要看 `gpuChunks`（滞后一帧） |

---

## 八、协议速查表

| 命令 | 关键参数 | 是否延迟回包 |
|---|---|---|
| `state` | — | 否 |
| `set` | `yaw` `pitch` `roll` `x` `y` `z` | 否 |
| `movespeed` | `speed` | 否 |
| `input` | `key` `action` / `mdx` `mdy` | 否 |
| `mouse` | 位置参数 `dx,dy` | 否 |
| `clearinput` | — | 否 |
| `jump` | — | 否 |
| `health` | `set` / `damage` / `heal` / `respawn` | 否 |
| `give` | `item`（或 `id`）`count` `durability` | 否 |
| `fly` | `on`（可省略=切换） | 否 |
| `speed` | `up` / `down` / `reset`（可省略=查询） | 否 |
| `pick` | — | 否 |
| `dig` | — | 否 |
| `place` | `block` | 否 |
| `setblock` | `x` `y` `z` `block` | 否 |
| `getblock` | `x` `y` `z` | 否 |
| `capture` | 位置参数 `path` | **是** |
| `spin` | `speed` / `angle` | 否 |
| `debugcube` | `on`（可省略=切换） | 否 |
| `renderdist` | `dist`（可省略=查询） | 否 |
| `clouds` | `on`（可省略=切换） | 否 |
| `chunks` | — | 否 |
| `quit` | — | 否 |

---

## 附：实现分层

```
gctl.exe ──TCP 127.0.0.1──► gctl.h（收包/入队/回包，不懂命令语义）
                                  │
                                  ▼
                          CommandHandler（命令语义 + JSON 协议转换）
                                  │
                                  ▼
                             Player（移动/拾取/挖放）
                         World / Physics / Raycast
```

- 传输层在 `src/gctl.h`，只管「收包 → 入队 → 等结果 → 回包」，不知道 `set`/`dig` 是什么
- 命令语义在 `src/command_handler.h`，只做参数解析与结果转 JSON
- **玩家行为逻辑在 `src/player.h`**：射线起点、拾取距离、挖放规则、防自困校验都在这里
- 渲染器只接收 `ViewParams{eye, yaw, pitch, roll}`，不做任何物理
