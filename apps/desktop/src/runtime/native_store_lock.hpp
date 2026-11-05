#pragma once

#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QString>
#include <memory>

namespace stsync::desktop {

// Every read/modify/write transaction and bounded share publication uses the
// same OS-visible lock file, including different objects and processes. Never
// break a live process's lock merely because a chunk/read took longer than usual.
inline std::unique_ptr<QLockFile> lock_native_store(const QString& record_path,
                                                   QString* error, int timeout_ms = 1000) {
    if (!QDir().mkpath(QFileInfo(record_path).absolutePath())) {
        if (error) *error = QStringLiteral("无法创建原生记录位置，请检查文件夹权限。");
        return {};
    }
    auto lock = std::make_unique<QLockFile>(record_path + QStringLiteral(".lock"));
    lock->setStaleLockTime(0);
    if (!lock->tryLock(timeout_ms)) {
        if (error) *error = QStringLiteral("原生记录正在被其他操作使用或不可访问，请稍后重试。");
        return {};
    }
    return lock;
}

}  // namespace stsync::desktop
