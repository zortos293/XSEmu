#include "Sections.h"
#include "SettingsKit.h"

#include "app/Services.h"
#include "core/Format.h"
#include "core/LaunchConfig.h"
#include "core/Paths.h"
#include "widgets/Button.h"
#include "widgets/CoverThumb.h"
#include "widgets/Icon.h"
#include "widgets/InfoNote.h"
#include "widgets/SegmentedControl.h"
#include "widgets/Shell.h"
#include "widgets/Text.h"
#include "widgets/Toggle.h"

#include <QDesktopServices>
#include <QDir>
#include <QHBoxLayout>
#include <QPainter>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace {

struct Dump {
    QString titleDir;
    QFileInfo file;
};

// Every dump XCL_FULL_DUMP left: <data root>\<title>\logs\dumps\xcl-{full|small}-<pid>.dmp, newest first.
QList<Dump> findDumps()
{
    QList<Dump> out;
    const QDir root(Paths::dataRoot());
    for (const QString& title : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir dumps(LaunchConfig::crashDumpDir(title));
        for (const QFileInfo& fi : dumps.entryInfoList({QStringLiteral("*.dmp")}, QDir::Files))
            out.append({title, fi});
    }
    std::sort(out.begin(), out.end(), [](const Dump& a, const Dump& b) { return a.file.lastModified() > b.file.lastModified(); });
    return out;
}

QString when(const QDateTime& t)
{
    const QDate today = QDate::currentDate();
    const QString time = t.toString(QStringLiteral("HH:mm"));
    if (t.date() == today)
        return QStringLiteral("Today ") + time;
    if (t.date() == today.addDays(-1))
        return QStringLiteral("Yesterday ") + time;
    return t.toString(QStringLiteral("d MMM yyyy HH:mm"));
}

// A 32 px rounded tile with a glyph, tinted by tone (a crash report's warning sign).
class GlyphTile : public QWidget {
public:
    GlyphTile(QString icon, Theme::Tone tone)
        : m_icon(std::move(icon))
        , m_tone(tone)
    {
        setFixedSize(32, 32);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::toneSoft(m_tone));
        p.drawRoundedRect(QRectF(rect()), 9, 9);
        Icon::paint(p, QRectF(rect()), m_icon, Theme::toneColor(m_tone), 16);
    }

private:
    QString m_icon;
    Theme::Tone m_tone;
};

// One line of a list in a panel: a leading picture, a title over a muted line, trailing buttons; a
// hairline above all but the first.
QWidget* listRow(QWidget* leading, const QString& title, const QString& line, Theme::Role lineRole, const QList<QWidget*>& trailing, bool first)
{
    auto* row = new QWidget;
    auto* v = new QVBoxLayout(row);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    if (!first)
        v->addWidget(Panel::rule());
    auto* h = new QHBoxLayout;
    h->setContentsMargins(16, 10, 16, 10);
    h->setSpacing(12);
    h->addWidget(leading, 0, Qt::AlignVCenter);
    auto* text = new QVBoxLayout;
    text->setSpacing(2);
    text->addWidget(new ElidedLabel(title, Label::Style::SmallStrong, Theme::Role::Text, Qt::ElideRight));
    auto* sub = new ElidedLabel(line, Label::Style::Caption, lineRole, Qt::ElideRight);
    text->addWidget(sub);
    h->addLayout(text, 1);
    for (QWidget* w : trailing)
        h->addWidget(w, 0, Qt::AlignVCenter);
    v->addLayout(h);
    return row;
}

Label* emptyLine(const QString& text)
{
    auto* l = new Label(text, Label::Style::Small, Theme::Role::Text3);
    l->setWordWrap(true);
    l->setContentsMargins(20, 16, 20, 16);
    return l;
}

void clear(QVBoxLayout* l)
{
    while (QLayoutItem* item = l->takeAt(0)) {
        delete item->widget();
        delete item;
    }
}

}

