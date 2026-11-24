#pragma once

#include <QHash>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "engine/deploy_gate.hpp"

class QWidget;

namespace stsync::desktop {
class TavernRunner;
class LiveSourceDirectory;

struct PairedSaveJob {
    QString operationId;
    QString stagedTaskId;
    QString absoluteTargetScope;
    // Canonical UTC; derived from the verified staged task, never from the peer.
    QString stagedVerifiedUtc;
    bool operator==(const PairedSaveJob&) const = default;
};

struct PairedSaveBatch {
    QString batchId;
    QString instanceId;
    QString absoluteDataRoot;
    QVector<PairedSaveJob> jobs;
    bool operator==(const PairedSaveBatch&) const = default;
};

class PairedSaveProof;
using PairedSaveStillCurrent = std::function<bool(const PairedSaveBatch&)>;
using PairedSaveCompletion = std::function<void(std::optional<PairedSaveProof>, QString)>;

// Local, in-memory proof of one operator-confirmed batch. The receipt has no
// wire form; resume after a process restart requires a new local confirmation
// for pending writes, not for an apply already durably completed.
class PairedSaveProof {
public:
    PairedSaveProof(const PairedSaveProof&) = default;
    PairedSaveProof(PairedSaveProof&&) noexcept = default;
    PairedSaveProof& operator=(const PairedSaveProof&) = default;
    PairedSaveProof& operator=(PairedSaveProof&&) noexcept = default;

    const PairedSaveBatch& batch() const { return m_batch; }
    const QString& confirmedUtc() const { return m_confirmedUtc; }
    quint64 generation() const { return m_generation; }
    quint64 intentVersion() const { return m_intentVersion; }
    std::optional<SaveConfirmation> forJob(const PairedSaveJob& job) const;
    QString fingerprintFor(const PairedSaveJob& job) const;

private:
    PairedSaveProof() = default;
    PairedSaveBatch m_batch;
    QString m_receiptId;
    QString m_confirmedUtc;
    quint64 m_generation = 0;
    quint64 m_intentVersion = 0;
    quint16 m_port = 0;
    QHash<QString, QString> m_scopeFingerprints;
    QHash<QString, std::shared_ptr<const LiveSourceDirectory>> m_scopes;

    friend void requestPairedSyncSaveConsent(QWidget*, TavernRunner*, PairedSaveBatch,
                                            PairedSaveStillCurrent, PairedSaveCompletion);
    friend bool pairedSyncSaveProofMatches(const PairedSaveProof&, const PairedSaveBatch&,
                                          const TavernRunner&);
};

// Coordinator must first verify every inbound staged task and keep this
// exact batch, authenticated binding, and its stage identities current until
// the callback. This function never stops, starts, or writes Tavern.
// Must be called on the owning GUI thread.
void requestPairedSyncSaveConsent(QWidget* owner, TavernRunner* runner, PairedSaveBatch batch,
                                 PairedSaveStillCurrent stillCurrent, PairedSaveCompletion complete);

// Fast runtime/binding check before consumption, not permission to write by
// itself: still recheck the bound target filesystem/CAS and current port.
bool pairedSyncSaveProofMatches(const PairedSaveProof& proof, const PairedSaveBatch& batch,
                               const TavernRunner& runner);

}  // namespace stsync::desktop
