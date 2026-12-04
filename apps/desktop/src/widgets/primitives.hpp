#pragma once

#include <QAbstractButton>
#include <QColor>
#include <QElapsedTimer>
#include <QLabel>
#include <QMenu>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QString>
#include <QVector>
#include <QWidget>

#include "app/icons.hpp"
#include "app/spring.hpp"

class QVBoxLayout;
class QHBoxLayout;
class QPainter;
class QShowEvent;
class QHideEvent;
class QEnterEvent;
class QMouseEvent;
class QKeyEvent;
class QPaintEvent;
class QResizeEvent;
class QTimer;

namespace stsync::desktop {

// Typography roles. Weight, size and tracking come from Theme so the hierarchy
// stays a deliberate set instead of scattered font calls.
enum class TextRole {
    kTitle,
    kSection,
    kBody,
    kSecondary,
    kCaption,
    kMono,
    kPath,
    kDanger,
    kSuccess,
    kWarning,
};

class Label : public QLabel {
    Q_OBJECT

public:
    explicit Label(const QString& text = QString(), TextRole role = TextRole::kBody,
                   QWidget* parent = nullptr);
    void setRole(TextRole role);
    TextRole role() const { return m_role; }
    // Paths and error text stay selectable and copyable.
    void setSelectable(bool selectable);
    void setColorOverride(const QColor& color);

protected:
    void changeEvent(QEvent* event) override;

private:
    void refresh();

    TextRole m_role;
    QColor m_override;
};

// Draws an icon and a label inside a rectangle, centered or aligned, with the
// press scale applied by the caller. Shared by buttons, list rows and pills so
// icon and text metrics stay consistent everywhere.
void paintIconText(QPainter& painter, const QRectF& rect, const QPixmap& icon, bool hasIcon,
                   const QString& text, const QFont& font, const QColor& color,
                   Qt::Alignment alignment, int gap, bool elide);

class Button : public QAbstractButton {
    Q_OBJECT

public:
    enum class Variant { kPrimary, kSecondary, kGhost, kSubtle, kDanger };
    enum class FeedbackTone { kSuccess, kWarning, kDanger };

    explicit Button(const QString& text = QString(), QWidget* parent = nullptr);

    void setVariant(Variant variant);
    Variant variant() const { return m_variant; }
    void setIcon(Icon icon);
    void clearIcon();
    void setIconOnly(bool iconOnly);
    void setCompact(bool compact);
    void setSpinning(bool spinning);
    void flashFeedback(Icon icon, FeedbackTone tone, int holdMs = 1500);
    void setTooltipAndName(const QString& text);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

    // Exposed so the self check and the evidence run can verify the instant
    // press feedback and the cancel-by-moving-out behaviour.
    double pressAmount() const { return m_pressAmount; }
    double hoverAmount() const { return m_hoverAmount; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void refreshTheme();
    void setPressVisual(bool pressed);

    Variant m_variant = Variant::kSecondary;
    Icon m_icon = Icon::kCheck;
    Icon m_morphFrom = Icon::kCheck;
    bool m_hasIcon = false;
    bool m_morphing = false;
    bool m_iconOnly = false;
    bool m_compact = false;
    bool m_pressVisual = false;
    bool m_spinning = false;
    bool m_spinCoasting = false;
    double m_spinAngle = 0.0;
    double m_spinBlend = 0.0;
    QTimer* m_spinTimer = nullptr;
    bool m_feedbackActive = false;
    bool m_feedbackHolding = false;
    Icon m_feedbackIcon = Icon::kCheck;
    FeedbackTone m_feedbackTone = FeedbackTone::kSuccess;
    double m_feedbackBlend = 0.0;
    double m_feedbackElapsed = 0.0;
    QTimer* m_feedbackTimer = nullptr;
    QTimer* m_feedbackHoldTimer = nullptr;
    double m_burstProgress = 0.0;
    QTimer* m_burstTimer = nullptr;
    double m_hoverAmount = 0.0;
    double m_pressAmount = 0.0;
    double m_morphProgress = 1.0;
    SpringAnimator m_hover;
    SpringAnimator m_press;
    SpringAnimator m_iconMorph;
};

// Rounded surface container. Cards carry the content surface tone; the sidebar
// and toolbar use the heavier structural tones.
class Card : public QWidget {
    Q_OBJECT

public:
    explicit Card(QWidget* parent = nullptr);
    QVBoxLayout* body() const { return m_body; }
    void setPadded(bool padded);
    void setElevated(bool elevated);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QVBoxLayout* m_body = nullptr;
    bool m_padded = true;
    bool m_elevated = false;
};

// Section title with an optional hint and a trailing control.
class SectionHeader : public QWidget {
    Q_OBJECT

public:
    SectionHeader(const QString& title, const QString& hint = QString(),
                  QWidget* trailing = nullptr, QWidget* parent = nullptr);
    void setTitle(const QString& title);
    QWidget* trailingArea() const { return m_trailing; }

private:
    Label* m_title = nullptr;
    Label* m_hint = nullptr;
    QWidget* m_trailing = nullptr;
};

// Icon + text + tone in one compact pill, used for connection, process and
// per-row status so state is always expressed by more than color alone.
class StatusPill : public QWidget {
    Q_OBJECT

public:
    enum class Tone { kNeutral, kSuccess, kWarning, kDanger, kInfo };

