#include "InfoNote.h"

#include "Icon.h"
#include "Text.h"

#include <QHBoxLayout>
#include <QPainter>

InfoNote::InfoNote(const QString& text, Theme::Tone tone, const QString& icon, QWidget* parent)
    : QWidget(parent)
    , m_tone(tone)
    , m_icon(icon)
    , m_label(new Label(text, Label::Style::Small, Theme::Role::Text2))
{
    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(42, 11, 16, 11);
    h->addWidget(m_label);
    m_label->setWordWrap(true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void InfoNote::setText(const QString& text) { m_label->setText(text); }

void InfoNote::setTone(Theme::Tone tone)
{
    m_tone = tone;
    update();
}

void InfoNote::setPlain(bool plain)
{
    m_plain = plain;
    layout()->setContentsMargins(plain ? 38 : 42, plain ? 10 : 11, 16, plain ? 12 : 11);
    update();
}

void InfoNote::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    if (!m_plain) {
        p.setPen(QPen(m_tone == Theme::Tone::Neutral ? Theme::color(Theme::Role::Border) : Theme::withAlpha(Theme::toneColor(m_tone), 0.18), 1));
        p.setBrush(m_tone == Theme::Tone::Neutral ? Theme::color(Theme::Role::Surface) : Theme::toneSoft(m_tone));
        p.drawRoundedRect(r, 10, 10);
    }
    const QColor ic = m_tone == Theme::Tone::Neutral ? Theme::color(Theme::Role::Text3) : Theme::toneColor(m_tone);
    Icon::paint(p, QRectF(m_plain ? 15 : 16, m_plain ? 10 : 11, 15, 18), m_icon, ic, 15);
}
