#include "FoundInstalls.h"
#include "RunnerUi.h"

#include "app/Services.h"
#include "core/Runner.h"
#include "widgets/Badge.h"
#include "widgets/Button.h"
#include "widgets/Card.h"
#include "widgets/Dialog.h"
#include "widgets/Spinner.h"
#include "widgets/Text.h"

#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QPointer>
#include <QVBoxLayout>

namespace {

QString native(const QString& path) { return QDir::toNativeSeparators(path); }

bool covered(const QStringList& folders, const QString& dir)
{
    const QString d = QDir::cleanPath(dir);
    for (const QString& f : folders) {
        const QString c = QDir::cleanPath(f);
        if (d.compare(c, Qt::CaseInsensitive) == 0 || d.startsWith(c + QLatin1Char('/'), Qt::CaseInsensitive))
            return true;
    }
    return false;
}

}

FoundInstalls::FoundInstalls(Services& services, QWidget* parent)
    : QWidget(parent)
    , m_s(services)
{
    setObjectName(QStringLiteral("foundInstalls"));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(10);
    auto* line = new QHBoxLayout;
    line->setSpacing(8);
    m_spinner = new Spinner(14);
    m_status = new Label({}, Label::Style::Small, Theme::Role::Text2);
    m_status->setObjectName(QStringLiteral("foundInstallsStatus"));
    m_status->setWordWrap(true);
    m_cancel = new Button(QStringLiteral("Stop"), Button::Variant::Ghost, Button::Size::Tiny);
    m_cancel->setObjectName(QStringLiteral("foundInstallsStop"));
    connect(m_cancel, &Button::clicked, this, [this] { m_scan.cancel(); });
    line->addWidget(m_spinner);
    line->addWidget(m_status, 1);
    line->addWidget(m_cancel);
    v->addLayout(line);
    m_rows = new QVBoxLayout;
    m_rows->setSpacing(8);
    v->addLayout(m_rows);
    m_kept = new Label({}, Label::Style::Caption, Theme::Role::Text3);
    m_kept->setObjectName(QStringLiteral("foundInstallsKept"));
    m_kept->setWordWrap(true);
    v->addWidget(m_kept);

    connect(&m_scan, &RunnerDetect::InstallScan::started, this, &FoundInstalls::refresh);
    connect(&m_scan, &RunnerDetect::InstallScan::finished, this, [this] {
        if (!m_scan.result().cancelled)
            keep(m_scan.result());
        refresh();
    });
    connect(&m_s.runners, &RunnerManager::stateChanged, this, [this] {
        if (m_scan.done())
            refresh();
    });
    connect(&m_s.runners, &RunnerManager::changed, this, [this](const QString& id) {
        if (m_scan.done() && m_s.runners.status(id).state == RunnerManager::State::Installing)
            refresh();
    });
    connect(&m_s.runners, &RunnerManager::adopted, this, [this](const QString&, bool ok, const QString& error) {
        if (!ok && !error.isEmpty())
            m_errors.insert(QString(), error);
        refresh();
    });
    refresh();
}

void FoundInstalls::scan()
{
    m_errors.clear();
    m_scan.start(RunnerDetect::Places::thisPc(), m_s.runners.specs());
}

void FoundInstalls::scanFolder(const QString& dir)
{
    m_errors.clear();
    m_scan.start(RunnerDetect::Places::folder(dir), m_s.runners.specs(), RunnerDetect::kFolderDepth);
}

void FoundInstalls::pickFolder()
{
    const QString dir = QFileDialog::getExistingDirectory(window(), QStringLiteral("Scan a folder for runners"), QDir::homePath());
    if (!dir.isEmpty())
        scanFolder(dir);
}

bool FoundInstalls::hasSomething() const
{
    const auto& r = m_scan.result();
    return m_scan.running() || !r.installs.isEmpty() || !r.games.isEmpty() || !r.saves.isEmpty();
}

void FoundInstalls::keep(const RunnerDetect::Result& result)
{
    QStringList folders = m_s.settings.gameFolders();
    int games = 0;
    for (const QString& dir : result.games) {
        if (!covered(folders, dir)) {
            folders << dir;
            ++games;
        }
    }
    if (games > 0)
        m_s.settings.setGameFolders(folders);
    QMap<QString, QString> saves;
    for (const auto& home : result.saves)
        saves.insert(home.label, home.data);
    m_s.settings.addFoundSaves(saves);
    QStringList said;
    if (games > 0)
        said << (games == 1 ? QStringLiteral("Added 1 game folder to your library.") : QStringLiteral("Added %1 game folders to your library.").arg(games));
    if (!result.saves.isEmpty())
        said << QStringLiteral("Saves in %1 found: each game's saves there are brought to the runner it plays with, and anything replaced is backed up first.")
                    .arg(result.saves.size() == 1 ? QStringLiteral("1 folder were") : QStringLiteral("%1 folders were").arg(result.saves.size()));
    m_keptText = said.join(QLatin1Char(' '));
}

