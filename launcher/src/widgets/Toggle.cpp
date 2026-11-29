#include "Toggle.h"

#include "Motion.h"
#include "theme/Theme.h"

#include <QFocusEvent>
#include <QPainter>

Toggle::Toggle(QWidget* parent)
    : QAbstractButton(parent)
    , m_pos(new Tween(this, Motion::Base, QEasingCurve::OutBack))
    , m_press(new Tween(this, Motion::Fast))
    , m_hover(new Tween(this, Motion::Fast))
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(36, 20);
    setFocusPolicy(Qt::StrongFocus);
    connect(this, &QAbstractButton::pressed, this, [this] { m_press->to(1); });
    connect(this, &QAbstractButton::released, this, [this] { m_press->to(0); });
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void Toggle::checkStateSet()
{
    m_pos->set(isChecked() ? 1 : 0);
    update();
}

void Toggle::nextCheckState()
{
    QAbstractButton::nextCheckState();
    m_pos->to(isChecked() ? 1 : 0);
}

void Toggle::enterEvent(QEnterEvent*) { m_hover->to(1); }
void Toggle::leaveEvent(QEvent*) { m_hover->to(0); }

void Toggle::focusInEvent(QFocusEvent* e)
{
    m_keyboardFocus = e->reason() == Qt::TabFocusReason || e->reason() == Qt::BacktabFocusReason;
    QAbstractButton::focusInEvent(e);
}

void Toggle::focusOutEvent(QFocusEvent* e)
{
    m_keyboardFocus = false;
    QAbstractButton::focusOutEvent(e);
}

void Toggle::paintEvent(QPaintEvent*)
{
    const Palette& c = Theme::instance().palette();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled())
        p.setOpacity(Metrics::DisabledOpacity);
    const qreal pos = m_pos->value();
    const qreal t = qBound<qreal>(0, pos, 1);
    const QColor off = Motion::mix(c.borderStrong, c.text3, m_hover->value() * 0.35);
    p.setPen(Qt::NoPen);
    p.setBrush(Motion::mix(off, c.accent, t));
    p.drawRoundedRect(QRectF(0, 0, 36, 20), 10, 10);
    const qreal stretch = 4 * m_press->value();
    const qreal w = 16 + stretch;
    const qreal x = 2 + pos * (16 - stretch);
    p.setBrush(QColor(0, 0, 0, 0x33));
    p.drawRoundedRect(QRectF(x, 3, w, 16), 8, 8);
    p.setBrush(Qt::white);
    p.drawRoundedRect(QRectF(x, 2, w, 16), 8, 8);
    if (hasFocus() && m_keyboardFocus) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(c.accentSoft, 2));
        p.drawRoundedRect(QRectF(1, 1, 34, 18), 9, 9);
    }
}
