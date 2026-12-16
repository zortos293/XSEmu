#include "GameDetailsPage.h"

#include "ArtworkCard.h"
#include "ModsCard.h"
#include "ImportSettingsDialog.h"
#include "RunProfileEditor.h"
#include "RunsWithPicker.h"
#include "ShareSettingsDialog.h"

#include "app/Services.h"
#include "core/EmulatorBuild.h"
#include "core/Format.h"
#include "core/GameOverrides.h"
#include "core/LaunchConfig.h"
#include "core/Paths.h"
#include "core/ShaderCacheInfo.h"
#include "shell/LaunchErrors.h"
#include "widgets/Badge.h"
#include "widgets/Button.h"
#include "widgets/Motion.h"
#include "widgets/PixelBar.h"
#include "widgets/Shell.h"
#include "widgets/CoverThumb.h"
#include "widgets/Icon.h"
#include "widgets/InfoNote.h"
#include "widgets/Text.h"
#include "widgets/Toggle.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

namespace {

QString lowerFirst(const QString& s)
{
    return s.isEmpty() ? s : s.at(0).toLower() + s.mid(1);
}

// "Today 09:02", "Yesterday 21:40", "24 Nov 21:40"
QString when(const QDateTime& at)
{
    if (!at.isValid())
        return GameDetailsPage::tr("Never");
    const QDateTime local = at.toLocalTime();
    const qint64 days = local.date().daysTo(QDate::currentDate());
    const QString time = local.toString(QStringLiteral("HH:mm"));
    if (days == 0)
        return GameDetailsPage::tr("Today %1").arg(time);
    if (days == 1)
        return GameDetailsPage::tr("Yesterday %1").arg(time);
    return QStringLiteral("%1 %2").arg(local.toString(QStringLiteral("d MMM")), time);
}

QString minutes(qint64 s)
{
    return Format::duration(s).remove(QRegularExpression(QStringLiteral(" \\d+ s$")));
}

}

// The hero card at the top of the column: the game's banner under a scrim, or with no banner a
// dither of its cover on the surface; the back link, then the game's logo over its banner, or its
// cover and title, and the play record. Switching games cross-fades from the last game's card.
class DetailsHero : public QWidget {
public:
    explicit DetailsHero(QWidget* parent = nullptr)
        : QWidget(parent)
        , m_cover(new CoverThumb(QSize(96, 144), this))
        , m_findArt(new Button(GameDetailsPage::tr("Find art"), Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("search"), this))
        , m_fade(new Tween(this, Motion::Slow, Motion::out()))
        , m_back(new Tween(this, Motion::Fast))
    {
        setFixedHeight(300);
        setMouseTracking(true);
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            m_backdrop = {};
            update();
        });
    }
    Button* findArt() const { return m_findArt; }
    std::function<void()> onBack;

    void set(const QString& title, const QString& meta, const QPixmap& cover, const QPixmap& hero, const QPixmap& logo, bool canFindArt)
    {
        const bool switching = !m_title.isEmpty() && title != m_title && isVisible() && !Motion::reduced();
        if (switching) {
            m_previous = m_backdrop;
            m_fade->set(1);
        }
        if (hero.cacheKey() != m_hero.cacheKey() || (hero.isNull() && cover.cacheKey() != m_coverKey))
            m_backdrop = {};
        m_coverKey = cover.cacheKey();
        m_title = title;
        m_meta = meta;
        m_hero = hero;
        m_logo = logo;
        m_coverImage = cover.toImage();
        m_cover->setCover(cover, title);
        m_cover->setVisible(hero.isNull() || logo.isNull());
        m_findArt->setVisible(hero.isNull() && canFindArt);
        layoutChildren();
        if (switching)
            m_fade->to(0);
        update();
    }

protected:
    void resizeEvent(QResizeEvent*) override
    {
        m_backdrop = {};
        layoutChildren();
    }

    void mouseMoveEvent(QMouseEvent* e) override
    {
        const bool over = backRect().contains(e->position());
        if (over != (m_back->target() > 0.5)) {
            setCursor(over ? Qt::PointingHandCursor : Qt::ArrowCursor);
            m_back->to(over ? 1 : 0);
        }
    }
    void leaveEvent(QEvent*) override
    {
        unsetCursor();
        m_back->to(0);
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton && backRect().contains(e->position()) && onBack)
            onBack();
    }

    void paintEvent(QPaintEvent*) override
    {
        const Palette& c = Theme::instance().palette();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath card;
        card.addRoundedRect(r, Metrics::ShellRadius, Metrics::ShellRadius);
        const bool art = !m_hero.isNull();
        if (m_backdrop.isNull())
            m_backdrop = backdrop(c);
        p.drawPixmap(0, 0, m_backdrop);
        if (m_fade->value() > 0 && !m_previous.isNull() && m_previous.size() == m_backdrop.size()) {
            p.setOpacity(m_fade->value());
            p.drawPixmap(0, 0, m_previous);
            p.setOpacity(1);
        } else if (!m_fade->running()) {
            m_previous = {};
        }
        p.setPen(QPen(art ? QColor(255, 255, 255, 0x14) : c.border, 1));
        p.setBrush(Qt::NoBrush);
        p.drawPath(card);

        const qreal hover = m_back->value();
        const QColor back = art ? QColor(255, 255, 255, int(0xB8 + (0xFF - 0xB8) * hover)) : Motion::mix(c.text2, c.text, hover);
        if (hover > 0) {
            p.setPen(Qt::NoPen);
            QColor pill = art ? QColor(255, 255, 255, 0x1F) : c.hover;
            pill.setAlphaF(pill.alphaF() * hover);
            p.setBrush(pill);
            p.drawRoundedRect(backRect(), 7, 7);
        }
        Icon::paint(p, QRectF(28 - 3 * hover, 20, 14, 24), QStringLiteral("back"), back, 14);
        p.setFont(Theme::font(13, 500));
        p.setPen(back);
        p.drawText(QRectF(48, 20, 120, 24), Qt::AlignLeft | Qt::AlignVCenter, GameDetailsPage::tr("Library"));

        const bool logoLeads = art && !m_logo.isNull();
        const qreal x = logoLeads ? 28 : 24 + 96 + 20;
        const qreal textW = r.width() - x - 24;
        const QRectF titleRect(x, height() - 24 - 4 - 16 - 6 - 34, textW, 34);
        if (logoLeads) {
            const QRectF box(x, titleRect.bottom() - 116, qMin<qreal>(textW, 420), 116);
            const QSizeF fit = QSizeF(m_logo.size()).scaled(box.size(), Qt::KeepAspectRatio);
            p.drawPixmap(QRectF(box.left(), box.bottom() - fit.height(), fit.width(), fit.height()), m_logo, QRectF(m_logo.rect()));
        } else {
            const QFont tf = Theme::font(26, 600, -0.02);
            p.setFont(tf);
            p.setPen(art ? QColor(Qt::white) : c.text);
            p.drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(tf).elidedText(m_title, Qt::ElideRight, int(textW)));
        }
        p.setFont(Theme::font(13));
        p.setPen(art ? QColor(255, 255, 255, 0xBF) : c.text2);
        p.drawText(QRectF(x, height() - 24 - 4 - 16, textW, 16), Qt::AlignLeft | Qt::AlignVCenter, m_meta);
    }

