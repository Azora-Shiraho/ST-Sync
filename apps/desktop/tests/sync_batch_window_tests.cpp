#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "pages/sync_page.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QItemSelection>
#include <QSet>
#include <QTableView>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

#define CHECK(value) do { if (!(value)) throw std::runtime_error(std::to_string(__LINE__) + ": " + #value); } while (false)
using namespace stsync::desktop;
namespace fs = std::filesystem;
static void wait_idle(SyncController& controller) {
    QElapsedTimer timer; timer.start();
    while (controller.busy() && timer.elapsed() < 120000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(!controller.busy()); QApplication::processEvents();
}
int main(int argc, char** argv) {
    QTemporaryDir temporary;
    if (!temporary.isValid()) return 2;
    qputenv("STSYNC_SETTINGS_FILE", (temporary.path() + "/settings.ini").toUtf8());
    qputenv("STSYNC_RUN_STORE_DIR", (temporary.path() + "/run").toUtf8());
    qputenv("STSYNC_NATIVE_IDENTITY_FILE", (temporary.path() + "/identity").toUtf8());
    qputenv("XDG_CONFIG_HOME", (temporary.path() + "/config").toUtf8());
    QApplication app(argc, argv); app.setQuitOnLastWindowClosed(false);
    try {
        Theme::instance().apply(ThemeMode::kLight, MotionOverride::kOff, TransparencyOverride::kSystem, 1.0);
        for (const int scenario : {1000, 10000, 30000, -1000}) {
            const bool dark = scenario < 0;
            const int count = dark ? -scenario : scenario;
            Theme::instance().apply(dark ? ThemeMode::kDark : ThemeMode::kLight,
                                    MotionOverride::kOff, TransparencyOverride::kSystem, dark ? 1.5 : 1.0);
            const fs::path root = path_from_utf8(temporary.path().toStdString()) / std::to_string(scenario);
            const auto local = root / "local", peer = root / "peer";
            fs::create_directories(local); fs::create_directories(peer);
            for (int index = 0; index < count; ++index) {
                const auto path = "item-" + std::to_string(index) + ".txt";
                std::ofstream(local / path) << "local"; std::ofstream(peer / path) << "remote";
            }
            SyncController controller; controller.set_data_space(QString::fromStdString(path_to_utf8(root)));
            int selection_changes = 0;
            SyncPage page; Profile profile;
            profile.profile_id = "batch-window"; profile.data_space_root = path_to_utf8(root);
            ProfileMapping mapping; mapping.mapping_id = "batch-map";
            mapping.range.mapping_id = mapping.mapping_id; mapping.range.source_relative = "local";
            mapping.device_id = "batch-peer"; profile.mappings.push_back(mapping);
            page.setController(&controller); page.setProfile(profile);
            page.selectMappingById(QStringLiteral("batch-map"));
            page.setPeerRoot(QString::fromStdString(path_to_utf8(peer)));
            page.resize(1280, 900); page.show(); QApplication::processEvents();
            CHECK(page.requestPreview()); wait_idle(controller);
            CHECK(controller.preview_item_count() == count);
            auto* table = page.findChild<QTableView*>(); CHECK(table);
            CHECK(table->model()->rowCount() == count);
            QItemSelection selection(table->model()->index(0, 0), table->model()->index(count - 1, 0));
            table->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            QVector<int> rows; for (int row = 0; row < count; ++row) rows.push_back(row);
            QObject::connect(table->selectionModel(), &QItemSelectionModel::selectionChanged,
                             &page, [&] { ++selection_changes; });
            // Measure the exact synchronous GUI entry points, including model,
            // selection and summary refresh. Timer delivery is measured separately.
            const auto single_revision = controller.preview_revision();
            bool single_tick = false; QElapsedTimer single_timer; single_timer.start();
            double single_next_ms = -1;
            QTimer::singleShot(0, &page, [&] { single_tick = true; single_next_ms = single_timer.nsecsElapsed() / 1000000.0; });
            CHECK(page.applyDecisionForPath(QStringLiteral("item-0.txt"), stsync::core::DecisionChoice::kKeepBothRenamed));
            const auto single_ms = single_timer.nsecsElapsed() / 1000000.0;
            CHECK(!single_tick);
            CHECK(controller.preview_revision() == single_revision + 1);
            QApplication::processEvents(); CHECK(single_tick);
            const auto named_revision = controller.preview_revision();
            bool named_tick = false; QElapsedTimer named_timer; named_timer.start();
            double named_next_ms = -1;
            QTimer::singleShot(0, &page, [&] { named_tick = true; named_next_ms = named_timer.nsecsElapsed() / 1000000.0; });
            selection_changes = 0;
            CHECK(page.applyBatchDecision(rows, stsync::core::DecisionChoice::kKeepBothRenamed) == count);
            const auto named_ms = named_timer.nsecsElapsed() / 1000000.0;
            CHECK(!named_tick);
            CHECK(selection_changes <= 2);
            CHECK(controller.preview_revision() == named_revision + 1);
            CHECK(controller.preview_pending_count() == 0);
            CHECK(controller.preview_executable_count() == count);
            QApplication::processEvents(); CHECK(named_tick);
            CHECK(table->selectionModel()->selectedRows().size() == count);
            for (const auto& record : controller.preview_records()) {
                CHECK(record.decision == stsync::core::DecisionChoice::kKeepBothRenamed);
                CHECK(record.executable && record.localSize == 5 && record.remoteSize == 6);
            }
            CHECK(!fs::exists(BaselineStore(root).directory()));
            CHECK(!fs::exists(peer / "item-0 (2).txt"));
            std::cout << "sync_page_decisions N=" << count << " K=" << count
                      << " single_call_ms=" << single_ms << " single_next_event_ms=" << single_next_ms
                      << " named_call_ms=" << named_ms << " named_next_event_ms=" << named_next_ms
                      << " dark=" << dark << " scale=" << (dark ? 1.5 : 1.0) << std::endl;
            selection_changes = 0;
            const auto revision = controller.preview_revision();
            bool timer_fired = false; QElapsedTimer timer; timer.start();
            double next_event_ms = -1;
            QTimer::singleShot(0, &page, [&] { timer_fired = true; next_event_ms = timer.nsecsElapsed() / 1000000.0; });
            CHECK(page.applyBatchDecision(rows, stsync::core::DecisionChoice::kKeepLocal) == count);
            const auto call_ms = timer.nsecsElapsed() / 1000000.0;
            CHECK(selection_changes <= 2);
            CHECK(controller.preview_revision() == revision + 1);
            CHECK(controller.preview_pending_count() == 0);
            CHECK(controller.preview_executable_count() == count);
            CHECK(!timer_fired); // Synchronous GUI-thread work is not misreported as asynchronous.
            QApplication::processEvents(); CHECK(timer_fired);
            CHECK(table->selectionModel()->selectedRows().size() == count);
            for (const auto& record : controller.preview_records()) {
                CHECK(record.decision == stsync::core::DecisionChoice::kKeepLocal);
                CHECK(record.executable && !record.needsRecheck);
                CHECK(record.localSize == 5 && record.remoteSize == 6);
            }
            CHECK(page.applyBatchDecision(rows, stsync::core::DecisionChoice::kSkip) == count);
            CHECK(controller.preview_executable_count() == 0);
            CHECK(controller.preview_revision() == revision + 2);
            const auto selected_count = table->selectionModel()->selectedRows().size();
            CHECK(!fs::exists(BaselineStore(root).directory()));
            auto* proxy = qobject_cast<DiffFilterProxy*>(table->model()); CHECK(proxy);
            auto* model = qobject_cast<DiffTableModel*>(proxy->sourceModel()); CHECK(model);
            proxy->sort(DiffTableModel::kPath, Qt::DescendingOrder);
            QItemSelection partial;
            QVector<int> partial_rows;
            QSet<QString> partial_paths;
            for (const int row : {2, 7, 70}) {
                const auto index = proxy->index(row, 0);
                partial.select(index, proxy->index(row, proxy->columnCount() - 1));
                partial_rows.append(proxy->mapToSource(index).row());
                partial_paths.insert(model->record(partial_rows.back()).path);
            }
            table->selectionModel()->select(partial, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            CHECK(page.applyBatchDecision(partial_rows, stsync::core::DecisionChoice::kKeepRemote) == 3);
            QSet<QString> restored_paths;
            for (const auto& index : table->selectionModel()->selectedRows())
                restored_paths.insert(model->record(proxy->mapToSource(index).row()).path);
            CHECK(restored_paths == partial_paths);
            auto* detail = page.findChild<SyncDetailPanel*>(); CHECK(detail);
            CHECK(detail->isRecordShown() && partial_paths.contains(detail->record().path));
            for (const auto& record : controller.preview_records())
                CHECK(record.decision == (partial_paths.contains(record.path)
                    ? stsync::core::DecisionChoice::kKeepRemote : stsync::core::DecisionChoice::kSkip));
            CHECK(page.applyBatchDecision(partial_rows, stsync::core::DecisionChoice::kUnresolved) == 3);
            proxy->setActionFilter(DiffTableModel::kFilterPending);
            CHECK(proxy->rowCount() == 3);
            const QString hidden_detail_path = detail->record().path;
            CHECK(page.applyBatchDecision(partial_rows, stsync::core::DecisionChoice::kSkip) == 3);
            CHECK(proxy->rowCount() == 0);
            CHECK(table->selectionModel()->selectedRows().empty());
            // An empty selection does not close the existing detail. It must
            // keep its path identity and show that path's latest decision.
            CHECK(detail->isRecordShown());
            CHECK(detail->record().path == hidden_detail_path);
            CHECK(partial_paths.contains(detail->record().path));
            CHECK(detail->record().decision == stsync::core::DecisionChoice::kSkip);
            const auto empty_revision = controller.preview_revision();
            CHECK(page.applyBatchDecision({}, stsync::core::DecisionChoice::kKeepRemote) == 0);
            CHECK(controller.preview_revision() == empty_revision);
            CHECK(table->selectionModel()->selectedRows().empty());
            CHECK(detail->record().path == hidden_detail_path);
            proxy->setActionFilter(DiffTableModel::kFilterAll);
            const auto invalid_revision = controller.preview_revision();
            CHECK(page.applyBatchDecision({-1, count + 1}, stsync::core::DecisionChoice::kKeepLocal) == 0);
            CHECK(controller.decide_batch({"missing.txt"}, stsync::core::DecisionChoice::kKeepBothRenamed) == 0);
            CHECK(controller.preview_revision() == invalid_revision);
            CHECK(!fs::exists(BaselineStore(root).directory()));
            std::cout << "sync_page_batch N=" << count << " K=" << rows.size()
                      << " call_ms=" << call_ms << " next_event_ms=" << next_event_ms
                      << " selected=" << selected_count << " dark=" << dark << " scale=" << (dark ? 1.5 : 1.0) << std::endl;
        }
        std::cout << "PASS actual SyncPage/controller/model synthetic-files batch path; Qt Linux offscreen only" << std::endl;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << std::endl; return 1; }
    return 0;
}
