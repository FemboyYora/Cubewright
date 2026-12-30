# Cubewright Lua 场景脚本开发教程

本教程说明如何用 Lua 5.4 为一个 Cubewright 场景编写游戏逻辑与界面，并完整列出脚本侧可用的全局对象与 API。

Cubewright 的分层约定是：

| 层 | 负责内容 | 位置 |
| --- | --- | --- |
| 场景文件（数据） | 模型、灯光、相机、预制体实例、脚本入口声明 | `resources/scenes/<场景名>/<场景名>.cwscene` |
| 对象定义（数据 + 行为绑定） | 模型属性、动画清单绑定、组件、对象生命周期 | `scripts/objects.lua`（也支持 `prefabs.lua` / `object.lua`） |
| 玩家目标声明（可选） | 指定 C++ 玩家控制器操控哪个模型 | `scripts/player_controller.lua` |
| 游戏脚本（逻辑） | 关卡流程、规则、AI、界面、音效 | `scripts/main.lua` 与 `scripts/` 下的模块 |
| 引擎核心（C++） | 渲染、加载、输入、物理、音频、覆盖层绘制等通用能力 | 通过下方 API 暴露给 Lua |

已有的三个参考场景：

- `Escape-From-Deepseek-Maze`：3D 第一人称迷宫，程序化网格、`Physics`、`Pathfind`、角色动画与自定义 `on_f5`。
- `Neon-Survivors`：2D 俯视角射击，纯 `UI` 覆盖层绘制 + `Audio` + 鼠标瞄准。
- `Flat-Grassland`：最简 `objects.lua` + `player_controller.lua` 示例，使用 C++ 玩家控制器。

---

## 1. 目录结构

一个带脚本的场景目录如下（除 `.cwscene` 外均为可选）：

```text
resources/scenes/My-Game/
├─ My-Game.cwscene          场景文件（与目录同名）
├─ preview.png              场景封面（meta.preview，场景只使用这一张预览图）
├─ scripts/
│  ├─ main.lua              入口脚本（必须，除非在 scripts.entry 指定别的路径）
│  ├─ objects.lua           对象定义（模型属性/动画/组件/生命周期）
│  ├─ player_controller.lua 可选：C++ 玩家控制器目标模型
│  ├─ config.lua            自定义模块（scriptImport("scripts/config.lua") 加载）
│  ├─ game.lua / render.lua / ui.lua / audio.lua ...
│  └─ components/           组件脚本
├─ textures/                2D 贴图、程序化网格贴图
├─ sounds/                  WAV 音频
├─ animations/              本场景专用动画清单（可选）
│  └─ <动画集>/locomotion.json + glb/...
└─ models/                  场景本地模型（也可使用 prefab 复用公共预制体）
```

脚本查找规则：

- 入口默认是 `scripts/main.lua`；`package.path` 已加入 `<场景>/scripts/?.lua`、`<场景>/scripts/?/init.lua`、`<场景>/?.lua`，因此也可以用 `require("config")` 或 `scriptImport("scripts/config.lua")` 加载自定义模块。`scriptImport("scripts/xxx.lua")` 会按路径直接执行脚本文件，无需把文件加入 `.cwscene` 的 `assets` 或 `scripts.modules`。
- `Model:loadAnimations` / `objects.lua` 的动画清单路径**先查场景专用 `resources/scenes/<场景>/animations/`，找不到再查公共 `resources/animations/`**。
- `UI.image` / `UI.background` / `Audio.load` / `MeshBuilder:build` 里的资源路径都**相对场景目录**解析（如 `"textures/player.png"`、`"sounds/shoot.wav"`）。

---

## 2. 最小可运行场景

### 2.1 场景文件

在 `resources/scenes/Hello-Lua/Hello-Lua.cwscene` 中声明脚本：

```json
{
  "schema": "cubewright.cwscene/1",
  "id": "hello_lua",
  "meta": {
    "name": "你好 Lua",
    "author": "Tutorial",
    "description": "最小 Lua 场景示例",
    "version": "1.0.0",
    "preview": "preview.png"
  },
  "models": [],
  "lights": [],
  "prefabs": [],
  "scripts": {
    "entry": "scripts/main.lua",
    "modules": [],
    "hot_reload": false
  },
  "assets": ["scripts/main.lua", "preview.png"]
}
```

`scripts` 字段说明：

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `entry` | string | 入口脚本，相对场景目录，默认 `scripts/main.lua`。文件不存在时只在日志警告/静默跳过，场景仍可加载 |
| `modules` | string[] | 启动时按顺序执行的模块文件（相对场景目录），返回值会被丢弃，适合做全局注册；一般更推荐用 `require` |
| `hot_reload` | bool | 预留字段，当前**未实现**热重载；改脚本后需退出并重新进入场景 |

> 通过编辑器保存场景时，引擎会自动扫描场景目录并重建 `assets`；导入器也会自动收集整个 `scripts/` 与 `animations/` 目录，因此脚本文件放在 `scripts/` 下时无需手工写入 `assets`。其他目录（`textures/`、`sounds/` 等）在显式提供 `assets` 列表时仍需列出。

### 2.2 入口脚本

`resources/scenes/Hello-Lua/scripts/main.lua`：

```lua
-- main.lua：最小入口示例
local t = 0

function on_start()
    log("Hello Cubewright Lua! 场景名 =", Scene.getName())
    Game.setRenderPipeline(0)          -- 0 光栅 / 1 光追混合 / 2 路径追踪
    Game.setBackground(0.03, 0.04, 0.08)
    Game.setGameplayMode(true)         -- 隐藏编辑器面板、禁用编辑器相机键
end

function on_update(dt)
    -- 按钮点击在渲染阶段被记录，下一帧更新时通过 UI.clicked 读取
    if UI.clicked("btn_exit") then
        Game.exitToMainMenu()
        return
    end

    t = t + dt
    UI.clear()                         -- 覆盖层指令不会自动清空，每帧先清空
    UI.text("Hello, Lua!", 960, 160, 96, { 0.6, 0.95, 1.0, 1.0 }, "center")
    UI.text(string.format("time = %.2fs   fps = %d   model count = %d",
        t, Time.fps, #Scene.getModels()), 960, 290, 30, { 0.9, 0.92, 1.0, 0.9 }, "center")
    UI.button("btn_exit", "返回主菜单", 760, 420, 400, 80,
        { color = { 0.08, 0.12, 0.22, 0.95 }, hover = { 0.16, 0.30, 0.5, 1.0 }, fontSize = 34 })
end

function on_shutdown()
    UI.clear()
end
```

### 2.3 两种入口写法

`main.lua` 支持两种等价写法，**二选一**：

```lua
-- 写法 A：定义全局函数（本教程默认使用）
function on_start() end
function on_update(dt) end
function on_shutdown() end
function on_f5() end        -- 可选
```

```lua
-- 写法 B：返回生命周期表（此时只查表内字段，不再查全局函数）
return {
    on_start = function() end,
    on_update = function(dt) end,
    on_shutdown = function() end,
    on_f5 = function() end, -- 可选
}
```

一个场景的脚本出错不会崩溃引擎：每个钩子都用 `pcall` + traceback 调用，错误会打印为 `[Lua] 脚本错误 (钩子名): ...`，后续帧继续执行。

---

## 3. 生命周期与执行顺序

场景加载完成后（模型、灯光就绪）：

1. 执行 `scripts.modules[]` 中各模块文件（按声明顺序，丢弃返回值）。
2. 读取 `scripts/player_controller.lua`（如果存在），得到玩家目标模型名。
3. 执行入口 `main.lua`；若返回表则保存该表。
4. 加载 `scripts/objects.lua`（或 `prefabs.lua` / `object.lua`，优先级从高到低）：
   - 按定义表的键（模型 `id` 或 `name`，不区分大小写）匹配场景中已加载的模型；
   - 为模型加载 `animations` 清单、播放 `defaultAnimation`；
   - 依次调用对象与组件的 `on_start(self, model)`。
5. 调用入口的 `on_start()`。

每帧（未暂停、无 UI 模态、未在加载中）：

1. 更新时间表 `Time`（`deltaTime / time / frame / fps`）。
2. 调用入口的 `on_update(dt)`。
3. 依次调用每个对象及其组件的 `on_update(self, model, dt)`。
4. 渲染阶段最后绘制 `UI` 覆盖层并检测按钮点击/悬停。

暂停与阻塞行为：

- `ESC` 打开引擎暂停菜单时，`ScriptSystem::Update` 与覆盖层渲染都会暂停，游戏逻辑自动冻结；关闭后继续。
- 模型导入/异步加载进度期间（`UI::ModelOps::IsBusy()`）脚本更新暂停，避免加载条卡住。
- 场景退出时：调用入口 `on_shutdown()` → 逆序调用各对象组件的 `on_shutdown` → 关闭 Lua 状态并自动清理：
  停止所有音频、清空覆盖层、移除 `Game.addPointLight` 创建的运行时灯光、恢复进入场景前的景深/曝光/渲染管线/清屏色/物理世界/光标与输入模式。

`on_f5` 钩子（可选）：

- 默认 F5 由 C++ `PlayerController` 使用：进入/退出第一/第三人称玩家模式。
- 如果脚本定义了 `on_f5`，按 F5 时**改由脚本处理**，C++ 玩家模式不会触发。迷宫场景就用它来打开游戏自己的主菜单。

---

## 4. 对象定义：`objects.lua`

用于把「模型」变成「有属性、有动画、有逻辑的对象」。文件必须 `return` 一个以模型 `id` 或 `name` 为键的表：