private:
    // The card's background at its size: the banner under its scrims, or the cover's dither on the
    // surface. Built once per game, size and theme.
    QPixmap backdrop(const Palette& c) const
    {
        const qreal dpr = devicePixelRatioF();
        QPixmap out(size() * dpr);
        out.setDevicePixelRatio(dpr);
        out.fill(Qt::transparent);
        QPainter p(&out);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath card;
        card.addRoundedRect(r, Metrics::ShellRadius, Metrics::ShellRadius);
        p.setClipPath(card);
        if (!m_hero.isNull()) {
            p.fillRect(r, QColor(0x14, 0x14, 0x14));
            const QSizeF scaled = QSizeF(m_hero.size()).scaled(r.size(), Qt::KeepAspectRatioByExpanding);
            p.drawPixmap(QRectF(r.center().x() - scaled.width() / 2, r.top() + (r.height() - scaled.height()) * 0.42, scaled.width(), scaled.height()), m_hero, QRectF(m_hero.rect()));
            QLinearGradient across(r.topLeft(), r.topRight());
            across.setColorAt(0, QColor(0, 0, 0, 0xA0));
            across.setColorAt(0.45, QColor(0, 0, 0, 0x28));
            across.setColorAt(1, QColor(0, 0, 0, 0));
            p.fillRect(r, across);
            QLinearGradient up(r.bottomLeft(), r.topLeft());
            up.setColorAt(0, QColor(0, 0, 0, 0xC0));
            up.setColorAt(0.5, QColor(0, 0, 0, 0x18));
            up.setColorAt(1, QColor(0, 0, 0, 0x30));
            p.fillRect(r, up);
        } else {
            p.fillRect(r, c.surface);
            if (!m_coverImage.isNull()) {
                const qreal w = qMin<qreal>(r.width() * 0.5, 460);
                Dither::paint(p, QRectF(r.right() - w, r.top(), w, r.height()), m_coverImage, 0.6);
            }
        }
        return out;
    }

    QRectF backRect() const { return QRectF(18, 16, 120, 32); }
    void layoutChildren()
    {
        m_cover->move(24, height() - 24 - 144);
        m_cover->raise();
        const QSize s = m_findArt->sizeHint();
        m_findArt->setGeometry(width() - 16 - s.width(), 19, s.width(), s.height());
    }

    CoverThumb* m_cover;
    Button* m_findArt;
    Tween* m_fade;
    Tween* m_back;
    QString m_title;
    QString m_meta;
    QPixmap m_hero;
    QPixmap m_logo;
    QImage m_coverImage;
    qint64 m_coverKey = 0;
    QPixmap m_backdrop;
    QPixmap m_previous;
};

// A details shell: the title in the strip with optional trailing widgets, then 40 px label/value
// rows split by hairlines. The rows sit in one grid, so showing the page lays out one layout per
// card rather than several per row.
class InfoCard : public Shell {
public:
    InfoCard(const QString& title, const QString& icon)
        : Shell(title, icon)
        , m_grid(new QGridLayout)
        , m_trailing(new QHBoxLayout)
    {
        auto* trailing = new QWidget;
        m_trailing->setContentsMargins(0, 0, 0, 0);
        m_trailing->setSpacing(10);
        trailing->setLayout(m_trailing);
        addHeaderWidget(trailing);
        auto* rows = new QWidget;
        rows->setLayout(m_grid);
        m_grid->setContentsMargins(18, 0, 18, 0);
        m_grid->setHorizontalSpacing(12);
        m_grid->setVerticalSpacing(0);
        m_grid->setColumnStretch(1, 1);
        body()->addWidget(rows);
    }

    void setTrailing(const QList<QWidget*>& widgets)
    {
        while (QLayoutItem* item = m_trailing->takeAt(0)) {
            if (item->widget())
                item->widget()->deleteLater();
            delete item;
        }
        for (QWidget* w : widgets)
            m_trailing->addWidget(w);
    }

    // Rows are kept between refreshes. A refresh calls begin(), adds its rows in order and calls end():
    // a row whose label (and key) matches the row already in that place is updated in place, and from
    // the first mismatch on the rows are rebuilt. Building rows is what made switching games slow.
    void begin() { m_next = 0; }
    void end() { truncate(m_next); }

    // True when the custom row in this place has this label and key, so the caller keeps it as it is.
    bool reuse(const QString& label, const QString& key)
    {
        if (m_next >= m_entries.size() || m_entries[m_next].text || m_entries[m_next].label != label || m_entries[m_next].key != key)
            return false;
        ++m_next;
        return true;
    }

    // Returns the row's label, for a tooltip.
    QWidget* addRow(const QString& label, QWidget* value, QWidget* below = nullptr, const QString& key = {}, Qt::Alignment align = {})
    {
        truncate(m_next);
        return append({label, key, nullptr, nullptr, value, below, nullptr, Theme::Role::Text}, align);
    }

    // A heading across both columns above the rows that follow it; reuse(text, "#heading") keeps it.
    void addHeading(const QString& text)
    {
        truncate(m_next);
        append({text, QStringLiteral("#heading"), nullptr, nullptr, nullptr, nullptr, nullptr, Theme::Role::Text3, 0, true}, {});
    }

