#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <vector>

#include "runtime/native_session.hpp"

namespace stsync::desktop {

struct PairedIncomingFile {
    protocol::PairedSyncBinding binding;
    NativeTaskRecord stage;
};

// Owns the staged half of a phone->desktop batch. The application owner must
// reserve this session against overlapping file operations for its lifetime.
// This class never opens a target file or treats verified staging as success.
class PairedSyncIncoming final : public QObject {
public:
    using Current = std::function<bool(const protocol::PairedSyncBinding&)>;
    using Complete = std::function<void(std::vector<PairedIncomingFile>, const QString&)>;
    explicit PairedSyncIncoming(QObject* parent = nullptr);
    bool begin(NativeSession& session, const QString& private_parent,
               std::vector<protocol::PairedSyncBinding> expected, Current current,
               Complete complete, QString* error);
    void cancel();
    bool active() const { return static_cast<bool>(m_complete); }

private:
    void tick();
    void finish(const QString& error, bool stop);
    QPointer<NativeSession> m_session;
    QString m_peer, m_storage;
    Current m_current;
    Complete m_complete;
    std::vector<PairedIncomingFile> m_files;
    std::size_t m_index{0};
    bool m_started{false};
    QTimer m_timer;
    QElapsedTimer m_activity;
    quint64 m_bytes{0};
};

}  // namespace stsync::desktop
