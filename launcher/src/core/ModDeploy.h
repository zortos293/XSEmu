#pragma once

#include "ModLibrary.h"
#include "Runner.h"

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

struct Game;

// A game's enabled mods, put in place for one run the way its runner can load them (RunnerSpec::mods,
// docs/launcher-mods.md), and taken away after it. The game's own folder is never written.
//   Game files  a linked folder, <game's parent>/.xsemu-mods/<game>: a hard link to each of the
//               game's files, the mods' files in place of the ones they replace. The run gets it as
//               the game's folder. It is deleted after the run.
//   Plugins     each copied, by file name, into the folder the runner loads plugins from; a file of
//               that name already there is moved aside to <mods>/applied/<game>-backup first.
// <mods>/applied/<game>.json records each step before it is taken, so undo() puts everything back
// after the run, before the game plays again (with this runner or another), and at the next start
// after the launcher stopped mid-run.
//
//   const ModDeploy::Plan plan = ModDeploy::plan(library, game.titleId());
//   const ModDeploy::Applied a = ModDeploy::apply(spec, plan, library.root(), game, tokens);
//   ... run with a.gameFolder as the game's folder ...
//   ModDeploy::undo(library.root(), game.titleId());
namespace ModDeploy {

// Two or more enabled mods carry the same file: the one last in load order wins it.
struct Conflict {
    QString file;     // as the winner spells it (a plugin: its file name)
    QStringList mods; // their ids in load order; last() is the winner
};

struct Plan {
    QList<QPair<QString, QString>> files;   // {path in the game, the winning mod's copy}, by path
    QList<QPair<QString, QString>> plugins; // {file name, the winning mod's copy}, by name
    QList<Conflict> conflicts;
    QStringList mods;                       // the enabled mods' ids, in load order
    QStringList pluginMods;                 // those of them that are plugins
    bool isEmpty() const { return files.isEmpty() && plugins.isEmpty(); }
};

// The game's enabled mods (ModLibrary::order), each file to the last mod in load order that has it.
// Paths and names are compared case-insensitively, as Windows opens them.
Plan plan(const ModLibrary& library, const QString& game);

struct Applied {
    QString gameFolder;  // what the run uses as the game's folder: the linked folder, else the game's
    int files = 0;       // mod files in the linked folder
    int plugins = 0;     // plugins put where the runner loads them
    QStringList skipped; // what the runner cannot load, one line each, for the run's log
    QString error;       // why they could not be put in place; nothing is left applied
    bool ok() const { return error.isEmpty(); }
};

// Puts the plan in place for spec (runnerTokens: RunnerSpec::tokens, for {runnerDir}/{installDir}).
// Undoes what any earlier run left first, for every game, and refuses while that cannot be done or
// another launcher that is still running put it there. A runner that loads no mods, or an empty plan, applies
// nothing and plays the game's own folder.
Applied apply(const RunnerSpec& spec, const Plan& plan, const QString& modsRoot, const Game& game,
              const QList<QPair<QString, QString>>& runnerTokens);

// Undoes what a run put in place for the game (nothing to undo: true). On false the record stays for
// the next try, and error says what could not be put back; it never touches what another launcher
// that is still running put in place (ownerRunning).
bool undo(const QString& modsRoot, const QString& game, QString* error = nullptr);
// undo() for every game a run left something for, except what a launcher still running put in place
// (its game may be playing from it); the games it left.
QStringList undoAll(const QString& modsRoot);
// The launcher that put the game's mods in place is another process that is still running: the record's
// pid runs and started when the record says (a pid reused by another program does not count).
bool ownerRunning(const QString& modsRoot, const QString& game);
// When a running process started, as an opaque number (GetProcessTimes on Windows, /proc/<pid>/stat
// elsewhere); 0 when it is not running or cannot be read.
qint64 processStartedAt(qint64 pid);
// The runner the game's mods are in place for, while they are; empty when none are.
QString appliedFor(const QString& modsRoot, const QString& game);

// <game's parent>/.xsemu-mods/<game>: on the game's drive, so its files can be hard links.
QString linkedFolder(const Game& game);
// A hard link to an existing file (CreateHardLinkW on Windows, link(2) elsewhere); false when the
// drive has none or the two are on different drives.
bool hardLink(const QString& existing, const QString& link);

// How the runner plays mods, for Game details and the Mods page: "This runner doesn't load mods." for
// one that cannot.
QString describe(const RunnerSpec& spec);

}
