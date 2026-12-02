#include "pages/legacy_receive_dialog.hpp"

#include <QAbstractTableModel>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QScrollArea>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>
#include "app/theme.hpp"
#include "widgets/primitives.hpp"

namespace stsync::desktop {

class LegacyManifestModel : public QAbstractTableModel {
public:
    explicit LegacyManifestModel(QObject* parent) : QAbstractTableModel(parent) {}
    void set_manifest(const Manifest& manifest) {
        beginResetModel();
        m_manifest = manifest;
        endResetModel();
    }
    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : static_cast<int>(m_manifest.entries.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : 2; }
    static QString formatBytes(std::uint64_t bytes) {
        if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
            return QStringLiteral("%1 GB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
        }
        if (bytes >= 1024ULL * 1024ULL) {
            return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
        }
        if (bytes >= 1024ULL) {
            return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
        }
        return QStringLiteral("%1 B").arg(bytes);
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rowCount() ||
            (role != Qt::DisplayRole && role != Qt::ToolTipRole)) return {};
        const auto& entry = m_manifest.entries[static_cast<std::size_t>(index.row())];
        return index.column() == 0 ? QVariant(QString::fromStdString(entry.path))
            : QVariant(formatBytes(entry.size_bytes));
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
        return section == 0 ? QStringLiteral("文件路径") : QStringLiteral("大小");
    }
private:
    Manifest m_manifest;
};

