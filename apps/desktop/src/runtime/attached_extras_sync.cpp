#include "runtime/attached_extras_sync.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSet>
#include <QUuid>

#include "runtime/native_session.hpp"

namespace stsync::desktop {
namespace {

constexpr qint64 kChunkBytes = 96 * 1024;

QString text_utf8(const std::string& s) {
    return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size()));
}

QString sha256_file(const QString& absPath) {
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buf[65536];
    while (true) {
        const qint64 n = f.read(buf, sizeof(buf));
        if (n <= 0) break;
        hash.addData(QByteArrayView(buf, n));
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool is_safe_extra_relative(const QString& rel) {
    if (rel.isEmpty() || rel.size() > 1024 || QDir::isAbsolutePath(rel) || rel.contains(QLatin1Char(':'))) {
        return false;
    }
    const QString norm = QString(rel).replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (norm.startsWith(QLatin1Char('/')) || norm.endsWith(QLatin1Char('/'))) {
        return false;
    }
    const QStringList parts = norm.split(QLatin1Char('/'));
    for (const QString& seg : parts) {
        if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String("..") ||
            seg.startsWith(QLatin1Char('.'))) {
            return false;
        }
    }
    return true;
}

bool is_canonical_inside(const QString& rootCanonical, const QString& candidatePath) {
    if (rootCanonical.isEmpty() || candidatePath.isEmpty()) return false;
    const QFileInfo info(candidatePath);
    if (info.isSymLink()) return false;
    const QString candCanonical = info.exists()
        ? QDir::cleanPath(info.canonicalFilePath())
        : QDir::cleanPath(candidatePath);
    if (candCanonical.isEmpty()) return false;
    const QString prefix = rootCanonical.endsWith(QLatin1Char('/'))
        ? rootCanonical
        : (rootCanonical + QLatin1Char('/'));
#ifdef _WIN32
    return candCanonical.startsWith(prefix, Qt::CaseInsensitive);
#else
    return candCanonical.startsWith(prefix);
#endif
}

bool has_symlink_ancestor_inside(const QString& rootCanonical, const QString& targetPath) {
    QDir cur(QFileInfo(targetPath).absolutePath());
    for (int depth = 0; depth < 64; ++depth) {
        const QString curPath = QDir::cleanPath(cur.absolutePath());
#ifdef _WIN32
        if (curPath.compare(rootCanonical, Qt::CaseInsensitive) == 0) return false;
#else
        if (curPath == rootCanonical) return false;
#endif
        const QFileInfo info(curPath);
        if (info.exists() && info.isSymLink()) return true;
        if (!cur.cdUp()) break;
    }
    return false;
}

void scan_extra_folder(const QString& topName, const QString& absRoot, const QString& rootCanonical,
                       QHash<QString, QPair<QString, QPair<qint64, QPair<qint64, QString>>>>& out) {
    static const QSet<QString> kSkipDirs = {
        QStringLiteral(".git"), QStringLiteral("node_modules"), QStringLiteral(".stsync"),
        QStringLiteral("_sync-report"), QStringLiteral(".cache"), QStringLiteral(".github"),
        QStringLiteral("backups"), QStringLiteral("vectors"), QStringLiteral("thumbnails"),
        QStringLiteral("_storage"),
    };
    if (!is_canonical_inside(rootCanonical, absRoot)) return;
    QVector<QPair<QString, QString>> stack;
    stack.append({absRoot, topName});
    while (!stack.isEmpty()) {
        const auto [dirPath, relPrefix] = stack.takeLast();
        const QDir dir(dirPath);
        const QFileInfoList entries = dir.entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
        for (const QFileInfo& info : entries) {
            if (info.isSymLink()) continue;
            const QString name = info.fileName();
            if (name.startsWith(QLatin1Char('.')) || name.endsWith(QLatin1String(".stsync-part"))) {
                continue;
            }
            const QString rel = relPrefix + QLatin1Char('/') + name;
            if (info.isDir()) {
                if (kSkipDirs.contains(name.toLower())) continue;
                if (!is_canonical_inside(rootCanonical, info.absoluteFilePath())) continue;
                stack.append({info.absoluteFilePath(), rel});
            } else if (info.isFile()) {
                if (!is_canonical_inside(rootCanonical, info.absoluteFilePath())) continue;
                const QString digest = sha256_file(info.absoluteFilePath());
                out.insert(rel, {info.absoluteFilePath(),
                                 {info.size(), {info.lastModified().toMSecsSinceEpoch(), digest}}});
            }
        }
    }
}

}  // namespace

