#include "ProgressBlock.h"

#include "Badge.h"
#include "Button.h"
#include "GameHero.h"
#include "Icon.h"
#include "PixelBar.h"
#include "Shell.h"
#include "Spinner.h"
#include "Text.h"

#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

ProgressBlock::ProgressBlock(QWidget* parent)
    : QWidget(parent)
    , m_shell(new Shell)
    , m_spinner(new Spinner(16))
    , m_chip(new Badge({}, Theme::Tone::Neutral, Badge::Kind::Chip))
    , m_hero(new GameHero)
    , m_action(new Button(QStringLiteral("Cancel"), Button::Variant::Secondary, Button::Size::Small))
    , m_progress(new QWidget)
    , m_progressLabel(new Label(QStringLiteral("Progress"), Label::Style::Small, Theme::Role::Text2))
    , m_count(new Label({}, Label::Style::Number, Theme::Role::Text2))
    , m_percent(new Label({}, Label::Style::Number, Theme::Role::AccentText))
    , m_bar(new PixelBar(PixelBar::Size::Large))
    , m_stats(new QWidget)
    , m_columns(new QHBoxLayout(m_stats))
{
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(m_shell);
    m_shell->addHeaderLeading(m_spinner);
    m_shell->addHeaderWidget(m_chip);

    m_hero->addAction(m_action);
    m_shell->body()->addWidget(m_hero);

    // progress
    m_shell->body()->addWidget(Panel::rule());
    auto* pv = new QVBoxLayout(m_progress);
    pv->setContentsMargins(20, 16, 20, 20);
    pv->setSpacing(12);
    auto* top = new QHBoxLayout;
    top->setSpacing(12);
    top->addWidget(m_progressLabel, 0, Qt::AlignBaseline);
    top->addStretch(1);
    top->addWidget(m_count, 0, Qt::AlignBaseline);
    m_percent->setFont([] {
        QFont f = Theme::font(13, 600);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        f.setFeature("tnum", 1);
#endif
        return f;
    }());
    m_percent->setMinimumWidth(QFontMetrics(m_percent->font()).horizontalAdvance(QStringLiteral("100%")));
    m_percent->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    top->addWidget(m_percent, 0, Qt::AlignBaseline);
    pv->addLayout(top);
    pv->addWidget(m_bar);
    m_shell->body()->addWidget(m_progress);

    // stats
    m_shell->body()->addWidget(Panel::rule());
    m_stats->setFixedHeight(44);
    m_columns->setContentsMargins(20, 0, 20, 0);
    m_columns->setSpacing(24);
    m_shell->body()->addWidget(m_stats);

    m_action->hide();
    connect(m_action, &Button::clicked, this, &ProgressBlock::actionClicked);
    connect(&Theme::instance(), &Theme::changed, this, [this] { setState(m_state); });
    setState(State::Running);
    setColumns({});
}

void ProgressBlock::setState(State state)
{
    m_state = state;
    m_spinner->setVisible(state == State::Running);
    m_spinner->setRunning(state == State::Running);
    QString icon;
    Theme::Role role = Theme::Role::Text2;
    QString chip;
    Theme::Tone tone = Theme::Tone::Neutral;
    QColor bar = Theme::color(Theme::Role::Accent);
    switch (state) {
    case State::Idle:
        icon = QStringLiteral("bolt-bold");
        break;
    case State::Running:
        chip = QStringLiteral("Running");
        tone = Theme::Tone::Success;
        break;
    case State::Paused:
        icon = QStringLiteral("pause-bold");
        role = Theme::Role::Warning;
        chip = QStringLiteral("Paused");
        tone = Theme::Tone::Warning;
        bar = Theme::color(Theme::Role::Warning);
        break;
    case State::Failed:
        icon = QStringLiteral("warning-bold");
        role = Theme::Role::Danger;
        chip = QStringLiteral("Failed");
        tone = Theme::Tone::Danger;
        bar = Theme::color(Theme::Role::Danger);
        break;
    case State::Finished:
        icon = QStringLiteral("tick-circle-bold");
        role = Theme::Role::Success;
        chip = QStringLiteral("Finished");
        tone = Theme::Tone::Success;
        bar = Theme::color(Theme::Role::Success);
        break;
    case State::Warning:
        icon = QStringLiteral("warning-bold");
        role = Theme::Role::Warning;
        bar = Theme::color(Theme::Role::Warning);
        break;
    case State::Cancelled:
        icon = QStringLiteral("close-circle-bold");
        chip = QStringLiteral("Cancelled");
        bar = Theme::color(Theme::Role::Text3);
        break;
    }
    m_shell->setIcon(icon, role);
    m_chip->setVisible(!chip.isEmpty());
    m_chip->setText(chip);
    m_chip->setTone(tone);
    m_chip->setPulse(state == State::Running);
    m_bar->setColor(bar);
    m_bar->setLive(state == State::Running);
    m_percent->setRole(state == State::Running || state == State::Idle ? Theme::Role::AccentText
                       : state == State::Cancelled                      ? Theme::Role::Text2
                                                                        : role);
    syncSections();
}

