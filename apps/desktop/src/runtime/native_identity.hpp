#pragma once

#include <QMap>
#include <QSslCertificate>
#include <QSslKey>
#include <QString>

namespace stsync::desktop {

struct NativePeer {
    QString device_id;
    QString certificate_sha256;
};

struct NativeIdentity {
    QSslCertificate certificate;
    QSslKey private_key;
    QMap<QString, NativePeer> peers;
    QString device_id() const;
};

QString native_device_id(const QSslCertificate& certificate);
QString native_fingerprint(const QSslCertificate& certificate);

// Windows account-bound DPAPI; unsupported platforms fail closed.
// Provisioning is explicit: a missing/corrupt store never rotates identity.
bool create_native_identity(const QString& path, const QSslCertificate& certificate,
                            const QSslKey& key, QString* error);
bool load_native_identity(const QString& path, NativeIdentity* identity, QString* error);
// Generate an ephemeral CNG key/certificate and immediately protect with DPAPI.
// Existing records are loaded; corruption never creates a replacement identity.
bool ensure_native_identity(const QString& path, NativeIdentity* identity, QString* error);
bool remember_native_peer(const QString& path, const QSslCertificate& peer,
                          bool local_confirmed, bool remote_confirmed, QString* error);
bool forget_native_peer(const QString& path, const QString& device_id, QString* error);

}  // namespace stsync::desktop
