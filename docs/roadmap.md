# 功能候选与路线图（roadmap）

> **这是「还能做什么功能」的单一来源。**
> 约定：**每次提交新功能或行为改动，都要同步更新本文件** —— 做完的移进「已完成基线」，
> 新想法补进候选表，并更新下面的「最后更新 / 基线 commit」。
> 每项标注现状、涉及模块与大致代价；候选表中的项目**尚未实现**，不是承诺。

- 最后更新：2026-12-21
- 基线 commit：`22159d6`（`main`）

---

## 0. 当前基线（main 分支，单机本地版）

- **世界**：17 种方块（含床）；地形 + 洞穴 + 矿石生成；SQLite 存档。
- **渲染**：逐面明暗 + 顶点 AO（顶点 7 float）；体积云（`--noclouds` 或 `gctl clouds off` 关闭）。
- **玩法**：行走 / 飞行 / 跳跃；方块硬度与挖掘时间（飞行模式瞬间挖）；
  逐级挖掘裂纹（Minecraft `destroy_stage` 贴图）；36 格物品栏（9 快捷栏 + 27 背包，64 堆叠）；
  工具与耐久（木/石/铁镐，2×/4×/6×，耐久条，损坏消失）；
  掉落物实体（重力、碰撞、自动拾取、吸附动画、拾取音效）；E 背包界面（左/右键拿取、拆分、合并）；
  生命值（20 HP = 10 颗心，HUD 心形条、坠落伤害、死亡画面、R 重生）；
  床（放下后把重生点设为床顶，存档 meta `respawn_point`）。
- **界面**：HUD（快捷栏 + 数量）；ESC 菜单；设置界面（鼠标调值）；选档界面（鼠标悬停/点击、5 秒自动进默认世界）。
- **音频**：程序化音效（挖 / 放 / 脚步 / 起跳 / 落地 / 拾取）+ 程序化环境音乐。
- **控制**：gctl 控制通道（命令见 `docs/gctl-reference.md`）。
- **存档**：v5 写入玩家完整状态 + 36 格物品栏（含工具耐久）+ 生命值 + 重生点（兼容 v2/v3/v4 迁移）。
- **网络**：只有协议地基 `src/net/wire_*.h`（未接入 `main.cpp`）；
  完整客户端 / 服务端实现位于分支 `backup/before-rollback-20251025`。

---

## 1. 世界与渲染

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 方向光 / 昼夜光照 | 只有固定的逐面明暗 + 顶点 AO，没有随时间变化的太阳光 | `chunkmesh.h`、`renderer.h`、`sky.h` | 中 |
| 半透明方块（水、玻璃、树叶） | `blocktable.h` 的 `isOpaque()` 已留注释位，需单独渲染 pass | `blocktable.h`、`chunkmesh.h`、`renderer.h` | 中 |
| 昼夜循环 / 太阳月亮 / 天空随时间 | 天空是固定渐变（`sky.h`），雾色固定 | `sky.h`、`renderer.h` | 中 |
| 生物群系 | 草地染色只有一个全局 `kGrassTint`，不能按位置变化 | `blocktable.h`、`terrain.h`、`chunkgen.h` | 大 |
| 水面动画 | 无（云已完成） | `renderer.h` | 小~中 |
| 垂直加载范围优化 | R=16 时 26301 个 chunk，其中 86% 为空，约 103 MB 浪费 | `renderconfig.h`、`worldloader.h` | 小~中 |

## 2. 玩法

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 合成 / 工作台 | 无 | 新增模块 | 大 |
| 简单生物与 AI | 无 | 新增模块 | 大 |
| 掉落表 / 掉落数量差异 | 目前固定 1:1 掉原方块 | `drops.h`、`blocktable.h` | 小 |
| 更多方块种类与贴图 | 15 种，可继续追加（ID 只追加不复用） | `blocktable.h`、`assets/textures/` | 小 |

## 3. 网络与多人

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 客户端 / 服务端合回 main | `main` 上只有 `wire_*` 协议地基；完整实现在 `backup/before-rollback-20251025`（`GameServer` / `GameClient`） | `src/net/`、`src/server/`、`src/client/`、`main.cpp` | 中 |
| 多玩家同步（位置、方块改动广播、按玩家过滤 chunk） | 分支上已有 PlayerSession 雏形 | `src/server/player_session.h` | 大 |
| `speed` gctl 命令接网络 | 遗留 TODO，需 `ReqSetSpeed` | `wire_protocol.h`、`command_router.h` | 小 |
| 服务端 / 客户端 gctl 拆分 | 目前 gctl 与客户端调试接口混在一起 | `gctl.h`、`command_handler.h` | 中 |

