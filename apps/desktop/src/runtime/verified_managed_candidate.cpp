#include "runtime/verified_managed_candidate.hpp"
#include "runtime/managed_program_guard.hpp"
#include <algorithm>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QStandardPaths>
namespace stsync::desktop {
namespace {
QByteArray gitHash(const QByteArray& type,const QByteArray& bytes) {
    return QCryptographicHash::hash(type+' '+QByteArray::number(bytes.size())+'\0'+bytes,QCryptographicHash::Sha1).toHex();
}
bool safe(const QString& path) {
    if(path.isEmpty() || path.startsWith('/') || path.contains('\\') || path.contains(':'))return false;
    for(const auto& p:path.split('/'))if(p.isEmpty()||p=="."||p=="..")return false;
    return true;
}
// Only a build-embedded archive-derived closure can qualify dependencies.
// Failure leaves the receipt source-only; no runtime marker can upgrade it.
QString verifiedDependencies(const QString& root,const std::function<bool()>& cancelled,
    const std::shared_ptr<ManagedProgramGuard>& guard,
    const std::function<void(const QString&,quint64,const QByteArray&)>& record,
    QSet<QString>& acceptedDirectories) {
    QFile resource(":/stsync/managed-candidate/npm-closure.json");
    if(!resource.open(QIODevice::ReadOnly)||resource.size()>64*1024*1024)return {};
    const auto raw=resource.readAll();const auto manifest=QJsonDocument::fromJson(raw).object();
    if(manifest["schema"]!=1||manifest["policy"]!="all-lock-packages-no-lifecycle-v1")return {};
    QFile lock(root+"/package-lock.json");
    if(!lock.open(QIODevice::ReadOnly))return {};
    QCryptographicHash lockHash(QCryptographicHash::Sha256);
    if(!lockHash.addData(&lock)||QString::fromLatin1(lockHash.result().toHex())!=manifest["lockSha256"].toString())return {};
    QMap<QString,QJsonObject> expected;QSet<QString> directories,folded;
    const auto files=manifest["files"].toArray();
    if(files.isEmpty()||files.size()>400000)return {};
    for(const auto& value:files) {
        if(cancelled&&cancelled())return {};
        const auto item=value.toObject();const auto path=item["path"].toString();
        if(!safe(path)||!path.startsWith("node_modules/")||expected.contains(path)||
           folded.contains(path.toCaseFolded())||item["sha256"].toString().size()!=64)return {};
        expected.insert(path,item);folded.insert(path.toCaseFolded());
        auto parent=path.left(path.lastIndexOf('/'));
        while(!parent.isEmpty()) {
            directories.insert(parent);const auto slash=parent.lastIndexOf('/');
            parent=slash<0?QString():parent.left(slash);
        }
    }
    const auto modules=root+"/node_modules";
    if(!QFileInfo(modules).isDir()||QFileInfo(modules).isSymLink()||QFileInfo(modules).canonicalFilePath()!=modules)return {};
    QStringList pending{modules};QSet<QString> seen;
    acceptedDirectories.insert("node_modules");
    while(!pending.isEmpty()) {
        QDirIterator walk(pending.takeLast(),QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot);
        while(walk.hasNext()) {
            if(cancelled&&cancelled())return {};
            const auto full=walk.next();const auto info=walk.fileInfo();
            const auto relative=QDir(root).relativeFilePath(full);
            if(info.isSymLink()||info.canonicalFilePath()!=full)return {};
            if(info.isDir()) {
                if(!directories.contains(relative))return {};
                acceptedDirectories.insert(relative);
                pending.append(full);continue;
            }
            if(!info.isFile()||!expected.contains(relative)||seen.contains(relative))return {};
            const auto item=expected.value(relative);
            if(info.size()!=item["bytes"].toInteger(-1))return {};
            if(guard&&!guard->protect_file(relative,nullptr))return {};
            QFile file(full);QCryptographicHash hash(QCryptographicHash::Sha256);
            if(!file.open(QIODevice::ReadOnly)||!hash.addData(&file)||
               QString::fromLatin1(hash.result().toHex())!=item["sha256"].toString())return {};
            record(relative,static_cast<quint64>(info.size()),hash.result().toHex());
            seen.insert(relative);
        }
    }
    if(seen.size()!=expected.size())return {};
    return QStringLiteral("sha256:")+QString::fromLatin1(QCryptographicHash::hash(raw,QCryptographicHash::Sha256).toHex());
}

}
QString canonical_managed_source_root(const QString& path) {
    const QFileInfo info(path);
    return info.isDir() && !info.isSymLink() ? info.canonicalFilePath() : QString{};
}
std::shared_ptr<const VerifiedManagedCandidate> VerifiedManagedCandidate::verify(
    const QString& root,const QString& instance,const QString& profile,const QString& entry,QString* error,
    const std::function<bool()>& cancelled,std::shared_ptr<ManagedProgramGuard> guard) {
    const auto fail=[&](const QString& why)->std::shared_ptr<const VerifiedManagedCandidate>{
        if(error)*error=why;
        return {};
    };
    if(cancelled&&cancelled())return fail(QStringLiteral("候选核验已取消。"));
    auto receipt=std::shared_ptr<VerifiedManagedCandidate>(new VerifiedManagedCandidate);
    if(instance.isEmpty()||profile.isEmpty()||entry!="server.js"||
       QFileInfo(root).canonicalFilePath()!=root||QFileInfo(root).isSymLink())
        return fail(QStringLiteral("受管候选的实例身份、根目录或入口无效。"));
    QFile manifest(":/stsync/managed-candidate/baseline.json");
    if(!manifest.open(QIODevice::ReadOnly))return fail(QStringLiteral("安装包缺少受信候选声明。"));
    const auto raw=manifest.readAll();const auto declaration=QJsonDocument::fromJson(raw).object();
    const auto commit=declaration["commit"].toString().toLatin1();
    if(declaration["schema"]!=2||commit.size()!=40||declaration["files"].toArray().isEmpty())
        return fail(QStringLiteral("受信候选声明不完整。"));
    const auto gitdir=root+"/.git";
    if(!QFileInfo(gitdir).isDir()||QFileInfo(gitdir).isSymLink()||QFileInfo(gitdir).canonicalFilePath()!=gitdir)
        return fail(QStringLiteral("需要独立的固定基线 checkout，不能凭标记文件启用受管模式。"));
    const auto git=QStandardPaths::findExecutable("git");
    if(git.isEmpty())return fail(QStringLiteral("未找到用于核验固定基线的 Git。"));
    auto env=QProcessEnvironment::systemEnvironment();
    for(const auto& key:env.keys())if(key.startsWith("GIT_"))env.remove(key);
    env.insert("GIT_CONFIG_NOSYSTEM","1");
#ifdef _WIN32
    env.insert("GIT_CONFIG_GLOBAL","NUL");
#else
    env.insert("GIT_CONFIG_GLOBAL","/dev/null");
#endif
    env.insert("GIT_NO_LAZY_FETCH","1");env.insert("GIT_NO_REPLACE_OBJECTS","1");env.insert("GIT_TERMINAL_PROMPT","0");
    auto run=[&](const QStringList& args,QByteArray& out) {
        if(cancelled&&cancelled())return false;
        QProcess process;process.setProcessEnvironment(env);process.setWorkingDirectory(root);
        process.start(git,QStringList{"--no-replace-objects","-c","core.fsmonitor=false","-c","core.hooksPath=",
            "-c","core.pager=cat","-c","protocol.allow=never","--git-dir="+gitdir}+args);
        if(!process.waitForStarted(5000)||!process.waitForFinished(30000)){process.kill();process.waitForFinished();return false;}
        out=process.readAllStandardOutput();
        return process.exitStatus()==QProcess::NormalExit && process.exitCode()==0 && out.size()<=64*1024*1024;
    };
    QByteArray commitBytes,listing;
    if(!run({"cat-file","commit",QString::fromLatin1(commit)},commitBytes)||gitHash("commit",commitBytes)!=commit||
       !commitBytes.startsWith("tree ")||!run({"ls-tree","-r","-t","-z","--full-tree",QString::fromLatin1(commit)},listing))
        return fail(QStringLiteral("固定 Git commit 对象或完整程序树无法验证。"));
    const auto rootHash=commitBytes.mid(5,40);
    struct Item {QByteArray mode,hash;bool tree;};
    QMap<QString,Item> items;QMap<QString,QByteArray> treeBytes;QSet<QString> folded;
    for(const auto& row:listing.split('\0')) {
        if(cancelled&&cancelled())return fail(QStringLiteral("候选核验已取消。"));
        if(row.isEmpty())continue;
        const auto tab=row.indexOf('\t');const auto fields=row.left(tab).split(' ');
        const auto path=QString::fromUtf8(row.mid(tab+1));
        if(tab<0||fields.size()!=3||!safe(path)||path.toUtf8()!=row.mid(tab+1)||folded.contains(path.toCaseFolded())||
           (fields[0]!="040000"&&fields[0]!="100644"&&fields[0]!="100755")||fields[2].size()!=40)
            return fail(QStringLiteral("固定程序树含链接、子模块或不安全路径。"));
        folded.insert(path.toCaseFolded());
        const bool tree=fields[0]=="040000";
        if((tree&&fields[1]!="tree")||(!tree&&fields[1]!="blob"))return fail(QStringLiteral("Git 树对象类型不匹配。"));
        items.insert(path,{fields[0],fields[2],tree});
        const auto slash=path.lastIndexOf('/');const auto parent=slash<0?QString():path.left(slash);
        treeBytes[parent]+=(tree?QByteArray("40000"):fields[0])+' '+path.mid(slash+1).toUtf8()+'\0'+QByteArray::fromHex(fields[2]);
    }
    if(gitHash("tree",treeBytes.value(QString()))!=rootHash)return fail(QStringLiteral("根程序树摘要不匹配。"));
    for(auto it=items.cbegin();it!=items.cend();++it)
        if(it->tree&&gitHash("tree",treeBytes.value(it.key()))!=it->hash)
            return fail(QStringLiteral("子程序树摘要不匹配。"));
    QMap<QString,QByteArray> patched;
    for(const auto& value:declaration["files"].toArray()) {
        const auto item=value.toObject();const auto path=item["path"].toString();
        const auto hash=item["output_sha256"].toString().toLatin1();
        if(!safe(path)||hash.size()!=64||patched.contains(path))return fail(QStringLiteral("候选覆盖清单无效。"));
        if(!item["input_sha256"].isNull()&&(!items.contains(path)||items[path].tree))
            return fail(QStringLiteral("候选输入不属于固定基线。"));
        if(!item["input_git_blob"].isNull() && item["input_git_blob"].toString().toLatin1()!=items[path].hash)
            return fail(QStringLiteral("候选输入对象与固定程序树不匹配。"));
        patched.insert(path,hash);
    }
    // No arbitrary plugin/extra executable exceptions. Only runtime data and
    // dependencies are separate contracts, and confer no writer qualification.
    QSet<QString> actual;
    QStringList pending{root};
    while(!pending.isEmpty()) {
      QDirIterator walk(pending.takeLast(),QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden);
      while(walk.hasNext()) {
        if(cancelled&&cancelled())return fail(QStringLiteral("候选核验已取消。"));
        const auto full=walk.next();const auto relative=QDir(root).relativeFilePath(full);
        const auto first=relative.section('/',0,0);
        if(first==".git"||first=="data"||first=="node_modules")continue;
        const auto info=walk.fileInfo();
        if(info.isSymLink()||info.canonicalFilePath()!=full)return fail(QStringLiteral("候选程序含链接或路径重定向。"));
        if(info.isDir()) {
            if(!items.contains(relative)&&!std::any_of(patched.keyBegin(),patched.keyEnd(),
                [&](const QString& p){return p.startsWith(relative+'/');}))
                return fail(QStringLiteral("候选程序含未验证目录：")+relative);
            receipt->m_directories.insert(relative);
            pending.append(full);continue;
        }
#if defined(STSYNC_ISOLATED_CONTINUITY_CANDIDATE)
        // This inert marker is read by the pinned authorization module. It
        // confers no authority and never replaces the complete source checks.
        if(relative==QStringLiteral("OFFLINE_FIXTURE_ONLY.json")) {
            if(guard&&!guard->protect_file(relative,error))return {};
            QFile marker(full);
            if(!info.isFile()||info.size()>1024||!marker.open(QIODevice::ReadOnly))
                return fail(QStringLiteral("隔离候选资格标记无法读取。"));
            const auto markerBytes=marker.readAll();
            const auto object=QJsonDocument::fromJson(markerBytes).object();
            if(object.size()!=4||object["upstream_commit"]!=QString::fromLatin1(commit)||
               object["production_enabled"]!=QJsonValue(false)||object["partial_tree"]!=QJsonValue(true)||
               object["full_application_consistency"]!=QJsonValue(false))
                return fail(QStringLiteral("隔离候选资格标记与固定声明不符。"));
            receipt->m_files.insert(relative,{static_cast<quint64>(markerBytes.size()),QCryptographicHash::hash(markerBytes,QCryptographicHash::Sha256).toHex()});
            actual.insert(relative);continue;
        }
#endif
        const bool defaultConfig=relative=="config.yaml" && items.contains("default/config.yaml");
        if(!info.isFile()||(!items.contains(relative)&&!patched.contains(relative)&&!defaultConfig))
            return fail(QStringLiteral("候选程序含未验证文件：")+relative);
        if(guard&&!guard->protect_file(relative,error))return {};
        QFile file(full);if(!file.open(QIODevice::ReadOnly))return fail(QStringLiteral("候选程序文件无法读取。"));
        QCryptographicHash hash(patched.contains(relative)?QCryptographicHash::Sha256:QCryptographicHash::Sha1);
        if(!patched.contains(relative))hash.addData("blob "+QByteArray::number(file.size())+'\0');
        QCryptographicHash content(QCryptographicHash::Sha256);
        while(!file.atEnd()) {
            if(cancelled&&cancelled())return fail(QStringLiteral("候选核验已取消。"));
            const auto bytes=file.read(256*1024);
            if(bytes.isEmpty())return fail(QStringLiteral("候选程序文件读取失败。"));
            hash.addData(bytes);content.addData(bytes);
        }
        const auto expected=patched.contains(relative)?patched[relative]:items[defaultConfig?QStringLiteral("default/config.yaml"):relative].hash;
        if(hash.result().toHex()!=expected)return fail(QStringLiteral("候选程序内容与固定声明不符：")+relative);
        receipt->m_files.insert(relative,{static_cast<quint64>(file.size()),content.result().toHex()});
        actual.insert(relative);
      }
    }
    for(auto it=items.cbegin();it!=items.cend();++it) {
        // The pinned empty placeholder belongs to mutable runtime data, which
        // is deliberately excluded from the program inventory above. Keep its
        // original tree identity checked without requiring a runtime copy.
        if(it.key()==QStringLiteral("data/.gitkeep")&&it->mode=="100644"&&
           it->hash==gitHash("blob",QByteArray())&&!patched.contains(it.key()))continue;
        if(!it->tree&&!actual.contains(it.key()))
            return fail(QStringLiteral("候选缺少固定基线程序文件：")+it.key());
    }
    for(auto it=patched.cbegin();it!=patched.cend();++it)if(!actual.contains(it.key()))
        return fail(QStringLiteral("候选缺少补丁输出：")+it.key());
    receipt->m_root=root;receipt->m_instance=instance;receipt->m_profile=profile;
    receipt->m_upstream=QString::fromLatin1(commit);
    receipt->m_baseline="sha256:"+QString::fromLatin1(QCryptographicHash::hash(raw,QCryptographicHash::Sha256).toHex());
    receipt->m_dependencyClosure=verifiedDependencies(root,cancelled,guard,
        [&](const QString& name,quint64 size,const QByteArray& hash){receipt->m_files.insert(name,{size,hash});},receipt->m_directories);
    if(cancelled&&cancelled())return fail(QStringLiteral("候选核验已取消。"));
    if(guard&&!guard->current())return fail(QStringLiteral("程序保护期间来源文件发生变化。"));
    receipt->m_guard=std::move(guard);
    return receipt;
}
bool VerifiedManagedCandidate::matches_current(const QString& root,const QString& instance,
        const QString& profile,const QString& entry,QString* error) const {
    if(root!=m_root||instance!=m_instance||profile!=m_profile) {
        if(error)*error=QStringLiteral("受管来源回执与当前实例不匹配。");
        return false;
    }
    const auto current=verify(root,instance,profile,entry,error);
    return current && current->baselineSha256()==m_baseline && current->upstream()==m_upstream && current->dependencyClosureSha256()==m_dependencyClosure;
}

std::shared_ptr<const VerifiedManagedCandidate> VerifiedManagedCandidate::prepare_capture(
    QString* error,const std::function<bool()>& cancelled) const {
    auto guard=ManagedProgramGuard::create(m_root,error);
    if(!guard)return {};
    auto current=verify(m_root,m_instance,m_profile,"server.js",error,cancelled,std::move(guard));
    if(!current||!current->dependenciesQualified()||current->m_baseline!=m_baseline||
       current->m_upstream!=m_upstream||current->m_dependencyClosure!=m_dependencyClosure) {
        if(error&&error->isEmpty())*error=QStringLiteral("捕获前完整程序或运行依赖核验失败。");
        return {};
    }
    return current;
}
bool VerifiedManagedCandidate::capture_current(const QString& root,const QString& instance,const QString& profile) const {
    return root==m_root&&instance==m_instance&&profile==m_profile&&m_guard&&m_guard->current()&&dependenciesQualified();
}
std::shared_ptr<ManagedSnapshotVerifier> VerifiedManagedCandidate::snapshot_verifier() const {
    if(!capture_current(m_root,m_instance,m_profile))return {};
    auto result=std::make_shared<ManagedSnapshotVerifier>();
    result->m_files=m_files;result->m_directories=m_directories;
    return result;
}
namespace {
bool mutable_snapshot_path(const QString& path) {
    const auto first=path.section('/',0,0);
    return first=="data"||first==".git";
}
}
bool ManagedSnapshotVerifier::directory(const QString& path) {
    if(m_failed||!safe(path))return m_failed=true,false;
    if(mutable_snapshot_path(path))return true;
    if(!m_directories.contains(path)||m_seen_directories.contains(path))return m_failed=true,false;
    m_seen_directories.insert(path);return true;
}
bool ManagedSnapshotVerifier::file(const QString& path,quint64 bytes,const QByteArray& sha256) {
    if(m_failed||!safe(path))return m_failed=true,false;
    if(mutable_snapshot_path(path))return true;
    const auto item=m_files.constFind(path);
    if(item==m_files.cend()||m_seen_files.contains(path)||item->bytes!=bytes||item->sha256!=sha256)
        return m_failed=true,false;
    m_seen_files.insert(path);return true;
}
bool ManagedSnapshotVerifier::finish() {
    if(m_failed||m_seen_files.size()!=m_files.size()||m_seen_directories!=m_directories)return m_failed=true,false;
    return true;
}

}
