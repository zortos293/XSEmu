#pragma once

#include <QLayout>
#include <QList>

// Lays its items out in a row and wraps to a new row when the width runs out, like chips that
// should never force their container wider than it is.
//   auto* chips = new FlowLayout(8, 8);
//   chips->addWidget(vendorBadge);
class FlowLayout : public QLayout {
public:
    explicit FlowLayout(int hSpacing = 8, int vSpacing = 8);
    ~FlowLayout() override;

    void addItem(QLayoutItem* item) override;
    int count() const override { return int(m_items.size()); }
    QLayoutItem* itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem* takeAt(int index) override;
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), false); }
    QSize minimumSize() const override;
    QSize sizeHint() const override;
    void setGeometry(const QRect& rect) override;

private:
    int arrange(const QRect& rect, bool apply) const;

    QList<QLayoutItem*> m_items;
    int m_h;
    int m_v;
};
