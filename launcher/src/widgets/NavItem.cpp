#include "NavItem.h"

#include "Icon.h"
#include "Motion.h"

#include <QButtonGroup>
#include <QEvent>
#include <QFile>
#include <QPainter>
#include <QPropertyAnimation>

namespace {

QString filled(const QString& icon)
{
    const QString bold = icon + QStringLiteral("-bold");
    return QFile::exists(QStringLiteral(":/icons/%1.svg").arg(bold)) ? bold : icon;
}

}

NavItem::NavItem(const QString& text, const QString& icon, QWidget* parent)
    : QAbstractButton(parent)
    , m_icon(icon)
    , m_hover(new Tween(this, Motion::Fast))
    , m_on(new Tween(this, Motion::Base))
{
    setText(text);
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(Metrics::NavItem);
    connect(this, &QAbstractButton::toggled, this, [this](bool on) { m_on->to(on ? 1 : 0); });
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

QSize NavItem::sizeHint() const
{
    return {160, Metrics::NavItem};
}

void NavItem::setTrailingText(const QString& text, Theme::Role role)
{
    if (text == m_trailing && role == m_trailingRole && m_trailingIcon.isEmpty())
        return;
    m_trailing = text;
    m_trailingRole = role;
    m_trailingIcon.clear();
    update();
}

void NavItem::setTrailingIcon(const QString& icon)
{
    m_trailingIcon = icon;
    if (!icon.isEmpty())
        m_trailing.clear();
    update();
}

void NavItem::enterEvent(QEnterEvent* e)
{
    m_hover->to(1);
    QAbstractButton::enterEvent(e);
}

void NavItem::leaveEvent(QEvent* e)
{
    m_hover->to(0);
    QAbstractButton::leaveEvent(e);
}

void NavItem::checkStateSet()
{
    QAbstractButton::checkStateSet();
    m_on->to(isChecked() ? 1 : 0);
}

void NavItem::nextCheckState()
{
    QAbstractButton::nextCheckState();
    m_on->to(isChecked() ? 1 : 0);
}

void NavItem::paintEvent(QPaintEvent*)
{
    const Palette& c = Theme::instance().palette();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect());
    const qreal on = m_on->value();
    // hover fill only off the selection; the selection's fill is the NavHighlight behind us
    const qreal hover = m_hover->value() * (1 - on);
    if (hover > 0.001) {
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::withAlpha(c.hover, hover));
        p.drawRoundedRect(r, Metrics::RadiusLg, Metrics::RadiusLg);
    }
    if (hasFocus() && !isChecked()) {
        p.setPen(QPen(Theme::withAlpha(c.accent, 0.7), 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), Metrics::RadiusLg, Metrics::RadiusLg);
    }
    const QColor rest = Motion::mix(c.text2, c.text, 0.55);
    const QColor fg = Motion::mix(Motion::mix(rest, c.text, m_hover->value() * 0.6), Theme::instance().isDark() ? QColor(Qt::white) : c.text, on);
    const QColor iconColor = Motion::mix(Motion::mix(c.text2, rest, m_hover->value()), fg, on);
    qreal x = 8;
    if (!m_icon.isEmpty()) {
        Icon::paint(p, QRectF(x, 0, 17, r.height()), on > 0.5 ? filled(m_icon) : m_icon, iconColor, 17);
        x += 17 + 10;
    }
    p.setFont(Theme::font(m_textPx, 400));
    p.setPen(fg);
    qreal right = r.width() - 8;
    if (!m_trailingIcon.isEmpty()) {
        Icon::paint(p, QRectF(right - 13, 0, 13, r.height()), m_trailingIcon, c.text3, 13);
        right -= 21;
    } else if (!m_trailing.isEmpty()) {
        QFont f = Theme::font(Metrics::TextXs, 400);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        f.setFeature("tnum", 1);
#endif
        const int w = QFontMetrics(f).horizontalAdvance(m_trailing);
        p.save();
        p.setFont(f);
        const QColor role = Theme::color(m_trailingRole);
        // a neutral count lights up in the accent on the selected row
        p.setPen(m_trailingRole == Theme::Role::Text3 ? Motion::mix(c.text3, c.accentText, on) : role);
        p.drawText(QRectF(right - w, 0, w, r.height()), Qt::AlignRight | Qt::AlignVCenter, m_trailing);
        p.restore();
        right -= w + 8;
    }
    p.drawText(QRectF(x, 0, right - x, r.height()), Qt::AlignLeft | Qt::AlignVCenter,
               p.fontMetrics().elidedText(text(), Qt::ElideRight, int(right - x)));
}

NavHighlight::NavHighlight(QButtonGroup* group, QWidget* host)
    : QWidget(host)
    , m_group(group)
    , m_anim(new QPropertyAnimation(this, "geometry", this))
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    m_anim->setDuration(Motion::Base + 40);
    m_anim->setEasingCurve(QEasingCurve::OutQuart);
    lower();
    hide();
    connect(group, &QButtonGroup::buttonToggled, this, [this](QAbstractButton*, bool on) {
        if (on)
            follow(true);
    });
    for (QAbstractButton* b : group->buttons())
        b->installEventFilter(this);
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

QRect NavHighlight::targetFor(QAbstractButton* b) const
{
    return QRect(b->mapTo(parentWidget(), QPoint(0, 0)), b->size());
}

void NavHighlight::follow(bool animate)
{
    QAbstractButton* b = m_group->checkedButton();
    if (!b || !b->isVisible()) {
        hide();
        m_current = b;
        return;
    }
    const QRect target = targetFor(b);
    const bool glide = animate && isVisible() && m_current && m_current != b && !Motion::reduced() && window()->isVisible();
    m_current = b;
    lower();
    if (!glide) {
        m_anim->stop();
        setGeometry(target);
        show();
        return;
    }
    m_anim->stop();
    m_anim->setStartValue(geometry());
    m_anim->setEndValue(target);
    m_anim->start();
}

bool NavHighlight::eventFilter(QObject* o, QEvent* e)
{
    const bool moved = e->type() == QEvent::Move || e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::Hide;
    if (moved && o == m_group->checkedButton() && m_anim->state() != QAbstractAnimation::Running)
        follow(false);
    return QWidget::eventFilter(o, e);
}

void NavHighlight::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::color(Theme::Role::Raised));
    p.drawRoundedRect(QRectF(rect()), Metrics::RadiusLg, Metrics::RadiusLg);
}
