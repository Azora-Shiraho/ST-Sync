#include "engine/recovery_barrier.hpp"
#include "runtime/native_receive.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include "stsync/core/content.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace {
bool fail(QString* error, const QString& message) { if (error) *error = message; return false; }
}
bool NativeReceive::receipt(bool received, QString* error) {
    const QJsonObject record{{"version", 1}, {"id", m_id}, {"peer", m_peer}, {"mapping", m_mapping},
        {"root", m_root}, {"path", QString::fromStdString(m_entry.path)},
        {"size", QString::number(m_entry.size_bytes)}, {"digest", QString::fromStdString(m_entry.digest)},
        {"received", received}};
    QSaveFile output(m_record); output.setDirectWriteFallback(false);
    const auto bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    return (output.open(QIODevice::WriteOnly) && output.write(bytes) == bytes.size() && output.commit()) ||
        fail(error, QStringLiteral("无法保存接收记录，请检查存储空间和文件夹权限。"));
}
bool NativeReceive::begin(const QString& space, const QString& peer, const QString& mapping,
    const QString& root, const ManifestEntry& entry, QString* error,
    const std::function<bool()>& cancelled, const std::function<void(quint64, quint64)>& progress) {
    const auto stop = [&] { return cancelled && cancelled(); };
    if (stop()) return fail(error, QStringLiteral("接收已取消。"));
    m_recoveryLease = application_recovery_barrier().writer();
    if (!m_recoveryLease) return fail(error, QStringLiteral("事务恢复未完成，暂不能接收。"));
    const auto validation = core::normalize_relative_path(entry.path, core::PathRules::windows());
    const auto digest = core::ContentDigest::from_hex(entry.digest);
    if (!validation.ok() || validation.path.value != entry.path || entry.path.find('\\') != std::string::npos ||
        core::is_excluded(entry.path, core::default_exclusion_rules()) || !digest.valid() ||
        entry.size_bytes > 8ULL * 1024 * 1024 * 1024 || peer.isEmpty() || mapping.isEmpty() || root.isEmpty())
        return fail(error, QStringLiteral("接收范围或文件信息已失效，请重新读取清单。"));
    const auto base = QFileInfo(space).canonicalFilePath();
    if (base.isEmpty() || !QFileInfo(base).isDir())
        return fail(error, QStringLiteral("请先选择可用的接收文件夹。"));
    m_peer = peer; m_mapping = mapping; m_root = root; m_entry = entry;
    const QJsonObject identity{{"peer", peer}, {"mapping", mapping}, {"root", root},
        {"path", QString::fromStdString(entry.path)}, {"size", QString::number(entry.size_bytes)},
        {"digest", QString::fromStdString(entry.digest)}};
    const auto input = QJsonDocument(identity).toJson(QJsonDocument::Compact);
    m_id = QString::fromStdString(core::sha256_hex(input.constData(), static_cast<std::size_t>(input.size())));
    QString directory = base;
    for (const auto& component : {QStringLiteral(".stsync"), QStringLiteral("native-receive"), m_id}) {
        if (stop()) return fail(error, QStringLiteral("接收已取消。"));
        directory = QDir(directory).absoluteFilePath(component);
        const QFileInfo info(directory);
        if (info.isSymLink() || (info.exists() && !info.isDir()) || !QDir().mkpath(directory) ||
            !QFileInfo(directory).canonicalFilePath().startsWith(base + '/', Qt::CaseInsensitive))
            return fail(error, QStringLiteral("接收位置不可用，请选择普通本地文件夹。"));
    }
    m_content = directory + "/content.bin"; m_record = directory + "/task.json";
    m_lock = std::make_unique<QLockFile>(directory + "/task.lock");
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock(0)) return fail(error, QStringLiteral("此文件正在接收，请等待当前任务结束。"));
    if (QFileInfo(m_content).isSymLink() || QFileInfo(m_record).isSymLink())
        return fail(error, QStringLiteral("接收位置包含链接，请选择其他文件夹。"));
    // Confirm lost acknowledgements from bytes, never from the receipt flag.
    QFile previous(m_content);
    if (previous.open(QIODevice::ReadOnly) && static_cast<quint64>(previous.size()) == entry.size_bytes) {
        core::Sha256 hash;
        quint64 checked = 0;
        if (progress) progress(0, entry.size_bytes);
        while (!previous.atEnd()) {
            if (stop()) return fail(error, QStringLiteral("接收已取消。"));
            const auto bytes = previous.read(256 * 1024);
            if (bytes.isEmpty() && previous.error() != QFileDevice::NoError) break;
            hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size()));
            checked += static_cast<quint64>(bytes.size());
            if (progress) progress(checked, entry.size_bytes);
        }
        if (stop()) return fail(error, QStringLiteral("接收已取消。"));
        if (previous.error() == QFileDevice::NoError && checked == entry.size_bytes &&
            static_cast<quint64>(previous.size()) == entry.size_bytes &&
            core::to_lower_hex(hash.finish()) == entry.digest) {
            m_complete = receipt(true, error); m_bytes = entry.size_bytes; m_lock.reset(); m_recoveryLease.reset(); return m_complete;
        }
    }
    previous.close();
    if (stop()) return fail(error, QStringLiteral("接收已取消。"));
    if (!receipt(false, error)) return false;
    // Only application-owned abandoned QSaveFile buffers inside this locked
    // task directory are disposable. Completed content and receipts survive.
    for (const auto& temporary : QDir(directory).entryInfoList(QDir::Files | QDir::Hidden | QDir::NoSymLinks)) {
        if (stop()) return fail(error, QStringLiteral("接收已取消。"));
        if (temporary.fileName().startsWith("content.bin.") || temporary.fileName().startsWith(".content.bin.")) {
            if (!QFile::remove(temporary.absoluteFilePath()))
                return fail(error, QStringLiteral("上次接收仍占用文件，请稍后重试。"));
        }
    }
    if (stop()) return fail(error, QStringLiteral("接收已取消。"));
    m_output = std::make_unique<QSaveFile>(m_content); m_output->setDirectWriteFallback(false);
    if (!m_output->open(QIODevice::WriteOnly)) return fail(error, QStringLiteral("无法准备接收，请检查空间和权限。"));
    return true;
}
bool NativeReceive::append(const QByteArray& bytes, QString* error) {
    if (!m_output || bytes.isEmpty() || m_bytes + static_cast<quint64>(bytes.size()) > m_entry.size_bytes ||
        m_output->write(bytes) != bytes.size())
        return fail(error, QStringLiteral("接收未完成，请检查存储空间后重试。"));
    m_hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    m_bytes += static_cast<quint64>(bytes.size()); return true;
}
bool NativeReceive::finish(QString* error, const std::function<bool()>& cancelled) {
    if (cancelled && cancelled()) return fail(error, QStringLiteral("接收已取消。"));
    if (!m_output || m_bytes != m_entry.size_bytes || core::to_lower_hex(m_hash.finish()) != m_entry.digest)
        return fail(error, QStringLiteral("文件校验未通过，请重新接收。"));
    if (cancelled && cancelled()) return fail(error, QStringLiteral("接收已取消。"));
    if (!m_output->commit()) return fail(error, QStringLiteral("无法保存已接收内容，请检查空间和权限。"));
    m_output.reset(); m_complete = receipt(true, error); m_lock.reset(); m_recoveryLease.reset(); return m_complete;
}
}
