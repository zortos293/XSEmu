#include "Sections.h"
#include "SettingsKit.h"

#include "app/Services.h"
#include "core/Format.h"
#include "core/LaunchConfig.h"
#include "core/Paths.h"
#include "core/ShaderCacheInfo.h"
#include "widgets/Button.h"
#include "widgets/Dialog.h"
#include "widgets/InfoNote.h"
#include "widgets/Text.h"
#include "widgets/Toggle.h"

#include <QDesktopServices>
#include <QDir>
#include <QCoreApplication>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>
#include <QVBoxLayout>

namespace {

// A folder the cache may move to: empty, or one that already holds the emulator's cache folders.
bool isShaderCacheFolder(const QDir& dir)
{
    if (!dir.exists())
        return false;
    if (dir.isRoot() || QDir::cleanPath(dir.absolutePath()) == QDir::cleanPath(QDir::homePath()))
        return false;
    if (dir.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden))
        return true;
    for (const char* sub : {"pipelines", "driver", "translated"}) {
        if (QFileInfo(dir.filePath(QLatin1String(sub))).isDir())
            return true;
    }
    return false;
}

}

// Warm-up when the translator changes: XSEmu reports no translator id to the launcher (it is a
// build-time constant, XCL_TRANSLATOR_SOURCE_ID), so it is shown unavailable. Giant compiles: no knob
// (the admission rule is shown instead). Cache folder: XCL_DXIL_CACHE (LaunchConfig). Clear: deletes
// the emulator's own entries in it after the confirm dialog (ShaderCacheInfo::clear) and names the rest.
QWidget* SettingsSections::shaders(Services& s)
{
    const SettingsKit::Section sec = SettingsKit::makeSection(
        tr("Shaders"), tr("XSEmu Core translates console shaders to DXIL and keeps the result, so each one compiles once."));
    sec.caps(tr("Warm-up"));
    auto* offer = new Toggle;
    offer->setObjectName(QStringLiteral("xsemuWarmup"));
    offer->setChecked(s.settings.xsemuWarmup());
    QObject::connect(offer, &Toggle::toggled, &s.settings, &AppSettings::setXsemuWarmup);
    QObject::connect(&s.settings, &AppSettings::changed, sec.page, [&s, offer](const QString& key) {
        if (key == QLatin1String(AppSettings::Key::XsemuWarmup))
            offer->setChecked(s.settings.xsemuWarmup());
    });
    sec.row(tr("Offer a warm-up at Play"),
            tr("XSEmu Core checks for shaders this PC hasn't compiled yet, and Play offers to compile them before the game starts. The Warm-up page can compile them any time. Off, games start at once and compile shaders as they need them."),
            offer);
    auto* onChange = new Toggle;
    sec.row(tr("Warm up when the translator changes"),
            tr("Runs the blocking warm-up before launch after an XSEmu Core update. Skipped when nothing changed."), onChange)
        ->setUnavailable(tr("XSEmu Core doesn't report its translator version to the launcher yet."));
    sec.row(tr("RAM floor"), tr("Compiles wait while less than this is free, in the warm-up and in games."),
            SettingsKit::status(tr("1 GB free"), Theme::Role::Text));
    sec.add(new InfoNote(tr("XSEmu Core uses as much memory as it needs. Each compile starts when its estimated peak fits in free RAM minus the 1 GB floor, and waits in a queue until memory frees otherwise. There is no fixed limit on giant compiles.")), 12);

    sec.caps(tr("Cache"));
    auto* pathRow = new QWidget;
    auto* ph = new QHBoxLayout(pathRow);
    ph->setContentsMargins(0, 12, 0, 12);
    ph->setSpacing(8);
    auto* path = new SettingsKit::PathField;
    auto* change = new Button(tr("Change..."), Button::Variant::Secondary, Button::Size::Small);
    auto* reset = new Button(tr("Use default"), Button::Variant::Ghost, Button::Size::Small);
    ph->addWidget(path, 1);
    ph->addWidget(reset);
    ph->addWidget(change);
    sec.add(pathRow);
    auto* pathNote = new Label({}, Label::Style::Caption, Theme::Role::Text3);
    pathNote->setWordWrap(true);
    sec.add(pathNote);

    auto* size = new Label({}, Label::Style::SmallStrong);
    auto* open = new Button(tr("Open folder"), Button::Variant::Secondary, Button::Size::Small);
    auto* clear = new Button(tr("Clear cache..."), Button::Variant::DangerSecondary, Button::Size::Small);
    clear->setObjectName(QStringLiteral("clearShaderCache"));
    SettingsKit::Row* sizeRow = sec.row(tr("Cache size"));
    sizeRow->addControl(size);
    sizeRow->addControl(open);
    sizeRow->addControl(clear);

    const QPointer<QWidget> page = sec.page;
    const auto refresh = [&s, path, pathNote, change, reset, size, sizeRow, clear] {
        const ShaderCacheInfo& info = s.shaderCache.snapshot();
        const QString dir = Paths::dxilCacheDir();
        path->setPath(dir);
        const bool fromEnv = LaunchConfig::shaderCacheDirFromEnvironment();
        change->setEnabled(!fromEnv);
        reset->setVisible(!fromEnv && !s.settings.shaderCacheDirOverride().isEmpty());
        pathNote->setText(fromEnv ? tr("Set by XCL_DXIL_CACHE in the environment.") : QString());
        pathNote->setVisible(fromEnv);
        if (!s.shaderCache.hasSnapshot() || info.dxilDir != dir) {
            sizeRow->setHelp(tr("Reading the cache..."));
            size->setText(tr("Measuring..."));
            clear->setEnabled(false);
            return;
        }
        const QString pipelines = info.pipelines < 0 ? tr("No pipelines recorded yet")
                                                     : tr("%1 pipelines recorded").arg(Format::count(info.pipelines));
        const QString blobs = info.blobs < 0 ? QString() : tr(", %1 driver blobs").arg(Format::count(info.blobs));
        sizeRow->setHelp(pipelines + blobs + tr(", shared by all your games."));
        size->setText(info.exists ? Format::bytes(info.totalBytes) : tr("Empty"));
        const QString blocked = s.gate.isFree() ? QString() : s.gate.blockedReason(ProcessGate::Action::StartWarmup);
        clear->setEnabled(info.exists && blocked.isEmpty());
        clear->setToolTip(blocked);
    };
    refresh();

    QObject::connect(open, &Button::clicked, sec.page, [] {
        const QString dir = Paths::dxilCacheDir();
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    QObject::connect(change, &Button::clicked, sec.page, [&s, page, pathNote] {
        const QString dir = QFileDialog::getExistingDirectory(page->window(), tr("Choose a folder for the shader cache"));
        if (dir.isEmpty())
            return;
        if (!isShaderCacheFolder(QDir(dir))) {
            pathNote->setText(tr("Pick an empty folder or an existing XSEmu Core shader cache."));
            pathNote->show();
            return;
        }
        s.settings.setShaderCacheDirOverride(dir);
    });
    QObject::connect(reset, &Button::clicked, sec.page, [&s] { s.settings.setShaderCacheDirOverride({}); });
    QObject::connect(clear, &Button::clicked, sec.page, [&s, page] {
        const ShaderCacheInfo& info = s.shaderCache.snapshot();
        auto* d = new Dialog(page->window(), 460);
        d->setIcon(QStringLiteral("trash"), int(Theme::Tone::Danger));
        d->setTitle(tr("Clear the shader cache?"));
        const QString what = info.pipelines > 0 ? tr("%1 pipelines").arg(Format::count(info.pipelines)) : tr("every compiled shader");
        const QString amount = info.totalBytes >= 0 ? QStringLiteral(" (%1)").arg(Format::bytes(info.totalBytes)) : QString();
        auto* text = new Label(tr("This deletes %1%2 for all your games. Each game stalls on its next run until you warm it up again.").arg(what, amount),
                               Label::Style::Body, Theme::Role::Text2);
        text->setWordWrap(true);
        d->body()->addWidget(text);
        auto* driver = new Label(tr("The graphics driver's own cache isn't touched."), Label::Style::Small, Theme::Role::Text3);
        driver->setWordWrap(true);
        d->body()->addWidget(driver);
        auto* cancel = new Button(tr("Cancel"), Button::Variant::Secondary, Button::Size::Large);
        auto* confirm = new Button(tr("Clear cache"), Button::Variant::Danger, Button::Size::Large);
        d->addButton(cancel);
        d->addButton(confirm);
        QObject::connect(cancel, &Button::clicked, d, &Dialog::dismiss);
        QObject::connect(confirm, &Button::clicked, d, [&s, d, driver, confirm, cancel] {
            QString error;
            if (!s.gate.isFree())
                error = s.gate.blockedReason(ProcessGate::Action::StartWarmup);
            else if (const ProcessGate::External other = s.gate.external(); other.busy())
                error = other.reason();
            if (!error.isEmpty()) {
                driver->setText(error);
                driver->setRole(Theme::Role::Danger);
                return;
            }
            // deleting a large cache takes a while, so it runs off the UI thread
            confirm->setEnabled(false);
            cancel->setEnabled(false);
            confirm->setText(tr("Clearing..."));
            const QPointer<Dialog> dialog = d;
            const QPointer<ShaderCacheMonitor> monitor = &s.shaderCache;
            const QString dir = Paths::dxilCacheDir();
            QThreadPool::globalInstance()->start([dialog, monitor, dir, driver, confirm, cancel] {
                const ShaderCacheInfo::Cleared cleared = ShaderCacheInfo::clear(dir);
                QMetaObject::invokeMethod(qApp, [dialog, monitor, cleared, driver, confirm, cancel] {
                    if (monitor)
                        monitor->refresh();
                    if (!dialog)
                        return;
                    cancel->setEnabled(true);
                    if (!cleared.error.isEmpty()) {
                        driver->setText(cleared.error);
                        driver->setRole(Theme::Role::Danger);
                        confirm->setText(tr("Clear cache"));
                        confirm->setEnabled(true);
                        return;
                    }
                    if (!cleared.kept.isEmpty()) {
                        driver->setText(tr("Cleared. These aren't XSEmu Core's, so they were kept: %1.").arg(cleared.kept.join(QStringLiteral(", "))));
                        driver->setRole(Theme::Role::Text2);
                        confirm->hide();
                        cancel->setText(tr("Close"));
                        return;
                    }
                    dialog->dismiss();
                });
            });
        });
        d->open();
    });
    QObject::connect(&s.settings, &AppSettings::changed, sec.page, [refresh](const QString& key) {
        if (key == QLatin1String(AppSettings::Key::ShaderCacheDir) || key == QLatin1String(AppSettings::Key::RecentWarmups))
            refresh();
    });
    QObject::connect(&s.gate, &ProcessGate::changed, sec.page, refresh);
    QObject::connect(&s.shaderCache, &ShaderCacheMonitor::changed, sec.page, refresh);
    SettingsKit::onShow(sec.page, [&s] { s.shaderCache.refreshIfStale(); });
    sec.finish();
    return sec.page;
}
