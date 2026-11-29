#pragma once

#include <QStringList>
#include <QWidget>

class Tween;

// A row of 24 px segments on a sunken track (Components: Controls, "Window | Fullscreen"). The
// selected segment's thumb slides to a new choice and the text under the pointer brightens.
//   auto* seg = new SegmentedControl({QStringLiteral("Default"), QStringLiteral("On"), QStringLiteral("Off")});
//   connect(seg, &SegmentedControl::currentChanged, ...);
class SegmentedControl : public QWidget {
    Q_OBJECT
public:
    explicit SegmentedControl(const QStringList& items = {}, QWidget* parent = nullptr);

    void setItems(const QStringList& items);
    QStringList items() const { return m_items; }
    int currentIndex() const { return m_current; }
    void setCurrentIndex(int index);
    void setItemEnabled(int index, bool enabled);
    bool isItemEnabled(int index) const { return m_enabled.value(index, true); }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

signals:
    void currentChanged(int index);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;

private:
    QList<QRect> segmentRects() const;

    QStringList m_items;
    QList<bool> m_enabled;
    int m_current = 0;
    int m_hovered = -1;
    bool m_keyboardFocus = false;
    QRectF m_from;   // where the thumb slides from
    Tween* m_slide;  // 0 at m_from, 1 on the current segment
};