AttachedExtrasSync::AttachedExtrasSync(QObject* parent) : QObject(parent) {}

AttachedExtrasSync::~AttachedExtrasSync() { cancel(); }

void AttachedExtrasSync::cancel() {
    if (m_session) {
        m_session->set_attached_extras_handler({});
    }
    m_active = false;
    m_queue.clear();
    m_onDone = {};
}

bool AttachedExtrasSync::start(NativeSession& session, const Profile& profile, DoneCallback onDone) {
    cancel();
    if (profile.data_space_root.empty() || profile.scope.kind == core::ScopeKind::kTavernOnly) {
        return false;
    }
    m_dataSpaceRoot = QDir::cleanPath(QFileInfo(text_utf8(profile.data_space_root)).canonicalFilePath());
    if (m_dataSpaceRoot.isEmpty() || QFileInfo(m_dataSpaceRoot).isSymLink()) {
        return false;
    }
    m_extraRoots.clear();

    QString tavernTopAncestor;
    if (const TavernInstance* active = profile.active_instance()) {
        const QString rel = text_utf8(active->relative_path).replace(QLatin1Char('\\'), QLatin1Char('/'));
        tavernTopAncestor = rel.section(QLatin1Char('/'), 0, 0);
    }

    if (profile.scope.kind == core::ScopeKind::kWholeMaterialSpace) {
        const QDir root(m_dataSpaceRoot);
        for (const QFileInfo& info : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
            if (info.isSymLink()) continue;
            const QString name = info.fileName();
            const QString lower = name.toLower();
            if (name == tavernTopAncestor || name.startsWith(QLatin1Char('.')) ||
                lower == QLatin1String("_sync-report") || lower == QLatin1String("node_modules") ||
                lower == QLatin1String("backups") || lower == QLatin1String("vectors") ||
                lower == QLatin1String("thumbnails") || lower == QLatin1String("_storage")) {
                continue;
            }
            if (is_canonical_inside(m_dataSpaceRoot, info.absoluteFilePath())) {
                m_extraRoots.insert(name, info.canonicalFilePath());
            }
        }
    } else if (profile.scope.kind == core::ScopeKind::kTavernWithExtras) {
        for (const std::string& extra : profile.scope.extras) {
            const QString rel = text_utf8(extra).trimmed().replace(QLatin1Char('\\'), QLatin1Char('/'));
            if (!is_safe_extra_relative(rel)) continue;
            const QString abs = QDir::cleanPath(QDir(m_dataSpaceRoot).filePath(rel));
            const QFileInfo info(abs);
            if (info.isDir() && !info.isSymLink() &&
                is_canonical_inside(m_dataSpaceRoot, abs) &&
                !has_symlink_ancestor_inside(m_dataSpaceRoot, abs)) {
                m_extraRoots.insert(rel, info.canonicalFilePath());
            }
        }
    }

    if (m_extraRoots.isEmpty()) return false;

    m_session = &session;
    m_onDone = std::move(onDone);
    m_uploaded = 0;
    m_downloaded = 0;
    m_index = 0;
    m_active = true;

    session.set_attached_extras_handler([this](const QJsonObject& msg) { onMessage(msg); });

    QJsonObject req;
    req.insert(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces));
    req.insert(QStringLiteral("op"), QStringLiteral("manifest"));
    if (!session.send_attached_extras(req)) {
        finish(QStringLiteral("无法发送附加目录清单请求"));
        return false;
    }
    return true;
}

