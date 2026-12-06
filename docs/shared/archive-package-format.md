# ST-Sync 标准压缩包文件协议（ST-Sync Archive Package Format, SAP v1）

> **文档状态**：草案 v1.0（跨平台共享规范，适用于 Windows / macOS / Linux 桌面端与 Android 移动端）  
> **适用场景**：设备初始化（电脑 → 手机整包迁移）、用户全量/增量备份导出、本机酒馆还原点（Recovery Point）

---

## 1. 设计目标

1. **单一容器、多场景复用**：初始化传输包、备份包、酒馆还原点采用完全一致的压缩包格式，只通过清单中的 `kind` 字段区分语义，避免不同功能各自维护一套零散目录结构。
2. **自描述与可独立管理**：任何归档文件无需依赖外部 SQLite 数据库，仅读取包内清单即可在 UI 中展示来源设备、创建时间、酒馆版本、包含范围和占用体积，杜绝「无法被用户管理的孤儿文件」。
3. **跨平台安全与防篡改**：强制 UTF-8 正斜杠路径、禁止路径穿越与符号链接越界、全量文件 SHA-256 校验，先验后切（原子替换）。
4. **向前/向后可拓展**：通过 `schemaVersion` + 命名空间化的 `extensions` 字段支持未来新特性（加密、增量补丁、插件元信息、多端浏览器状态等），旧版本解析器可安全忽略未知扩展字段。

---

## 2. 容器格式与文件命名

- **底层容器**：标准 **ZIP（PKWARE APPNOTE 6.3.x / ZIP64）**，支持超过 4 GB 的大型角色卡/素材库。
- **推荐扩展名**：`.stsync.zip`（内部为标准 ZIP，用户或排障工具可直接用任意解压软件查看）。
- **压缩策略**：
  - 文本/JSON/JS/CSS/HTML/YAML/日志：使用 `DEFLATE`（推荐压缩级别 3–6，兼顾速度与体积）。
  - 已压缩多媒体（`.png` / `.jpg` / `.jpeg` / `.webp` / `.gif` / `.mp3` / `.ogg` / `.mp4` / `.woff2` / `.gz`）：使用 **`STORE`（不压缩）**，避免无意义的 CPU 消耗并大幅加快打包/解压速度。
- **条目排序与编码**：
  - 所有条目路径必须开启 UTF-8 标志（General Purpose Bit 11），使用 `/` 作为路径分隔符，不得以 `/` 开头，不得包含 `..` 或 Windows 盘符。
  - **标识与清单文件必须位于压缩包最前两个条目**，以便接收端或列表页仅读取头部即可快速识别，无需扫描整个大包。

---

## 3. 包内目录结构

```text
<archive>.stsync.zip
├── STSYNC_PACKAGE_V1          # [必需，第 1 条目] 纯文本标识文件（Magic Marker）
├── stsync-package.json        # [必需，第 2 条目] 主清单文件（JSON, UTF-8 无 BOM）
├── checksums.sha256           # [必需] 包内业务文件的 SHA-256 校验表
├── program/                   # [按需] 酒馆程序本体（server.js, public/, src/, package-lock.json 等）
│   └── ...
├── data/                      # [按需] 用户数据（聊天记录、角色卡、世界书、预设、config.yaml 等）
│   └── ...
├── meta/                      # [可选] 运行元信息（端口、浏览器状态、来源记录等）
│   └── ...
└── extensions/                # [可选] 第三方或未来版本扩展数据（按反向域名或模块名分子目录）
    └── <namespace>/...
```

> **重要约定**：
> - `program/` 与 `data/` 可按需同时存在（整包初始化/全量还原点），也可只包含其一（例如「仅数据备份」只含 `data/`，「仅程序快照」只含 `program/`），由主清单 `contents` 字段明确声明。
> - 跨平台传输（如 Windows → Android）时，**禁止**将平台原生编译产物（如 Windows `.node` 扩展或 `.exe`）打入 `program/node_modules/`，应在清单中声明 `program.dependenciesIncluded: false` 或标记目标 ABI，由目标端按需补齐本机依赖。

---

## 4. 标识文件格式（`STSYNC_PACKAGE_V1`）

- 必须是 ZIP 归档的**第 1 个条目**，采用 `STORE` 方式存放，便于快速魔数嗅探。
- 内容为固定 2 行纯 ASCII 文本（LF 换行）：

```text
ST-SYNC-ARCHIVE-PACKAGE
SCHEMA=1
```

解析规则：
1. 若归档内不存在 `STSYNC_PACKAGE_V1`，则不是合法的 ST-Sync 标准归档包，拒绝导入。
2. `SCHEMA=<int>` 必须与 `stsync-package.json` 中的 `schemaVersion` 一致。

---

## 5. 主清单文件格式（`stsync-package.json`）

采用 UTF-8（无 BOM）JSON，**第 2 个条目**存放。

### 5.1 字段说明