// The logs XSEmu Core writes for each game (<data root>\<title>\logs\xcl.log and the run before it,
// crates/xcl/src/config.rs Boot::logs_dir), how much it writes (log_level, a launcher default put
// into each title's xcl.toml at launch) and the crash reports (XCL_FULL_DUMP=<title>\logs\dumps in the
// game's environment, LaunchConfig).
QWidget* SettingsSections::logs(Services& s)
{
    const SettingsKit::Section sec = SettingsKit::makeSection(
        QStringLiteral("Logs & crash reports"), QStringLiteral("What XSEmu Core wrote while your games ran. Everything stays on this PC; nothing is uploaded."));

    // one row per game: its newest log, opened in a click
    sec.caps(QStringLiteral("Game logs"));
    auto* openAll = new Button(QStringLiteral("Open logs folder"), Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("folder"));
    QObject::connect(openAll, &Button::clicked, openAll, [] {
        QDir().mkpath(Paths::dataRoot());
        QDesktopServices::openUrl(QUrl::fromLocalFile(Paths::dataRoot()));
    });
    qobject_cast<Shell*>(sec.panel()->parentWidget()->parentWidget())->addHeaderWidget(openAll);
    auto* games = new QWidget;
    auto* gv = new QVBoxLayout(games);
    gv->setContentsMargins(0, 0, 0, 0);
    gv->setSpacing(0);
    sec.panel()->addWidget(games);
    sec.add(new InfoNote(QStringLiteral("XSEmu Core keeps the newest log of each game and the one from the run before it.")));
    const auto refreshGames = [&s, gv] {
        clear(gv);
        const QList<Game> list = s.library.games();
        if (list.isEmpty())
            gv->addWidget(emptyLine(QStringLiteral("Add a game folder and each game's log shows up here after it runs.")));
        bool first = true;
        for (const Game& g : list) {
            const QFileInfo log(Paths::xclLog(g.titleId()));
            auto* cover = new CoverThumb(QSize(26, 36));
            cover->setCover(s.art(g.titleId(), CoverCache::Kind::Grid), g.title());
            QList<QWidget*> trailing;
            if (log.exists()) {
                auto* open = new Button(QStringLiteral("Open log"), Button::Variant::Secondary, Button::Size::Tiny);
                const QString file = log.absoluteFilePath();
                QObject::connect(open, &Button::clicked, open, [file] { QDesktopServices::openUrl(QUrl::fromLocalFile(file)); });
                auto* folder = new Button({}, Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("folder"));
                folder->setToolTip(QStringLiteral("Show in folder"));
                const QString dir = log.absolutePath();
                QObject::connect(folder, &Button::clicked, folder, [dir] { QDesktopServices::openUrl(QUrl::fromLocalFile(dir)); });
                trailing << open << folder;
            }
            const QString line = log.exists() ? QStringLiteral("xcl.log  ·  %1  ·  %2").arg(when(log.lastModified()), Format::bytes(log.size()))
                                              : QStringLiteral("No log yet. XSEmu Core writes one the first time the game runs.");
            gv->addWidget(listRow(cover, g.title(), line, Theme::Role::Text3, trailing, std::exchange(first, false)));
        }
    };

    // how much it writes
    sec.caps(QStringLiteral("Detail"));
    auto* detail = new SegmentedControl({QStringLiteral("Normal"), QStringLiteral("Verbose")});
    detail->setCurrentIndex(s.settings.xclDefault(QStringLiteral("log_level")).toString() == QLatin1String("debug") ? 1 : 0);
    QObject::connect(detail, &SegmentedControl::currentChanged, sec.page, [&s](int i) {
        s.settings.setXclDefault(QStringLiteral("log_level"), i == 1 ? QStringLiteral("debug") : QStringLiteral("info"));
    });
    sec.row(QStringLiteral("Log detail"), QStringLiteral("Verbose adds debug lines, for a bug report. Logs grow much faster."), detail);

    // crash reports: the switch, then the reports themselves
    sec.caps(QStringLiteral("Crash reports"));
    auto* dumpsOn = new Toggle;
    dumpsOn->setChecked(s.settings.crashDumps());
    QObject::connect(dumpsOn, &Toggle::toggled, &s.settings, &AppSettings::setCrashDumps);
    sec.row(QStringLiteral("Write a crash report when a game crashes"),
            QStringLiteral("A minidump of the game, saved next to the log of that run."), dumpsOn);
    auto* crashes = new QWidget;
    auto* cv = new QVBoxLayout(crashes);
    cv->setContentsMargins(0, 0, 0, 0);
    cv->setSpacing(0);
    sec.panel()->addWidget(Panel::rule());
    sec.panel()->addWidget(crashes);
    const auto refreshCrashes = [&s, cv] {
        clear(cv);
        const QList<Dump> dumps = findDumps();
        if (dumps.isEmpty())
            cv->addWidget(emptyLine(QStringLiteral("No crashes so far.")));
        bool first = true;
        for (const Dump& d : dumps.mid(0, 10)) {
            QString title = d.titleDir;
            for (const Game& g : s.library.games()) {
                if (g.titleId() == d.titleDir)
                    title = g.title();
            }
            auto* show = new Button(QStringLiteral("Show in folder"), Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("folder"));
            const QString dir = d.file.absolutePath();
            QObject::connect(show, &Button::clicked, show, [dir] { QDesktopServices::openUrl(QUrl::fromLocalFile(dir)); });
            const QString kind = d.file.fileName().contains(QLatin1String("-full-")) ? QStringLiteral("Full dump") : QStringLiteral("Small dump");
            cv->addWidget(listRow(new GlyphTile(QStringLiteral("warning-bold"), Theme::Tone::Danger), title,
                                  QStringLiteral("%1  ·  %2  ·  %3").arg(when(d.file.lastModified()), kind, Format::bytes(d.file.size())), Theme::Role::Text3, {show},
                                  std::exchange(first, false)));
        }
    };

    const auto refresh = [refreshGames, refreshCrashes] {
        refreshGames();
        refreshCrashes();
    };
    refresh();
    // while the section is hidden its lists wait for the next show
    const auto refreshShown = [games, refresh] {
        if (games->isVisible())
            refresh();
    };
    QObject::connect(&s.emulator, &EmulatorController::exited, games, refreshShown);
    QObject::connect(&s.library, &Library::gamesChanged, games, refreshShown);
    QObject::connect(&s.covers, &CoverArtService::artChanged, games, refreshShown);
    SettingsKit::onShow(sec.page, refresh);
    QObject::connect(&s.settings, &AppSettings::changed, sec.page, [&s, dumpsOn](const QString& key) {
        if (key == QLatin1String(AppSettings::Key::CrashDumps))
            dumpsOn->setChecked(s.settings.crashDumps());
    });
    sec.finish();
    return sec.page;
}