```lua
-- resources/scenes/My-Game/scripts/objects.lua
return {
    ["mia_vacuum"] = {                  -- 对应 .cwscene 的 models[].id 或 name
        type = "character",             -- 说明/分类字段（是否可加载动画取决于模型自身 type）
        animations = "kinemiq/locomotion.json", -- 字符串或字符串数组；局部优先，公共兜底
        defaultAnimation = "Idle",      -- 加载后自动循环播放

        properties = {                  -- 自定义属性，逻辑中通过 self.properties.xxx 读写
            displayName = "米娅",
            walkSpeed = 1.0,
            runSpeed = 2.0,
        },

        components = {                  -- 组件：内联表或脚本路径（相对 scripts/，可省略 .lua）
            "components/idle_breath.lua",
            {
                on_update = function(self, model, dt)
                    -- 内联组件逻辑
                end,
            },
        },

        on_start = function(self, model)
            log("对象初始化:", self.name, table.concat(model:getAnimationNames(), ","))
        end,
        on_update = function(self, model, dt)
            -- 角色个性化行为：随机待机动作、交互反馈等
        end,
        on_shutdown = function(self, model)
            log("对象结束:", self.name)
        end,
    },
}
```

对象实例表 `self` 的字段：

| 字段 | 说明 |
| --- | --- |
| `self.id` | 定义表的键 |
| `self.name` | 模型显示名 |
| `self.model` | 模型对象（等价于回调第二个参数 `model`） |
| `self.properties` | 定义表里的 `properties` 表 |
| 其他字段/方法 | 通过元表 `__index` 回退到定义表，所以 `self.xxx` 可访问定义表中的函数/常量 |

组件脚本示例（`scripts/components/idle_breath.lua`）：

```lua
return {
    on_start = function(self, model)
        self._t = 0
    end,
    on_update = function(self, model, dt)
        self._t = self._t + dt
        -- 在这里做组件自己的逻辑
    end,
    on_shutdown = function(self, model) end,
}
```

注意事项：

- 模型来自 `.cwscene` 的 `models[]`（`path` 本地模型或 `"prefab": "Horiz"` 共享预制体）。`objects.lua` 只做绑定，不会创建模型。
- 只有**模型自身**在 `.cwscene` 中 `"type": "model.character"` 且带骨骼时，`animations` 才能成功加载；否则日志会报错并跳过。
- 运行时也可以通过 `Scene.getObject("id")` 取得对象表，`Scene.getObjects()` 遍历全部。
- 模型引用是受校验的：模型被 `unload()` 后继续调用其方法会抛出 Lua 错误（`模型对象已卸载或不可用`），不会访问悬空指针。

---

## 5. 玩家控制：两种方式

### 5.1 方式 A：C++ 玩家控制器（F5）

适合 3D 探索/展示场景，开箱即用：

- 在 `.cwscene` 中放一个 `"type": "model.character"` 的带骨骼角色模型；
- 在 `scripts/player_controller.lua` 里指定要操控的模型：

```lua
-- 也可以直接 return "mia_vacuum"
return {
    actor = "mia_vacuum",   -- 模型的 id 或 name（不区分大小写）
}
```

- 进入场景后按 `F5`：C++ `PlayerController` 接管角色与相机。
  - `WASD` / 方向键移动，`Shift` 奔跑，`Space` 跳跃，`V` 切换第一/第三人称，`F5` 退出。
  - 自动播放 `Idle / Walk / Run / JumpStart / JumpAir / JumpLand`（剪辑存在时），并对场景静态模型做胶囊碰撞（防穿模）。
  - 目标模型也可以在运行时用 `Player.setActor(name)` 切换。

`player_controller.lua` 只负责“选谁”，移动、相机与动画状态机在 C++ 核心层完成。

### 5.2 方式 B：Lua 自定义控制器

迷宫与 2D 游戏采用此方式，完全自己写移动/相机/动画：

- 定义 `on_f5` 接管 F5（例如打开自绘主菜单）；
- 需要屏蔽编辑器操作时调用 `Game.setGameplayMode(true)`；
- 第一人称/锁定视角用 `Game.setCursorCaptured(true)`；2D 隐藏光标自绘准星用 `Game.setCursorHidden(true)`；需要点按钮时用 `Game.setCursorCaptured(false)` + `Game.setCursorHidden(false)`；
- 自己用 `Model:setPosition / setRotation / playAnimation`、`Physics.step`、`Camera.setPose` 驱动角色与视角。

两种方式可以按场景需要选择，不冲突（只要不定义 `on_f5`，F5 就留给 C++ 控制器）。

---

## 6. 完整示例：单文件 2D 打靶生存小游戏

下面是一个不依赖任何外部图片/音频、可直接放进新场景运行的完整示例（`scripts/main.lua`），演示状态机、按钮、鼠标瞄准、`Random`、覆盖层绘制与重开流程。

场景文件可用第 2.1 节的模板（把 id 改为 `mini_shooter`），只保留 `scripts/main.lua` 即可。

```lua
-- main.lua：单文件 2D 俯视角射击小游戏（菜单 / 游戏 / 失败 / 重开）
local S = {
    mode = "menu",
    t = 0,
    score = 0,
    best = 0,
    rng = nil,
    player = nil,
    enemies = {},
    bullets = {},
    spawnTimer = 0,
}

local function resetGame()
    S.rng = Random.new((os.time() + math.floor(os.clock() * 100000)) % 2147483647)
    S.player = { x = 960, y = 600, r = 16, hp = 100, maxHp = 100, cd = 0, aim = 0 }
    S.enemies, S.bullets, S.spawnTimer, S.score, S.t = {}, {}, 0.4, 0, 0
    S.mode = "playing"
    Game.setCursorHidden(true)
end

local function gameOver()
    S.mode = "gameover"
    if S.score > S.best then S.best = S.score end
    Game.setCursorHidden(false)
end

function on_start()
    Game.setRenderPipeline(0)              -- 2D 游戏用光栅管线
    Game.setBackground(0.02, 0.025, 0.05)
    Game.setGameplayMode(true)             -- 隐藏编辑器面板与编辑器相机输入
    Game.setCursorCaptured(false)
    Game.setCursorHidden(false)
end

function on_shutdown()
    Game.setCursorHidden(false)
    Game.setCursorCaptured(false)
    Game.setGameplayMode(false)
    UI.clear()
end

local function updatePlaying(dt)
    local p = S.player
    S.t = S.t + dt

    -- 移动（WASD / 方向键）
    local mx = (input.isKeyDown("D") and 1 or 0) - (input.isKeyDown("A") and 1 or 0)
    local my = (input.isKeyDown("S") and 1 or 0) - (input.isKeyDown("W") and 1 or 0)
    local len = math.sqrt(mx * mx + my * my)
    if len > 0 then
        mx, my = mx / len, my / len
        p.x = math.max(28, math.min(1892, p.x + mx * 330 * dt))
        p.y = math.max(96, math.min(1010, p.y + my * 330 * dt))
    end

    -- 鼠标瞄准 + 按住左键射击
    local tx, ty = UI.mouseX(), UI.mouseY()
    p.aim = math.atan(ty - p.y, tx - p.x)
    p.cd = p.cd - dt
    if input.isMouseDown(0) and p.cd <= 0 then
        p.cd = 0.11
        S.bullets[#S.bullets + 1] = {
            x = p.x, y = p.y,
            vx = math.cos(p.aim) * 900,
            vy = math.sin(p.aim) * 900,
            r = 5, life = 1.5,
        }
    end

    -- 生成敌人（随时间加速）
    local wave = 1 + math.floor(S.t / 15)
    S.spawnTimer = S.spawnTimer - dt
    if S.spawnTimer <= 0 then
        S.spawnTimer = math.max(0.16, 0.72 - wave * 0.06)
        local side = S.rng:int(1, 4)
        local ex, ey
        if side == 1 then ex, ey = -24, S.rng:range(0, 1080)
        elseif side == 2 then ex, ey = 1944, S.rng:range(0, 1080)
        elseif side == 3 then ex, ey = S.rng:range(0, 1920), -24
        else ex, ey = S.rng:range(0, 1920), 1104 end
        S.enemies[#S.enemies + 1] = {
            x = ex, y = ey, r = 15, hp = 2,
            speed = 80 + wave * 16 + S.rng:range(0, 28),
        }
    end

    -- 子弹移动
    for i = #S.bullets, 1, -1 do
        local b = S.bullets[i]
        b.x, b.y, b.life = b.x + b.vx * dt, b.y + b.vy * dt, b.life - dt
        if b.life <= 0 or b.x < -20 or b.x > 1940 or b.y < -20 or b.y > 1100 then
            table.remove(S.bullets, i)
        end
    end

    -- 敌人追击 + 接触伤害
    for i = #S.enemies, 1, -1 do
        local e = S.enemies[i]
        local dx, dy = p.x - e.x, p.y - e.y
        local d = math.sqrt(dx * dx + dy * dy)
        if d > 1e-3 then
            e.x, e.y = e.x + dx / d * e.speed * dt, e.y + dy / d * e.speed * dt
        end
        if d < p.r + e.r then
            p.hp = p.hp - 12
            table.remove(S.enemies, i)
            if p.hp <= 0 then
                gameOver()
                return
            end
        end
    end

    -- 子弹命中敌人
    for i = #S.bullets, 1, -1 do
        local b = S.bullets[i]
        for j = #S.enemies, 1, -1 do
            local e = S.enemies[j]
            local dx, dy = e.x - b.x, e.y - b.y
            if dx * dx + dy * dy <= (e.r + b.r) * (e.r + b.r) then
                table.remove(S.bullets, i)
                e.hp = e.hp - 1
                if e.hp <= 0 then
                    table.remove(S.enemies, j)
                    S.score = S.score + 10
                end
                break
            end
        end
    end
end

local function draw()
    UI.clear()
    UI.rect(0, 0, 1920, 1080, { 0.02, 0.026, 0.055, 1.0 }, 0)

    if S.mode == "menu" then
        UI.text("迷你射击", 960, 260, 110, { 0.82, 0.95, 1.0, 1.0 }, "center")
        UI.text("WASD 移动 · 鼠标瞄准 · 按住左键射击", 960, 420, 30, { 0.7, 0.78, 0.9, 0.95 }, "center")
        UI.button("start", "开始游戏", 760, 540, 400, 86,
            { color = { 0.06, 0.18, 0.28, 0.95 }, hover = { 0.1, 0.42, 0.58, 1.0 }, fontSize = 36 })
        UI.button("quit", "退出到主菜单", 760, 650, 400, 70,
            { color = { 0.10, 0.11, 0.18, 0.95 }, hover = { 0.2, 0.24, 0.36, 1.0 }, fontSize = 28 })
        return
    end

    -- 粒子/实心圆风格绘制
    local p = S.player
    UI.circle(p.x, p.y, p.r + 6, { 0.2, 0.85, 1.0, 0.16 })
    UI.circle(p.x, p.y, p.r, { 0.45, 0.95, 1.0, 1.0 })
    UI.line(p.x, p.y, p.x + math.cos(p.aim) * 34, p.y + math.sin(p.aim) * 34,
        { 1.0, 0.95, 0.7, 0.9 }, 4)
    for _, b in ipairs(S.bullets) do
        UI.circle(b.x, b.y, b.r, { 1.0, 0.8, 0.35, 1.0 })
    end
    for _, e in ipairs(S.enemies) do
        UI.circle(e.x, e.y, e.r + 5, { 1.0, 0.2, 0.25, 0.2 })
        UI.circle(e.x, e.y, e.r, { 1.0, 0.42, 0.4, 1.0 })
    end

    -- HUD
    UI.bar(40, 36, 320, 20, p.hp / p.maxHp, { 0.35, 0.95, 0.55, 1 }, { 0.06, 0.08, 0.12, 0.9 }, 10)
    UI.text(string.format("生命 %d", math.max(0, p.hp)), 376, 32, 24, { 0.9, 0.95, 1.0, 0.95 }, "left")
    UI.text("得分 " .. S.score, 1880, 30, 30, { 1.0, 0.86, 0.45, 1.0 }, "right")
    UI.text(string.format("波次 %d   最高分 %d", 1 + math.floor(S.t / 15), S.best),
        960, 32, 24, { 0.8, 0.85, 0.95, 0.9 }, "center")

    if S.mode == "gameover" then
        UI.rect(0, 0, 1920, 1080, { 0.0, 0.0, 0.02, 0.72 }, 0)
        UI.text("任务失败", 960, 280, 100, { 1.0, 0.4, 0.42, 1.0 }, "center")
        UI.text("最终得分  " .. S.score, 960, 430, 56, { 1.0, 0.9, 0.6, 1.0 }, "center")
        UI.button("retry", "再来一局", 760, 560, 400, 84,
            { color = { 0.06, 0.18, 0.28, 0.95 }, hover = { 0.1, 0.42, 0.58, 1.0 }, fontSize = 36 })
        UI.button("quit", "退出到主菜单", 760, 670, 400, 70,
            { color = { 0.10, 0.11, 0.18, 0.95 }, hover = { 0.2, 0.24, 0.36, 1.0 }, fontSize = 28 })
    end
end

function on_update(dt)
    if dt > 0.1 then dt = 0.1 end     -- 防止卡顿帧造成穿透/跳变

    -- 读取上一帧渲染阶段记录的按钮点击
    if S.mode == "menu" then
        if UI.clicked("start") then resetGame() end
        if UI.clicked("quit") then Game.exitToMainMenu(); return end
    elseif S.mode == "gameover" then
        if UI.clicked("retry") or input.isKeyPressed("R") then resetGame() end
        if UI.clicked("quit") then Game.exitToMainMenu(); return end
    else
        updatePlaying(dt)
    end

    draw()
end
```

