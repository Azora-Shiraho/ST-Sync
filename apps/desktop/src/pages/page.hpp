#pragma once

#include <QScrollArea>
#include <QString>
#include <QVector>
#include <QWidget>

#include "widgets/primitives.hpp"

class QVBoxLayout;

namespace stsync::desktop {

// Scrollable page body with the standard content margin and spacing scale.
// Pages keep their filters, scroll position and selection while another page is
// shown because the stack keeps every page alive.
class PageBody : public QScrollArea {
    Q_OBJECT

public:
    explicit PageBody(QWidget* parent = nullptr);
    QVBoxLayout* content() const { return m_content; }
    // Limits the readable column and centres it in a wide window. Structural
    // chrome stays full width; only the content column narrows.
    void setContentMaxWidth(int width);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateContentMargins();

    QVBoxLayout* m_content = nullptr;
    int m_maxContentWidth = 0;
};

// Base class for the five navigation pages. The window reads the title, the
// subtitle and the primary action from the page so the top bar always shows the
// current context.
class Page : public QWidget {
    Q_OBJECT

public:
    explicit Page(QWidget* parent = nullptr);

    virtual QString pageTitle() const = 0;
    virtual QString pageSubtitle() const { return QString(); }
    virtual QString pageKey() const = 0;

    // Keep the primary action available to keyboard activation even when it
    // belongs beside an object in the page rather than in the shared toolbar.
    virtual QWidget* primaryAction() { return nullptr; }
    virtual bool primaryActionInContent() const { return false; }
    virtual QVector<QWidget*> secondaryActions() { return {}; }

    virtual void activate() {}
    // Preview data is opt-in and never required for the business state.
    virtual void setDemoData(bool enabled) { Q_UNUSED(enabled); }

signals:
    void setupRequested();
};

}  // namespace stsync::desktop