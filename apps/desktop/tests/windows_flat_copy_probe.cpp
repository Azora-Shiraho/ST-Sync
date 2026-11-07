// Windows fixture-only actual-copy probe. No arguments or user roots accepted.
// Timings are warm-cache observations, not a production or native-safety claim.
#include "bootstrap_test_access.hpp"
#if !defined(_WIN32) || !defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
#error "This probe requires Windows and the isolated flat-copy candidate."
#endif
#if defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE) || defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "The comparison requires the same ordinary QFile stamp reader on both paths."
#endif
#include "stsync/core/sha256.hpp"
#include "stsync/protocol/json.hpp"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace stsync::desktop;
constexpr qint64 safety_limit_ms = 15000;
constexpr qint64 large_limit_ms = 60000;
constexpr qint64 fixed_mtime_ms = 1700000000000LL;
struct CheckFailure {};
struct File { QString path; QByteArray bytes; QString category; bool excluded{}; };
struct Case {
    QString name;
    int count{};
    QString action;
    QString phase;
    bool reverse{};
};
struct Run {
    QJsonObject json;
    QJsonArray failures;
    QString fingerprint;
    int checks{};
    void check(bool ok, const char* stage) {
        ++checks;
        if (!ok) {
            if (failures.size() < 16) failures.append(QString::fromLatin1(stage));
            throw CheckFailure{};
        }
    }
};
QString hash(const QByteArray& bytes) {
    return QString::fromStdString(stsync::core::sha256_hex(bytes.constData(), static_cast<std::size_t>(bytes.size())));
}
QByteArray canonical(const QJsonObject& object) {
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    const auto parsed = stsync::protocol::parse_json(bytes.toStdString());
    return parsed ? QByteArray::fromStdString(stsync::protocol::write_canonical(*parsed)) : QByteArray{};
}
bool write(const QString& root, const File& item) {
    const auto name = QDir(root).filePath(item.path);
    if (!QDir().mkpath(QFileInfo(name).absolutePath())) return false;
    QFile file(name);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(item.bytes) != item.bytes.size() ||
        !file.flush() || !file.setFileTime(QDateTime::fromMSecsSinceEpoch(fixed_mtime_ms), QFileDevice::FileModificationTime)) return false;
    file.close();
    return file.error() == QFileDevice::NoError;
}
QByteArray read(const QString& path, Run& run) {
    QFile file(path);
    run.check(file.open(QIODevice::ReadOnly), "fixture_read_open");
    const auto bytes = file.readAll();
    run.check(file.error() == QFileDevice::NoError, "fixture_read");
    file.close();
    return bytes;
}
std::vector<File> files_for(const Case& item) {
    std::vector<File> files;
    if (item.count > 0) {
        for (int i = 0; i < item.count - 1; ++i)
            files.push_back({QStringLiteral("item-%1.txt").arg(i, 5, 10, QLatin1Char('0')), QByteArray("x"), "other"});
        files.push_back({"server.js", {}, "source"});
    } else {
        files = {{"server.js", "original", "source"}, {"package.json", "{}", "source"},
            {"config.yaml", "config", "other"}, {"empty.bin", {}, "other"},
            {QString::fromUtf8("\xe8\xa7\x92\xe8\x89\xb2.bin"), QByteArray("\0\xff\r\n", 4), "other"},
            {"node_modules/deep/cache.bin", "excluded", {}, true}};
    }
    if (item.action == "nested" || item.phase == "directory_metadata")
        files.push_back({"data/profile.json", "profile", "user_data"});
    return files;
}
QJsonObject prepare_for(const Case& item) {
    QJsonObject prepare{{"job_id", "flat-copy-fixture"}, {"source_relative", ""},
        {"categories", QJsonArray{"source", "user_data", "plugins", "other"}},
        {"max_bytes", "1048576"}, {"max_file_bytes", "1048576"}};
    if (item.action == "category") prepare["categories"] = QJsonArray{"source"};
    if (item.action == "total_budget") prepare["max_bytes"] = "1";
    if (item.action == "file_budget") prepare["max_file_bytes"] = "1";
    return prepare;
}
QJsonArray expected_rules() {
    // Fixed oracle, deliberately independent of the production rule helper.
    return QJsonArray{
        QJsonObject{{"pattern", ".stsync"}, {"reason", "sync_metadata"}},
        QJsonObject{{"pattern", "_sync-report"}, {"reason", "sync_report"}},
        QJsonObject{{"pattern", ".git"}, {"reason", "git_worktree"}},
        QJsonObject{{"pattern", "__pycache__"}, {"reason", "rebuildable_cache"}},
        QJsonObject{{"pattern", ".cache"}, {"reason", "rebuildable_cache"}},
        QJsonObject{{"pattern", "node_modules"}, {"reason", "dependency_tree"}}};
}
QJsonObject expected_row(const File& item, quint64 index) {
    return {{"path", item.path}, {"size_bytes", QString::number(item.bytes.size())},
        {"digest", "sha256:" + hash(item.bytes)}, {"category", item.category},
        {"object_id", hash(item.path.toUtf8())}, {"entry_id", QString::number(index)}};
}
QString validate_complete(NativeBootstrapSource& source, const NativeShareMapping& mapping,
                          const QString& snapshot, const QString& index_root,
                          const QJsonObject& prepare, const std::vector<File>& files, Run& run) {
    std::vector<File> included;
    int excluded = 0;
    for (const auto& file : files) { if (file.excluded) ++excluded; else included.push_back(file); }
    // Fixture names have no case-fold collisions; UTF-8 order is the oracle.
    std::sort(included.begin(), included.end(), [](const File& a, const File& b) { return a.path.toUtf8() < b.path.toUtf8(); });
    QJsonArray entries;
    QByteArray index_bytes, payload_identity, manifest_identity, page_identity;
    quint64 total = 0;
    QJsonObject counts{{"source", "0"}, {"user_data", "0"}, {"plugins", "0"}, {"other", "0"}}, sizes = counts;
    for (std::size_t i = 0; i < included.size(); ++i) {
        const auto& file = included[i];
        const auto row = expected_row(file, static_cast<quint64>(i));
        entries.append(row); index_bytes += canonical(row) + '\n';
        total += static_cast<quint64>(file.bytes.size());
        counts[file.category] = QString::number(counts[file.category].toString().toULongLong() + 1);
        sizes[file.category] = QString::number(sizes[file.category].toString().toULongLong() + static_cast<quint64>(file.bytes.size()));
    }
    auto categories = prepare["categories"].toArray();
    QStringList category_names; for (const auto& value : categories) category_names.append(value.toString());
    category_names.sort(); categories = {}; for (const auto& value : category_names) categories.append(value);
    const QJsonObject scope{{"source_relative", ""}, {"categories", categories},
        {"mapping_id", mapping.mapping_id}, {"root_id", mapping.root_id}};
    QString error;
    for (quint64 cursor = 0; cursor < static_cast<quint64>(included.size()); cursor += 32) {
        QJsonObject actual;
        run.check(source.page(mapping, snapshot, cursor, &actual, &error), "page_success");
        QJsonArray chunk;
        const auto next = std::min(cursor + 32, static_cast<quint64>(included.size()));
        for (auto i = cursor; i < next; ++i) chunk.append(entries[static_cast<qsizetype>(i)]);
        QJsonObject expected{{"storage_version", 2}, {"job_id", prepare["job_id"]},
            {"scope_digest", "sha256:" + hash(canonical(scope))}, {"index_digest", "sha256:" + hash(index_bytes)},
            {"root_id", mapping.root_id}, {"mapping_id", mapping.mapping_id}, {"snapshot_id", snapshot},
            {"total_files", QString::number(included.size())}, {"total_bytes", QString::number(total)},
            {"excluded_entries", QString::number(excluded)}, {"state", "private_copy"}, {"publishable", false},
            {"cursor", QString::number(cursor)}, {"next_cursor", QString::number(next)},
            {"more", next < static_cast<quint64>(included.size())}, {"entries", chunk}};
        run.check(actual == expected, "page_exact_fixture_oracle");
        // These fields were checked above against this run's grant and UUID.
        for (const auto* key : {"root_id", "mapping_id", "scope_digest", "snapshot_id"}) actual.remove(key);
        page_identity += canonical(actual) + '\n';
    }
    for (std::size_t i = 0; i < included.size(); ++i) {
        const auto& expected = included[i];
        ManifestEntry entry;
        run.check(source.entry(mapping, snapshot, static_cast<quint64>(i), &entry, &error), "manifest_success");
        run.check(entry.path == expected.path.toUtf8().toStdString() &&
            entry.size_bytes == static_cast<quint64>(expected.bytes.size()) && entry.digest == hash(expected.bytes).toStdString() &&
            entry.mtime_ns == static_cast<quint64>(fixed_mtime_ms) * 1000000 &&
            entry.kind == ManifestEntryKind::kFile && !entry.managed_program, "manifest_exact_fixture_oracle");
        manifest_identity += canonical(QJsonObject{{"path", expected.path}, {"mtime_ns", QString::number(entry.mtime_ns)},
            {"digest", QString::fromStdString(entry.digest)}, {"size_bytes", QString::number(entry.size_bytes)}}) + '\n';
        QFile payload;
        run.check(source.open_snapshot(mapping, snapshot, static_cast<quint64>(i), &payload, &error), "payload_open");
        const auto bytes = payload.readAll();
        const bool equal = payload.error() == QFileDevice::NoError && bytes == expected.bytes;
        payload.close();
        run.check(equal, "payload_exact_fixture_bytes");
        payload_identity += hash(bytes).toLatin1() + '\n';
    }
    QJsonObject actual_summary;
    run.check(source.summary(mapping, snapshot, &actual_summary, &error), "summary_success");
    bool free_ok = false;
    const auto free_bytes = actual_summary["source_free_bytes_after_snapshot"].toString().toLongLong(&free_ok);
    run.check(free_ok && free_bytes >= 64LL * 1024 * 1024, "fresh_free_space_reserve");
    QJsonObject expected_summary{{"default_exclusion_rules", expected_rules()}, {"category_files", counts}, {"category_bytes", sizes},
        {"excluded_roots", QString::number(excluded)}, {"excluded_details", "exclusions.jsonl"},
        {"source_snapshot_bytes", QString::number(total)}, {"source_directories_verified", files.back().path == "data/profile.json" ? "1" : "0"},
        {"source_min_free_reserve_bytes", "67108864"}, {"source_free_bytes_after_snapshot", QString::number(free_bytes)},
        {"receiver_budget_bytes", prepare["max_bytes"]}, {"receiver_file_budget_bytes", prepare["max_file_bytes"]},
        {"source_space_policy", "payload_plus_index_and_filesystem_overhead_checked_incrementally"},
        {"plugin_activation", "never"}, {"association_policy", "all_nondefault_content_required"},
        {"live_transaction_consistency_proven", false}, {"publishable", false},
        {"consistency", "private_copy_with_rescan_not_live_transaction_snapshot"}};
    run.check(actual_summary == expected_summary, "summary_exact_fixture_oracle");
    actual_summary.remove("source_free_bytes_after_snapshot");
    const auto exclusion_bytes = read(QDir(index_root).filePath(snapshot + "/exclusions.jsonl"), run);
    const QByteArray expected_exclusions = excluded ? QJsonDocument(QJsonObject{{"path", "node_modules"}, {"rule", "node_modules"},
        {"reason", "rebuildable_or_local_metadata"}}).toJson(QJsonDocument::Compact) + '\n' : QByteArray{};
    run.check(exclusion_bytes == expected_exclusions, "exclusions_exact_fixture_bytes");
    run.json["files"] = static_cast<int>(included.size());
    run.json["bytes"] = static_cast<double>(total);
    run.json["index_digest"] = "sha256:" + hash(index_bytes);
    return hash(page_identity + manifest_identity + payload_identity + canonical(actual_summary) + exclusion_bytes);
}
void validate_rejected(NativeBootstrapSource& source, const NativeShareMapping& mapping,
                       const QString& snapshot, Run& run) {
    QString error;
    const QJsonObject sentinel{{"sentinel", "unchanged"}};
    QJsonObject page = sentinel, summary = sentinel;
    run.check(!source.page(mapping, snapshot, 0, &page, &error) && page == sentinel, "rejected_page_unchanged");
    run.check(!source.summary(mapping, snapshot, &summary, &error) && summary == sentinel, "rejected_summary_unchanged");
    ManifestEntry entry; entry.path = "sentinel"; entry.digest = "unchanged"; entry.size_bytes = 7; entry.mtime_ns = 9;
    run.check(!source.entry(mapping, snapshot, 0, &entry, &error) && entry.path == "sentinel" &&
        entry.digest == "unchanged" && entry.size_bytes == 7 && entry.mtime_ns == 9, "rejected_manifest_unchanged");
    QFile payload("sentinel");
    run.check(!source.open_snapshot(mapping, snapshot, 0, &payload, &error) && !payload.isOpen() &&
        payload.fileName() == "sentinel", "rejected_payload_unchanged");
}
bool expected_complete(const Case& item, bool native) {
    return item.action.isEmpty() || item.action == "excluded_mutation" || item.action == "cancel_after_claim" ||
        ((item.action == "nested" || item.action == "identity_replace") && !native);
}
bool corrupt_ordinal(const QString& directory, const QString& action) {
    const auto path_for = [&](const char* name) {
        const auto key = hash(QByteArray(name));
        return QDir(directory).filePath("keys/" + key.left(2) + "/" + key);
    };
    QFile first(path_for("server.js")), second(path_for("package.json"));
    if (!first.open(QIODevice::ReadOnly) || !second.open(QIODevice::ReadOnly)) return false;
    auto object = QJsonDocument::fromJson(first.readAll()).object();
    const auto other = QJsonDocument::fromJson(second.readAll()).object();
    first.close(); second.close();
    if (!object.contains("windows_flat_ordinal") || !other.contains("windows_flat_ordinal")) return false;
    if (action == "ordinal_duplicate") object["windows_flat_ordinal"] = other["windows_flat_ordinal"];
    else if (action == "ordinal_missing") object.remove("windows_flat_ordinal");
    else object["windows_flat_ordinal"] = action == "ordinal_range" ? "1000000" : "01";
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (!first.open(QIODevice::WriteOnly | QIODevice::Truncate) || first.write(bytes) != bytes.size() || !first.flush()) return false;
    first.close(); return true;
}
bool mutate(const QString& root, const QString& action, std::vector<File>& expected) {
    const auto server = QDir(root).filePath("server.js");
    if (action == "add") { expected.push_back({"new.txt", "new", "other"}); return write(root, expected.back()); }
    if (action == "remove") {
        if (!QFile::remove(server)) return false;
        std::erase_if(expected, [](const File& file) { return file.path == "server.js"; }); return true;
    }
    if (action == "new_directory") return QDir().mkdir(QDir(root).filePath("unexpected"));
    if (action == "excluded_mutation") {
        for (auto& file : expected) if (file.excluded) { file.bytes = "changed excluded"; return write(root, file); }
        return false;
    }
    if ((action == "replace" || action == "identity_replace") && !QFile::remove(server)) return false;
    for (auto& file : expected) if (file.path == "server.js") {
        if (action != "identity_replace")
            file.bytes = action == "same_size_hash" || action == "replace" ? "modified" : "changed length";
        return write(root, file);
    }
    return false;
}
bool cleanup_fixture(QTemporaryDir& fixture) {
    // All NativeBootstrapSource instances and QFile payload readers must be
    // destroyed before this is called. Only this run's generated root is used.
    {
        QDirIterator it(fixture.path(), QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (it.hasNext()) { it.next(); if (!it.fileInfo().isSymLink()) QFile::setPermissions(it.filePath(), QFile::ReadOwner | QFile::WriteOwner); }
    }
    const auto root = fixture.path();
    return fixture.remove() && !QFileInfo::exists(root);
}
Run run_case(const Case& item, bool native, int ordinal) {
    Run run;
    const qint64 limit = item.count == 5002 ? large_limit_ms : safety_limit_ms;
    run.json = {{"case", item.name}, {"backend", native ? "flat" : "qfile"}, {"ordinal", ordinal},
        {"creation_order", item.reverse ? "reverse" : "forward"}, {"limit_ms", static_cast<double>(limit)},
        {"expected_complete", expected_complete(item, native)}, {"stamp_mode", "qfile"}, {"status", "failed"}};
    QTemporaryDir fixture(QDir::tempPath() + "/stsync-flat-copy-probe-XXXXXX");
    fixture.setAutoRemove(false);
    QElapsedTimer total; total.start();
    qint64 done_ms = -1, validation_ms = 0, release_ms = 0;
    bool timeout = false, injected = false, worker_done = false, directory_checkpoint = false;
    qint64 sort_begin_ms = -1, verify_begin_ms = -1, claim_ms = -1;
    try {
        run.check(fixture.isValid(), "fixture_create");
        const auto source_root = QDir(fixture.path()).filePath("source");
        const auto index_root = QDir(fixture.path()).filePath("index");
        auto files = files_for(item);
        auto creation = files;
        if (item.reverse) std::reverse(creation.begin(), creation.end());
        for (const auto& file : creation) run.check(write(source_root, file), "fixture_write");
        run.check(write(fixture.path(), {"outside/sentinel.bin", "outside retained", {}}), "sentinel_write");
        NativeShareStore shares(QDir(fixture.path()).filePath("shares"));
        NativeShareMapping mapping; QString error;
        run.check(shares.grant("fixture-peer", source_root, &mapping, &error), "fixture_grant");
        const auto prepare = prepare_for(item);
        auto source = std::make_unique<NativeBootstrapSource>(index_root);
        QElapsedTimer copy;
        NativeBootstrapSourceTestAccess::storage_checkpoint(*source, [&](const QString& stage, const QString&, quint64) {
            if (stage == "directory_metadata") directory_checkpoint = true;
            if (stage == "sort_run" && sort_begin_ms < 0) sort_begin_ms = copy.elapsed();
            if (stage != item.phase) return true;
            injected = true;
            if (item.action == "cancel") source->cancel();
            return item.action != "storage";
        });
        NativeBootstrapSourceTestAccess::before_source_verification(*source, [&](const QString& directory) {
            verify_begin_ms = copy.elapsed();
            if (item.action.startsWith("ordinal_")) injected = corrupt_ordinal(directory, item.action);
            else if (item.action == "cancel_verify") { injected = true; source->cancel(); }
            else if (item.action == "add" || item.action == "remove" || item.action == "replace" || item.action == "identity_replace" ||
                     item.action == "same_size_hash" || item.action == "change" || item.action == "new_directory" ||
                     item.action == "excluded_mutation") injected = mutate(source_root, item.action, files);
        });
        NativeBootstrapSourceTestAccess::completion_boundaries(*source, [&](const QString&) {
            claim_ms = copy.elapsed();
            if (item.action == "cancel_before_claim") { injected = true; source->cancel(); }
        }, [&](const QString&) {
            if (item.action == "cancel_after_claim") { injected = true; source->cancel(); }
        });
        copy.start();
        const bool started = native ? NativeBootstrapSourceTestAccess::build_windows_flat_validation_copy(*source, mapping, prepare, &error) :
            NativeBootstrapSourceTestAccess::build_validation_copy(*source, mapping, prepare, &error);
        run.json["started"] = started;
        const auto snapshot = source->snapshot();
        while (source->busy() && copy.elapsed() < limit) QThread::msleep(1);
        timeout = source->busy() || copy.elapsed() >= limit;
        if (timeout) source->cancel();
        // Preserve the original deadline failure while allowing owned cleanup
        // to drain. Cooperative cancellation cannot interrupt blocked kernel I/O.
        while (source->busy()) QThread::msleep(1);
        done_ms = copy.elapsed(); worker_done = true;
        QElapsedTimer validation; validation.start();
        try {
            run.check(started, "copy_start");
            run.check(!timeout, "original_deadline");
            if (native) run.check(!directory_checkpoint, "flat_never_enters_directory_writer");
            if (!item.phase.isEmpty() || (item.action != "category" && item.action != "total_budget" &&
                item.action != "file_budget" && item.action != "nested" && !item.action.isEmpty())) run.check(injected, "injection_reached");
            if (expected_complete(item, native)) {
                run.fingerprint = validate_complete(*source, mapping, snapshot, index_root, prepare, files, run);
                run.json["status"] = "complete";
            } else {
                validate_rejected(*source, mapping, snapshot, run);
                run.check(!snapshot.isEmpty() && !QFileInfo::exists(QDir(index_root).filePath(snapshot)), "incomplete_copy_removed");
                run.json["status"] = "rejected";
            }
            // Reopen the persisted result independently; close it before removal.
            {
                NativeBootstrapSource restored(index_root);
                if (expected_complete(item, native)) {
                    QJsonObject first;
                    run.check(restored.page(mapping, snapshot, 0, &first, &error) && first["state"] == "private_copy" &&
                        first["publishable"] == false, "persisted_complete_reopened");
                } else validate_rejected(restored, mapping, snapshot, run);
            }
            for (const auto& file : files) run.check(read(QDir(source_root).filePath(file.path), run) == file.bytes, "source_preserved");
            run.check(read(QDir(fixture.path()).filePath("outside/sentinel.bin"), run) == "outside retained", "outside_sentinel_preserved");
        } catch (const CheckFailure&) { /* Teardown and timing still mandatory. */ }
        validation_ms = validation.elapsed();
        QElapsedTimer release; release.start(); source.reset(); release_ms = release.elapsed();
    } catch (const CheckFailure&) {
    } catch (...) {
        run.failures.append("unexpected_exception");
    }
    if (timeout) run.json["status"] = "timeout";
    else if (!run.failures.isEmpty()) run.json["status"] = "failed";
    QElapsedTimer cleanup; cleanup.start();
    const bool removed = fixture.isValid() && cleanup_fixture(fixture);
    const auto cleanup_ms = cleanup.elapsed();
    if (!removed) {
        run.failures.append("fixture_cleanup");
        if (!timeout) run.json["status"] = "failed";
    }
    run.json["worker_done"] = worker_done;
    run.json["injection_reached"] = injected;
    run.json["copy_done_ms"] = static_cast<double>(done_ms);
    run.json["scan_end_sort_begin_ms"] = static_cast<double>(sort_begin_ms);
    run.json["sort_end_verify_begin_ms"] = static_cast<double>(verify_begin_ms);
    run.json["before_completion_claim_ms"] = static_cast<double>(claim_ms);
    run.json["api_validation_ms"] = static_cast<double>(validation_ms);
    run.json["release_ms"] = static_cast<double>(release_ms);
    run.json["fixture_cleanup_ms"] = static_cast<double>(cleanup_ms);
    run.json["copy_plus_release_cleanup_ms"] = static_cast<double>(done_ms < 0 ? -1 : done_ms + release_ms + cleanup_ms);
    run.json["total_with_fixture_validation_cleanup_ms"] = static_cast<double>(total.elapsed());
    run.json["cleanup_removed"] = removed;
    run.json["checks"] = run.checks;
    run.json["failures"] = run.failures;
    run.json["fingerprint"] = run.fingerprint;
    run.json["passed"] = run.failures.isEmpty() && !timeout && removed;
    return run;
}
bool emit_record(const QJsonObject& value) {
    auto bytes = QJsonDocument(value).toJson(QJsonDocument::Compact); bytes += '\n';
    return std::fwrite(bytes.constData(), 1, static_cast<std::size_t>(bytes.size()), stdout) == static_cast<std::size_t>(bytes.size()) && std::fflush(stdout) == 0;
}
} // namespace
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc != 1) { emit_record(QJsonObject{{"event", "argument_rejection"}, {"passed", false}}); return 2; }
    QJsonArray runs;
    bool passed = true;
    int ordinal = 0;
    auto execute = [&](const Case& item, bool native) {
        auto run = run_case(item, native, ordinal++);
        passed = run.json["passed"].toBool() && passed;
        runs.append(run.json);
        if (!emit_record(QJsonObject{{"event", "run"}, {"run", run.json}})) passed = false;
        return run;
    };
    std::vector<Case> small{{"small", 0, {}, {}, false}};
    for (const auto* action : {"category", "total_budget", "file_budget", "nested", "add", "remove", "replace",
            "identity_replace", "same_size_hash", "change", "new_directory", "excluded_mutation", "cancel_verify", "cancel_before_claim", "cancel_after_claim"})
        small.push_back({QString::fromLatin1(action), 0, QString::fromLatin1(action), {}, false});
    for (const auto* phase : {"initial_metadata", "payload", "file_metadata", "exclusion_metadata", "sort_run",
            "sort_merge", "sort_merge_progress", "index_output", "summary", "completion"}) {
        for (const auto* action : {"storage", "cancel"}) {
            const QString name = QString::fromLatin1(phase);
            small.push_back({QString::fromLatin1(action) + "_" + name, name.startsWith("sort_merge") ? 1032 : 0,
                QString::fromLatin1(action), name, false});
        }
    }
    for (std::size_t i = 0; i < small.size(); ++i) {
        const bool reverse = i % 2 != 0;
        small[i].reverse = reverse;
        const auto first = execute(small[i], reverse);
        const auto second = execute(small[i], !reverse);
        if (expected_complete(small[i], false) && expected_complete(small[i], true) &&
            first.json["passed"].toBool() && second.json["passed"].toBool() && first.fingerprint != second.fingerprint) passed = false;
    }
    // directory_metadata exists only in the ordinary nested baseline. The flat
    // candidate's separate nested case must reject before this phase exists.
    for (const auto* action : {"storage", "cancel"}) execute({QString::fromLatin1(action) + "_directory_metadata", 0,
        QString::fromLatin1(action), "directory_metadata", false}, false);
    // Private record corruption, not a substitute for kernel concurrency tests.
    for (const auto* action : {"ordinal_duplicate", "ordinal_range", "ordinal_missing", "ordinal_invalid"})
        execute({QString::fromLatin1(action), 0, QString::fromLatin1(action), {}, false}, true);
    QString large_fingerprint;
    const std::array<bool, 4> abba{false, true, true, false};
    for (std::size_t i = 0; i < abba.size(); ++i) {
        auto result = execute({"flat_5002", 5002, {}, {}, i >= 2}, abba[i]);
        if (result.json["passed"].toBool()) {
            if (large_fingerprint.isEmpty()) large_fingerprint = result.fingerprint;
            else if (large_fingerprint != result.fingerprint) passed = false;
        }
    }
    const QJsonObject summary{{"event", "summary"}, {"schema", 1}, {"probe", "windows_flat_actual_copy"},
        {"passed", passed}, {"runs", runs}, {"expected_runs", 82}, {"qt_version", QT_VERSION_STR},
        {"scope", "generated flat fixtures only; no native safety gate or production acceptance"},
        {"timing", "warm-cache AB forward / BA reverse; original completion deadlines; cleanup separately included"},
        {"stamp_mode", "qfile"}, {"normalized_fields", QJsonArray{"root_id", "mapping_id", "scope_digest", "snapshot_id", "source_free_bytes_after_snapshot"}}};
    if (!emit_record(summary)) return 2;
    return passed ? 0 : 1;
}