要点说明：

- `UI.clear()` 必须在每帧提交界面之前调用（覆盖层不会自动清空指令）。
- `UI.button` 的点击在**渲染阶段**记录，因此用 `UI.clicked(id)` 在下一帧 `on_update` 开头读取；读取后自动清除。
- 界面和多边形全部使用 1920×1080 设计坐标，引擎按窗口实际尺寸缩放，无需自己适配分辨率。
- 暂停菜单（`ESC`）打开时脚本与覆盖层都会暂停，关闭后继续；需要锁定鼠标视角时用 `Game.setCursorCaptured(true)`，仅隐藏光标（2D 自绘准星）用 `Game.setCursorHidden(true)`。

---

## 7. API 参考

### 7.1 约定

- **颜色**：`{r, g, b}` 或 `{r, g, b, a}`（也接受 `{r=, g=, b=, a=}`），分量范围 `0..1`；省略 `a` 时为 `1`。
- **向量参数**：接受 `Vec3`、`{x=, y=, z=}`，或直接传三个数字 `x, y, z`（如 `model:setPosition(1, 2, 3)`）。
- **旋转单位**：Lua `Model:setRotation` / `Vec3` 旋转是**弧度**；`Camera` 的 yaw/pitch 是**角度**；`.cwscene` 的 `models[].transform.rotation` 是**弧度**，而 `resources/prefabs/*/config.json` 的 `rotation` 是**角度**。
- **路径**：Lua API 中的资源路径都相对当前场景目录（`resources/scenes/<场景>/`）。
- **脚本错误**：所有钩子都用 `pcall` 保护，错误只打日志 `[Lua] 脚本错误 (...)`，不使引擎崩溃；但出错钩子后续语句不会执行。

### 7.2 全局对象一览

| 全局 | 用途 |
| --- | --- |
| `Vec3` | 三维向量构造与运算 |
| `Transform` | `Model:getTransform()` 返回的变换包装 |
| `Time` | 当前帧时间、累计时间、帧号、FPS |
| `input` | 键盘/鼠标输入查询（按住/按下/抬起/滚轮/鼠标位移） |
| `Scene` | 查找场景模型与对象 |
| `Player` | 指定/读取 C++ 玩家控制器操控的模型 |
| `log(...)` | 带 `[Lua]` 前缀打印日志到标准输出 |
| `scriptImport(path)` | 按路径直接执行场景内的 Lua 文件，无需加入 `assets` 或 `modules` |
| `Random` | 可复现伪随机数生成器 |
| `Pathfind` | 网格 A* 寻路 |
| `Physics` | 静态 AABB 世界 + 运动学角色控制器 + 射线检测 |
| `Mesh` | 运行时程序化网格构建器，生成真实 3D 模型 |
| `UI` | 1920×1080 设计坐标的 2D 覆盖层（HUD/菜单/2D 游戏；含输入框/滑块/复选框/裁剪/图片着色） |
| `Audio` | WAV 音效与循环音乐 |
| `Camera` | 读取/设置引擎相机、世界↔屏幕投影与射线 |
| `Game` | 渲染管线、清屏色、光标、玩家模式、灯光、后处理、退出场景 |
| `Storage` | 当前场景的键值存档（JSON 文件，跨启动持久化） |

另外 Lua 标准库全部可用（`math / string / table / os / io / utf8 / coroutine / package` 等）。标准 `print` 也可用，`log` 只是加了 `[Lua]` 前缀；建议用 `log` 方便与引擎日志区分。

### 7.2.1 `scriptImport(path)`

按路径直接加载并执行一个 Lua 文件。只要文件位于当前场景目录内即可使用，**不需要**把脚本写进 `.cwscene` 的 `assets` 或 `scripts.modules`。文件中的顶层代码立即执行，`return` 的返回值会原样返回给调用方；适合在 `main.lua` 中拆分大量自定义模块或数据表。`Neon-Survivors` 与 `Escape-From-Deepseek-Maze` 均使用该接口加载各自的模块。

路径解析顺序（均相对于场景目录）：

1. `<场景>/<path>`（无 `.lua` 后缀时自动补 `.lua`）
2. `<场景>/scripts/<path>`（无 `.lua` 后缀时自动补 `.lua`）

禁止绝对路径与 `..` 越界。文件不存在或运行出错时按普通 Lua 错误抛出（顶层加载会被脚本系统记录到日志）。文件放在 `scripts/` 下时，场景导入/导出会自动收集整个目录。

```lua
-- scripts/main.lua
local helper = scriptImport("scripts/helper.lua")   -- 显式路径
local config = scriptImport("config")               -- 等价于 scriptImport("scripts/config.lua")
scriptImport("scripts/events/first_boot.lua")       -- 顶层代码直接执行（常用于注册或定义全局函数）

log("helper.loaded =", helper.loaded)
```

```lua
-- scripts/helper.lua
log("helper 模块已加载")
return { loaded = true, version = 2 }
```

---

### 7.3 `Vec3`

