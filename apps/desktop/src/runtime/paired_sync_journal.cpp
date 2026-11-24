#include "runtime/paired_sync_journal.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>

#include <limits>
#include <memory>

namespace stsync::desktop {
namespace p = stsync::protocol;
namespace {
constexpr int kMaxJournalBytes = 32 * 1024;

bool fail(QString* error, const QString& text) {
    if (error) *error = text;
    return false;
}

std::unique_ptr<QLockFile> lock_directory(const QString& root, QString* error) {
    if (error) error->clear();
    if (!QDir::isAbsolutePath(root) || !QDir().mkpath(root) || QFileInfo(root).isSymLink()) {
        fail(error, QStringLiteral("同步恢复目录不可用"));
        return {};
    }
    auto lock = std::make_unique<QLockFile>(QDir(root).filePath(QStringLiteral("paired.lock")));
    if (!lock->tryLock(0)) {
        fail(error, QStringLiteral("同步恢复记录被占用"));
        return {};
    }
    return lock;
}

bool load_object(const QString& name, std::optional<p::JsonValue>& value, QString* error) {
    QFileInfo info(name);
    if (info.isSymLink() || (info.exists() && !info.isFile()))
        return fail(error, QStringLiteral("同步恢复记录位置无效"));
    if (!info.exists()) return true;
    QFile file(name);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxJournalBytes)
        return fail(error, QStringLiteral("无法读取同步恢复记录"));
    const auto bytes = file.read(kMaxJournalBytes + 1);
    value = p::parse_json(std::string_view(bytes.constData(), bytes.size()));
    if (!value || !value->is_object() || bytes.size() > kMaxJournalBytes)
        return fail(error, QStringLiteral("同步恢复记录损坏"));
    return true;
}

bool save_object(const QString& name, const p::JsonValue& value, QString* error) {
    const auto text = p::write_canonical(value);
    if (text.size() > kMaxJournalBytes) return fail(error, QStringLiteral("同步恢复记录过大"));
    QSaveFile file(name);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(text.data(), static_cast<qint64>(text.size())) != static_cast<qint64>(text.size()) ||
        !file.commit()) return fail(error, QStringLiteral("同步恢复记录保存失败"));
    return true;
}

bool same(const PairedSyncJournal::Pending& a, const PairedSyncJournal::Pending& b) {
    // The envelope belongs to the current authenticated session; the durable
    // binding and operation identity are unchanged when the session reconnects.
    return a.peer == b.peer && a.scope == b.scope && a.target_is_local == b.target_is_local &&
           a.expected_revision == b.expected_revision && a.request.binding == b.request.binding;
}

std::optional<p::JsonValue> encode_pending(const PairedSyncJournal::Pending& pending) {
    if (pending.peer.isEmpty() || pending.peer.size() > 128 || pending.scope.isEmpty() ||
        pending.scope.size() > 128 || pending.request.op != p::PairedSyncOp::kApply ||
        pending.expected_revision > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return std::nullopt;
    auto wire = p::paired_sync_to_json(pending.request);
    if (wire.is_null()) return std::nullopt;
    p::JsonObject row{
        {"version", p::JsonValue::integer(1)},
        {"peer", p::JsonValue::string(pending.peer.toStdString())},
        {"scope", p::JsonValue::string(pending.scope.toStdString())},
        {"target_is_local", p::JsonValue::boolean(pending.target_is_local)},
        {"request", std::move(wire)}};
    p::set_int64(row, "expected_revision", static_cast<std::int64_t>(pending.expected_revision));
    return p::JsonValue::object(std::move(row));
}

bool decode_pending(const p::JsonValue& row, PairedSyncJournal::Pending& pending) {
    const auto* version = row.find("version");
    const auto* peer = row.find("peer");
    const auto* scope = row.find("scope");
    const auto* side = row.find("target_is_local");
    const auto* request = row.find("request");
    const auto revision = p::json_int64(row.find("expected_revision"), -1);
    if (!version || !version->is_int() || version->as_int() != 1 ||
        !peer || !peer->is_string() || !scope || !scope->is_string() || !side || !side->is_bool() ||
        !request || revision < 0 ||
        !p::paired_sync_from_json(*request, p::MessageType::kTaskStatus, pending.request)) return false;
    pending.peer = QString::fromStdString(std::string(peer->as_string()));
    pending.scope = QString::fromStdString(std::string(scope->as_string()));
    pending.target_is_local = side->as_bool();
    pending.expected_revision = static_cast<std::uint64_t>(revision);
    return encode_pending(pending).has_value();
}

bool read_pending(const QString& path, std::optional<PairedSyncJournal::Pending>& result,
                  QString* error) {
    std::optional<p::JsonValue> row;
    if (!load_object(path, row, error)) return false;
    if (!row) return true;
    PairedSyncJournal::Pending pending;
    if (!decode_pending(*row, pending)) return fail(error, QStringLiteral("同步恢复记录内容无效"));
    result = std::move(pending);
    return true;
}
}  // namespace

