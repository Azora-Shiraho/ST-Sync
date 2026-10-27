# 首批插件固定资料样本

| 组件 | 固定版本 | 固定样本 | 本样本核对范围 |
| --- | --- | --- | --- |
| JS-Slash-Runner | 4.11.3 | `card.png`、`settings-*` | 角色卡扩展字段与设置原始字段保留 |
| 记忆增强表格 | 2.2.19 | `chat.jsonl` | 聊天元数据、消息附加字段与未知字段保真 |
| LittleWhiteBox | 3.1.7 | `user-file.json` | Android `user/files` 独立文件写入 |
| shujuku | 1.2.9 | `user-file.json` | 独立文件保留；数据库及向量数据待专项 |
| ST-Prompt-Template | 1.17.9 | `settings-*`、`chat.jsonl` | 设置与聊天附属资料的文件保真 |
| NoAss | 1.0.2 | `settings-*` | 设置扩展字段与设备凭据保护 |

文件是仓库维护的固定不透明资料样本，用于检验通用文件与字段保真。它们不代表这些插件版本的实机导出，也不验证插件加载、数据库、浏览器状态或业务迁移。