    void addText(const QString& label, const QString& value, Theme::Role role = Theme::Role::Text)
    {
        if (m_next < m_entries.size() && m_entries[m_next].text && m_entries[m_next].label == label) {
            Entry& e = m_entries[m_next++];
            e.text->setText(value);
            if (e.role != role) {
                e.text->setRole(role);
                e.role = role;
            }
            return;
        }
        truncate(m_next);
        auto* v = new Label(value, Label::Style::SmallMedium, role);
        v->setWordWrap(true);
        v->setTextInteractionFlags(Qt::TextSelectableByMouse);
        append({label, {}, nullptr, nullptr, v, nullptr, v, role}, {});
    }

private:
    class Hairline : public QWidget {
    public:
        Hairline() { setFixedHeight(1); }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter p(this);
            p.fillRect(rect(), Theme::color(Theme::Role::Divider));
        }
    };

    struct Entry {
        QString label;
        QString key;
        QWidget* line;    // the hairline above the row; null on the first row
        QWidget* caption; // the label column
        QWidget* value;
        QWidget* below;   // a note under the value, in a grid row of its own; may be null
        Label* text;      // the value of a text row; null for a custom row
        Theme::Role role;
        int gridRow = 0;
        bool heading = false;
    };

    QWidget* append(Entry e, Qt::Alignment align)
    {
        e.gridRow = m_entries.isEmpty() ? 0 : m_entries.last().gridRow + (m_entries.last().below ? 2 : 1);
        auto* caption = new Label(e.label, e.heading ? Label::Style::CaptionMedium : Label::Style::Small, e.heading ? Theme::Role::Text3 : Theme::Role::Text2);
        caption->setWordWrap(true);
        e.caption = caption;
        m_grid->setRowMinimumHeight(e.gridRow, e.heading ? 34 : 42);
        if (!m_entries.isEmpty()) {
            e.line = new Hairline;
            m_grid->addWidget(e.line, e.gridRow, 0, 1, 2, Qt::AlignTop);
        }
        if (e.heading) {
            m_grid->addWidget(caption, e.gridRow, 0, 1, 2, Qt::AlignBottom);
            caption->setContentsMargins(0, 12, 0, 4);
        } else {
            caption->setFixedWidth(112);
            m_grid->addWidget(caption, e.gridRow, 0, Qt::AlignVCenter);
            m_grid->addWidget(e.value, e.gridRow, 1, align | Qt::AlignVCenter);
        }
        if (e.below) {
            e.below->setContentsMargins(0, 0, 0, 10);
            m_grid->setRowMinimumHeight(e.gridRow + 1, 0);
            m_grid->addWidget(e.below, e.gridRow + 1, 1);
        }
        // shown now rather than at the next event loop pass (QLayout's queued show), so a row added
        // to a card on screen is there as soon as the refresh that added it returns
        for (QWidget* w : {e.line, e.caption, e.value, e.below}) {
            if (w && !(w->isHidden() && w->testAttribute(Qt::WA_WState_ExplicitShowHide)))
                w->show();
        }
        m_entries.append(e);
        ++m_next;
        return caption;
    }

    void truncate(qsizetype n)
    {
        while (m_entries.size() > n) {
            const Entry e = m_entries.takeLast();
            for (QWidget* w : {e.line, e.caption, e.value, e.below}) {
                if (!w)
                    continue;
                m_grid->removeWidget(w);
                w->hide();
                w->deleteLater();
            }
            m_grid->setRowMinimumHeight(e.gridRow, 0);
        }
    }

    QGridLayout* m_grid;
    QHBoxLayout* m_trailing;
    QList<Entry> m_entries;
    qsizetype m_next = 0;
};

// The two card columns side by side, or stacked when the page is too narrow for both.
class TwoColumns : public QWidget {
public:
    TwoColumns()
        : m_box(new QBoxLayout(QBoxLayout::LeftToRight, this))
        , m_left(new QVBoxLayout)
        , m_right(new QVBoxLayout)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_box->setContentsMargins(0, 0, 0, 0);
        m_box->setSpacing(16);
        m_left->setSpacing(16);
        m_right->setSpacing(16);
        m_box->addLayout(m_left, 1);
        m_box->addLayout(m_right, 1);
    }
    QVBoxLayout* left() const { return m_left; }
    QVBoxLayout* right() const { return m_right; }
    // The scroll area asks for this widget's minimum: report one column's, not both, so the page can
    // be narrower than two cards and resizeEvent() gets the chance to stack them.
    QSize minimumSizeHint() const override
    {
        const QSize one = m_box->direction() == QBoxLayout::LeftToRight
                              ? QSize(qMax(m_left->minimumSize().width(), m_right->minimumSize().width()), QWidget::minimumSizeHint().height())
                              : QWidget::minimumSizeHint();
        return one;
    }

protected:
    void resizeEvent(QResizeEvent* e) override
    {
        const int both = m_left->minimumSize().width() + m_box->spacing() + m_right->minimumSize().width();
        m_box->setDirection(e->size().width() >= both ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
        QWidget::resizeEvent(e);
    }

private:
    QBoxLayout* m_box;
    QVBoxLayout* m_left;
    QVBoxLayout* m_right;
};

