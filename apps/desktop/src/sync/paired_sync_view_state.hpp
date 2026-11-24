#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <functional>

namespace stsync::desktop {

enum class PairedSyncPhase {
    kUnavailable,
    kReady,
    kChecking,
    kConflicts,
    kApplying,
    kRetry,
    kBlocked,
    kCompleted,
};

// Explicit operational state from the live coordinator, never from the demo
// or from a verified transport/staging receipt alone.
struct PairedSyncViewState {
    PairedSyncPhase phase = PairedSyncPhase::kUnavailable;
    // Identifies the exact current conflict plan. Replanning must change it.
    QString operationId;
    QString message;
    QStringList conflictPaths;
    bool canCancel = false;
    // Allows another round after a durable result, while the pair is ready.
    bool canStart = false;
};

struct PairedSyncHandlers {
    std::function<void()> start;
    std::function<void()> cancel;
    std::function<void()> retry;
    // A decision exists only for an explicit user choice: true keeps the
    // computer copy, false the phone copy. Paths come from the current plan.
    std::function<void(const QString&, const QHash<QString, bool>&)> resolve;
};

}  // namespace stsync::desktop
