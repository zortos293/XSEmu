#include "Sections.h"
#include "SettingsKit.h"

#include "app/Services.h"
#include "widgets/InfoNote.h"
#include "widgets/Toggle.h"

// Automatic save sync between runners: AppSettings::saveSync, read by LaunchErrors::syncSaves before
// Play and when a game's Runs with choice changes (SaveSync, docs/launcher-saves.md).
QWidget* SettingsSections::saves(Services& s)
{
    const SettingsKit::Section sec = SettingsKit::makeSection(
        QStringLiteral("Saves"), QStringLiteral("How saves follow a game from one runner to another."));
    sec.caps(QStringLiteral("Between runners"));
    auto* sync = new Toggle;
    sync->setObjectName(QStringLiteral("saveSyncToggle"));
    sync->setChecked(s.settings.saveSync());
    QObject::connect(sync, &Toggle::toggled, &s.settings, &AppSettings::setSaveSync);
    sec.row(QStringLiteral("Bring saves over at Play"),
            QStringLiteral("Before a game plays, and when you change its Runs with, newer saves in any other runner's folder are converted into the "
                           "chosen runner's and put in place. If both sides changed since the last sync, you're asked which to keep."),
            sync);
    QObject::connect(&s.settings, &AppSettings::changed, sec.page, [&s, sync](const QString& key) {
        if (key == QLatin1String(AppSettings::Key::SaveSync))
            sync->setChecked(s.settings.saveSync());
    });
    sec.add(new InfoNote(QStringLiteral("Every slot a sync replaces is backed up first; restore it from the Saves page. Turned off, saves stay where "
                                        "each runner wrote them, and Transfer on the Saves page still copies them by hand.")),
            20);
    sec.finish();
    return sec.page;
}