GameDetailsPage::GameDetailsPage(Services& services, QWidget* parent)
    : QWidget(parent)
    , m_s(services)
    , m_hero(new DetailsHero)
    , m_primary(new Button(tr("Play"), Button::Variant::Primary, Button::Size::Large, QStringLiteral("play")))
    , m_secondary(new Button(tr("Warm up again"), Button::Variant::Secondary, Button::Size::Large, QStringLiteral("bolt")))
    , m_state(new Badge)
    , m_runsWith(new RunsWithSelector(services))
    , m_openFolder(new Button(tr("Open folder"), Button::Variant::Ghost, Button::Size::Small, QStringLiteral("folder")))
    , m_more(new Button({}, Button::Variant::Ghost, Button::Size::Small, QStringLiteral("more")))
    , m_gameCard(new InfoCard(tr("Game"), QStringLiteral("gamepad")))
    , m_cacheCard(new InfoCard(tr("Shader cache"), QStringLiteral("bolt")))
    , m_runCard(new InfoCard(tr("Last run"), QStringLiteral("clock")))
    , m_artCard(new ArtworkCard(services))
    , m_mods(new ModsCard(services, false))
    , m_overrides(new InfoCard(tr("Game settings"), QStringLiteral("gear")))
    , m_settingsSummary(new Label({}, Label::Style::BodyMedium))
    , m_settingsChanged(new Label({}, Label::Style::Small, Theme::Role::Text3))
    , m_settingsNotice(new InfoNote({}, Theme::Tone::Accent))
    , m_profileCard(new InfoCard(tr("Run profile"), QStringLiteral("runner")))
    , m_ownProfile(new Toggle)
    , m_profileEditor(new RunProfileEditor(12))
    , m_profileNote(new Label({}, Label::Style::Caption, Theme::Role::Text3))
{
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    auto* scroll = m_scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    v->addWidget(scroll, 1);
    auto* inner = new QWidget;
    inner->setObjectName(QStringLiteral("scrollContents"));
    auto* centre = new QHBoxLayout(inner);
    centre->setContentsMargins(Metrics::PagePadding, 24, Metrics::PagePadding, 64);
    centre->setSpacing(0);
    auto* column = new QWidget;
    column->setMaximumWidth(Metrics::PageColumnWide);
    centre->addStretch(1);
    centre->addWidget(column, 1000);
    centre->addStretch(1);
    auto* col = new QVBoxLayout(column);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(0);
    col->addWidget(m_hero);

    auto* bar = m_bar = new QWidget;
    bar->setFixedHeight(76);
    auto* bh = new QHBoxLayout(bar);
    bh->setContentsMargins(0, 0, 0, 0);
    bh->setSpacing(8);
    bh->addWidget(m_primary);
    bh->addWidget(m_secondary);
    m_gapAfterActions = new QSpacerItem(12, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    bh->addItem(m_gapAfterActions);
    m_gameCard->setObjectName(QStringLiteral("gameCard"));
    m_cacheCard->setObjectName(QStringLiteral("cacheCard"));
    m_state->setObjectName(QStringLiteral("stateBadge"));
    bh->addWidget(m_state);
    bh->addStretch(1);
    bh->addWidget(m_runsWith);
    m_gapBeforeFolder = new QSpacerItem(4, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    bh->addItem(m_gapBeforeFolder);
    bh->addWidget(m_openFolder);
    connect(m_runsWith, &RunsWithSelector::manageRunners, this, &GameDetailsPage::manageRunners);
    m_more->setToolTip(tr("More"));
    bh->addWidget(m_more);
    col->addWidget(bar);

    auto* cols = new TwoColumns;
    cols->setObjectName(QStringLiteral("detailsColumns"));
    col->addWidget(cols);
    col->addStretch(1);
    QVBoxLayout* left = cols->left();
    left->addWidget(m_gameCard);
    left->addWidget(m_runCard);
    left->addWidget(m_mods);
    auto* modsLink = new Button(tr("Mods page"), Button::Variant::Link, Button::Size::Tiny);
    modsLink->setObjectName(QStringLiteral("manageMods"));
    m_mods->addFooterWidget(modsLink);
    connect(modsLink, &Button::clicked, this, [this] { emit manageMods(m_game.titleId()); });
    left->addWidget(m_artCard);
    left->addStretch(1);
    QVBoxLayout* right = cols->right();
    right->addWidget(m_cacheCard);
    m_cacheCard->setTrailing({new Label(tr("Shared by all games"), Label::Style::Caption, Theme::Role::Text3)});
    m_overrides->setObjectName(QStringLiteral("overridesCard"));
    auto* summary = new QWidget;
    auto* sv = new QVBoxLayout(summary);
    sv->setContentsMargins(18, 14, 18, 16);
    sv->setSpacing(4);
    m_settingsSummary->setObjectName(QStringLiteral("settingsSummary"));
    m_settingsSummary->setWordWrap(true);
    sv->addWidget(m_settingsSummary);
    m_settingsChanged->setWordWrap(true);
    sv->addWidget(m_settingsChanged);
    m_settingsNotice->setObjectName(QStringLiteral("runnerSwitchNotice"));
    m_settingsNotice->hide();
    sv->addSpacing(8);
    sv->addWidget(m_settingsNotice);
    auto* open = new Button(tr("Open game settings"), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("gear"));
    open->setObjectName(QStringLiteral("openGameSettings"));
    sv->addSpacing(6);
    sv->addWidget(open, 0, Qt::AlignLeft);
    m_overrides->body()->addWidget(summary);
    connect(open, &Button::clicked, this, [this] { emit openSettings(m_game); });
    right->addWidget(m_overrides);
    auto* own = new QWidget;
    auto* oh = new QHBoxLayout(own);
    oh->setContentsMargins(0, 0, 0, 0);
    oh->setSpacing(10);
    m_ownProfile->setObjectName(QStringLiteral("ownRunProfile"));
    oh->addWidget(m_ownProfile);
    auto* ownCaption = new Label(tr("Use a custom run profile for this game"), Label::Style::Small);
    ownCaption->setWordWrap(true);
    oh->addWidget(ownCaption, 1);
    auto* profileBody = new QWidget;
    auto* pv = new QVBoxLayout(profileBody);
    pv->setContentsMargins(0, 0, 0, 0);
    pv->setSpacing(8);
    m_profileNote->setWordWrap(true);
    pv->addWidget(m_profileNote);
    pv->addWidget(m_profileEditor);
    m_profileCard->addRow(tr("Custom profile"), own, profileBody);
    right->addWidget(m_profileCard);
    right->addStretch(1);
    scroll->setWidget(inner);

    m_hero->onBack = [this] { emit back(); };
    connect(m_hero->findArt(), &Button::clicked, this, [this] { m_s.covers.refresh(m_game); });
    connect(m_primary, &Button::clicked, this, [this] {
        if (m_primary->property("warmup").toBool())
            emit warmupRequested(m_game);
        else
            requestPlay();
    });
    connect(m_secondary, &Button::clicked, this, [this] {
        if (m_secondary->property("warmup").toBool())
            emit warmupRequested(m_game);
        else
            emit playRequested(m_game);
    });
    connect(m_openFolder, &Button::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(m_game.folder)); });
    connect(m_more, &Button::clicked, this, [this] {
        QMenu menu(this);
        const QString toml = Paths::xclToml(m_game.titleId());
        QAction* openToml = menu.addAction(tr("Open xcl.toml"));
        openToml->setEnabled(QFileInfo::exists(toml));
        QAction* openLogs = menu.addAction(tr("Open logs folder"));
        openLogs->setEnabled(QFileInfo(LaunchErrors::logsFolder(m_game)).isDir());
        QAction* findArt = nullptr;
        if (m_s.covers.canLookUp())
            findArt = menu.addAction(tr("Refresh artwork"));
        menu.addSeparator();
        QAction* share = menu.addAction(tr("Share settings..."));
        QAction* paste = menu.addAction(tr("Paste settings code\tCtrl+Shift+V"));
        QAction* importFile = menu.addAction(tr("Import settings file..."));
        QAction* chosen = menu.exec(m_more->mapToGlobal(QPoint(0, m_more->height() + 4)));
        if (chosen == share)
            SettingsShare::openForGame(window(), m_s, m_game.titleId());
        else if (chosen == paste)
            SettingsImport::fromClipboard(window(), m_s, m_game.titleId());
        else if (chosen == importFile)
            SettingsImport::chooseFile(window(), m_s, m_game.titleId());
        if (chosen == openToml)
            QDesktopServices::openUrl(QUrl::fromLocalFile(toml));
        else if (chosen == openLogs)
            QDesktopServices::openUrl(QUrl::fromLocalFile(LaunchErrors::logsFolder(m_game)));
        else if (chosen && chosen == findArt)
            m_s.covers.refresh(m_game);
    });
    connect(&m_s.gate, &ProcessGate::changed, this, &GameDetailsPage::refresh);
    connect(&m_s.runners, &RunnerManager::stateChanged, this, [this](const QString& id) {
        const RunnerSpec* runner = m_game.isValid() ? m_s.emulator.runnerFor(m_game) : nullptr;
        if (m_game.isValid() && (!runner || id == runner->id))
            refresh();
    });
    connect(&m_s.shaderCache, &ShaderCacheMonitor::changed, this, &GameDetailsPage::refresh);
    connect(&m_s.warmup, &WarmupController::checked, this, [this](const QString& titleId) {
        if (titleId == m_game.titleId())
            refresh();
    });
    connect(&m_s.emulator, &EmulatorController::stateChanged, this, &GameDetailsPage::refresh);
    connect(&m_s.emulator, &EmulatorController::statsChanged, this, &GameDetailsPage::onStats);
    connect(&m_s.emulator, &EmulatorController::exited, this, &GameDetailsPage::onExit);
    connect(&m_s.emulator, &EmulatorController::coreSettingsChanged, this, [this] {
        if (m_game.isValid() && m_s.emulator.game().titleId() == m_game.titleId())
            refreshSettingsSummary();
    });
    connect(&m_s.covers, &CoverArtService::artChanged, this, [this](const QString& id) {
        if (id == m_game.titleId())
            refresh();
    });
    connect(&m_s.settings, &AppSettings::changed, this, [this](const QString& key) {
        if (!m_game.isValid())
            return;
        if (key == QLatin1String(AppSettings::Key::RecentWarmups) || key == QLatin1String(AppSettings::Key::PlayStats)
            || key == QLatin1String(AppSettings::Key::SteamGridDbKey) || key == QLatin1String(AppSettings::Key::RunProfile)
            || key == QLatin1String(AppSettings::Key::GameOverrides))
            refresh();
        else if (key == QLatin1String(AppSettings::Key::DefaultDeviceType) || key == QLatin1String(AppSettings::Key::OverlayDefault)
                 || key == QLatin1String(AppSettings::Key::RunnerOptions) || key == QLatin1String(AppSettings::Key::CoreSettingsSchema))
            refreshSettingsSummary();
    });
    connect(m_ownProfile, &Toggle::toggled, this, [this](bool on) {
        if (on)
            m_s.settings.setGameOverride(m_game.titleId(), QStringLiteral("runProfile"), m_s.settings.runProfile());
        else
            m_s.settings.clearGameOverride(m_game.titleId(), QStringLiteral("runProfile"));
    });
    connect(m_profileEditor, &RunProfileEditor::edited, this, [this](const QStringList& lines) {
        if (m_s.settings.gameRunProfile(m_game.titleId()))
            m_s.settings.setGameOverride(m_game.titleId(), QStringLiteral("runProfile"), lines);
    });
}

