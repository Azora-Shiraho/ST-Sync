#include "pages/sync_page.hpp"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QPair>
#include <QTableView>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "sync/demo_data.hpp"

using stsync::core::DecisionChoice;

namespace stsync::desktop {

SyncPage::SyncPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    m_scanButton = new Button(QStringLiteral("扫描差异"), this);
    m_scanButton->setVariant(Button::Variant::kPrimary);
    m_scanButton->setIcon(Icon::kSync);
    connect(m_scanButton, &QAbstractButton::clicked, this, &SyncPage::startScan);

    m_executeButton = new Button(QStringLiteral("执行同步"), this);
    m_executeButton->setVariant(Button::Variant::kSecondary);
    m_executeButton->setIcon(Icon::kArrowRight);
    connect(m_executeButton, &QAbstractButton::clicked, this, &SyncPage::runExecution);

    m_model = new DiffTableModel(this);
    m_proxy = new DiffFilterProxy(this);
    m_proxy->setSourceModel(m_model);

    auto* content = new QWidget(this);
    auto* contentLayout = new QHBoxLayout(content);
    contentLayout->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceLg),
                                      theme.scaled(t.contentMargin), theme.scaled(t.spaceMd));
    contentLayout->setSpacing(theme.scaled(t.spaceMd));

    auto* leftColumn = new QWidget(content);
    auto* leftLayout = new QVBoxLayout(leftColumn);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(theme.scaled(t.spaceMd));
    leftLayout->addWidget(buildContextStrip());
    leftLayout->addWidget(buildFilterRow());
    leftLayout->addWidget(buildTableArea(), 1);
    leftLayout->addWidget(buildBulkBar());
    contentLayout->addWidget(leftColumn, 1);

    m_detail = new SyncDetailPanel(content);
    contentLayout->addWidget(m_detail, 0);
    connect(m_detail, &SyncDetailPanel::decisionRequested, this,
            [this](int sourceRow, DecisionChoice choice) {
                m_model->setDecision(sourceRow, choice);
                if (sourceRow >= 0 && sourceRow < m_model->recordCount()) {
                    m_detail->updateRecord(m_model->record(sourceRow));
                }
                refreshSummary();
            });
    connect(m_detail, &SyncDetailPanel::closed, this, [this] { m_table->setFocus(); });

    outer->addWidget(content, 1);

    connect(m_model, &DiffTableModel::summaryChanged, this, &SyncPage::refreshSummary);
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        m_table->verticalHeader()->setDefaultSectionSize(scaledRowHeight());
        m_detail->refreshFromTheme();
        refreshSummary();
    });
    refreshSummary();
    reflowFilterRow();
}

QString SyncPage::pageSubtitle() const {
    return QStringLiteral("设备、范围、差异与裁决");
}

QVector<QWidget*> SyncPage::secondaryActions() {
    return {m_executeButton};
}

void SyncPage::activate() {
    refreshSummary();
}

