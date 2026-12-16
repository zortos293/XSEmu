#include "RunnersPage.h"

#include "CustomRunnerDialog.h"
#include "FoundInstalls.h"
#include "PageScaffold.h"
#include "RunnerUi.h"
#include "app/Services.h"
#include "core/CustomRunner.h"
#include "core/Format.h"
#include "core/HardwareInfo.h"
#include "core/LaunchConfig.h"
#include "core/RunnerCatalog.h"
#include "core/RunnerUpdate.h"
#include "core/Toolchains.h"
#include "widgets/Badge.h"
#include "widgets/FlowLayout.h"
#include "widgets/Button.h"
#include "widgets/Card.h"
#include "widgets/Dialog.h"
#include "widgets/Icon.h"
#include "widgets/InfoNote.h"
#include "widgets/Motion.h"
#include "widgets/PageHeader.h"
#include "widgets/PixelBar.h"
#include "widgets/Shell.h"
#include "widgets/Spinner.h"
#include "widgets/Text.h"
#include "widgets/Toggle.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QLineEdit>
#include <QMouseEvent>
#include <QUrl>
#include <algorithm>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QPainter>
#include <QVBoxLayout>

namespace {

// One step row of an install: a glyph (done, working, waiting), the step name and what it is doing.
struct StepRow {
    QWidget* row;
    IconView* done;
    Spinner* spin;
    IconView* wait;
    Label* name;
    Label* detail;
};

StepRow makeStep(const QString& name)
{
    StepRow r;
    r.row = new QWidget;
    auto* h = new QHBoxLayout(r.row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(10);
    r.done = new IconView(QStringLiteral("check"), Theme::Role::Success, 14);
    r.spin = new Spinner(14);
    r.wait = new IconView(QStringLiteral("pending"), Theme::Role::Text3, 14);
    r.name = new Label(name, Label::Style::SmallMedium);
    r.name->setFixedWidth(170);
    r.detail = new Label({}, Label::Style::Small, Theme::Role::Text2);
    h->addWidget(r.done);
    h->addWidget(r.spin);
    h->addWidget(r.wait);
    h->addWidget(r.name);
    h->addWidget(r.detail, 1);
    return r;
}

}

// A runner as a shell: its name, author and state chips in the strip; what it is, its options and
// its actions in the panel; the install steps under a hairline while it installs. Closed, the card is
// the strip alone, which then also carries the version and the main action, and a chip for what needs
// the player (a setup step that did not take, a build tool that is missing). A click on the strip or its
// chevron opens or closes it; which cards are open is kept in AppSettings::expandedRunners.
class RunnerCard : public Shell {
public:
    RunnerCard(Services& s, const RunnerSpec& spec)
        : Shell(spec.name)
        , m_s(s)
        , m_spec(spec) // a copy: the manager can erase the catalogue entry while this card is still alive
    {
        setObjectName(QStringLiteral("runner-") + spec.id);
        // the strip: the runner, who makes it and its state
        addHeaderLeading(spec.shipsWithLauncher() ? static_cast<QWidget*>(new BrandMark(16)) : new IconView(QStringLiteral("runner-bold"), Theme::Role::Text2, 16));
        m_chevron = new Button({}, Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("chevron-right"));
        m_chevron->setObjectName(QStringLiteral("runnerToggle-") + spec.id);
        addHeaderLeading(m_chevron);
        connect(m_chevron, &Button::clicked, this, [this] { m_s.settings.setRunnerExpanded(m_spec.id, !m_expanded); });
        header()->setCursor(Qt::PointingHandCursor);
        header()->installEventFilter(this);
        addHeaderAfterTitle(new Label(RunnerUi::owner(spec), Label::Style::Small, Theme::Role::Text3));
        m_attention = new Badge({}, Theme::Tone::Warning, Badge::Kind::Pill);
        m_attention->setObjectName(QStringLiteral("runnerAttention-") + spec.id);
        m_attention->setIcon(QStringLiteral("warning"));
        m_recommended = new Badge(RunnersPage::tr("Recommended for your GPU"), Theme::Tone::Accent, Badge::Kind::Chip);
        m_recommended->setIcon(QStringLiteral("tick-circle-bold"));
        m_status = new Badge({}, Theme::Tone::Neutral, Badge::Kind::Chip);
        m_status->setObjectName(QStringLiteral("runnerStatus-") + spec.id);
        m_verify = new Badge({}, Theme::Tone::Neutral, Badge::Kind::Chip);
        m_verify->setObjectName(QStringLiteral("runnerUpdateVerify"));
        m_verify->setDotVisible(false);
        m_default = new Badge(RunnersPage::tr("Default"), Theme::Tone::Neutral, Badge::Kind::Chip);
        m_default->setDotVisible(false);
        addHeaderWidget(m_recommended);
        addHeaderWidget(m_default);
        addHeaderWidget(m_attention);
        addHeaderWidget(m_verify);
        addHeaderWidget(m_status);
        m_version = new Label({}, Label::Style::Mono, Theme::Role::Text3);
        m_version->setObjectName(QStringLiteral("runnerVersion-") + spec.id);
        addHeaderWidget(m_version);
        m_rowAction = new Button({}, Button::Variant::Secondary, Button::Size::Tiny);
        m_rowAction->setObjectName(QStringLiteral("rowAction-") + spec.id);
        addHeaderWidget(m_rowAction);

        // what it is and what it can do, with its actions on the right
        auto* top = new QWidget;
        auto* th = new QHBoxLayout(top);
        th->setContentsMargins(20, 18, 20, 18);
        th->setSpacing(24);
        auto* about = new QVBoxLayout;
        about->setSpacing(12);
        auto* summaryRow = new QWidget;
        auto* summaryLayout = new QHBoxLayout(summaryRow);
        summaryLayout->setContentsMargins(0, 0, 0, 0);
        summaryLayout->setSpacing(8);
        m_summary = new Label(spec.isLocal() || spec.summary.isEmpty()
                                  ? spec.summary
                                  : QCoreApplication::translate("RunnerCatalog", spec.summary.toUtf8().constData()),
                              Label::Style::Body, Theme::Role::Text);
        m_summary->setWordWrap(true);
        summaryLayout->addWidget(m_summary, 1);
        m_editSummary = new Button(RunnersPage::tr("Edit description"), Button::Variant::Link, Button::Size::Tiny);
        m_editSummary->setObjectName(QStringLiteral("edit-") + spec.id);
        m_editSummary->setToolTip(RunnersPage::tr("Change the line under %1's name. Only runners added from a local folder have an editable description.").arg(spec.name));
        m_editSummary->setVisible(spec.isLocal());
        summaryLayout->addWidget(m_editSummary, 0, Qt::AlignTop);
        about->addWidget(summaryRow);
        auto* capabilities = new FlowLayout(8, 6);
        if (Badge* b = RunnerUi::vendorBadge(spec))
            capabilities->addWidget(b);
        if (spec.pinsConsole()) {
            auto* console = new Badge(RunnersPage::tr("%1 only").arg(LaunchConfig::consoleLabel(spec.consoleOnly)),
                                      Theme::Tone::Neutral, Badge::Kind::Outline);
            console->setObjectName(QStringLiteral("runnerConsole"));
            capabilities->addWidget(console);
        }
        m_precache = new Badge;
        m_precache->setObjectName(QStringLiteral("runnerPrecache"));
        capabilities->addWidget(m_precache);
        about->addLayout(capabilities);
        th->addLayout(about, 1);
        auto* right = new QVBoxLayout;
        right->setSpacing(8);
        m_versions = new Button(RunnersPage::tr("Versions..."), Button::Variant::Link, Button::Size::Tiny, QStringLiteral("refresh"));
        m_versions->setObjectName(QStringLiteral("versions-") + spec.id);
        m_versions->setToolTip(RunnersPage::tr("Install another release of %1, or an earlier one").arg(spec.name));
        right->addWidget(m_versions, 0, Qt::AlignRight);
        auto* actions = new QHBoxLayout;
        actions->setSpacing(8);
        actions->addStretch(1);
        m_makeDefault = new Button(RunnersPage::tr("Make default"), Button::Variant::Ghost, Button::Size::Small);
        m_makeDefault->setObjectName(QStringLiteral("default-") + spec.id);
        m_makeDefault->setToolTip(RunnersPage::tr("Games without their own choice run with the default runner"));
        m_rollback = new Button(RunnersPage::tr("Roll back"), Button::Variant::Ghost, Button::Size::Small, QStringLiteral("refresh"));
        m_rollback->setObjectName(QStringLiteral("rollback-") + spec.id);
        m_uninstall = new Button(RunnersPage::tr("Uninstall"), Button::Variant::Ghost, Button::Size::Small);
        m_uninstall->setObjectName(QStringLiteral("uninstall-") + spec.id);
        m_locate = new Button(RunnersPage::tr("Locate\u2026"), Button::Variant::Ghost, Button::Size::Small, QStringLiteral("folder"));
        m_locate->setObjectName(QStringLiteral("locate-") + spec.id);
        m_remove = new Button(RunnersPage::tr("Remove"), Button::Variant::Ghost, Button::Size::Small, QStringLiteral("trash"));
        m_remove->setObjectName(QStringLiteral("remove-") + spec.id);
        m_rebuild = new Button(RunnersPage::tr("Rebuild"), Button::Variant::Ghost, Button::Size::Small, QStringLiteral("refresh"));
        m_rebuild->setObjectName(QStringLiteral("rebuild-") + spec.id);
        m_rebuild->setToolTip(RunnersPage::tr("Build %1 again from its pinned source, in place.").arg(spec.name));
        m_cancel = new Button(RunnersPage::tr("Cancel"), Button::Variant::Secondary, Button::Size::Small);
        m_install = new Button(RunnersPage::tr("Install"), Button::Variant::Primary, Button::Size::Small, QStringLiteral("download"));
        m_install->setObjectName(QStringLiteral("install-") + spec.id);
        for (Button* b : {m_makeDefault, m_rollback, m_uninstall, m_locate, m_remove, m_rebuild, m_cancel, m_install})
            actions->addWidget(b);
        right->addLayout(actions);
        m_detail = new Label({}, Label::Style::Caption, Theme::Role::Text3);
        m_detail->setAlignment(Qt::AlignRight);
        m_detail->setWordWrap(true);
        m_detail->setMaximumWidth(260);
        right->addWidget(m_detail, 0, Qt::AlignRight);
        m_note = new Label({}, Label::Style::Caption, Theme::Role::Danger);
        m_note->setObjectName(QStringLiteral("runnerNote-") + spec.id);
        m_note->setAlignment(Qt::AlignRight);
        m_note->setWordWrap(true);
        m_note->setMaximumWidth(260);
        m_note->hide();
        right->addWidget(m_note, 0, Qt::AlignRight);

        right->addStretch(1);
        th->addLayout(right);
        body()->addWidget(top);

        // why its build cannot run on this PC as it stands: a toolchain the launcher cannot supply
        m_blockedHolder = new QWidget;
        auto* bh = new QVBoxLayout(m_blockedHolder);
        bh->setContentsMargins(16, 0, 16, 16);
        m_blocked = new InfoNote({}, Theme::Tone::Warning, QStringLiteral("warning"));
        m_blocked->setObjectName(QStringLiteral("runnerBlocked-") + spec.id);
        bh->addWidget(m_blocked);
        m_blockedHolder->hide();
        body()->addWidget(m_blockedHolder);

        // where it comes from, how it is made and where it is kept, one labelled line each
        body()->addWidget(Panel::rule());
        auto* facts = new QWidget;
        auto* fg = new QGridLayout(facts);
        fg->setContentsMargins(20, 14, 20, 14);
        fg->setHorizontalSpacing(16);
        fg->setVerticalSpacing(10);
        fg->setColumnStretch(1, 1);
        const auto fact = [fg](const QString& name, QWidget* value) {
            const int r = fg->rowCount();
            auto* caption = new Label(name, Label::Style::Small, Theme::Role::Text3);
            caption->setFixedWidth(72);
            fg->addWidget(caption, r, 0, Qt::AlignTop);
            fg->addWidget(value, r, 1);
            return caption;
        };
        // where it comes from ("From GitHub", "From Fluxer", "From Discord"), a link to its page there when it has one;
        // then, filled by refresh(), its repository, the pin, and the newest release when the check knows one
        auto* source = new QWidget;
        auto* sh = new QHBoxLayout(source);
        sh->setContentsMargins(0, 0, 0, 0);
        sh->setSpacing(12);
        if (!spec.isLocal() && !spec.fromLabel().isEmpty()) {
            QWidget* from = RunnerUi::sourceLink(spec, spec.fromLabel());
            from->setObjectName(QStringLiteral("runnerFrom-") + spec.id);
            sh->addWidget(from, 0, Qt::AlignVCenter);
        }
        m_repo = new Label({}, Label::Style::Mono, Theme::Role::Text2);
        m_repo->setObjectName(QStringLiteral("runnerSource-") + spec.id);
        m_repo->setWordWrap(true);
        sh->addWidget(m_repo, 1, Qt::AlignVCenter);
        fact(RunnersPage::tr("Source"), source);
        // filled by refresh(): the mirror the installed copy came from, when its own forge did not serve it
        m_mirror = new Label({}, Label::Style::Mono, Theme::Role::Text2);
        m_mirror->setObjectName(QStringLiteral("runnerMirror-") + spec.id);
        m_mirror->setWordWrap(true);
        m_mirrorCaption = fact(RunnersPage::tr("Mirror"), m_mirror);
        m_mirror->hide();
        m_mirrorCaption->hide();
        if (!spec.shipsWithLauncher()) {
            auto* made = new Label(RunnerUi::provenance(spec), Label::Style::Small, Theme::Role::Text2);
            made->setWordWrap(true);
            fact(RunnersPage::tr("Build"), made);
        }
        // what its files come under: the runner's own licence and each third-party part, with where the
        // player stands with them; filled by refresh()
        if (!spec.terms.isEmpty()) {
            m_terms = new RunnerUi::TermsRow(m_s, spec);
            fact(RunnersPage::tr("Terms"), m_terms);
        }
        if (!spec.shipsWithLauncher()) {
            auto* where = new QWidget;
            auto* wh = new QHBoxLayout(where);
            wh->setContentsMargins(0, 0, 0, 0);
            wh->setSpacing(12);
            m_path = new ElidedLabel(QDir::toNativeSeparators(spec.dataDir()), Label::Style::Mono, Theme::Role::Text2);
            wh->addWidget(m_path, 1);
            m_location = new Button(RunnersPage::tr("Change..."), Button::Variant::Link, Button::Size::Tiny, QStringLiteral("folder"));
            m_location->setObjectName(QStringLiteral("location-") + spec.id);
            wh->addWidget(m_location);
            m_executable = new Button(RunnersPage::tr("Open program folder"), Button::Variant::Link, Button::Size::Tiny, QStringLiteral("external"));
            wh->addWidget(m_executable);
            fact(RunnersPage::tr("Kept in"), where);
        } else {
            m_location = new Button({}, Button::Variant::Link, Button::Size::Tiny);
            m_executable = new Button({}, Button::Variant::Link, Button::Size::Tiny);
            m_location->hide();
            m_executable->hide();
            m_location->setParent(facts);
            m_executable->setParent(facts);
        }
        body()->addWidget(facts);

        // what its author says the PC needs, then what to know before using it
        if (!spec.disclaimer.isEmpty()) {
            auto* holder = new QWidget;
            auto* hv = new QVBoxLayout(holder);
            hv->setContentsMargins(16, 0, 16, spec.note.isEmpty() ? 16 : 8);
            auto* disclaimer = new InfoNote(QCoreApplication::translate("RunnerCatalog", spec.disclaimer.toUtf8().constData()),
                                            Theme::Tone::Warning, QStringLiteral("warning"));
            disclaimer->setObjectName(QStringLiteral("disclaimer-") + spec.id);
            hv->addWidget(disclaimer);
            body()->addWidget(holder);
        }
        if (!spec.note.isEmpty()) {
            auto* holder = new QWidget;
            auto* hv = new QVBoxLayout(holder);
            hv->setContentsMargins(16, 0, 16, 16);
            hv->addWidget(new InfoNote(QCoreApplication::translate("RunnerCatalog", spec.note.toUtf8().constData()),
                                       Theme::Tone::Warning, QStringLiteral("warning")));
            body()->addWidget(holder);
        }

        // its own switches, one row each
        const QHash<QString, bool> choices = m_s.settings.runnerOptions(spec.id);
        for (const RunnerSpec::Option& option : spec.options) {
            body()->addWidget(Panel::rule());
            auto* row = new QWidget;
            auto* rh = new QHBoxLayout(row);
            rh->setContentsMargins(20, 14, 20, 14);
            rh->setSpacing(24);
            auto* text = new QVBoxLayout;
            text->setSpacing(3);
            const QString optLabel = option.label.isEmpty() ? option.label : QCoreApplication::translate("RunnerCatalog", option.label.toUtf8().constData());
            const QString optDesc = option.description.isEmpty() ? option.description : QCoreApplication::translate("RunnerCatalog", option.description.toUtf8().constData());
            text->addWidget(new Label(optLabel, Label::Style::BodyMedium, Theme::Role::Text));
            auto* what = new Label(optDesc, Label::Style::Small, Theme::Role::Text3);
            what->setWordWrap(true);
            text->addWidget(what);
            rh->addLayout(text, 1);
            auto* toggle = new Toggle;
            toggle->setObjectName(QStringLiteral("option-%1-%2").arg(spec.id, option.key));
            toggle->setChecked(RunnerSpec::optionOn(option, choices));
            toggle->setToolTip(optDesc);
            connect(toggle, &Toggle::toggled, this, [this, key = option.key](bool on) { m_s.settings.setRunnerOption(m_spec.id, key, on); });
            rh->addWidget(toggle, 0, Qt::AlignVCenter);
            body()->addWidget(row);
        }
        if (!spec.options.isEmpty()) {
            auto* perGame = new Label(RunnersPage::tr("Every game gets these switches as set here. A game's own Game settings, opened from its details page, can set them for that game alone."),
                                      Label::Style::Caption, Theme::Role::Text3);
            perGame->setWordWrap(true);
            perGame->setContentsMargins(20, 0, 20, 14);
            body()->addWidget(perGame);
        }

        // what it needs set on this PC, each with its action, its undo and what it last answered here
        for (const RunnerSpec::SetupStep& step : spec.setup) {
            body()->addWidget(Panel::rule());
            auto* row = new QWidget;
            row->setObjectName(QStringLiteral("setupRow-%1-%2").arg(spec.id, step.key));
            auto* rh = new QHBoxLayout(row);
            rh->setContentsMargins(20, 14, 20, 14);
            rh->setSpacing(24);
            auto* text = new QVBoxLayout;
            text->setSpacing(3);
            text->addWidget(new Label(step.label.isEmpty() ? step.label : QCoreApplication::translate("RunnerCatalog", step.label.toUtf8().constData()),
                                      Label::Style::BodyMedium, Theme::Role::Text));
            auto* what = new Label(step.description.isEmpty() ? step.description : QCoreApplication::translate("RunnerCatalog", step.description.toUtf8().constData()),
                                   Label::Style::Small, Theme::Role::Text3);
            what->setWordWrap(true);
            text->addWidget(what);
            SetupRow r;
            r.key = step.key;
            r.status = new Label({}, Label::Style::SmallMedium, Theme::Role::Text2);
            r.status->setObjectName(QStringLiteral("setupStatus-%1-%2").arg(spec.id, step.key));
            r.status->setWordWrap(true);
            r.status->setTextInteractionFlags(Qt::TextSelectableByMouse);
            text->addWidget(r.status);
            rh->addLayout(text, 1);
            auto* buttons = new QVBoxLayout;
            buttons->setSpacing(6);
            r.apply = new Button(step.action.isEmpty() ? step.action : QCoreApplication::translate("RunnerCatalog", step.action.toUtf8().constData()),
                                 Button::Variant::Secondary, Button::Size::Small, QStringLiteral("lock"));
            r.apply->setObjectName(QStringLiteral("setup-%1-%2").arg(spec.id, step.key));
            buttons->addWidget(r.apply, 0, Qt::AlignRight);
            connect(r.apply, &Button::clicked, this, [this, step] { m_s.runnerSetup.run(m_spec, step, RunnerSetup::Mode::Apply, true); });
            if (step.undo) {
                r.undo = new Button(step.undoAction.isEmpty() ? step.undoAction : QCoreApplication::translate("RunnerCatalog", step.undoAction.toUtf8().constData()),
                                    Button::Variant::Ghost, Button::Size::Small);
                r.undo->setObjectName(QStringLiteral("setupUndo-%1-%2").arg(spec.id, step.key));
                buttons->addWidget(r.undo, 0, Qt::AlignRight);
                connect(r.undo, &Button::clicked, this, [this, step] {
                    // the undo may find nothing of its own to put back: its check says what is left. The card
                    // may be gone by then (a refreshed list), so the answer holds only the service and a copy
                    Services& services = m_s;
                    const RunnerSpec runner = m_spec;
                    services.runnerSetup.run(runner, step, RunnerSetup::Mode::Undo, true, [&services, runner, step](const RunnerSetup::Result&) {
                        if (step.check)
                            services.runnerSetup.run(runner, step, RunnerSetup::Mode::Quiet, false);
                    });
                });
            }
            buttons->addStretch(1);
            rh->addLayout(buttons);
            body()->addWidget(row);
            m_setup << r;
        }
        connect(&m_s.runnerSetup, &RunnerSetup::changed, this, [this](const QString& id) {
            if (id == m_spec.id)
                refresh();
        });

        // what its keys do in the game
        if (!spec.keys.isEmpty()) {
            body()->addWidget(Panel::rule());
            auto* keys = new QWidget;
            keys->setObjectName(QStringLiteral("keys-") + spec.id);
            auto* kv = new QVBoxLayout(keys);
            kv->setContentsMargins(20, 14, 20, 14);
            kv->setSpacing(6);
            kv->addWidget(new Label(RunnersPage::tr("Keys in the game"), Label::Style::BodyMedium, Theme::Role::Text));
            auto* grid = new QGridLayout;
            grid->setHorizontalSpacing(16);
            grid->setVerticalSpacing(4);
            for (int i = 0; i < spec.keys.size(); ++i) {
                auto* k = new Label(spec.keys.at(i).keys, Label::Style::SmallMedium, Theme::Role::Text);
                const QString act = spec.keys.at(i).action;
                auto* a = new Label(act.isEmpty() ? act : QCoreApplication::translate("RunnerCatalog", act.toUtf8().constData()),
                                    Label::Style::Small, Theme::Role::Text2);
                a->setWordWrap(true);
                grid->addWidget(k, i, 0, Qt::AlignTop);
                grid->addWidget(a, i, 1);
            }
            grid->setColumnStretch(1, 1);
            kv->addLayout(grid);
            body()->addWidget(keys);
        }

        // the install steps, shown while installing and after a failure
        m_stepsRule = Panel::rule();
        body()->addWidget(m_stepsRule);
        m_steps = new QWidget;
        auto* sv = new QVBoxLayout(m_steps);
        sv->setContentsMargins(20, 16, 20, 16);
        sv->setSpacing(10);
        const bool build = spec.install == RunnerSpec::Install::BuildFromSource;
        for (const QString& n : {build ? RunnersPage::tr("Download pinned source") : RunnersPage::tr("Download release"),
                                 build ? RunnersPage::tr("Build from source") : RunnersPage::tr("Unpack and check"), RunnersPage::tr("Install")}) {
            m_rows << makeStep(n);
            sv->addWidget(m_rows.last().row);
            m_bars << new PixelBar(PixelBar::Size::Medium);
            m_bars.last()->setContentsMargins(24, 0, 0, 0);
            auto* barRow = new QHBoxLayout;
            barRow->setContentsMargins(24, 0, 0, 0);
            barRow->addWidget(m_bars.last());
            sv->addLayout(barRow);
        }
        m_foot = new QWidget;
        auto* fh = new QHBoxLayout(m_foot);
        fh->setContentsMargins(0, 4, 0, 0);
        fh->setSpacing(6);
        fh->addWidget(new IconView(QStringLiteral("info"), Theme::Role::Text3, 12), 0, Qt::AlignTop);
        auto* footText = new Label(RunnersPage::tr("Runs in the background; you can keep using XSEmu Launcher."), Label::Style::Caption, Theme::Role::Text3);
        footText->setWordWrap(true);
        fh->addWidget(footText, 1);
        sv->addWidget(m_foot);
        m_error = new Label({}, Label::Style::Small, Theme::Role::Danger);
        m_error->setWordWrap(true);
        m_error->setTextInteractionFlags(Qt::TextSelectableByMouse);
        sv->addWidget(m_error);
        m_log = new Button(RunnersPage::tr("Open install log"), Button::Variant::Link, Button::Size::Tiny, QStringLiteral("external"));
        m_log->setObjectName(QStringLiteral("installLog-") + spec.id);
        auto* logRow = new QHBoxLayout;
        logRow->addWidget(m_log);
        logRow->addStretch(1);
        sv->addLayout(logRow);
        body()->addWidget(m_steps);

        connect(m_install, &Button::clicked, this, [this] { RunnerUi::confirmInstall(window(), m_s, m_spec.id); });
        connect(m_cancel, &Button::clicked, this, [this] { m_s.runners.cancel(); });
        connect(m_rowAction, &Button::clicked, this, [this] {
            if (m_s.runners.status(m_spec.id).state == RunnerManager::State::Installing)
                m_s.runners.cancel();
            else
                RunnerUi::confirmInstall(window(), m_s, m_spec.id);
        });
        connect(m_rebuild, &Button::clicked, this, [this] {
            // Play runs what is installed; this builds it again from the pinned source
            // (a local folder as it is now) without moving anything.
            RunnerUi::withTerms(window(), m_s, m_spec.id, QStringLiteral("rebuild"), [this] {
                QString error;
                if (!m_s.runners.install(m_spec.id, &error))
                    showNote(false, error);
            });
        });
        connect(m_editSummary, &Button::clicked, this, [this] {
            const RunnerSpec* live = m_s.runners.spec(m_spec.id);
            if (!live)
                return;
            auto* d = new Dialog(window(), 480);
            d->setObjectName(QStringLiteral("editRunnerDescription"));
            d->setTitle(RunnersPage::tr("Edit description"));
            auto* lead = new Label(RunnersPage::tr("Shown on %1's card. Clear it to restore the stock line.").arg(m_spec.name),
                                   Label::Style::Small, Theme::Role::Text2);
            lead->setWordWrap(true);
            d->body()->addWidget(lead);
            d->body()->addSpacing(12);
            auto* edit = new QLineEdit(live->summary);
            edit->setProperty("framed", true);
            edit->setMaxLength(CustomRunner::kLocalSummaryMaxLength);
            edit->selectAll();
            d->body()->addWidget(edit);
            auto* save = new Button(RunnersPage::tr("Save"), Button::Variant::Primary, Button::Size::Small);
            auto* cancel = new Button(RunnersPage::tr("Cancel"), Button::Variant::Secondary, Button::Size::Small);
            connect(cancel, &Button::clicked, d, &Dialog::dismiss);
            const QString id = m_spec.id;
            RunnerManager* runners = &m_s.runners;
            // The handler must outlive the card: saving replaces the card through catalogChanged,
            // and a failed install in the background may have taken the entry away already. It
            // touches only the dialog and the manager, and reports failures in the dialog itself.
            connect(save, &Button::clicked, d, [d, edit, id, runners, lead] {
                QString error;
                if (runners->setCustomSummary(id, edit->text(), &error))
                    d->dismiss();
                else {
                    lead->setText(error);
                    lead->setRole(Theme::Role::Danger);
                }
            });
            d->addButton(cancel);
            d->addButton(save);
            d->open();
            edit->setFocus();
        });
        connect(m_location, &Button::clicked, this, [this] { RunnerUi::changeLocation(window(), m_s, m_spec.id); });
        connect(m_locate, &Button::clicked, this, [this] { RunnerUi::locateCustomRunner(window(), m_s, m_spec.id); });
        connect(m_remove, &Button::clicked, this, [this] { RunnerUi::confirmRemoveCustomRunner(window(), m_s, m_spec.id); });
        connect(m_versions, &Button::clicked, this, [this] { RunnerUi::openVersionPicker(window(), m_s, m_spec.id); });
        connect(m_rollback, &Button::clicked, this, [this] {
            QString error;
            if (!m_s.runners.rollback(m_spec.id, &error)) {
                showNote(false, error);
                return;
            }
            showNote(true, RunnersPage::tr("Put %1 back.").arg(RunnerUi::versionLabel(m_spec, m_s.runners.status(m_spec.id).installedVersion)));
        });
        connect(m_executable, &Button::clicked, this, [this] {
            const auto state = m_s.runners.status(m_spec.id);
            if (m_s.runners.isRunnable(m_spec.id))
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(state.executable).absolutePath()));
        });
        connect(&m_s.runners, &RunnerManager::relocated, this, [this](const QString& id, bool ok, const QString& message) {
            if (id == m_spec.id)
                showNote(ok, message);
        });
        connect(&m_s.runners, &RunnerManager::uninstalled, this, [this](const QString& id, bool ok, const QString& error) {
            if (id == m_spec.id)
                showNote(ok, error);
        });
        connect(&m_s.runners, &RunnerManager::customRunnerRemoved, this, [this](const QString& id, bool ok, const QString& error) {
            if (id == m_spec.id)
                showNote(ok, error);
        });
        connect(m_log, &Button::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(m_s.runners.installLogPath(m_spec.id))); });
        connect(m_uninstall, &Button::clicked, this, [this] {
            QString error;
            showNote(m_s.runners.uninstall(m_spec.id, &error), error);
        });
        connect(m_makeDefault, &Button::clicked, this, [this] { m_s.settings.setDefaultRunner(m_spec.id); });
        refresh();
    }

    QString runnerId() const { return m_spec.id; }
    bool expanded() const { return m_expanded; }

    // Empty: its build can run here. Otherwise the tool it waits for ("Rust"), which the card names
    // under its actions and, closed, in its strip.
    void setBlockedBy(const QString& tool)
    {
        if (tool == m_blockedTool)
            return;
        m_blockedTool = tool;
        m_blockedBy = tool.isEmpty() ? QString() : RunnersPage::tr("Its build needs %1.").arg(tool);
        m_blocked->setText(m_blockedBy);
        m_blockedHolder->setVisible(!tool.isEmpty());
        refresh();
    }

    void refresh()
    {
        using S = RunnerManager::State;
        const RunnerManager::Status st = m_s.runners.status(m_spec.id);
        const RunnerUpdate::Entry known = m_s.runners.updates().entry(m_spec.id);
        const bool newerRelease = known.kind == RunnerUpdate::Kind::Release && !m_spec.custom && !known.tag.isEmpty()
                                  && RunnerUpdate::isNewerTag(known.tag, m_spec.pinnedVersion());
        m_repo->setText(RunnerUi::repoLine(m_spec, newerRelease ? known.tag : QString()));
        m_repo->setToolTip(m_spec.isLocal() ? QString() : m_spec.repo.isEmpty() ? m_spec.source.url : m_spec.repoUrl());
        const bool fromMirror = !st.installedVersion.isEmpty() && !st.installedFrom.isEmpty()
                                && st.installedFrom.compare(m_spec.sourceLabel(), Qt::CaseInsensitive) != 0;
        m_mirror->setText(fromMirror ? RunnersPage::tr("%1 \u00B7 installed from this mirror").arg(st.installedFrom) : QString());
        m_mirror->setToolTip(fromMirror ? RunnersPage::tr("%1 did not serve this copy, so it came from a mirror of the same repository.").arg(m_spec.sourceLabel()) : QString());
        m_mirror->setVisible(fromMirror);
        m_mirrorCaption->setVisible(fromMirror);
        if (m_terms)
            m_terms->refresh();
        RunnerUi::updateStatusBadge(m_status, st);
        const bool update = st.state == S::UpdateAvailable;
        m_verify->setVisible(update);
        if (update) {
            m_verify->setText(st.updateVerified ? RunnersPage::tr("Verified") : RunnersPage::tr("Unverified"));
            m_verify->setTone(st.updateVerified ? Theme::Tone::Success : Theme::Tone::Warning);
            m_verify->setToolTip(st.updateVerified
                                     ? (st.updateFromUpstream ? RunnersPage::tr("The release publishes its SHA-256, and the download must match it before it is installed.")
                                                              : RunnersPage::tr("The pinned release's SHA-256 is in the launcher's runner list."))
                                     : RunnersPage::tr("This release publishes no SHA-256, so the download cannot be checked against the publisher's hash."));
        }
        RunnerUi::updatePrecacheBadge(m_precache, m_spec, m_s.settings.xsemuWarmup());
        refreshSetup();
        m_default->setVisible(m_s.runners.defaultRunner(m_s.settings) == m_spec.id);
        const Runners::Recommendation rec = RunnerUi::recommendation(m_s);
        m_recommended->setText(RunnerUi::recommendedBadge(rec));
        m_recommended->setVisible(!m_spec.shipsWithLauncher() && rec.runnerId == m_spec.id);
        // a runner Windows 10 cannot start yet says so here, where its install state is, until the file is there
        const QString runtime = RunnerUi::runtimeWarning(m_spec);
        m_detail->setText(runtime.isEmpty() ? RunnerUi::statusDetail(m_s, m_spec, st) : runtime);
        m_detail->setToolTip(RunnerUi::runtimeWarningDetail(m_spec));
        m_detail->setMinimumWidth(qMin(260, QFontMetrics(m_detail->font()).horizontalAdvance(m_detail->text()) + 2));
        m_detail->setVisible(st.state != S::Failed);
        const bool leftOver = st.state == S::Failed && !st.installedVersion.isEmpty();
        const bool missing = st.state == S::Missing;
        // a curated runner is uninstalled (its files deleted); one the user added is removed (forget the
        // entry only), so no button on a custom card ever deletes the user's files
        m_uninstall->setVisible(!m_spec.custom && (st.state == S::Installed || st.state == S::UpdateAvailable || leftOver));
        const QString busy = m_s.runners.busyReason(m_spec.id);
        m_uninstall->setEnabled(busy.isEmpty());
        m_uninstall->setToolTip(busy);
        m_makeDefault->setVisible(m_s.runners.isRunnable(m_spec.id) && m_s.runners.defaultRunner(m_s.settings) != m_spec.id);
        m_cancel->setVisible(st.state == S::Installing);
        m_location->setVisible(!m_spec.shipsWithLauncher() && !missing
                               && (st.state == S::NotInstalled || st.state == S::Failed || st.state == S::Installed || st.state == S::UpdateAvailable));
        if (m_path)
            m_path->setFullText(QDir::toNativeSeparators(m_spec.dataDir()));
        m_location->setToolTip(RunnersPage::tr("In %1. Keep its source, build, program and cache in another folder or drive.").arg(QDir::toNativeSeparators(m_spec.dataDir())));
        m_locate->setVisible(m_spec.custom && missing);
        m_locate->setEnabled(busy.isEmpty());
        m_locate->setToolTip(busy.isEmpty() ? RunnersPage::tr("Pick the folder you moved it to. Its files are not copied or changed.")
                                            : busy);
        m_remove->setVisible(m_spec.custom);
        m_remove->setEnabled(busy.isEmpty());
        m_remove->setToolTip(busy.isEmpty() ? RunnersPage::tr("Removes it from XSEmu Launcher only; its files stay on disk.") : busy);
        m_executable->setVisible(m_spec.custom && (st.state == S::Installed || st.state == S::UpdateAvailable));
        m_versions->setVisible(!m_spec.custom && RunnerUpdate::canAsk(m_spec) && !st.installedVersion.isEmpty()
                               && (st.state == S::Installed || st.state == S::UpdateAvailable || leftOver));
        m_versions->setEnabled(st.state != S::Installing);
        m_rollback->setVisible(!st.previousVersion.isEmpty()
                               && (st.state == S::Installed || st.state == S::UpdateAvailable || leftOver));
        m_rollback->setEnabled(busy.isEmpty());
        m_rollback->setText(st.previousVersion.isEmpty() ? RunnersPage::tr("Roll back")
                                                         : RunnersPage::tr("Roll back to %1").arg(RunnerUi::versionLabel(m_spec, st.previousVersion)));
        m_rollback->setToolTip(busy.isEmpty() ? RunnersPage::tr("Put the copy kept from before the last install back.") : busy);
        m_install->setVisible(st.state == S::NotInstalled || st.state == S::UpdateAvailable || st.state == S::Failed);
        // a build whose toolchain is missing would download and then stop: the notice at the top says
        // what to install, and this button waits for it
        m_install->setEnabled(m_s.runners.busyId().isEmpty() && m_blockedBy.isEmpty());
        m_install->setToolTip(m_blockedBy.isEmpty() ? QString() : m_blockedBy);
        m_install->setText(st.state == S::UpdateAvailable ? RunnersPage::tr("Update")
                           : leftOver                      ? RunnersPage::tr("Reinstall")
                           : st.state == S::Failed         ? RunnersPage::tr("Try again")
                                                           : RunnersPage::tr("Install"));
        m_install->setIconName(st.state == S::UpdateAvailable || st.state == S::Failed ? QStringLiteral("refresh") : QStringLiteral("download"));
        // Play runs what is installed; a source build goes stale when its folder changes, so an
        // installed custom build offers to build it again in place (change locations to move it).
        const bool rebuildable = m_spec.custom && m_spec.install == RunnerSpec::Install::BuildFromSource
            && (st.state == S::Installed || st.state == S::UpdateAvailable);
        m_rebuild->setVisible(rebuildable);
        m_rebuild->setEnabled(rebuildable && busy.isEmpty());
        m_rebuild->setToolTip(busy.isEmpty() ? RunnersPage::tr("Build %1 again from its pinned source, in place.").arg(m_spec.name) : busy);

        const bool failed = st.state != S::Installing && !st.error.isEmpty();
        m_steps->setVisible(st.state == S::Installing || failed);
        m_stepsRule->setVisible(st.state == S::Installing || failed);
        m_error->setVisible(failed);
        m_error->setText(st.state == S::Failed ? st.error : RunnersPage::tr("The last update failed: %1").arg(st.error));
        m_log->setVisible((st.state == S::Installing || failed) && QFileInfo::exists(m_s.runners.installLogPath(m_spec.id)));
        m_foot->setVisible(st.state == S::Installing);
        const int phase = st.state == S::Failed ? m_lastPhase : st.progress.phase;
        if (st.state == S::Installing)
            m_lastPhase = phase;
        for (int i = 0; i < m_rows.size(); ++i) {
            const bool done = i < phase;
            const bool active = i == phase;
            m_rows[i].done->setVisible(done);
            m_rows[i].spin->setVisible(active && st.state == S::Installing);
            m_rows[i].wait->setVisible(!done && !(active && st.state == S::Installing));
            m_rows[i].name->setRole(done || active ? Theme::Role::Text : Theme::Role::Text3);
            m_bars[i]->setVisible(active && st.state == S::Installing);
            if (!active || st.state != S::Installing) {
                if (i == 0)
                    m_rows[i].detail->setText(done ? m_spec.pinnedVersion() : QString());
                else if (i == 2)
                    m_rows[i].detail->setText(RunnersPage::tr("In %1").arg(QDir::toNativeSeparators(QFileInfo(m_spec.dataDir()).path())));
                else if (!done)
                    m_rows[i].detail->clear();
                continue;
            }
            const RunnerManager::Progress& p = st.progress;
            QString text = p.step;
            if (p.bytes && p.done >= 0)
                text = p.total > 0 ? RunnersPage::tr("%1 of %2").arg(Format::bytes(p.done), Format::bytes(p.total)) : Format::bytes(p.done);
            else if (p.step == QLatin1String("Building") && p.done >= 0)
                text = RunnersPage::tr("Compiled %1 crates").arg(p.done);
            else if (p.total > 0)
                text = RunnersPage::tr("%1 \u00B7 %2 of %3").arg(p.step).arg(p.done).arg(p.total);
            if (!p.detail.isEmpty())
                text += QStringLiteral(" \u00B7 ") + p.detail;
            m_rows[i].detail->setText(text.left(110));
            m_bars[i]->setFraction(p.total > 0 && p.done >= 0 ? double(p.done) / double(p.total) : -1);
        }
        m_status->setToolTip(st.state == S::Failed ? st.error : QString());
        // an install that starts opens the card, so its steps, and a failure's reason, are in view
        const bool started = st.state == S::Installing && m_lastState != S::Installing;
        m_lastState = st.state;
        if (started)
            m_s.settings.setRunnerExpanded(m_spec.id, true);
        refreshStrip(st);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == header() && event->type() == QEvent::MouseButtonRelease) {
            auto* e = static_cast<QMouseEvent*>(event);
            if (e->button() == Qt::LeftButton && header()->rect().contains(e->position().toPoint())) {
                m_s.settings.setRunnerExpanded(m_spec.id, !m_expanded);
                return true;
            }
        }
        return Shell::eventFilter(watched, event);
    }