| 字段 | 类型 | 必需 | 说明 |
|---|---|---|---|
| `schemaVersion` | `integer` | 是 | 协议主版本号，当前固定为 `1`。 |
| `packageId` | `string` | 是 | 全局唯一标识（UUID v4），用于去重、日志关联与断点续传。 |
| `kind` | `string` | 是 | 包语义类型：`"init"`（设备初始化）、`"backup"`（用户备份）、`"recovery"`（酒馆还原点）。 |
| `createdAt` | `string` | 是 | 创建时间，ISO-8601 UTC 格式（如 `"2026-12-06T05:50:00Z"`）。 |
| `source` | `object` | 是 | 来源设备与生成端信息：`deviceId`、`deviceName`、`platform`（`windows`/`android`/`macos`/`linux`）、`appVersion`。 |
| `tavern` | `object` | 是 | 酒馆元信息：`displayName`、`version`（如 `"1.19.1"`）、`sourceType`（`github`/`bundled`/`folder`/`bootstrap`）、`commit`（可选）。 |
| `contents` | `object` | 是 | 声明包含的子树与统计：`hasProgram`、`hasData`、`hasMeta`、`dependenciesIncluded`、`targetAbi`（可选）、`fileCount`、`uncompressedBytes`。 |
| `integrity` | `object` | 是 | 完整性摘要：`algorithm`（固定 `"sha256"`）、`checksumsFile`（固定 `"checksums.sha256"`）、`checksumsSha256`（校验表自身的 SHA-256）。 |
| `requiredCapabilities` | `string[]` | 否 | 解包端**必须支持**的能力标识列表；若解包端存在不认识的能力项，必须拒绝解包并提示升级应用。 |
| `extensions` | `object` | 否 | 可选扩展命名空间对象（见第 7 节），未知键必须被旧版安全忽略。 |

### 5.2 完整示例

```json
{
  "schemaVersion": 1,
  "packageId": "bb0c301c-7b3a-44a7-a52e-0f4f0ca0353d",
  "kind": "init",
  "createdAt": "2026-12-06T05:50:00Z",
  "source": {
    "deviceId": "pc-7e7294b2",
    "deviceName": "Shiraho-no-Laptop",
    "platform": "windows",
    "appVersion": "0.2.0"
  },
  "tavern": {
    "displayName": "SillyTavern",
    "version": "1.19.1",
    "sourceType": "github",
    "commit": "82b64a45c34facbc98ff4b9f33c067d3ccab6a17"
  },
  "contents": {
    "hasProgram": true,
    "hasData": true,
    "hasMeta": false,
    "dependenciesIncluded": false,
    "targetAbi": null,
    "fileCount": 1842,
    "uncompressedBytes": 606183424
  },
  "integrity": {
    "algorithm": "sha256",
    "checksumsFile": "checksums.sha256",
    "checksumsSha256": "a3feec14b1f729f9de691d8e247bb8b1c10114d097d7725520d729edb975c25b"
  },
  "requiredCapabilities": [],
  "extensions": {
    "stsync.recovery": {
      "reason": "before_source_switch",
      "previousSource": "bundled"
    }
  }
}
```

---

## 6. 校验表格式（`checksums.sha256`）与安全规则

- 每行一条记录，标准 `sha256sum` 格式（小写 64 位十六进制 + 两个空格 + 归档内相对路径，LF 换行）：

```text
e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  data/config.yaml
9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08  program/server.js
```

- **解包与校验强制规则**：
  1. 先校验 `STSYNC_PACKAGE_V1` 与 `stsync-package.json`，确认 `schemaVersion` 受支持且 `requiredCapabilities` 均已实现。
  2. 校验 `checksums.sha256` 自身摘要与 `integrity.checksumsSha256` 一致。
  3. 逐条目解压到隔离暂存目录，拒绝任何符号链接、`..` 路径穿越、绝对路径或超预算解压（防 Zip Bomb，上限由 `contents.uncompressedBytes` 与设备剩余空间共同约束）。
  4. 核对每个文件的 SHA-256 与 `checksums.sha256` 完全一致后，再执行原子目录切换。

---

## 7. 可拓展性设计

1. **非破坏性扩展（`extensions` 对象）**：
   - 新增可选元信息（例如压缩包备注、加密参数提示、角色卡统计、还原原因、多端同步基线版本等）一律放在 `extensions.<namespace>` 下（如 `extensions["stsync.syncBaseline"]`、`extensions["stsync.uiPreview"]`）。
   - 旧版客户端遇到不认识的 `extensions` 键或 `extensions/<namespace>/` 目录时，**静默跳过、不报错**。
2. **破坏性能力协商（`requiredCapabilities` 数组）**：
   - 若未来引入不兼容旧版的特性（例如 `zstd-payload`、`age-encrypted-data`、`delta-patch-v1`），写入方必须将其加入 `requiredCapabilities`。
   - 旧版客户端在读取清单阶段发现未知必需能力，直接给出明确升级提示，绝不半途解出损坏数据。
3. **协议版本演进（`schemaVersion`）**：
   - 仅当顶层字段语义发生不可兼容变更时递增 `schemaVersion`（同时更新 `STSYNC_PACKAGE_V1` 为 `STSYNC_PACKAGE_V2`）。
4. **与 UI 存储管理的天然衔接**：
   - 所有初始化包、导出备份、酒馆还原点统一存放在各自专属目录下；UI 只需读取每个归档头部 2 个条目（`STSYNC_PACKAGE_V1` + `stsync-package.json`），即可毫秒级列出全部可管理文件并展示来源、时间、版本与体积，用户可逐条查看详情、还原或删除，彻底消灭不可管理的孤儿文件。