QWidget* SyncPage::buildContextStrip() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(this);
    card->setPadded(true);

    auto* headerRow = new QWidget(card);
    auto* headerLayout = new QHBoxLayout(headerRow);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(theme.scaled(t.spaceSm));
    auto* sectionTitle = new Label(QStringLiteral("连接与范围"), TextRole::kSection, headerRow);
    // The chips keep their full text width, so the explanation lives in a
    // tooltip instead of a caption that only fits at wide widths.
    sectionTitle->setToolTip(QStringLiteral("设备、连接方式与目录范围"));
    headerLayout->addWidget(sectionTitle);
    headerLayout->addStretch(1);
    m_connectionPill = new StatusPill(headerRow);
    m_connectionPill->setStatus(Icon::kLink, QStringLiteral("未连接"), StatusPill::Tone::kNeutral);
    headerLayout->addWidget(m_connectionPill);
    m_demoPill = new StatusPill(headerRow);
    m_demoPill->setStatus(Icon::kInfo, QStringLiteral("预览数据未载入"), StatusPill::Tone::kNeutral);
    headerLayout->addWidget(m_demoPill);
    card->body()->addWidget(headerRow);
    card->body()->addWidget(new Divider(card));

    auto* infoRow = new QWidget(card);
    auto* infoLayout = new QHBoxLayout(infoRow);
    infoLayout->setContentsMargins(0, 0, 0, 0);
    infoLayout->setSpacing(theme.scaled(t.spaceXl));
    auto* deviceColumn = new QVBoxLayout();
    deviceColumn->setSpacing(theme.scaled(2.0));
    deviceColumn->addWidget(new Label(QStringLiteral("设备"), TextRole::kCaption, infoRow));
    m_deviceLabel = new Label(QString(), TextRole::kBody, infoRow);
    m_deviceLabel->setSelectable(true);
    deviceColumn->addWidget(m_deviceLabel);
    infoLayout->addLayout(deviceColumn);
    auto* scopeColumn = new QVBoxLayout();
    scopeColumn->setSpacing(theme.scaled(2.0));
    scopeColumn->addWidget(new Label(QStringLiteral("目录范围"), TextRole::kCaption, infoRow));
    m_scopeLabel = new Label(QString(), TextRole::kPath, infoRow);
    m_scopeLabel->setSelectable(true);
    scopeColumn->addWidget(m_scopeLabel);
    infoLayout->addLayout(scopeColumn, 1);
    card->body()->addWidget(infoRow);

    const AppSettings& settings = AppSettings::instance();
    const QString peer = settings.peerAddress();
    m_deviceLabel->setText(peer.isEmpty() ? QStringLiteral("未配对设备（等待首次设置或配对）") : peer);
    const QString scope = settings.profilePath();
    m_scopeLabel->setText(scope.isEmpty() ? QStringLiteral("尚未选择目录范围") : scope);
    m_scopeLabel->setToolTip(scope);
    return card;
}

QWidget* SyncPage::buildFilterRow() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* row = new QWidget(this);
    row->setObjectName(QStringLiteral("syncFilterBar"));
    m_filterGrid = new QGridLayout(row);
    m_filterGrid->setContentsMargins(0, 0, 0, 0);
    m_filterGrid->setSpacing(theme.scaled(t.spaceSm));

    m_statusFilter = new SegmentedControl(row);
    m_statusFilter->setObjectName(QStringLiteral("syncFilterStatus"));
    m_statusFilter->addSegment(QStringLiteral("全部"));
    m_statusFilter->addSegment(QStringLiteral("待裁决"));
    m_statusFilter->addSegment(QStringLiteral("推送"));
    m_statusFilter->addSegment(QStringLiteral("拉取"));
    m_statusFilter->addSegment(QStringLiteral("删除"));
    m_statusFilter->addSegment(QStringLiteral("一致"));
    connect(m_statusFilter, &SegmentedControl::currentChanged, this, [this](int) { applyFilters(); });
    m_filterGrid->addWidget(m_statusFilter, 0, 0);

    m_directionFilter = new SegmentedControl(row);
    m_directionFilter->setObjectName(QStringLiteral("syncFilterDirection"));
    m_directionFilter->addSegment(QStringLiteral("全部方向"));
    m_directionFilter->addSegment(QStringLiteral("→ 另一端"));
    m_directionFilter->addSegment(QStringLiteral("→ 本机"));
    m_directionFilter->addSegment(QStringLiteral("两端"));
    connect(m_directionFilter, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilters(); });
    m_filterGrid->addWidget(m_directionFilter, 0, 1);

    m_searchEdit = new QLineEdit(row);
    m_searchEdit->setObjectName(QStringLiteral("syncFilterSearch"));
    m_searchEdit->setPlaceholderText(QStringLiteral("按路径筛选（支持中文与表情名称）"));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setMinimumWidth(theme.scaled(150.0));
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString&) { applyFilters(); });
    m_filterGrid->addWidget(m_searchEdit, 0, 2);
    m_filterGrid->setColumnStretch(2, 1);

    m_countLabel = new Label(QString(), TextRole::kCaption, row);
    m_countLabel->setObjectName(QStringLiteral("syncFilterCount"));
    m_countLabel->setSelectable(true);
    // The summary is a whole line of text: it wraps instead of being clipped by
    // the window edge when the detail panel narrows the table.
    m_countLabel->setWordWrap(true);
    m_filterGrid->addWidget(m_countLabel, 1, 0, 1, 3);
    m_filterRow = row;
    return row;
}