private:
    // What the strip says beyond the chips the open card has too: closed, the version, the main action
    // and what needs the player; open, the chevron turned down and the panel shown.
    void refreshStrip(const RunnerManager::Status& st)
    {
        using S = RunnerManager::State;
        const bool expanded = m_s.settings.expandedRunners().contains(m_spec.id);
        if (expanded != m_expanded) {
            m_expanded = expanded;
            Motion::reveal(panel(), expanded);
        }
        m_chevron->setIconName(expanded ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right"));
        const QString what = (expanded ? RunnersPage::tr("Hide %1's details") : RunnersPage::tr("Show %1's details")).arg(m_spec.name);
        m_chevron->setToolTip(what);
        m_chevron->setAccessibleName(what);

        const bool installed = st.state == S::Installed || st.state == S::UpdateAvailable || st.state == S::BuiltIn;
        // installed: the copy it has; otherwise what Install takes, as its dialog names it (a repair of a
        // left-over copy newer than the pin takes that copy's version)
        const QString target = !st.updateVersion.isEmpty() ? st.updateVersion : !st.repairVersion.isEmpty() ? st.repairVersion : m_spec.pinnedVersion();
        const QString version = installed && !st.installedVersion.isEmpty() ? st.installedVersion : target;
        m_version->setText(version.isEmpty() || m_spec.shipsWithLauncher() ? QString() : RunnerUi::versionLabel(m_spec, version));
        m_version->setToolTip(installed ? RunnersPage::tr("The installed version") : RunnersPage::tr("The version Install gets"));
        m_version->setVisible(!expanded && !m_version->text().isEmpty());

        // the main action: what Install says on the open card, or Cancel while it installs
        const bool installing = st.state == S::Installing;
        m_rowAction->setVisible(!expanded && (!m_install->isHidden() || installing));
        if (installing) {
            m_rowAction->setText(RunnersPage::tr("Cancel"));
            m_rowAction->setIconName({});
            m_rowAction->setVariant(Button::Variant::Secondary);
            m_rowAction->setEnabled(true);
            m_rowAction->setToolTip({});
        } else {
            m_rowAction->setText(m_install->text());
            m_rowAction->setIconName(m_install->iconName());
            m_rowAction->setVariant(st.state == S::UpdateAvailable ? Button::Variant::Soft : Button::Variant::Secondary);
            m_rowAction->setEnabled(m_install->isEnabled());
            m_rowAction->setToolTip(m_install->toolTip());
        }

        // what needs the player, named in the strip so a closed card still shows it
        using O = RunnerSpec::SetupStep::Outcome;
        QString attention;
        QString attentionTip;
        Theme::Tone tone = Theme::Tone::Warning;
        if (m_s.runners.isRunnable(m_spec.id) && !m_s.runnerSetup.running(m_spec.id)) {
            const quint32 vendor = m_s.hardware.info().gpuVendorId;
            for (const RunnerSpec::SetupStep& step : m_spec.setup) {
                const RunnerSetup::State state = m_s.runnerSetup.state(m_spec.id, step.key);
                if (!RunnerSetup::applies(step, vendor) || !state.outcome || state.settled())
                    continue;
                attention = state.outcome == O::Failed ? RunnersPage::tr("Setup failed") : RunnersPage::tr("Setup needed");
                const QString stepLabel = step.label.isEmpty() ? step.label : QCoreApplication::translate("RunnerCatalog", step.label.toUtf8().constData());
                attentionTip = QStringLiteral("%1: %2").arg(stepLabel, RunnerSetup::describe(step, state));
                tone = state.outcome == O::Failed ? Theme::Tone::Danger : Theme::Tone::Warning;
                break;
            }
        }
        if (attention.isEmpty() && !m_blockedTool.isEmpty() && !m_install->isHidden()) {
            attention = RunnersPage::tr("Needs %1").arg(m_blockedTool);
            attentionTip = m_blockedBy;
        }
        m_attention->setText(attention);
        m_attention->setTone(tone);
        m_attention->setToolTip(attentionTip);
        m_attention->setVisible(!attention.isEmpty());
    }

    // each setup step's status, and whether its buttons may run it now
    void refreshSetup()
    {
        using O = RunnerSpec::SetupStep::Outcome;
        const quint32 vendor = m_s.hardware.info().gpuVendorId;
        const bool installed = m_s.runners.isRunnable(m_spec.id);
        const bool busy = m_s.runnerSetup.running(m_spec.id);
        const QString inUse = m_s.runners.busyReason(m_spec.id);
        for (const SetupRow& r : std::as_const(m_setup)) {
            const auto it = std::find_if(m_spec.setup.cbegin(), m_spec.setup.cend(), [&r](const RunnerSpec::SetupStep& st) { return st.key == r.key; });
            if (it == m_spec.setup.cend())
                continue;
            const RunnerSpec::SetupStep& step = *it;
            const bool applies = RunnerSetup::applies(step, vendor);
            const RunnerSetup::State state = m_s.runnerSetup.state(m_spec.id, step.key);
            QString text = !applies ? RunnersPage::tr("Not needed with this PC's GPU") : busy ? RunnersPage::tr("Running\u2026") : RunnerSetup::describe(step, state);
            const bool problem = applies && !busy && state.outcome && !state.settled();
            if (problem && !state.line.isEmpty())
                text += QStringLiteral(" \u00B7 ") + state.line;
            r.status->setText(text);
            r.status->setRole(!applies || !state.outcome ? Theme::Role::Text3
                              : state.settled()          ? Theme::Role::Success
                              : state.outcome == O::Failed ? Theme::Role::Danger
                                                           : Theme::Role::Warning);
            const QString why = !installed ? RunnersPage::tr("Install %1 first.").arg(m_spec.name)
                                : !inUse.isEmpty() ? inUse
                                : busy ? RunnersPage::tr("It is running now.")
                                : !applies ? RunnersPage::tr("This PC's GPU does not need it.")
                                           : QString();
            const QString admin = step.elevate == RunnerSpec::SetupStep::Elevate::Never
                                      ? QString()
                                      : RunnersPage::tr(" Windows asks for administrator rights when it needs them; nothing runs as administrator otherwise.");
            r.apply->setEnabled(why.isEmpty());
            r.apply->setToolTip(why.isEmpty() ? RunnersPage::tr("Runs %1's own command for it.%2").arg(m_spec.name, admin) : why);
            if (r.undo) {
                r.undo->setEnabled(why.isEmpty());
                r.undo->setToolTip(why.isEmpty() ? RunnersPage::tr("Puts back what %1's own command changed.%2").arg(m_spec.name, admin) : why);
            }
        }
    }

    // what the last move or uninstall left to say; an error in danger
    void showNote(bool ok, const QString& message)
    {
        m_note->setText(message);
        m_note->setRole(ok ? Theme::Role::Text3 : Theme::Role::Danger);
        m_note->setVisible(!message.isEmpty());
    }

    Services& m_s;
    RunnerSpec m_spec;
    Button* m_chevron;
    Badge* m_attention;
    Label* m_version;
    Button* m_rowAction;
    bool m_expanded = true; // the panel as built; refresh() closes it unless the settings keep it open
    Badge* m_recommended;
    Badge* m_precache;
    Badge* m_verify;
    Badge* m_status;
    Badge* m_default;
    Label* m_detail;
    Label* m_repo = nullptr;
    Label* m_mirror = nullptr;
    RunnerUi::TermsRow* m_terms = nullptr; // where the player stands with the runner's terms; null when it has none
    Label* m_mirrorCaption = nullptr;
    Label* m_summary = nullptr;
    Button* m_editSummary = nullptr;
    Button* m_makeDefault;
    Button* m_uninstall;
    Button* m_locate;
    Button* m_remove;
    Button* m_rebuild = nullptr;
    Button* m_cancel;
    Button* m_install;
    Button* m_location;
    Button* m_versions;
    Button* m_rollback;
    Button* m_executable;
    ElidedLabel* m_path = nullptr;
    Label* m_note;
    InfoNote* m_blocked = nullptr;
    QWidget* m_blockedHolder = nullptr;
    QString m_blockedTool;
    QString m_blockedBy;
    QWidget* m_steps;
    QWidget* m_stepsRule;
    QList<StepRow> m_rows;
    struct SetupRow {
        QString key;
        Label* status = nullptr;
        Button* apply = nullptr;
        Button* undo = nullptr;
    };
    QList<SetupRow> m_setup;
    QList<PixelBar*> m_bars;
    QWidget* m_foot;
    Label* m_error;
    Button* m_log;
    int m_lastPhase = 0;
    RunnerManager::State m_lastState = RunnerManager::State::NotInstalled;
};