    explicit StatusPill(QWidget* parent = nullptr);
    void setStatus(Icon icon, const QString& text, Tone tone);
    QString text() const { return m_text; }
    Tone tone() const { return m_tone; }

    QSize sizeHint() const override;
    // A chip never shrinks below its own text: an elided chip reads as a
    // truncated word ("未连...") instead of a status.
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Icon m_icon = Icon::kInfo;
    QString m_text;
    Tone m_tone = Tone::kNeutral;
};

// Mutually exclusive filter or mode selector. The indicator is a spring, so a
// change mid-flight reverses from the value currently on screen.
class SegmentedControl : public QWidget {
    Q_OBJECT

public:
    explicit SegmentedControl(QWidget* parent = nullptr);

    void addSegment(const QString& label);
    void clearSegments();
    int count() const { return m_segments.size(); }
    int currentIndex() const { return m_current; }
    void setCurrentIndex(int index);

    QSize sizeHint() const override;
    // Room for every segment, so a squeezed row wraps instead of stacking
    // labels on top of each other.
    QSize minimumSizeHint() const override;

signals:
    void currentChanged(int index);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    struct Segment {
        QString label;
        QRectF rect;
    };
    void relayout();
    int indexAt(const QPointF& position) const;

    QVector<Segment> m_segments;
    int m_current = 0;
    int m_hover = -1;
    double m_indicator = 0.0;
    SpringAnimator m_indicatorSpring;
};

// Boolean setting control. The knob is a slightly under-damped spring because
// the flip is a physical, momentum-carrying interaction, and the press feedback
// is still immediate.
class Switch : public QAbstractButton {
    Q_OBJECT

public:
    explicit Switch(QWidget* parent = nullptr);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void changeEvent(QEvent* event) override;
    void nextCheckState() override;

private:
    SpringAnimator m_knob;
    SpringAnimator m_hover;
    double m_hoverAmount = 0.0;
    bool m_pressed = false;
};

// Label + control + inline error. Field level messages appear next to the field
// they belong to instead of in a dialog at submit time.
class FormField : public QWidget {
    Q_OBJECT

public:
    FormField(const QString& labelText, QWidget* control, QWidget* parent = nullptr);
    void setError(const QString& message);
    void clearError();
    void setHint(const QString& message);
    void setLabelVisible(bool visible);
    // Boundary styling target when the control is a composite row.
    void setErrorTarget(QWidget* target);
    QWidget* control() const { return m_control; }
    bool hasError() const { return !m_error->text().isEmpty(); }
    QString errorText() const { return m_error->text(); }

private:
    Label* m_label = nullptr;
    QWidget* m_control = nullptr;
    QWidget* m_errorTarget = nullptr;
    Label* m_error = nullptr;
    Label* m_hint = nullptr;
};

// Placeholder for a page or region that has no real business data yet. The
// preview data entry never fills these states.
class EmptyState : public QWidget {
    Q_OBJECT

public:
    EmptyState(Icon icon, const QString& title, const QString& description,
               QWidget* action = nullptr, QWidget* parent = nullptr);
    QSize sizeHint() const override;
};

// Read-only text with selection and copy: paths, digests and error messages are
// always copyable.
class SelectableText : public QPlainTextEdit {
    Q_OBJECT

public:
    explicit SelectableText(QWidget* parent = nullptr);
    void setContent(const QString& text);
    void appendLine(const QString& line, bool keepScrollPosition);
    void setWrapEnabled(bool enabled);
};

// Popup menu with a short reveal (120-180 ms) driven by the same spring, so the
// opening is a physical continuation rather than an abrupt appearance. The fade
// uses the top-level window opacity, which is a real window attribute on
// Windows: a graphics effect on a popup is not repainted reliably. If the
// presentation clock is blocked by the popup itself and the reveal cannot finish
// inside its budget, the menu is shown in full instead of fading in late.
class SpringMenu : public QMenu {
    Q_OBJECT

public:
    explicit SpringMenu(QWidget* parent = nullptr);

    // Exposed so the check run can verify the reveal.
    double revealAmount() const { return m_reveal.value(); }
    bool revealRunning() const { return m_reveal.isAnimating(); }
    double revealTarget() const { return m_reveal.target(); }

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void applyReveal(double value);

    SpringAnimator m_reveal;
    QElapsedTimer m_shownAt;
};

// One logical pixel separator that follows the current border token.
class Divider : public QWidget {
    Q_OBJECT

public:
    explicit Divider(QWidget* parent = nullptr);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
};

// A horizontal row of widgets with the shared spacing scale.
QWidget* makeRow(const QVector<QWidget*>& widgets, int spacing, QWidget* parent = nullptr);

}  // namespace stsync::desktop