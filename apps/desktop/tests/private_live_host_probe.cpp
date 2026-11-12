#include "runtime/tavern_runner.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTimer>
#include <QRegularExpression>
#include <iostream>
using namespace stsync::desktop;
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 4) { std::cerr << "node-executable fixture-root port required\n"; return 2; }
    const QFileInfo rootInfo(args[2]);
    const QString root = rootInfo.canonicalFilePath();
    const auto node = QFileInfo(args[1]).canonicalFilePath();
    bool validPort = false; const int port = args[3].toInt(&validPort);
    const auto tempRoot = QFileInfo(QDir::tempPath()).canonicalFilePath();
    if (!rootInfo.isDir() || rootInfo.isSymLink() || root.isEmpty() || node.isEmpty() ||
        QFileInfo(root).path() != tempRoot ||
        !QRegularExpression(QStringLiteral("^stsync-live-host-[0-9a-f]{32}$")).match(rootInfo.fileName()).hasMatch() ||
        !validPort || port < 1024 || port > 65535) return 3;
    const auto plain = [&](const QString& relative, bool directory) {
        const QFileInfo info(root + "/" + relative);
        const QString canonical = info.canonicalFilePath();
        return !info.isSymLink() && (directory ? info.isDir() : info.isFile()) &&
            canonical.startsWith(root + "/", Qt::CaseInsensitive);
    };
    if (!plain("tavern", true) || !plain("tavern/server.js", false) || !plain("data", true) ||
        !plain("data/config.yaml", false) || !plain("fixture-marker.txt", false)) return 4;
    QFile marker(root + "/fixture-marker.txt");
    if (!marker.open(QIODevice::ReadOnly) || marker.readAll() != "STSYNC_PRIVATE_LIVE_FIXTURE_V1\n") return 5;
    for (const auto* name : {"run-store", "host.log", "started.json", "result.json", "drain.request"}) {
        const QFileInfo output(root + "/" + QLatin1String(name));
        if (output.exists() || output.isSymLink()) return 6;
    }
    const auto save = [&](const QString& name, const QJsonObject& value) {
        QSaveFile out(root + "/" + name);
        return out.open(QIODevice::WriteOnly) && out.write(QJsonDocument(value).toJson()) >= 0 && out.commit();
    };
    TavernRunner runner(RunStore(path_from_utf8((root + "/run-store").toStdString())));
    TavernLaunchSpec spec;
    spec.instance_id = "isolated-private-live-host";
    spec.instance_directory = path_from_utf8((root + "/tavern").toStdString());
    spec.executable = path_from_utf8(node.toStdString());
    spec.arguments = {"server.js", "--port", std::to_string(port), "--listen", "false", "--enableIPv6", "false", "--browserLaunchEnabled", "false"};
    spec.entry_relative_path = "server.js";
    spec.data_directory = path_from_utf8((root + "/data").toStdString());
    spec.log_file = path_from_utf8((root + "/host.log").toStdString());
    spec.port = static_cast<std::uint16_t>(port); spec.private_windows_channel = true;
    spec.environment = {{"STSYNC_OFFLINE_SCOPED_DRAIN","1"}, {"STSYNC_OFFLINE_SCOPED_COMMAND","1"},
        {"STSYNC_OFFLINE_PRIVATE_PARENT","1"}, {"STSYNC_OFFLINE_CONTROL_TRANSPORT",""},
        {"STSYNC_OFFLINE_CONTROL_ORIGIN", "http://127.0.0.1:" + std::to_string(port)}};
    runner.set_spec(spec, true);
    bool finished = false, requested = false;
    const auto finish = [&](bool observed, const QString& error) {
        if (finished) return;
        finished = true;
        const bool remainedLive = runner.status().process_live;
        runner.release_private_live_maintenance();
        const auto stopped = runner.stop(false, 1000);
        const bool saved = save("result.json", QJsonObject{{"schema",1},{"diagnosticOnly",true},
            {"productionEligible",false},{"fullStateComplete",false},{"exportReady",false},
            {"observedAtSend",observed},{"processRemainedLive",remainedLive},{"error",error},
            {"stopError",stopped},{"processLiveAfterStop",runner.status().process_live}});
        app.exit(observed && remainedLive && stopped.isEmpty() && saved ? 0 : 1);
    };
    QObject::connect(&runner, &TavernRunner::operation_finished, &app,
        [&](const QString& operation, const QString& error) {
            if (operation == "private-drain") {
                if (!error.isEmpty() || !runner.private_live_observed()) { finish(false, error); return; }
                // Recheck over the real channel after the first drain round.
                if (!runner.request_private_live_observation()) finish(false, "recheck-not-admitted");
            } else if (operation == "private-observe") {
                finish(error.isEmpty() && runner.private_live_observed(), error);
            }
        });
    const auto startError = runner.start(false);
    if (!startError.isEmpty()) { finish(false, startError); return 1; }
    if (!save("started.json", QJsonObject{{"diagnosticOnly",true},{"productionEligible",false},
        {"url",QString("http://127.0.0.1:%1/").arg(port)},{"pid",static_cast<qint64>(runner.status().pid)}})) {
        finish(false, "evidence-write-failed"); return 1;
    }
    QTimer commands;
    commands.setInterval(100);
    QObject::connect(&commands, &QTimer::timeout, &app, [&] {
        if (finished || requested) return;
        const auto requestPath = root + "/drain.request";
        if (!QFileInfo::exists(requestPath)) return;
        if (!plain("drain.request", false)) { finish(false, "invalid-test-command"); return; }
        QFile command(requestPath);
        if (!command.open(QIODevice::ReadOnly) || command.readAll() != "drain-v1\n") { finish(false,"invalid-test-command"); return; }
        command.close(); requested = true;
        // This file requests a diagnostic action only. It is never a receipt,
        // authorization, source-completeness proof or production input.
        if (!runner.request_private_live_drain("live-host-probe", "runtime-fixture", "synthetic-grant", 30000))
            finish(false, "live-drain-not-admitted");
    });
    commands.start();
    QTimer::singleShot(240000, &app, [&] {
        // Preserve bounded shutdown even if the operator did not open a page.
        if (runner.busy()) runner.request_stop(false, 1000);
        else finish(false, "diagnostic-deadline");
    });
    return app.exec();
}