RunnersPage::RunnersPage(Services& services, QWidget* parent)
    : QWidget(parent)
    , m_s(services)
{
    const PageScaffold page = makePageScaffold(this, tr("Runners"));
    page.header->setSubtitle(tr("Programs that can run your games"));
    auto* find = new Button(tr("Find existing installs"), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("search"));
    find->setObjectName(QStringLiteral("findExistingInstalls"));
    find->setToolTip(tr("Looks for runners you set up before XSEmu Launcher, and the games and saves that go with them."));
    connect(find, &Button::clicked, this, [this] { openFoundInstalls(window(), m_s); });
    page.header->addAction(find);
    auto* add = new Button(tr("Add custom runner"), Button::Variant::Secondary, Button::Size::Small);
    add->setObjectName(QStringLiteral("addCustomRunner"));
    connect(add, &Button::clicked, this, [this] { openCustomRunnerDialog(window(), m_s); });
    page.header->addAction(add);
    // The installed runners' own repositories, asked on a click (and once at start): the results are
    // cached, and each card offers what is newer than the copy it has.
    auto* check = new Button(tr("Check for updates"), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("refresh"));
    check->setObjectName(QStringLiteral("checkRunnerUpdates"));
    check->setToolTip(tr("Asks each installed runner's own repository, on GitHub or the forge it is on, for its newest release or commit. "
                         "A runner shared on Fluxer, Discord or a website gets its new versions with the runner list. Nothing is installed without a click."));
    page.header->addAction(check);
    auto* gpu = new Card(Card::Kind::Surface, Metrics::RadiusLg);
    gpu->setObjectName(QStringLiteral("detectedGpu"));
    auto* gl = new QHBoxLayout(gpu);
    gl->setContentsMargins(12, 7, 14, 7);
    gl->setSpacing(8);
    gl->addWidget(new IconView(QStringLiteral("chip"), Theme::Role::Text3, 14));
    gl->addWidget(new Label(tr("Detected GPU"), Label::Style::Small, Theme::Role::Text2));
    auto* gpuName = new Label(m_s.hardware.gpuLabel(), Label::Style::SmallStrong);
    gl->addWidget(gpuName);
    page.header->addAction(gpu);

    // where the runner list came from, with its Refresh, on the left; how old the cached update answers
    // are on the right; both small, above the cards
    auto* catalogLine = new Label({}, Label::Style::Caption, Theme::Role::Text3);
    catalogLine->setObjectName(QStringLiteral("runnerCatalogStatus"));
    auto* refreshList = new Button(tr("Refresh list"), Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("refresh"));
    refreshList->setObjectName(QStringLiteral("refreshRunnerCatalog"));
    refreshList->setToolTip(tr("Fetches the runner list from XSEmu's repository: new runners and newer pins. "
                               "Then asks the installed runners' repositories for updates. Nothing is installed without a click."));
    auto* checked = new Label({}, Label::Style::Caption, Theme::Role::Text3);
    checked->setObjectName(QStringLiteral("runnerUpdateChecked"));
    checked->setAlignment(Qt::AlignRight);
    auto* checkedRow = new QHBoxLayout;
    checkedRow->setSpacing(6);
    checkedRow->addWidget(catalogLine, 0, Qt::AlignLeft | Qt::AlignVCenter);
    checkedRow->addWidget(refreshList, 0, Qt::AlignVCenter);
    checkedRow->addStretch(1);
    checkedRow->addWidget(checked, 0, Qt::AlignRight | Qt::AlignVCenter);
    page.content->addLayout(checkedRow);
    // a list entry left out, a list that was not used, or a saved list that could not be read: named
    auto* catalogNote = new InfoNote({}, Theme::Tone::Warning, QStringLiteral("warning"));
    catalogNote->setObjectName(QStringLiteral("runnerCatalogNotice"));
    catalogNote->hide();
    page.content->addWidget(catalogNote);
    const auto refreshCatalog = [this, catalogLine, refreshList, catalogNote] {
        const RunnerCatalogFetch& fetch = m_s.runners.catalogFetch();
        const Runners::CatalogState& state = Runners::catalogState();
        QString line;
        if (fetch.fetching())
            line = tr("Fetching the runner list...");
        else if (state.source == RunnerCatalog::Source::BuiltIn)
            line = tr("Runner list built into this launcher");
        else if (state.source == RunnerCatalog::Source::Cache)
            line = tr("Runner list saved %1").arg(Format::ago(state.at.toLocalTime()).toLower());
        else if (state.from.isEmpty())
            line = tr("Runner list fetched %1").arg(Format::ago(state.at.toLocalTime()).toLower());
        else
            line = tr("Runner list fetched %1 from %2").arg(Format::ago(state.at.toLocalTime()).toLower(), state.from);
        if (!fetch.fetching() && !fetch.error().isEmpty() && !fetch.rejected())
            line += tr(" \u00B7 couldn't refresh");
        catalogLine->setText(line);
        catalogLine->setToolTip(fetch.error());
        refreshList->setEnabled(!fetch.fetching());
        QStringList notes;
        if (fetch.rejected())
            notes << fetch.error();
        if (!state.problem.isEmpty())
            notes << state.problem;
        if (!state.skipped.isEmpty())
            notes << tr("Left out of the runner list: %1.").arg(state.skipped.join(QStringLiteral("; ")));
        catalogNote->setText(notes.join(QLatin1Char(' ')));
        catalogNote->setVisible(!notes.isEmpty());
    };
    refreshCatalog();
    connect(refreshList, &Button::clicked, this, [this] { m_s.runners.refreshCatalog(true); });
    connect(&m_s.runners, &RunnerManager::catalogStatusChanged, this, refreshCatalog);
    // What a source build needs from this PC, said before anyone starts a download: one notice naming
    // each missing tool and the runners it blocks, the pages that fix it, and Check again.
    m_toolRow = new QWidget;
    m_toolRow->setObjectName(QStringLiteral("toolchainRow"));
    auto* toolsBox = new QVBoxLayout(m_toolRow);
    toolsBox->setContentsMargins(0, 0, 0, 6);
    toolsBox->setSpacing(8);
    auto* toolLine = new QHBoxLayout;
    toolLine->setSpacing(10);
    m_toolNote = new InfoNote({}, Theme::Tone::Warning, QStringLiteral("warning"));
    m_toolNote->setObjectName(QStringLiteral("toolchainNotice"));
    toolLine->addWidget(m_toolNote, 1);
    m_toolCheck = new Button(tr("Check again"), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("refresh"));
    m_toolCheck->setObjectName(QStringLiteral("checkToolchains"));
    m_toolCheck->setToolTip(tr("Asks this PC again whether the tools a source build needs are installed."));
    toolLine->addWidget(m_toolCheck, 0, Qt::AlignVCenter);
    toolsBox->addLayout(toolLine);
    m_toolLinks = new QWidget;
    m_toolLinkRow = new FlowLayout(8, 6);
    m_toolLinks->setLayout(m_toolLinkRow);
    toolsBox->addWidget(m_toolLinks);
    m_toolRow->hide();
    page.content->addWidget(m_toolRow);
    connect(m_toolCheck, &Button::clicked, this, [this] {
        m_toolCheck->setEnabled(false);
        m_toolCheck->setText(tr("Checking..."));
        m_s.toolchains.check(toolsNeeded());
    });
    connect(&m_s.toolchains, &Toolchains::changed, this, [this] {
        m_toolCheck->setEnabled(true);
        m_toolCheck->setText(tr("Check again"));
        refreshToolchains();
    });
    refreshToolchains();

    const auto head = [](const QString& title, Label** count) {
        auto* w = new QWidget;
        auto* h = new QHBoxLayout(w);
        h->setContentsMargins(2, 12, 2, 2);
        h->setSpacing(8);
        h->addWidget(new Label(title, Label::Style::Title));
        *count = new Label({}, Label::Style::Number, Theme::Role::Text3);
        h->addWidget(*count);
        h->addStretch(1);
        return w;
    };
    m_installedHead = head(tr("On this PC"), &m_installedCount);
    m_availableHead = head(tr("Available to install"), &m_availableCount);
    // every card open or every card shut, for both lists: open while any card is open, it shuts them
    m_expandAll = new Button({}, Button::Variant::Ghost, Button::Size::Tiny);
    m_expandAll->setObjectName(QStringLiteral("expandAllRunners"));
    static_cast<QHBoxLayout*>(m_installedHead->layout())->addWidget(m_expandAll, 0, Qt::AlignVCenter);
    connect(m_expandAll, &Button::clicked, this, [this] {
        if (anyExpanded()) {
            m_s.settings.setExpandedRunners({});
            return;
        }
        QStringList ids;
        for (const RunnerSpec* r : RunnerUi::displayOrder(m_s, m_busy))
            ids << r->id;
        m_s.settings.setExpandedRunners(ids);
    });
    m_list = new QVBoxLayout;
    m_list->setSpacing(10);
    page.content->addLayout(m_list);
    for (const RunnerSpec* runner : m_s.runners.specs()) {
        auto* card = new RunnerCard(m_s, *runner);
        m_cards.insert(runner->id, card);
    }
    const Runners::Recommendation rec = RunnerUi::recommendation(m_s);
    auto* why = new Label(rec.reason, Label::Style::Caption, Theme::Role::Text2);
    why->setObjectName(QStringLiteral("recommendationReason"));
    why->setWordWrap(true);
    page.content->addSpacing(12);
    page.content->addWidget(why);
    auto* foot = new Label(tr("Pick a runner per game in its details. Community runners are projects by their authors, run as separate programs. "
                              "XSEmu Launcher installs the pinned version; when the runner's own repository has a newer release or commit, its card offers that update as a click."),
                           Label::Style::Caption, Theme::Role::Text3);
    foot->setWordWrap(true);
    page.content->addSpacing(4);
    page.content->addWidget(foot);
    page.content->addStretch(1);
    reorder();
    refreshExpandAll();

    const auto refreshChecked = [this, check, checked] {
        RunnerUpdate& updates = m_s.runners.updates();
        bool installed = false;
        for (const RunnerSpec* runner : m_s.runners.specs())
            installed = installed || (!runner->shipsWithLauncher() && m_s.runners.hasInstall(runner->id));
        const bool checking = updates.checking();
        check->setEnabled(!checking && installed);
        check->setText(checking ? tr("Checking...") : tr("Check for updates"));
        const QDateTime at = updates.checkedAt().toLocalTime();
        if (updates.failed()) {
            const QString ago = at.isValid() ? Format::ago(at) : QString();
            checked->setText(ago.isEmpty() ? tr("Couldn't check runner updates")
                                           : tr("Couldn't check runner updates \u00B7 last check %1").arg(ago));
        } else if (checking) {
            checked->setText(tr("Asking the runners' repositories for their newest releases and commits..."));
        } else if (at.isValid()) {
            const QString ago = Format::ago(at);
            checked->setText(ago == Format::ago(QDateTime::currentDateTime())
                                 ? tr("Runner updates checked just now")
                                 : tr("Runner updates checked %1").arg(ago));
        } else {
            checked->setText(installed ? tr("Runner updates not checked yet") : tr("No runners installed yet"));
        }
        checked->setRole(updates.failed() ? Theme::Role::Text2 : Theme::Role::Text3);
        checked->setToolTip(updates.failed() ? updates.quietError() : QString());
    };
    refreshChecked();
    connect(check, &Button::clicked, this, [this] { m_s.runners.checkForUpdates(); });
    connect(&m_s.runners, &RunnerManager::updatesChanged, this, [this, refreshChecked] {
        refreshChecked();
        for (RunnerCard* c : std::as_const(m_cards))
            c->refresh();
        // an update makes a runner build again: what it needs may have changed with it
        refreshToolchains();
    });
    // the first install makes the button usable, and an uninstall can take the last one away
    connect(&m_s.runners, &RunnerManager::stateChanged, this, [refreshChecked](const QString&) { refreshChecked(); });
    connect(&m_s.runners, &RunnerManager::catalogChanged, this, [this, refreshChecked](const QString&) {
        refreshChecked();
        refreshToolchains();
    });

    connect(&m_s.runners, &RunnerManager::catalogChanged, this, [this](const QString& id) {
        // removed from the catalogue, or changed enough to need a new card: reorder() builds the one
        // the current spec calls for. deleteLater, because a card's own button may be what removed it.
        if (RunnerCard* card = m_cards.take(id)) {
            m_list->removeWidget(card);
            card->hide();
            card->deleteLater();
        }
        reorder();
    });
    connect(&m_s.runners, &RunnerManager::changed, this, [this](const QString& id) {
        if (installingId() != m_busy || onPc() != m_onPc)
            reorder();
        for (RunnerCard* c : std::as_const(m_cards))
            c->refresh();
        // installing or removing one changes which runners a build would wait on, so the notice and
        // the blocked cards are taken from the cached probe again rather than left as they were
        refreshToolchains();
        Q_UNUSED(id);
    });
    // a game or a pre-cache starting or ending changes what a runner may do (Uninstall waits for it)
    const auto refreshCards = [this] {
        for (RunnerCard* c : std::as_const(m_cards))
            c->refresh();
    };
    connect(&m_s.emulator, &EmulatorController::stateChanged, this, refreshCards);
    connect(&m_s.warmup, &WarmupController::stateChanged, this, refreshCards);
    connect(&m_s.settings, &AppSettings::changed, this, [this] {
        for (RunnerCard* c : std::as_const(m_cards))
            c->refresh();
        refreshExpandAll();
    });
    connect(&m_s.hardware, &HardwareMonitor::changed, this, [this, gpuName, why] {
        gpuName->setText(m_s.hardware.gpuLabel());
        why->setText(RunnerUi::recommendation(m_s).reason);
        reorder();
        for (RunnerCard* c : std::as_const(m_cards))
            c->refresh();
    });
}