void SyncPage::reflowFilterRow() {
    if (m_filterRow == nullptr || m_filterGrid == nullptr) {
        return;
    }
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const int gap = theme.scaled(t.spaceSm);
    const int available = m_filterRow->width();
    const int statusWidth = m_statusFilter->sizeHint().width();
    const int directionWidth = m_directionFilter->sizeHint().width();
    const int searchWidth = theme.scaled(150.0);
    // The filter row wraps in whole blocks instead of squeezing its controls:
    // every visible control keeps its own rect and the count line stays whole.
    const bool filtersSideBySide = available >= statusWidth + directionWidth + gap;
    const bool searchOnFilterLine =
        filtersSideBySide && available >= statusWidth + directionWidth + searchWidth + 2 * gap;
    if (searchOnFilterLine) {
        // One line for both filters and the search, then the summary.
        m_filterGrid->addWidget(m_statusFilter, 0, 0);
        m_filterGrid->addWidget(m_directionFilter, 0, 1);
        m_filterGrid->addWidget(m_searchEdit, 0, 2);
        m_filterGrid->addWidget(m_countLabel, 1, 0, 1, 3);
        m_filterGrid->setColumnStretch(0, 0);
        m_filterGrid->setColumnStretch(1, 0);
        m_filterGrid->setColumnStretch(2, 1);
        return;
    }
    if (filtersSideBySide) {
        // The filters still fit next to each other; the search moves below them.
        m_filterGrid->addWidget(m_statusFilter, 0, 0);
        m_filterGrid->addWidget(m_directionFilter, 0, 1);
        m_filterGrid->addWidget(m_searchEdit, 1, 0, 1, 2);
        m_filterGrid->addWidget(m_countLabel, 2, 0, 1, 2);
        m_filterGrid->setColumnStretch(0, 0);
        m_filterGrid->setColumnStretch(1, 1);
        m_filterGrid->setColumnStretch(2, 0);
        return;
    }
    // Very narrow: every block takes its own line.
    m_filterGrid->addWidget(m_statusFilter, 0, 0);
    m_filterGrid->addWidget(m_directionFilter, 1, 0);
    m_filterGrid->addWidget(m_searchEdit, 2, 0);
    m_filterGrid->addWidget(m_countLabel, 3, 0);
    m_filterGrid->setColumnStretch(0, 1);
    m_filterGrid->setColumnStretch(1, 0);
    m_filterGrid->setColumnStretch(2, 0);
}

void SyncPage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    reflowFilterRow();
}

QWidget* SyncPage::buildTableArea() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_tableArea = new QWidget(this);
    auto* layout = new QVBoxLayout(m_tableArea);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));

    m_empty = new EmptyState(
        Icon::kSync, QStringLiteral("尚未扫描"),
        QStringLiteral("正式页面在此展示真实业务状态：扫描结果、范围与待裁决冲突。"
                       "预览数据请使用顶部「演示数据」菜单，二者互不影响。"),
        nullptr, m_tableArea);
    layout->addWidget(m_empty, 1);

    m_table = new QTableView(m_tableArea);
    m_table->setModel(m_proxy);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setShowGrid(false);
    m_table->setWordWrap(false);
    // Paths are long and share a common prefix; middle elision keeps the leaf
    // name, which is what tells two rows apart.
    m_table->setTextElideMode(Qt::ElideMiddle);
    m_table->setSortingEnabled(true);
    m_table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->setAccessibleName(QStringLiteral("差异表"));
    QHeaderView* header = m_table->horizontalHeader();
    header->setSectionsMovable(false);
    header->setHighlightSections(false);
    header->setSectionResizeMode(QHeaderView::Fixed);
    header->setSectionResizeMode(DiffTableModel::kPath, QHeaderView::Stretch);
    header->setStretchLastSection(false);
    header->setSortIndicatorShown(true);
    // ResizeToContents would scan every row, which is unusable at 32000 rows.
    header->resizeSection(DiffTableModel::kStatus, 168);
    header->resizeSection(DiffTableModel::kDirection, 132);
    header->resizeSection(DiffTableModel::kLocal, 150);
    header->resizeSection(DiffTableModel::kRemote, 150);
    header->resizeSection(DiffTableModel::kDecision, 128);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_table->verticalHeader()->setDefaultSectionSize(scaledRowHeight());
    m_empty->setVisible(true);
    m_table->setVisible(false);
    layout->addWidget(m_table, 1);

    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { refreshSelection(); });
    connect(m_table, &QTableView::doubleClicked, this, [this] { openDetailForCurrent(); });
    return m_tableArea;
}