| 用法 | 说明 |
| --- | --- |
| `Vec3.new(x, y, z)` | 构造向量，缺省为 0 |
| `Vec3.new({ x = 1, y = 2, z = 3 })` | 从表构造 |
| `v.x / v.y / v.z` | 分量读写 |
| `a + b`, `a - b`, `-a` | 逐分量加减、取负 |
| `a * b`, `a / b` | 逐分量乘除 |
| `n * v`, `v * n`, `v / n` | 标量乘法/除法 |
| `a == b` | 逐分量相等比较 |
| `v:length()` | 向量长度 |
| `v:normalized()` | 返回新的单位向量（零向量返回零向量） |
| `v:normalize()` | 原地归一化并返回自身 |
| `tostring(v)` | `Vec3(x, y, z)` |

```lua
local dir = (Vec3.new(target) - model:getPosition()):normalized()
model:setPosition(model:getPosition() + dir * 2.0)
```

### 7.4 `Transform`

`model:getTransform()` 返回一个快照包装表：

| 成员 | 说明 |
| --- | --- |
| `t.position` / `t.rotation` / `t.scale` | 当前值的 `Vec3` 快照 |
| `t:setPosition(v)` | 写回模型位置并刷新 `t.position` |
| `t:setRotation(v)` | 写回模型旋转（弧度）并刷新 |
| `t:setScale(v)` | 写回模型缩放并刷新 |

> 直接修改 `t.position.x` 不会移动模型；请使用 `model:setPosition(...)` 或 `t:setPosition(...)`。

### 7.5 `Time`

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `Time.deltaTime` | number | 本帧时间步长（秒，等于 `on_update(dt)` 的 `dt`） |
| `Time.time` | number | 场景脚本启动以来的累计时间（暂停时不增长） |
| `Time.frame` | integer | 已执行的更新帧数 |
| `Time.fps` | integer | 当前帧率 |

### 7.6 `log`

```lua
log("得分:", score, "时间:", Time.time)
```

等价于 `print("[Lua]", ...)`。

### 7.7 `input`

| 函数 | 说明 |
| --- | --- |
| `input.isKeyDown(key)` | 按键**按住**期间返回 `true` |
| `input.isKeyPressed(key)` | 按键**刚按下**的这一帧返回 `true`（边沿触发） |
| `input.isKeyReleased(key)` | 按键**刚抬起**的这一帧返回 `true`（边沿触发） |
| `input.isMouseDown([button])` | 鼠标按键按住返回 `true`；`button` 默认 `0`（左键），可为 `0/1/2`（左/右/中）、`"left"/"right"/"middle"` 或 GLFW 编号 |
| `input.mouseWheel()` → number | 本帧滚轮增量（向上为正，一格通常为 `±1`，未滚动为 `0`） |
| `input.mouseDelta()` → dx, dy | 本帧鼠标移动增量（**设计坐标系 1920×1080 像素**）；配合 `Game.setCursorCaptured(true)` 可做第一人称视角控制 |

可用按键名（大小写不敏感）：

- 字母 `"A"`–`"Z"`、数字 `"0"`–`"9"`
- `"SPACE"`、`"ESC"`/`"ESCAPE"`、`"ENTER"`/`"RETURN"`、`"TAB"`、`"BACKSPACE"`
- `"SHIFT"`/`"LEFTSHIFT"`/`"RIGHTSHIFT"`、`"CTRL"`/`"CONTROL"`/`"LEFTCTRL"`/`"RIGHTCTRL"`、`"ALT"`/`"LEFTALT"`/`"RIGHTALT"`
- `"UP"`/`"DOWN"`/`"LEFT"`/`"RIGHT"`（或 `"ARROWUP"` 等）
- `"F1"`–`"F12"`
- 也可以直接传 GLFW 键码整数

> 注意：`isKeyPressed` 与 `isKeyReleased` 每次调用都会更新该键各自的“上一帧状态”，同一帧内对同一个键重复调用第二次会返回 `false`。每帧只查询一次并把结果存到局部变量；两者状态互相独立，可同时使用。

```lua
local jump = input.isKeyPressed("SPACE")
local jumpEnd = input.isKeyReleased("SPACE")
local fire = input.isMouseDown(0)
local wheel = input.mouseWheel()
local mdx, mdy = input.mouseDelta()
```

### 7.8 `Scene`

| 函数 | 返回值 | 说明 |
| --- | --- | --- |
| `Scene.findModel(key)` / `Scene.getModel(key)` | `Model` 或 `nil` | 按 `id` 或 `name` 查找（不区分大小写）；找不到时退化为名称/ID 子串模糊匹配 |
| `Scene.getModels()` | `Model[]` | 返回当前已加载的全部模型（包括 Lua 运行时创建的 `Mesh` 模型） |
| `Scene.getPlayerModel()` | `Model` 或 `nil` | C++ 玩家控制器当前操控的模型（仅在 F5 玩家模式激活时有效） |
| `Scene.getName()` | string 或 `nil` | 场景显示名（`.cwscene` 的 `meta.name`） |
| `Scene.getObject(key)` | table 或 `nil` | 按定义键/模型 id/名称取 `objects.lua` 创建的运行时对象表 |
| `Scene.getObjects()` | table[] | 全部运行时对象表 |
| `Scene.launchedFromMainMenu()` | bool | 当前场景是否由主菜单“加载场景”进入（便于区分主菜单启动与编辑器/测试启动；例如迷宫据此直接进入小游戏主界面） |

> `Scene.findModel` 的结果建议在 `on_start` 中查一次并缓存，不要在每帧循环里反复按字符串查找。

### 7.9 `Player`

| 函数 | 说明 |
| --- | --- |
| `Player.setActor(name)` | 指定 C++ 玩家控制器（F5）操控的模型，返回该模型当前是否存在。通常在 `player_controller.lua` 中声明即可 |
| `Player.getActor()` | 返回当前指定的模型名，未设置返回 `nil` |

### 7.10 `Model`

`Model` 是 userdata，支持 `tostring(model)` → `Model(name)`。以下方法均用冒号调用（`model:xxx(...)`）。

#### 信息与包围体

| 方法 | 说明 |
| --- | --- |
| `model:getName()` / `getId()` / `getType()` / `getPath()` | 名称 / 场景 id / 类型（如 `model.character`、`model.scene`、`model.runtime`）/ 模型路径 |
| `model:getBoundsRadius()` | 本地空间包围球半径（不乘缩放） |
| `model:hasSkeleton()` | 是否含骨骼 |
| `model:hasMorphTargets()` | 是否含 morph 目标（表情等） |

#### 变换

| 方法 | 说明 |
| --- | --- |
| `model:getPosition()` → `Vec3` | 世界位置 |
| `model:setPosition(v)` / `setPosition(x, y, z)` | 设置位置 |
| `model:getRotation()` → `Vec3` | 欧拉角（弧度） |
| `model:setRotation(v)` / `setRotation(x, y, z)` | 设置旋转（弧度） |
| `model:getScale()` → `Vec3` | 缩放 |
| `model:setScale(v)` / `setScale(x, y, z)` | 设置缩放 |
| `model:getTransform()` → `Transform` | 变换包装表 |

#### 可见性与材质覆盖（光栅 / 光追 / 碰撞一致）

| 方法 | 说明 |
| --- | --- |
| `model:setVisible(visible)` / `model:isVisible()` → bool | 显示/隐藏模型（默认可见）。隐藏后不参与光栅绘制、路径追踪/混合快照、F5 玩家模式的静态碰撞网格与可选角色；模型仍存在于 `Scene` 与 `objects.lua` 中，可随时恢复显示 |
| `model:setColor(r, g, b)` / `model:setColor(v)` | 覆盖材质基础色（`0..1`，接受三数字、`{r,g,b}` 或 `Vec3`）。有基础色贴图时作为**乘色 tint** 与贴图相乘（受击闪红/染色/幽灵等效果） |
| `model:getColor()` → `Vec3` | 当前生效的覆盖色（未覆盖时返回首个材质的基础色） |
| `model:setEmission(r, g, b)` / `getEmission()` | 覆盖自发光颜色（允许 `>1` 的 HDR 值，做发光/高亮） |
| `model:setOpacity(alpha)` / `getOpacity()` | 覆盖不透明度 `0..1`（淡入淡出/半透明） |
| `model:resetMaterial()` | 还原所有材质覆盖（基础色/自发光/不透明度），恢复模型原始材质 |

```lua
-- 受击闪红 0.12 秒
local function hitFlash(model)
    model:setColor(1.0, 0.25, 0.2)
    model:setEmission(0.6, 0.08, 0.05)
    S.flash = 0.12
end
-- 恢复
model:resetMaterial()
```

> 可见性/材质覆盖同时作用于光栅、光追混合与路径追踪：路径追踪会立即触发几何/材质快照重建（不走 100ms 防抖）。隐藏或变色模型不会污染原材质：覆盖值在模型内部备份，`resetMaterial()` 精确还原。

#### 动画

