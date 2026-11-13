// Test-only, synthetic-source bridge. Never accepts an existing source tree,
// starts a tavern process, opens a network listener, or grants publication.
#include "bootstrap_test_access.hpp"
#include "bootstrap_tree_input.hpp"
#include "runtime/copy_detail/tree_resource_stream.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/protocol/bootstrap.hpp"
#include "stsync/protocol/json.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <QUuid>
#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>

namespace p = stsync::protocol;
namespace d = stsync::desktop;
namespace {
void require(bool condition, const QString& reason) {
    if (!condition) throw std::runtime_error(reason.toUtf8().toStdString());
}
void write_new(const QString& path, const QByteArray& bytes) {
    require(QDir().mkpath(QFileInfo(path).absolutePath()), "Cannot create fixture directory");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly), "Fixture output already exists or is not writable");
    require(file.write(bytes) == bytes.size() && file.flush(), "Cannot write fixture output");
}
QJsonObject object(const p::JsonValue& value) {
    const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(p::write_canonical(value)));
    require(doc.isObject(), "Expected a protocol object");
    return doc.object();
}
QJsonObject control(const p::BootstrapMessage& message) {
    const auto wire = p::bootstrap_to_json(message);
    p::BootstrapMessage decoded; std::string error;
    require(p::bootstrap_from_json(wire, p::bootstrap_frame_type(message.op), decoded, &error),
            "Fixture protocol roundtrip failed: " + QString::fromStdString(error));
    return object(wire);
}
void write_json(const QString& path, const QJsonObject& value) {
    write_new(path, QJsonDocument(value).toJson(QJsonDocument::Compact));
}
QString file_digest(QFile& file) {
    stsync::core::Sha256 digest;
    while (!file.atEnd()) {
        const auto bytes = file.read(65536);
        require(!bytes.isEmpty() || file.error() == QFileDevice::NoError, "Fixture read failed");
        digest.update(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    }
    return "sha256:" + QString::fromStdString(stsync::core::to_lower_hex(digest.finish()));
}
QJsonArray guard(const QString& root) {
    QStringList paths;
    QDirIterator files(root, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const auto path = files.next();
        require(!files.fileInfo().isSymLink(), "Fixture contains a link");
        paths.append(QDir(root).relativeFilePath(path));
    }
    std::sort(paths.begin(), paths.end());
    QJsonArray result;
    for (const auto& relative : paths) {
        QFile file(QDir(root).filePath(relative));
        require(file.open(QIODevice::ReadOnly), "Cannot read fixture source");
        result.append(QJsonObject{{"path", relative}, {"size_bytes", QString::number(file.size())},
                                 {"digest", file_digest(file)}});
    }
    return result;
}
p::BootstrapMessage prepare_request(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly) && file.size() > 0 && file.size() <= 32768,
            "Expected a bounded prepare request file");
    const auto document = QJsonDocument::fromJson(file.readAll());
    require(document.isObject() && document.object()["bootstrap"].isObject(), "Missing prepare object");
    const auto bootstrap = document.object()["bootstrap"].toObject();
    p::ControlEnvelope envelope;
    envelope.request_id = "fixture-request"; envelope.session_id = "fixture-session";
    envelope.task_id = bootstrap["job_id"].toString().toStdString();
    auto wire = object(p::to_json(envelope, p::MessageType::kTaskSubmit));
    wire["bootstrap"] = bootstrap;
    const auto bytes = QJsonDocument(wire).toJson(QJsonDocument::Compact);
    const auto parsed = p::parse_json(bytes.toStdString());
    p::BootstrapMessage request; std::string error;
    require(parsed && p::bootstrap_from_json(*parsed, p::MessageType::kTaskSubmit, request, &error),
            "Invalid prepare request: " + QString::fromStdString(error));
    require(request.op == "prepare" && request.snapshot_id.empty(), "Only a fresh fixture prepare is supported");
    require(std::set<std::string>(request.categories.begin(), request.categories.end()) ==
            std::set<std::string>{"source", "user_data", "plugins", "other"},
            "Synthetic roundtrip requires all four categories");
    return request;
}
void make_source(const QString& root, int fillers, bool v2) {
    const auto put = [&](const QString& relative, const QByteArray& bytes) { write_new(QDir(root).filePath(relative), bytes); };
    if(v2) {
        put(".git/config", "[core]\n");
        put("node_modules/synthetic/index.js", "// preserved dependency\n");
        require(QDir().mkpath(QDir(root).filePath("empty-dir/nested-empty")), "Cannot create empty directory");
    }
    put("server.js", "// Synthetic fixture, never executed.\n");
    put("package.json", "{\"name\":\"stsync-synthetic-fixture\",\"version\":\"0.0.0\",\"private\":true}\n");
    put("package-lock.json", "{\"name\":\"stsync-synthetic-fixture\",\"lockfileVersion\":3,\"packages\":{}}\n");
    put("config.yaml", "dataRoot: ./data\n");
    put("public/index.html", "<!doctype html><title>Synthetic fixture</title>\n");
    put("plugins/synthetic-plugin/index.js", "// Preserved, never activated.\n");
    put("public/scripts/extensions/third-party/synthetic/manifest.json", "{\"display_name\":\"Synthetic fixture\"}\n");
    put("unknown folder/保留内容.txt", "Unknown contents must survive the roundtrip.\n");
    put("data/default-user/empty.txt", {});
    put("data/default-user/characters/角色卡.json", "{\"name\":\"synthetic character\"}\n");
    QByteArray chat;
    for (int i = 0; i < 4096; ++i) chat += "{\"name\":\"synthetic\",\"mes\":\"generated test message only\"}\n";
    put("data/default-user/chats/对话 空格.jsonl", chat);
    for (int i = 0; i < fillers; ++i)
        put(QString("src/fixture-%1.js").arg(i, 5, 10, QLatin1Char('0')), "// fixture " + QByteArray::number(i) + "\n");
}
p::BootstrapEntry entry(const QJsonObject& item) {
    p::BootstrapEntry result;
    result.kind = item["kind"].toString("file").toStdString();
    result.entry_id = item["entry_id"].toString().toULongLong();
    result.path = item["path"].toString().toStdString();
    result.category = item["category"].toString().toStdString();
    result.object_id = item["object_id"].toString().toStdString();
    result.size_bytes = item["size_bytes"].toString().toULongLong();
    result.digest = item["digest"].toString().toStdString();
    return result;
}
}

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        QString request_path, output, resource_fault; int fillers = 48;
        const auto args = application.arguments();
        require(args.size() == 5 || args.size() == 7 || args.size() == 9,
                "Usage: stsync_bootstrap_fixture --request FILE --output NEW_DIRECTORY [--files 32..6000]");
        std::set<QString> seen;
        for (int i = 1; i < args.size(); i += 2) {
            require(seen.insert(args[i]).second, "Duplicate fixture option");
            if (args[i] == "--request") request_path = args[i + 1];
            else if (args[i] == "--output") output = args[i + 1];
            else if (args[i] == "--resource-fault") { resource_fault=args[i+1]; require(QStringList{"drop-final","bad-chunk","duplicate-final","empty-directory","bad-digest","excluded-path","reserved-path","case-collision","file-directory-collision"}.contains(resource_fault),"Unknown resource fault"); }
            else if (args[i] == "--files") {
                bool ok = false; fillers = args[i + 1].toInt(&ok);
                require(ok && fillers >= 32 && fillers <= 6000, "Fixture filler count is out of range");
            } else throw std::runtime_error("Unknown fixture option; existing source inputs are forbidden");
        }
        require(!request_path.isEmpty() && !output.isEmpty(), "Missing fixture option");
        const auto request = prepare_request(request_path);
        const QFileInfo destination(output);
        require(destination.isAbsolute() && !destination.exists() && !destination.isSymLink() &&
                QFileInfo(destination.absolutePath()).canonicalFilePath() == destination.absolutePath() &&
                QDir(destination.absolutePath()).mkdir(destination.fileName()),
                "Fixture output must be a new directory below an existing canonical parent");
        output = QFileInfo(output).canonicalFilePath();
        require(!output.isEmpty(), "Cannot resolve new fixture output");
        const auto source_root = QDir(output).filePath("source");
        const auto source = request.source_relative.empty() ? source_root :
            QDir(source_root).filePath(QString::fromStdString(request.source_relative));
        make_source(source, fillers, request.version == 2);
        const auto before = guard(source_root);
        QString index_input_root=source_root;
        QString input_kind=QStringLiteral("generated_fixture_direct_copy");
