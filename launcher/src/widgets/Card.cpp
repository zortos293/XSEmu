#include "Card.h"

#include <QPainter>
#include <QPainterPath>

Card::Card(Kind kind, int radius, QWidget* parent)
    : QFrame(parent)
    , m_kind(kind)
    , m_radius(radius)
{
    m_shadow = kind == Kind::Surface;
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void Card::setSelected(bool selected)
{
    m_selected = selected;
    update();
}

void Card::paintEvent(QPaintEvent*)
{
    const Palette& c = Theme::instance().palette();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const QColor fill = m_kind == Kind::Surface ? c.surface : m_kind == Kind::Panel ? c.well : c.hover;
    QColor ring = m_kind == Kind::Sunken ? Qt::transparent : c.border;
    if (m_selected) {
        QPainterPath halo;
        halo.addRoundedRect(r.adjusted(-0.5, -0.5, 0.5, 0.5), m_radius, m_radius);
        p.fillPath(halo, c.accentSoft);
        ring = c.accent;
    }
    p.setPen(ring.alpha() > 0 ? QPen(ring, m_selected ? 1.25 : 1) : Qt::NoPen);
    p.setBrush(fill);
    p.drawRoundedRect(m_selected ? r.adjusted(1.5, 1.5, -1.5, -1.5) : r, m_radius - 0.5, m_radius - 0.5);
}
