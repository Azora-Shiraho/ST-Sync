package stsync.android

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.util.Base64

/** Read-only discovery for the optional Termux command host. */
object TermuxHost {
    const val PACKAGE_NAME = "com.termux"
    const val RUN_COMMAND_PERMISSION = "com.termux.permission.RUN_COMMAND"
    const val RUN_COMMAND_ACTION = "com.termux.RUN_COMMAND"
    private const val RUN_COMMAND_SERVICE = "com.termux.app.RunCommandService"
    const val HOME = "/data/data/com.termux/files/home"
    const val PREFIX = "/data/data/com.termux/files/usr"
    const val QA_HOME = "$HOME/.stsync-qa/termux-测试"
    const val PROXY_PORT = 38572

    data class Status(
        val installed: Boolean,
        val serviceAvailable: Boolean,
        val commandPermissionGranted: Boolean,
        val versionName: String?,
        val title: String,
        val description: String,
    ) {
        val canRequestAuthorization: Boolean
            get() = installed && serviceAvailable && !commandPermissionGranted
    }

    @Suppress("DEPRECATION")
    fun inspect(context: Context): Status {
        val packageManager = context.packageManager
        val packageInfo = try {
            packageManager.getPackageInfo(PACKAGE_NAME, 0)
        } catch (_: PackageManager.NameNotFoundException) {
            return Status(
                installed = false,
                serviceAvailable = false,
                commandPermissionGranted = false,
                versionName = null,
                title = "未检测到 Termux",
                description = "可继续使用内置运行；选择 Termux 时再检查安装状态。",
            )
        }

        val serviceIntent = Intent(RUN_COMMAND_ACTION).setComponent(
            ComponentName(PACKAGE_NAME, RUN_COMMAND_SERVICE),
        )
        val serviceAvailable = packageManager.resolveService(
            serviceIntent,
            PackageManager.MATCH_DEFAULT_ONLY,
        ) != null
        val permissionGranted = context.checkSelfPermission(RUN_COMMAND_PERMISSION) ==
            PackageManager.PERMISSION_GRANTED
        val version = packageInfo.versionName

        return when {
            !serviceAvailable -> Status(
                installed = true,
                serviceAvailable = false,
                commandPermissionGranted = permissionGranted,
                versionName = version,
                title = "未发现受支持的命令入口",
                description = "Termux 已安装；当前版本没有可用的外部命令服务。",
            )
            !permissionGranted -> Status(
                installed = true,
                serviceAvailable = true,
                commandPermissionGranted = false,
                versionName = version,
                title = "需要命令授权",
                description = "已发现 Termux 命令服务。请在系统应用信息中允许 ST-Sync 调用 Termux。",
            )
            else -> Status(
                installed = true,
                serviceAvailable = true,
                commandPermissionGranted = true,
                versionName = version,
                title = "命令入口已授权",
                description = "可连接本机服务并检查酒馆状态。",
            )
        }
    }

    enum class Probe { PREPARE_PATH, RECEIPT, NONZERO, MISSING_EXECUTABLE, BOUNDED_TIMEOUT, NODE_VERSION, GIT_VERSION, NPM_VERSION, PROXY_LOG, PROXY_PERMISSIONS }

    fun commandIntent(requestId: String, probe: Probe): Intent =
        Intent(RUN_COMMAND_ACTION).setComponent(ComponentName(PACKAGE_NAME, RUN_COMMAND_SERVICE)).apply {
            val (path, args) = when (probe) {
                Probe.PREPARE_PATH -> "$PREFIX/bin/mkdir" to arrayOf("-p", QA_HOME)
                Probe.RECEIPT -> "$PREFIX/bin/printf" to arrayOf("%s\\n", "ST-Sync 中文参数回执 · $requestId")
                Probe.NONZERO -> "$PREFIX/bin/false" to emptyArray()
                Probe.MISSING_EXECUTABLE -> "$PREFIX/bin/stsync-qa-command-does-not-exist" to emptyArray()
                Probe.BOUNDED_TIMEOUT -> "$PREFIX/bin/timeout" to arrayOf("3", "$PREFIX/bin/sleep", "30")
                Probe.NODE_VERSION -> "$PREFIX/bin/node" to arrayOf("--version")
                Probe.GIT_VERSION -> "$PREFIX/bin/git" to arrayOf("--version")
                Probe.NPM_VERSION -> "$PREFIX/bin/npm" to arrayOf("--version")
                Probe.PROXY_LOG -> "$PREFIX/bin/node" to arrayOf(
                    "-e",
                    "const f=require('node:fs'),p=process.argv[1]+'/proxy.log';process.stdout.write(f.existsSync(p)?f.readFileSync(p,'utf8').slice(-8192):'代理日志尚不存在')",
                    proxyRoot,
                )
                Probe.PROXY_PERMISSIONS -> "$PREFIX/bin/node" to arrayOf(
                    "-e",
                    "const f=require('node:fs'),p=process.argv[1],o={};for(const n of ['.','auth.token','termux-proxy.js','proxy.log'])o[n]=(f.statSync(n==='.'?p:p+'/'+n).mode&0o777);process.stdout.write(JSON.stringify(o))",
                    proxyRoot,
                )
            }
            putExtra("com.termux.RUN_COMMAND_PATH", path)
            putExtra("com.termux.RUN_COMMAND_ARGUMENTS", args)
            putExtra("com.termux.RUN_COMMAND_WORKDIR", if (probe in setOf(Probe.RECEIPT, Probe.NODE_VERSION, Probe.GIT_VERSION, Probe.NPM_VERSION)) QA_HOME else HOME)
            putExtra("com.termux.RUN_COMMAND_BACKGROUND", true)
            putExtra("com.termux.RUN_COMMAND_COMMAND_LABEL", "ST-Sync 命令验证")
            putExtra("com.termux.RUN_COMMAND_COMMAND_DESCRIPTION", "执行固定的只读环境检查，不读取或修改用户文件。")
        }

