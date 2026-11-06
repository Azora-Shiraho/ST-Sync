#pragma once

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QScopedValueRollback>
#include <QTimer>
#include <QWidget>
#include <algorithm>
#include <functional>
#include <memory>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include "main_window.hpp"
#include "app/theme.hpp"
#include "pages/logs_page.hpp"

namespace stsync::desktop {

inline qint64 navigationTimestamp100ns() {
#ifdef Q_OS_WIN
    LARGE_INTEGER counter{}, frequency{};
    if (QueryPerformanceCounter(&counter) && QueryPerformanceFrequency(&frequency))
        return static_cast<qint64>(static_cast<long double>(counter.QuadPart) * 10000000.0L / frequency.QuadPart);
#endif
    return 0;
}

// Used only when the explicit diagnostics option is present. Ordinary launches
// still construct QApplication directly and have no notify instrumentation.
class NavigationTimingApplication final : public QApplication {
public:
    using Observer = std::function<void(QObject*, QEvent::Type, qint64)>;
    NavigationTimingApplication(int& argc, char** argv) : QApplication(argc, argv) {}
    void setObserver(Observer observer) { m_observer = std::move(observer); }
    bool notify(QObject* receiver, QEvent* event) override {
        const auto type = event->type();
        if (!m_observer || (type != QEvent::Paint && type != QEvent::LayoutRequest && type != QEvent::UpdateRequest))
            return QApplication::notify(receiver, event);
        int& depth = type == QEvent::Paint ? m_paintDepth : type == QEvent::LayoutRequest ? m_layoutDepth : m_updateDepth;
        const bool outermost = depth == 0;
        QScopedValueRollback<int> nested(depth, depth + 1);
        if (!outermost) return QApplication::notify(receiver, event);
        QPointer<QObject> guard(receiver);
        QElapsedTimer duration; duration.start();
        const bool result = QApplication::notify(receiver, event);
        const qint64 ns = duration.nsecsElapsed();
        if (m_observer && guard) m_observer(guard.data(), type, ns);
        return result;
    }
private:
    Observer m_observer;
    int m_paintDepth = 0, m_layoutDepth = 0, m_updateDepth = 0;
};

inline std::unique_ptr<QApplication> makeNavigationApplication(int& argc, char** argv) {
    for (int index = 1; index < argc; ++index) {
        const QString argument = QString::fromLocal8Bit(argv[index]);
        if (argument == QLatin1String("--navigation-profile") || argument.startsWith(QLatin1String("--navigation-profile=")))
            return std::make_unique<NavigationTimingApplication>(argc, argv);
    }
    return std::make_unique<QApplication>(argc, argv);
}

// Opt-in offline diagnostics of the actual five pages. UpdateRequest intervals
// are Qt backing-store deliveries, not hardware-presented display frames.
class NavigationProfile final : public QObject {
public:
    NavigationProfile(MainWindow* window, QString output, bool logStress = false)
        : QObject(window), m_window(window), m_output(std::move(output)), m_logStress(logStress) {
        if (m_logStress) {
            QStringList history;
            for (int index = 0; index < 12000; ++index)
                history.append(QStringLiteral("[信息] [任务] 合成进度记录 %1 / 角色卡与长目录，不含用户资料").arg(index));
            window->logsPage()->appendLines(history, true);
        }
        window->setProperty("stsyncNavigationProfiling", true);
        qApp->installEventFilter(this);
        m_application = dynamic_cast<NavigationTimingApplication*>(qApp);
        if (m_application) m_application->setObserver([this](QObject* object, QEvent::Type type, qint64 ns) {
            if (!m_active) return;
            auto* widget = qobject_cast<QWidget*>(object);
            if (!widget || widget->window() != m_window) return;
            const double ms = static_cast<double>(ns) / 1e6;
            const QString name = QString::fromLatin1(object->metaObject()->className()) + QLatin1Char(':') + object->objectName();
            if (type == QEvent::Paint) {
                if (ms > m_paintMaximum) { m_slowestPaint = name; m_paintMaximum = ms; }
                m_paintDurations.append(ms);
            } else if (type == QEvent::LayoutRequest) {
                if (ms > m_layoutMaximum) { m_slowestLayout = name; m_layoutMaximum = ms; }
                m_layoutDurations.append(ms);
            } else if (object == m_window) m_backingStoreDurations.append(ms);
        });
        connect(window, &MainWindow::pageActivationProfiled, this, [this](int index, qint64 ns) {
            if (m_active && index == m_index) m_activationNs += ns;
        });
        if (auto* fade = window->findChild<SpringAnimator*>(QStringLiteral("desktopPageFade"))) {
            connect(fade, &SpringAnimator::valueChanged, this, [this](double) {
                if (!m_active || m_step / 5 >= 2) return;
                const qint64 now = m_clock.nsecsElapsed();
                const double gap = static_cast<double>(now - m_lastAnimation) / 1e6;
                if (m_lastAnimation > 0 && gap > 1.0) m_animationGaps.append(gap);
                m_lastAnimation = now;
            });
        }
        m_clock.start();
        m_lastHeartbeat = m_clock.nsecsElapsed();
        m_heartbeat.setTimerType(Qt::PreciseTimer);
        m_heartbeat.setInterval(8);
        connect(&m_heartbeat, &QTimer::timeout, this, [this] {
            const qint64 now = m_clock.nsecsElapsed();
            if (m_active) m_heartbeatGaps.append(static_cast<double>(now - m_lastHeartbeat) / 1e6);
            m_lastHeartbeat = now;
        });
        m_heartbeat.start();
        QTimer::singleShot(500, this, [this] { next(); });
    }
    ~NavigationProfile() override {
        if (m_application) m_application->setObserver({});
    }
protected:
    bool eventFilter(QObject* object, QEvent* event) override {
        if (!m_active) return false;
        auto* widget = qobject_cast<QWidget*>(object);
        if (widget == nullptr || widget->window() != m_window) return false;
        if (event->type() == QEvent::LayoutRequest) ++m_layouts;
        if (event->type() == QEvent::Paint) ++m_paints;
        if (object == m_window && event->type() == QEvent::UpdateRequest && m_phase.elapsed() < 300) {
            const qint64 now = m_clock.nsecsElapsed();
            if (m_lastUpdate > 0) m_updateGaps.append(static_cast<double>(now - m_lastUpdate) / 1e6);
            m_lastUpdate = now;
        }
        return false;
    }
private:
    static double maximum(const QVector<double>& values) {
        return values.isEmpty() ? 0.0 : *std::max_element(values.begin(), values.end());
    }
    static double percentile(QVector<double> values, double p) {
        if (values.isEmpty()) return 0.0;
        std::sort(values.begin(), values.end());
        const auto index = static_cast<qsizetype>(static_cast<double>(values.size() - 1) * p);
        return values[index];
    }
    static QJsonArray samples(const QVector<double>& values) {
        QJsonArray array;
        for (const double value : values) array.append(value);
        return array;
    }
    void next() {
        if (m_step == 20) {
            m_active = false;
            m_heartbeat.stop();
            QFile file(m_output);
            const QJsonObject report{{"surface", "actual MainWindow / native Qt Widgets"},
                {"reducedMotion", Theme::instance().reduceMotion()},
                {"condition", "background window, no focus; synthetic/empty profile; offline network/process denial"},
                {"frameMetric", "Qt top-level UpdateRequest intervals within first 300 ms; not hardware presentation"},
                {"handlerMetric", "QApplication notify wall time; outermost per event type; paint/backing-store samples are not additive"},
                {"logStress", m_logStress},
                {"rows", m_rows}};
            const bool opened = file.open(QIODevice::WriteOnly);
            const bool saved = opened && file.write(QJsonDocument(report).toJson()) > 0;
            file.close();
            QCoreApplication::exit(saved ? 0 : 2);
            return;
        }
        const int round = m_step / 5;
        m_index = (m_step % 5 + 1) % 5;
        m_activationNs = 0; m_layouts = 0; m_paints = 0; m_lastUpdate = 0; m_lastAnimation = 0;
        m_updateGaps.clear(); m_heartbeatGaps.clear(); m_animationGaps.clear();
        m_paintDurations.clear(); m_layoutDurations.clear(); m_backingStoreDurations.clear();
        m_slowestPaint.clear(); m_slowestLayout.clear();
        m_paintMaximum = 0.0; m_layoutMaximum = 0.0;
        m_logAppendMs = 0.0;
        m_active = true; m_phase.start(); m_lastHeartbeat = m_clock.nsecsElapsed();
        const qint64 phaseStartQpc100ns = navigationTimestamp100ns();
        QElapsedTimer switching; switching.start();
        m_window->switchToPage(m_index, round < 2);
        const qint64 switchNs = switching.nsecsElapsed();
        const bool effectInstalled = m_window->pageAt(m_index)->graphicsEffect() != nullptr ||
            m_window->toolbar()->titleSurface()->graphicsEffect() != nullptr;
        if (m_logStress) QTimer::singleShot(100, this, [this] {
            QStringList batch;
            for (int index = 0; index < 32; ++index)
                batch.append(QStringLiteral("[信息] [任务] 合成实时通知 %1/%2").arg(m_step).arg(index));
            QElapsedTimer duration; duration.start();
            m_window->logsPage()->appendLines(batch, true);
            m_logAppendMs = static_cast<double>(duration.nsecsElapsed()) / 1e6;
        });
        QTimer::singleShot(450, this, [this, round, switchNs, effectInstalled, phaseStartQpc100ns] {
            m_active = false;
            const auto* logText = m_window->logsPage()->findChild<SelectableText*>();
            m_rows.append(QJsonObject{{"round", round}, {"page", m_window->pageAt(m_index)->pageKey()},
                {"phaseStartQpc100ns", phaseStartQpc100ns},
                {"pageFadeRequested", round < 2}, {"switchMs", static_cast<double>(switchNs) / 1e6},
                {"fadeEffectInstalled", effectInstalled},
                {"fadeSurface", m_window->property("stsyncFadeSurface").toString()},
                {"activationMs", static_cast<double>(m_activationNs) / 1e6},
                {"logAppendMs", m_logAppendMs}, {"logRecordCount", m_window->logsPage()->lineCount()},
                {"logUndoEnabled", logText && logText->document()->isUndoRedoEnabled()},
                {"logUndoSteps", logText ? logText->document()->availableUndoSteps() : 0},
                {"settingsProfileReadMs", static_cast<double>(m_window->pageAt(m_index)->property("stsyncProfileIoNs").toLongLong()) / 1e6},
                {"heartbeatMaxMs", maximum(m_heartbeatGaps)}, {"heartbeatP95Ms", percentile(m_heartbeatGaps, .95)},
                {"updateGapMaxMs", maximum(m_updateGaps)}, {"updateGapP95Ms", percentile(m_updateGaps, .95)},
                {"animationGapMaxMs", maximum(m_animationGaps)}, {"animationGapP95Ms", percentile(m_animationGaps, .95)},
                {"animationSamplesMs", samples(m_animationGaps)}, {"updateSamplesMs", samples(m_updateGaps)},
                {"heartbeatSamplesMs", samples(m_heartbeatGaps)},
                {"paintHandlerSamplesMs", samples(m_paintDurations)}, {"paintHandlerMaxMs", maximum(m_paintDurations)},
                {"layoutHandlerSamplesMs", samples(m_layoutDurations)}, {"layoutHandlerMaxMs", maximum(m_layoutDurations)},
                {"backingStoreHandlerSamplesMs", samples(m_backingStoreDurations)},
                {"backingStoreHandlerMaxMs", maximum(m_backingStoreDurations)},
                {"slowestPaintObject", m_slowestPaint}, {"slowestLayoutObject", m_slowestLayout},
                {"updateGapCount", m_updateGaps.size()}, {"layoutRequests", m_layouts}, {"paintEvents", m_paints}});
            ++m_step;
            next();
        });
    }
    MainWindow* m_window;
    NavigationTimingApplication* m_application = nullptr;
    QString m_output;
    QTimer m_heartbeat;
    QElapsedTimer m_clock, m_phase;
    QJsonArray m_rows;
    QVector<double> m_updateGaps, m_heartbeatGaps, m_animationGaps;
    QVector<double> m_paintDurations, m_layoutDurations, m_backingStoreDurations;
    QString m_slowestPaint, m_slowestLayout;
    double m_paintMaximum = 0.0, m_layoutMaximum = 0.0;
    int m_step = 0, m_index = 0, m_layouts = 0, m_paints = 0;
    qint64 m_activationNs = 0, m_lastHeartbeat = 0, m_lastUpdate = 0, m_lastAnimation = 0;
    bool m_active = false;
    bool m_logStress = false;
    double m_logAppendMs = 0.0;
};
}  // namespace stsync::desktop