LegacyReceiveDialog::LegacyReceiveDialog(QString data_space, QString mapping_id, QWidget* parent)
    : QDialog(parent), m_space(std::move(data_space)), m_mapping(std::move(mapping_id)) {
    setObjectName(QStringLiteral("legacyReceiveDialog"));
    setWindowTitle(QStringLiteral("接收暂存"));
    resize(780, 620);
    const auto& theme = Theme::instance();
    const int margin = theme.scaled(theme.tokens().spaceLg);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Sheet header: what this window does plus a labeled close.
    auto* header = new QWidget(this);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(margin, theme.scaled(theme.tokens().spaceMd), margin,
                                     theme.scaled(theme.tokens().spaceSm));
    headerLayout->setSpacing(theme.scaled(theme.tokens().spaceSm));
    auto* titleColumn = new QVBoxLayout();
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(theme.scaled(2.0));
    titleColumn->addWidget(new Label(QStringLiteral("接收暂存"), TextRole::kTitle, header));
    titleColumn->addWidget(new Label(
        QStringLiteral("从既有手机服务接收文件到本机任务暂存区；接收内容先校验再暂存。"),
        TextRole::kCaption, header));
    headerLayout->addLayout(titleColumn, 1);
    auto* close = new Button(QStringLiteral("关闭"), header);
    close->setVariant(Button::Variant::kGhost);
    close->setCompact(true);
    headerLayout->addWidget(close, 0, Qt::AlignVCenter);
    outer->addWidget(header);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* layout = new QVBoxLayout(content);
    scroll->setWidget(content);
    layout->setContentsMargins(margin, theme.scaled(theme.tokens().spaceSm), margin, margin);
    layout->setSpacing(theme.scaled(theme.tokens().spaceLg));

    // Service connection: one grouped card with its form and inline status.
    auto* connectCard = new Card(content);
    connectCard->body()->addWidget(new SectionHeader(
        QStringLiteral("服务连接"), QStringLiteral("连接后读取手机共享清单"), nullptr, connectCard));
    connectCard->body()->addWidget(new Divider(connectCard));
    auto* form = new QFormLayout();
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_address = new QLineEdit(connectCard);
    m_address->setObjectName(QStringLiteral("legacyAddress"));
    m_address->setAccessibleName(QStringLiteral("服务地址"));
    m_address->setPlaceholderText(QStringLiteral("http://手机地址:端口/"));
    m_username = new QLineEdit(connectCard);
    m_username->setObjectName(QStringLiteral("legacyUsername"));
    m_username->setAccessibleName(QStringLiteral("用户名"));
    m_password = new QLineEdit(connectCard);
    m_password->setObjectName(QStringLiteral("legacyPassword"));
    m_password->setAccessibleName(QStringLiteral("密码"));
    m_password->setEchoMode(QLineEdit::Password);
    form->addRow(QStringLiteral("服务地址"), m_address);
    form->addRow(QStringLiteral("用户名"), m_username);
    form->addRow(QStringLiteral("密码"), m_password);
    m_tasks = new QComboBox(connectCard);
    m_tasks->setObjectName(QStringLiteral("legacyRecoveryTasks"));
    m_tasks->setAccessibleName(QStringLiteral("接收任务"));
    m_tasks->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    form->addRow(QStringLiteral("接收任务"), m_tasks);
    connectCard->body()->addLayout(form);
    layout->addWidget(connectCard);

    // File list and the receive result, in their own card.
    auto* listCard = new Card(content);
    listCard->body()->addWidget(new SectionHeader(
        QStringLiteral("文件清单"),
        QStringLiteral("使用 Ctrl 或 Shift 选择多个文件，接收后先校验"), nullptr, listCard));
    listCard->body()->addWidget(new Divider(listCard));
    m_table = new QTableView(listCard);
    m_table->setMinimumHeight(theme.scaled(140));
    m_table->setObjectName(QStringLiteral("legacyManifest"));
    m_table->setAccessibleName(QStringLiteral("共享文件"));
    m_model = new LegacyManifestModel(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->verticalHeader()->hide();
    listCard->body()->addWidget(m_table, 1);
    m_status = new Label(QStringLiteral("请输入既有服务地址并连接服务。"), TextRole::kBody,
                         listCard);
    m_status->setObjectName(QStringLiteral("legacyStatus"));
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    listCard->body()->addWidget(m_status);
    m_progress = new QProgressBar(listCard);
    m_progress->setAccessibleName(QStringLiteral("接收进度"));
    m_progress->setRange(0, 1000);
    listCard->body()->addWidget(m_progress);
    auto* diagnostics = new Button(QStringLiteral("开发诊断"), listCard);
    diagnostics->setCheckable(true);
    diagnostics->setVariant(Button::Variant::kGhost);
    listCard->body()->addWidget(diagnostics);
    m_diagnostics = new Label({}, TextRole::kBody, listCard);
    m_diagnostics->setWordWrap(true);
    m_diagnostics->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    listCard->body()->addWidget(m_diagnostics);
    m_diagnostics->hide();
    connect(diagnostics, &QAbstractButton::toggled, m_diagnostics, &QWidget::setVisible);
    layout->addWidget(listCard);
    layout->addStretch(1);
    outer->addWidget(scroll, 1);

    // Sticky footer: connect is the preparation step, receive is the committed
    // primary action, cancel stays on the left.
    auto* footer = new QWidget(this);
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(margin, theme.scaled(theme.tokens().spaceSm), margin,
                                     theme.scaled(theme.tokens().spaceMd));
    footerLayout->setSpacing(theme.scaled(theme.tokens().spaceSm));
    m_inspect = new Button(QStringLiteral("连接服务"), footer);
    m_inspect->setObjectName(QStringLiteral("legacyInspect"));
    m_inspect->setVariant(Button::Variant::kSecondary);
    m_receive = new Button(QStringLiteral("接收到暂存区"), footer);
    m_receive->setObjectName(QStringLiteral("legacyReceive"));
    m_receive->setVariant(Button::Variant::kPrimary);
    m_cancelButton = new Button(QStringLiteral("取消任务"), footer);
    m_cancelButton->setVariant(Button::Variant::kGhost);
    footerLayout->addWidget(m_cancelButton);
    footerLayout->addStretch(1);
    footerLayout->addWidget(m_inspect);
    footerLayout->addWidget(m_receive);
    outer->addWidget(footer);
    connect(m_inspect, &QAbstractButton::clicked, this, [this] { inspect_node(); });
    connect(m_receive, &QAbstractButton::clicked, this, [this] { receive_selected(); });
    connect(m_cancelButton, &QAbstractButton::clicked, this, &LegacyReceiveDialog::cancel);
    connect(close, &QAbstractButton::clicked, this, &LegacyReceiveDialog::reject);
    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { refresh_actions(); });
    for (auto* edit : {m_address, m_username, m_password})
        connect(edit, &QLineEdit::textEdited, this, [this] { invalidate(); });
    connect(m_tasks, &QComboBox::currentIndexChanged, this, [this] {
        invalidate();
        const QString id = m_tasks->currentData().toString();
        if (id.isEmpty()) return;
        LegacyReceiveTask task;
        if (load_legacy_receive_task(m_space, id, &task, nullptr))
            m_address->setText(task.endpoint.toString());
    });
    refresh_tasks();
    refresh_actions();
}

