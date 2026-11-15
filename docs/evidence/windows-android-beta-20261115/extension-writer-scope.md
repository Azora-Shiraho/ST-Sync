# 实际扩展写入范围核对

本记录只依据安装扩展的只读源码。核对未读取原浏览器数据库、聊天或密钥。以下写入范围尚未接入候选 45，也未获得完整接续资格。

| 扩展 | 固定版本 | 已定位的写入入口 | 接续缺口 |
| --- | --- | --- | --- |
| JS-Slash-Runner | 4.11.3 | src/function/variables.ts、chat_message.ts 与 util/tavern.ts 写入聊天元数据、聊天和设置；character.ts 第 195 行、import_raw.ts 第 28、72 行调用角色和聊天接口 | 脚本执行、生成子任务及直接接口需要统一停止、排空和严格保存 |
| LittleWhiteBox | 3.1.7 | story-summary/data/config.js 第 463 行和 story-outline/story-outline.js 第 67–68 行写 localStorage；电子书模块使用 IndexedDB；scheduled-tasks 模块存在后台调度 | 浏览器全局存储的账号归属、后台任务及独立模块保存需要核验 |
| NoAss | 1.0.2 | index.js 写 extensionSettings.NoAss、powerUserSettings 和回复消息；通过核心设置、聊天保存入口持久化 | 生成事件所有权、临时提示词状态和最终保存需要接线 |
| shujuku | 1.2.9 | src/data/storage/tavern-storage.ts 第 207、216 行定义并打开配置库与 kv 存储；vector-index-temp-cache、vector-index-hot-cache 使用独立 IndexedDB；vector-index-st-files-storage.ts 第 458 行上传用户文件 | 配置、缓存、文件与内存回退需要整体排空，库名未体现账号范围 |
| st-memory-enhancement | 2.2.19 | scripts/runtime/separateTableUpdate.js、absoluteRefresh.js 写聊天；editor 下多个 USER.saveChat 调用未等待完成 | 表格编辑、后台更新与实际保存事务需要统一等待 |
| ST-Prompt-Template | 1.17.9 | src/function/variables.ts 第 696 行等待 saveChatConditional；modules/ui.ts 第 80 行调度设置保存；code-editor.ts 第 827、908 行读写 st_monaco_editor_settings | 模板执行、变量保存和全局编辑器配置需要覆盖 |

路径相对于对应扩展目录。st-chatu8 配置媒体库的独立工作见 [配置媒体存储隔离验证](chatu8-config-storage.md)；该局部结果不覆盖其完整功能或其他扩展。

## NoAss 的固定写入链

全局安装和用户覆盖安装的 NoAss index.js 摘要相同：d0b97af9868f9457cf4403bcfea2c6a56dbb4c3e3e419142c3cee40abb9bd453。此固定文件未发现独立 fetch、IndexedDB、localStorage 或定时器入口。

GENERATION_AFTER_COMMANDS 回调位于第 1370 行，会临时修改 user_prompt_bias，并记录设置备份。restoreUserPromptBias 位于第 352 行，恢复备份并调度设置保存。changePromptsState 位于第 1350 行，修改当前角色的提示词启用状态。MESSAGE_RECEIVED 回调位于第 1740 行，对回复正文进行裁剪，三处聊天保存位于第 1758、1772、1787 行。

接线边界为这些固定生成回调及受管设置写入：回调须进入现有生成所有权，设置保存须进入现有调度器。冻结需要停止新的扩展回调，等待已执行的回复处理和严格聊天保存，核对临时提示词状态后完成最终设置保存。

NoAss 的主要生成逻辑受 isChatCompletion 条件约束。当前 Generic Textgen 场景不能证明这些路径可用；正向验收需要实际 Chat Completion 场景。目前仅完成源码定位，尚未实现或验证 NoAss 写者冻结。

## 账号与数据保护

已有源级共享浏览器库或 localStorage 键不能直接归属当前登录账号。扩展运行身份、账号范围和所有实际写入者确认前，完整接续保持拒绝。目录与文件保真、浏览器存储迁移及运行状态恢复分别验收。