bool RunnersPage::anyExpanded() const
{
    return std::any_of(m_cards.cbegin(), m_cards.cend(), [](const RunnerCard* c) { return c->expanded(); });
}

void RunnersPage::refreshExpandAll()
{
    const bool open = anyExpanded();
    m_expandAll->setText(open ? tr("Collapse all") : tr("Expand all"));
    m_expandAll->setIconName(open ? QStringLiteral("chevron-up") : QStringLiteral("chevron-down"));
}

QStringList RunnersPage::toolsNeeded() const
{
    QStringList out;
    for (const RunnerSpec* runner : m_s.runners.specs()) {
        for (const QString& tool : runner->requiredTools()) {
            if (!out.contains(tool))
                out << tool;
        }
    }
    return out;
}

void RunnersPage::refreshToolchains()
{
    // Only the runners that would build now: one already installed has nothing to compile, and its
    // card has no Install to disable.
    using S = RunnerManager::State;
    QList<RunnerTools> runners;
    for (const RunnerSpec* runner : m_s.runners.specs()) {
        const QStringList tools = runner->requiredTools();
        if (tools.isEmpty())
            continue;
        const S state = m_s.runners.status(runner->id).state;
        if (state == S::Installed || state == S::Installing || state == S::Missing)
            continue;
        runners.append(RunnerTools{runner->id, runner->name, tools});
    }
    const ToolchainReport report = m_s.toolchains.report();
    const ToolchainNotice notice = noticeFor(report, runners);
    m_toolNote->setText(notice.text);
    m_toolRow->setVisible(!notice.text.isEmpty());
    // the pages that fix what is missing, one link each; rebuilt only when that list changes, since
    // an install's progress runs this on every chunk and a button replaced mid-press loses its click
    if (notice.actions != m_toolLinkActions) {
        m_toolLinkActions = notice.actions;
        for (QWidget* w : std::as_const(m_toolLinkButtons)) {
            m_toolLinkRow->removeWidget(w);
            w->deleteLater();
        }
        m_toolLinkButtons.clear();
        for (const QString& action : notice.actions) {
            const QString label = action.section(QLatin1Char('|'), 0, 0);
            const QString url = action.section(QLatin1Char('|'), 1);
            if (url.isEmpty())
                continue;
            auto* link = new Button(tr("Get %1").arg(label), Button::Variant::Link, Button::Size::Tiny, QStringLiteral("external"));
            link->setObjectName(QStringLiteral("toolchainLink-") + label);
            connect(link, &Button::clicked, this, [url] { QDesktopServices::openUrl(QUrl(url)); });
            m_toolLinkRow->addWidget(link);
            m_toolLinkButtons << link;
        }
    }
    m_toolLinks->setVisible(!m_toolLinkButtons.isEmpty());
    // each blocked card says which tool it waits for, and its Install stays disabled until it lands
    for (RunnerCard* card : std::as_const(m_cards)) {
        QString why;
        if (notice.blockedIds.contains(card->runnerId())) {
            for (const RunnerSpec* runner : m_s.runners.specs()) {
                if (runner->id != card->runnerId())
                    continue;
                for (const QString& tool : runner->requiredTools()) {
                    const ToolCheck* check = report.find(tool);
                    if (check && check->state != ToolCheck::State::Ready) {
                        // short enough to sit under the card's actions without wrapping across the panel
                        const QString shortName = check->state == ToolCheck::State::MissingWindowsSdk
                                                      ? tr("the Windows SDK")
                                                      : tool == QLatin1String("msvc") ? tr("the C++ build tools") : check->name;
                        why = shortName;
                        break;
                    }
                }
                break;
            }
        }
        card->setBlockedBy(why);
    }
}

