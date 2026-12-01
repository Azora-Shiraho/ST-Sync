#pragma once

#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QString>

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

}  // namespace stsync::desktop
