# `.cwscene` 场景文件（`cubewright.cwscene/1`）

`.cwscene` 是Cubewright唯一使用的场景存档格式（已取代旧的 `scene.json`）：每个场景目录 `resources/scenes/<目录名>/` 下放一个同名场景文件 `<目录名>.cwscene`，同时描述场景数据与随场景分发的资源文件列表。

- **加载**：`SceneArchive::Load(sceneDir)` 读取 `<目录名>.cwscene`（若目录内只有其它命名的单个 `.cwscene` 也兼容读取）。
- **保存**：`Scenes::SaveSceneFile(sceneDir, doc, error)` 写入场景文件，自动设置 `schema` 并刷新 `assets` 文件列表。
- **导入**：主菜单 **文件 → 导入场景** 选择任意 `.cwscene` 后，引擎把资源复制到 `resources/scenes/<新 id>/`、生成新的 `<新 id>.cwscene` 并用场景存档解析器校验，失败时自动回滚。

## 目录示例

```text
resources/scenes/Optics-Atelier/
├─ Optics-Atelier.cwscene        ← 场景文件（本格式）
├─ preview.png                   ← 场景预览图（meta.preview引用）
└─ models/
   └─ atelier/
      ├─ atelier.obj
      ├─ atelier.mtl
      └─ preview.png              ← 模型卡片预览图（models[].icon_path引用）
```

## 字段

| 字段 | 类型 | 必需 | 说明 |
| --- | --- | --- | --- |
| `schema` | string | **是** | 固定为 `"cubewright.cwscene/1"`（允许 `cubewright.cwscene/1.x` 子版本） |
| `id` | string | 否 | 场景标识符（小写字母开头，仅小写字母/数字/下划线/点）；缺失时使用目录名 |
| `meta` | object | **是** | 场景元数据：`name`、`author`、`description`、`version`（默认 `1.0.0`）、`tags[]`、`preview`（场景预览图，通常为 `preview.png`） |
| `defaults` | object | 否 | 默认相机与环境：`camera.position / rotation / attributes`、`environment` |
| `models` | array | 否 | 模型条目：`id`、`name`、`type`、`path`、`icon_path`、`description`、`shaders`、`transform`、`lod`；也可用 `prefab` 引用共享预制体（`resources/prefabs/<prefab>/config.json`），此时 `path` 可省略 |
| `lights` | array | 否 | 灯光条目：`type` 支持 `directional / point / spot / sky / area` 等 |
| `volumes` | array | 否 | 参与介质体积（丁达尔效应）：`id`、`name`、`shape`、`bounds`、`density`、`albedo`、`anisotropy` |
| `entities` / `prefabs` / `scripts` | - | 否 | 可交互实体、预制体实例、脚本声明（原样读写） |
| `assets` | string[] | 否 | 随场景分发的资源文件列表（相对场景目录，`/` 分隔）；每次保存场景文件时由引擎重新扫描生成：目录内除 `*.cwscene` 外的全部常规文件 |

## 资源与保存规则

- `meta.preview`、`models[].path`、`models[].icon_path` 等路径均为相对场景目录的路径；场景不再支持 `meta.icon` 与 `icon.png`，统一使用 `preview.png` 作为预览图。
- 引擎保存场景文件（新建/编辑场景、保存场景状态、导入模型、模型移至回收站等）时会自动重新扫描目录并更新 `assets`，无需手动维护。
- `$ref` 外链段落仍受支持（如 `{"$ref": "parts/models.json"}`），对应文件需位于场景目录内并会被纳入 `assets`。
- 模型导入的日常流程不需要手工编辑 `.cwscene`：编辑面板“模型列表 → 导入模型”直接选择模型文件即可（自动收集 MTL/贴图并写入 `models[]`）。

## 导入 / 分发规则

- **提供了 `assets` 字段**：只复制 `assets` 列出的文件，以及清单自动引用的 `meta.preview`、`models[].path`、`models[].icon_path`（这些文件必须存在）。适合分享单个 `.cwscene` + 资源清单。
- **省略 `assets` 字段**：视为“清单所在目录即场景包”，递归复制该目录下全部常规文件（跳过 `*.cwscene`）；此时 `.cwscene` 不能放在 `resources/scenes` 内（避免把全部场景一起复制）。
- 所有路径必须为相对清单目录的路径，不允许绝对路径或 `..` 越界。
- 复制完成后引擎会生成新的 `<新 id>.cwscene` 并用场景存档解析器校验（模型文件存在、id 唯一、字段类型合法等）；校验失败会自动删除已复制的目录并在提示/日志中给出原因。

## 示例

```json
{
  "schema": "cubewright.cwscene/1",
  "id": "my_room",
  "meta": {
    "name": "我的房间",
    "author": "Tester",
    "description": "示例场景",
    "version": "1.0.0",
    "preview": "preview.png"
  },
  "defaults": {
    "camera": {
      "position": [0.0, 1.7, 1.15],
      "rotation": [90.0, 2.0],
      "attributes": { "movement_speed": 5.0, "mouse_sensitivity": 0.1, "fov": 78.0 }
    }
  },
  "models": [
    {
      "id": "cube", "name": "立方体", "type": "model.scene",
      "path": "models/cube/cube.obj", "icon_path": "models/cube/cube_preview.png",
      "shaders": { "vertex": "model/generic.slang", "fragment": "model/generic.slang" },
      "transform": { "position": [0.0, 1.0, 3.0], "rotation": [0.0, 0.4, 0.0], "scale": [0.8, 0.8, 0.8] }
    }
  ],
  "lights": [
    { "id": "key", "type": "point", "name": "主光", "position": [0.0, 4.0, 3.0],
      "color": [1.0, 0.98, 0.95],
      "attenuation": { "constant": 1.0, "linear": 0.05, "quadratic": 0.02 } }
  ],
  "prefabs": [],
  "assets": [
    "preview.png",
    "models/cube/cube.obj",
    "models/cube/cube_preview.png",
    "models/cube/textures/checker.png"
  ]
}
```