void GameDetailsPage::setGame(const Game& game)
{
    if (game.titleId() != m_game.titleId()) {
        m_scroll->verticalScrollBar()->setValue(0);
        m_summaryRunnerId.clear();
        m_settingsNotice->hide();
    }
    m_game = game;
    m_runsWith->setGame(game);
    m_mods->setGame(game);
    refresh();
    if (!m_s.warmup.unwarmed(game.titleId()) && !m_s.warmup.asked(game.titleId()) && !m_s.emulator.isActive())
        m_s.warmup.check(game);
}

void GameDetailsPage::requestPlay()
{
    const Game g = m_game;
    LaunchErrors::confirmPlay(window(), m_s, g, [this, g] { emit playRequested(g); }, [this, g] { emit warmupRequested(g); });
}

void GameDetailsPage::onStats()
{
    const EmulatorController::State st = m_s.emulator.state();
    if (st != EmulatorController::State::Running && st != EmulatorController::State::Paused && st != EmulatorController::State::Booting)
        return;
    const QString id = m_s.emulator.game().titleId();
    if (id != m_runId) {
        m_runId = id;
        m_fpsSum = 0;
        m_fpsSamples = 0;
        m_stalls = 0;
        m_worstMs = 0;
        m_heldPeak = -1;
        m_freeMinMb = -1;
    }
    const EmulatorController::Stats s = m_s.emulator.stats();
    // statsChanged also fires for memory polls and the overlay: sum each protocol sample once
    if (s.sample != 0 && s.sample != m_lastSample) {
        m_lastSample = s.sample;
        if (st == EmulatorController::State::Running && s.fps) {
            m_fpsSum += *s.fps;
            ++m_fpsSamples;
        }
        if (s.stalls)
            m_stalls += *s.stalls;
    }
    if (s.worstMs)
        m_worstMs = qMax(m_worstMs, *s.worstMs);
    if (s.heldBytes > m_heldPeak)
        m_heldPeak = s.heldBytes;
    if (s.ramFreeMb && (m_freeMinMb < 0 || *s.ramFreeMb < m_freeMinMb))
        m_freeMinMb = *s.ramFreeMb;
}