| 方法 | 说明 |
| --- | --- |
| `model:getAnimationNames()` → string[] | 已加载的剪辑名数组 |
| `model:playAnimation(name, loop?, blend?)` → bool | 按名称播放；`loop` 默认 `true`，`blend` 交叉淡入秒数默认 `0.25`；名字不存在返回 `false` |
| `model:setAnimation(name, loop?)` → bool | 简化版播放（`blend` 固定 0.2，`loop` 默认沿用当前循环设置） |
| `model:getAnimation()` → string 或 `nil` | 当前剪辑名 |
| `model:play()` → bool | 恢复播放；若尚无当前剪辑则播放 `Idle`（不存在则第一个剪辑） |
| `model:pause()` → bool | 暂停当前剪辑 |
| `model:isPlaying()` → bool | 当前是否在播放 |
| `model:setLooping(bool)` | 设置当前剪辑循环开关 |
| `model:setAnimationSpeed(scale)` | 播放速度倍率（1 为原速） |
| `model:loadAnimations(path, append?)` → bool[, err] | 重定向烘焙动画清单到模型；`append` 默认 `false`（替换已有剪辑）。失败返回 `false, 错误信息` |
| `model:loadAnimationSet(path, append?)` | `loadAnimations` 的别名 |
| `model:clearAnimations()` → bool | 清空动画剪辑 |
| `model:getAnimationDuration([name?])` → number | 指定剪辑时长（秒）；不传或传空串返回当前剪辑时长；名字不存在返回 `0` |
| `model:getAnimationTime()` → number | 当前剪辑已播放时间（秒） |
| `model:getAnimationRemaining()` → number | 当前剪辑剩余时间（秒，不循环剪辑到结尾为 `0`） |
| `model:setAnimationTime(seconds)` → bool | 设置当前剪辑时间（自动夹取到 `[0, 时长]`，取消当前交叉淡入并**立即采样姿势**）；无当前剪辑返回 `false` |
| `model:isAnimationFinished()` → bool | 当前剪辑为非循环且已播放到结尾时返回 `true`（循环剪辑恒为 `false`） |
| `model:getSkinnedMeshRenderer()` | 返回模型自身（兼容旧写法 `model:getSkinnedMeshRenderer():playAnimation(...)`） |

说明：

- `loadAnimations` 和 `objects.lua` 的 `animations` 都要求模型自身类型为 `"model.character"` 且 `hasSkeleton()` 为真。
- 清单路径先查 `resources/scenes/<当前场景>/animations/<path>`，再查公共 `resources/animations/<path>`。
- 公共 `kinemiq/locomotion.json` 提供 6 个剪辑：`Idle`、`Walk`、`Run`、`JumpStart`、`JumpAir`、`JumpLand`（后三个用于起跳/滞空/落地三段跳跃）。
- 通用人形重定向自动适配骨骼命名（Mixamo/VRoid/VRM/UE/Unity/Blender 别名与结构推断），新角色通常无需修改映射表。

```lua
local ok, err = model:loadAnimations("my_hero/locomotion.json", false)
if not ok then log("动画加载失败:", err) end
model:playAnimation("Walk", true, 0.2)

-- 动画时间查询：命中帧判定、连招取消、落地衔接
local dur = model:getAnimationDuration("JumpLand")       -- 例如 1.23
model:playAnimation("JumpLand", false, 0.05)
log(string.format("剩余 %.2fs，进度 %.0f%%", model:getAnimationRemaining(),
    100 * model:getAnimationTime() / math.max(dur, 1e-4)))
if model:isAnimationFinished() then model:playAnimation("Idle", true, 0.2) end

-- 直接把一次性动画拨到命中时刻（例如攻击动作 50% 处）
model:playAnimation("Attack", false, 0.05)
model:setAnimationTime(model:getAnimationDuration("Attack") * 0.5)
```

#### Morph 与眨眼

| 方法 | 说明 |
| --- | --- |
| `model:setMorph(name, weight)` | 设置 morph 权重（如表情 BlendShape） |
| `model:getMorph(name)` → number | 读取权重 |
| `model:setAutoBlink(bool)` | 开关自动眨眼（依赖模型内置眨眼 morph） |

#### 释放

| 方法 | 说明 |
| --- | --- |
| `model:unload()` → bool | 从场景卸载并登记延迟销毁。之后该模型引用不可再使用（`Scene.findModel` 也找不到）；用于清理 `Mesh` 运行时生成的临时模型 |

### 7.11 `Random`

独立、可复现的 `std::mt19937` 随机源（不要用全局 `math.random` 来做关卡种子复现）。

| 用法 | 说明 |
| --- | --- |
| `Random.new(seed)` | 创建实例，`seed` 默认 `1` |
| `rng:next()` | `[0, 1)` 浮点 |
| `rng:range(a, b)` | `[a, b]` 浮点（顺序可反） |
| `rng:int(a, b)` | 闭区间 `[a, b]` 整数 |
| `rng:pick(array)` | 从数组随机取一个元素；空表返回 `nil` |

```lua
local rng = Random.new(seed)
local kind = rng:pick({ "chaser", "tank", "shooter" })
local x = rng:range(-10.0, 10.0)
local n = rng:int(1, 6)
```

### 7.12 `Pathfind`

| 函数 | 说明 |
| --- | --- |
| `Pathfind.astar(cols, rows, cells, sx, sz, gx, gz)` | 网格 A* 寻路。`cells` 是一维数组，下标为 `(z * cols + x) + 1`，值为真/非 0 视为阻挡；四方向移动；起点与终点即使被标记阻挡也允许通过。返回从起点到终点的路径数组 `{ {x=, z=}, ... }`（包含起点与终点），无路可走返回 `nil` |

```lua
local path = Pathfind.astar(cols, rows, blocked, sx, sz, gx, gz)
if path then
    local nextCell = path[2] or path[1]
end
```

### 7.13 `Physics`

独立的轻量运动学物理：静态 AABB 世界 + 一个胶囊/圆柱角色控制器 + 射线检测（与 C++ `PlayerController` 的三角网格碰撞是两套实现，Lua 关卡使用本套）。

| 函数 | 说明 |
| --- | --- |
| `Physics.reset()` | 清空所有碰撞盒并重置角色 |
| `Physics.addBox(minx, miny, minz, maxx, maxy, maxz)` | 添加静态 AABB 碰撞盒（自动纠正逆序） |
| `Physics.character(x, y, z, radius?, height?)` | 创建/重置角色，`(x, y, z)` 为**脚底中心**；`radius` 默认 `0.32`，`height` 默认 `1.55` |
| `Physics.setMovement(gravity?, jumpSpeed?)` | 设置重力与起跳速度，默认 `15.0` 与 `5.4` |
| `Physics.teleport(x, y, z)` | 传送角色并清零垂直速度（重置状态/复活用） |
| `Physics.step(dt, wishX, wishZ, speed?, jump?)` | 推进一步。`wishX/wishZ` 为移动方向（长度 >1 会自动归一化），`speed` 默认 `3.0`，`jump` 为 `true` 时若在地面则起跳。返回 `{ x, y, z, vy, onGround }`（脚底位置、垂直速度、是否着地） |
| `Physics.raycast(ox, oy, oz, dx, dy, dz, maxDist)` | 从原点沿方向发射射线（方向自动归一化），返回最近命中距离；未命中返回 `-1` |

```lua
Physics.reset()
Physics.addBox(-10, -0.5, -10, 10, 0.0, 10)   -- 地面
Physics.character(0, 0.05, 0, 0.34, 1.6)
Physics.setMovement(16.0, 5.6)

function on_update(dt)
    local st = Physics.step(dt, 1, 0, 4.0, input.isKeyPressed("SPACE"))
    local hit = Physics.raycast(st.x, st.y + 1.0, st.z, 0, -1, 0, 3.0)
    model:setPosition(st.x, st.y, st.z)
end
```

### 7.14 `Mesh`

运行时程序化生成真实 3D 网格模型（带法线/切线/UV、可选贴图与 PBR 材质），创建后登记为场景模型，参与渲染、路径追踪与碰撞（C++ 玩家模式的碰撞网格会在进入时包含当时已有的静态模型）。

```lua
local b = Mesh.newBuilder()
b:box(0, 0, 0, 1, 1, 1, 1.0)       -- 生成一个立方体
local model = b:build({ name = "方块", id = "my_box", color = { 1, 0.8, 0.4, 1 }, roughness = 0.6 })
```

构建器方法：

| 方法 | 说明 |
| --- | --- |
| `Mesh.newBuilder()` | 创建空构建器 |
| `b:box(x0, y0, z0, x1, y1, z1, uvScale?)` | 轴对齐长方体（6 个面），UV 按世界坐标 × `uvScale` 平铺，默认 `1` |
| `b:quad(x1, y1, z1, x2, y2, z2, x3, y3, z3, x4, y4, z4, uvScale?)` | 任意四边形，四个顶点从正面看为逆时针 |
| `b:top(x0, z0, x1, z1, y, uvScale?)` | 水平朝上的矩形（`y` 为高度），常用于地面/平台 |
| `b:octa(cx, cy, cz, rx, ry, rz, uvScale?)` | 八面体（菱形水晶），中心与三轴半径 |
| `b:vertexCount()` | 当前已累积的顶点数（可用于判断是否生成过几何） |
| `b:build(opts?)` → `Model` 或 `nil` | 完成构建：生成 GPU 缓冲、材质、贴图并登记到场景；构建器内容被取出并清空，可继续复用；空构建器返回 `nil` |

`build(opts)` 字段：

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `name` / `id` | `"RuntimeMesh"` / `"runtime_mesh"` | 模型显示名与 id（可用 `Scene.findModel(id)` 取回） |
| `texture` | 无 | 基础色贴图（相对场景目录的路径） |
| `normalTexture` | 无 | 切线空间法线贴图；与 `heightTexture` 同时提供时，法线图 alpha 通道作为视差高度（POM） |
| `heightTexture` | 无 | 仅高度图（未给法线时由高度求法线） |
| `specularTexture` / `roughnessTexture` / `aoTexture` / `reflectionTexture` | 无 | 高光 / 粗糙度 / 环境遮蔽 / 反射贴图 |
| `color` | 白色 | 基础色 `{r,g,b}` 或 `{r,g,b,a}` |
| `emission` | 黑色 | 自发光颜色（HDR 可 >1，如 `{2.4, 1.15, 0.42}`） |
| `emissiveMap` | `false` | 为 `true` 时把 `texture` 也当自发光贴图 |
| `roughness` | `0.85` | 粗糙度因子（与粗糙度贴图相乘） |
| `metallic` | `0.0` | 金属度 |
| `opacity` | `1.0` | 不透明度 |