LegacyReceiveDialog::~LegacyReceiveDialog() {
    m_cancel.store(true);
    if (m_worker) m_worker->wait();
}

void LegacyReceiveDialog::run(std::function<void()> work, std::function<void()> complete) {
    m_cancel.store(false);
    m_worker = QThread::create(std::move(work));
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, complete = std::move(complete)] {
        m_worker->deleteLater();
        m_worker = nullptr;
        m_progress->setRange(0, 1000);
        complete();
        refresh_actions();
    });
    refresh_actions();
    m_worker->start();
}

void LegacyReceiveDialog::refresh_actions() {
    const bool idle = !busy();
    for (auto* edit : {m_address, m_username, m_password}) edit->setEnabled(idle);
    m_tasks->setEnabled(idle);
    m_table->setEnabled(idle);
    m_inspect->setEnabled(idle);
    m_receive->setEnabled(idle && m_inspection.ok && m_inspection.capabilities.file_read &&
                         !m_table->selectionModel()->selectedRows().isEmpty() && !m_space.isEmpty());
    m_cancelButton->setEnabled(!idle);
}

void LegacyReceiveDialog::invalidate() {
    if (busy()) return;
    m_inspection = {};
    m_client.reset();
    m_model->set_manifest({});
    m_status->setText(QStringLiteral("连接信息已就绪，请连接服务。"));
    refresh_actions();
}

void LegacyReceiveDialog::refresh_tasks() {
    const QString selected = m_tasks->currentData().toString();
    const QSignalBlocker blocker(m_tasks);
    m_tasks->clear();
    m_tasks->addItem(QStringLiteral("新接收任务"), QString());
    for (const auto& task : legacy_receive_tasks(m_space)) {
        if (task.mapping_id != m_mapping) continue;
        m_tasks->addItem((task.received ? QStringLiteral("已接收 · ") : QStringLiteral("待恢复 · ")) +
            QString::fromStdString(task.entry.path) + QStringLiteral(" · ") + task.id.left(8), task.id);
    }
    const int index = m_tasks->findData(selected);
    if (index >= 0) m_tasks->setCurrentIndex(index);
}

bool LegacyReceiveDialog::inspect_node() {
    if (busy()) return false;
    invalidate();
    m_endpoint = QUrl(m_address->text().trimmed(), QUrl::StrictMode);
    m_client = std::make_unique<LegacyHttpClient>(m_endpoint);
    const QString username = m_username->text();
    QByteArray password = m_password->text().toUtf8();
    m_password->clear();
    const auto report = std::make_shared<LegacyInspection>();
    m_status->setText(QStringLiteral("正在认证并读取共享清单…"));
    m_progress->setRange(0, 0);
    run([this, report, username, password = std::move(password)]() mutable {
        *report = m_client->inspect(username, password, m_mapping.toStdString(),
                                   [this] { return m_cancel.load(); });
        password.fill('\0');
    }, [this, report] {
        m_inspection = *report;
        m_model->set_manifest(report->manifest);
        if (report->ok) {
            m_status->setText(QStringLiteral("已连接 · %1 项 · 可读取清单和文件。运行资料部署等待保存、暂停与关联验证。")
                .arg(report->manifest.entries.size()));
            if (m_model->rowCount() > 0) m_table->selectRow(0);
            const QString id = m_tasks->currentData().toString();
            LegacyReceiveTask task;
            if (!id.isEmpty() && load_legacy_receive_task(m_space, id, &task, nullptr)) {
                for (std::size_t i = 0; i < report->manifest.entries.size(); ++i)
                    if (report->manifest.entries[i].path == task.entry.path) {
                        m_table->clearSelection();
                        m_table->selectRow(static_cast<int>(i));
                    }
            }
        } else {
            m_diagnostics->setText(report->error);
            m_status->setText(QStringLiteral("无法连接手机服务。请检查地址、账户和密码，保持手机应用打开后重试。"));
        }
        emit operationFinished(report->ok);
    });
    return true;
}

