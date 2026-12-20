# 功能候选与路线图（roadmap）

本文档记录「还可以加哪些功能」的候选清单，供后续排期与选型参考。
每项标注了当前实现状态、涉及模块与大致代价，**尚未实现**，不是承诺。

当前基线（`main` 分支）：单机本地版；15 种方块；地形 + 洞穴 + 矿石生成；
SQLite 存档；程序化音效 + 环境音乐；HUD；ESC 菜单与选档界面；gctl 控制通道。
网络协议地基在 `src/net/wire_*.h`（提交 `af2b9f8`），但 `main.cpp` 尚未接入；
完整客户端/服务端实现位于分支 `backup/before-rollback-20251025`。

---

## 1. 世界与渲染

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 逐面光照 / 方向光 / AO | 无逐面光照，屏幕颜色 = 贴图颜色，所有面亮度相同 | `chunkmesh.h`、`renderer.h` | 中 |
| 半透明方块（水、玻璃、树叶） | `blocktable.h` 的 `isOpaque()` 已留注释位，需单独渲染 pass | `blocktable.h`、`chunkmesh.h`、`renderer.h` | 中 |
| 昼夜循环 / 太阳月亮 / 天空随时间 | 天空是固定渐变（`sky.h`），雾色固定 | `sky.h`、`renderer.h` | 中 |
| 生物群系 | 草地染色只有一个全局 `kGrassTint`，不能按位置变化 | `blocktable.h`、`terrain.h`、`chunkgen.h` | 大 |
| 水面动画 / 云 | 无 | `renderer.h` | 小~中 |

## 2. 玩法

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 方块硬度与挖掘时间 | 已实现：`blocktable.h` 每方块硬度，普通模式按硬度累积挖掘进度 | `blocktable.h`、`player.h`、`chunkmesh.h` | 已做 |
| 生命值 / 坠落伤害 / 重生 | 无健康系统 | `player.h`、`physics.h`、HUD | 中 |
| 物品数量与背包 | 已实现：36 格物品栏、64 堆叠、掉落物实体、E 背包界面、v3 存档 | `inventory.h`、`drops.h`、`savestate.h` | 已做 |
| 合成 / 工作台 | 无 | 新增模块 | 大 |
| 简单生物与 AI | 无 | 新增模块 | 大 |
| 工具与耐久 | 无 | `inventory.h`、`blocktable.h`、`player.h` | 中 |

## 3. 网络与多人

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 客户端/服务端合回 main | `main` 上只有 `wire_*` 协议地基；完整实现在 `backup/before-rollback-20251025`（`GameServer`/`GameClient`/`PlayerSession`） | `src/net/`、`src/server/`、`src/client/`、`main.cpp` | 中 |
| 多玩家同步（位置、方块改动广播、按玩家过滤 chunk） | 分支上已有 PlayerSession 雏形 | `src/server/player_session.h` | 大 |
| `speed` gctl 命令接网络 | 遗留 TODO，需 `ReqSetSpeed` | `wire_protocol.h`、`command_router.h` | 小 |

## 4. 工具与体验

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 服务端控制台（与 gctl 分离） | gctl 与客户端调试接口混在一起 | `gctl.h`、`command_handler.h` | 中 |
| 小地图 / 地图 | 无，可基于已加载 chunk 数据 | `renderer.h`、HUD | 中 |
| 存档列表管理（新建/删除/重命名） | 只有选档 | `worlds.h`、`menu.h` | 小~中 |
| 更多画质设置（渲染模式、抗锯齿） | 设置里只有渲染距离、帧率上限等 | `menu.h`、`renderer.h` | 小~中 |

---

## 建议的下一步

- 想让画面立刻「活」起来：**逐面光照**（纯渲染、不碰存档数据、改动集中）或
  **方块硬度 + 挖掘进度**（玩法最小闭环）。
- 想推进架构：**把网络分支合回 main**，再做多人同步。
- 想参与内容：方块表 / 贴图 / 地形参数（见 README 的「可编辑入口」说明）。

每项动手前先确认：验收口径、是否影响存档格式（ID 追加不复用）、
是否需要在 `experiments/` 补对应自检。
