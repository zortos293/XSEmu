#include "StatusLine.h"

#include "Icon.h"
#include "Motion.h"

#include <QPainter>

StatusLine::StatusLine(const QString& text, Theme::Tone tone, QWidget* parent)
    : QWidget(parent)
    , m_text(text)
    , m_tone(tone)
{
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setFixedHeight(20);
    m_frame.setInterval(16);
    connect(&m_frame, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
    m_clock.start();
}

void StatusLine::set(const QString& text, Theme::Tone tone)
{
    if (text == m_text && tone == m_tone)
        return;
    m_text = text;
    m_tone = tone;
    setToolTip({});
    updateGeometry();
    syncSpin();
    update();
}

QString StatusLine::glyph(Theme::Tone tone)
{
    switch (tone) {
    case Theme::Tone::Accent: return QStringLiteral("refresh");
    case Theme::Tone::Success: return QStringLiteral("tick-circle-bold");
    case Theme::Tone::Warning: return QStringLiteral("warning-bold");
    case Theme::Tone::Danger: return QStringLiteral("close-circle-bold");
    case Theme::Tone::Neutral: return QStringLiteral("close-circle");
    }
    return {};
}

QSize StatusLine::sizeHint() const
{
    return {14 + 8 + QFontMetrics(Theme::font(14)).horizontalAdvance(m_text) + 2, 20};
}

void StatusLine::syncSpin()
{
    if (m_tone == Theme::Tone::Accent && isVisible() && !Motion::reduced())
        m_frame.start();
    else
        m_frame.stop();
}

void StatusLine::showEvent(QShowEvent*) { syncSpin(); }
void StatusLine::hideEvent(QHideEvent*) { m_frame.stop(); }

void StatusLine::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const QColor color = m_tone == Theme::Tone::Neutral ? Theme::color(Theme::Role::Text2) : Theme::toneColor(m_tone);
    const QRectF icon(0, (height() - 14) / 2.0, 14, 14);
    if (m_tone == Theme::Tone::Accent && m_frame.isActive()) {
        p.save();
        p.translate(icon.center());
        p.rotate(double(m_clock.elapsed() % 1400) / 1400.0 * 360.0);
        p.translate(-icon.center());
        Icon::paint(p, icon, glyph(m_tone), color, 14);
        p.restore();
    } else {
        Icon::paint(p, icon, glyph(m_tone), color, 14);
    }
    p.setFont(Theme::font(14));
    p.setPen(color);
    const int x = 22;
    p.drawText(QRect(x, 0, width() - x, height()), Qt::AlignVCenter | Qt::AlignLeft,
               p.fontMetrics().elidedText(m_text, Qt::ElideRight, width() - x));
}
