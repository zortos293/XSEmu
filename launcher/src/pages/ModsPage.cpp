#include "ModsPage.h"

#include "ModsCard.h"
#include "PageScaffold.h"
#include "app/Services.h"
#include "core/ModLibrary.h"
#include "core/Paths.h"
#include "pages/settings/SettingsKit.h"
#include "widgets/Button.h"
#include "widgets/Dialog.h"
#include "widgets/InfoNote.h"
#include "widgets/PageHeader.h"
#include "widgets/Text.h"

#include <QApplication>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLineEdit>
#include <QPointer>
#include <QThreadPool>
#include <QVBoxLayout>

ModsPage::ModsPage(Services& services, QWidget* parent)
    : QWidget(parent)
    , m_s(services)
    , m_addZip(new Button(QStringLiteral("Add ZIP…"), Button::Variant::Primary, Button::Size::Small, QStringLiteral("plus")))
    , m_addFolder(new Button(QStringLiteral("Add folder…"), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("folder")))
    , m_status(new Label({}, Label::Style::Small, Theme::Role::Text2))
    , m_card(new ModsCard(services, true))
{
    setObjectName(QStringLiteral("modsPage"));
    m_addZip->setObjectName(QStringLiteral("addModZip"));
    m_addFolder->setObjectName(QStringLiteral("addModFolder"));
    m_status->setObjectName(QStringLiteral("modsStatus"));
    m_status->setWordWrap(true);
    auto page = makePageScaffold(this, QStringLiteral("Mods"));
    m_header = page.header;
    m_header->setSubtitle(QStringLiteral("Mods for each game, with every runner"));
    m_game = SettingsKit::dropdown({}, {}, 240);
    m_game->setObjectName(QStringLiteral("modsGame"));
    page.header->addAction(m_game);
    page.header->addAction(m_addFolder);
    page.header->addAction(m_addZip);
    page.content->addWidget(new InfoNote(QStringLiteral(
        "A mod is kept by where its files go in the game, so it works with every runner that loads mods. At Play the launcher gives the runner "
        "a linked copy of the game's folder with the mods' files in it, and puts plugin DLLs where that runner loads them; all of it is taken away after the run.")));
    page.content->addWidget(m_status);
    m_status->hide();
    page.content->addWidget(m_card);
    page.content->addStretch();

    syncGames();
    connect(&m_s.library, &Library::gamesChanged, this, &ModsPage::syncGames);
    connect(m_game, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { m_card->setGame(current()); });
    connect(m_addZip, &Button::clicked, this, [this] { choose(false); });
    connect(m_addFolder, &Button::clicked, this, [this] { choose(true); });
    connect(m_card, &ModsCard::changed, this, &ModsPage::modsChanged);
}

Game ModsPage::current() const
{
    const int i = m_game->currentIndex();
    return i >= 0 && i < m_games.size() ? m_games.at(i) : Game{};
}

void ModsPage::syncGames()
{
    const QString shown = current().titleId();
    m_games = m_s.library.games();
    {
        const QSignalBlocker block(m_game);
        m_game->clear();
        for (const Game& g : std::as_const(m_games))
            m_game->addItem(g.title(), g.titleId());
        const int i = m_game->findData(shown);
        m_game->setCurrentIndex(i >= 0 ? i : (m_games.isEmpty() ? -1 : 0));
    }
    m_addZip->setEnabled(!m_games.isEmpty() && !m_busy);
    m_addFolder->setEnabled(!m_games.isEmpty() && !m_busy);
    m_card->setGame(current());
}

void ModsPage::showGame(const QString& titleId)
{
    const int i = m_game->findData(titleId);
    if (i >= 0)
        m_game->setCurrentIndex(i);
}

void ModsPage::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    m_card->refresh();
}

void ModsPage::choose(bool folder)
{
    const QString source = folder ? QFileDialog::getExistingDirectory(window(), QStringLiteral("Choose a mod's folder"))
                                  : QFileDialog::getOpenFileName(window(), QStringLiteral("Choose a mod ZIP"), {}, QStringLiteral("ZIP archives (*.zip)"));
    if (!source.isEmpty())
        addFrom(source);
}

void ModsPage::addFrom(const QString& source)
{
    const Game game = current();
    if (!game.isValid())
        return;
    const QFileInfo info(source);
    auto* d = new Dialog(window(), 480);
    d->setObjectName(QStringLiteral("addModDialog"));
    d->setIcon(QStringLiteral("mods"), int(Theme::Tone::Accent));
    d->setTitle(QStringLiteral("Add a mod for %1").arg(game.title()));
    auto* intro = new Label(QStringLiteral("From %1. Its files are mapped onto the game's own paths, whatever folder they are packed in.")
                                .arg(QDir::toNativeSeparators(source)),
                            Label::Style::Small, Theme::Role::Text2);
    intro->setWordWrap(true);
    d->body()->addWidget(intro);
    d->body()->addSpacing(12);
    auto* form = new QFormLayout;
    form->setSpacing(8);
    auto* name = new QLineEdit(info.isDir() ? info.fileName() : info.completeBaseName());
    name->setObjectName(QStringLiteral("modName"));
    name->setProperty("framed", true);
    auto* version = new QLineEdit;
    version->setObjectName(QStringLiteral("modVersion"));
    version->setProperty("framed", true);
    version->setPlaceholderText(QStringLiteral("Optional, such as 1.2"));
    form->addRow(new Label(QStringLiteral("Name"), Label::Style::SmallMedium), name);
    form->addRow(new Label(QStringLiteral("Version"), Label::Style::SmallMedium), version);
    d->body()->addLayout(form);
    auto* cancel = new Button(QStringLiteral("Cancel"), Button::Variant::Secondary, Button::Size::Small);
    auto* ok = new Button(QStringLiteral("Add mod"), Button::Variant::Primary, Button::Size::Small, QStringLiteral("plus"));
    ok->setObjectName(QStringLiteral("addModConfirm"));
    d->addButton(cancel);
    d->addButton(ok);
    connect(cancel, &Button::clicked, d, &Dialog::dismiss);
    connect(ok, &Button::clicked, d, [this, d, source, name, version] {
        add(source, name->text(), version->text());
        d->dismiss();
    });
    d->open();
}

void ModsPage::add(const QString& source, const QString& name, const QString& version)
{
    const Game game = current();
    m_busy = true;
    m_addZip->setEnabled(false);
    m_addFolder->setEnabled(false);
    m_status->setRole(Theme::Role::Text2);
    m_status->setText(QStringLiteral("Adding %1…").arg(name.isEmpty() ? QFileInfo(source).fileName() : name));
    m_status->show();
    const QPointer<ModsPage> self = this;
    const QString root = Paths::modsDir();
    QThreadPool::globalInstance()->start([self, root, source, game, name, version] {
        QString error;
        const auto mod = ModLibrary(root).add(source, game, name, version, &error);
        QMetaObject::invokeMethod(qApp, [self, mod, error, game] {
            if (!self)
                return;
            self->m_busy = false;
            self->syncGames();
            if (mod) {
                self->m_status->setText(QStringLiteral("Added %1 (%2 files). It is on for %3 and loads last.").arg(mod->name).arg(mod->files.size()).arg(game.title()));
                self->showGame(game.titleId());
                self->m_card->refresh();
                emit self->modsChanged(game.titleId());
            } else {
                self->m_status->setRole(Theme::Role::Danger);
                self->m_status->setText(QStringLiteral("Could not add the mod: %1").arg(error));
            }
        });
    });
}
