#pragma once

#include <QObject>
#include <QLocalServer>
#include <QLockFile>
#include <QString>
#include <memory>

namespace stsync::desktop {

// One owner per OS user, independent of executable path, profile and LAN port.
// The lock is acquired before settings, identity, windows or services exist.
class SingleInstance final : public QObject {
    Q_OBJECT
public:
    enum class Result { Primary, Activated, Failed };
    explicit SingleInstance(QString stateDirectory, QObject* parent = nullptr);
    ~SingleInstance() override;
    Result start(QString* error = nullptr, int waitMilliseconds = 5000);
    static QString defaultStateDirectory();
    QString serverName() const { return m_serverName; }
    QString lockPath() const { return m_lockPath; }

signals:
    void activationRequested();

private:
    bool becomePrimary(QString* error);
    QString m_directory;
    QString m_lockPath;
    QString m_serverName;
    QString m_ipcDirectory;
    std::unique_ptr<QLockFile> m_lock;
    QLocalServer m_server;
};

}  // namespace stsync::desktop
