#include "pages/page.hpp"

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
        const ThemeTokens& tokens = current.tokens();
        m_content->setContentsMargins(current.scaled(tokens.contentMargin), current.scaled(tokens.spaceLg),
                                      current.scaled(tokens.contentMargin), current.scaled(tokens.spaceXl));
        m_content->setSpacing(current.scaled(tokens.spaceLg));
    });
}

Page::Page(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

}  // namespace stsync::desktop