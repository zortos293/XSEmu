#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

class QImage;
class QPainter;

class Tween;

// The pixel progress bar: 3 px cells on a 4 px pitch in both directions, like the dither in the
// cover art. The fill eases to each new value, its leading edge steps down cell by cell, and while
// the work is live a soft highlight sweeps along the filled cells.
//   auto* bar = new PixelBar(PixelBar::Size::Large);
//   bar->setFraction(0.42);
//   bar->setLive(true);
class PixelBar : public QWidget {
    Q_OBJECT
public:
    enum class Size { Large = 11, Medium = 7, Small = 3 };
    explicit PixelBar(Size size = Size::Large, QWidget* parent = nullptr);

    void setFraction(double fraction); // 0..1; below 0, no total is known and a band of cells travels
    void setColor(const QColor& color); // default: the accent
    void setLive(bool live);           // the sweep
    double fraction() const { return m_fraction; }

protected:
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;

private:
    double m_fraction = 0;
    Tween* m_shown;
    QColor m_color;
    bool m_live = false;
    QTimer m_frame;
    QElapsedTimer m_clock;
};

// Cover art as the bar's pixels: the picture reduced to 3 px cells on a 4 px pitch, ordered-dithered
// on its brightness, fading in from the left of area. Decorative; paint it under the content.
namespace Dither {
void paint(QPainter& p, const QRectF& area, const QImage& art, double fadeFraction = 0.35);
}
