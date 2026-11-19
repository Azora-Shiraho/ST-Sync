#pragma once
#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>

namespace stsync::desktop::capture_diagnostic {
// Diagnostic entry points accept only fixed codes and booleans, never source data.
enum class Fault { Binding = 1, Preflight = 2, PageSend = 3, PageReceive = 4, PageValidate = 5,
    NoPage = 6, BeginSend = 7, DrainStarted = 8, DrainClaimed = 9, BrowserState = 10,
    Observe = 11, Qualification = 12 };
namespace detail {
inline void append(const QByteArray& safe) {
    static QMutex mutex;
    QMutexLocker lock(&mutex);
    const auto root = qEnvironmentVariableIsSet("STSYNC_APP_STATE_DIR")
        ? qEnvironmentVariable("STSYNC_APP_STATE_DIR")
        : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    // Best effort only; never create directories, change permissions or affect recovery.
    if (root.isEmpty() || !QDir::isAbsolutePath(root)) return;
    QFile file(QDir(root).filePath(QStringLiteral("capture-diagnostics.log")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Append) && file.size() < 256 * 1024)
        file.write(QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toUtf8() + ' ' + safe + '\n');
}
} // namespace detail
inline void first_fault(Fault fault, bool begin) {
    const int code = static_cast<int>(fault);
    if (code < 1 || code > 12) return;
    detail::append(QByteArray("capture-first code=ST-D") + QByteArray::number(3100 + code)
        + " begin=" + (begin ? "1" : "0"));
}
struct Recovery {
    bool allowed, runner, tasks, reservation, cancelled, browser, grants, mapping, instance;
};
inline void recovery(const Recovery& r) {
    detail::append(QByteArray("capture-recovery allowed=") + (r.allowed ? "1" : "0")
        + " runner=" + (r.runner ? "1" : "0") + " tasks=" + (r.tasks ? "1" : "0")
        + " reservation=" + (r.reservation ? "1" : "0") + " cancelled=" + (r.cancelled ? "1" : "0")
        + " browser=" + (r.browser ? "1" : "0") + " grants=" + (r.grants ? "1" : "0")
        + " mapping=" + (r.mapping ? "1" : "0") + " instance=" + (r.instance ? "1" : "0"));
}
}