void GameDetailsPage::onExit(const EmulatorController::ExitInfo& info)
{
    using K = EmulatorController::ExitInfo::Kind;
    const QString id = info.game.titleId();
    QString result;
    QString resultKind;
    switch (info.kind) {
    case K::Stopped:
        resultKind = QStringLiteral("stopped");
        result = info.killed ? tr("Stopped by you (forced after 5 s)") : tr("Stopped by you");
        break;
    case K::TitleExit:
        resultKind = QStringLiteral("titleExit");
        result = tr("The game exited");
        break;
    case K::Crash:
        resultKind = QStringLiteral("crash");
        result = tr("Crashed (exit code %1)").arg(Format::exitCode(info.exitCode));
        break;
    case K::DeviceRemoved:
        resultKind = QStringLiteral("deviceRemoved");
        result = tr("GPU device removed");
        break;
    case K::Error:
        resultKind = QStringLiteral("error");
        result = tr("Couldn't start");
        break;
    }
    QVariantMap run{
        {QStringLiteral("result"), result},
        {QStringLiteral("resultKind"), resultKind},
        {QStringLiteral("forcedStop"), info.killed},
        {QStringLiteral("exitCode"), info.exitCode},
        {QStringLiteral("at"), info.at.toUTC().toString(Qt::ISODate)},
        {QStringLiteral("seconds"), info.playedSeconds},
    };
    if (id == m_runId) {
        if (m_fpsSamples > 0)
            run.insert(QStringLiteral("fpsAverage"), m_fpsSum / m_fpsSamples);
        if (m_fpsSamples > 0 || m_stalls > 0)
            run.insert(QStringLiteral("stalls"), m_stalls);
        if (m_heldPeak > 0)
            run.insert(QStringLiteral("heldPeakBytes"), m_heldPeak);
        if (m_freeMinMb >= 0)
            run.insert(QStringLiteral("freeMinMb"), m_freeMinMb);
    }
    m_runId.clear();
    m_s.settings.setLastRun(id, run);
}

