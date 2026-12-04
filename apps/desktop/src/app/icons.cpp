#include "app/icons.hpp"

#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmapCache>
#include <QScreen>
#include <QSvgRenderer>
#include <algorithm>
#include <cmath>

#include "app/theme.hpp"

namespace stsync::desktop {
namespace {

const char* pathData(Icon icon) {
    switch (icon) {
        case Icon::kTavern:
            return "<rect x=\"4.2\" y=\"4.2\" width=\"6.4\" height=\"6.4\" rx=\"1.6\"/>"
                   "<rect x=\"13.4\" y=\"4.2\" width=\"6.4\" height=\"6.4\" rx=\"1.6\"/>"
                   "<rect x=\"4.2\" y=\"13.4\" width=\"6.4\" height=\"6.4\" rx=\"1.6\"/>"
                   "<rect x=\"13.4\" y=\"13.4\" width=\"6.4\" height=\"6.4\" rx=\"1.6\"/>";
        case Icon::kInstall:
            return "<rect x=\"3.2\" y=\"4.3\" width=\"17.6\" height=\"15.4\" rx=\"2.2\"/>"
                   "<path d=\"M7.4 9.2 10.6 12 7.4 14.8\"/><path d=\"M12 14.8h4.4\"/>";
        case Icon::kDownload:
            return "<path d=\"M12 4v9\"/><path d=\"M8.4 9.6 12 13.2l3.6-3.6\"/>"
                   "<path d=\"M5 16.4v1.4A2.2 2.2 0 0 0 7.2 20h9.6a2.2 2.2 0 0 0 2.2-2.2v-1.4\"/>";
        case Icon::kSync:
            return "<path d=\"M4.6 12a7.4 7.4 0 0 1 12.4-5.4\"/><path d=\"M17.6 4.4v3.4h-3.4\"/>"
                   "<path d=\"M19.4 12a7.4 7.4 0 0 1-12.4 5.4\"/><path d=\"M6.4 19.6v-3.4h3.4\"/>";
        case Icon::kSettings:
            return "<circle cx=\"12\" cy=\"12\" r=\"3.1\"/>"
                   "<path d=\"M12 3.4v2.4M12 18.2v2.4M4.7 7.7l2 1.2M17.3 15.1l2 1.2"
                   "M4.7 16.3l2-1.2M17.3 8.9l2-1.2\"/>";
        case Icon::kNavigationSettings:
            return "<path d=\"M10 3.5h4l.5 2.4 1.3.8 2.3-.8 2 3.4-1.8 1.6v1.6l1.8 1.6-2 3.4-2.3-.8-1.3.8-.5 2.4h-4l-.5-2.4-1.3-.8-2.3.8-2-3.4 1.8-1.6v-1.6L3.9 9.3l2-3.4 2.3.8 1.3-.8z\"/>"
                   "<circle cx=\"12\" cy=\"11.5\" r=\"3\"/>";
        case Icon::kLogs:
            return "<path d=\"M5 7h14M5 12h14M5 17h9\"/>";
        case Icon::kPlay:
            return "<path d=\"M8.4 5.4 18 12l-9.6 6.6z\"/>";
        case Icon::kStop:
            return "<rect x=\"7\" y=\"7\" width=\"10\" height=\"10\" rx=\"1.6\"/>";
        case Icon::kPause:
            return "<path d=\"M9.6 6.4v11.2M14.4 6.4v11.2\"/>";
        case Icon::kFolder:
            return "<path d=\"M4 7.6A1.6 1.6 0 0 1 5.6 6h3.1l1.8 2h7.9A1.6 1.6 0 0 1 20 9.6v6.8"
                   "A1.6 1.6 0 0 1 18.4 18H5.6A1.6 1.6 0 0 1 4 16.4z\"/>";
        case Icon::kSearch:
            return "<circle cx=\"11\" cy=\"11\" r=\"5.6\"/><path d=\"M15.3 15.3 20 20\"/>";
        case Icon::kChevronDown:
            return "<path d=\"M7 10.4 12 15l5-4.6\"/>";
        case Icon::kChevronUp:
            return "<path d=\"M7 13.6 12 9l5 4.6\"/>";
        case Icon::kChevronRight:
            return "<path d=\"M10 7l5 5-5 5\"/>";
        case Icon::kCheck:
            return "<path d=\"M5.4 12.6 10 17.2 18.6 8\"/>";
        case Icon::kClose:
            return "<path d=\"M6.6 6.6 17.4 17.4M17.4 6.6 6.6 17.4\"/>";
        case Icon::kAlert:
            return "<path d=\"M12 4.4 20.2 19H3.8z\"/><path d=\"M12 9.6v4.2M12 16.4v.2\"/>";
        case Icon::kInfo:
            return "<circle cx=\"12\" cy=\"12\" r=\"7.6\"/><path d=\"M12 11.2v5M12 8.2v.2\"/>";
        case Icon::kRefresh:
            return "<path d=\"M19 12a7 7 0 1 1-2.4-5.3\"/><path d=\"M19.2 4.4V9h-4.6\"/>";
        case Icon::kCopy:
            return "<rect x=\"9\" y=\"9\" width=\"10\" height=\"11\" rx=\"2\"/>"
                   "<path d=\"M15 6.6A2.6 2.6 0 0 0 12.4 4H6.6A2.6 2.6 0 0 0 4 6.6v6.8"
                   "A2.6 2.6 0 0 0 6.6 16\"/>";
        case Icon::kFilter:
            return "<path d=\"M5 7h14l-5.6 6.4V19l-2.8-1.6v-4z\"/>";
        case Icon::kGithub:
            return "<path d=\"M9.2 19.4c-3.8 1-3.8-1.9-5.2-2.3\"/>"
                   "<path d=\"M15 21.2v-3.3c0-1 .3-1.6-.4-2.3 2.7-.3 4.9-1.5 4.9-5.8"
                   "a4.5 4.5 0 0 0-1.2-3.1 4.2 4.2 0 0 0-.1-3.1s-1.3-.4-4 1.6"
                   "a10.2 10.2 0 0 0-5.1 0c-2.7-2-4-1.6-4-1.6a4.2 4.2 0 0 0-.1 3.1"
                   "A4.5 4.5 0 0 0 3.7 9.8c0 4.3 2.2 5.5 4.9 5.8-.5.6-.6 1.2-.4 2.3v3.3\"/>";
        case Icon::kPhone:
            return "<rect x=\"7.4\" y=\"3\" width=\"9.2\" height=\"18\" rx=\"2\"/>"
                   "<path d=\"M11 18.4h2\"/>";
        case Icon::kDevice:
            return "<rect x=\"3.4\" y=\"5\" width=\"11.6\" height=\"8.6\" rx=\"1.5\"/>"
                   "<path d=\"M7.6 18h3.4M9.2 13.6V18\"/>"
                   "<rect x=\"16.8\" y=\"9.4\" width=\"4\" height=\"9.6\" rx=\"1.2\"/>";
        case Icon::kPlus:
            return "<path d=\"M12 6v12M6 12h12\"/>";
        case Icon::kTask:
            return "<path d=\"M4.6 7.4 6.6 9.4 9.6 6\"/><path d=\"M4.6 17.4 6.6 19.4 9.6 16\"/>"
                   "<path d=\"M12.4 8h7M12.4 18h7\"/>";
        case Icon::kClock:
            return "<circle cx=\"12\" cy=\"12\" r=\"7.6\"/><path d=\"M12 7.8v4.6l3 1.8\"/>";
        case Icon::kMore:
            return "<circle cx=\"6\" cy=\"12\" r=\"1.3\"/><circle cx=\"12\" cy=\"12\" r=\"1.3\"/>"
                   "<circle cx=\"18\" cy=\"12\" r=\"1.3\"/>";
        case Icon::kExternal:
            return "<path d=\"M14 5h5v5\"/><path d=\"M19 5l-8 8\"/>"
                   "<path d=\"M18 14.2v3.2A1.6 1.6 0 0 1 16.4 19H6.6A1.6 1.6 0 0 1 5 17.4V7.6"
                   "A1.6 1.6 0 0 1 6.6 6h3.2\"/>";
        case Icon::kTrash:
            return "<path d=\"M5.6 7.6h12.8\"/><path d=\"M9.6 7.6V5.9h4.8v1.7\"/>"
                   "<path d=\"M7.2 7.6 8.2 19h7.6l1-11.4\"/>";
        case Icon::kShield:
            return "<path d=\"M12 4 18.4 6.4v4.9c0 4-2.5 7.1-6.4 8.4-3.9-1.3-6.4-4.4-6.4-8.4V6.4z\"/>"
                   "<path d=\"M9.4 12.2 11.4 14.2 14.8 10\"/>";
        case Icon::kLink:
            return "<path d=\"M10.2 13.8a3.4 3.4 0 0 0 4.8 0l2.9-3a3.4 3.4 0 0 0-4.8-4.8l-1 1\"/>"
                   "<path d=\"M13.8 10.2a3.4 3.4 0 0 0-4.8 0l-2.9 3a3.4 3.4 0 0 0 4.8 4.8l1-1\"/>";
        case Icon::kArrowRight:
            return "<path d=\"M5 12h13\"/><path d=\"M13 7l5 5-5 5\"/>";
    }
    return "";
}

double screenDpr() {
    const QScreen* screen = QGuiApplication::primaryScreen();
    if (screen == nullptr) {
        return 1.0;
    }
    return screen->devicePixelRatio();
}

}  // namespace

QString iconSvg(Icon icon, const QColor& color) {
    return QStringLiteral(
               "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\""
               " stroke=\"%1\" stroke-width=\"1.8\" stroke-linecap=\"round\""
               " stroke-linejoin=\"round\">%2</svg>")
        .arg(color.name(QColor::HexRgb), QString::fromUtf8(pathData(icon)));
}

QPixmap iconPixmap(Icon icon, int size, const QColor& color, double devicePixelRatio) {
    const double requestedDpr = devicePixelRatio > 0.0 ? devicePixelRatio : screenDpr();
    const double dpr = std::isfinite(requestedDpr) && requestedDpr > 0.0 ? requestedDpr : 1.0;
    if (size <= 0 || static_cast<double>(size) * dpr > 8192.0) return {};
    // QPixmapCache is GUI-thread-only and bounded by Qt's global LRU budget.
    // Exact logical size, tint and DPR distinguish monitor/scale/theme variants.
    const QString key = QStringLiteral("stsync.icon.v1:%1:%2:%3:%4")
        .arg(static_cast<int>(icon)).arg(size).arg(color.rgba())
        .arg(QString::number(dpr, 'g', 17));
    QPixmap pixmap;
    if (QPixmapCache::find(key, &pixmap)) return pixmap;
    const int pixels = qMax(1, qRound(size * dpr));
    pixmap = QPixmap(pixels, pixels);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);