void FoundInstalls::take(const RunnerDetect::Install& found, bool inPlace)
{
    const QPointer<FoundInstalls> self = this;
    RunnerUi::withTerms(window(), m_s, found.runnerId, inPlace ? QStringLiteral("use it") : QStringLiteral("copy it"), [self, found, inPlace] {
        if (!self)
            return;
        QString error;
        self->m_errors.remove(found.folder);
        self->m_errors.remove(QString());
        if (!self->m_s.runners.adopt(found, inPlace ? RunnerManager::Adoption::InPlace : RunnerManager::Adoption::Copy, &error))
            self->m_errors.insert(found.folder, error);
        self->refresh();
    });
}

void FoundInstalls::refresh()
{
    while (QLayoutItem* item = m_rows->takeAt(0)) {
        if (QWidget* w = item->widget())
            w->deleteLater();
        delete item;
    }
    const auto& result = m_scan.result();
    m_spinner->setVisible(m_scan.running());
    m_spinner->setRunning(m_scan.running());
    m_cancel->setVisible(m_scan.running());
    if (m_scan.running())
        m_status->setText(QStringLiteral("Looking for runners you already have, in Downloads, Desktop, Documents, game folders and the top of each drive…"));
    else if (!m_scan.done())
        m_status->setText(QStringLiteral("Find runners you set up before XSEmu Launcher: larp packages, GIMZZY's install, folders of earlier XSEmu copies."));
    else if (result.cancelled)
        m_status->setText(QStringLiteral("Stopped. Nothing was changed."));
    else if (result.installs.isEmpty())
        m_status->setText(QStringLiteral("No runners found in the usual places. If you keep one elsewhere, scan its folder."));
    else
        m_status->setText(result.installs.size() == 1 ? QStringLiteral("Found 1 runner on this PC.") : QStringLiteral("Found %1 runners on this PC.").arg(result.installs.size()));
    m_kept->setText(m_scan.done() && !result.cancelled ? m_keptText : QString());
    m_kept->setVisible(!m_kept->text().isEmpty());

    for (const RunnerDetect::Install& found : result.installs) {
        const RunnerSpec* spec = m_s.runners.spec(found.runnerId);
        if (!spec)
            continue;
        const RunnerManager::Status status = m_s.runners.status(found.runnerId);
        auto* card = new Card(Card::Kind::Sunken, Metrics::RadiusLg);
        card->setObjectName(QStringLiteral("found-") + found.runnerId);
        auto* h = new QHBoxLayout(card);
        h->setContentsMargins(14, 12, 14, 12);
        h->setSpacing(16);
        auto* about = new QVBoxLayout;
        about->setSpacing(4);
        auto* title = new QHBoxLayout;
        title->setSpacing(8);
        title->addWidget(new Label(spec->name, Label::Style::Title));
        Badge* version = nullptr;
        if (found.pinned)
            version = new Badge(QStringLiteral("Pinned version %1").arg(found.version), Theme::Tone::Success, Badge::Kind::Chip);
        else if (found.version == QLatin1String(Runners::kCustomVersion))
            version = new Badge(QStringLiteral("Custom version"), Theme::Tone::Warning, Badge::Kind::Chip);
        else
            version = new Badge(QStringLiteral("Version %1").arg(found.version), Theme::Tone::Neutral, Badge::Kind::Chip);
        version->setToolTip(found.how);
        title->addWidget(version);
        title->addStretch(1);
        about->addLayout(title);
        auto* where = new ElidedLabel(native(found.folder), Label::Style::Mono, Theme::Role::Text2);
        where->setToolTip(native(found.executable));
        about->addWidget(where);
        QStringList facts;
        facts << (found.saves == 0 ? QStringLiteral("No saves yet")
                                   : found.saves == 1 ? QStringLiteral("1 save") : QStringLiteral("%1 saves").arg(found.saves));
        if (QDir::cleanPath(found.home) != QDir::cleanPath(found.folder))
            facts << QStringLiteral("saves and settings in %1").arg(native(found.home));
        if (!found.cache.isEmpty())
            facts << QStringLiteral("shader cache in %1").arg(native(found.cache));
        if (!found.pinned)
            facts << QStringLiteral("the pinned %1 is offered as an update, keeping them").arg(spec->pinnedVersion());
        auto* detail = new Label(facts.join(QStringLiteral(" · ")), Label::Style::Caption, Theme::Role::Text3);
        detail->setWordWrap(true);
        about->addWidget(detail);
        const QString why = m_errors.value(found.folder, m_errors.value(QString()));
        if (!why.isEmpty()) {
            auto* note = new Label(why, Label::Style::Caption, Theme::Role::Danger);
            note->setWordWrap(true);
            about->addWidget(note);
        }
        h->addLayout(about, 1);

        const bool here = !status.adoptedProgram.isEmpty() && QDir::cleanPath(status.adoptedProgram) == QDir::cleanPath(found.folder);
        if (status.state == RunnerManager::State::Installing) {
            const int percent = status.progress.total > 0 ? int(status.progress.done * 100 / status.progress.total) : 0;
            h->addWidget(new Badge(QStringLiteral("Copying %1%").arg(percent), Theme::Tone::Accent, Badge::Kind::Chip), 0, Qt::AlignVCenter);
        } else if (here) {
            h->addWidget(new Badge(QStringLiteral("In use"), Theme::Tone::Success, Badge::Kind::Chip), 0, Qt::AlignVCenter);
        } else if (m_s.runners.hasInstall(found.runnerId)) {
            auto* installed = new Badge(QStringLiteral("XSEmu has its own"), Theme::Tone::Neutral, Badge::Kind::Chip);
            installed->setToolTip(QStringLiteral("Uninstall %1 on its card to use this one instead.").arg(spec->name));
            h->addWidget(installed, 0, Qt::AlignVCenter);
        } else {
            auto* copy = new Button(QStringLiteral("Copy into XSEmu"), Button::Variant::Ghost, Button::Size::Small);
            copy->setObjectName(QStringLiteral("copyFound-") + found.runnerId);
            copy->setToolTip(QStringLiteral("Copies the program, its saves, settings and shader cache into the launcher's Runners folder. Your folder stays as it is."));
            connect(copy, &Button::clicked, this, [this, found] { take(found, false); });
            auto* use = new Button(QStringLiteral("Use in place"), Button::Variant::Secondary, Button::Size::Small);
            use->setObjectName(QStringLiteral("useFound-") + found.runnerId);
            use->setEnabled(!found.program.isEmpty());
            use->setToolTip(found.program.isEmpty()
                                ? QStringLiteral("Its files are not laid out as %1's are, so it can only be copied.").arg(spec->name)
                                : QStringLiteral("Runs it from this folder with its own saves, settings and shader cache. The launcher never deletes this folder."));
            connect(use, &Button::clicked, this, [this, found] { take(found, true); });
            h->addWidget(copy, 0, Qt::AlignVCenter);
            h->addWidget(use, 0, Qt::AlignVCenter);
        }
        m_rows->addWidget(card);
    }
    emit changed();
}