说明：

- 运行时模型类型为 `model.runtime`，会出现在 `Scene.getModels()` 中；场景关闭时自动销毁。
- 运行时创建的模型不会自动保存到场景文件；关卡重建/退出前可调用 `model:unload()` 释放。
- 贴图路径相对场景目录；当前场景的 `textures/` 下放好 PNG 即可。

### 7.15 `UI`

脚本 2D 覆盖层：每帧提交绘制指令，场景渲染完后用 ImGui 前景绘制。**坐标系固定为 1920×1080 设计尺寸**，等比映射到窗口实际大小（左上角为原点，`x` 向右、`y` 向下）。当 ESC 暂停菜单打开时覆盖层不渲染，脚本也暂停。

> 重要：覆盖层指令**不会自动清空**。请在每个 `on_update` 中先调用 `UI.clear()` 再重新提交本帧所有界面（包括 HUD）。

通用约定：颜色参数为 `{r,g,b}` 或 `{r,g,b,a}`（0..1）；图片路径相对场景目录，首次使用后缓存。

| 函数 | 说明 |
| --- | --- |
| `UI.clear()` | 清空本帧绘制指令与悬停/点击的临时状态（每帧绘制前调用）；输入框/滑块/复选框的状态保留 |
| `UI.rect(x, y, w, h, color?, radius?)` | 填充圆角矩形，`radius` 默认 `0` |
| `UI.rectOutline(x, y, w, h, color?, thickness?, radius?)` | 矩形描边，`thickness` 默认 `3` |
| `UI.image(path, x, y, w, h, alpha?, tint?)` | 把图片拉伸绘制到矩形，`alpha` 默认 `1`；`tint` 为乘色 `{r,g,b}`（可带 `a`，最终透明度 = `alpha × tint.a`） |
| `UI.imageTint(path, x, y, w, h, tint, alpha?)` | 同上，显式指定乘色（受击闪白/染色等） |
| `UI.imageRect(path, x, y, w, h, sx, sy, sw, sh, alpha?, tint?)` | 从贴图**像素区域** `(sx, sy, sw, sh)`（原点左上，`sw/sh` 可用 0 表示剩余整图）裁切并缩放到矩形；用于图集/序列帧/九宫格切片 |
| `UI.imageRot(path, cx, cy, w, h, angle?, alpha?, tint?)` | 以 `(cx, cy)` 为中心旋转绘制图片；`angle` 为屏幕坐标系弧度（顺时针为正），`w/h` 为未旋转时的宽高 |
| `UI.circle(cx, cy, r, color?)` | 实心圆 |
| `UI.circleOutline(cx, cy, r, color?, thickness?)` | 圆环，`thickness` 默认 `2` |
| `UI.line(x1, y1, x2, y2, color?, thickness?)` | 线段，`thickness` 默认 `2` |
| `UI.background(path, alpha?)` | 全屏背景（等比裁切铺满，cover）；图片缺失时显示深色底 |
| `UI.pushClip(x, y, w, h)` / `UI.popClip()` | 压入/弹出裁剪矩形：其后的绘制只在与该矩形交集内显示（滚动列表、滚动文本、输入框文字溢出裁剪）；必须配对，未配对时渲染结束自动平衡 |
| `UI.text(text, x, y, size?, color?, align?)` | 文本，`y` 为文本**顶部**；`size` 默认 `30`；`align` 为 `"left"`/`"center"`/`"right"`（或 `0/1/2`） |
| `UI.measureText(text, size?)` → w, h | 按设计坐标测量文本宽高（像素），用于右对齐、居中、自动换行或自定义按钮宽度；`size` 默认 `30` |
| `UI.button(id, label, x, y, w, h, opts?)` | 立即绘制一个按钮。`opts`：`color`（底色）、`hover`（悬停色）、`fontSize`（默认 `36`）、`textColor`（仅取 alpha 通道，文字固定白色）。按钮带悬停高亮与描边 |
| `UI.bar(x, y, w, h, ratio, fg?, bg?, radius?)` | 进度条，`ratio` 自动截断到 `0..1`；`fg` 默认红色、`bg` 默认深灰；`radius` 默认 `h/2` |
| `UI.clicked(id)` → bool | 查询按钮 `id` 本帧是否被点击（读取后清除）。点击发生在渲染阶段，因此通常在**下一帧**开头查询 |
| `UI.hovered(x, y, w, h)` → bool | 鼠标是否位于给定矩形内（直接按当前鼠标位置计算） |
| `UI.mouseX()` / `UI.mouseY()` → number | 鼠标在设计坐标系（1920×1080）中的位置；鼠标不可用时返回 `0` |
| `UI.textField(id, x, y, w, h, value, opts?)` → string | 文本输入框（单行）。点击聚焦；支持 UTF-8 输入、退格、Delete、左右方向键、Home/End、Enter 提交（失焦并置 `submitted`）、Esc 失焦；点击框外失焦；焦点在多个输入框间互斥。**必须接住返回值**：`value = UI.textField(...)`。`opts`：`placeholder`、`maxLength`（默认 64 字符）、`fontSize`（默认 26）、`background`、`border`、`focusBorder`、`textColor`、`placeholderColor` |
| `UI.submitted(id)` → bool | 输入框 `id` 本帧是否按 Enter 提交（读取后清除，用法同 `UI.clicked`） |
| `UI.slider(id, x, y, w, h, value, min, max, opts?)` → number | 滑块：点击或按住拖动轨道修改数值并返回新值（范围 `[min, max]`）。`opts`：`step`（>0 时按步长吸附）、`fill`（已填充色）、`track`（轨道底色）、`knob`（滑块圆点色） |
| `UI.checkbox(id, x, y, label, value, opts?)` → bool | 复选框：点击方框或文字切换并返回新布尔值（**返回 `value ~= newValue`** 时即发生切换）。`opts`：`size`（方框边长，默认 28）、`fontSize`（默认 26）、`gap`（框与文字间距）、`box`（未选中底色）、`fill`（选中底色）、`check`（对勾色）、`text`（文字色） |

按钮使用模式：

```lua
-- 每帧：先查上一帧的点击，再清空并重绘
function on_update(dt)
    if UI.clicked("start") then startGame() end
    if UI.clicked("quit") then Game.exitToMainMenu(); return end

    UI.clear()
    UI.button("start", "开始游戏", 760, 540, 400, 86, {
        color = { 0.06, 0.18, 0.28, 0.95 },
        hover = { 0.10, 0.42, 0.58, 1.0 },
        fontSize = 36,
    })
    UI.button("quit", "退出", 760, 650, 400, 70)
end
```

即时控件（输入框 / 滑块 / 复选框）使用模式：

```lua
-- 控件在提交时立即处理鼠标/键盘并返回新值：一定要把返回值写回状态
function on_update(dt)
    if UI.submitted("player_name") then
        log("玩家名:", S.playerName)       -- 按 Enter 的这一帧
    end
    -- 提交前先读取其它按钮点击（上一帧的）
    if UI.clicked("start") then startGame() end

    UI.clear()
    S.playerName = UI.textField("player_name", 760, 460, 400, 56, S.playerName, {
        placeholder = "输入名字...", maxLength = 16, fontSize = 28,
    })
    S.volume = UI.slider("volume", 760, 560, 400, 44, S.volume, 0.0, 1.0, { step = 0.05 })
    S.autoFire = UI.checkbox("auto_fire", 760, 640, "自动射击", S.autoFire, { size = 32, fontSize = 28 })
    UI.button("start", "开始游戏", 760, 730, 400, 80)
end
```

```lua
-- 裁剪区域：只显示滚动列表窗口内的内容
UI.pushClip(60, 300, 500, 260)
local y = 300 - S.scrollY
for i, line in ipairs(S.lines) do
    UI.text(line, 70, y, 26, { 0.9, 0.93, 1.0, 1.0 })
    y = y + 36
end
UI.popClip()

-- 图片裁切 / 着色：角色受击闪白 + 半血条使用图集
UI.imageTint("textures/hero.png", 300, 500, 160, 160, { 1.0, 0.35, 0.35 }, 0.9)
UI.imageRect("textures/ui_atlas.png", 60, 60, 48, 48, 0, 0, 128, 128)
local tw = UI.measureText("最高分 12345", 28)   -- 用于右对齐/自适应按钮
```

注意：

- 需要点击按钮/控件时确保光标处于**可见且未锁定**状态（`Game.setCursorCaptured(false)` + `Game.setCursorHidden(false)`）。
- 同一帧内只会有一个按钮消费左键点击（即使多个按钮区域重叠），布局时应避免按钮重叠。
- 即时控件（输入框/滑块/复选框）在 `on_update` 提交时**当帧立即**生效并返回新值；它们会消费本帧落在其区域内的左键点击，因此同位置的 `UI.button` 不会再触发。`UI.button` 的点击仍通过下一帧 `UI.clicked(id)` 读取。
- 输入框失焦：点击输入框以外区域、按 `Esc`、按 `Enter` 提交，或下一帧不再提交该输入框（切换界面）都会自动失焦。
- 2D 游戏常配合 `Game.setRenderPipeline(0)` 与纯色 `Game.setBackground(...)`，完全用 `UI` 绘制；3D 场景中 `UI` 作为 HUD/菜单叠加在场景画面之上。

