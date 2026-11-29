#pragma once

#include "core/RunnerManager.h"

#include <QList>
#include <QString>

class Badge;
class QWidget;
class Services;

// Pieces every runner surface shares (Runners page, the "Runs with" picker, launch errors).
namespace RunnerUi {

QString owner(const RunnerSpec& spec);        // "avatarmanz"; "built in" for XSEmu
QString repoLine(const RunnerSpec& spec);     // "github.com/owner/name · pinned c9c932c · GPL-3.0"
QString provenance(const RunnerSpec& spec);   // "Community build, pinned version. Built from source on this PC."
Badge* vendorBadge(const RunnerSpec& spec);   // nullptr when the runner has no badge
void updatePrecacheBadge(Badge* badge, const RunnerSpec& spec, bool coreWarmupEnabled);
Badge* statusBadge(const RunnerManager::Status& status, bool isDefault);
void updateStatusBadge(Badge* badge, const RunnerManager::Status& status);
// What the runner's card says under its status ("Installed 26 Nov · 186 MB", "Builds from source on this PC").
QString statusDetail(Services& s, const RunnerSpec& spec, const RunnerManager::Status& status);
// The recommendation for this PC, computed from the real GPU, RAM and install states.
Runners::Recommendation recommendation(Services& s);
// The curated runners in display order: `first` (an install in progress), XSEmu, the recommended one,
// installed ones, then the rest.
QList<const RunnerSpec*> displayOrder(Services& s, const QString& first = {});

// "Install Kelvaroq?": what will be downloaded or built (the update, the installed version again, or
// the pin), its licence, its check, a warning when it is tuned for another GPU vendor than this PC's,
// then Install. The install starts from the dialog through installConfirmed(); confirmed() runs as it
// starts, before its first step, so a caller can record it before a synchronous failure reports it.
void confirmInstall(QWidget* window, Services& s, const QString& runnerId, std::function<void()> confirmed = {});

// "Change where VIctory is kept": where it is now, the folder it moves to (a folder picker) and the
// free space there with a warning when it is low, Move or Rebuild there for an installed runner, and
// why it can't move now (installing, building, running). proposed pre-fills the new folder.
void changeLocation(QWidget* window, Services& s, const QString& runnerId, const QString& proposed = {});

// Forgets a user-added runner: its entry, its location and switches, a default that named it (to this
// PC's recommended runner) and the games that chose it. Its files stay on disk. False with *error when
// it is a curated runner or busy.
bool removeCustomRunner(Services& s, const QString& runnerId, QString* error = nullptr);
// "Remove VIctory?": asked only while the runner is still installed; a missing or failed one is
// removed at once, since there are no files left to lose.
void confirmRemoveCustomRunner(QWidget* window, Services& s, const QString& runnerId);
// "Find VIctory's folder": a folder picker for a runner whose folder is gone, pointing it at the
// folder it moved to (its own folder, or the folder that now holds it). The entry stays.
void locateCustomRunner(QWidget* window, Services& s, const QString& runnerId);

}
