#include "ModsCard.h"

#include "app/Services.h"
#include "core/Format.h"
#include "core/ModDeploy.h"
#include "core/ModLibrary.h"
#include "core/Paths.h"
#include "widgets/Badge.h"
#include "widgets/Button.h"
#include "widgets/Icon.h"
#include "widgets/Text.h"
#include "widgets/Toggle.h"

#include <QHBoxLayout>
#include <QHash>
#include <QVBoxLayout>

namespace {

Label* wrapped(const QString& text, Label::Style style, Theme::Role role)
{
    auto* label = new Label(text, style, role);
    label->setWordWrap(true);
    return label;
}

QString files(int n) { return n == 1 ? QStringLiteral("1 file") : QStringLiteral("%1 files").arg(n); }

}

ModsCard::ModsCard(Services& services, bool manage, QWidget* parent)
    : Shell(QStringLiteral("Mods"), QStringLiteral("mods"), parent)
    , m_s(services)
    , m_manage(manage)
    , m_count(new Badge({}, Theme::Tone::Neutral, Badge::Kind::Chip))
{
    m_count->setObjectName(QStringLiteral("modsCount"));
    addHeaderWidget(m_count);
    setObjectName(QStringLiteral("modsCard"));
    setFooter(QStringLiteral("A later mod wins a file two mods carry. The game's own folder is never changed."));
    connect(&m_s.settings, &AppSettings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(AppSettings::Key::GameOverrides) || key == QLatin1String(AppSettings::Key::DefaultRunner))
            refresh();
    });
}

// the rows are rebuilt once the click or switch that changed them has returned: rebuilding deletes
// the widget whose signal is still running
void ModsCard::refreshLater()
{
    QMetaObject::invokeMethod(this, &ModsCard::refresh, Qt::QueuedConnection);
}

void ModsCard::setGame(const Game& game)
{
    m_game = game;
    refresh();
}