QString RunnersPage::installingId() const
{
    for (const RunnerSpec* runner : m_s.runners.specs())
        if (m_s.runners.status(runner->id).state == RunnerManager::State::Installing)
            return runner->id;
    return {};
}

QSet<QString> RunnersPage::onPc() const
{
    using S = RunnerManager::State;
    QSet<QString> out;
    for (const RunnerSpec* r : m_s.runners.specs()) {
        const S state = m_s.runners.status(r->id).state;
        if (r->shipsWithLauncher() || state == S::Installed || state == S::UpdateAvailable || state == S::Installing)
            out.insert(r->id);
    }
    return out;
}

void RunnersPage::reorder()
{
    m_busy = installingId();
    m_onPc = onPc();
    for (RunnerCard* c : std::as_const(m_cards))
        m_list->removeWidget(c);
    m_list->removeWidget(m_installedHead);
    m_list->removeWidget(m_availableHead);
    QList<RunnerCard*> here;
    QList<RunnerCard*> available;
    for (const RunnerSpec* r : RunnerUi::displayOrder(m_s, m_busy)) {
        // a runner the catalogue gained after this page was built has no card yet
        auto card = m_cards.constFind(r->id);
        if (card == m_cards.cend())
            card = m_cards.insert(r->id, new RunnerCard(m_s, *r));
        (m_onPc.contains(r->id) ? here : available) << *card;
    }
    m_installedCount->setText(QString::number(here.size()));
    m_availableCount->setText(QString::number(available.size()));
    m_list->addWidget(m_installedHead);
    for (RunnerCard* c : std::as_const(here)) {
        m_list->addWidget(c);
        // adding a widget reparents (and hides) it: a card (re)built after the page was
        // shown stays invisible until it is shown again (an edited description rebuilds
        // its card)
        c->show();
    }
    m_availableHead->setVisible(!available.isEmpty());
    m_list->addWidget(m_availableHead);
    for (RunnerCard* c : std::as_const(available)) {
        m_list->addWidget(c);
        c->show();
    }
}