### 7.16 `Audio`

基于 Windows `waveOut` 的 WAV 播放（支持循环音乐与多声部叠加）。

| 函数 | 说明 |
| --- | --- |
| `Audio.load(name, path)` → bool | 预加载一个 WAV 文件并命名为 `name`（路径相对场景目录，如 `"sounds/shoot.wav"`） |
| `Audio.play(name, volume?, loop?)` | 播放一个音效/音乐实例；`volume` 默认 `1.0`（限制 `0..2`），`loop` 默认 `false`；同一 `name` 可叠加播放 |
| `Audio.music(name, volume?)` | 播放循环背景音乐（替换当前音乐声部；`volume` 默认 `1.0`） |
| `Audio.stopMusic()` | 停止背景音乐声部 |
| `Audio.stopAll()` | 停止全部声音 |

说明：

- 只支持 WAV（自行生成或下载的 PCM WAV 即可）。
- 第一次播放时才会初始化音频设备；先 `load` 再 `play`，未加载的名字不会发声。
- 场景退出/关闭时引擎会自动 `stopAll`。

```lua
function on_start()
    Audio.load("click", "sounds/click.wav")
    Audio.load("bgm", "sounds/bgm_loop.wav")
    Audio.music("bgm", 0.6)
end
local function onShoot() Audio.play("click", 0.5) end
```

### 7.17 `Camera`

驱动引擎相机（角度单位：度）。注意当 `Game.setGameplayMode(true)` 时编辑器相机控制被禁用；普通编辑视图下每帧调用 `Camera.setPose` 可以覆盖相机位置（相机移动会触发路径追踪历史重置）。

| 函数 | 说明 |
| --- | --- |
| `Camera.getYaw()` → number | 相机水平朝向角（度） |
| `Camera.getPitch()` → number | 相机俯仰角（度） |
| `Camera.getPos()` → `Vec3` | 相机世界位置 |
| `Camera.setPose(x, y, z, yaw, pitch)` | 设置相机位置与朝向（yaw/pitch 为度；不触发相机历史切断提示，适合脚本平滑运镜） |
| `Camera.setFov(fov)` | 设置视野角（度，限制 `20..120`） |
| `Camera.getFov()` → number | 当前视野角（度） |
| `Camera.getForward()` / `Camera.getRight()` / `Camera.getUp()` → `Vec3` | 相机世界空间朝向/右/上单位向量 |
| `Camera.worldToScreen(x, y, z)` → table | 世界坐标投影到**设计坐标（1920×1080）**，返回 `{ x, y, depth, visible, onScreen }`：`depth` 为相机前向视深（世界单位），`visible` 表示在相机前方且未超出近远平面，`onScreen` 表示进一步落在 `[0,1920]×[0,1080]` 画面内（在相机后方时 `visible=false, x=y=0`） |
| `Camera.screenToWorld(x, y, distance?)` → table | 从设计坐标屏幕点发射世界空间射线，返回 `{ origin = Vec3, dir = Vec3 }`（`origin` 为相机位置，`dir` 为单位方向）；若提供 `distance` 额外附带 `point = origin + dir * distance`。常用于鼠标点击地面/敌人拾取、3D 瞄准 |

```lua
Camera.setPose(0, 1.7, 6, 90, -8)      -- 位于 (0,1.7,6)，面向 +Z（yaw=90）
Camera.setFov(55)

-- 在敌人头顶画血条：投影到屏幕坐标再画 UI
for _, enemy in ipairs(S.enemies) do
    local s = Camera.worldToScreen(enemy.x, enemy.y + 1.9, enemy.z)
    if s.onScreen then
        UI.bar(s.x - 40, s.y - 14, 80, 8, enemy.hp / enemy.maxHp,
            { 0.95, 0.25, 0.25, 1 }, { 0.05, 0.05, 0.08, 0.85 })
    end
end

-- 鼠标射线：点击地面移动 / 锁定敌人
local mx, my = UI.mouseX(), UI.mouseY()
local ray = Camera.screenToWorld(mx, my)
-- 与 y=0 平面求交：t = -ray.origin.y / ray.dir.y
```

### 7.18 `Game`

| 函数 | 说明 |
| --- | --- |
| `Game.setGameplayMode(enabled?)` | 默认 `true`：进入“游戏模式”，隐藏编辑器面板（编辑/预设/调试）并禁用面板快捷键 `E/C/F3` 与编辑器相机键；`false` 恢复。**不会**自动捕获光标，`ESC` 暂停菜单仍可用 |
| `Game.setCursorCaptured(captured?)` | 默认 `true`：锁定/隐藏光标并捕获鼠标相对位移（第一人称鼠标视角用）；`false` 恢复普通光标 |
| `Game.setCursorHidden(hidden?)` | 默认 `true`：隐藏系统光标但保留鼠标位置（2D 自绘准星/光标用）；`false` 显示光标 |
| `Game.exitToMainMenu()` | 停止全部音频、重置覆盖层、恢复光标、清除玩家/暂停/面板状态并切回主菜单（当前场景随后卸载并触发 `on_shutdown`） |
| `Game.setBackground(r, g, b)` | 设置清屏底色（线性 RGB 0..1，默认 `0.02, 0.025, 0.045`）；退出场景自动恢复 |
| `Game.setRenderPipeline(mode)` | 切换渲染管线：`0` 光栅化、`1` 光追混合、`2` 路径追踪；退出场景自动恢复用户设置 |
| `Game.addPointLight(x, y, z, r?, g?, b?, power?, linear?, quadratic?)` | 动态添加一盏点光源（默认颜色 `1,0.7,0.4`、`power=4`、`linear=0.18`、`quadratic=0.12`），返回从 1 开始的运行时灯光序号；退出场景自动移除 |
| `Game.clearLights()` | 移除本次场景脚本通过 `addPointLight` 创建的全部运行时灯光 |
| `Game.setExposure(value?)` | 设置手动曝光系数（默认 `0.45`，限制 `0.01..16`）；退出场景自动恢复 |
| `Game.setDepthOfField(enabled?)` | 开关路径追踪景深（默认 `false`）；退出场景自动恢复 |

```lua
function on_start()
    Game.setRenderPipeline(2)          -- 路径追踪
    Game.setDepthOfField(false)
    Game.setExposure(0.6)
    Game.setBackground(0.02, 0.02, 0.03)
    Game.setGameplayMode(true)
end

function on_start_fire()
    local idx = Game.addPointLight(x, y, z, 1.0, 0.55, 0.2, 6.0, 0.18, 0.12)
end
```


### 7.19 `Storage`

按场景隔离的键值存档：保存在 `resources/saves/<场景目录名>.json`（目录自动创建；已在 `.gitignore` 中忽略）。用于最高分、设置、关卡进度等跨启动数据。

| 函数 | 说明 |
| --- | --- |
| `Storage.get(key, default?)` | 读取当前场景存档中的键；不存在时返回 `default`（未提供时为 `nil`）。返回的表是副本，修改不会自动写回，需要 `Storage.set` |
| `Storage.set(key, value)` → bool[, err] | 写入键值。`value` 支持 `nil`（等价删除）、boolean、number、string、以及嵌套 table；超出支持范围时返回 `false, 错误信息` |
| `Storage.remove(key)` → bool | 删除键，返回该键原来是否存在 |
| `Storage.clear()` → bool | 清空当前场景全部存档并立即写盘，返回是否成功 |
| `Storage.save()` → bool | 立即把内存中的存档写盘（通常无需手动调用，见下） |

序列化规则与持久化时机：

- number 保持整数/浮点（`1` 存为整数，`1.0` 读回为浮点）；table 的键若为从 1 开始的连续正整数（`1..n`）存为 JSON 数组，否则存为 JSON 对象（数字键转字符串）；空表存为 `{}`；嵌套深度上限 32 层。
- `Storage.set/remove/clear` 立即更新内存并标记脏；引擎在 1 秒内自动防抖落盘，脚本关闭/场景切换/退出时也会自动保存；需要立刻确认写盘时可调用 `Storage.save()`。
- 存档作用域是当前场景目录名文件，不同场景互不影响；同场景重开/下次启动都能读回。

```lua
function on_start()
    S.best = Storage.get("bestScore", 0)
    S.settings = Storage.get("settings", { volume = 0.8, autoFire = true })
    -- 读取并应用设置
    Audio.music("bgm_menu", S.settings.volume or 0.8)
end

local function finishGame(score)
    if score > S.best then
        S.best = score
        Storage.set("bestScore", score)
    end
    Storage.set("settings", { volume = S.volume, autoFire = S.autoFire })
end
```

---

## 8. 常见问题与最佳实践

### 8.1 界面相关