FoundInstalls* openFoundInstalls(QWidget* window, Services& s, bool startScan)
{
    auto* d = new Dialog(window, 720);
    d->setObjectName(QStringLiteral("foundInstallsDialog"));
    d->setIcon(QStringLiteral("search"), int(Theme::Tone::Accent));
    d->setTitle(QStringLiteral("Runners already on this PC"));
    auto* found = new FoundInstalls(s);
    d->body()->addWidget(found);
    auto* folder = new Button(QStringLiteral("Scan a folder\u2026"), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("folder"));
    folder->setObjectName(QStringLiteral("foundInstallsFolder"));
    QObject::connect(folder, &Button::clicked, found, &FoundInstalls::pickFolder);
    d->addButton(folder, true);
    auto* again = new Button(QStringLiteral("Scan again"), Button::Variant::Ghost, Button::Size::Small, QStringLiteral("refresh"));
    QObject::connect(again, &Button::clicked, found, &FoundInstalls::scan);
    d->addButton(again, true);
    auto* done = new Button(QStringLiteral("Done"), Button::Variant::Primary, Button::Size::Small);
    QObject::connect(done, &Button::clicked, d, &Dialog::dismiss);
    d->addButton(done);
    d->open();
    if (startScan)
        found->scan();
    return found;
}
