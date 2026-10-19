#include "pages/page.hpp"

#include <QResizeEvent>
#include <QVBoxLayout>

#include "app/theme.hpp"

namespace stsync::desktop {

PageBody::PageBody(QWidget* parent) : QScrollArea(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* container = new QWidget(this);
    m_content = new QVBoxLayout(container);
    m_content->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceLg),
                                  theme.scaled(t.contentMargin), theme.scaled(t.spaceXl));
    m_content->setSpacing(theme.scaled(t.spaceLg));
    m_content->addStretch(1);
    setWidget(container);

    connect(&Theme::instance(), &Theme::changed, this, [this] {
        const Theme& current = Theme::instance();
        m_content->setSpacing(current.scaled(current.tokens().spaceLg));
        updateContentMargins();
    });
    updateContentMargins();
}

void PageBody::setContentMaxWidth(int width) {
    m_maxContentWidth = width;
    updateContentMargins();
}

void PageBody::updateContentMargins() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& tokens = theme.tokens();
    int side = theme.scaled(tokens.contentMargin);
    if (m_maxContentWidth > 0 && viewport() != nullptr) {
        const int maximum = theme.scaled(m_maxContentWidth);
        const int extra = viewport()->width() - 2 * side - maximum;
        if (extra > 0) {
            side += extra / 2;
        }
    }
    m_content->setContentsMargins(side, theme.scaled(tokens.spaceLg), side,
                                  theme.scaled(tokens.spaceXl));
}

void PageBody::resizeEvent(QResizeEvent* event) {
    QScrollArea::resizeEvent(event);
    updateContentMargins();
}

Page::Page(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

}  // namespace stsync::desktop