- **界面不消失/越画越多**：忘记每帧 `UI.clear()`；覆盖层的指令会累积。
- **按钮点不到**：确认光标处于普通模式（`Game.setCursorCaptured(false)` 且 `Game.setCursorHidden(false)`）；`UI.clicked(id)` 要放在下一帧 `on_update` 开头读取；按钮的 `id` 必须唯一且与绘制时一致。
- **界面在暂停时消失**：ESC 打开引擎暂停菜单时脚本与覆盖层都会暂停，这是有意行为。
- **图片/音频不显示**：路径必须相对**场景目录**（不是 `scripts/`），例如 `UI.image("textures/hero.png", ...)`、`Audio.load("hit", "sounds/hit.wav")`；文件需实际存在。可以把纹理/音频目录列进 `.cwscene` 的 `assets`，方便打包导入。
- **输入框/滑块/复选框没反应或值弹回**：它们是即时控件，必须接住返回值（`S.name = UI.textField(...)`、`S.vol = UI.slider(...)`、`S.auto = UI.checkbox(...)`）；不要只调用而不写回状态。
- **控件和按钮行为区别**：即时控件当帧返回新值并消费点击；按钮点击在下一帧用 `UI.clicked(id)` 读取；输入框按 Enter 后在下一帧用 `UI.submitted(id)` 读取。
- **输入框文字被截断**：用 `UI.textField(..., { maxLength = 16 })` 限制长度；文本超长会自动水平滚动跟随光标，不再需要手动裁剪。

### 8.2 场景与模型

- 模型在 `.cwscene` 里才存在；`objects.lua` 只是给它绑定定义。定义键写错时日志会输出 `[Lua] objects: 未找到模型: xxx`。
- 想让模型能加载角色动画，必须在 `.cwscene` 中设置为 `"type": "model.character"`，并且模型本身带骨骼。
- 复用公共角色模型推荐用预制体：`.cwscene` 中写 `"prefab": "Horiz"`（读取 `resources/prefabs/Horiz/config.json` 的 `path`、`icon_path` 以及基础 `scale` / `rotation` 调整；预制体 `config.json` 的 `rotation` 是**角度**）。
- 角色模型旋转与 `.cwscene` 的 `transform.rotation` 都是弧度；编辑器里模型旋转滑条范围 0..6.28 即为弧度。
- 隐藏/显示模型用 `model:setVisible(false/true)`，不要再用 `setScale(0.001)`/挪到远处的技巧：隐藏模型会同时从光栅、路径追踪/混合、F5 玩家碰撞网格与可选角色中排除，但仍在 `Scene.getModels()` 与 `objects.lua` 中可随时恢复。
- 受击闪色、隐身淡出、发光高亮用 `model:setColor / setEmission / setOpacity`，结束调用 `model:resetMaterial()` 还原；材质覆盖对光栅与路径追踪同时生效，路径追踪会立即重建快照。
- 一次性动作（攻击/跳跃/技能）用 `getAnimationDuration / getAnimationTime / getAnimationRemaining / isAnimationFinished` 判断帧阶段，不要靠硬编码计时器猜测；`setAnimationTime` 可直接打到命中帧。
- 运行时 `Mesh` 模型尽量在开局构建一次并复用；关卡切换时通过 `model:unload()` 清理，避免场景模型列表不断增长。
- 使用 `Model:unload()` 后不要再持有该模型引用；`objects.lua` 中已注册的对象在模型卸载后会被跳过。

### 8.3 输入与时间

- `input.isKeyPressed` / `input.isKeyReleased` 每个键每帧只调用一次（各自独立维护上一帧状态）。`input.mouseWheel()` 与 `input.mouseDelta()` 返回本帧值，可在帧内多次读取。
- `dt` 建议在 `on_update` 开头做上限裁剪（如 `if dt > 0.1 then dt = 0.1 end`），避免窗口卡顿帧造成穿透或瞬移。
- 暂停菜单（ESC）打开时脚本更新停止，无需自己处理暂停状态。
- 第一人称视角用 `Game.setCursorCaptured(true)`，页面/菜单用 `false`；2D 鼠标瞄准可保持 `setCursorHidden(true)` 隐藏光标（鼠标位置仍可通过 `UI.mouseX()/mouseY()` 获取）。

### 8.4 模块化与命名

- 避免在 `main.lua` 顶层写 `local Game = require("game")` 覆盖引擎全局 `Game`；业务模块建议命名为 `game.lua` 但局部变量取别名 `local GameCore = require("game")`。
- 推荐拆分（参考 `Neon-Survivors`）：
  - `config.lua`：数值与图鉴（不依赖引擎对象，可被任何模块 `require`）
  - `audio.lua`：音效加载/播放封装
  - `game.lua`：核心玩法状态与更新
  - `render.lua` / `ui.lua`：界面绘制
  - `main.lua`：生命周期与输入调度
- 大型静态数据/关卡可以在 `on_start` 构建，避免每帧重建；每帧只做增量更新与绘制。
- 脚本改完后可用 `D:/PDT-C/bin/lua54.exe -e "assert(loadfile('scripts/main.lua'))"` 做语法自检（引擎运行时的 Lua 版本也是 5.4）。

### 8.5 自动清理清单

退出场景时引擎会自动恢复/清理以下状态，无需手动处理：

| 项目 | 关闭场景后的行为 |
| --- | --- |
| `Audio` | 停止所有声音 |
| `UI` | 清空覆盖层指令 |
| `Game.addPointLight` | 移除所有运行时灯光 |
| `Game.setDepthOfField` / `setExposure` | 恢复进入场景前的值 |
| `Game.setRenderPipeline` / `setBackground` | 恢复用户设置与默认清屏色 |
| `Game.setCursorCaptured` / `setCursorHidden` / `setGameplayMode` | 光标恢复普通，清除游戏输入状态 |
| `Physics` | 清空碰撞盒与角色 |
| `UI` 点击状态、输入框焦点与文本、键盘边沿状态 | 清空 |
| `Storage` | 未保存改动自动落盘并复位场景作用域 |
| 运行时 `Mesh` 模型、音频加载表 | 随 Lua 状态关闭而释放 |

---

## 9. API 速查表

```text
全局工具
  Vec3.new(x,y,z)   v.x/y/z  :length() :normalized() :normalize()  + - * / ==
  Time.deltaTime / Time.time / Time.frame / Time.fps
  log(...)  scriptImport(path)
  input.isKeyDown(key)  input.isKeyPressed(key)  input.isKeyReleased(key)
  input.isMouseDown([btn])  input.mouseWheel()  input.mouseDelta() -> dx, dy

场景 / 玩家
  Scene.findModel(key)  Scene.getModel(key)  Scene.getModels()  Scene.getPlayerModel()
  Scene.getName()  Scene.getObject(id)  Scene.getObjects()  Scene.launchedFromMainMenu()
  Player.setActor(name)  Player.getActor()

Model
  getName/getId/getType/getPath/getBoundsRadius/hasSkeleton/hasMorphTargets
  getPosition/setPosition  getRotation/setRotation  getScale/setScale  getTransform
  getAnimationNames  playAnimation(name,loop?,blend?)  setAnimation(name,loop?)
  getAnimation  play()  pause()  isPlaying()  setLooping(bool)  setAnimationSpeed(x)
  loadAnimations(path,append?)  loadAnimationSet  clearAnimations
  getAnimationDuration([name])  getAnimationTime()  getAnimationRemaining()
  setAnimationTime(sec)  isAnimationFinished()
  setVisible(bool)  isVisible()  setColor(r,g,b)  getColor()  setEmission(r,g,b)  getEmission()
  setOpacity(a)  getOpacity()  resetMaterial()
  setMorph(name,w)  getMorph(name)  setAutoBlink(bool)
  unload()  getSkinnedMeshRenderer()

随机 / 寻路 / 物理 / 网格
  Random.new(seed)  rng:next()  rng:range(a,b)  rng:int(a,b)  rng:pick(arr)
  Pathfind.astar(cols, rows, cells, sx, sz, gx, gz) -> {{x,z},...} | nil
  Physics.reset  Physics.addBox  Physics.character  Physics.setMovement
  Physics.teleport  Physics.step(dt,wx,wz,speed?,jump?) -> {x,y,z,vy,onGround}
  Physics.raycast(ox,oy,oz,dx,dy,dz,maxDist) -> dist | -1
  Mesh.newBuilder()  b:box  b:quad  b:top  b:octa  b:vertexCount  b:build(opts)

UI（1920×1080 设计坐标，每帧先 UI.clear()）
  UI.rect  UI.rectOutline  UI.image  UI.imageTint  UI.imageRect  UI.imageRot
  UI.circle  UI.circleOutline  UI.line  UI.background  UI.text  UI.measureText
  UI.pushClip  UI.popClip  UI.button  UI.bar  UI.clicked  UI.hovered  UI.mouseX  UI.mouseY
  UI.textField(id,x,y,w,h,value,opts?)  UI.submitted(id)
  UI.slider(id,x,y,w,h,value,min,max,opts?)  UI.checkbox(id,x,y,label,value,opts?)

音频 / 相机 / 游戏
  Audio.load  Audio.play  Audio.music  Audio.stopMusic  Audio.stopAll
  Camera.getYaw  Camera.getPitch  Camera.getPos  Camera.setPose  Camera.setFov  Camera.getFov
  Camera.getForward  Camera.getRight  Camera.getUp  Camera.worldToScreen(x,y,z)
  Camera.screenToWorld(x,y,distance?) -> {origin, dir, point?}
  Game.setGameplayMode  Game.setCursorCaptured  Game.setCursorHidden  Game.exitToMainMenu
  Game.setBackground  Game.setRenderPipeline  Game.addPointLight  Game.clearLights
  Game.setExposure  Game.setDepthOfField
  Storage.get(key,default?)  Storage.set(key,value)  Storage.remove(key)
  Storage.clear()  Storage.save()

场景钩子（main.lua，全局函数或返回表）
  on_start()  on_update(dt)  on_shutdown()  on_f5()
对象钩子（objects.lua / 组件）
  on_start(self, model)  on_update(self, model, dt)  on_shutdown(self, model)
```