QWidget* SyncPage::buildBulkBar() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_bulkBar = new QWidget(this);
    auto* layout = new QHBoxLayout(m_bulkBar);
    layout->setContentsMargins(theme.scaled(t.spaceMd), theme.scaled(t.spaceSm),
                               theme.scaled(t.spaceMd), theme.scaled(t.spaceSm));
    layout->setSpacing(theme.scaled(t.spaceSm));
    m_bulkLabel = new Label(QString(), TextRole::kBody, m_bulkBar);
    layout->addWidget(m_bulkLabel);
    layout->addStretch(1);

    const QVector<QPair<QString, DecisionChoice>> choices{
        {QStringLiteral("保留本机"), DecisionChoice::kKeepLocal},
        {QStringLiteral("保留另一端"), DecisionChoice::kKeepRemote},
        {QStringLiteral("两者保留"), DecisionChoice::kKeepBothRenamed},
        {QStringLiteral("跳过"), DecisionChoice::kSkip},
    };
    for (const auto& item : choices) {
        auto* button = new Button(item.first, m_bulkBar);
        button->setVariant(Button::Variant::kSecondary);
        button->setCompact(true);
        connect(button, &QAbstractButton::clicked, this,
                [this, choice = item.second] { applyDecisionToSelection(choice); });
        layout->addWidget(button);
    }
    auto* clearButton = new Button(QStringLiteral("清除选择"), m_bulkBar);
    clearButton->setVariant(Button::Variant::kGhost);
    clearButton->setCompact(true);
    connect(clearButton, &QAbstractButton::clicked, this, [this] { m_table->clearSelection(); });
    layout->addWidget(clearButton);
    m_bulkBar->setVisible(false);
    return m_bulkBar;
}

int SyncPage::scaledRowHeight() const {
    return Theme::instance().scaled(Theme::instance().tokens().rowHeight);
}

int SyncPage::visibleRowCount() const {
    return m_proxy->rowCount();
}

void SyncPage::applyFilters() {
    m_proxy->setActionFilter(m_statusFilter->currentIndex());
    m_proxy->setDirectionFilter(m_directionFilter->currentIndex());
    m_proxy->setSearchText(m_searchEdit->text());
    refreshSummary();
}

void SyncPage::refreshSummary() {
    const int total = m_model->recordCount();
    const bool loaded = total > 0;
    m_empty->setVisible(!loaded);
    m_table->setVisible(loaded);
    m_demoPill->setStatus(loaded ? Icon::kInfo : Icon::kInfo,
                          loaded ? QStringLiteral("预览数据 %1 条").arg(total)
                                 : QStringLiteral("预览数据未载入"),
                          loaded ? StatusPill::Tone::kWarning : StatusPill::Tone::kNeutral);
    if (!loaded) {
        m_countLabel->setText(QStringLiteral("无数据"));
        m_executeButton->setEnabled(false);
        return;
    }
    const int visible = m_proxy->rowCount();
    m_countLabel->setText(QStringLiteral("显示 %1 / 共 %2 · 冲突 %3 · 待裁决 %4")
                              .arg(visible)
                              .arg(total)
                              .arg(m_model->conflictCount())
                              .arg(m_model->pendingDecisionCount()));
    m_executeButton->setEnabled(m_model->pendingDecisionCount() == 0);
    m_executeButton->setToolTip(m_model->pendingDecisionCount() == 0
                                    ? QStringLiteral("按当前裁决汇总推送、拉取、删除与跳过项")
                                    : QStringLiteral("仍有 %1 项待裁决").arg(
                                          m_model->pendingDecisionCount()));
}

