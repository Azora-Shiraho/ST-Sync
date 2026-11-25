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
using Job = PairedSyncJournal::Job;
using JobResult = PairedSyncJournal::JobResult;
struct Finalization { JobResult result; bool sealed = false; };

bool safe_field(const QString& value) {
    if (value.isEmpty() || value.size() > 128) return false;
    for (const auto ch : value)
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f) return false;
    return true;
}
bool safe_job(const Job& job) {
    return safe_field(job.peer) && safe_field(job.pair) && safe_field(job.scope) &&
           safe_field(job.mapping) && safe_field(job.jobId) && job.generation > 0 &&
           job.generation <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
}
bool safe_hash(const QString& value) {
    if (value.size() != 64) return false;
    for (const auto ch : value) {
        const auto code = ch.unicode();
        if (!((code >= '0' && code <= '9') || (code >= 'a' && code <= 'f'))) return false;
    }
    return true;
}
p::JsonValue write_job(const Finalization& item) {
    const auto& j = item.result.job;
    const auto text = [](const QString& v) { return p::JsonValue::string(v.toStdString()); };
    p::JsonObject fields{
        {"version", p::JsonValue::integer(1)},
        {"peer", text(j.peer)}, {"pair", text(j.pair)}, {"scope", text(j.scope)},
        {"mapping", text(j.mapping)}, {"job", text(j.jobId)},
        {"before", text(item.result.historyBefore)}, {"after", text(item.result.historyAfter)},
        {"observation", text(item.result.observation)},
        {"partial", p::JsonValue::boolean(item.result.partial)}, {"sealed", p::JsonValue::boolean(item.sealed)}};
    p::set_int64(fields, "generation", static_cast<std::int64_t>(j.generation));
    return p::JsonValue::object(std::move(fields));
}

bool load_job(const QString& file, std::optional<Finalization>& result, QString* error) {
    std::optional<p::JsonValue> row;
    if (!load_object(file, row, error)) return false;
    if (!row) return true;
    const auto get = [&](std::string_view key) {
        const auto* value = row->find(key);
        return value && value->is_string()
            ? QString::fromStdString(std::string(value->as_string())) : QString{};
    };
    const auto generation = p::json_int64(row->find("generation"), -1);
    const auto* partial = row->find("partial");
    const auto* sealed = row->find("sealed");
    Job job{get("peer"), get("pair"), get("scope"), get("mapping"), get("job"),
            generation > 0 ? static_cast<std::uint64_t>(generation) : 0};
    auto before = get("before"), after = get("after"), observation = get("observation");
    if (p::json_int64(row->find("version"), -1) != 1 || !safe_job(job) ||
        !safe_hash(before) || !safe_hash(after) || !safe_hash(observation) || !partial || !partial->is_bool() ||
        !sealed || !sealed->is_bool())
        return fail(error, QStringLiteral("同步结果记录损坏"));
    Finalization value{{std::move(job), std::move(before), std::move(after), std::move(observation), partial->as_bool()},
                      sealed->as_bool()};
    if (write_job(value) != *row)
        return fail(error, QStringLiteral("同步结果记录损坏"));
    result = std::move(value);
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
    std::optional<Finalization> unfinishedJob;
    if (!load_job(QDir(m_directory).filePath(QStringLiteral("finalization.json")), unfinishedJob, error))
        return std::nullopt;
    if (unfinishedJob && !unfinishedJob->sealed) {
        fail(error, QStringLiteral("请先核对上次结果"));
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
    std::optional<Finalization> finalization;
    if (!load_job(directory.filePath(QStringLiteral("finalization.json")), finalization, error)) return false;
    if (finalization && (!finalization->sealed ||
        finalization->result.job.generation >= pending.request.binding.generation))
        return fail(error, QStringLiteral("同步任务已结束或待核对"));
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

bool PairedSyncJournal::seal_job(const JobResult& result,
    const std::function<bool()>& publish, QString* error) const {
    auto lock = lock_directory(m_directory, error);
    if (!lock || !publish || !safe_job(result.job) ||
        !safe_hash(result.historyBefore) || !safe_hash(result.historyAfter) ||
        !safe_hash(result.observation)) return false;
    const QDir dir(m_directory);
    const QString path = dir.filePath(QStringLiteral("finalization.json"));
    std::optional<Pending> apply;
    std::optional<Finalization> prior;
    std::optional<p::JsonValue> generation;
    if (!read_pending(dir.filePath(QStringLiteral("pending.json")), apply, error) ||
        !load_job(path, prior, error) ||
        !load_object(dir.filePath(QStringLiteral("generation.json")), generation, error)) return false;
    if (apply || !generation || p::json_int64(generation->find("last_generation"), -1) !=
        static_cast<std::int64_t>(result.job.generation))
        return fail(error, QStringLiteral("同步结果绑定已变化"));
    if (prior && (prior->result.job.generation == result.job.generation || !prior->sealed)) {
        if (prior->result != result) return fail(error, QStringLiteral("同步结果绑定已变化"));
        if (prior->sealed) return true;
    } else if (!save_object(path, write_job({result, false}), error)) return false;
    if (!publish()) return fail(error, QStringLiteral("无法保存同步历史"));
    return save_object(path, write_job({result, true}), error);
}

std::optional<JobResult> PairedSyncJournal::job_result(const Job& expected,
    const std::function<QString()>& persistedHistory, QString* error) const {
    auto lock = lock_directory(m_directory, error);
    if (!lock) return std::nullopt;
    const auto file = QDir(m_directory).filePath(QStringLiteral("finalization.json"));
    std::optional<Finalization> row;
    if (!safe_job(expected) || !load_job(file, row, error) || !row || row->result.job != expected ||
        !persistedHistory || row->result.historyAfter != persistedHistory()) return std::nullopt;
    // This exact intent was durably recorded before any baseline update. When the
    // expected final fingerprint is already committed, no write is issued again.
    if (!row->sealed && !save_object(file, write_job({row->result, true}), error))
        return std::nullopt;
    return row->result;
}

}  // namespace stsync::desktop