bool LegacyReceiveDialog::receive_selected() {
    const auto rows = m_table->selectionModel()->selectedRows();
    if (busy() || !m_client || !m_inspection.ok || !m_inspection.capabilities.file_read ||
        m_space.isEmpty() || rows.isEmpty()) return false;
    std::vector<ManifestEntry> entries;
    for (const auto& row : rows) {
        if (row.row() < 0 || row.row() >= m_model->rowCount()) return false;
        entries.push_back(m_inspection.manifest.entries[static_cast<std::size_t>(row.row())]);
    }
    const QString resume = m_tasks->currentData().toString();
    if (!resume.isEmpty() && entries.size() != 1) {
        m_status->setText(QStringLiteral("恢复单项任务时请选择对应文件；批量接收请选择新接收任务。"));
        return false;
    }
    struct Result { bool ok{false}; QString id; QString output; QString error; };
    const auto result = std::make_shared<Result>();
    m_status->setText(QStringLiteral("正在接收到任务暂存区…"));
    m_progress->setValue(0);
    run([this, entries, resume, result] {
        QElapsedTimer throttle;
        throttle.start();
        const auto progress = [this, &throttle](std::size_t index, std::size_t count,
                                               std::uint64_t done, std::uint64_t total) {
                if (throttle.elapsed() < 100 && done != total) return;
                throttle.restart();
                QMetaObject::invokeMethod(this, [this, index, count, done, total] {
                    const double fraction = total == 0 ? 0.0 : static_cast<double>(done) / static_cast<double>(total);
                    m_progress->setValue(static_cast<int>((static_cast<double>(index) + fraction) /
                        static_cast<double>(count) * 1000));
                    m_status->setText(QStringLiteral("已完成 %1 / %2 项，当前文件 %3 / %4")
                        .arg(index).arg(count)
                        .arg(LegacyManifestModel::formatBytes(done), LegacyManifestModel::formatBytes(total)));
                }, Qt::QueuedConnection);
            };
        if (resume.isEmpty()) {
            result->ok = receive_legacy_batch(*m_client, m_endpoint, m_inspection, entries, m_space,
                &result->error, [this] { return m_cancel.load(); }, progress);
            result->output = QStringLiteral("%1 个文件").arg(entries.size());
        } else {
            result->ok = receive_legacy_task(*m_client, m_endpoint, m_inspection, entries.front(), m_space, resume,
                &result->id, &result->output, &result->error, [this] { return m_cancel.load(); },
                [&](std::uint64_t done, std::uint64_t total) { progress(0, 1, done, total); });
        }
    }, [this, result] {
        m_diagnostics->setText(result->ok ? result->output : result->error);
        m_status->setText(result->ok ? QStringLiteral("已校验并暂存。文件保存在接收位置的任务中。") :
            QStringLiteral("接收未完成。请检查手机连接、接收位置和剩余空间，重新连接服务后恢复。"));
        if (result->ok) m_progress->setValue(1000);
        refresh_tasks();
        emit operationFinished(result->ok);
    });
    return true;
}

void LegacyReceiveDialog::cancel() { m_cancel.store(true); }
void LegacyReceiveDialog::reject() {
    if (busy()) { cancel(); m_status->setText(QStringLiteral("正在取消，请稍后关闭。")); return; }
    QDialog::reject();
}
int LegacyReceiveDialog::entry_count() const { return m_model->rowCount(); }
QString LegacyReceiveDialog::status_text() const { return m_status->text(); }

}  // namespace stsync::desktop
