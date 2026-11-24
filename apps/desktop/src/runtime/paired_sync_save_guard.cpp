#include "runtime/paired_sync_save_guard.hpp"

#include <QAbstractButton>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimeZone>
#include <QSet>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <filesystem>
#include <tuple>
#include <utility>

#include "runtime/live_source_directory.hpp"
#include "runtime/service_probe.hpp"
#include "runtime/tavern_runner.hpp"
#include "runtime/verification_policy.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;
constexpr qsizetype kMaxBatchJobs = 4096;
constexpr qsizetype kMaxFingerprintEntries = 50000;
constexpr quint64 kMaxFingerprintBytes = 64ULL * 1024 * 1024 * 1024;

const QString& utcFormat() {
    static const QString format = QStringLiteral("yyyy-MM-dd'T'HH:mm:ss'Z'");
    return format;
}

bool timestampNotAfter(const QString& staged, const QString& latest) {
    if (staged.size() != 20 || latest.size() != 20 || staged > latest) return false;
    auto parsed = QDateTime::fromString(staged, utcFormat(), QTimeZone::UTC);
    return parsed.isValid() && parsed.toString(utcFormat()) == staged;
}

bool safeLocalPath(const QString& path) {
    return QDir::isAbsolutePath(path) && !path.startsWith(QStringLiteral("//")) &&
           !path.startsWith(QLatin1Char('\\')) && QDir::cleanPath(path) == path;
}

bool noRedirect(const fs::path& path, bool directory) {
    std::error_code ec;
    const auto type = fs::symlink_status(path, ec);
    if (ec || (directory ? !fs::is_directory(type) : !fs::is_regular_file(type))) return false;
#if defined(_WIN32)
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return true;
#endif
}

// Reject reparse/symlink components even on the configured data root, before
// capturing the directory object. A canonicalized alias is not authority.
bool noRedirectAncestors(const fs::path& absolute) {
    if (!absolute.is_absolute()) return false;
    auto parent = absolute.root_path();
    for (const auto& part : absolute.relative_path()) {
        parent /= part;
        if (!noRedirect(parent, true)) return false;
    }
    return true;
}

bool inScope(const QString& dataRoot, const QString& scope) {
    if (!safeLocalPath(scope)) return false;
    if (scope == dataRoot) return true;
    const auto relative = QDir(dataRoot).relativeFilePath(scope);
    return !relative.isEmpty() && relative != QLatin1String("..") &&
           !relative.startsWith(QStringLiteral("../")) && !QDir::isAbsolutePath(relative);
}

struct StopStamp {
    quint64 generation = 0;
    quint64 intentVersion = 0;
    quint16 port = 0;
    bool operator==(const StopStamp&) const = default;
};

std::optional<StopStamp> currentStamp(const TavernRunner& runner, const PairedSaveBatch& batch) {
    if (verification::is_offline() || runner.busy() || runner.start_pending() ||
        runner.stop_pending() || !runner.spec() || !runner.can_reconfigure()) return std::nullopt;
    const auto& spec = *runner.spec();
    if (QString::fromStdString(spec.instance_id) != batch.instanceId ||
        spec.port == 0 || spec.data_directory.empty() ||
        !safeLocalPath(batch.absoluteDataRoot)) return std::nullopt;
    const QFileInfo dataRoot(batch.absoluteDataRoot);
    const QFileInfo specRoot(spec.data_directory);
    if (dataRoot.filesystemAbsoluteFilePath() != specRoot.filesystemAbsoluteFilePath() ||
        !noRedirectAncestors(dataRoot.filesystemAbsoluteFilePath()))
        return std::nullopt;
    const auto run = runner.status();
    if (run.state != InstanceState::kStopped || run.process_live || run.service_reachable ||
        runner.intent().intent != RunIntent::kStopped) return std::nullopt;
    return StopStamp{run.generation, run.intent_version, spec.port};
}

QString batchProblem(const PairedSaveBatch& batch, const QString& latest) {
    if (batch.batchId.isEmpty() || batch.instanceId.isEmpty() || !safeLocalPath(batch.absoluteDataRoot) ||
        batch.jobs.isEmpty() || batch.jobs.size() > kMaxBatchJobs) {
        return QStringLiteral("同步批次不完整");
    }
    QSet<QString> operationIds, stageIds, scopes;
    for (const auto& job : batch.jobs) {
        if (job.operationId.isEmpty() || job.stagedTaskId.isEmpty() ||
            operationIds.contains(job.operationId) || stageIds.contains(job.stagedTaskId) ||
            !inScope(batch.absoluteDataRoot, job.absoluteTargetScope) ||
            !timestampNotAfter(job.stagedVerifiedUtc, latest))
            return QStringLiteral("暂存校验已失效");
        if (!scopes.contains(job.absoluteTargetScope)) {
            const QFileInfo target(job.absoluteTargetScope);
            if (scopes.size() == 64 || !noRedirectAncestors(target.filesystemAbsoluteFilePath()))
                return QStringLiteral("目标资料目录不可用");
            scopes.insert(job.absoluteTargetScope);
        }
        operationIds.insert(job.operationId);
        stageIds.insert(job.stagedTaskId);
    }
    return {};
}