    QSvgRenderer renderer(iconSvg(icon, color).toUtf8());
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    renderer.render(&painter, QRectF(0, 0, size, size));
    painter.end();
    QPixmapCache::insert(key, pixmap);
    return pixmap;
}

QIcon themedIcon(Icon icon, int size) {
    return themedIcon(icon, size, Theme::instance().tokens().textPrimary);
}

QIcon themedIcon(Icon icon, int size, const QColor& color) {
    // Avoid a second unbounded cache retaining pixmaps after LRU eviction.
    return QIcon(iconPixmap(icon, size, color));
}

void paintVectorSpinner(QPainter& painter, const QPointF& center, double size,
                        double elapsedSecs, const QColor& color) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(center);
    const double rad = size * 0.38;
    const QRectF arcRect(-rad, -rad, rad * 2.0, rad * 2.0);
    const double strokeW = std::max(1.6, size * 0.115);

    QColor trackColor = color;
    trackColor.setAlphaF(trackColor.alphaF() * 0.20f);
    QPen trackPen(trackColor, strokeW);
    trackPen.setCapStyle(Qt::RoundCap);
    painter.setPen(trackPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(arcRect);

    constexpr double kPeriod = 1.35;
    const double cycle = std::fmod(elapsedSecs, kPeriod) / kPeriod;
    auto easeInOutCubic = [](double x) {
        return x < 0.5 ? 4.0 * x * x * x : 1.0 - std::pow(-2.0 * x + 2.0, 3.0) / 2.0;
    };
    const double headT = std::clamp(cycle / 0.55, 0.0, 1.0);
    const double tailT = std::clamp((cycle - 0.45) / 0.55, 0.0, 1.0);
    const double headDeg = 270.0 * easeInOutCubic(headT);
    const double tailDeg = 270.0 * easeInOutCubic(tailT);
    const double sweepDeg = std::max(24.0, headDeg - tailDeg);
    const double baseDeg = elapsedSecs * 210.0 + tailDeg;

    QPen arcPen(color, strokeW);
    arcPen.setCapStyle(Qt::RoundCap);
    painter.setPen(arcPen);
    const int start16 = static_cast<int>(std::lround((90.0 - baseDeg) * 16.0));
    const int span16 = static_cast<int>(std::lround(-sweepDeg * 16.0));
    painter.drawArc(arcRect, start16, span16);
    painter.restore();
}

