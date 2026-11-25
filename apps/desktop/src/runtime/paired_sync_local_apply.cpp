#include "runtime/paired_sync_local_apply.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QTimeZone>

#include "engine/toolchain.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/material/paired_account_path.hpp"

namespace stsync::desktop {
namespace p = stsync::protocol;
namespace {

bool canonical_directory(const QString& path) {
    const QFileInfo item(path);
    return QDir::isAbsolutePath(path) && item.isDir() && !item.isSymLink() &&
           QDir::cleanPath(path) == QDir::cleanPath(item.canonicalFilePath());
}

bool staging_task_id(const QString& id) {
    if (id.size() != 64) return false;
    for (const auto ch : id) {
        const auto code = ch.unicode();
        if (!((code >= '0' && code <= '9') || (code >= 'a' && code <= 'f'))) return false;
    }
    return true;
}

bool same_stopped(const InstanceSnapshot& snapshot, const PairedSaveProof& saved) {
    return snapshot.phase == DeployInstancePhase::kStopped && snapshot.intent == RunIntent::kStopped &&
           !snapshot.process_live && !snapshot.service_reachable && snapshot.generation == saved.generation() &&
           snapshot.intent_version == saved.intentVersion();
}

}  // namespace

DeploymentReceipt executePairedLocalApply(
    PairedSyncJournal& journal, PairedSyncJournal::Pending pending,
    const PairedIncomingFile& incoming, const PairedSaveProof& saved,
    const PairedLocalScope& scope, const DeploymentSnapshotProvider& current,
    const DeploymentCancelFn& cancelled, QString* failure) {
    const auto blocked = [failure](const QString& error) {
        if (failure) *failure = error;
        DeploymentReceipt receipt;
        receipt.failure = error.toStdString();
        return receipt;
    };
    if (failure) failure->clear();
    const auto& b = incoming.binding;
    const auto& record = incoming.stage;
    const auto route = material::paired_account_path(b.path);
    if (!route || route->route != material::PairedMaterialRoute::kCopy ||
        !scope.accountCurrent || !scope.accountCurrent(route->account))
        return blocked(QStringLiteral("资料暂不能写入"));
    const auto owner = QString::fromUtf8(route->account.data(), static_cast<qsizetype>(route->account.size()));
    const auto relativeFile = QString::fromUtf8(route->relative.data(), static_cast<qsizetype>(route->relative.size()));
    if (!pending.target_is_local || pending.peer != scope.peer || pending.scope != scope.scopeId ||
        pending.request.binding != b || pending.request.op != p::PairedSyncOp::kApply ||
        !p::validate_paired_sync(pending.request) ||
        QString::fromStdString(b.target_mapping_id) != scope.mappingId ||
        QString::fromStdString(b.target_root_id) != scope.targetRootId ||
        !record.valid() || !staging_task_id(record.task_id) || record.direction != QStringLiteral("receive") || record.peer != scope.peer ||
        record.state != QStringLiteral("verified") || record.generation != 0 ||
        record.mapping_id.toStdString() != b.mapping_id || record.root_id.toStdString() != b.source_root_id ||
        record.path.toStdString() != b.path || record.digest.toStdString() != b.content->digest ||
        record.size_bytes != b.content->size || record.transferred_bytes != record.size_bytes ||
        !scope.authorityCurrent || !scope.authorityCurrent() || !scope.validatedMaterial || !current ||
        !same_stopped(current(), saved) || (cancelled && cancelled()))
        return blocked(QStringLiteral("同步授权或暂存不符"));

    if (saved.batch().batchId.toStdString() != b.job_id ||
        saved.batch().absoluteDataRoot != scope.authorizedDataRoot ||
        scope.exactTargetScope != QDir(scope.authorizedDataRoot).filePath(owner) ||
        !canonical_directory(scope.authorizedDataRoot) || !canonical_directory(scope.exactTargetScope) ||
        !canonical_directory(scope.verifiedStageRoot) || scope.privateJournalRoot.empty() ||
        !scope.privateJournalRoot.is_absolute())
        return blocked(QStringLiteral("同步范围已变化"));
    const auto recordTime = QDateTime::fromMSecsSinceEpoch(
        static_cast<qint64>(record.updated_utc / 1000000ULL), QTimeZone::utc())
        .toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss'Z'"));
    const PairedSaveJob job{
        QString::fromStdString(b.operation_id), record.task_id, scope.exactTargetScope, recordTime};
    const auto confirmation = saved.forJob(job);
    if (!confirmation) return blocked(QStringLiteral("请确认保存与停机"));

    const QString relative = QDir(scope.authorizedDataRoot).relativeFilePath(scope.exactTargetScope);
    const QFileInfo staged(record.staged_content_path);
    const QString expectedStage = QDir(scope.verifiedStageRoot).filePath(
        QStringLiteral(".stsync/native-receive/%1/content.bin").arg(record.task_id));
    const auto uncoupled = core::normalize_relative_path(relative.toStdString(), core::PathRules::windows());
    if (!uncoupled.ok() || uncoupled.path.value != relative.toStdString() ||
        !staged.isFile() || staged.isSymLink() || QDir::cleanPath(expectedStage) != staged.canonicalFilePath() ||
        !scope.validatedMaterial(relativeFile, staged.canonicalFilePath()))
        return blocked(QStringLiteral("资料路径或格式不符"));

    DeployGateInput input;
    input.task = {b.operation_id, record.task_id.toStdString(), scope.scopeId.toStdString(),
        scope.peer.toStdString(), scope.mappingId.toStdString(), relative.toStdString(), relativeFile.toStdString(),
        b.content->size, b.content->digest.substr(7), staged.canonicalFilePath().toStdString(),
        recordTime.toStdString()};
    input.association = {true, true, true, scope.mappingId.toStdString(), {}};
    input.target_space = observe_target_space(scope.authorizedDataRoot.toStdString());
    input.instance = current();
    input.save = *confirmation;

    DeploymentOptions options;
    options.data_space_root = scope.privateJournalRoot;
    options.paired_expected_target = b.expected_target
        ? core::EntrySnapshot::present({b.expected_target->size,
              core::ContentDigest::from_hex(b.expected_target->digest.substr(7)), 0})
        : core::EntrySnapshot::absent();
    options.paired_write_scope_current = [&] {
        return scope.authorityCurrent() && scope.accountCurrent(route->account) && same_stopped(current(), saved) &&
               (!cancelled || !cancelled());
    };
    if (!options.paired_write_scope_current()) return blocked(QStringLiteral("同步授权已变化"));
    QString error;
    if (!journal.store_pending(pending, &error)) return blocked(error);
    auto receipt = execute_deployment(input, options, current, {}, cancelled);
    if (failure && !receipt.ok()) *failure = QString::fromStdString(receipt.failure);
    return receipt;
}

}  // namespace stsync::desktop
