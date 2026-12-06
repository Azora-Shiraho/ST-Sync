#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>
#include <functional>

#include "engine/profile.hpp"

namespace stsync::desktop {

class NativeSession;

class AttachedExtrasSync final : public QObject {
public:
    using DoneCallback = std::function<void(int uploaded, int downloaded, const QString& error)>;

    explicit AttachedExtrasSync(QObject* parent = nullptr);
    ~AttachedExtrasSync() override;

    bool start(NativeSession& session, const Profile& profile, DoneCallback onDone);
    void cancel();
    bool active() const { return m_active; }

private:
    struct FileEntry {
        QString relPath;     // e.g. "酒馆卡/card.png"
        QString absPath;     // PC absolute path
        qint64 size{0};
        qint64 mtimeMs{0};
        QString sha256;
    };

    struct TransferItem {
        bool toPhone{true};
        QString relPath;
        QString absPath;
        qint64 size{0};
        qint64 mtimeMs{0};
        qint64 offset{0};
    };

    void onMessage(const QJsonObject& msg);
    void stepNext();
    void sendNextPutChunk();
    void requestNextGetChunk();
    void finish(const QString& error = {});

    QPointer<NativeSession> m_session;
    DoneCallback m_onDone;
    QString m_dataSpaceRoot;
    QHash<QString, QString> m_extraRoots;  // topName -> absDir
    QVector<TransferItem> m_queue;
    int m_index{0};
    int m_uploaded{0};
    int m_downloaded{0};
    bool m_active{false};
};

}  // namespace stsync::desktop
