#include "Sidebar.h"

#include "app/Services.h"
#include "core/Format.h"
#include "theme/Theme.h"
#include "widgets/CoverThumb.h"
#include "widgets/Motion.h"
#include "widgets/PixelBar.h"
#include "widgets/Icon.h"
#include "widgets/NavItem.h"
#include "widgets/Text.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

#include <functional>

// The game that holds the XSEmu slot: cover, title and what it is doing. Click to go back to it.
class NowPlayingCard : public QWidget {
public:
    explicit NowPlayingCard(Sidebar* sidebar)
        : QWidget(sidebar)
        , m_hover(new Tween(this))
        , m_sidebar(sidebar)
    {
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
    }
    QSize sizeHint() const override { return {200, 56}; }
    void set(const QString& title, const QString& status, Theme::Tone tone, const QPixmap& art)
    {
        m_title = title;
        m_status = status;
        m_tone = tone;
        m_art = art;
        update();
    }

protected:
    void enterEvent(QEnterEvent*) override { m_hover->to(1); }
    void leaveEvent(QEvent*) override { m_hover->to(0); }
    void paintEvent(QPaintEvent*) override
    {
        const Palette& c = Theme::instance().palette();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF r = QRectF(0, 0, width(), 56).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(c.raised, 1));
        p.setBrush(Theme::withAlpha(c.hover, m_hover->value()));
        p.drawRoundedRect(r, 10, 10);
        const QRectF thumb(12, 12, 26, 32);
        CoverThumb::paint(p, thumb, m_art, m_title, 4);
        p.setFont(Theme::font(13, 500));
        p.setPen(c.text);
        const int textX = 50;
        const int room = width() - textX - 12;
        p.drawText(QRectF(textX, 10, room, 18), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(m_title, Qt::ElideRight, room));
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::toneColor(m_tone));
        p.drawEllipse(QRectF(textX, 34, 6, 6));
        p.setFont(Theme::font(12));
        p.setPen(c.text2);
        p.drawText(QRectF(textX + 12, 28, room - 12, 18), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(m_status, Qt::ElideRight, room - 12));
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint()))
            emit m_sidebar->nowPlayingClicked();
    }

private:
    Tween* m_hover;
    Sidebar* m_sidebar;
    QString m_title;
    QString m_status;
    Theme::Tone m_tone = Theme::Tone::Success;
    QPixmap m_art;
};

// The background task (a warm-up or a runner install): what it is, its percent and a small pixel bar.
class TaskCard : public QWidget {
public:
    explicit TaskCard(QWidget* parent)
        : QWidget(parent)
        , m_label(new Label({}, Label::Style::Small))
        , m_percent(new Label({}, Label::Style::Number, Theme::Role::AccentText))
        , m_bar(new PixelBar(PixelBar::Size::Small))
        , m_hover(new Tween(this))
    {
        setCursor(Qt::PointingHandCursor);
        auto* v = new QVBoxLayout(this);
        v->setContentsMargins(12, 11, 12, 13);
        v->setSpacing(9);
        auto* top = new QHBoxLayout;
        top->setSpacing(8);
        top->addWidget(m_label, 1);
        top->addWidget(m_percent);
        v->addLayout(top);
        v->addWidget(m_bar);
        m_bar->setLive(true);
        connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
    }
    void set(const QString& label, double fraction, Page target, Theme::Role role = Theme::Role::AccentText)
    {
        m_label->setText(label);
        m_percent->setRole(role);
        m_percent->setText(fraction >= 0 ? QStringLiteral("%1%").arg(qRound(fraction * 100)) : QString());
        m_bar->setFraction(qMax(0.0, fraction));
        m_bar->setColor(Theme::color(role == Theme::Role::AccentText ? Theme::Role::Accent : role));
        m_bar->setLive(role == Theme::Role::AccentText);
        m_target = target;
    }
    std::function<void(Page)> onClick;

protected:
    void enterEvent(QEnterEvent*) override { m_hover->to(1); }
    void leaveEvent(QEvent*) override { m_hover->to(0); }
    void paintEvent(QPaintEvent*) override
    {
        const Palette& c = Theme::instance().palette();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(c.raised, 1));
        p.setBrush(Theme::withAlpha(c.hover, m_hover->value()));
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint()) && onClick)
            onClick(m_target);
    }

private:
    Label* m_label;
    Label* m_percent;
    PixelBar* m_bar;
    Tween* m_hover;
    Page m_target = Page::Warmup;
};