void AttachedExtrasSync::onMessage(const QJsonObject& msg) {
    if (!m_active || !m_session) return;
    const QString op = msg.value(QStringLiteral("op")).toString();
    if (op == QLatin1String("error")) {
        finish(msg.value(QStringLiteral("error")).toString(QStringLiteral("附加目录同步失败")));
        return;
    }

    if (op == QLatin1String("manifest_ack")) {
        // 1) Parse phone's manifest
        struct PhoneFile {
            qint64 size{0};
            qint64 mtime{0};
            QString sha256;
        };
        QHash<QString, PhoneFile> phoneFiles;
        const QJsonArray arr = msg.value(QStringLiteral("files")).toArray();
        for (const QJsonValue& v : arr) {
            const QJsonObject obj = v.toObject();
            const QString rel = obj.value(QStringLiteral("path")).toString();
            if (!is_safe_extra_relative(rel)) continue;
            phoneFiles.insert(rel, {
                obj.value(QStringLiteral("size")).toInteger(),
                obj.value(QStringLiteral("mtime")).toInteger(),
                obj.value(QStringLiteral("sha256")).toString(),
            });
        }

        // 2) Scan PC extra directories
        QHash<QString, QPair<QString, QPair<qint64, QPair<qint64, QString>>>> pcFiles;
        for (auto it = m_extraRoots.constBegin(); it != m_extraRoots.constEnd(); ++it) {
            scan_extra_folder(it.key(), it.value(), m_dataSpaceRoot, pcFiles);
        }

        // 3) Build bidirectional queue (newer wins on mismatch)
        m_queue.clear();
        for (auto it = pcFiles.constBegin(); it != pcFiles.constEnd(); ++it) {
            const QString& rel = it.key();
            const QString& abs = it.value().first;
            const qint64 sz = it.value().second.first;
            const qint64 mtime = it.value().second.second.first;
            const QString& sha = it.value().second.second.second;
            auto pf = phoneFiles.constFind(rel);
            if (pf == phoneFiles.constEnd() || (pf->sha256 != sha && mtime >= pf->mtime)) {
                m_queue.append({true, rel, abs, sz, mtime, 0});
            }
        }
        for (auto it = phoneFiles.constBegin(); it != phoneFiles.constEnd(); ++it) {
            const QString& rel = it.key();
            bool insideConfiguredExtra = false;
            for (auto er = m_extraRoots.constBegin(); er != m_extraRoots.constEnd(); ++er) {
                if (rel.startsWith(er.key() + QLatin1Char('/'))) {
                    insideConfiguredExtra = true;
                    break;
                }
            }
            if (!insideConfiguredExtra) continue;
            auto pc = pcFiles.constFind(rel);
            if (pc == pcFiles.constEnd() ||
                (pc->second.second.second != it.value().sha256 && it.value().mtime > pc->second.second.first)) {
                const QString abs = QDir::cleanPath(QDir(m_dataSpaceRoot).filePath(rel));
                if (!is_canonical_inside(m_dataSpaceRoot, abs) ||
                    has_symlink_ancestor_inside(m_dataSpaceRoot, abs)) {
                    continue;
                }
                m_queue.append({false, rel, abs, it.value().size, it.value().mtime, 0});
            }
        }

        m_index = 0;
        stepNext();
        return;
    }

    if (op == QLatin1String("put_ack")) {
        if (!msg.value(QStringLiteral("ok")).toBool(false)) {
            finish(QStringLiteral("手机端写入附加文件失败"));
            return;
        }
        if (m_index < m_queue.size()) {
            TransferItem& cur = m_queue[m_index];
            if (msg.value(QStringLiteral("eof")).toBool(false)) {
                ++m_uploaded;
                ++m_index;
                stepNext();
            } else {
                cur.offset = msg.value(QStringLiteral("offset")).toInteger(cur.offset);
                sendNextPutChunk();
            }
        }
        return;
    }

    if (op == QLatin1String("get_ack")) {
        if (!msg.value(QStringLiteral("ok")).toBool(false) || m_index >= m_queue.size()) {
            ++m_index;
            stepNext();
            return;
        }
        TransferItem& cur = m_queue[m_index];
        const QByteArray bytes = QByteArray::fromBase64(msg.value(QStringLiteral("data_b64")).toString().toLatin1());
        const bool eof = msg.value(QStringLiteral("eof")).toBool(true);
        const QFileInfo fi(cur.absPath);
        QDir().mkpath(fi.absolutePath());
        const QString partPath = cur.absPath + QStringLiteral(".stsync-part");
        QFile part(partPath);
        const QIODevice::OpenMode mode = cur.offset == 0
            ? (QIODevice::WriteOnly | QIODevice::Truncate)
            : (QIODevice::WriteOnly | QIODevice::Append);
        if (!part.open(mode)) {
            finish(QStringLiteral("电脑端写入附加文件失败"));
            return;
        }
        if (!bytes.isEmpty()) part.write(bytes);
        part.close();

        if (eof) {
            QFile::remove(cur.absPath);
            QFile::rename(partPath, cur.absPath);
            ++m_downloaded;
            ++m_index;
            stepNext();
        } else {
            cur.offset = msg.value(QStringLiteral("next_offset")).toInteger(cur.offset + bytes.size());
            requestNextGetChunk();
        }
    }
}