void ModsCard::refresh()
{
    QVBoxLayout* layout = body();
    while (QLayoutItem* item = layout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (!m_game.isValid())
        return;
    const QString id = m_game.titleId();
    const ModLibrary lib(Paths::modsDir());
    const QList<ModSlot> order = lib.order(id);
    const ModDeploy::Plan plan = ModDeploy::plan(lib, id);
    bool first = true;
    const auto add = [&](QWidget* w) {
        if (!std::exchange(first, false))
            layout->addWidget(Panel::rule());
        layout->addWidget(w);
    };

    const RunnerSpec* runner = m_s.emulator.runnerFor(m_game);
    const bool loads = runner && runner->mods.loadsMods();
    const QString without = runner && !loads && !plan.mods.isEmpty() ? QStringLiteral(" The game plays without them.") : QString();
    auto* how = wrapped(runner ? QStringLiteral("%1: %2%3").arg(runner->name, ModDeploy::describe(*runner), without)
                               : QStringLiteral("Pick a runner for this game to play its mods."),
                        Label::Style::Small, runner && !loads && !plan.mods.isEmpty() ? Theme::Role::Warning : Theme::Role::Text2);
    how->setObjectName(QStringLiteral("modsHow"));
    how->setContentsMargins(16, 12, 16, 12);
    add(how);

    const qsizetype enabled = plan.mods.size();
    m_count->setText(order.isEmpty() ? QStringLiteral("None") : QStringLiteral("%1 of %2 on").arg(enabled).arg(order.size()));
    m_count->setTone(enabled > 0 ? Theme::Tone::Success : Theme::Tone::Neutral);

    if (order.isEmpty()) {
        auto* empty = wrapped(m_manage ? QStringLiteral("No mods for this game yet. Add one from a .zip or a folder.")
                                       : QStringLiteral("No mods for this game yet. Add one on the Mods page."),
                              Label::Style::Small, Theme::Role::Text3);
        empty->setObjectName(QStringLiteral("modsEmpty"));
        empty->setContentsMargins(16, 12, 16, 12);
        add(empty);
        return;
    }

    // what each enabled mod wins and loses to the others
    QHash<QString, int> wins;
    QHash<QString, QStringList> losesTo;
    QHash<QString, int> lost;
    for (const ModDeploy::Conflict& c : plan.conflicts) {
        const QString winner = c.mods.last();
        for (const QString& m : c.mods.mid(0, c.mods.size() - 1)) {
            ++wins[winner];
            ++lost[m];
            if (!losesTo[m].contains(winner))
                losesTo[m] << winner;
        }
    }
    QHash<QString, QString> names;
    for (const ModSlot& slot : order) {
        if (const auto m = lib.mod(slot.id))
            names.insert(slot.id, m->name);
    }

    for (qsizetype i = 0; i < order.size(); ++i) {
        const ModSlot slot = order.at(i);
        const auto mod = lib.mod(slot.id);
        if (!mod)
            continue;
        auto* row = new QWidget;
        row->setObjectName(QStringLiteral("mod-") + mod->id);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(16, 10, 12, 10);
        h->setSpacing(12);
        auto* icon = new IconView(mod->plugin ? QStringLiteral("chip") : QStringLiteral("mods"), slot.enabled ? Theme::Role::Text2 : Theme::Role::Text3, 18);
        icon->setFixedSize(18, 18);
        h->addWidget(icon, 0, Qt::AlignTop);
        auto* text = new QVBoxLayout;
        text->setSpacing(2);
        auto* title = new QHBoxLayout;
        title->setSpacing(8);
        title->addWidget(new Label(QStringLiteral("%1. %2").arg(i + 1).arg(mod->name), Label::Style::SmallStrong, slot.enabled ? Theme::Role::Text : Theme::Role::Text3));
        if (!mod->version.isEmpty())
            title->addWidget(new Label(QStringLiteral("v") + mod->version, Label::Style::Caption, Theme::Role::Text3));
        if (mod->plugin)
            title->addWidget(new Badge(QStringLiteral("Plugin"), Theme::Tone::Neutral, Badge::Kind::Chip));
        if (slot.enabled && lost.value(mod->id) > 0) {
            auto* conflict = new Badge(QStringLiteral("Conflict"), Theme::Tone::Warning, Badge::Kind::Chip);
            conflict->setObjectName(QStringLiteral("modConflict-") + mod->id);
            title->addWidget(conflict);
        }
        title->addStretch(1);
        text->addLayout(title);
        QStringList line{files(int(mod->files.size())), Format::bytes(mod->bytes)};
        if (!slot.enabled) {
            line << QStringLiteral("Off");
        } else {
            if (wins.value(mod->id) > 0)
                line << QStringLiteral("wins %1 over earlier mods").arg(files(wins.value(mod->id)));
            if (lost.value(mod->id) > 0) {
                QStringList to;
                for (const QString& w : losesTo.value(mod->id))
                    to << names.value(w, w);
                line << QStringLiteral("loses %1 to %2").arg(files(lost.value(mod->id)), to.join(QStringLiteral(", ")));
            }
        }
        auto* detail = wrapped(line.join(QStringLiteral("  ·  ")), Label::Style::Caption, Theme::Role::Text3);
        detail->setToolTip(mod->files.mid(0, 20).join(QLatin1Char('\n')) + (mod->files.size() > 20 ? QStringLiteral("\n…") : QString()));
        text->addWidget(detail);
        h->addLayout(text, 1);

        auto* up = new Button({}, Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("chevron-up"));
        up->setToolTip(QStringLiteral("Load earlier"));
        up->setObjectName(QStringLiteral("modUp-") + mod->id);
        up->setEnabled(i > 0);
        auto* down = new Button({}, Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("chevron-down"));
        down->setToolTip(QStringLiteral("Load later (wins its files)"));
        down->setObjectName(QStringLiteral("modDown-") + mod->id);
        down->setEnabled(i + 1 < order.size());
        h->addWidget(up, 0, Qt::AlignVCenter);
        h->addWidget(down, 0, Qt::AlignVCenter);
        const QString modId = mod->id;
        connect(up, &Button::clicked, this, [this, id, modId, i] {
            ModLibrary(Paths::modsDir()).move(id, modId, int(i) - 1);
            emit changed(id);
            refreshLater();
        });
        connect(down, &Button::clicked, this, [this, id, modId, i] {
            ModLibrary(Paths::modsDir()).move(id, modId, int(i) + 1);
            emit changed(id);
            refreshLater();
        });
        if (m_manage) {
            auto* remove = new Button({}, Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("trash"));
            remove->setToolTip(QStringLiteral("Remove from the library"));
            remove->setObjectName(QStringLiteral("modRemove-") + mod->id);
            h->addWidget(remove, 0, Qt::AlignVCenter);
            connect(remove, &Button::clicked, this, [this, id, modId] {
                ModLibrary(Paths::modsDir()).remove(modId);
                emit changed(id);
                refreshLater();
            });
        }
        auto* on = new Toggle;
        on->setObjectName(QStringLiteral("modEnabled-") + mod->id);
        on->setChecked(slot.enabled);
        on->setToolTip(slot.enabled ? QStringLiteral("On for this game") : QStringLiteral("Off for this game"));
        h->addSpacing(4);
        h->addWidget(on, 0, Qt::AlignVCenter);
        connect(on, &Toggle::toggled, this, [this, id, modId](bool checked) {
            ModLibrary(Paths::modsDir()).setEnabled(id, modId, checked);
            emit changed(id);
            refreshLater();
        });
        add(row);
    }
}