#ifdef __linux__
        // Capture the generated complete source once, then feed historical bytes
        // into the unchanged downstream index. Never reopen the original as the
        // indexing input. This is test data, not a source consistency authority.
        d::test::SourceFixtureBinding input_binding;
        input_binding.device_id="synthetic-fixture-device";
        input_binding.grant_generation=1;input_binding.granted_at_ms=1;
        input_binding.prepare=request;
        input_binding.prepare.source_relative.clear();
        d::test::SourceReadStatus input_status;
        auto tree=d::test::BootstrapTreeInputForTest::capture(
            std::filesystem::path(source.toStdString()),input_binding,input_status);
        require(tree&&tree->verify_scope(input_binding,input_status),
            "Complete tree input capture failed: "+QString::fromStdString(input_status.detail));
        input_kind=QStringLiteral("captured_tree_resource_stream");
#endif
        d::NativeShareMapping mapping;
        mapping.peer = "synthetic-fixture-peer";
        mapping.mapping_id = QString::fromStdString(request.mapping_id);
        mapping.root_id = QString::fromStdString(request.root_id);
        mapping.root_path = QFileInfo(index_input_root).canonicalFilePath();
        mapping.authorized_ns = 1; mapping.active = true;
        mapping.grant_token = QUuid::createUuid().toString(QUuid::WithoutBraces);
        d::NativeBootstrapSource snapshot(QDir(output).filePath("private-index"));
        QString error;