void ProgressBlock::setTitle(const QString& title) { m_shell->setTitle(title); }

void ProgressBlock::setSubtitle(const QString& subtitle) { m_hero->setLine(subtitle); }

void ProgressBlock::setGame(const QString& name, const QPixmap& cover, const QPixmap& art)
{
    m_hero->setGame(name, cover, art);
}

void ProgressBlock::setHeroWidget(QWidget* w)
{
    m_hero->extra()->addWidget(w, 0, Qt::AlignLeft | Qt::AlignVCenter);
    m_hero->extra()->addStretch(1);
}

void ProgressBlock::setProgressLabel(const QString& text) { m_progressLabel->setText(text); }

void ProgressBlock::setCount(const QString& text)
{
    m_count->setText(text);
    m_count->setVisible(!text.isEmpty());
    syncSections();
}

void ProgressBlock::setFraction(double fraction)
{
    m_fraction = fraction;
    m_bar->setFraction(fraction);
    m_percent->setVisible(fraction >= 0);
    m_percent->setText(QStringLiteral("%1%").arg(qRound(qBound(0.0, fraction, 1.0) * 100)));
    syncSections();
}

void ProgressBlock::setPercentText(const QString& text)
{
    m_percent->setVisible(!text.isEmpty());
    m_percent->setText(text);
}

void ProgressBlock::setColumns(const QList<Column>& columns, const QList<double>&)
{
    while (QLayoutItem* item = m_columns->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    m_columnValues.clear();
    for (const Column& col : columns) {
        auto* cell = new QWidget;
        auto* h = new QHBoxLayout(cell);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(6);
        h->addWidget(new Label(col.first, Label::Style::Small, Theme::Role::Text3));
        auto* value = new Label(col.second, Label::Style::Number, Theme::Role::Text);
        h->addWidget(value);
        m_columnValues << value;
        m_columns->addWidget(cell);
    }
    m_columns->addStretch(1);
    syncSections();
}

void ProgressBlock::setActionText(const QString& text)
{
    m_action->setVisible(!text.isEmpty());
    m_action->setText(text);
    m_action->updateGeometry();
}

void ProgressBlock::setNote(const QString& text)
{
    m_shell->setFooter(text, QStringLiteral("info"));
}

void ProgressBlock::addNoteWidget(QWidget* w)
{
    m_shell->addFooterWidget(w);
}

void ProgressBlock::setColumnTone(int index, Theme::Role role)
{
    if (index >= 0 && index < m_columnValues.size())
        m_columnValues[index]->setRole(role);
}

void ProgressBlock::addHeaderWidget(QWidget* w)
{
    m_hero->addAction(w);
}

void ProgressBlock::syncSections()
{
    // with no total known the row stays for its count, over a travelling band
    const bool bar = m_state != State::Idle && (m_fraction >= 0 || !m_count->text().isEmpty());
    const bool stats = !m_columnValues.isEmpty();
    // the rules sit before the progress and the stats rows
    QLayout* body = m_shell->body();
    const int progressAt = body->indexOf(m_progress);
    const int statsAt = body->indexOf(m_stats);
    m_progress->setVisible(bar);
    if (QWidget* r = body->itemAt(progressAt - 1)->widget())
        r->setVisible(bar);
    m_stats->setVisible(stats);
    if (QWidget* r = body->itemAt(statsAt - 1)->widget())
        r->setVisible(stats);
}
