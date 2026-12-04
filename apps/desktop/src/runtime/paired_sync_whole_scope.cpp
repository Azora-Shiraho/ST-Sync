#include "runtime/paired_sync_whole_scope.hpp"

#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QSaveFile>
#include <algorithm>

#include "engine/toolchain.hpp"
#include "stsync/core/content.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/protocol/json.hpp"

namespace stsync::desktop {
namespace p = stsync::protocol;
namespace {
namespace fs = std::filesystem;

QString digest(const p::JsonArray& fields) {
    return QString::fromStdString(core::ContentDigest::from_bytes(
        p::write_canonical(p::JsonValue::array(fields))).hex);
}
p::JsonValue field(const QString& s) { return p::JsonValue::string(s.toStdString()); }

QString grant_key(const QString& peer, const QString& instance) {
    if (peer.isEmpty() || peer.size() > 128 || instance.isEmpty() || instance.size() > 128) return {};
    return digest({p::JsonValue::string(std::string(kWholeTavernDataScope)), field(peer), field(instance)});
}

std::shared_ptr<const LiveSourceDirectory> checked_tavern_root(const QString& dataRoot) {
    const QFileInfo info(dataRoot);
    if (!QDir::isAbsolutePath(dataRoot) || !info.isDir() || info.isSymLink()) return {};
    if (!sameWholeScopePath(dataRoot, info.canonicalFilePath())) return {};
    const fs::path absolute = path_from_utf8(dataRoot.toStdString()).lexically_normal();
    if (!absolute.is_absolute() || absolute == absolute.root_path()) return {};
    // New expected scope is the app's explicit data root; the leaf passed in
    // may not be a root chosen by the peer or the legacy default account.
    if (info.fileName().compare(QStringLiteral("default-user"), Qt::CaseInsensitive) == 0) return {};
    fs::path location = absolute.root_path();
    for (const auto& piece : absolute.relative_path()) {
        location /= piece;
        if (!LiveSourceDirectory::capture(location)) return {};
    }
    auto pinned = LiveSourceDirectory::capture(absolute);
    // Do not issue or reuse Windows apply authority from a pathname or an
    // unsupported platform that lacks this persistent directory token.
    return pinned && pinned->native_identity() ? pinned : nullptr;
}

QString object_identity(const LiveSourceDirectory& pinned) {
    auto id = pinned.native_identity();
    if (!id) return {};
    const auto object = std::string(reinterpret_cast<const char*>(id->file_id.data()), id->file_id.size());
    return digest({field(QString::fromStdWString(id->volume_guid_root)),
        p::JsonValue::string(std::to_string(id->volume_serial)),
        p::JsonValue::string(core::ContentDigest::from_bytes(object).hex)});
}

QString grant_identity_file(const QString& root, const QString& key) {
    return QDir(root).filePath(QStringLiteral("identity-%1.json").arg(key));
}

bool persist_identity(const QString& file, const QString& token, const QString& identity) {
    QSaveFile out(file);
    out.setDirectWriteFallback(false);
    const auto record = p::write_canonical(p::JsonValue::array({field(token), field(identity)}));
    return !token.isEmpty() && !identity.isEmpty() && out.open(QIODevice::WriteOnly) &&
           out.write(record.data(), static_cast<qint64>(record.size())) == static_cast<qint64>(record.size()) && out.commit();
}

bool matches_identity(const QString& file, const QString& token, const QString& identity) {
    const QFileInfo info(file);
    QFile input(file);
    if (token.isEmpty() || identity.isEmpty() || !info.isFile() || info.isSymLink() ||
        !input.open(QIODevice::ReadOnly) || input.size() > 4096) return false;
    const auto bytes = input.read(4097);
    const auto row = p::parse_json(std::string_view(bytes.constData(), bytes.size()));
    return row && row->is_array() && row->size() == 2 && row->at(0) == field(token) && row->at(1) == field(identity);
}

bool fail(QString* error, const QString& msg) {
    if (error) *error = msg;
    return false;
}
}  // namespace

QString canonicalWholeDataRoot(const std::filesystem::path& instanceDirectory,
                               const std::filesystem::path& dataDirectory) {
    const auto effective = !dataDirectory.empty() ? dataDirectory : (instanceDirectory / "data");
    return QDir::toNativeSeparators(
        QFileInfo(QString::fromStdString(path_to_utf8(effective))).canonicalFilePath());
}

bool sameWholeScopePath(const QString& a, const QString& b) {
#ifdef _WIN32
    return QDir::cleanPath(a).compare(QDir::cleanPath(b), Qt::CaseInsensitive) == 0;
#else
    return QDir::cleanPath(a) == QDir::cleanPath(b);
#endif
}

PairedWholeScopeStore::PairedWholeScopeStore(QString root)
    : m_root(QDir(root).filePath(QStringLiteral("paired-whole-scope-v1"))),
      m_grants(std::make_shared<NativeShareStore>(m_root)) {}

bool PairedWholeScopeStore::grant(const QString& peer, const QString& instance,
    const QString& explicitDataRoot, QString* error) {
    const auto key = grant_key(peer, instance);
    const auto root = checked_tavern_root(explicitDataRoot);
    if (key.isEmpty() || !root || !QDir::isAbsolutePath(m_root))
        return fail(error, QStringLiteral("整实例资料根不可用"));
    const auto identity = object_identity(*root);
    if (identity.isEmpty()) return fail(error, QStringLiteral("整实例资料根不可用"));
    NativeShareMapping assigned;
    if (!m_grants->grant(key, explicitDataRoot, &assigned, error)) return false;
    if (!root->matches(path_from_utf8(explicitDataRoot.toStdString()).lexically_normal()) ||
        !persist_identity(grant_identity_file(m_root, key), assigned.grant_token, identity))
        return fail(error, QStringLiteral("无法保存整实例授权"));
    return true;
}

bool PairedWholeScopeStore::revoke(const QString& peer, const QString& instance, QString* error) {
    const auto key = grant_key(peer, instance);
    return !key.isEmpty() ? m_grants->revoke(key, error) :
        fail(error, QStringLiteral("设备授权不可用"));
}

std::optional<PairedWholeScopeStore::Scope> PairedWholeScopeStore::resolve(
    const QString& peer, const QString& instance, const QString& explicitDataRoot, QString* error) const {
    const auto key = grant_key(peer, instance);
    if (key.isEmpty() || !QDir::isAbsolutePath(m_root)) {
        fail(error, QStringLiteral("设备授权不可用"));
        return std::nullopt;
    }
    const auto permit = m_grants->authorize(key,error);
#ifdef _WIN32
    const bool sameRoot = permit &&
        QDir::cleanPath(permit->mapping().root_path).compare(QDir::cleanPath(explicitDataRoot), Qt::CaseInsensitive) == 0;
#else
    const bool sameRoot = permit &&
        QDir::cleanPath(permit->mapping().root_path) == QDir::cleanPath(explicitDataRoot);
#endif
    if (!permit || permit->mapping().grant_token.isEmpty() || !sameRoot)
        return std::nullopt;
    auto pinned = checked_tavern_root(explicitDataRoot);
    if (!pinned) {
        fail(error, QStringLiteral("整实例资料根不可用"));
        return std::nullopt;
    }
    const auto identity = object_identity(*pinned);
    if (!matches_identity(grant_identity_file(m_root, key), permit->mapping().grant_token, identity)) {
        fail(error, QStringLiteral("整实例资料根已更换"));
        return std::nullopt;
    }
    const auto rootId = digest({p::JsonValue::string(std::string(kWholeTavernDataScope)),field(peer),field(instance),
        field(permit->mapping().root_id), field(permit->mapping().grant_token), field(identity)});
    return Scope{peer, instance, explicitDataRoot, permit->mapping().mapping_id, rootId, std::move(pinned)};
}

bool PairedWholeScopeStore::stillCurrent(const Scope& expected) const {
    const auto fresh = resolve(expected.peer, expected.instance, expected.absoluteDataRoot, nullptr);
    return fresh && expected.pinnedRoot &&
        expected.pinnedRoot->matches(path_from_utf8(expected.absoluteDataRoot.toStdString()).lexically_normal()) &&
        fresh->mappingId == expected.mappingId && fresh->rootId == expected.rootId;
}

std::optional<std::string> fromWholeDataWirePath(std::string_view wire) {
    if (!wire.starts_with("data/")) return std::nullopt;
    const auto path = wire.substr(5);
    if (path.find('\\') != std::string_view::npos) return std::nullopt;
    const auto check = core::normalize_relative_path(path, core::PathRules::windows());
    if (!check.ok() || check.path.value != path || wire.size() > p::kMaxPathBytes) return std::nullopt;
    return std::string(path);
}
std::optional<std::string> toWholeDataWirePath(std::string_view relative) {
    auto wire = "data/" + std::string(relative);
    return fromWholeDataWirePath(wire) ? std::optional(std::move(wire)) : std::nullopt;
}

}  // namespace stsync::desktop
