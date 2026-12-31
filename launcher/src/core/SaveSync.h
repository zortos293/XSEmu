#pragma once

#include "SaveTransfer.h"

#include <QDateTime>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <optional>

// Automatic save conversion between runners (docs/launcher-saves.md, "Automatic sync"). Before a game
// plays with a runner, every other save folder the launcher reads for its title is compared with that
// runner's, one container at a time, and a newer copy is converted into the runner's format and put
// in place. Only the runner about to play is written; every slot it replaces is backed up first
// (SaveTransfer::install), and nothing is ever deleted.
//
// What "newer" means comes from the title's sync record, <launcher data>/save-sync/<package>.json: for
// each container and each runner that has played it, what every runner's copy was the last time that
// runner was brought up to date. A copy changed since then is a candidate; the newest candidate by its
// save time replaces the runner's own copy when that is unchanged. When the runner's own copy changed
// too, the two diverged and the caller asks which to keep.
namespace SaveSync {

// One runner's copy of one container.
struct Copy {
    QString runner;
    QString hash; // SaveSync::hash of its snapshot
    QDateTime modified;
    qint64 bytes = 0;
};

struct Step {
    enum class Kind { Copy, Conflict };
    Kind kind = Kind::Copy;
    QString container;
    QString display;
    Copy source;                // the newest copy elsewhere that changed since the last sync
    std::optional<Copy> target; // the playing runner's own copy, when it has one
};

struct Plan {
    SaveTransfer::Title title;
    SaveTransfer::Target target;
    QList<SaveTransfer::Target> sources; // the other save folders, one per folder on disk
    QList<Step> steps;
    // every container's readable copies, the target's first; a container whose copy in the target
    // can't be read is left out, so nothing replaces it
    QMap<QString, QList<Copy>> copies;
    QStringList warnings;  // folders or containers that could not be read; they take no part
    bool hasConflicts() const;
};

// How the plan's conflicts are settled.
enum class Resolve {
    Newest,     // the copy with the newer save time wins; a replaced slot is backed up
    KeepTarget, // the playing runner keeps its copy; the other stays where it is
    Defer,      // nothing is written for them and they are asked about again at the next sync
};

struct Outcome {
    QString container;
    QString display;
    QString from; // the runner the copy came from
    QDateTime modified;
    bool replaced = false; // an existing slot was replaced (and backed up)
};

struct Result {
    QDateTime at;
    QString runner; // the runner brought up to date
    QList<Outcome> copied;
    QList<Outcome> kept;     // conflicts settled for the runner's own copy
    QList<Outcome> deferred; // conflicts left for later
    QStringList errors;
    bool changedNothing() const { return copied.isEmpty() && kept.isEmpty() && deferred.isEmpty() && errors.isEmpty(); }
};

// The content identity of a snapshot: SHA-256 of its name, display name and blobs, in hex.
QString hash(const Saves::Snapshot& snapshot);

// Reads every folder (target first, then `others`; folders without a format or sharing a root with an
// earlier one are skipped) and works out what the target needs. Read-only.
Plan plan(const SaveTransfer::Title& title, const SaveTransfer::Target& target, const QList<SaveTransfer::Target>& others,
          const QString& launcherData);

// Carries out a plan into its target and updates the sync record. Each copy is read again and checked
// against the plan's hash, written with SaveTransfer::install (which backs up what it replaces), and
// read back to verify it. The runners must be closed.
Result apply(const Plan& plan, Resolve conflicts, const QString& launcherData);

// The last sync recorded for a title, for the Saves page; none before the first one that did anything.
std::optional<Result> last(const SaveTransfer::Title& title, const QString& launcherData);

// The title's sync record file.
QString recordPath(const SaveTransfer::Title& title, const QString& launcherData);

}
