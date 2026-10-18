#include "runtime/native_identity.hpp"

#include <QFile>
#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#include <ncrypt.h>
#include <bcrypt.h>
#include <cstring>
#endif

namespace stsync::desktop {
namespace {
#ifdef Q_OS_WIN
struct Keys {
    NCRYPT_PROV_HANDLE provider{0};
    NCRYPT_KEY_HANDLE key{0};
    PCCERT_CONTEXT certificate{nullptr};
    ~Keys() {
        if (certificate) CertFreeCertificateContext(certificate);
        if (key) NCryptFreeObject(key);
        if (provider) NCryptFreeObject(provider);
    }
};

QByteArray der(unsigned char tag, const QByteArray& value) {
    QByteArray result(1, static_cast<char>(tag));
    if (value.size() < 128) result.append(static_cast<char>(value.size()));
    else {
        QByteArray length;
        for (auto size = value.size(); size > 0; size >>= 8) length.prepend(static_cast<char>(size & 255));
        result.append(static_cast<char>(0x80 | length.size()));
        result += length;
    }
    return result + value;
}

QByteArray integer(QByteArray bytes) {
    while (bytes.size() > 1 && bytes.front() == '\0') bytes.remove(0, 1);
    if (bytes.isEmpty()) bytes.append('\0');
    if ((static_cast<unsigned char>(bytes.front()) & 0x80) != 0) bytes.prepend('\0');
    return der(2, bytes);
}

bool generate(QSslCertificate* certificate, QSslKey* private_key) {
    Keys keys;
    if (NCryptOpenStorageProvider(&keys.provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS ||
        NCryptCreatePersistedKey(keys.provider, &keys.key, NCRYPT_RSA_ALGORITHM, nullptr, 0, 0) != ERROR_SUCCESS)
        return false;
    DWORD bits = 2048;
    DWORD policy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
    if (NCryptSetProperty(keys.key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&bits), sizeof(bits), 0) != ERROR_SUCCESS ||
        NCryptSetProperty(keys.key, NCRYPT_EXPORT_POLICY_PROPERTY, reinterpret_cast<PBYTE>(&policy), sizeof(policy), 0) != ERROR_SUCCESS ||
        NCryptFinalizeKey(keys.key, 0) != ERROR_SUCCESS) return false;
    DWORD length = 0;
    if (!CertStrToNameW(X509_ASN_ENCODING, L"CN=ST-Sync", CERT_X500_NAME_STR, nullptr, nullptr, &length, nullptr)) return false;
    QByteArray subject(static_cast<qsizetype>(length), '\0');
    if (!CertStrToNameW(X509_ASN_ENCODING, L"CN=ST-Sync", CERT_X500_NAME_STR, nullptr,
        reinterpret_cast<BYTE*>(subject.data()), &length, nullptr)) return false;
    CERT_NAME_BLOB name{length, reinterpret_cast<BYTE*>(subject.data())};
    CRYPT_ALGORITHM_IDENTIFIER algorithm{};
    algorithm.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);
    SYSTEMTIME start{}, end{};
    GetSystemTime(&start);
    end = start;
    end.wYear += 5;
    if (end.wMonth == 2 && end.wDay == 29) end.wDay = 28;
    keys.certificate = CertCreateSelfSignCertificate(keys.key, &name, CERT_CREATE_SELFSIGN_NO_KEY_INFO,
        nullptr, &algorithm, &start, &end, nullptr);
    if (!keys.certificate) return false;
    *certificate = QSslCertificate(QByteArray(reinterpret_cast<const char*>(keys.certificate->pbCertEncoded),
        keys.certificate->cbCertEncoded), QSsl::Der);
    DWORD exported = 0;
    if (NCryptExportKey(keys.key, 0, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, nullptr, 0, &exported, 0) != ERROR_SUCCESS ||
        exported > 8192) return false;
    QByteArray blob(static_cast<qsizetype>(exported), '\0');
    if (NCryptExportKey(keys.key, 0, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr,
        reinterpret_cast<PBYTE>(blob.data()), exported, &exported, 0) != ERROR_SUCCESS) return false;
    if (blob.size() < static_cast<qsizetype>(sizeof(BCRYPT_RSAKEY_BLOB))) return false;
    BCRYPT_RSAKEY_BLOB header{};
    std::memcpy(&header, blob.constData(), sizeof(header));
    if (header.Magic != BCRYPT_RSAFULLPRIVATE_MAGIC || header.BitLength != bits ||
        header.cbModulus != 256 || header.cbPrime1 != 128 || header.cbPrime2 != 128 ||
        header.cbPublicExp == 0 || header.cbPublicExp > 4) return false;
    qsizetype offset = sizeof(header);
    const auto take = [&](DWORD size) {
        const auto value = blob.mid(offset, size);
        offset += size;
        return integer(value);
    };
    if (blob.size() != offset + header.cbPublicExp + 2 * header.cbModulus +
        3 * header.cbPrime1 + 2 * header.cbPrime2) return false;
    const auto exponent = take(header.cbPublicExp);
    const auto modulus = take(header.cbModulus);
    const auto prime1 = take(header.cbPrime1), prime2 = take(header.cbPrime2);
    const auto exponent1 = take(header.cbPrime1), exponent2 = take(header.cbPrime2);
    const auto coefficient = take(header.cbPrime1);
    const auto privateExponent = take(header.cbModulus);
    auto encoded = der(0x30, integer({}) + modulus + exponent + privateExponent + prime1 + prime2 +
        exponent1 + exponent2 + coefficient);
    *private_key = QSslKey(encoded, QSsl::Rsa, QSsl::Der);
    SecureZeroMemory(blob.data(), static_cast<SIZE_T>(blob.size()));
    SecureZeroMemory(encoded.data(), static_cast<SIZE_T>(encoded.size()));
    return !certificate->isNull() && !private_key->isNull();
}
#endif
}

bool ensure_native_identity(const QString& path, NativeIdentity* identity, QString* error) {
    if (QFile::exists(path)) return load_native_identity(path, identity, error);
#ifdef Q_OS_WIN
    QSslCertificate certificate;
    QSslKey key;
    if (!generate(&certificate, &key)) {
        if (error) *error = QStringLiteral("Windows 设备密钥生成失败");
        return false;
    }
    if (!create_native_identity(path, certificate, key, error) && !QFile::exists(path)) return false;
    return load_native_identity(path, identity, error);
#else
    Q_UNUSED(identity);
    if (error) *error = QStringLiteral("当前平台尚未提供设备身份生成");
    return false;
#endif
}
}  // namespace stsync::desktop
