# 候选33恢复回执验证

候选33包含33份补丁、75个输出文件，固定上游提交为06bde939fb1e9c4c8d8641d810f0a916b5bce127。基线摘要为c553d796572b970ce511550086f20cb69a210c28cd5cb56220f5bece8d86e02d。正式完整接续开关保持关闭。

Windows恢复确认通过可写文件句柄刷新回执数据和元数据。Node的Windows文件刷新经libuv调用FlushFileBuffers；POSIX平台额外刷新父目录。文件创建、写入、刷新或关闭失败时，本次恢复停止发放状态并返回失败。重新启动仅接受内容完全匹配且重新刷新成功的回执，部分回执保持拒绝。

实现依据为微软[文件缓存说明](https://learn.microsoft.com/en-us/windows/win32/fileio/file-caching)与[libuv Windows文件实现](https://github.com/libuv/libuv/blob/v1.x/src/win/fs.c)。Windows目录刷新在本机返回EPERM，候选使用明确的平台持久化流程。

本机Windows使用交付组合Node 24.22.1执行15项定向检查全部通过。覆盖实际临时文件的恢复确认、重启后回执核验、写入部分内容失败、文件刷新失败、失败后拒绝再次发放状态，以及既有认证和控制会话检查。认证页面使用测试对象，结果不代表真实浏览器、VSS或双端接续通过。

完整准备器从固定上游输入应用全部33份补丁，75个输出摘要核验通过；16项资产准备与保护检查全部通过。Android准备器、运行时加载器及Gradle校验使用相同固定基线摘要。实际APK构建、安装和双端验收另行记录。