PairedSyncJournal::PairedSyncJournal(QString directory) : m_directory(std::move(directory)) {}

std::optional<std::uint64_t> PairedSyncJournal::reserve_generation(QString* error) const {
    auto lock = lock_directory(m_directory, error);
    if (!lock) return std::nullopt;
    const QString path = QDir(m_directory).filePath(QStringLiteral("generation.json"));
    std::optional<p::JsonValue> row;
    if (!load_object(path, row, error)) return std::nullopt;
    std::optional<Pending> unfinished;
    if (!read_pending(QDir(m_directory).filePath(QStringLiteral("pending.json")), unfinished, error))
        return std::nullopt;
    if (unfinished) {
        fail(error, QStringLiteral("请先恢复上次同步"));
        return std::nullopt;
    }
    const auto current = row ? p::json_int64(row->find("last_generation"), -1) : 0;
    if (current < 0 || current == std::numeric_limits<std::int64_t>::max()) {
        fail(error, QStringLiteral("同步代次记录无效"));
        return std::nullopt;
    }
    p::JsonObject next;
    p::set_int64(next, "last_generation", current + 1);
    if (!save_object(path, p::JsonValue::object(std::move(next)), error)) return std::nullopt;
    return static_cast<std::uint64_t>(current + 1);
}

bool PairedSyncJournal::store_pending(const Pending& pending, QString* error) const {
    auto lock = lock_directory(m_directory, error);
    if (!lock) return false;
    const auto wire = encode_pending(pending);
    if (!wire) return fail(error, QStringLiteral("同步提交绑定无效"));
    const QDir directory(m_directory);
    const QString path = directory.filePath(QStringLiteral("pending.json"));
    std::optional<Pending> prev;
    if (!read_pending(path, prev, error)) return false;
    if (prev) return same(*prev, pending) || fail(error, QStringLiteral("已有同步恢复待处理"));
    std::optional<p::JsonValue> generation;
    if (!load_object(directory.filePath(QStringLiteral("generation.json")), generation, error)) return false;
    if (!generation || p::json_int64(generation->find("last_generation"), -1) !=
            static_cast<std::int64_t>(pending.request.binding.generation))
        return fail(error, QStringLiteral("同步代次已过期"));
    return save_object(path, *wire, error);
}

std::optional<PairedSyncJournal::Pending> PairedSyncJournal::pending(QString* error) const {
    auto lock = lock_directory(m_directory, error);
    if (!lock) return std::nullopt;
    std::optional<Pending> result;
    if (!read_pending(QDir(m_directory).filePath(QStringLiteral("pending.json")), result, error))
        return std::nullopt;
    return result;
}

bool PairedSyncJournal::clear_pending(const Pending& expected, QString* error) const {
    auto lock = lock_directory(m_directory, error);
    if (!lock) return false;
    const QString path = QDir(m_directory).filePath(QStringLiteral("pending.json"));
    std::optional<Pending> actual;
    if (!read_pending(path, actual, error)) return false;
    if (!actual || !same(*actual, expected)) return fail(error, QStringLiteral("同步恢复绑定已变化"));
    return QFile::remove(path) || fail(error, QStringLiteral("同步恢复记录清理失败"));
}

}  // namespace stsync::desktop