void SyncPage::refreshSelection() {
    const QModelIndexList selected = m_table->selectionModel()->selectedRows();
    if (selected.size() < 2) {
        m_bulkBar->setVisible(false);
        if (selected.size() == 1) {
            openDetailForCurrent();
        }
        return;
    }
    m_bulkBar->setVisible(true);
    m_bulkLabel->setText(QStringLiteral("已选 %1 项 · 批量裁决只影响存在冲突的条目")
                             .arg(selected.size()));
    openDetailForCurrent();
}

void SyncPage::openDetailForCurrent() {
    const QModelIndexList selected = m_table->selectionModel()->selectedRows();
    if (selected.isEmpty()) {
        return;
    }
    const int proxyRow = selected.first().row();
    openDetailForProxyRow(proxyRow);
}

void SyncPage::openDetailForProxyRow(int proxyRow) {
    const QModelIndex proxyIndex = m_proxy->index(proxyRow, 0);
    if (!proxyIndex.isValid()) {
        return;
    }
    const QModelIndex sourceIndex = m_proxy->mapToSource(proxyIndex);
    if (!sourceIndex.isValid()) {
        return;
    }
    const QRect rect = m_table->visualRect(proxyIndex);
    const double anchor = m_table->mapTo(m_detail->parentWidget(), rect.center()).x();
    m_detail->showRecord(m_model->record(sourceIndex.row()), sourceIndex.row(), anchor, true);
}

void SyncPage::selectRows(const QVector<int>& proxyRows) {
    m_table->clearSelection();
    for (int row : proxyRows) {
        const QModelIndex index = m_proxy->index(row, 0);
        if (index.isValid()) {
            m_table->selectionModel()->select(index,
                                              QItemSelectionModel::Select |
                                                  QItemSelectionModel::Rows);
        }
    }
    if (!proxyRows.isEmpty()) {
        m_table->scrollTo(m_proxy->index(proxyRows.first(), 0));
    }
}

void SyncPage::applyDecisionToSelection(DecisionChoice choice) {
    const QModelIndexList selected = m_table->selectionModel()->selectedRows();
    QVector<int> rows;
    rows.reserve(selected.size());
    for (const QModelIndex& index : selected) {
        const QModelIndex source = m_proxy->mapToSource(index);
        if (source.isValid()) {
            rows.append(source.row());
        }
    }
    m_model->setDecisions(rows, choice);
    refreshSummary();
    const int shown = m_detail->sourceRow();
    if (m_detail->isRecordShown() && shown >= 0 && shown < m_model->recordCount()) {
        m_detail->updateRecord(m_model->record(shown));
    }
}

void SyncPage::startScan() {
    emit taskRequested(QStringLiteral("scan-diff"), QStringLiteral("扫描差异"),
                       QStringLiteral("样机任务：真实扫描在 P3 接入公共判定与文件清单"));
    if (!demoLoaded()) {
        m_empty->setVisible(true);
    }
}

void SyncPage::runExecution() {
    const int pending = m_model->pendingDecisionCount();
    emit taskRequested(QStringLiteral("execute-sync"), QStringLiteral("执行同步"),
                       pending == 0
                           ? QStringLiteral("样机任务：执行前汇总推送、拉取、删除与跳过项")
                           : QStringLiteral("仍有 %1 项待裁决，执行前需要先处理").arg(pending));
}

void SyncPage::setDemoData(bool enabled) {
    if (!enabled) {
        m_model->clearRecords();
        m_detail->closePanel(false);
        m_statusFilter->setCurrentIndex(0);
        m_directionFilter->setCurrentIndex(0);
        m_searchEdit->clear();
        applyFilters();
        return;
    }
    m_model->setRecords(demo::makeRecords(demo::kDefaultRecordCount));
    m_statusFilter->setCurrentIndex(0);
    m_directionFilter->setCurrentIndex(0);
    m_searchEdit->clear();
    applyFilters();
    if (m_detail->isOpen()) {
        m_detail->closePanel(false);
    }
}

}  // namespace stsync::desktop