namespace {

// The console line's dot.
class LiveDot : public QWidget {
public:
    LiveDot()
    {
        setFixedSize(6, 6);
        connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::color(Theme::Role::Success));
        p.drawEllipse(QRectF(rect()));
    }
};

// A quiet group label between destinations ("Build", "App").
Label* groupLabel(const QString& text)
{
    auto* l = new Label(text, Label::Style::Caption, Theme::Role::Text3);
    l->setContentsMargins(8, 20, 0, 4);
    return l;
}

// The 20 px icon button in the sidebar's header.
class HeaderButton : public QAbstractButton {
public:
    HeaderButton(const QString& icon, const QString& tip)
        : m_icon(icon)
        , m_hover(new Tween(this))
    {
        setFixedSize(26, 26);
        setCursor(Qt::PointingHandCursor);
        setToolTip(tip);
        setFocusPolicy(Qt::TabFocus);
    }

protected:
    void enterEvent(QEnterEvent*) override { m_hover->to(1); }
    void leaveEvent(QEvent*) override { m_hover->to(0); }
    void paintEvent(QPaintEvent*) override
    {
        const Palette& c = Theme::instance().palette();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::withAlpha(c.raised, m_hover->value()));
        p.drawRoundedRect(QRectF(rect()), 7, 7);
        if (hasFocus() && m_keyFocus) {
            p.setPen(QPen(c.accent, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75), 7, 7);
        }
        Icon::paint(p, QRectF(rect()), m_icon, Motion::mix(c.text2, c.text, m_hover->value()), 17);
    }
    // the ring is for keyboard focus only: the window handing the button its first focus shows none
    void focusInEvent(QFocusEvent* e) override
    {
        m_keyFocus = e->reason() == Qt::TabFocusReason || e->reason() == Qt::BacktabFocusReason;
        QAbstractButton::focusInEvent(e);
        update();
    }
    void focusOutEvent(QFocusEvent* e) override
    {
        QAbstractButton::focusOutEvent(e);
        update();
    }

private:
    QString m_icon;
    Tween* m_hover;
    bool m_keyFocus = false;
};

}

