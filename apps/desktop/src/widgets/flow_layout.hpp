#pragma once

#include <QLayout>
#include <QWidget>
#include <algorithm>

namespace stsync::desktop {

// Wrap complete controls instead of compressing their labels or glyphs.
class FlowLayout final : public QLayout {
public:
    explicit FlowLayout(QWidget* parent = nullptr) : QLayout(parent) {
        setContentsMargins(0, 0, 0, 0);
    }
    ~FlowLayout() override { while (auto* item = takeAt(0)) delete item; }
    void addItem(QLayoutItem* item) override { m_items.append(item); }
    void addLayout(QLayout* layout) { addChildLayout(layout); addItem(layout); }
    int count() const override { return m_items.size(); }
    QLayoutItem* itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem* takeAt(int index) override {
        return index >= 0 && index < count() ? m_items.takeAt(index) : nullptr;
    }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), false); }
    QSize sizeHint() const override { return minimumSize(); }
    QSize minimumSize() const override {
        QSize size;
        for (auto* item : m_items) if (!item->isEmpty()) size = size.expandedTo(item->minimumSize());
        const auto margins = contentsMargins();
        return size + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
    }
    void setGeometry(const QRect& rect) override { QLayout::setGeometry(rect); arrange(rect, true); }
private:
    int arrange(const QRect& rect, bool apply) const {
        const auto margins = contentsMargins();
        const auto area = rect.marginsRemoved(margins);
        int x = area.x(), y = area.y(), rowHeight = 0;
        const int gap = std::max(0, spacing());
        for (auto* item : m_items) {
            if (item->isEmpty()) continue;
            const QSize size = item->sizeHint().expandedTo(item->minimumSize());
            if (x > area.x() && x + size.width() > area.right() + 1) {
                x = area.x(); y += rowHeight + gap; rowHeight = 0;
            }
            if (apply) item->setGeometry(QRect(QPoint(x, y), size));
            x += size.width() + gap;
            rowHeight = std::max(rowHeight, size.height());
        }
        return y + rowHeight - rect.y() + margins.bottom();
    }
    QList<QLayoutItem*> m_items;
};
}  // namespace stsync::desktop
