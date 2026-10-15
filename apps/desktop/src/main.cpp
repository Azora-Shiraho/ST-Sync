// ST-Sync desktop entry point.
//
// The window is created in code (no .ui files, no QML). The command line exists
// so the evidence run can open a specific page, theme and preview data set, and
// so the interactive check run can execute without a human at the keyboard.

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFile>
#include <QScreen>
#include <QStyleFactory>
#include <QTextStream>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <QLabel>
#include <QAbstractButton>

#include "app/self_check.hpp"
#include "app/settings.hpp"
#include "app/theme.hpp"
#include "main_window.hpp"

using stsync::desktop::AppSettings;
using stsync::desktop::MainWindow;
using stsync::desktop::MotionOverride;
using stsync::desktop::SelfCheckReport;
using stsync::desktop::Theme;
using stsync::desktop::ThemeMode;

namespace {

ThemeMode parseTheme(const QString& value, ThemeMode fallback) {
    if (value == QLatin1String("light")) {
        return ThemeMode::kLight;
    }
    if (value == QLatin1String("dark")) {
        return ThemeMode::kDark;
    }
    if (value == QLatin1String("system")) {
        return ThemeMode::kSystem;
    }
    return fallback;
}

MotionOverride parseMotion(const QString& value, MotionOverride fallback) {
    if (value == QLatin1String("on")) {
        return MotionOverride::kOn;
    }
    if (value == QLatin1String("off")) {
        return MotionOverride::kOff;
    }
    if (value == QLatin1String("system")) {
        return MotionOverride::kSystem;
    }
    return fallback;
}

bool saveWindowShot(QWidget& window, const QString& path) {
    if (path.isEmpty()) {
        return false;
    }
    // A modal dialog owns the interaction; the evidence run wants that window.
    QWidget* target = QApplication::activeModalWidget();
    if (target == nullptr) {
        target = QApplication::activeWindow();
    }
    if (target == nullptr) {
        target = &window;
    }
    QScreen* screen = target->screen() != nullptr ? target->screen()
                                                  : QGuiApplication::primaryScreen();
    QPixmap shot;
    if (screen != nullptr && target->winId() != 0) {
        // Captures the real top-level window including its frame.
        shot = screen->grabWindow(target->winId());
    }
    if (shot.isNull()) {
        shot = target->grab();
    }
    return shot.save(path);
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("ST-Sync"));
    QApplication::setApplicationName(QStringLiteral("ST-Sync Desktop"));
    QApplication::setApplicationVersion(QStringLiteral(STSYNC_DESKTOP_VERSION));
    if (QStyleFactory::keys().contains(QStringLiteral("Fusion"))) {
        app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("ST-Sync desktop shell (P0/P1 sample build)"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption themeOption(QStringLiteral("theme"),
                                         QStringLiteral("system | light | dark"),
                                         QStringLiteral("value"));
    const QCommandLineOption pageOption(QStringLiteral("page"),
                                        QStringLiteral("tavern | install | sync | settings | logs"),
                                        QStringLiteral("value"));
    const QCommandLineOption demoOption(QStringLiteral("demo"),
                                        QStringLiteral("Load the separate preview data set"));
    const QCommandLineOption onboardingOption(QStringLiteral("onboarding"),
                                              QStringLiteral("Open the first-run setup dialog"));
    const QCommandLineOption noOnboardingOption(
        QStringLiteral("no-onboarding"), QStringLiteral("Skip the first-run setup dialog"));
    const QCommandLineOption profileOption(QStringLiteral("profile"),
                                           QStringLiteral("Set the profile path"),
                                           QStringLiteral("path"));
    const QCommandLineOption scaleOption(QStringLiteral("scale"), QStringLiteral("Text scale"),
                                         QStringLiteral("value"));
    const QCommandLineOption motionOption(QStringLiteral("motion"),
                                          QStringLiteral("system | on | off"),
                                          QStringLiteral("value"));
    const QCommandLineOption captureOption(QStringLiteral("capture"),
                                           QStringLiteral("Save a window screenshot"),
                                           QStringLiteral("path"));
    const QCommandLineOption captureDelayOption(QStringLiteral("capture-delay"),
                                                QStringLiteral("Delay before capture (ms)"),
                                                QStringLiteral("ms"));
    const QCommandLineOption exitAfterOption(QStringLiteral("exit-after"),
                                             QStringLiteral("Quit after N milliseconds"),
                                             QStringLiteral("ms"));
    const QCommandLineOption selfCheckOption(QStringLiteral("self-check"),
                                             QStringLiteral("Write interaction check results"),
                                             QStringLiteral("path"));
    const QCommandLineOption selectOption(QStringLiteral("select"),
                                          QStringLiteral("Select a diff row and open its detail"),
                                          QStringLiteral("row"));
    const QCommandLineOption tasksOption(QStringLiteral("tasks"),
                                         QStringLiteral("Add a preview task and expand the area"));
    const QCommandLineOption menuOption(QStringLiteral("menu"),
                                        QStringLiteral("Open the preview data menu"));
    const QCommandLineOption captureScreenOption(
        QStringLiteral("capture-screen"),
        QStringLiteral("Save a full-screen screenshot (includes popups)"), QStringLiteral("path"));
    const QCommandLineOption auditOption(
        QStringLiteral("audit-widgets"),
        QStringLiteral("Write a layout audit of squeezed or clipped widgets"),
        QStringLiteral("path"));
    parser.addOptions({themeOption, pageOption, demoOption, onboardingOption, noOnboardingOption,
                       profileOption, scaleOption, motionOption, captureOption, captureDelayOption,
                       exitAfterOption, selfCheckOption, selectOption, tasksOption, menuOption,
                       captureScreenOption, auditOption});
    parser.process(app);

    AppSettings& settings = AppSettings::instance();
    if (parser.isSet(noOnboardingOption)) {
        settings.setOnboardingCompleted(true);
    }
    if (parser.isSet(profileOption)) {
        settings.setProfilePath(parser.value(profileOption));
    }
    settings.applyAppearance();

    // Command line appearance overrides stay in memory so the evidence run does
    // not rewrite the user's stored preference.
    const ThemeMode mode = parseTheme(parser.value(themeOption), settings.themeMode());
    const MotionOverride motion = parseMotion(parser.value(motionOption), settings.motionOverride());
    const double scale = parser.isSet(scaleOption) ? parser.value(scaleOption).toDouble()
                                                   : settings.textScale();
    Theme::instance().apply(mode, motion, settings.transparencyOverride(), scale);

    MainWindow window;
    window.show();

    if (parser.isSet(pageOption)) {
        window.showPageByKey(parser.value(pageOption));
    }
    if (parser.isSet(demoOption)) {
        window.loadDemoData(true);
    }
    if (parser.isSet(selectOption)) {
        const int row = parser.value(selectOption).toInt();
        window.syncPage()->selectRows({row});
        window.syncPage()->openDetailForProxyRow(row);
    }
    if (parser.isSet(tasksOption)) {
        window.enqueuePreviewTask(QStringLiteral("evidence-scan"), QStringLiteral("扫描差异"),
                                  QStringLiteral("样机任务：阶段、进度与结果入口"));
        window.taskCenter()->setExpanded(true);
    }
    if (parser.isSet(menuOption)) {
        QTimer::singleShot(900, &window, [&window] { window.toolbar()->popupDemoMenu(); });
    }
    if (parser.isSet(onboardingOption)) {
        QTimer::singleShot(300, &window, [&window] { window.openSetupDialog(); });
    } else if (!settings.onboardingCompleted()) {
        QTimer::singleShot(400, &window, [&window] { window.openOnboardingIfNeeded(); });
    }

    const QString capturePath = parser.value(captureOption);
    const QString screenPath = parser.value(captureScreenOption);
    if (!capturePath.isEmpty() || !screenPath.isEmpty()) {
        const int delay = parser.isSet(captureDelayOption)
                              ? parser.value(captureDelayOption).toInt()
                              : 2200;
        QTimer::singleShot(std::max(200, delay), &window, [&window, capturePath, screenPath] {
            if (screenPath.isEmpty()) {
                const bool saved = saveWindowShot(window, capturePath);
                QTextStream(stdout) << "capture: " << (saved ? "ok " : "failed ") << capturePath
                                    << "\n";
            } else {
                QScreen* screen = QGuiApplication::primaryScreen();
                QPixmap shot = screen != nullptr ? screen->grabWindow(0) : QPixmap();
                const bool saved = !shot.isNull() && shot.save(screenPath);
                QTextStream(stdout) << "capture-screen: " << (saved ? "ok " : "failed ")
                                    << screenPath << "\n";
            }
            std::fflush(stdout);
        });
    }

    // Layout audit: reports visible widgets that are squeezed below their size
    // hint or that reach past their parent's bottom edge. Used to find text that
    // a window edge would cut in half.
    if (parser.isSet(auditOption)) {
        const QString path = parser.value(auditOption);
        QTimer::singleShot(1200, &window, [&window, path] {
            QStringList lines;
            const std::function<void(QWidget*)> walk = [&lines, &walk, &window](QWidget* widget) {
                if (widget == nullptr || !widget->isVisible()) {
                    return;
                }
                const QSize hint = widget->sizeHint();
                const QRect geometry = widget->geometry();
                QString text;
                if (auto* label = qobject_cast<QLabel*>(widget)) {
                    text = label->text().left(40);
                } else if (auto* button = qobject_cast<QAbstractButton*>(widget)) {
                    text = button->text().left(40);
                }
                if (text.isEmpty()) {
                    // Painted widgets (status pills) expose their label through
                    // the accessible name instead.
                    text = widget->accessibleName().left(40);
                }
                const bool squeezedVertically = hint.height() > 0 && geometry.height() < hint.height();
                const bool squeezedHorizontally = hint.width() > 0 && geometry.width() < hint.width() &&
                                                  !text.isEmpty();
                const bool pastBottom =
                    widget->parentWidget() != nullptr &&
                    geometry.bottom() > widget->parentWidget()->height();
                // Window-absolute position, so a text line half cut by the window
                // edge or by a scroll viewport is visible in the report.
                const QPoint abs = widget->mapTo(&window, QPoint(0, 0));
                const int absBottom = abs.y() + geometry.height();
                const bool cutByWindow = !text.isEmpty() && abs.y() < 0 && absBottom > 0;
                const bool nearWindowBottom =
                    !text.isEmpty() && absBottom > window.height() - geometry.height();
                if (squeezedVertically || squeezedHorizontally || pastBottom) {
                    lines.append(QStringLiteral(
                                     "%1/%2 text=\"%3\" geo=%4,%5 %6x%7 hint=%8x%9 abs=%10,%11-%12 "
                                     "squeezedV=%13 squeezedH=%14 pastBottom=%15 cutByWindow=%16")
                                     .arg(QString::fromLatin1(widget->parentWidget() != nullptr
                                                                  ? widget->parentWidget()->metaObject()->className()
                                                                  : "?"),
                                          QString::fromLatin1(widget->metaObject()->className()))
                                     .arg(text)
                                     .arg(geometry.x())
                                     .arg(geometry.y())
                                     .arg(geometry.width())
                                     .arg(geometry.height())
                                     .arg(hint.width())
                                     .arg(hint.height())
                                     .arg(abs.x())
                                     .arg(abs.y())
                                     .arg(absBottom)
                                     .arg(squeezedVertically)
                                     .arg(squeezedHorizontally)
                                     .arg(pastBottom)
                                     .arg(cutByWindow));
                }
                if (nearWindowBottom) {
                    lines.append(QStringLiteral("NEAR-BOTTOM text=\"%1\" abs=%2-%3 windowH=%4")
                                     .arg(text)
                                     .arg(abs.y())
                                     .arg(absBottom)
                                     .arg(window.height()));
                }
                for (QObject* child : widget->children()) {
                    if (auto* childWidget = qobject_cast<QWidget*>(child)) {
                        walk(childWidget);
                    }
                }
            };
            walk(&window);
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file);
                stream << QStringLiteral("layout audit: %1 finding(s)\n").arg(lines.size());
                for (const QString& line : lines) {
                    stream << line << "\n";
                }
            }
            QTextStream(stdout) << "audit: " << lines.size() << " finding(s)\n";
            std::fflush(stdout);
        });
    }

    if (parser.isSet(selfCheckOption)) {
        const QString path = parser.value(selfCheckOption);
        QTimer::singleShot(600, &window, [&window, path, demo = parser.isSet(demoOption)] {
            const SelfCheckReport report = runSelfCheck(&window, demo);
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file);
                stream << report.toText();
                file.close();
            }
            QTextStream(stdout) << report.toText();
            std::fflush(stdout);
            QCoreApplication::exit(report.ok() ? 0 : 2);
        });
    }

    if (parser.isSet(exitAfterOption)) {
        const int after = std::max(200, parser.value(exitAfterOption).toInt());
        QTimer::singleShot(after, &app, [] { QCoreApplication::quit(); });
    }

    return app.exec();
}
