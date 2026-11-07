#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "pages/sync_page.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QItemSelection>
#include <QLabel>
#include <QPersistentModelIndex>
#include <QSet>
#include <QTableView>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

#define CHECK(value) do { if (!(value)) throw std::runtime_error(std::to_string(__LINE__) + ": " + #value); } while (false)
using namespace stsync::desktop;
namespace fs = std::filesystem;
static void wait_idle(SyncController& controller) {
    QElapsedTimer timer; timer.start();
    while (controller.busy() && timer.elapsed() < 120000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(!controller.busy()); QApplication::processEvents();
}
static void check_stable_row_update() {
    DiffTableModel model;
    QVector<DiffRecord> records(2);
    records[0].path = QStringLiteral("a.txt"); records[1].path = QStringLiteral("b.txt");
    model.setRecords(records);
    int resets = 0, changes = 0;
    QObject::connect(&model, &QAbstractItemModel::modelReset, &model, [&] { ++resets; });
    QObject::connect(&model, &QAbstractItemModel::dataChanged, &model, [&] { ++changes; });
    QPersistentModelIndex identity(model.index(1, 0));
    auto updated = records;
    updated[1].displayName = QStringLiteral("stale identity");
    updated[1].decision = stsync::core::DecisionChoice::kSkip;
    CHECK(model.updateRecordsInPlace(std::move(updated)));
    CHECK(resets == 0 && changes == 1 && identity.isValid());
    CHECK(model.record(identity.row()).path == QStringLiteral("b.txt"));
    CHECK(model.record(1).displayName == QStringLiteral("b.txt"));
    CHECK(model.record(1).decision == stsync::core::DecisionChoice::kSkip);
    for (int mismatch = 0; mismatch < 4; ++mismatch) {
        auto rejected = records;
        if (mismatch == 0) rejected.removeLast();
        if (mismatch == 1) std::swap(rejected[0], rejected[1]);
        if (mismatch == 2) rejected[1].path = QStringLiteral("changed.txt");
        if (mismatch == 3) {
            rejected[1].path = rejected[0].path;
            model.setRecords(rejected); // Even matching duplicate paths are ambiguous.
        }
        const auto expectedSize = rejected.size();
        const auto expectedFirst = rejected.first().path;
        const auto before = model.records();
        const int beforeResets = resets, beforeChanges = changes;
        CHECK(!model.updateRecordsInPlace(std::move(rejected)));
        CHECK(rejected.size() == expectedSize && rejected.first().path == expectedFirst);
        CHECK(resets == beforeResets && changes == beforeChanges);
        CHECK(model.records().size() == before.size());
        for (qsizetype row = 0; row < before.size(); ++row) {
            CHECK(model.record(row).path == before[row].path);
            CHECK(model.record(row).decision == before[row].decision);
            CHECK(model.record(row).displayName == before[row].displayName);
        }
    }
}
static void check_selection_summary() {
    SyncPage page;
    QVector<DiffRecord> records(12);
    for (int row = 0; row < records.size(); ++row)
        records[row].path = QStringLiteral("selection-%1.txt").arg(row, 2, 10, QLatin1Char('0'));
    page.model()->setRecords(records);
    page.resize(1280, 900); page.show(); QApplication::processEvents();
    auto* table = page.tableView();
    auto* proxy = page.proxy();
    auto* selectionModel = table->selectionModel();
    auto* detail = page.detailPanel();
    // The range shortcut depends on this concrete model's uniform row flags.
    for (int row = 0; row < proxy->rowCount(); ++row)
        for (int column = 0; column < proxy->columnCount(); ++column) {
            const auto flags = proxy->flags(proxy->index(row, column));
            CHECK(flags.testFlag(Qt::ItemIsSelectable) && flags.testFlag(Qt::ItemIsEnabled));
        }
    for (const auto order : {Qt::AscendingOrder, Qt::DescendingOrder}) {
        proxy->sort(DiffTableModel::kPath, order);
        for (int scenario = 0; scenario < 9; ++scenario) {
            QItemSelection selection;
            const auto add = [&](int top, int left, int bottom, int right) {
                selection.select(proxy->index(top, left), proxy->index(bottom, right));
            };
            const int lastColumn = proxy->columnCount() - 1;
            if (scenario == 0) add(0, 0, 11, lastColumn); // Full contiguous range.
            if (scenario == 1) add(3, 0, 7, lastColumn); // Nonzero start.
            if (scenario == 2) add(4, 0, 4, lastColumn); // Exactly one full row.
            if (scenario == 3) add(2, 0, 8, lastColumn - 1); // Partial rows, no complete row.
            if (scenario == 4) { add(8, 0, 9, lastColumn); add(1, 0, 2, lastColumn); }
            if (scenario == 5) { add(1, 0, 5, 1); add(3, 2, 7, lastColumn); }
            if (scenario == 6) { add(8, 0, 8, lastColumn); add(0, 1, 3, lastColumn); }
            if (scenario == 7) add(1, 1, 3, lastColumn); // No selected column zero.
            // Scenario 8 clears the selection and retains the existing detail.
            const QString before = detail->isRecordShown() ? detail->record().path : QString();
            selectionModel->select(selection, QItemSelectionModel::ClearAndSelect);
            const auto expected = selectionModel->selectedRows();
            QLabel* bulkLabel = nullptr;
            for (auto* label : page.findChildren<QLabel*>()) {
                if (label->text().startsWith(QStringLiteral("已选 "))) { bulkLabel = label; break; }
            }
            CHECK(bulkLabel);
            CHECK(bulkLabel->parentWidget()->isHidden() == (expected.size() < 2));
            if (expected.size() >= 2)
                CHECK(bulkLabel->text().startsWith(QStringLiteral("已选 %1 项").arg(expected.size())));
            if (expected.empty()) {
                CHECK(detail->record().path == before);
            } else {
                const QString expectedPath = page.model()->record(proxy->mapToSource(expected.first()).row()).path;
                CHECK(detail->isRecordShown() && detail->record().path == expectedPath);
                // Double-click must use the same first complete row, not currentIndex.
                selectionModel->setCurrentIndex(proxy->index(10, 0), QItemSelectionModel::NoUpdate);
                page.openDetailForProxyRow(10);
                table->doubleClicked(proxy->index(10, 0));
                CHECK(detail->record().path == expectedPath);
            }
        }
    }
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
        check_stable_row_update();
        check_selection_summary();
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
            int selection_changes = 0, model_resets = 0;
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
            auto* source = qobject_cast<QSortFilterProxyModel*>(table->model())->sourceModel();
            QObject::connect(source, &QAbstractItemModel::modelReset, &page, [&] { ++model_resets; });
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
            CHECK(model_resets == 0);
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
            CHECK(model_resets == 0);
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
            proxy->sort(DiffTableModel::kDecision, Qt::DescendingOrder);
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
            // Removing only part of a filtered selection must preserve the survivors.
            CHECK(page.applyBatchDecision(partial_rows, stsync::core::DecisionChoice::kUnresolved) == 3);
            CHECK(proxy->rowCount() == 3);
            QItemSelection pendingSelection(proxy->index(0, 0), proxy->index(2, proxy->columnCount() - 1));
            table->selectionModel()->select(pendingSelection,
                QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            auto survivors = partial_paths;
            survivors.remove(model->record(partial_rows.first()).path);
            CHECK(page.applyBatchDecision({partial_rows.first()}, stsync::core::DecisionChoice::kSkip) == 1);
            CHECK(proxy->rowCount() == 2);
            QSet<QString> survivingSelection;
            for (const auto& index : table->selectionModel()->selectedRows())
                survivingSelection.insert(model->record(proxy->mapToSource(index).row()).path);
            CHECK(survivingSelection == survivors);
            CHECK(detail->isRecordShown() && survivors.contains(detail->record().path));
            const auto filteredRows = table->selectionModel()->selectedRows();
            CHECK(filteredRows.size() == 2);
            CHECK(detail->record().path == model->record(proxy->mapToSource(filteredRows.first()).row()).path);
            bool filteredCountShown = false;
            for (auto* label : page.findChildren<QLabel*>())
                if (label->text().startsWith(QStringLiteral("已选 2 项")) && !label->parentWidget()->isHidden())
                    filteredCountShown = true;
            CHECK(filteredCountShown);
            CHECK(detail->record().decision == stsync::core::DecisionChoice::kUnresolved);
            proxy->setActionFilter(DiffTableModel::kFilterAll);
            const auto invalid_revision = controller.preview_revision();
            CHECK(page.applyBatchDecision({-1, count + 1}, stsync::core::DecisionChoice::kKeepLocal) == 0);
            CHECK(controller.decide_batch({"missing.txt"}, stsync::core::DecisionChoice::kKeepBothRenamed) == 0);
            CHECK(controller.preview_revision() == invalid_revision);
            CHECK(!fs::exists(BaselineStore(root).directory()));
            // A replaced/reordered model must use the old stable-path reset fallback.
            for (bool extra : {false, true}) {
                auto altered = model->records();
                if (extra) { DiffRecord added; added.path = QStringLiteral("not-in-session.txt"); altered.append(added); }
                else std::swap(altered[0], altered[1]);
                model->setRecords(altered);
                const QString selectedPath = model->record(0).path;
                const auto selectedIndex = proxy->mapFromSource(model->index(0, 0));
                table->selectionModel()->select(selectedIndex,
                    QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                const int beforeResets = model_resets;
                CHECK(page.applyBatchDecision({0}, stsync::core::DecisionChoice::kKeepLocal) == 1);
                CHECK(model_resets == beforeResets + 1);
                const auto selectedRows = table->selectionModel()->selectedRows();
                CHECK(selectedRows.size() == 1);
                CHECK(model->record(proxy->mapToSource(selectedRows.first()).row()).path == selectedPath);
                CHECK(detail->record().path == selectedPath);
            }
            std::cout << "sync_page_batch N=" << count << " K=" << rows.size()
                      << " call_ms=" << call_ms << " next_event_ms=" << next_event_ms
                      << " selected=" << selected_count << " dark=" << dark << " scale=" << (dark ? 1.5 : 1.0) << std::endl;
        }
        std::cout << "PASS actual SyncPage/controller/model synthetic-files batch path; Qt Linux offscreen only" << std::endl;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << std::endl; return 1; }
    return 0;
}