void GameDetailsPage::refresh()
{
    if (!m_game.isValid())
        return;
    const Game& g = m_game;
    const QString id = g.titleId();
    const qint64 played = m_s.settings.playSeconds(id);
    const QDateTime last = m_s.settings.lastPlayed(id);
    QStringList meta;
    if (!g.publisher.isEmpty())
        meta << g.publisher;
    if (played > 0)
        meta << tr("%1 played").arg(Format::playTime(played)) << tr("last played %1").arg(lowerFirst(Format::ago(last)));
    else
        meta << tr("Not played");
    m_hero->set(g.title(), meta.join(QStringLiteral(" · ")), m_s.art(id, CoverCache::Kind::Grid), m_s.art(id, CoverCache::Kind::Hero),
                m_s.art(id, CoverCache::Kind::Logo), m_s.covers.canLookUp());
    m_artCard->setGame(g);

    // actions and the shader state
    const QList<WarmupRun> recent = m_s.settings.recentWarmups();
    const ShaderCacheInfo& cache = m_s.shaderCache.snapshot();
    const TitleShaderState state = shownShaderState(m_s.settings, id, recent, cache);
    std::optional<WarmupRun> lastWarmup;
    for (const WarmupRun& r : recent) {
        if (r.titleId == id) {
            lastWarmup = r;
            break;
        }
    }
    const bool playingThis = m_s.emulator.isActive() && m_s.emulator.game().titleId() == id;
    const bool cold = LaunchErrors::shadersCold(m_s, g);
    m_primary->setProperty("warmup", cold && !playingThis);
    m_secondary->setProperty("warmup", !cold || playingThis);
    if (playingThis) {
        m_primary->setText(tr("Return to game"));
        m_primary->setIconName(QStringLiteral("play"));
    } else if (cold) {
        m_primary->setText(tr("Warm up"));
        m_primary->setIconName(QStringLiteral("bolt"));
        m_secondary->setText(tr("Play anyway"));
        m_secondary->setIconName(QStringLiteral("play"));
    } else {
        m_primary->setText(tr("Play"));
        m_primary->setIconName(QStringLiteral("play"));
        m_secondary->setText(state == TitleShaderState::Ready ? tr("Warm up again") : tr("Warm up"));
        m_secondary->setIconName(QStringLiteral("bolt"));
    }
    m_secondary->setVisible(!playingThis && m_s.settings.xsemuWarmup());
    const RunnerSpec* runner = m_s.emulator.runnerFor(g);
    // the bar has one line: the runner's name lives in the tooltip, not in the button (a long
    // VIctory (DexNom) label pushed the badge and the runs-with picker out of the window)
    if (!runner) {
        m_secondary->setVisible(false);
    } else if (!runner->speaksCoreProtocol()) {
        m_secondary->setText(tr("Pre-cache"));
        m_secondary->setIconName(QStringLiteral("bolt"));
        m_secondary->setVisible(!playingThis && !runner->precache.isEmpty());
    }
    QString stateText;
    QString stateDetail; // what the short bar badge means, for its tooltip
    QString cacheState;
    Theme::Tone tone = Theme::Tone::Neutral;
    Theme::Role cacheRole = Theme::Role::Text2;
    switch (state) {
    case TitleShaderState::Ready: stateText = tr("Shaders ready"); cacheState = tr("Ready"); tone = Theme::Tone::Success; cacheRole = Theme::Role::Success; break;
    case TitleShaderState::NeverWarmed: stateText = tr("Never warmed up"); cacheState = tr("Empty"); cacheRole = Theme::Role::Text3; break;
    case TitleShaderState::LastRunIncomplete: stateText = tr("Warm-up needed"); cacheState = tr("Last warm-up stopped part way"); tone = Theme::Tone::Warning; cacheRole = Theme::Role::Warning; break;
    case TitleShaderState::LastRunFailed: stateText = tr("Warm-up failed"); cacheState = tr("Last warm-up failed"); tone = Theme::Tone::Danger; cacheRole = Theme::Role::Danger; break;
    case TitleShaderState::ProfileChanged: stateText = tr("Warm-up needed"); cacheState = tr("Run profile changed since the last warm-up"); tone = Theme::Tone::Warning; cacheRole = Theme::Role::Warning; break;
    case TitleShaderState::Unknown:
        if (m_s.settings.xsemuWarmup()) {
            stateText = tr("Not warmed up here");
            cacheState = tr("Not warmed up from this launcher");
        } else {
            cacheState = tr("Built while the game runs");
        }
        break;
    }
    if (!runner) {
        stateText = tr("No runner");
        stateDetail = tr("Pick a runner for this game in Runs with.");
        tone = Theme::Tone::Warning;
    } else if (!runner->speaksCoreProtocol()) {
        std::optional<WarmupRun> pre;
        for (const WarmupRun& r : recent) {
            if (r.titleId == id && r.runnerId == runner->id) {
                pre = r;
                break;
            }
        }
        const RunnerManager::State installState = m_s.runners.status(runner->id).state;
        if (installState == RunnerManager::State::Installing) {
            stateText = tr("Installing %1").arg(runner->name);
            tone = Theme::Tone::Accent;
        } else if (installState == RunnerManager::State::Failed) {
            stateText = tr("%1 install failed").arg(runner->name);
            tone = Theme::Tone::Danger;
        } else if (!m_s.runners.isRunnable(runner->id)) {
            stateText = tr("%1 not installed").arg(runner->name);
            tone = Theme::Tone::Warning;
        } else if (!runner->supportsPrecache()) {
            // the runner declares no shader pre-cache: say so in the summary badge and in the cache
            // card's State row rather than leaving unexplained gaps where XSEmu Core shows its own
            // warm-up state
            stateText = tr("Precaching unsupported");
            cacheState = tr("Precaching unsupported");
            tone = Theme::Tone::Neutral;
            cacheRole = Theme::Role::Text3;
        } else if (pre && pre->result == WarmupRun::Result::Finished && pre->total > 0) {
            stateText = tr("Cache ready");
            stateDetail = tr("%1 cache ready").arg(runner->name);
            tone = Theme::Tone::Success;
        } else if (pre && pre->result == WarmupRun::Result::Failed) {
            stateText = tr("Pre-cache failed");
            stateDetail = tr("%1 pre-cache failed").arg(runner->name);
            tone = Theme::Tone::Danger;
        } else {
            stateText = tr("Not pre-cached");
            stateDetail = tr("%1 keeps its own cache; run Pre-cache to build it.").arg(runner->name);
            tone = Theme::Tone::Neutral;
        }
    }
    // an older emulator build, or another emulator (or job) holding the PC: Play and Warm-up wait, saying why
    // shown from the gate's last look and the emulator's kept answer, so a refresh starts no process;
    // Play and Warm-up check again before they start anything
    QString heldReason;
    bool tooOld = false;
    if (!playingThis && m_s.gate.isFree()) {
        if (const ProcessGate::External& other = m_s.gate.lastExternal(); other.busy()) {
            heldReason = other.reason();
        } else if (runner && runner->speaksCoreProtocol()) {
            const EmulatorBuild build = EmulatorBuild::cached(m_s.settings.emulatorPath());
            tooOld = build.found && !build.capable;
            if (tooOld)
                heldReason = build.problem();
        }
    }
    const bool held = !heldReason.isEmpty();
    for (Button* b : {m_primary, m_secondary})
        b->setEnabled(!held);
    m_primary->setToolTip(held ? heldReason : QString());
    m_secondary->setToolTip(held ? heldReason
                          : !runner || runner->speaksCoreProtocol() ? QString()
                                                        : tr("Pre-cache with %1").arg(runner->name));
    if (held) {
        stateText = tooOld ? tr("XSEmu Core build too old") : tr("Emulator busy");
        tone = tooOld ? Theme::Tone::Danger : Theme::Tone::Warning;
    }
    m_state->setText(stateText);
    // below the compact width the bar drops the badge: the Shader cache card says the same thing
    applyBarStage(m_barStage); // the badge's text just changed, so its room did too
    m_state->setToolTip(!heldReason.isEmpty() ? heldReason
                          : !stateDetail.isEmpty() ? stateDetail
                          : runner && !runner->speaksCoreProtocol() && !runner->supportsPrecache() ? runner->precacheUnsupportedReason()
                                                                             : QString());
    m_state->setTone(tone);

    // GAME
    m_gameCard->begin();
    m_gameCard->addText(tr("Version"), g.version.isEmpty() ? tr("Unknown") : g.version);
    m_gameCard->addText(tr("Publisher"), g.publisher.isEmpty() ? tr("Unknown") : g.publisher);
    m_gameCard->addText(tr("Install size"), g.sizeBytes < 0 ? tr("Not measured") : Format::bytes(g.sizeBytes));
    if (!m_gameCard->reuse(tr("Folder"), {})) {
        auto* box = new QWidget;
        auto* h = new QHBoxLayout(box);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        m_folderPath = new ElidedLabel({}, Label::Style::Mono, Theme::Role::Text);
        m_folderPath->setFont(Theme::mono(12));
        h->addWidget(m_folderPath, 1);
        auto* show = new Button(tr("Show"), Button::Variant::Ghost, Button::Size::Tiny);
        connect(show, &Button::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(m_game.folder)); });
        h->addWidget(show);
        m_gameCard->addRow(tr("Folder"), box);
    }
    m_folderPath->setFullText(QDir::toNativeSeparators(g.folder));
    m_gameCard->end();

    // SHADER CACHE (machine-wide; per title only what this launcher's warm-ups recorded)
    m_cacheCard->begin();
    m_cacheCard->addText(tr("State"), cacheState, cacheRole);
    if (lastWarmup && lastWarmup->total > 0)
        m_cacheCard->addText(tr("Pipelines"), tr("%1 of %2 built · %3 failed")
                                                  .arg(Format::count(lastWarmup->done - lastWarmup->failed), Format::count(lastWarmup->total), Format::count(lastWarmup->failed)));
    else
        m_cacheCard->addText(tr("Pipelines"), cache.pipelines >= 0 ? tr("%1 recorded on this PC").arg(Format::count(cache.pipelines)) : tr("0 cached"));
    m_cacheCard->addText(tr("Last warm-up"), lastWarmup ? QStringLiteral("%1 · %2").arg(when(lastWarmup->finishedAt), lastWarmup->tookS >= 60 ? minutes(qint64(lastWarmup->tookS)) : Format::shortDuration(lastWarmup->tookS))
                                                        : tr("Never"));
    m_cacheCard->end();

    // LAST RUN
    m_runCard->begin();
    const QVariantMap run = m_s.settings.lastRun(id);
    const QString log = QFileInfo::exists(Paths::xclLog(id)) ? Paths::xclLog(id) : QString();
    if (log != m_runLog) {
        m_runLog = log;
        QList<QWidget*> trailing;
        if (!log.isEmpty()) {
            auto* open = new Button(tr("Open log"), Button::Variant::Link, Button::Size::Tiny);
            connect(open, &Button::clicked, this, [log] { QDesktopServices::openUrl(QUrl::fromLocalFile(log)); });
            trailing << open;
        }
        m_runCard->setTrailing(trailing);
    }
    if (run.isEmpty()) {
        m_runCard->addText(tr("Result"), played > 0 ? tr("Not recorded") : tr("Not played yet"), Theme::Role::Text3);
    } else {
        const QString kind = run.value(QStringLiteral("resultKind")).toString();
        QString resultText;
        if (kind == QLatin1String("stopped"))
            resultText = run.value(QStringLiteral("forcedStop")).toBool() ? tr("Stopped by you (forced after 5 s)") : tr("Stopped by you");
        else if (kind == QLatin1String("titleExit"))
            resultText = tr("The game exited");
        else if (kind == QLatin1String("crash"))
            resultText = tr("Crashed (exit code %1)").arg(Format::exitCode(run.value(QStringLiteral("exitCode")).toInt()));
        else if (kind == QLatin1String("deviceRemoved"))
            resultText = tr("GPU device removed");
        else if (kind == QLatin1String("error"))
            resultText = tr("Couldn't start");
        else
            resultText = run.value(QStringLiteral("result")).toString();
        m_runCard->addText(tr("Result"), resultText);
        const QDateTime at = QDateTime::fromString(run.value(QStringLiteral("at")).toString(), Qt::ISODate);
        const qint64 secs = run.value(QStringLiteral("seconds")).toLongLong();
        m_runCard->addText(tr("When"), secs > 0 ? tr("%1 · ran %2").arg(when(at), minutes(secs)) : when(at));
        if (run.contains(QStringLiteral("fpsAverage"))) {
            const qint64 stalls = run.value(QStringLiteral("stalls")).toLongLong();
            m_runCard->addText(tr("Frame rate"), tr("%1 fps average · %2")
                                                     .arg(qRound(run.value(QStringLiteral("fpsAverage")).toDouble()))
                                                     .arg(stalls == 1 ? tr("1 stall over 100 ms") : tr("%1 stalls over 100 ms").arg(stalls)));
        }
        QStringList ram;
        if (run.contains(QStringLiteral("heldPeakBytes")))
            ram << tr("%1 held").arg(Format::gigabytes(run.value(QStringLiteral("heldPeakBytes")).toLongLong()));
        if (run.contains(QStringLiteral("freeMinMb")))
            ram << tr("%1 free at lowest").arg(Format::gigabytesFromMb(run.value(QStringLiteral("freeMinMb")).toLongLong()));
        if (!ram.isEmpty())
            m_runCard->addText(tr("Peak RAM"), ram.join(QStringLiteral(" · ")));
    }
    m_runCard->end();

    refreshSettingsSummary();
    refreshRunProfile();
}