void AttachedExtrasSync::stepNext() {
    if (!m_active || !m_session) return;
    if (m_index >= m_queue.size()) {
        finish();
        return;
    }
    if (m_queue[m_index].toPhone) {
        sendNextPutChunk();
    } else {
        requestNextGetChunk();
    }
}

void AttachedExtrasSync::sendNextPutChunk() {
    if (!m_active || !m_session || m_index >= m_queue.size()) return;
    TransferItem& cur = m_queue[m_index];
    QFile f(cur.absPath);
    if (!f.open(QIODevice::ReadOnly)) {
        ++m_index;
        stepNext();
        return;
    }
    f.seek(cur.offset);
    const QByteArray chunk = f.read(kChunkBytes);
    const bool eof = (cur.offset + chunk.size()) >= cur.size;

    QJsonObject req;
    req.insert(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces));
    req.insert(QStringLiteral("op"), QStringLiteral("put"));
    req.insert(QStringLiteral("path"), cur.relPath);
    req.insert(QStringLiteral("offset"), cur.offset);
    req.insert(QStringLiteral("eof"), eof);
    req.insert(QStringLiteral("mtime"), cur.mtimeMs);
    req.insert(QStringLiteral("data_b64"), QString::fromLatin1(chunk.toBase64()));
    if (!m_session->send_attached_extras(req)) {
        finish(QStringLiteral("发送附加文件块失败"));
    }
}

void AttachedExtrasSync::requestNextGetChunk() {
    if (!m_active || !m_session || m_index >= m_queue.size()) return;
    TransferItem& cur = m_queue[m_index];
    QJsonObject req;
    req.insert(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces));
    req.insert(QStringLiteral("op"), QStringLiteral("get"));
    req.insert(QStringLiteral("path"), cur.relPath);
    req.insert(QStringLiteral("offset"), cur.offset);
    if (!m_session->send_attached_extras(req)) {
        finish(QStringLiteral("请求手机附加文件失败"));
    }
}

void AttachedExtrasSync::finish(const QString& error) {
    if (!m_active) return;
    m_active = false;
    if (m_session) {
        m_session->set_attached_extras_handler({});
    }
    const int up = m_uploaded;
    const int down = m_downloaded;
    auto cb = std::move(m_onDone);
    m_queue.clear();
    if (cb) cb(up, down, error);
}

}  // namespace stsync::desktop
