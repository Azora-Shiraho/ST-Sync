# 首次创建默认账号的初始化排序修复

## 已验证原因

全新合成空目录、固定 node-persist、真实 initUserStorage 函数在同一 JavaScript realm 执行时，旧代码在 initialize 入口状态为 instance=true、ttl=false、expiredInterval=0、processingWriteQueue=true、queueKeys=0，于原第70行拒绝。node-persist 在 writeItem.resolve 后才经过 Promise.all/finally 清理活动队列标志。旧的跨 vm realm 测试增加了 Promise 调度层，掩盖该问题。

## 修复

仅在首次创建默认账号的 setItem 成功后等待一个 setImmediate 事件循环轮次，让已完成写入的 Promise 清理结束，再原样执行授权宿主初始化。未删除队列、未修改 node-persist、未放宽初始化断言、没有重试启动或新增用户步骤。

## 定向结果

- 修复前，同 realm 空库首次启动稳定复现 pinned-authorization-denied。
- 修复后，单用户定向测试 8/8 通过，包括全新空库创建默认账号、实际持久化读回、队列空闲、默认身份文档绑定及注销失效。
- prepare_candidate 从固定只读上游完整应用补丁并核对全部文件摘要成功。
- 仍为48个补丁、79个输出；Android三处固定 baseline 已同步为 `6148a967138fd9fbd24c9bba936ccc4655df413f174e5465530b1e2d5d5d9033`。
- 本提交没有编译应用、没有上传二进制、没有读写真实用户资料；双端重新构建和真实端到端由整合线程执行。
