#include "GameHero.h"

#include "CoverThumb.h"
#include "Motion.h"
#include "PixelBar.h"
#include "Text.h"
#include "theme/Theme.h"

#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

GameHero::GameHero(QSize cover, QWidget* parent)
    : QWidget(parent)
    , m_cover(new CoverThumb(cover))
    , m_name(new Label({}, Label::Style::Title))
    , m_line(new Label({}, Label::Style::Small, Theme::Role::Text2))
    , m_extra(new QHBoxLayout)
    , m_actions(new QHBoxLayout)
    , m_fade(new Tween(this, Motion::Slow, Motion::out()))
{
    const auto nameFont = [this] { m_name->setFont(Theme::font(17, 600, -0.012)); };
    nameFont();
    connect(&Theme::instance(), &Theme::changed, this, nameFont);
    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(20, 20, 20, 20);
    h->setSpacing(16);
    h->addWidget(m_cover, 0, Qt::AlignVCenter);
    auto* text = new QVBoxLayout;
    text->setSpacing(6);
    text->addStretch(1);
    text->addWidget(m_name);
    m_line->setWordWrap(true);
    text->addWidget(m_line);
    m_extra->setContentsMargins(0, 4, 0, 0);
    m_extra->setSpacing(8);
    text->addLayout(m_extra);
    text->addStretch(1);
    h->addLayout(text, 1);
    m_actions->setSpacing(8);
    h->addLayout(m_actions);
    m_cover->hide();
    m_name->hide();
    m_line->hide();
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        m_backdrop = {};
        update();
    });
}

void GameHero::setGame(const QString& name, const QPixmap& cover, const QPixmap& art)
{
    m_name->setText(name);
    m_name->setVisible(!name.isEmpty());
    m_cover->setVisible(!name.isEmpty());
    m_cover->setCover(cover, name);
    m_line->setStyle(name.isEmpty() ? Label::Style::BodyMedium : Label::Style::Small);
    m_line->setRole(name.isEmpty() ? Theme::Role::Text : Theme::Role::Text2);
    if (art.cacheKey() != m_banner.cacheKey() || (art.isNull() && cover.cacheKey() != m_artKey)) {
        const QPixmap last = m_backdrop;
        m_banner = art;
        m_backdrop = {};
        m_artKey = art.isNull() ? cover.cacheKey() : 0;
        m_art = art.isNull() && !cover.isNull() ? cover.toImage() : QImage();
        setMinimumHeight(art.isNull() ? 0 : 128);
        if (!last.isNull() && isVisible() && !Motion::reduced()) {
            m_previous = last;
            m_fade->set(1);
            m_fade->to(0);
        }
        update();
    }
}

void GameHero::resizeEvent(QResizeEvent*)
{
    m_backdrop = {};
}

void GameHero::setLine(const QString& text)
{
    m_line->setText(text);
    m_line->setVisible(!text.isEmpty());
}

void GameHero::addAction(QWidget* w)
{
    m_actions->addWidget(w, 0, Qt::AlignVCenter);
}

void GameHero::paintEvent(QPaintEvent*)
{
    if (m_banner.isNull() && m_art.isNull() && m_previous.isNull())
        return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // the panel's corners (13 px inside its 1 px ring) where the hero is its first or last row
    const qreal radius = Metrics::ShellRadius - 2;
    const bool first = y() <= 2;
    const bool last = parentWidget() && geometry().bottom() >= parentWidget()->height() - 3;
    QPainterPath clip;
    clip.addRoundedRect(QRectF(-2 * radius, first ? 0 : -2 * radius, width() + 2 * radius, height() + (first ? 0 : 2 * radius) + (last ? 0 : 2 * radius)), radius, radius);
    p.setClipPath(clip);
    if (m_backdrop.isNull()) {
        const qreal dpr = devicePixelRatioF();
        m_backdrop = QPixmap(size() * dpr);
        m_backdrop.setDevicePixelRatio(dpr);
        m_backdrop.fill(Qt::transparent);
        QPainter b(&m_backdrop);
        b.setRenderHint(QPainter::SmoothPixmapTransform);
        if (!m_banner.isNull()) {
            const QRectF area(width() * 0.34, 0, width() * 0.66, height());
            const QSizeF s = QSizeF(m_banner.size()).scaled(area.size(), Qt::KeepAspectRatioByExpanding);
            b.setClipRect(area);
            b.drawPixmap(QRectF(area.center().x() - s.width() / 2, area.center().y() - s.height() * 0.3, s.width(), s.height()), m_banner, QRectF(m_banner.rect()));
            b.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            QLinearGradient in(area.topLeft(), area.topRight());
            in.setColorAt(0, QColor(0, 0, 0, 0));
            in.setColorAt(0.25, QColor(0, 0, 0, 0x40));
            in.setColorAt(0.55, QColor(0, 0, 0, 0xE0));
            in.setColorAt(1, QColor(0, 0, 0, 0xFF));
            b.fillRect(area, in);
        } else if (!m_art.isNull()) {
            const qreal w = qMin<qreal>(width() * 0.45, 360);
            Dither::paint(b, QRectF(width() - w, 0, w, height()), m_art, 0.6);
        }
    }
    const qreal fade = m_previous.size() == m_backdrop.size() ? m_fade->value() : 0;
    p.setOpacity(1 - fade);
    p.drawPixmap(0, 0, m_backdrop);
    if (fade > 0) {
        p.setOpacity(fade);
        p.drawPixmap(0, 0, m_previous);
    } else if (!m_fade->running()) {
        m_previous = {};
    }
}
