#pragma once

#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QPointF>
#include <QString>

#include "app/theme.hpp"

class QPainter;

namespace stsync::desktop {

// One set of line icons drawn from SVG markup at a consistent optical size and
// stroke weight, tinted with the current tokens so light and dark themes match.
enum class Icon {
    kTavern,
    kInstall,
    kSync,
    kSettings,
    kLogs,
    kPlay,
    kStop,
    kPause,
    kFolder,
    kSearch,
    kChevronDown,
    kChevronUp,
    kChevronRight,
    kChevronLeft,
    kCheck,
    kClose,
    kAlert,
    kInfo,
    kRefresh,
    kCopy,
    kFilter,
    kDownload,
    kGithub,
    kPhone,
    kDevice,
    kPlus,
    kTask,
    kClock,
    kMore,
    kExternal,
    kTrash,
    kShield,
    kLink,
    kArrowRight,
    kNavigationSettings,
    kLanRadar,
    kPackage,
    kSliders,
    kPalette,
};

// SVG document for one icon and color; exposed for tests and for evidence.
QString iconSvg(Icon icon, const QColor& color);

// GUI-thread only. Raster results share Qt's bounded pixmap LRU cache.
QPixmap iconPixmap(Icon icon, int size, const QColor& color, double devicePixelRatio = 0.0);

// Icons tinted with the current theme text color, cached per size and color.
QIcon themedIcon(Icon icon, int size);
QIcon themedIcon(Icon icon, int size, const QColor& color);

// Native spring-morphable icon pairs (Play/Stop, ChevronDown/Up, Copy/Check).
bool canMorphIcons(Icon from, Icon to);
QPixmap morphIconPixmap(Icon from, Icon to, double progress, int size, const QColor& color,
                        double devicePixelRatio = 0.0);

// Razor-sharp direct-vector icon painter with semantic hover/press micro-animations
// around exact floating-point `center`, plus unified non-linear busy spinner.
void paintAnimatedIcon(QPainter& painter, Icon icon, const QPointF& center, double size,
                       const QColor& color, double hover, double press, bool reduceMotion,
                       double burst = 0.0);
void paintVectorSpinner(QPainter& painter, const QPointF& center, double size,
                        double elapsedSecs, const QColor& color);

// Mode-invariant vector tray icon rendered with the active color preset when SillyTavern is running.
QIcon trayRunningIcon(ColorPreset preset);

}  // namespace stsync::desktop
