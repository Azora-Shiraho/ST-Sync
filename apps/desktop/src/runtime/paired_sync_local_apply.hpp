#pragma once

#include "runtime/deployment_controller.hpp"
#include "runtime/paired_sync_incoming.hpp"
#include "runtime/paired_sync_journal.hpp"
#include "runtime/paired_sync_save_guard.hpp"

namespace stsync::desktop {

struct PairedLocalScope {
    QString peer;
    QString scopeId;
    QString mappingId;
    QString targetRootId;
    QString authorizedDataRoot;
    QString exactTargetScope;
    QString verifiedStageRoot;
    std::filesystem::path privateJournalRoot;
    // The operation owner must keep the authenticated pair, pinned object
    // identities and a locally owned writer exclusion current while applying.
    std::function<bool()> authorityCurrent;
    std::function<bool(const QString& accountRelativePath, const QString& stagedFile)> validatedMaterial;
    // Must check the account registry and matching paired owner, not just
    // whether a directory bearing that handle happens to exist.
    std::function<bool(std::string_view account)> accountCurrent;
};

// Worker route for one staged incoming item, after the application's genuine
// local batch confirmation and stopped lease. No fire-and-forget write: persist
// the exact pending binding under operationId before performing a deployment.
// A returned receipt is not permission to clear Pending or advance history.
DeploymentReceipt executePairedLocalApply(
    PairedSyncJournal& journal, PairedSyncJournal::Pending pending,
    const PairedIncomingFile& incoming, const PairedSaveProof& saved,
    const PairedLocalScope& scope, const DeploymentSnapshotProvider& current,
    const DeploymentCancelFn& cancelled, QString* failure);

}  // namespace stsync::desktop
