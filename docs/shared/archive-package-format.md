# ST-Sync 压缩包文件格式规范（v1）

> **定位**：极简、自描述、跨平台的标准 ZIP 归档协议，统一用于 **设备初始化（`init`）**、**手动备份（`backup`）** 和 **酒馆还原点（`recovery`）**。

---

## 1. 核心原则

1. **就是一个标准 ZIP**：扩展名推荐 `.stsync.zip`（支持 ZIP64，突破 4 GB 限制），用户用任何解压工具都能直接打开查看。
2. **只加 1 个标识清单文件**：根目录放一个 `stsync.json`，既是 ST-Sync 归档包的身份标识，也承载全部元信息（来源、时间、类型、版本、扩展字段）。
3. **原生兼容整目录打包**：无论是电脑端连着整个 `SillyTavern/` 目录原样发给手机初始化，还是手机端把程序 + `data/` 做成完整还原点，全部原样放进 `content/` 目录里，**不强行拆目录**。

---

## 2. 包内目录结构

```text
<任意名称>.stsync.zip
├── stsync.json        # [必需，建议第 1 条目] 标识与清单文件（UTF-8 无 BOM）
└── content/           # [必需] 归档主体内容（默认就是完整的酒馆根目录）
    ├── server.js
    ├── config.yaml
    ├── package.json
    ├── data/          # 完整用户资料（聊天记录、角色卡、世界书、预设等）
    └── ...
```

- **路径与压缩约定**：
  - 全部使用 UTF-8 正斜杠相对路径，禁止绝对路径、`..` 穿越与符号链接。
  - 图片/音视频（`.png` `.jpg` `.webp` `.gif` `.mp3` `.mp4` 等）建议用 `STORE`（不压缩）提速，其余文件用常规 `DEFLATE`。

---

## 3. 标识与清单文件（`stsync.json`）

只需读取 `stsync.json` 即可判断是否为合法 ST-Sync 归档包，并在存储管理页直接展示完整信息，不依赖外部数据库。

### 3.1 字段定义

| 字段 | 类型 | 必需 | 说明 |
|---|---|---|---|
| `format` | `string` | 是 | 固定魔数标识 `"stsync-package"`。 |
| `version` | `integer` | 是 | 协议主版本号，当前为 `1`。 |
| `kind` | `string` | 是 | 用途类型：`"init"`（设备初始化）、`"backup"`（用户备份）、`"recovery"`（酒馆还原点）。 |
| `layout` | `string` | 是 | `content/` 的内容形态：`"full"`（完整酒馆目录，含程序与 `data/`）、`"data-only"`（仅 `data/` 数据目录）。 |
| `createdAt` | `string` | 是 | 创建时间（ISO-8601 UTC，如 `"2026-12-06T06:30:00Z"`）。 |
| `sourceDevice` | `string` | 否 | 来源设备名称（如 `"Shiraho-no-Laptop"`、`"Redmi Note 12 Turbo"`）。 |
| `platform` | `string` | 否 | 生成端平台：`"windows"` / `"android"` / `"macos"` / `"linux"`。 |
| `tavernVersion` | `string` | 否 | 酒馆版本号（如 `"1.19.1"`）。 |
| `extra` | `object` | 否 | 可选扩展区（见第 4 节），存放未来新增的非破坏性字段。 |

### 3.2 示例

```json
{
  "format": "stsync-package",
  "version": 1,
  "kind": "init",
  "layout": "full",
  "createdAt": "2026-12-06T06:30:00Z",
  "sourceDevice": "Shiraho-no-Laptop",
  "platform": "windows",
  "tavernVersion": "1.19.1",
  "extra": {
    "sourceType": "github",
    "note": "切换来源前自动创建"
  }
}
```

---

## 4. 校验与可拓展性

- **基本安全校验**：
  1. 必须存在 `stsync.json` 且 `format == "stsync-package"`、`version == 1`。
  2. 解压时拒绝路径穿越（`..`）、绝对路径与符号链接，先解到临时目录确认完整后再原子切换。
  3. 标准 ZIP 自带逐文件 CRC-32 校验；如需更强校验，可在 `extra.sha256` 中附带可选校验摘要。
- **可拓展性**：
  - **小功能/新元信息**：直接往 `extra` 里加字段（例如备注、是否含 `node_modules`、插件清单、加密提示等），旧版客户端自动忽略不认识的键，保持向后兼容。
  - **破坏性升级**：仅当顶层结构不兼容时才递增 `version`（例如 `2`），旧版读到更高 `version` 时直接提示升级应用即可。
