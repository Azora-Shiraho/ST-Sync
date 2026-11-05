#include "runtime/native_identity.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace stsync::desktop {
namespace {
bool fail(QString* error, const QString& detail) {
    if (error) *error = detail;
    return false;
}

bool protect(const QByteArray& input, QByteArray* output, bool encrypt, QString* error) {
#ifdef Q_OS_WIN
    DATA_BLOB source{static_cast<DWORD>(input.size()),
        reinterpret_cast<BYTE*>(const_cast<char*>(input.constData()))};
    DATA_BLOB destination{};
    const BOOL ok = encrypt
        ? CryptProtectData(&source, L"ST-Sync native identity", nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN, &destination)
        : CryptUnprotectData(&source, nullptr, nullptr, nullptr, nullptr,
                             CRYPTPROTECT_UI_FORBIDDEN, &destination);
    if (!ok) return fail(error, QStringLiteral("系统凭据保护不可用，请核对当前 Windows 账户"));
    *output = QByteArray(reinterpret_cast<const char*>(destination.pbData), destination.cbData);
    SecureZeroMemory(destination.pbData, destination.cbData);
    LocalFree(destination.pbData);
    return true;
#else
    Q_UNUSED(input);
    Q_UNUSED(output);
    Q_UNUSED(encrypt);
    return fail(error, QStringLiteral("当前平台尚未接入原生凭据保护"));
#endif
}

bool save(const QString& path, const NativeIdentity& identity, QString* error) {
    QJsonArray peers;
    for (const auto& peer : identity.peers)
        peers.append(QJsonObject{{"device_id", peer.device_id}, {"sha256", peer.certificate_sha256}});
    const QJsonObject object{{"version", 1},
        {"certificate", QString::fromLatin1(identity.certificate.toPem())},
        {"private_key", QString::fromLatin1(identity.private_key.toPem())}, {"peers", peers}};
    QByteArray encrypted;
    if (!protect(QJsonDocument(object).toJson(QJsonDocument::Compact), &encrypted, true, error)) return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(encrypted) != encrypted.size() || !file.commit())
        return fail(error, QStringLiteral("原生身份原子保存失败"));
    return true;
}
}

QString native_device_id(const QSslCertificate& certificate) {
    if (certificate.isNull()) return {};
    return QString::fromLatin1(QCryptographicHash::hash(certificate.publicKey().toDer(),
        QCryptographicHash::Sha256).toHex());
}

QString NativeIdentity::device_id() const { return native_device_id(certificate); }

QString native_fingerprint(const QSslCertificate& certificate) {
    return QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex());
}

bool create_native_identity(const QString& path, const QSslCertificate& certificate,
                            const QSslKey& key, QString* error) {
    if (!QFileInfo(path).isAbsolute() || certificate.isNull() || key.isNull() ||
        certificate.publicKey().algorithm() != QSsl::Rsa || key.algorithm() != QSsl::Rsa ||
        key.type() != QSsl::PrivateKey || certificate.expiryDate() <= QDateTime::currentDateTimeUtc() ||
        certificate.effectiveDate() > QDateTime::currentDateTimeUtc())
        return fail(error, QStringLiteral("原生身份路径、证书或私钥无效"));
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return fail(error, QStringLiteral("原生身份目录不可用"));
    QLockFile lock(path + ".lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) return fail(error, QStringLiteral("原生身份正被其它进程使用"));
    if (QFile::exists(path)) return fail(error, QStringLiteral("原生身份已存在，请读取或显式处理身份变更"));
    return save(path, NativeIdentity{certificate, key, {}}, error);
}

bool load_native_identity(const QString& path, NativeIdentity* identity, QString* error) {
    if (!identity || !QFileInfo(path).isAbsolute()) return fail(error, QStringLiteral("原生身份参数无效"));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024)
        return fail(error, QStringLiteral("原生身份不存在或超出上限"));
    QByteArray plain;
    if (!protect(file.readAll(), &plain, false, error)) return false;
    const auto object = QJsonDocument::fromJson(plain).object();
    const QSslCertificate cert(object.value("certificate").toString().toLatin1());
    const QSslKey key(object.value("private_key").toString().toLatin1(), cert.publicKey().algorithm());
    if (object.value("version").toInt() != 1 || cert.isNull() || key.isNull() ||
        !object.value("peers").isArray()) return fail(error, QStringLiteral("原生身份记录损坏"));
    NativeIdentity loaded{cert, key, {}};
    const auto validHash = [](const QString& value) {
        return value.size() == 64 && QByteArray::fromHex(value.toLatin1()).toHex() == value.toLatin1();
    };
    for (const auto& value : object.value("peers").toArray()) {
        const auto peer = value.toObject();
        const NativePeer item{peer.value("device_id").toString(), peer.value("sha256").toString()};
        if (!validHash(item.device_id) || !validHash(item.certificate_sha256) ||
            loaded.peers.contains(item.device_id)) return fail(error, QStringLiteral("配对记录损坏"));
        loaded.peers.insert(item.device_id, item);
    }
    *identity = loaded;
    return true;
}

bool remember_native_peer(const QString& path, const QSslCertificate& peer,
                          bool local_confirmed, bool remote_confirmed, QString* error) {
    if (!local_confirmed || !remote_confirmed || peer.isNull())
        return fail(error, QStringLiteral("配对需要双方确认身份指纹"));
    QLockFile lock(path + ".lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) return fail(error, QStringLiteral("原生身份正被其它进程使用"));
    NativeIdentity identity;
    if (!load_native_identity(path, &identity, error)) return false;
    const auto id = native_device_id(peer);
    const auto pin = native_fingerprint(peer);
    if (id == identity.device_id()) return fail(error, QStringLiteral("不能与本机身份配对"));
    if (identity.peers.contains(id) && identity.peers.value(id).certificate_sha256 != pin)
        return fail(error, QStringLiteral("设备证书已变化，请撤销旧配对后重新核验"));
    identity.peers.insert(id, {id, pin});
    return save(path, identity, error);
}

bool forget_native_peer(const QString& path, const QString& device_id, QString* error) {
    QLockFile lock(path + ".lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) return fail(error, QStringLiteral("原生身份正被其它进程使用"));
    NativeIdentity identity;
    if (!load_native_identity(path, &identity, error)) return false;
    identity.peers.remove(device_id);
    return save(path, identity, error);
}
}  // namespace stsync::desktop
