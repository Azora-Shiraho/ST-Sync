# 浏览器状态进入私有完整树

原生控制器在同一已认证host/job/原始deadline内，以最多16384字节逐块读取最多8MiB浏览器sidecar，复核顺序、整体摘要、instance/job/user/page绑定及内部payload摘要。旧host缺该协议时拒绝，不静默退为磁盘-only。

持有对象只返回已绑定的内存字节；helper完整树验证及实际子进程退出成功后，追加到私有索引的stsync-browser-state.sidecar.json，计入既有文件/总大小/条目限制与index摘要。原目录同名路径拒绝，不写用户原目录，不覆盖旧副本。

Linux production严格语法检查通过（runner、hold、private builder）；未实机、未Windows构建。host导出/恢复模块、接收端独立认证metadata与实际恢复在并行实现，本提交不证明浏览器跨端恢复完成，不授予来源发布权限。