void paintAnimatedIcon(QPainter& painter, Icon icon, const QPointF& center, double size,
                       const QColor& color, double hover, double press, bool reduceMotion,
                       double burst) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(center);

    const double h = reduceMotion ? 0.0 : std::clamp(hover, 0.0, 1.0);
    const double p = reduceMotion ? 0.0 : std::clamp(press, 0.0, 1.0);
    const double b = reduceMotion ? 0.0 : std::clamp(burst, 0.0, 1.0);
    double dx = 0.0;
    double dy = 0.0;
    double rot = 0.0;
    double sc = (icon == Icon::kTrash) ? 1.0 : (1.0 - 0.05 * p);

    switch (icon) {
        case Icon::kSync:
        case Icon::kRefresh:
            rot = 45.0 * h;
            break;
        case Icon::kSettings:
        case Icon::kNavigationSettings:
            rot = 40.0 * h;
            break;
        case Icon::kClose:
        case Icon::kPlus:
            rot = 90.0 * h;
            break;
        case Icon::kExternal:
            dx = 1.5 * h;
            dy = -1.5 * h;
            break;
        case Icon::kArrowRight:
        case Icon::kChevronRight:
            dx = 1.8 * h;
            break;
        case Icon::kDownload:
        case Icon::kInstall:
        case Icon::kChevronDown:
            dy = 1.5 * h;
            break;
        case Icon::kChevronUp:
            dy = -1.5 * h;
            break;
        case Icon::kTrash:
            // Dedicated multi-part hinged-lid + snap-shut sparkle animation below.
            break;
        case Icon::kCopy:
            rot = -5.0 * h;
            sc *= (1.0 + 0.07 * h);
            break;
        case Icon::kPlay:
            dx = 1.0 * h;
            sc *= (1.0 + 0.08 * h);
            break;
        default:
            sc *= (1.0 + 0.08 * h);
            break;
    }

    if (std::abs(dx) > 0.005 || std::abs(dy) > 0.005) {
        painter.translate(dx, dy);
    }
    if (std::abs(rot) > 0.01) {
        painter.rotate(rot);
    }
    if (std::abs(sc - 1.0) > 0.001) {
        painter.scale(sc, sc);
    }

    if (icon == Icon::kSync || icon == Icon::kRefresh) {
        // Exact 180-deg centrosymmetric double-arrow vector icon.
        const double rad = size * 0.36;
        const double strokeW = std::max(1.4, size * 0.105);
        QPen pen(color, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        const QRectF arcRect(-rad, -rad, rad * 2.0, rad * 2.0);
        for (int half = 0; half < 2; ++half) {
            painter.save();
            if (half == 1) painter.rotate(180.0);
            painter.drawArc(arcRect, 175 * 16, -125 * 16);
            constexpr double kRad50 = 50.0 * 3.14159265358979323846 / 180.0;
            const QPointF tip(rad * std::cos(kRad50), -rad * std::sin(kRad50));
            const double arm = rad * 0.38;
            QPainterPath arrow;
            arrow.moveTo(tip.x() - arm * 0.12, tip.y() - arm * 0.95);
            arrow.lineTo(tip.x(), tip.y());
            arrow.lineTo(tip.x() - arm * 0.96, tip.y() - arm * 0.05);
            painter.drawPath(arrow);
            painter.restore();
        }
    } else if (icon == Icon::kTrash) {
        // Multi-part pure-vector Trash micro-interaction:
        // - Hover: lid lifts & swings open on its right hinge while body counter-tilts slightly
        // - Press: lid opens wider with subtle Disney squash-and-stretch
        // - Release burst (0..1): crumb drops in -> lid snaps shut with overshoot -> 3 crisp sparkle ticks pop out
        const double s = size / 24.0;
        auto pt = [s](double x, double y) { return QPointF((x - 12.0) * s, (y - 12.0) * s); };
        const double strokeW = std::max(1.35, 1.8 * s);
        QPen pen(color, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);

        const bool bursting = b > 0.001 && b < 0.999;
        double lidDeg = 24.0 * h + 14.0 * p;
        double lidLift = -1.6 * h - 0.8 * p;
        double bodyRot = -4.0 * h;
        double bodyScaleX = 1.0 + 0.06 * p;
        double bodyScaleY = 1.0 - 0.08 * p;

        if (bursting) {
            constexpr double kPi = 3.14159265358979323846;
            if (b < 0.34) {
                const double t = b / 0.34;
                const double ease = t * t * t;
                lidDeg = 34.0 * (1.0 - ease) - 5.0 * ease;
                lidLift = -2.0 * (1.0 - ease);
                bodyRot = -3.0 * (1.0 - ease);
            } else if (b < 0.68) {
                const double t = (b - 0.34) / 0.34;
                const double damp = std::exp(-3.2 * t) * std::cos(t * kPi * 1.5);
                lidDeg = -5.0 * damp;
                lidLift = 0.0;
                bodyRot = 0.0;
            } else {
                const double t = (b - 0.68) / 0.32;
                const double smooth = t * t * (3.0 - 2.0 * t);
                lidDeg = 24.0 * h * smooth;
                lidLift = -1.6 * h * smooth;
                bodyRot = -4.0 * h * smooth;
            }
            if (b >= 0.30 && b <= 0.72) {
                const double t = (b - 0.30) / 0.42;
                const double impact = std::sin(t * kPi) * (1.0 - t * 0.65);
                bodyScaleX = 1.0 + 0.13 * impact;
                bodyScaleY = 1.0 - 0.11 * impact;
            }
        }

        // 1) Falling tiny crumb dropping into the open can right before the lid snaps shut.
        if (bursting && b > 0.02 && b < 0.33) {
            const double t = (b - 0.02) / 0.31;
            const double fall = t * t;
            const double crumbAlpha = std::sin(t * 3.14159265358979323846);
            QColor crumbColor = color;
            crumbColor.setAlphaF(color.alphaF() * std::clamp(crumbAlpha, 0.0, 1.0));
            painter.save();
            painter.translate(pt(10.6 + 1.2 * t, 2.4 + 7.2 * fall));
            painter.rotate(45.0 + 90.0 * t);
            painter.setPen(Qt::NoPen);
            painter.setBrush(crumbColor);
            const double half = 1.25 * s;
            painter.drawRoundedRect(QRectF(-half, -half, half * 2.0, half * 2.0), 0.5 * s, 0.5 * s);
            painter.restore();
        }

        // 2) Can body (pivoted at bottom-center for crisp squash-and-stretch).
        painter.save();
        const QPointF bodyPivot = pt(12.0, 19.0);
        painter.translate(bodyPivot);
        if (std::abs(bodyRot) > 0.01) painter.rotate(bodyRot);
        if (std::abs(bodyScaleX - 1.0) > 0.001 || std::abs(bodyScaleY - 1.0) > 0.001) {
            painter.scale(bodyScaleX, bodyScaleY);
        }
        painter.translate(-bodyPivot);

        QPainterPath canPath;
        canPath.moveTo(pt(7.2, 7.6));
        canPath.lineTo(pt(8.2, 19.0));
        canPath.lineTo(pt(15.8, 19.0));
        canPath.lineTo(pt(16.8, 7.6));
        painter.drawPath(canPath);

        // Subtle inner ribs for extra visual depth.
        QPen ribPen = pen;
        QColor ribColor = color;
        ribColor.setAlphaF(color.alphaF() * 0.72);
        ribPen.setColor(ribColor);
        ribPen.setWidthF(std::max(1.1, 1.4 * s));
        painter.setPen(ribPen);
        painter.drawLine(pt(10.3, 10.8), pt(10.6, 16.0));
        painter.drawLine(pt(13.7, 10.8), pt(13.4, 16.0));
        painter.restore();

        // 3) Hinged lid rotating smoothly around right hinge (18.4, 7.6).
        painter.save();
        painter.setPen(pen);
        const QPointF hinge = pt(18.4, 7.6);
        painter.translate(0.0, lidLift * s);
        painter.translate(hinge);
        if (std::abs(lidDeg) > 0.01) painter.rotate(lidDeg);
        painter.translate(-hinge);
        painter.drawLine(pt(5.6, 7.6), pt(18.4, 7.6));
        QPainterPath handle;
        handle.moveTo(pt(9.6, 7.6));
        handle.lineTo(pt(9.6, 5.9));
        handle.lineTo(pt(14.4, 5.9));
        handle.lineTo(pt(14.4, 7.6));
        painter.drawPath(handle);
        painter.restore();

        // 4) Crisp 3-ray sparkle / dust puff popping out from the top rim on lid impact.
        if (bursting && b > 0.32 && b < 0.94) {
            const double t = (b - 0.32) / 0.62;
            const double easeOut = 1.0 - (1.0 - t) * (1.0 - t);
            const double alpha = (1.0 - t) * (1.0 - t) * 0.95;
            QColor sparkColor = color;
            sparkColor.setAlphaF(color.alphaF() * std::clamp(alpha, 0.0, 1.0));
            QPen sparkPen(sparkColor, std::max(1.15, 1.5 * s), Qt::SolidLine, Qt::RoundCap);
            painter.setPen(sparkPen);
            const QPointF origin = pt(12.0, 5.4);
            constexpr double kAngles[3] = {-132.0, -90.0, -48.0};
            constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
            const double r0 = (1.6 + 3.4 * easeOut) * s;
            const double r1 = (3.4 + 4.2 * easeOut) * s;
            for (double deg : kAngles) {
                const double rad = deg * kDegToRad;
                const QPointF p0(origin.x() + r0 * std::cos(rad), origin.y() + r0 * std::sin(rad));
                const QPointF p1(origin.x() + r1 * std::cos(rad), origin.y() + r1 * std::sin(rad));
                painter.drawLine(p0, p1);
            }
        }
    } else {
        // Render SVG directly to the live QPainter for razor-sharp vectors at any transform.
        QSvgRenderer renderer(iconSvg(icon, color).toUtf8());
        renderer.render(&painter, QRectF(-size / 2.0, -size / 2.0, size, size));
    }

    painter.restore();
}