## 4. 工具与体验

| 功能 | 现状 | 涉及模块 | 代价 |
|---|---|---|---|
| 服务端控制台（与 gctl 分离） | 无独立控制台 | `gctl.h`、`command_handler.h` | 中 |
| 小地图 / 地图 | 无，可基于已加载 chunk 数据 | `renderer.h`、HUD | 中 |
| 存档列表管理（新建 / 删除 / 重命名） | 只有选档 | `worlds.h`、`menu.h` | 小~中 |
| 更多画质设置（渲染模式、抗锯齿） | 设置里只有渲染距离、帧率上限等 | `menu.h`、`renderer.h` | 小~中 |
| 手柄支持 | 无，只有键鼠 | `input.h` | 中 |
| 截图 / 回放 | 只有 gctl `capture` | `renderer.h`、`gctl.h` | 小~中 |

---

## 5. 建议的下一步

- 想让画面立刻「活」起来：**逐面光照**（纯渲染、不碰存档数据、改动集中）。
- 想让玩法闭环：**合成 / 工作台**（建立在现有物品栏与工具上）。
- 想推进架构：**把网络分支合回 main**，再做多玩家同步。
- 想参与内容：方块表 / 贴图 / 地形参数（见 README 的「可编辑入口」说明）。

每项动手前先确认：验收口径、是否影响存档格式（ID 追加不复用）、
是否需要在 `experiments/` 补对应自检。

---

## 6. 已完成（不要再当候选）

| 功能 | 完成情况 | 相关模块 |
|---|---|---|
| 方块硬度与挖掘时间 | 普通模式按硬度累积，飞行模式瞬间挖 | `blocktable.h`、`player.h` |
| 生命值 / 坠落伤害 / 重生 | 20 HP、10 颗心、3 格以上坠落扣血、死亡画面、R 重生、v4 存档 | `player.h`、`renderer.h`、`savestate.h`、`main.cpp` |
| 工具与耐久 | 木/石/铁镐（2×/4×/6×），挖掉方块扣 1 耐久，耐久条，归零损坏；初始背包给一套 + `gctl give` | `tools.h`、`inventory.h`、`renderer.h`、`main.cpp`、`command_handler.h` |
| 床与重生点 | 床方块（ID 16，`assets/textures/bed.png`）；放下后重生点设为床顶并写存档 meta `respawn_point`，死亡按 R 在重生点复活 | `blocktable.h`、`main.cpp`、`savestate.h` |
| 挖掘裂纹叠加层 | Minecraft `destroy_stage` 贴图，负坐标正常显示 | `crack.h`、`renderer.h`、`assets/textures/crack/` |
| 逐面明暗 + 顶点 AO | 六面亮度 1.0/0.5/0.6/0.8，顶点 AO 四档（1.0/0.83/0.66/0.5），跨 chunk 邻居参与 AO 与剔除；顶点 7 float | `chunkmesh.h`、`world.h`、`renderer.h` |
| 体积云 | 全屏 ray-march（28 步）半透明云层，`--noclouds` / `gctl clouds on|off` 开关 | `renderer.h` |
| 物品栏与掉落物 | 36 格、64 堆叠、掉落物实体、拾取动画与音效、E 背包界面、v3 存档 | `inventory.h`、`drops.h`、`savestate.h` |
| 选档界面 | 鼠标悬停 / 点击、5 秒自动进默认世界 | `main.cpp`、`menu.h` |
| 设置界面鼠标调值 | 点击 `<` `>` 调整渲染距离等 | `main.cpp`、`renderer.h` |
| 存档完整状态 | 玩家位置/朝向/飞行/选中格/物品栏 | `savestate.h` |
| HUD / 菜单 / 程序化音效与环境音乐 | 已完成 | `hud.h`、`menu.h`、`audio.h` |
| gctl 控制通道 + 性能探针 | 命令参考见 `docs/gctl-reference.md` | `gctl.h`、`experiments/gctl_probe.cpp` |