Sidebar::Sidebar(Services& services, QWidget* parent)
    : QWidget(parent)
    , m_s(services)
    , m_library(new NavItem(QStringLiteral("Library"), QStringLiteral("library")))
    , m_warmup(new NavItem(QStringLiteral("Warm-up"), QStringLiteral("bolt")))
    , m_runners(new NavItem(QStringLiteral("Runners"), QStringLiteral("runner")))
    , m_saves(new NavItem(QStringLiteral("Saves"), QStringLiteral("save")))
    , m_mods(new NavItem(QStringLiteral("Mods"), QStringLiteral("mods")))
    , m_settings(new NavItem(QStringLiteral("Settings"), QStringLiteral("gear")))
    , m_task(new TaskCard(this))
    , m_now(new NowPlayingCard(this))
    , m_console(new Label({}, Label::Style::SmallMedium))
    , m_network(new Label({}, Label::Style::Small, Theme::Role::Text2))
{
    setFixedWidth(Metrics::Sidebar);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(12, 4, 13, 0);
    v->setSpacing(2);

    auto* brand = new QHBoxLayout;
    brand->setContentsMargins(8, 0, 2, 0);
    brand->setSpacing(10);
    brand->addWidget(new BrandMark(20));
    auto* name = new Label(QStringLiteral("XSEmu"), Label::Style::Title);
    const auto nameFont = [name] { name->setFont(Theme::font(15, 600, -0.013)); };
    nameFont();
    connect(&Theme::instance(), &Theme::changed, name, nameFont);
    brand->addWidget(name);
    brand->addStretch(1);
    auto* search = new HeaderButton(QStringLiteral("search"), QStringLiteral("Search games (Ctrl+K)"));
    search->setObjectName(QStringLiteral("sidebarSearch"));
    brand->addWidget(search);
    auto* brandRow = new QWidget;
    brandRow->setFixedHeight(32);
    brandRow->setLayout(brand);
    v->addWidget(brandRow);
    v->addSpacing(22);

    auto* group = new QButtonGroup(this);
    group->setExclusive(true);
    v->addWidget(m_library);
    v->addWidget(m_saves);
    v->addWidget(m_mods);
    v->addWidget(groupLabel(QStringLiteral("Build")));
    v->addWidget(m_warmup);
    v->addWidget(m_runners);
    v->addWidget(groupLabel(QStringLiteral("App")));
    v->addWidget(m_settings);
    for (NavItem* item : {m_library, m_saves, m_mods, m_warmup, m_runners, m_settings})
        group->addButton(item);
    new NavHighlight(group, this);
    connect(search, &QAbstractButton::clicked, this, &Sidebar::searchRequested);
    connect(m_library, &NavItem::clicked, this, [this] { emit navigate(Page::Library); });
    connect(m_warmup, &NavItem::clicked, this, [this] { emit navigate(Page::Warmup); });
    connect(m_runners, &NavItem::clicked, this, [this] { emit navigate(Page::Runners); });
    connect(m_saves, &NavItem::clicked, this, [this] { emit navigate(Page::Saves); });
    connect(m_mods, &NavItem::clicked, this, [this] { emit navigate(Page::Mods); });
    connect(m_settings, &NavItem::clicked, this, [this] { emit navigate(Page::Settings); });
    connect(&m_s.runners, &RunnerManager::changed, this, &Sidebar::refresh);
    m_task->onClick = [this](Page page) { emit navigate(page); };

    v->addStretch(1);
    auto* foot = new QVBoxLayout;
    foot->setContentsMargins(0, 0, 0, 12);
    foot->setSpacing(8);
    foot->addWidget(m_now);
    foot->addWidget(m_task);
    v->addLayout(foot);
    m_now->hide();
    m_task->hide();

    // the console line: full bleed under a hairline
    auto* console = new QWidget;
    console->setObjectName(QStringLiteral("sidebarConsole"));
    console->setFixedHeight(44);
    auto* ch = new QHBoxLayout(console);
    ch->setContentsMargins(8, 0, 0, 0);
    ch->setSpacing(8);
    auto* dot = new LiveDot;
    ch->addWidget(dot);
    ch->addWidget(m_console);
    ch->addWidget(m_network);
    ch->addStretch(1);
    v->addWidget(console);
    m_library->setChecked(true);
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
    connect(&m_s.library, &Library::gamesChanged, this, &Sidebar::refresh);
    connect(&m_s.gate, &ProcessGate::changed, this, &Sidebar::refresh);
    connect(&m_s.emulator, &EmulatorController::stateChanged, this, &Sidebar::refresh);
    connect(&m_s.emulator, &EmulatorController::statsChanged, this, &Sidebar::refresh);
    connect(&m_s.warmup, &WarmupController::stateChanged, this, &Sidebar::refresh);
    connect(&m_s.warmup, &WarmupController::progressChanged, this, &Sidebar::refresh);
    connect(&m_s.settings, &AppSettings::changed, this, &Sidebar::refresh);
    connect(&m_s.covers, &CoverArtService::artChanged, this, &Sidebar::refresh);
    connect(&m_s.updates, &UpdateService::changed, this, &Sidebar::refresh);
    refresh();
}

void Sidebar::setCurrent(Page page)
{
    switch (page) {
    case Page::Library:
    case Page::GameDetails:
    case Page::GameSettings:
        m_library->setChecked(true);
        break;
    case Page::Runners:
        m_runners->setChecked(true);
        break;
    case Page::Warmup:
        m_warmup->setChecked(true);
        break;
    case Page::Saves:
        m_saves->setChecked(true);
        break;
    case Page::Mods:
        m_mods->setChecked(true);
        break;
    case Page::Settings:
        m_settings->setChecked(true);
        break;
    }
}