void GameDetailsPage::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    // The bar keeps one line and nothing clips, whatever the font metrics: each control on it gives
    // up its label for its icon in turn until the bar's own minimum fits the width the page has, and
    // gets the labels back when there is room. The runs-with picker is the thing that needs the room.
    const int budget = qMin(width() - 2 * Metrics::PagePadding, Metrics::PageColumnWide);
    int stage = 0;
    applyBarStage(0);
    while (stage < 4 && m_bar->layout()->minimumSize().width() > budget)
        applyBarStage(++stage);
}

void GameDetailsPage::applyBarStage(int stage)
{
    m_barStage = stage;
    m_openFolder->setCompact(stage >= 1);
    m_secondary->setCompact(stage >= 2);
    m_bar->layout()->setSpacing(stage >= 3 ? 4 : 8);
    m_gapAfterActions->changeSize(stage >= 4 ? 0 : 12, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    m_gapBeforeFolder->changeSize(stage >= 4 ? 0 : 4, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    // The state badge is the page's summary of the game, so it goes only on a page narrow enough
    // that the bar cannot hold it — its own rule, not one of the stages above.
    m_state->setVisible(!m_state->text().isEmpty() && width() >= 900);
    m_bar->layout()->invalidate();
    m_bar->layout()->activate();
}

void GameDetailsPage::refreshRunProfile()
{
    if (!m_game.isValid())
        return;
    const std::optional<QStringList> own = m_s.settings.gameRunProfile(m_game.titleId());
    {
        const QSignalBlocker quiet(m_ownProfile);
        m_ownProfile->setChecked(own.has_value());
    }
    m_profileEditor->setVisible(own.has_value());
    if (own)
        m_profileEditor->setLines(*own);
    const qsizetype global = m_s.settings.runProfile().size();
    const RunnerSpec* runner = m_s.emulator.runnerFor(m_game);
    const QString applies = own ? tr("Play and Warm-up for %1 use this profile instead of the one in Settings.").arg(m_game.title())
                                : tr("Play and Warm-up use the profile in Settings, Run profile (%1).")
                                      .arg(global == 1 ? tr("1 variable") : tr("%1 variables").arg(global));
    m_profileNote->setText(runner && runner->speaksCoreProtocol() ? applies : applies + tr(" Runners keep their own environment, so it does not apply to them."));
}

// The Game settings card: how many settings this game changed, the runner, the names of the changed
// ones, and after a Runs with change the note on what carried over. Its button opens Game settings.
void GameDetailsPage::refreshSettingsSummary()
{
    if (!m_game.isValid())
        return;
    const QString id = m_game.titleId();
    const RunnerSpec* runner = m_s.emulator.runnerFor(m_game);
    const QString runnerId = runner ? runner->id : QString();
    if (!m_summaryRunnerId.isEmpty() && runner && runnerId != m_summaryRunnerId) {
        const RunnerSpec* before = m_s.runners.spec(m_summaryRunnerId);
        const QString body = before ? GameOverrides::switchNotice(GameOverrides::runnerSwitch(m_s.settings, id, before, runner), before->name, runner->name)
                                    : QString();
        m_settingsNotice->setText(tr("Switched to %1. %2").arg(runner->name, body));
        m_settingsNotice->setVisible(!body.isEmpty());
    }
    m_summaryRunnerId = runnerId;

    QStringList changed;
    for (const GameOverrides::Row& row : GameOverrides::rows(m_s.settings, id, runner)) {
        if (row.overridden())
            changed << row.label;
    }
    const QString count = changed.isEmpty() ? tr("No changes") : tr("%1 changed").arg(changed.size());
    m_settingsSummary->setText(runner ? tr("%1 \u00B7 Runs with %2").arg(count, runner->name) : tr("%1 \u00B7 No runner picked").arg(count));
    QString names;
    if (changed.size() > 4)
        names = tr("%1 and %2 more").arg(changed.mid(0, 3).join(QStringLiteral(", "))).arg(changed.size() - 3);
    else if (changed.size() > 1)
        names = tr("%1 and %2").arg(changed.mid(0, changed.size() - 1).join(QStringLiteral(", ")), changed.last());
    else
        names = changed.value(0);
    m_settingsChanged->setText(changed.isEmpty() ? tr("Every setting is at its default for this game.") : names);
}
