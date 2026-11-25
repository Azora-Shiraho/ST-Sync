#include "runtime/paired_sync_incoming.hpp"
#include "stsync/material/paired_account_path.hpp"

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <algorithm>
#include <set>

namespace stsync::desktop {
namespace p = stsync::protocol;
namespace {
constexpr auto kIdleLimitMs = 60'000;
}

PairedSyncIncoming::PairedSyncIncoming(QObject* parent) : QObject(parent) {
    m_timer.setInterval(50);
    connect(&m_timer, &QTimer::timeout, this, [this] { tick(); });
}

bool PairedSyncIncoming::begin(NativeSession& session, const QString& private_parent,
    std::vector<p::PairedSyncBinding> expected, Current current, Complete complete, QString* error) {
    if (error) error->clear();
    if (active() || !complete || !current || !session.can_paired_sync() ||
        session.file_busy() || !session.manifest_ready() || expected.empty() || expected.size() > 4096) {
        if (error) *error = QStringLiteral("同步暂存尚未就绪");
        return false;
    }
    std::vector<PairedIncomingFile> files;
    files.reserve(expected.size());
    const auto job = expected.front().job_id;
    const auto generation = expected.front().generation;
    std::set<std::string> ids, paths;
    std::uint64_t sum = 0;
    for (auto& binding : expected) {
        const auto* item = session.manifest().find(binding.path);
        const auto route = material::paired_account_path(binding.path);
        if (!route || route->route != material::PairedMaterialRoute::kCopy ||
            !binding.content || binding.generation != generation || binding.job_id != job ||
            !ids.emplace(binding.operation_id).second || !paths.emplace(binding.path).second ||
            binding.content->size > p::kPairedSyncMaxFileBytes || !item ||
            item->size_bytes != binding.content->size || "sha256:" + item->digest != binding.content->digest ||
            binding.mapping_id != session.manifest().mapping_id ||
            QString::fromStdString(binding.source_root_id) != session.received_root_id() ||
            !current(binding)) {
            if (error) *error = QStringLiteral("同步来源已变化");
            return false;
        }
        sum += binding.content->size;
        if (sum > 64ULL * 1024 * 1024 * 1024) {
            if (error) *error = QStringLiteral("同步资料超出上限");
            return false;
        }
        files.push_back({std::move(binding), {}});
    }
    if (!QDir::isAbsolutePath(private_parent) || !QDir().mkpath(private_parent) ||
        QFileInfo(private_parent).isSymLink()) {
        if (error) *error = QStringLiteral("同步暂存目录不可用");
        return false;
    }
    QTemporaryDir staging(QDir(private_parent).filePath(QStringLiteral("paired-stage-XXXXXX")));
    if (!staging.isValid()) {
        if (error) *error = QStringLiteral("无法建立同步暂存目录");
        return false;
    }
    staging.setAutoRemove(false);
    m_storage = staging.path();
    m_session = &session;
    m_peer = session.peer_id();
    m_files = std::move(files);
    m_index = 0;
    m_started = false;
    m_current = std::move(current);
    m_complete = std::move(complete);
    m_activity.start();
    m_timer.start();
    return true;
}

void PairedSyncIncoming::cancel() {
    if (active()) finish(QStringLiteral("同步已取消"), true);
}

void PairedSyncIncoming::tick() {
    if (!active()) return;
    if (!m_session || !m_session->can_paired_sync() || m_session->peer_id() != m_peer ||
        !m_session->manifest_ready()) {
        finish(QStringLiteral("同步连接已中断"), true);
        return;
    }
    if (m_index >= m_files.size()) {
        finish({}, false);
        return;
    }
    auto& file = m_files[m_index];
    const auto& binding = file.binding;
    if (!m_current(binding) || binding.mapping_id != m_session->manifest().mapping_id ||
        QString::fromStdString(binding.source_root_id) != m_session->received_root_id()) {
        finish(QStringLiteral("同步范围已变化"), true);
        return;
    }
    if (!m_started) {
        const auto& entries = m_session->manifest().entries;
        const auto row = std::find_if(entries.cbegin(), entries.cend(), [&](const auto& item) {
            return item.path == binding.path && item.size_bytes == binding.content->size &&
                   "sha256:" + item.digest == binding.content->digest;
        });
        if (row == entries.cend()) {
            finish(QStringLiteral("同步来源已变化"), false);
            return;
        }
        if (m_session->file_busy()) {
            if (m_activity.hasExpired(kIdleLimitMs)) finish(QStringLiteral("等待同步暂存超时"), false);
            return;
        }
        if (!m_session->receive_file(static_cast<std::size_t>(row - entries.cbegin()), m_storage)) {
            finish(QStringLiteral("无法开始同步暂存"), false);
            return;
        }
        m_activity.restart();
        m_bytes = 0;
        m_started = true;
        return;
    }
    if (m_session->receive_worker_active()) {
        const quint64 progress = m_session->received_bytes();
        if (progress != m_bytes) { m_bytes = progress; m_activity.restart(); }
        if (m_activity.hasExpired(kIdleLimitMs)) finish(QStringLiteral("等待同步暂存超时"), true);
        return;
    }
    const auto verified = m_session->verified_receive_record();
    if (!verified || verified->peer != m_peer || verified->mapping_id.toStdString() != binding.mapping_id ||
        verified->root_id.toStdString() != binding.source_root_id || verified->path.toStdString() != binding.path ||
        verified->size_bytes != binding.content->size || verified->digest.toStdString() != binding.content->digest) {
        finish(QStringLiteral("同步暂存未通过校验"), false);
        return;
    }
    file.stage = *verified;
    ++m_index;
    m_started = false;
    m_activity.restart();
}

void PairedSyncIncoming::finish(const QString& error, bool stop) {
    m_timer.stop();
    const auto session = m_session;
    const bool wasStarted = m_started;
    auto files = std::move(m_files);
    auto done = std::move(m_complete);
    m_complete = {};
    m_current = {};
    m_session = nullptr;
    m_started = false;
    if (stop && wasStarted && session && session->receive_worker_active()) session->stop_receive();
    if (done) done(std::move(files), error);
}

}  // namespace stsync::desktop
