#include "Spinner.h"

#include "Motion.h"
#include "theme/Theme.h"

#include <QPainter>

Spinner::Spinner(int size, QWidget* parent)
    : QWidget(parent)
    , m_size(size)
{
    setFixedSize(size, size);
    m_timer.setInterval(16);
    m_timer.setTimerType(Qt::PreciseTimer);
    m_clock.start();
    connect(&m_timer, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void Spinner::setRunning(bool running)
{
    m_running = running;
    if (running && isVisible() && !Motion::reduced())
        m_timer.start();
    else
        m_timer.stop();
    update();
}

void Spinner::showEvent(QShowEvent*)
{
    if (m_running && !Motion::reduced())
        m_timer.start();
}

void Spinner::hideEvent(QHideEvent*)
{
    m_timer.stop();
}

void Spinner::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // one turn every 0.9 s, read from the clock so a slow frame never stutters the speed
    const qreal s = m_size / 16.0;
    const QRectF r(2 * s, 2 * s, 12 * s, 12 * s);
    p.setPen(QPen(Theme::color(Theme::Role::Sunken), 1.75 * s));
    p.drawEllipse(r);
    const qreal angle = m_running && !Motion::reduced() ? double(m_clock.elapsed() % 900) / 900.0 * 360.0 : 0;
    QPen arc(Theme::color(Theme::Role::Accent), 1.75 * s);
    arc.setCapStyle(Qt::RoundCap);
    p.setPen(arc);
    p.drawArc(r, qRound((90 - angle) * 16), -100 * 16);
}
