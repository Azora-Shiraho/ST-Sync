#pragma once

#include <QByteArray>
#include <QString>
#include <cstdint>
#include <memory>
#include <functional>
#include "engine/manifest.hpp"

namespace stsync::desktop {

// A serial staging worker. All NativeReceive/file/lock objects are constructed,
// used and destroyed on its thread. Socket, task store and widgets stay on the
// session thread. One unacknowledged chunk bounds memory independently of peers.
class NativeReceiveWorker {
public:
    enum class Phase { Preparing, Ready, Writing, Finishing, Complete, Cancelled, Failed };
    struct Request {
        QString space, peer, mapping, root;
        ManifestEntry entry;
        std::uint64_t generation{0};
    };
    struct Snapshot {
        Phase phase{Phase::Preparing};
        QString id, path, error;
        quint64 bytes{0}, checked_bytes{0}, total_bytes{0}, written_chunks{0};
        std::uint64_t generation{0};
        bool drained{false};
    };

    explicit NativeReceiveWorker(Request request, std::function<void()> changed = {});
    ~NativeReceiveWorker();
    NativeReceiveWorker(const NativeReceiveWorker&) = delete;
    NativeReceiveWorker& operator=(const NativeReceiveWorker&) = delete;
    Snapshot snapshot() const;
    bool append(QByteArray bytes);
    bool finish();
    void cancel();

private:
    struct Work;
    std::unique_ptr<Work> m_work;
};
}