void Sidebar::refresh()
{
    m_library->setTrailingText(QString::number(m_s.library.games().size()));

    if (m_s.warmup.state() == WarmupController::State::PausedForRam) {
        m_warmup->setTrailingText(QStringLiteral("Paused"), Theme::Role::Warning);
    } else if (m_s.warmup.isActive()) {
        const WarmupController::Progress pr = m_s.warmup.progress();
        m_warmup->setTrailingText(QStringLiteral("%1%").arg(qRound(pr.phaseFraction() * 100)), Theme::Role::AccentText);
    } else if (m_s.warmup.state() == WarmupController::State::Failed) {
        m_warmup->setTrailingText(QStringLiteral("Failed"), Theme::Role::Danger);
    } else if (m_s.gate.owner() == ProcessGate::Owner::Game) {
        m_warmup->setTrailingIcon(QStringLiteral("lock"));
    } else {
        m_warmup->setTrailingText({});
    }

    // Runners: the install in progress, else how many curated pins are newer than what is installed
    if (const QString busy = m_s.runners.busyId(); !busy.isEmpty()) {
        const RunnerManager::Progress p = m_s.runners.status(busy).progress;
        m_runners->setTrailingText(p.total > 0 && p.done >= 0 ? QStringLiteral("%1%").arg(qRound(100.0 * double(p.done) / double(p.total))) : QStringLiteral("Installing"),
                                   Theme::Role::AccentText);
    } else {
        int updates = 0;
        for (const RunnerSpec& r : Runners::curated())
            updates += m_s.runners.status(r.id).state == RunnerManager::State::UpdateAvailable ? 1 : 0;
        m_runners->setTrailingText(updates == 0 ? QString() : updates == 1 ? QStringLiteral("1 update") : QStringLiteral("%1 updates").arg(updates), Theme::Role::AccentText);
    }

    // Settings: a launcher or Core update the update check found
    const UpdateService::Status updates = m_s.updates.status();
    m_settings->setTrailingText(updates.updateAvailable() ? QStringLiteral("Update") : QString(), Theme::Role::AccentText);

    // the background task: a warm-up, else a runner install
    if (m_s.warmup.isActive()) {
        const WarmupController::Progress pr = m_s.warmup.progress();
        const bool paused = m_s.warmup.state() == WarmupController::State::PausedForRam;
        const bool runner = !pr.runnerId.isEmpty();
        const double f = runner ? (pr.total > 0 ? qMin(1.0, double(pr.done) / double(pr.total)) : -1) : pr.phaseFraction();
        m_task->set(paused ? QStringLiteral("Paused at the RAM floor") : runner ? QStringLiteral("Pre-caching") : QStringLiteral("Warming up"),
                    f, Page::Warmup, paused ? Theme::Role::Warning : Theme::Role::AccentText);
        Motion::reveal(m_task, true);
    } else if (const QString busy = m_s.runners.busyId(); !busy.isEmpty()) {
        const RunnerManager::Progress pr = m_s.runners.status(busy).progress;
        const RunnerSpec* spec = m_s.runners.spec(busy);
        m_task->set(QStringLiteral("%1 %2").arg(pr.step.isEmpty() ? QStringLiteral("Installing") : pr.step, spec ? spec->name : QString()).trimmed(),
                    pr.total > 0 && pr.done >= 0 ? double(pr.done) / double(pr.total) : -1, Page::Runners);
        Motion::reveal(m_task, true);
    } else {
        Motion::reveal(m_task, false);
    }

    const EmulatorController::State st = m_s.emulator.state();
    const bool playing = st != EmulatorController::State::Idle;
    Motion::reveal(m_now, playing);
    if (playing) {
        const Game g = m_s.emulator.game();
        const qint64 held = m_s.emulator.stats().heldBytes;
        QString status;
        Theme::Tone tone = Theme::Tone::Success;
        switch (st) {
        case EmulatorController::State::Booting:
            status = QStringLiteral("Starting");
            tone = Theme::Tone::Accent;
            break;
        case EmulatorController::State::Running:
            status = m_s.emulator.runner().speaksCoreProtocol() ? QStringLiteral("Playing") : QStringLiteral("Running · own window");
            if (!m_s.emulator.runner().speaksCoreProtocol())
                tone = Theme::Tone::Accent;
            break;
        case EmulatorController::State::Paused:
            status = QStringLiteral("Paused");
            tone = Theme::Tone::Warning;
            break;
        case EmulatorController::State::Stopping:
            status = QStringLiteral("Stopping");
            tone = Theme::Tone::Neutral;
            break;
        case EmulatorController::State::Idle:
            break;
        }
        if (held > 0)
            status += QStringLiteral(" · %1 held").arg(Format::gigabytes(held));
        m_now->set(g.title(), status, tone, m_s.art(g.titleId(), CoverCache::Kind::Grid));
    }

    m_console->setText(Services::consoleName(m_s.settings.defaultDeviceType()));
    m_network->setText(m_s.settings.offline() ? QStringLiteral("Offline") : QStringLiteral("Online"));
}

void Sidebar::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), Theme::color(Theme::Role::Panel));
    p.fillRect(QRect(width() - 1, 0, 1, height()), Theme::color(Theme::Role::Divider));
    if (const auto* console = findChild<QWidget*>(QStringLiteral("sidebarConsole")))
        p.fillRect(QRect(0, console->y(), width() - 1, 1), Theme::color(Theme::Role::Divider));
}