bool cancelled() {
    return QThread::currentThread()->isInterruptionRequested();
}

#if defined(_WIN32)
// Inspect the *opened* file, before reading any bytes. Deny a final reparse
// point and a normal file reached via a redirected ancestor.
bool addOpenedFile(const fs::path& path, QCryptographicHash& digest, quint64& total) {
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT |
                                     FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    struct Closest { HANDLE handle; ~Closest() { CloseHandle(handle); } } close{handle};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
        return false;
    const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
    const DWORD needed = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
    if (!needed || needed > 32768) return false;
    std::wstring actual(needed, L'\0');
    const DWORD got = GetFinalPathNameByHandleW(handle, actual.data(), needed, flags);
    if (!got || got >= needed) return false;
    actual.resize(got);
    static const std::wstring prefix = L"\\\\?\\";
    if (!actual.starts_with(prefix)) return false;
    actual.erase(0, prefix.size());
    const QString finalName = QDir::cleanPath(QDir::fromNativeSeparators(QString::fromStdWString(actual)));
    const QString expected = QDir::cleanPath(QDir::fromNativeSeparators(QString::fromStdWString(path.native())));
    if (finalName.compare(expected, Qt::CaseInsensitive) != 0) return false;
    QByteArray chunk(1 << 20, Qt::Uninitialized);
    while (!cancelled()) {
        DWORD size = 0;
        if (!ReadFile(handle, chunk.data(), static_cast<DWORD>(chunk.size()), &size, nullptr)) return false;
        if (!size) return true;
        if (size > kMaxFingerprintBytes - total) return false;
        total += size;
        digest.addData(QByteArrayView(chunk.data(), size));
    }
    return false;
}
#else
bool addOpenedFile(const fs::path& path, QCryptographicHash& digest, quint64& total) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat opened{}, named{};
    if (::fstat(fd, &opened) != 0 || !S_ISREG(opened.st_mode) ||
        !noRedirectAncestors(path.parent_path()) || ::lstat(path.c_str(), &named) != 0 ||
        opened.st_dev != named.st_dev || opened.st_ino != named.st_ino) {
        ::close(fd);
        return false;
    }
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return false;
    }
    while (!cancelled()) {
        const auto chunk = file.read(1 << 20);
        if (chunk.isEmpty()) return file.atEnd() && file.error() == QFile::NoError;
        const auto size = static_cast<quint64>(chunk.size());
        if (size > kMaxFingerprintBytes - total) return false;
        total += size;
        digest.addData(chunk);
    }
    return false;
}
#endif

std::optional<QString> fingerprint(const QString& root, const LiveSourceDirectory& pinned,
                                   qsizetype& count, quint64& total) {
    const QFileInfo rootInfo(root);
    const auto nativeRoot = rootInfo.filesystemAbsoluteFilePath();
    if (!safeLocalPath(root) || !noRedirectAncestors(nativeRoot)) return std::nullopt;
    if (!pinned.matches(nativeRoot)) return std::nullopt;
    using File = std::tuple<QString, fs::path, bool>;  // relative, native path, directory
    std::vector<File> entries;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(nativeRoot, ec), end; !ec && it != end; it.increment(ec)) {
        if (cancelled() || ++count > kMaxFingerprintEntries) return std::nullopt;
        const auto item = it->path();
        const auto state = it->symlink_status(ec);
        if (ec || !noRedirect(item, fs::is_directory(state))) return std::nullopt;
        const auto relative = QDir(root).relativeFilePath(QFileInfo(item).absoluteFilePath());
        if (relative.isEmpty() || relative == QLatin1String("..") ||
            relative.startsWith(QStringLiteral("../")) || QDir::isAbsolutePath(relative)) return std::nullopt;
        entries.emplace_back(relative, item, fs::is_directory(state));
    }
    if (ec) return std::nullopt;
    std::sort(entries.begin(), entries.end());
    QCryptographicHash tree(QCryptographicHash::Sha256);
    for (const auto& [relative, file, directory] : entries) {
        if (cancelled() || !pinned.matches(nativeRoot) || !noRedirect(file, directory))
            return std::nullopt;
        tree.addData(directory ? QByteArrayView("D", 1) : QByteArrayView("F", 1));
        tree.addData(relative.toUtf8());
        tree.addData(QByteArrayView("\0", 1));
        if (!directory) {
            QCryptographicHash content(QCryptographicHash::Sha256);
            if (!addOpenedFile(file, content, total)) return std::nullopt;
            tree.addData(content.result());
        }
    }
    if (!pinned.matches(nativeRoot)) return std::nullopt;
    return QString::fromLatin1(tree.result().toHex());
}

