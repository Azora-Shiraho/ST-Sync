#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTextStream>
#include "runtime/native_identity.hpp"
#include "runtime/verification_policy.hpp"

// No listener, socket or child process. Only the public certificate is kept.
int main(int argc, char** argv) {
    using namespace stsync::desktop;
    verification::enable_offline();
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 2 || !QFileInfo(args[1]).isAbsolute() || QFileInfo::exists(args[1])) return 2;
    if (!QDir().mkpath(args[1])) return 2;
    QTemporaryDir temporary;
    if (!temporary.isValid()) return 2;
    NativeIdentity identity;
    QString error;
    const auto before = QDateTime::currentDateTimeUtc();
    if (!ensure_native_identity(temporary.filePath("identity.dpapi"), &identity, &error)) {
        QTextStream(stderr) << error << '\n'; return 1;
    }
    const auto after = QDateTime::currentDateTimeUtc();
    const auto effective = identity.certificate.effectiveDate();
    // X.509 times have second precision. A timestamp outside the call window
    // would indicate generation/conversion error rather than peer clock skew.
    const bool in_window = effective.toSecsSinceEpoch() >= before.toSecsSinceEpoch() &&
                           effective.toSecsSinceEpoch() <= after.toSecsSinceEpoch();
    const bool denied = verification::denied_network.load() == 0 && verification::denied_process.load() == 0;
    QFile certificate(QDir(args[1]).filePath("public-certificate.pem"));
    if (!certificate.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return 2;
    const auto pem = identity.certificate.toPem();
    if (certificate.write(pem) != pem.size()) return 2;
    certificate.close();
    const QJsonObject record{{"beforeUtc", before.toString(Qt::ISODateWithMs)},
        {"afterUtc", after.toString(Qt::ISODateWithMs)}, {"notBeforeUtc", effective.toString(Qt::ISODateWithMs)},
        {"notAfterUtc", identity.certificate.expiryDate().toString(Qt::ISODateWithMs)},
        {"notBeforeWithinGenerationWindow", in_window}, {"noNetworkOrProcessAttempts", denied},
        {"publicCertificateOnly", true}};
    QFile report(QDir(args[1]).filePath("generation.json"));
    if (!report.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return 2;
    report.write(QJsonDocument(record).toJson());
    QTextStream(stdout) << QJsonDocument(record).toJson();
    return in_window && denied ? 0 : 1;
}