#ifdef __linux__
        auto saved_tree=std::shared_ptr<d::test::BootstrapTreeInputForTest>(std::move(tree));
        d::NativeBootstrapSourceTestAccess::resource_feed(snapshot,[saved_tree,resource_fault](const std::function<bool(std::string_view)>& deliver) {
            bool changed=false;
            d::snapshot::copy_detail::TreeResourceWriter writer([&](std::string_view record) {
                if(resource_fault=="drop-final"&&record.front()=='T')return true;
                if(resource_fault=="duplicate-final"&&record.front()=='T')return deliver(record)&&deliver(record);
                if(!changed&&((resource_fault=="bad-chunk"&&record.front()=='B')||(resource_fault=="bad-digest"&&record.front()=='E'))) {
                    changed=true;std::string altered(record);altered.back()^=1;return deliver(altered);
                }
                return deliver(record);
            });
            if(resource_fault=="reserved-path"&&!writer.directory(".stsync"))return false;
            if(resource_fault=="case-collision"&&(!writer.directory("Conflict")||!writer.directory("conflict")))return false;
            if(resource_fault=="file-directory-collision"&&(!writer.file("collision",0)||!writer.end_file()||!writer.directory("collision")))return false;
            if(resource_fault=="excluded-path"&&!writer.directory("node_modules"))return false;
            if(resource_fault=="empty-directory"&&!writer.directory("unused-empty"))return false;
            for(const auto& dir:saved_tree->directories())if(!writer.directory(dir))return false;
            for(const auto& file:saved_tree->files()) {
                if(!writer.file(file.relative_path,file.bytes.size()))return false;
                for(std::size_t offset=0;offset<file.bytes.size();offset+=16383)
                    if(!writer.bytes(std::string_view(file.bytes).substr(offset,16383)))return false;
                if(!writer.end_file())return false;
            }
            return writer.finish();
        });
