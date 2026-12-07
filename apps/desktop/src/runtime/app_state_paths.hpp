#pragma once

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QtLogging>
#include <cstdlib>

namespace stsync::desktop {

// Windows known-folder resolution does not follow APPDATA overrides. Keep an
// explicit application root for isolated, fully operational candidate runs.
inline QString app_state_directory(QStandardPaths::StandardLocation location) {
    if (!qEnvironmentVariableIsSet("STSYNC_APP_STATE_DIR"))
        return QStandardPaths::writableLocation(location);
    const QString root = qEnvironmentVariable("STSYNC_APP_STATE_DIR");
    const QFileInfo info(root);
    if (root.isEmpty() || !QDir::isAbsolutePath(root) ||
        (info.exists() && !info.isDir())) {
        qCritical("STSYNC_APP_STATE_DIR must name an absolute directory; refusing user-state fallback.");
        std::exit(EXIT_FAILURE);
    }
    return QDir::cleanPath(root);
}

inline QString default_tavern_install_root() {
    return QDir::cleanPath(
        QDir(app_state_directory(QStandardPaths::AppLocalDataLocation))
            .filePath(QStringLiteral("tavern-space")));
}

} // namespace stsync::desktop