    private val proxyRoot: String
        get() = if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa")) "$QA_HOME/proxy-v2" else "$HOME/.stsync/proxy-v2"

    fun proxyBootstrapIntent(source: String, port: Int, tokenReceiverPort: Int): Intent {
        val root = proxyRoot
        val encodedSource = Base64.encodeToString(source.toByteArray(Charsets.UTF_8), Base64.NO_WRAP)
        val bootstrap = """
            const fs=require('node:fs'),path=require('node:path'),cp=require('node:child_process'),net=require('node:net'),http=require('node:http'),crypto=require('node:crypto');
            const source=Buffer.from(process.argv[1],'base64').toString('utf8'),root=process.argv[2],port=Number(process.argv[3]),prefix=process.argv[4],receiverPort=Number(process.argv[5]);
            fs.mkdirSync(root,{recursive:true,mode:0o700});
            const auth=path.join(root,'auth.token');
            const token=fs.existsSync(auth)?fs.readFileSync(auth,'utf8').trim():crypto.randomBytes(32).toString('base64url');
            fs.writeFileSync(auth,token+'\n',{mode:0o600});fs.chmodSync(auth,0o600);
            fs.writeFileSync(path.join(root,'termux-proxy.js'),source,{mode:0o600});fs.chmodSync(path.join(root,'termux-proxy.js'),0o600);
            fs.closeSync(fs.openSync(path.join(root,'proxy.log'),'a',0o600));fs.chmodSync(path.join(root,'proxy.log'),0o600);
            function handoff(){const socket=net.createConnection({host:'127.0.0.1',port:receiverPort},()=>socket.end(token+'\n'));socket.on('error',()=>{console.error('credential handoff failed');process.exitCode=1})}
            function health(){return new Promise(resolve=>{let body='';const req=http.get({host:'127.0.0.1',port,path:'/v1/health',headers:{authorization:'Bearer '+token}},res=>{res.setEncoding('utf8');res.on('data',x=>body+=x);res.on('end',()=>{try{resolve(res.statusCode===200?JSON.parse(body):null)}catch(_){resolve(null)}})});req.setTimeout(700,()=>req.destroy());req.on('error',()=>resolve(null))})}
            function compatible(){return new Promise(resolve=>{let body='';const req=http.get({host:'127.0.0.1',port,path:'/v1/capabilities',headers:{authorization:'Bearer '+token}},res=>{res.setEncoding('utf8');res.on('data',x=>body+=x);res.on('end',()=>{try{const value=JSON.parse(body),ops=value.operations||[];resolve(res.statusCode===200&&['characters.preview','characters.deploy','characters.recover','tavern.rotate-port'].every(x=>ops.includes(x)))}catch(_){resolve(false)}})});req.setTimeout(700,()=>req.destroy());req.on('error',()=>resolve(false))})}
            function shutdown(){return new Promise(resolve=>{const req=http.request({host:'127.0.0.1',port,path:'/v1/shutdown',method:'POST',headers:{authorization:'Bearer '+token}},res=>{res.resume();res.on('end',()=>resolve(res.statusCode===202))});req.setTimeout(700,()=>req.destroy());req.on('error',()=>resolve(false));req.end()})}
            const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms));
            async function stopPrior(){if(!await shutdown())throw new Error('已有代理版本无法通过认证停止。');let stopped=false;for(let i=0;i<30;i++){await wait(100);if(!await health()){stopped=true;break}}if(!stopped)throw new Error('旧代理未在期限内停止。')}
            (async()=>{const prior=await health();if(prior&&prior.protocol===2&&await compatible()){handoff();return}if(prior)await stopPrior();const child=cp.spawn(process.execPath,[path.join(root,'termux-proxy.js')],{cwd:root,detached:true,stdio:'ignore',env:{...process.env,STSYNC_PROXY_PORT:String(port),HOME:process.env.HOME||'',PREFIX:prefix}});child.unref();handoff()})().catch(error=>{console.error('proxy bootstrap failed: '+error.message);process.exitCode=1});
        """.trimIndent()
        return Intent(RUN_COMMAND_ACTION).setComponent(ComponentName(PACKAGE_NAME, RUN_COMMAND_SERVICE)).apply {
            putExtra("com.termux.RUN_COMMAND_PATH", "$PREFIX/bin/node")
            putExtra("com.termux.RUN_COMMAND_ARGUMENTS", arrayOf("-e", bootstrap, encodedSource, root, port.toString(), PREFIX, tokenReceiverPort.toString()))
            putExtra("com.termux.RUN_COMMAND_WORKDIR", QA_HOME)
            putExtra("com.termux.RUN_COMMAND_BACKGROUND", true)
            putExtra("com.termux.RUN_COMMAND_COMMAND_LABEL", "ST-Sync 本机代理")
            putExtra("com.termux.RUN_COMMAND_COMMAND_DESCRIPTION", "在 Termux 专用目录启动经过认证的本机代理。")
        }
    }
}