using Fingerprints = QHash<QString, QString>;
using BoundScopes = QHash<QString, std::shared_ptr<const LiveSourceDirectory>>;
std::optional<BoundScopes> bindScopes(const PairedSaveBatch& batch) {
    BoundScopes result;
    const auto bind = [&result](const QString& path) {
        if (result.contains(path)) return true;
        const auto native = QFileInfo(path).filesystemAbsoluteFilePath();
        if (!noRedirectAncestors(native)) return false;
        auto holder = LiveSourceDirectory::capture(native);
        if (!holder) return false;
        result.insert(path, std::move(holder));
        return true;
    };
    if (!bind(batch.absoluteDataRoot)) return std::nullopt;
    for (const auto& job : batch.jobs) {
        if (cancelled() || !bind(job.absoluteTargetScope)) return std::nullopt;
    }
    return result;
}

bool scopesMatch(const BoundScopes& scopes) {
    if (scopes.isEmpty()) return false;
    for (auto it = scopes.constBegin(); it != scopes.constEnd(); ++it) {
        const auto native = QFileInfo(it.key()).filesystemAbsoluteFilePath();
        if (!noRedirectAncestors(native) || !it.value()->matches(native)) return false;
    }
    return true;
}

std::optional<Fingerprints> fingerprintBatch(const PairedSaveBatch& batch, const BoundScopes& scopes) {
    Fingerprints result;
    qsizetype count = 0;
    quint64 total = 0;
    if (!scopesMatch(scopes)) return std::nullopt;
    for (const auto& job : batch.jobs) {
        if (result.contains(job.absoluteTargetScope)) continue;
        const auto bound = scopes.value(job.absoluteTargetScope);
        if (!bound) return std::nullopt;
        const auto value = fingerprint(job.absoluteTargetScope, *bound, count, total);
        if (!value) return std::nullopt;
        result.insert(job.absoluteTargetScope, *value);
    }
    return result;
}

struct Observed {
    Fingerprints fingerprints;
    BoundScopes scopes;
};

// Refresh reads the persisted run intent/generation as well as the in-memory
// handle state. Do not treat a stale cached "stopped" stamp as authoritative.
void refreshForProof(QWidget* owner, TavernRunner* runner, std::function<void(bool)> next) {
    if (!runner || runner->busy() || runner->maintenance()) {
        next(false);
        return;
    }
    const auto continuation = std::make_shared<std::function<void(bool)>>(std::move(next));
    const auto connection = QObject::connect(runner, &TavernRunner::operation_finished, owner,
        [continuation](const QString& operation, const QString& error) {
            (*continuation)(operation == QStringLiteral("refresh") && error.isEmpty());
        }, Qt::SingleShotConnection);
    runner->request_refresh();
    if (!runner->busy()) {
        QObject::disconnect(connection);
        (*continuation)(false);
    }
}

} // namespace

QString PairedSaveProof::fingerprintFor(const PairedSaveJob& job) const {
    if (!m_batch.jobs.contains(job)) return {};
    return m_scopeFingerprints.value(job.absoluteTargetScope);
}

std::optional<SaveConfirmation> PairedSaveProof::forJob(const PairedSaveJob& job) const {
    if (m_receiptId.isEmpty() || fingerprintFor(job).isEmpty() ||
        !timestampNotAfter(job.stagedVerifiedUtc, m_confirmedUtc)) return std::nullopt;
    return SaveConfirmation{true, true, m_receiptId.toStdString(),
                            job.operationId.toStdString(), m_confirmedUtc.toStdString()};
}

bool pairedSyncSaveProofMatches(const PairedSaveProof& proof, const PairedSaveBatch& batch,
                               const TavernRunner& runner) {
    if (proof.m_batch != batch || proof.m_receiptId.isEmpty()) return false;
    const auto stamp = currentStamp(runner, batch);
    return stamp && *stamp == StopStamp{proof.m_generation, proof.m_intentVersion, proof.m_port} &&
           scopesMatch(proof.m_scopes);
}

