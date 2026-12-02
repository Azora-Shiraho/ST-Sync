#include <test_support.hpp>
#include "runtime/native_bootstrap.hpp"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QThread>

namespace {
using namespace stsync::desktop;
void write_source(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    STSYNC_CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    STSYNC_CHECK_EQ(file.write(bytes), static_cast<qint64>(bytes.size()));
}
void drain(NativeBootstrapSource& source) {
    QElapsedTimer timer; timer.start();
    while (source.busy() && timer.elapsed() < 10000) QThread::msleep(1);
    STSYNC_CHECK(!source.busy());
}
void capture_case(int mode) {
    QDir().mkpath(QStringLiteral(STSYNC_DESKTOP_TEST_TMP_DIR));
    QTemporaryDir temp(QStringLiteral(STSYNC_DESKTOP_TEST_TMP_DIR) + "/stopped-XXXXXX");
    STSYNC_CHECK(temp.isValid());
    const auto root = temp.path() + "/source";
    STSYNC_CHECK(QDir().mkpath(root));
    if (mode == 0) for (const auto& excluded : {QStringLiteral("node_modules"), QStringLiteral(".git")}) {
        STSYNC_CHECK(QDir().mkpath(root + "/" + excluded + "/nested"));
        write_source(root + "/" + excluded + "/nested/ignored", QByteArray(1024, 'x'));
    }
    const auto file = root + "/server.js";
    write_source(file, QByteArray(65536, 'a'));
    NativeShareMapping mapping;
    mapping.peer = "peer"; mapping.mapping_id = "mapping"; mapping.root_id = "root";
    mapping.root_path = QFileInfo(root).canonicalFilePath();
    mapping.active = true; mapping.authorized_ns = 1; mapping.grant_token = "grant";
    QJsonObject prepare{{"version", 2}, {"job_id", "job"}, {"source_relative", ""},
        {"tree_policy", "preserve-dependencies-v1"},
        {"categories", QJsonArray{"source", "dependencies", "config", "user_data", "extensions"}},
        {"max_bytes", "10485760"}, {"max_file_bytes", "10485760"}};
    const auto staging = temp.path() + "/index";
    NativeBootstrapSource source(staging);
    QString error;
    std::atomic_int calls{0};
    STSYNC_CHECK(source.start_stopped_directory(mapping, prepare, [&] {
        const int call = ++calls;
        if (mode == 1 && call == 5) write_source(file, QByteArray(65537, 'b'));
        if (mode == 2 && call > 1) return false;
        return true;
    }, &error));
    if (mode == 2) source.cancel();
    drain(source);
    QJsonObject page;
    const bool readable = source.page(mapping, source.snapshot(), 0, &page, &error);
    if (mode == 0) {
        if (!readable) fprintf(stderr, "%s\n", error.toUtf8().constData());
        STSYNC_CHECK(readable);
        STSYNC_CHECK_EQ(page["total_files"].toString().toStdString(), std::string("1"));
    } else {
        STSYNC_CHECK(!readable);
        STSYNC_CHECK(source.cleanup_incomplete(&error));
        STSYNC_CHECK(!QFileInfo::exists(staging + "/" + source.snapshot() + "/complete.json"));
        STSYNC_CHECK(QDir(staging).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
    }
}
}
STSYNC_TEST(stopped_capture_clean_directory) { capture_case(0); }
STSYNC_TEST(stopped_capture_source_mutation) { capture_case(1); }
STSYNC_TEST(stopped_capture_cancel_removes_staging) { capture_case(2); }
