#include "Sections.h"
#include "SettingsKit.h"

#include "app/Services.h"
#include "core/HardwareInfo.h"
#include "core/Paths.h"
#include "core/WineLauncher.h"
#include "widgets/Button.h"
#include "widgets/InfoNote.h"
#include "widgets/Text.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QUrl>

// Linux only (docs/launcher-linux.md). What runs a runner's Windows program: AppSettings::linuxTool,
// the Proton build (linuxProton) and the umu-run and wine programs (linuxUmuRun, linuxWine); what
// this PC has is read again each time the section shows (WineLauncher::discover).
QWidget* SettingsSections::linuxCompat(Services& s)
{
    using SettingsKit::PathField;
    const SettingsKit::Section sec = SettingsKit::makeSection(
        QStringLiteral("Linux"), QStringLiteral("Windows runners run through Proton or Wine. Each runner gets a Wine prefix of its own, set up the first time it plays."));
    sec.caps(QStringLiteral("Compatibility tool"));
    auto* tool = SettingsKit::dropdown({{QStringLiteral("Automatic"), QStringLiteral("auto")}, {QStringLiteral("umu-run"), QStringLiteral("umu")},
                                        {QStringLiteral("Proton"), QStringLiteral("proton")}, {QStringLiteral("Wine"), QStringLiteral("wine")}},
                                       s.settings.linuxTool(), 220);
    QObject::connect(tool, &QComboBox::activated, sec.page, [&s, tool] { s.settings.setLinuxTool(tool->currentData().toString()); });
    sec.row(QStringLiteral("Runs Windows runners with"),
            QStringLiteral("Automatic uses umu-run (Proton in Steam's container) when it is installed, else a Proton build directly, else Wine."), tool);

    auto* proton = SettingsKit::dropdown({}, {}, 220);
    QObject::connect(proton, &QComboBox::activated, sec.page, [&s, proton] { s.settings.setLinuxProton(proton->currentData().toString()); });
    auto* protonChoose = new Button(QStringLiteral("Choose folder..."), Button::Variant::Secondary, Button::Size::Small);
    QObject::connect(protonChoose, &QAbstractButton::clicked, sec.page, [&s, page = sec.page] {
        const QString dir = QFileDialog::getExistingDirectory(page->window(), QStringLiteral("Choose a Proton folder (the one holding its proton script)"), QDir::homePath());
        if (!dir.isEmpty())
            s.settings.setLinuxProton(dir);
    });
    auto* protonBox = new QWidget;
    auto* protonRow = new QHBoxLayout(protonBox);
    protonRow->setContentsMargins(0, 0, 0, 0);
    protonRow->setSpacing(8);
    protonRow->addWidget(proton);
    protonRow->addWidget(protonChoose);
    sec.row(QStringLiteral("Proton build"),
            QStringLiteral("Automatic picks Proton - Experimental on NVIDIA, and the newest GE-Proton (11-16 or later) or proton-cachyos on AMD. "
                           "Choose folder... names a build installed anywhere else."),
            protonBox);

    // a program row: the program in use, Choose... to name another, Reset to find it on PATH again
    const auto programRow = [&sec](const QString& label, const QString& help, PathField** field, Button** choose, Button** reset) {
        auto* box = new QWidget;
        auto* h = new QHBoxLayout(box);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        *field = new PathField;
        (*field)->setFixedWidth(240);
        *choose = new Button(QStringLiteral("Choose..."), Button::Variant::Secondary, Button::Size::Small);
        *reset = new Button(QStringLiteral("Reset"), Button::Variant::Ghost, Button::Size::Small);
        h->addWidget(*field);
        h->addWidget(*choose);
        h->addWidget(*reset);
        sec.row(label, help, box);
    };
    PathField* umuField = nullptr;
    Button* umuChoose = nullptr;
    Button* umuReset = nullptr;
    programRow(QStringLiteral("umu-run"), QStringLiteral("From umu-launcher. Found on PATH unless you choose one."), &umuField, &umuChoose, &umuReset);
    PathField* wineField = nullptr;
    Button* wineChoose = nullptr;
    Button* wineReset = nullptr;
    programRow(QStringLiteral("Wine"), QStringLiteral("Used only when Wine is the tool. Direct3D 12 needs vkd3d-proton in that Wine."), &wineField, &wineChoose, &wineReset);
    QObject::connect(umuChoose, &QAbstractButton::clicked, sec.page, [&s, page = sec.page] {
        const QString file = QFileDialog::getOpenFileName(page->window(), QStringLiteral("Choose umu-run"), QDir::homePath());
        if (!file.isEmpty())
            s.settings.setLinuxUmuRun(file);
    });
    QObject::connect(umuReset, &QAbstractButton::clicked, sec.page, [&s] { s.settings.setLinuxUmuRun({}); });
    QObject::connect(wineChoose, &QAbstractButton::clicked, sec.page, [&s, page = sec.page] {
        const QString file = QFileDialog::getOpenFileName(page->window(), QStringLiteral("Choose a wine program"), QDir::homePath());
        if (!file.isEmpty())
            s.settings.setLinuxWine(file);
    });
    QObject::connect(wineReset, &QAbstractButton::clicked, sec.page, [&s] { s.settings.setLinuxWine({}); });

    sec.caps(QStringLiteral("On this PC"));
    auto* inUse = SettingsKit::status({});
    inUse->setWordWrap(true);
    inUse->setMaximumWidth(360);
    inUse->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    SettingsKit::Row* inUseRow = sec.row(QStringLiteral("Runs with"), {}, inUse);
    auto* prefixes = new PathField(QDir(Paths::launcherDataDir()).filePath(QStringLiteral("prefixes")));
    prefixes->setFixedWidth(240);
    auto* open = new Button(QStringLiteral("Open"), Button::Variant::Secondary, Button::Size::Small);
    auto* prefixBox = new QWidget;
    auto* ph = new QHBoxLayout(prefixBox);
    ph->setContentsMargins(0, 0, 0, 0);
    ph->setSpacing(8);
    ph->addWidget(prefixes);
    ph->addWidget(open);
    sec.row(QStringLiteral("Wine prefixes"), QStringLiteral("One folder per runner. Delete one to have it set up again on the next Play."), prefixBox);
    QObject::connect(open, &QAbstractButton::clicked, sec.page, [] {
        const QString dir = QDir(Paths::launcherDataDir()).filePath(QStringLiteral("prefixes"));
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });

    const auto sync = [&s, tool, proton, umuField, umuReset, wineField, wineReset, inUse, inUseRow] {
        const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        const WineLauncher::Found found = WineLauncher::discover(env);
        tool->setCurrentIndex(qMax(0, tool->findData(WineLauncher::toolKey(WineLauncher::toolFromKey(s.settings.linuxTool())))));
        proton->clear();
        proton->addItem(QStringLiteral("Automatic"), QString());
        for (const WineLauncher::ProtonBuild& b : found.protons)
            proton->addItem(b.name, b.path);
        const QString chosen = s.settings.linuxProton();
        if (!chosen.isEmpty() && proton->findData(chosen) < 0)
            proton->addItem(QFileInfo(chosen).fileName(), chosen);
        proton->setCurrentIndex(qMax(0, proton->findData(chosen)));
        umuField->setPath(s.settings.linuxUmuRun().isEmpty() ? (found.umuRun.isEmpty() ? QStringLiteral("Not found on PATH") : found.umuRun) : s.settings.linuxUmuRun());
        umuReset->setEnabled(!s.settings.linuxUmuRun().isEmpty());
        wineField->setPath(s.settings.linuxWine().isEmpty() ? (found.wine.isEmpty() ? QStringLiteral("Not found on PATH") : found.wine) : s.settings.linuxWine());
        wineReset->setEnabled(!s.settings.linuxWine().isEmpty());
        const WineLauncher::Choice c = WineLauncher::choose(found, WineLauncher::prefs(s.settings), s.hardware.info().gpuVendorId);
        inUse->setText(c.problem.isEmpty() ? c.why : c.problem);
        inUse->setRole(c.problem.isEmpty() ? Theme::Role::Text2 : Theme::Role::Warning);
        QStringList tools;
        for (const auto& [name, path] : {std::pair{QStringLiteral("winetricks"), found.winetricks}, std::pair{QStringLiteral("cabextract"), found.cabextract}})
            tools << QStringLiteral("%1 %2").arg(name, path.isEmpty() ? QStringLiteral("(not found)") : QStringLiteral("(found)"));
        inUseRow->setHelp(QStringLiteral("A runner's first setup may also need %1.").arg(tools.join(QStringLiteral(" and "))));
    };
    sync();
    SettingsKit::onShow(sec.page, sync);
    QObject::connect(&s.settings, &AppSettings::changed, sec.page, [sync](const QString& key) {
        if (key.startsWith(QLatin1String("linux/")))
            sync();
    });
    QObject::connect(&s.hardware, &HardwareMonitor::changed, sec.page, sync);
    sec.add(new InfoNote(QStringLiteral("On Linux a game opens in a window of its own, with the game bar beside it. A runner's card says how well it is known to work there.")), 20);
    sec.finish();
    return sec.page;
}
