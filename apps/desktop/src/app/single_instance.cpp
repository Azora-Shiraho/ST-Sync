#include "app/single_instance.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFile>
#include <QLocalSocket>
#include "runtime/app_state_paths.hpp"
#include <QThread>
#include <QTimer>
#include <algorithm>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <cerrno>
#endif

namespace stsync::desktop {
#ifndef Q_OS_WIN
namespace {
bool preparePrivateDirectory(const QString& path) {
    const QByteArray native = QFile::encodeName(path);
    if (::mkdir(native.constData(), 0700) != 0 && errno != EEXIST) return false;
    // The creation and no-follow open are atomic; never chmod a symlink target
    // inserted between an existence check and directory creation.
    const int directory = ::open(native.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) return false;
    struct stat status {};
    const bool valid = ::fstat(directory, &status) == 0 && S_ISDIR(status.st_mode) &&
        status.st_uid == ::geteuid() && ::fchmod(directory, 0700) == 0;
    ::close(directory);
    return valid;
}
}
#endif

SingleInstance::SingleInstance(QString stateDirectory, QObject* parent)
    : QObject(parent), m_directory(QDir::cleanPath(std::move(stateDirectory))) {}

SingleInstance::~SingleInstance() {
    m_server.close();
    if (!m_ipcDirectory.isEmpty() && m_lock && m_lock->isLocked()) QDir().rmdir(m_ipcDirectory);
    // Closing the endpoint before releasing the lock prevents a new owner from
    // having its endpoint removed by the previous owner's destruction.
    m_lock.reset();
}

QString SingleInstance::defaultStateDirectory() {
    return QDir(app_state_directory(QStandardPaths::AppLocalDataLocation))
        .filePath(QStringLiteral("desktop-instance"));
}

bool SingleInstance::becomePrimary(QString* error) {
#ifndef Q_OS_WIN
    // macOS ignores UserAccessOption. A private, owner-checked parent directory
    // protects the Unix socket on both macOS and Linux. A short /tmp path avoids
    // the small sockaddr_un path limit even with long home/profile paths.
    if (!preparePrivateDirectory(m_ipcDirectory)) {
        if (error) *error = QStringLiteral("无法建立仅当前用户可访问的窗口唤起通道。");
        m_lock->unlock();
        return false;
    }
#endif
    // Only the holder of the process lock may remove a stale local endpoint.
    QLocalServer::removeServer(m_serverName);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server.listen(m_serverName)) {
        if (error) *error = QStringLiteral("无法创建本机窗口唤起通道：%1").arg(m_server.errorString());
        m_lock->unlock();
        return false;
    }
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (auto* socket = m_server.nextPendingConnection()) {
            socket->setParent(this);
            socket->setReadBufferSize(64);
            auto* timeout = new QTimer(socket);
            timeout->setSingleShot(true);
            connect(timeout, &QTimer::timeout, socket, [socket] { socket->abort(); socket->deleteLater(); });
            timeout->start(2000);
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            const auto receive = [this, socket] {
                if (!socket->canReadLine()) {
                    if (socket->bytesAvailable() >= 64) socket->disconnectFromServer();
                    return;
                }
                if (socket->readLine(64) == QByteArrayLiteral("activate\n")) {
                    emit activationRequested();
                    socket->write(QByteArrayLiteral("activated\n"));
                    socket->flush();
                }
                socket->disconnectFromServer();
            };
            connect(socket, &QLocalSocket::readyRead, socket, receive);
            receive();
        }
    });
    return true;
}

SingleInstance::Result SingleInstance::start(QString* error, int waitMilliseconds) {
    if (error) error->clear();
    if (m_lock) {
        if (error) *error = QStringLiteral("单实例入口不可重复初始化。");
        return Result::Failed;
    }
    if (!QDir::isAbsolutePath(m_directory) || !QDir().mkpath(m_directory)) {
        if (error) *error = QStringLiteral("无法准备本机应用状态目录，未启动第二个实例。");
        return Result::Failed;
    }
    m_directory = QFileInfo(m_directory).canonicalFilePath();
    m_lockPath = QDir(m_directory).filePath(QStringLiteral("owner.lock"));
    QString key = m_directory;
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    m_serverName = QStringLiteral("stsync-desktop-") + QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(32));
#ifndef Q_OS_WIN
    m_ipcDirectory = QStringLiteral("/tmp/") + m_serverName;
    m_serverName = QDir(m_ipcDirectory).filePath(QStringLiteral("activate"));
#endif
    m_lock = std::make_unique<QLockFile>(m_lockPath);
    // A slow or hung live owner is never considered stale just because of age.
    // QLockFile still recovers a lock whose recorded local process has exited.
    m_lock->setStaleLockTime(0);
    QElapsedTimer elapsed;
    elapsed.start();
    const int limit = std::clamp(waitMilliseconds, 0, 10000);
    do {
        if (m_lock->tryLock(0)) return becomePrimary(error) ? Result::Primary : Result::Failed;
        if (m_lock->error() != QLockFile::LockFailedError) {
            if (error) *error = QStringLiteral("无法锁定本机应用状态目录，未启动第二个实例。");
            return Result::Failed;
        }
#ifdef Q_OS_WIN
        qint64 processId = 0;
        QString host, application;
        if (m_lock->getLockInfo(&processId, &host, &application) && processId > 0) {
            AllowSetForegroundWindow(static_cast<DWORD>(processId));
        }
#endif
        QLocalSocket socket;
        socket.connectToServer(m_serverName, QIODevice::ReadWrite);
        const int remaining = std::max(1, limit - static_cast<int>(elapsed.elapsed()));
        if (socket.waitForConnected(std::min(150, remaining))) {
            socket.write(QByteArrayLiteral("activate\n"));
            socket.flush();
            QByteArray response;
            while (elapsed.elapsed() < limit) {
                response += socket.readAll();
                if (response == QByteArrayLiteral("activated\n")) return Result::Activated;
                if (response.size() > 64 || socket.state() == QLocalSocket::UnconnectedState) break;
                socket.waitForReadyRead(std::min(150, std::max(1, limit - static_cast<int>(elapsed.elapsed()))));
            }
            response += socket.readAll();
            if (response == QByteArrayLiteral("activated\n")) return Result::Activated;
        }
        if (elapsed.elapsed() < limit) QThread::msleep(30);
    } while (elapsed.elapsed() < limit);
    if (error) *error = QStringLiteral("ST-Sync 已在运行，但尚未响应窗口唤起。请稍后重试；为保护连接和任务，未启动第二个实例。");
    return Result::Failed;
}

}  // namespace stsync::desktop
