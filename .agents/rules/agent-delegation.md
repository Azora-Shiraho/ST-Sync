# ST-Sync 多代理协作分工

1. **职责边界**
   - **前端与用户界面**（Desktop Qt 页面/组件/主题、Android Compose 页面/组件/主题）：全部由 Gemini（主代理与 Gemini 子智能体）负责设计、重构与实现。
   - **后端、协议、打包与性能**：可委派给 `subagent_codex` 处理。
2. **并行与防超时约定**
   - 委派 `subagent_codex` 写代码时，单次任务限定在窄范围文件内、不在 Codex 内部跑耗时的全量 Gradle/CMake 构建（由主代理异步执行），并确保与主代理修改的文件完全互斥。