void requestPairedSyncSaveConsent(QWidget* owner, TavernRunner* runner, PairedSaveBatch batch,
                                 PairedSaveStillCurrent stillCurrent, PairedSaveCompletion complete) {
    if (!complete) return;
    if (!owner || !runner || verification::is_offline() || !stillCurrent || !stillCurrent(batch)) {
        complete(std::nullopt, QStringLiteral("同步范围已变化"));
        return;
    }
    const QString problem = batchProblem(batch, QDateTime::currentDateTimeUtc().toString(utcFormat()));
    if (!problem.isEmpty()) {
        complete(std::nullopt, problem);
        return;
    }
    refreshForProof(owner, runner,
        [owner, runner = QPointer<TavernRunner>(runner), batch = std::move(batch),
         stillCurrent = std::move(stillCurrent), complete = std::move(complete)](bool refreshed) mutable {
        const auto before = refreshed && runner ? currentStamp(*runner, batch) : std::nullopt;
        if (!before || !stillCurrent(batch)) {
            complete(std::nullopt, QStringLiteral("请保存并关闭酒馆网页，再停止酒馆"));
            return;
        }
        auto* prompt = new QMessageBox(QMessageBox::Question, QStringLiteral("确认写入同步资料"),
            QStringLiteral("手机文件已校验。请确认本机酒馆资料已保存，且所有酒馆网页已关闭。"),
            QMessageBox::Cancel, owner);
        prompt->setTextFormat(Qt::PlainText);
        prompt->setObjectName(QStringLiteral("pairedSyncSaveConsent"));
        prompt->setAttribute(Qt::WA_DeleteOnClose);
        auto* accept = prompt->addButton(QStringLiteral("已保存并关闭网页"), QMessageBox::AcceptRole);
        prompt->setDefaultButton(QMessageBox::Cancel);
        prompt->setEscapeButton(QMessageBox::Cancel);
        QObject::connect(prompt, &QMessageBox::finished, owner,
            [prompt, accept, owner, runner, batch = std::move(batch), before = *before,
             stillCurrent = std::move(stillCurrent), complete = std::move(complete)](int) mutable {
            if (prompt->clickedButton() != accept) {
                complete(std::nullopt, QStringLiteral("已取消，未继续写入本机"));
                return;
            }
            const QString confirmed = QDateTime::currentDateTimeUtc().toString(utcFormat());
            if (!runner || !stillCurrent(batch) || currentStamp(*runner, batch) != before ||
                !batchProblem(batch, confirmed).isEmpty()) {
                complete(std::nullopt, QStringLiteral("保存确认已失效"));
                return;
            }
            auto observed = std::make_shared<std::optional<Observed>>();
            auto* worker = QThread::create([batch, observed, port = before.port] {
                if (probe_port(port).state != PortState::kFree) return;
                auto scopes = bindScopes(batch);
                if (!scopes) return;
                const auto first = fingerprintBatch(batch, *scopes);
                if (!first) return;
                for (int i = 0; i < 9 && !cancelled(); ++i) QThread::msleep(100);
                if (cancelled()) return;
                auto second = fingerprintBatch(batch, *scopes);
                if (second && *first == *second && !cancelled() && scopesMatch(*scopes) &&
                    probe_port(port).state == PortState::kFree)
                    *observed = Observed{std::move(*second), std::move(*scopes)};
            });
            QObject::connect(owner, &QObject::destroyed, worker, &QThread::requestInterruption,
                             Qt::DirectConnection);
            QObject::connect(worker, &QThread::finished, owner,
                [owner, runner, batch = std::move(batch), before, confirmed, observed,
                 stillCurrent = std::move(stillCurrent), complete = std::move(complete)]() mutable {
                if (!*observed || !runner || !stillCurrent(batch)) {
                    complete(std::nullopt, QStringLiteral("资料或酒馆状态有变化，未继续写入"));
                    return;
                }
                refreshForProof(owner, runner,
                    [runner, batch = std::move(batch), before, confirmed, observed,
                     stillCurrent = std::move(stillCurrent),
                     complete = std::move(complete)](bool refreshedFinal) mutable {
                    if (!refreshedFinal || !runner || !stillCurrent(batch) ||
                        currentStamp(*runner, batch) != before || !scopesMatch((*observed)->scopes)) {
                        complete(std::nullopt, QStringLiteral("资料或酒馆状态有变化，未继续写入"));
                        return;
                    }
                    PairedSaveProof proof;
                    proof.m_batch = std::move(batch);
                    proof.m_receiptId = QUuid::createUuid().toString(QUuid::WithoutBraces);
                    proof.m_confirmedUtc = confirmed;
                    proof.m_generation = before.generation;
                    proof.m_intentVersion = before.intentVersion;
                    proof.m_port = before.port;
                    proof.m_scopeFingerprints = std::move((*observed)->fingerprints);
                    proof.m_scopes = std::move((*observed)->scopes);
                    complete(std::move(proof), {});
                });
            });
            QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
            worker->start();
        });
        prompt->open();
    });
}

} // namespace stsync::desktop
