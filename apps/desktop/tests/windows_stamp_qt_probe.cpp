// Isolated raw-byte differential probe. Never reads an existing user snapshot.
// Build only on Windows, with Qt6::Core and STSYNC_BOOTSTRAP_TEST_BUILD.
#include "windows_stamp_reader.hpp"

#if !defined(_WIN32)
#error "The QFile/native stamp probe requires real Windows and local NTFS."
#endif

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <array>
#include <cstdio>
#include <exception>
#include <string>
#include <utility>
#include <vector>

namespace {
using stsync::desktop::test::WindowsStampError;
using stsync::desktop::test::WindowsStampReader;
using stsync::desktop::test::WindowsStampStatus;
constexpr int record_count = 5002;
constexpr qint64 maximum_bytes = 32768;

struct Record {
    std::string key;
    std::string expected;
};
struct ReadResult {
    bool ok{};
    std::string bytes;
    int error{};
};
struct Report {
    QJsonArray phases;
    QJsonArray failures;
    int checks{};
    bool check(bool ok, const char* stage, int index = -1, int error = 0,
               const WindowsStampStatus* native = nullptr) {
        ++checks;
        if (ok) return true;
        // Stop callers after their first failure; cap diagnostics defensively.
        if (failures.size() < 16) {
            QJsonObject failure{{"stage", QString::fromLatin1(stage)},
                {"record_index", index}, {"error_code", error}};
            if (native) {
                failure.insert("native_status", static_cast<int>(native->code));
                failure.insert("native_error", static_cast<double>(native->native_error));
                // Reader diagnostics are fixed strings, never paths or payloads.
                failure.insert("detail", QString::fromStdString(native->detail).left(160));
            }
            failures.append(failure);
        }
        return false;
    }
};
QString path_for(const QString& root, const std::string& key) {
    const QString hex = QString::fromStdString(key);
    return root + QStringLiteral("/keys/") + hex.left(2) + QLatin1Char('/') + hex;
}
std::string key_for(const QByteArray& seed) {
    return QCryptographicHash::hash(seed, QCryptographicHash::Sha256).toHex().toStdString();
}
bool write_record(const QString& root, const Record& record, Report& report, int index) {
    QFile file(path_for(root, record.key));
    const bool opened = file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (!report.check(opened,
                      "fixture_open", index, static_cast<int>(file.error()))) return false;
    const auto size = static_cast<qint64>(record.expected.size());
    const qint64 written = file.write(record.expected.data(), size);
    if (!report.check(written == size,
                      "fixture_write", index, static_cast<int>(file.error()))) return false;
    const bool flushed = file.flush();
    if (!report.check(flushed, "fixture_flush", index, static_cast<int>(file.error()))) return false;
    file.close();
    return report.check(file.error() == QFileDevice::NoError, "fixture_close", index,
                        static_cast<int>(file.error()));
}
// Keep the legacy open / <=32768 size guard / readAll sequence unchanged.
// Error diagnostics are captured after that sequence, without a second read.
ReadResult qfile_read(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {false, {}, static_cast<int>(file.error())};
    if (file.size() > maximum_bytes) return {false, {}, -1};
    const QByteArray bytes = file.readAll();
    return {file.error() == QFileDevice::NoError, bytes.toStdString(), static_cast<int>(file.error())};
}

bool phase(const QString& root, const std::vector<Record>& records, bool native,
           const char* order, Report& report) {
    std::vector<ReadResult> results(records.size());
    std::vector<WindowsStampStatus> statuses(records.size());
    std::vector<QString> paths;
    std::unique_ptr<WindowsStampReader> reader;
    WindowsStampStatus open_status;
    QElapsedTimer timer;
    timer.start();
    if (native) {
        reader = WindowsStampReader::open(QDir::toNativeSeparators(root).toStdWString(), open_status);
    } else {
        paths.reserve(records.size());
        for (const auto& record : records) paths.push_back(path_for(root, record.key));
    }
    const qint64 setup_ns = timer.nsecsElapsed();
    const bool setup_ok = !native || reader != nullptr;
    timer.restart();
    std::size_t attempted = 0;
    if (setup_ok) {
        for (std::size_t i = 0; i < records.size(); ++i) {
            if (native) {
                results[i].ok = reader->read(records[i].key, results[i].bytes, statuses[i]);
            } else {
                results[i] = qfile_read(paths[i]);
            }
            ++attempted;
            if (!results[i].ok) break;
        }
    }
    const qint64 reads_ns = timer.nsecsElapsed();
    // Validation and teardown are excluded equally from both read timings.
    bool ok = report.check(setup_ok, "phase_setup", -1, 0, native ? &open_status : nullptr);
    if (ok) {
        for (std::size_t i = 0; i < attempted; ++i) {
            if (!report.check(results[i].ok, "phase_read", static_cast<int>(i), results[i].error,
                              native ? &statuses[i] : nullptr) ||
                !report.check(results[i].bytes == records[i].expected,
                              "phase_byte_equality", static_cast<int>(i))) {
                ok = false;
                break;
            }
        }
    }
    timer.restart();
    reader.reset();
    paths.clear();
    const qint64 teardown_ns = timer.nsecsElapsed();
    report.phases.append(QJsonObject{{"order", QString::fromLatin1(order)},
        {"backend", native ? "native" : "qfile"}, {"count", static_cast<int>(attempted)},
        {"setup_ns", static_cast<double>(setup_ns)}, {"read_ns", static_cast<double>(reads_ns)},
        {"setup_plus_read_ns", static_cast<double>(setup_ns + reads_ns)},
        {"teardown_ns", static_cast<double>(teardown_ns)}, {"passed", ok}});
    return ok;
}

bool edge_case(const QString& root, const char* name, const std::string& bytes,
               bool exists, bool expected_ok, WindowsStampError expected_error, Report& report) {
    const Record record{key_for(QByteArray("edge:") + name), bytes};
    if (exists && !write_record(root, record, report, -1)) return false;
    const auto legacy = qfile_read(path_for(root, record.key));
    WindowsStampStatus status;
    auto reader = WindowsStampReader::open(QDir::toNativeSeparators(root).toStdWString(), status);
    if (!report.check(reader != nullptr, name, -1, 0, &status)) return false;
    std::string actual = "unchanged-on-error";
    const bool native_ok = reader->read(record.key, actual, status);
    if (!report.check(legacy.ok == expected_ok && native_ok == expected_ok, name,
                      -1, legacy.error, &status)) return false;
    if (expected_ok) {
        return report.check(actual == bytes && actual == legacy.bytes && status.code == WindowsStampError::None,
                            name, -1, legacy.error, &status);
    }
    return report.check(actual == "unchanged-on-error" && status.code == expected_error,
                        name, -1, legacy.error, &status);
}

bool run_fixture(const QString& root, Report& report, int& bucket_count) {
    QElapsedTimer fixture_timer;
    fixture_timer.start();
    for (int i = 0; i < 256; ++i) {
        const QString bucket = QString::number(i, 16).rightJustified(2, QLatin1Char('0'));
        if (!report.check(QDir().mkpath(root + QStringLiteral("/keys/") + bucket),
                          "fixture_bucket", i)) return false;
    }
    std::array<bool, 256> seen{};
    std::vector<Record> records;
    records.reserve(record_count);
    for (int i = 0; i < record_count; ++i) {
        const QByteArray number = QByteArray::number(i);
        Record record{key_for(QByteArray("stsync-raw-stamp-probe:") + number),
            (QByteArray("{\"version\":1,\"synthetic_index\":") + number +
             QByteArray(",\"kind\":\"file\",\"stamp\":\"deterministic\"}\n")).toStdString()};
        const QByteArray prefix(record.key.data(), 2);
        seen[static_cast<std::size_t>(prefix.toUInt(nullptr, 16))] = true;
        if (!write_record(root, record, report, i)) return false;
        records.push_back(std::move(record));
    }
    for (const bool value : seen) if (value) ++bucket_count;
    report.phases.append(QJsonObject{{"phase", "fixture_create"}, {"count", record_count},
        {"duration_ns", static_cast<double>(fixture_timer.nsecsElapsed())}});
    if (!report.check(bucket_count == 256, "all_hash_buckets_covered")) return false;

    // Newly written files are already cache-warm. No cache eviction or cold-I/O
    // claim. A/B then B/A exposes order effects, not a statistical speed verdict.
    if (!phase(root, records, false, "AB", report) || !phase(root, records, true, "AB", report) ||
        !phase(root, records, true, "BA", report) || !phase(root, records, false, "BA", report)) return false;

    fixture_timer.restart();
    if (!edge_case(root, "zero_bytes", {}, true, true, WindowsStampError::None, report) ||
        !edge_case(root, "malformed_raw", std::string("{\0\xff\xfe\n", 5), true, true, WindowsStampError::None, report) ||
        !edge_case(root, "exact_limit", std::string(32768, 'x'), true, true, WindowsStampError::None, report) ||
        !edge_case(root, "oversize", std::string(32769, 'y'), true, false, WindowsStampError::Limit, report) ||
        !edge_case(root, "missing", {}, false, false, WindowsStampError::Open, report)) return false;

    // Retain the same native reader across a closed-file rewrite. Same length
    // but different bytes detects a stale payload cache without parsing JSON.
    WindowsStampStatus status;
    auto reader = WindowsStampReader::open(QDir::toNativeSeparators(root).toStdWString(), status);
    if (!report.check(reader != nullptr, "mutation_setup", -1, 0, &status)) return false;
    std::string before;
    if (!report.check(reader->read(records.front().key, before, status), "mutation_before_read", 0, 0, &status) ||
        !report.check(before == records.front().expected, "mutation_before_bytes")) return false;
    Record changed = records.front();
    changed.expected.assign(changed.expected.size(), '!');
    if (!write_record(root, changed, report, 0)) return false;
    const auto legacy = qfile_read(path_for(root, changed.key));
    std::string after;
    if (!report.check(reader->read(changed.key, after, status), "mutation_after_read", 0, 0, &status) ||
        !report.check(legacy.ok && after == changed.expected && after == legacy.bytes && after != before,
                      "mutation_fresh_bytes", 0, legacy.error)) return false;
    reader.reset();
    report.phases.append(QJsonObject{{"phase", "edge_cases_and_mutation"}, {"count", 6},
        {"duration_ns", static_cast<double>(fixture_timer.nsecsElapsed())}, {"passed", true}});
    return true;
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    Report report;
    bool passed = false;
    int bucket_count = 0;
    // No path arguments accepted: the fixture is always unique and owned here.
    if (argc != 1) {
        report.check(false, "arguments_not_supported");
    } else {
        QTemporaryDir fixture(QDir::tempPath() + QStringLiteral("/stsync-stamp-qt-probe-XXXXXX"));
        fixture.setAutoRemove(false);
        if (report.check(fixture.isValid(), "temporary_fixture_create")) {
            try {
                passed = run_fixture(fixture.path(), report, bucket_count);
            } catch (const std::exception&) {
                report.check(false, "unexpected_standard_exception");
            } catch (...) {
                report.check(false, "unexpected_exception");
            }
            // run_fixture has returned/unwound: all native handles are gone.
            QElapsedTimer cleanup_timer;
            cleanup_timer.start();
            const bool cleaned = fixture.remove();
            report.phases.append(QJsonObject{{"phase", "cleanup"}, {"passed", cleaned},
                {"duration_ns", static_cast<double>(cleanup_timer.nsecsElapsed())}});
            if (!report.check(cleaned, "fixture_cleanup")) passed = false;
        }
    }
    const QJsonObject summary{{"schema", 1}, {"probe", "windows_stamp_qfile_raw"},
        {"passed", passed && report.failures.isEmpty()}, {"records", record_count},
        {"buckets", bucket_count}, {"checks", report.checks}, {"qt_version", QT_VERSION_STR},
        {"scope", "raw bytes only; no JSON semantic validation or production enablement"},
        {"timing", "warm-cache observational AB/BA; no speed threshold; validation excluded"},
        {"phases", report.phases}, {"failures", report.failures}};
    QByteArray output = QJsonDocument(summary).toJson(QJsonDocument::Compact);
    output.append('\n');
    const auto size = static_cast<std::size_t>(output.size());
    if (std::fwrite(output.constData(), 1, size, stdout) != size || std::fflush(stdout) != 0) return 2;
    return passed && report.failures.isEmpty() ? 0 : 1;
}