#endif
        require(d::NativeBootstrapSourceTestAccess::build_validation_copy(snapshot, mapping,
                control(request)["bootstrap"].toObject(), &error), error);
        QElapsedTimer timer; timer.start();
        while (snapshot.busy() && timer.elapsed() < 120000) QThread::msleep(2);
        require(!snapshot.busy(), "Synthetic source copy timed out");
        QJsonObject first;
        require(snapshot.page(mapping, snapshot.snapshot(), 0, &first, &error), error);
        require(first["state"] == "private_copy" && first["publishable"] == false,
                "Fixture must remain a non-publishable private copy");
        auto ready = request; ready.op = "ready"; ready.snapshot_id = snapshot.snapshot().toStdString();
        ready.scope_digest = first["scope_digest"].toString().toStdString();
        ready.index_digest = first["index_digest"].toString().toStdString();
        ready.total_files = first["total_files"].toString().toULongLong();
        ready.total_entries = first["total_entries"].toString().toULongLong();
        ready.total_directories = first["total_directories"].toString().toULongLong();
        ready.total_bytes = first["total_bytes"].toString().toULongLong();
        require(ready.scope_digest == p::bootstrap_scope_digest(request), "Source scope differs from receiver prepare");
        quint64 cursor = 0, sequence = 0;
        do {
            QJsonObject page;
            require(snapshot.page(mapping, snapshot.snapshot(), cursor, &page, &error), error);
            auto reply = ready; reply.op = "page"; reply.sequence = sequence;
            reply.more = page["more"].toBool();
            for (const auto& value : page["entries"].toArray()) {
                const auto indexed = entry(value.toObject());
                require(indexed.entry_id == cursor++, "Source entry order is invalid");
                reply.entries.push_back(indexed);
                if(indexed.kind == "directory") {
                    QFile forbidden;
                    require(!snapshot.open_snapshot(mapping, snapshot.snapshot(), indexed.entry_id, &forbidden, &error), "Directory must not expose a file payload");
                    continue;
                }
                QFile blob;
                require(snapshot.open_snapshot(mapping, snapshot.snapshot(), indexed.entry_id, &blob, &error), error);
                require(static_cast<quint64>(blob.size()) == indexed.size_bytes &&
                        file_digest(blob).toStdString() == indexed.digest, "Private snapshot blob failed verification");
                require(blob.seek(0), "Cannot rewind fixture blob");
                const auto bytes = blob.readAll();
                require(blob.error() == QFileDevice::NoError && static_cast<quint64>(bytes.size()) == indexed.size_bytes,
                        "Cannot read the complete fixture payload");
                write_new(QDir(output).filePath("payloads/" + QString::number(indexed.entry_id) + ".bin"), bytes);
            }
            write_json(QDir(output).filePath("pages/" + QString::number(sequence++) + ".json"), control(reply));
            if (!reply.more) break;
        } while (cursor < (ready.version == 2 ? ready.total_entries : ready.total_files));
        require(cursor == (ready.version == 2 ? ready.total_entries : ready.total_files), "Source did not produce the complete index");
        QJsonObject summary;
        require(snapshot.summary(mapping, snapshot.snapshot(), &summary, &error), error);
        require(summary["publishable"] == false && summary["live_transaction_consistency_proven"] == false,
                "Fixture cannot claim source consistency authority");
        require(before == guard(source_root), "Synthetic source changed during read-only snapshot copy");
        write_new(QDir(output).filePath("source-guard.json"), QJsonDocument(before).toJson(QJsonDocument::Compact));
        auto complete = ready; complete.op = "complete";
        // These encoded frames are vectors for the fake test transport, not a
        // production publication permit or a NativeSession/TLS integration.
        write_json(QDir(output).filePath("fixture.json"), QJsonObject{{"format", 1}, {"test_only", true},
            {"publishable", false}, {"source_kind", "synthetic_owned_fixture"}, {"source_unchanged", true},
            {"input_kind",input_kind}, {"atomic_snapshot",false},
            {"source_relative", QString::fromStdString(request.source_relative)}, {"page_count", QString::number(sequence)},
            {"ready", control(ready)}, {"complete", control(complete)}, {"summary", summary}});
        std::cout << "Synthetic non-publishable fixture: " << ready.total_files << " files, " << sequence << " pages\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Synthetic fixture failed: " << error.what() << '\n';
        return 1;
    }
}