bool canMorphIcons(Icon from, Icon to) {
    if (from == to) return false;
    auto isPair = [&](Icon a, Icon b) {
        return (from == a && to == b) || (from == b && to == a);
    };
    return isPair(Icon::kPlay, Icon::kStop) ||
           isPair(Icon::kChevronDown, Icon::kChevronUp) ||
           isPair(Icon::kCopy, Icon::kCheck);
}

QPixmap morphIconPixmap(Icon from, Icon to, double progress, int size, const QColor& color,
                        double devicePixelRatio) {
    const double requestedDpr = devicePixelRatio > 0.0 ? devicePixelRatio : screenDpr();
    const double dpr = std::isfinite(requestedDpr) && requestedDpr > 0.0 ? requestedDpr : 1.0;
    if (size <= 0 || static_cast<double>(size) * dpr > 8192.0) return {};

    const double clamped = std::clamp(progress, 0.0, 1.0);
    const int pixels = qMax(1, qRound(size * dpr));
    QPixmap pixmap(pixels, pixels);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const double s = static_cast<double>(size) / 24.0;
    QPen pen(color, 1.8 * s, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    auto pt = [&](double x1, double y1, double x2, double y2, double t) {
        return QPointF(lerp(x1, x2, t) * s, lerp(y1, y2, t) * s);
    };

    if ((from == Icon::kPlay && to == Icon::kStop) ||
        (from == Icon::kStop && to == Icon::kPlay)) {
        const double t = (from == Icon::kPlay) ? clamped : (1.0 - clamped);
        QPainterPath path;
        path.moveTo(pt(8.4, 5.4, 7.0, 7.0, t));
        path.lineTo(pt(18.0, 12.0, 17.0, 7.0, t));
        path.lineTo(pt(18.0, 12.0, 17.0, 17.0, t));
        path.lineTo(pt(8.4, 18.6, 7.0, 17.0, t));
        path.closeSubpath();
        painter.drawPath(path);
    } else if ((from == Icon::kChevronDown && to == Icon::kChevronUp) ||
               (from == Icon::kChevronUp && to == Icon::kChevronDown)) {
        const double t = (from == Icon::kChevronDown) ? clamped : (1.0 - clamped);
        QPainterPath path;
        path.moveTo(pt(7.0, 10.4, 7.0, 13.6, t));
        path.lineTo(pt(12.0, 15.0, 12.0, 9.0, t));
        path.lineTo(pt(17.0, 10.4, 17.0, 13.6, t));
        painter.drawPath(path);
    } else if ((from == Icon::kCopy && to == Icon::kCheck) ||
               (from == Icon::kCheck && to == Icon::kCopy)) {
        const double t = (from == Icon::kCopy) ? clamped : (1.0 - clamped);
        QPainterPath primary;
        primary.moveTo(pt(9.0, 9.0, 5.4, 12.6, t));
        primary.lineTo(pt(9.0, 20.0, 10.0, 17.2, t));
        primary.lineTo(pt(19.0, 20.0, 18.6, 8.0, t));
        painter.drawPath(primary);

        const double secondaryAlpha = std::clamp(1.0 - t * 1.4, 0.0, 1.0);
        if (secondaryAlpha > 0.01) {
            QColor faded = color;
            faded.setAlphaF(color.alphaF() * secondaryAlpha);
            QPen fadedPen(faded, 1.8 * s, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter.setPen(fadedPen);
            QPainterPath extra;
            extra.moveTo(9.0 * s, 9.0 * s);
            extra.lineTo(19.0 * s, 9.0 * s);
            extra.lineTo(19.0 * s, 20.0 * s);
            extra.moveTo(6.6 * s, 16.0 * s);
            extra.lineTo(4.0 * s, 16.0 * s);
            extra.lineTo(4.0 * s, 4.0 * s);
            extra.lineTo(15.0 * s, 4.0 * s);
            extra.lineTo(15.0 * s, 6.6 * s);
            painter.drawPath(extra);
        }
    } else {
        painter.end();
        return iconPixmap(clamped < 0.5 ? from : to, size, color, dpr);
    }

    painter.end();
    return pixmap;
}

}  // namespace stsync::desktop
