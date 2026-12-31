#pragma once

#include "Runner.h"

class AppSettings;

#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

// How a runner's Windows program starts on Linux (docs/launcher-linux.md). The launcher finds
// umu-run (preferred: Proton the way Steam runs it, in its pressure-vessel container), else a Proton
// build run directly, else a Wine program the player names, as AppSettings' Linux choice says. Each
// runner has a prefix of its own under <launcher data>/prefixes/<id>, set up the first time it runs
// (and again when its recipe changes: winetricks verbs, files put into drive_c), as the catalog's
// "linux" block says.
//
// A run is one POSIX sh process: setupScript() sets the prefix up when its stamp is not this recipe's,
// then execs the tool with the program and its arguments. Play and Warm-up start it the same way
// (wrap), and ProcessTree tracks and stops everything it starts, wineserver and the container included.
//
//   const WineLauncher::Choice c = WineLauncher::choose(WineLauncher::discover(env), prefs, vendor);
//   if (c.problem.isEmpty()) { const auto w = WineLauncher::wrap(c, spec, exe, args, env, vendor, shared); p->setProcessEnvironment(w.environment); p->startTree(w.program, w.arguments); }
namespace WineLauncher {

enum class Tool { Auto, Umu, Proton, Wine };
QString toolKey(Tool tool); // "auto", "umu", "proton", "wine": how AppSettings keeps it
Tool toolFromKey(const QString& key);

struct ProtonBuild {
    QString name; // its folder's name: "Proton - Experimental", "GE-Proton11-17"
    QString path; // the folder that holds its proton script
};

// What this PC has. Every path is absolute; empty: not found.
struct Found {
    QString umuRun;
    QList<ProtonBuild> protons; // newest first within each root, the roots in steamRoots() order
    QString wine;
    QString winetricks;
    QString curl;
    QString sha256sum;
    QString cabextract;
    QString steamRoot; // the first Steam install found (STEAM_COMPAT_CLIENT_INSTALL_PATH for Proton)
};

// What the player chose in Settings (AppSettings::linuxTool and the paths beside it).
struct Prefs {
    Tool tool = Tool::Auto;
    QString umuRun; // empty: umu-run on PATH
    QString proton; // a Proton folder; empty: picked by the rule below
    QString wine;   // a wine program; empty: wine on PATH
};

struct Choice {
    Tool tool = Tool::Auto; // Umu, Proton or Wine once chosen
    QString program;        // umu-run, the proton script, or wine
    QString proton;         // the Proton folder (PROTONPATH for umu-run); empty: umu-run gets its own
    QString why;            // one line for the run log: what runs it and why that one
    QString problem;        // why nothing can run a Windows program here; empty when something can
};

// The Steam installs under this home: ~/.local/share/Steam, ~/.steam/root, ~/.steam/steam and the
// Flatpak Steam's, each once (by its real path), the ones that exist.
QStringList steamRoots(const QProcessEnvironment& env);
// The library folders a libraryfolders.vdf names ("path" entries), in order.
QStringList libraryFolders(const QString& vdf);
// Every Proton build: compatibilitytools.d of each Steam root and /usr/share/steam/compatibilitytools.d
// (%XSEMU_SYSTEM_COMPAT_TOOLS% stands in for it), and steamapps/common/Proton* in each library.
QList<ProtonBuild> findProtons(const QProcessEnvironment& env);
// The PATH lookups and the Proton builds, from env (PATH, HOME, XDG_DATA_HOME).
Found discover(const QProcessEnvironment& env);

// The GE-Proton 11 builds before 11-16 crash RADV once host ray tracing starts, so auto never picks
// them; any other build may be picked.
bool autoPickable(const QString& protonName);
// The Proton auto picks for this GPU: on NVIDIA Proton - Experimental first; on AMD the newest
// GE-Proton or proton-cachyos that auto may pick (they can run FSR 4), else Proton - Experimental;
// else the first auto may pick. Empty when there is none.
ProtonBuild pickProton(const QList<ProtonBuild>& protons, quint32 gpuVendorId);
// The tool a run uses: the one chosen, or with Auto umu-run, else a Proton build, else wine.
Choice choose(const Found& found, const Prefs& prefs, quint32 gpuVendorId);

// <launcher data>/prefixes/<runner id>, the runner's own prefix. Its Wine prefix (drive_c) is pfx/
// inside it: Proton keeps it there, and umu-run makes pfx a link to the folder itself.
QString prefixDir(const QString& runnerId);
QString driveC(const QString& prefix);
// What the prefix's stamp says once it is set up for this runner with this tool: changes when the
// recipe or the tool does, so the setup runs again.
QString recipeStamp(const RunnerSpec& spec, Tool tool);
bool prefixReady(const RunnerSpec& spec, const QString& prefix, Tool tool);
// The PC's tools the prefix setup still needs and does not have (winetricks for verbs; curl and
// sha256sum, and cabextract for a cabinet, for prefix files), by name; empty once it is set up.
QStringList missingSetupTools(const RunnerSpec& spec, const QString& prefix, const Choice& choice, const Found& found);

// Whether the file is a Windows program (starts with "MZ"): only those go through Wine, so a native
// stand-in (the tests') runs as it is.
bool isWindowsProgram(const QString& path);

// A started run: sh -c <script> xsemu-wine <program> <arguments...>, with this environment.
struct Wrapped {
    QString program;
    QStringList arguments;
    QProcessEnvironment environment;
};
// env plus what the tool needs (WINEPREFIX, GAMEID and PROTONPATH for umu-run, STEAM_COMPAT_* for
// Proton, WINEPREFIX for wine), PRESSURE_VESSEL_FILESYSTEMS_RW for the shared folders outside the
// home, and the runner's Wine environment for this GPU vendor (tokens filled in, *_PATH and *_DIR
// folders made). The program and the setup's commands are found through env's PATH.
Wrapped wrap(const Choice& choice, const RunnerSpec& spec, const QString& prefix, const QString& program, const QStringList& arguments,
             const QProcessEnvironment& env, quint32 gpuVendorId, const QStringList& sharedFolders,
             const QList<QPair<QString, QString>>& tokens, const Found& found);
// The script wrap runs: the prefix's setup unless it is stamped with this recipe, then exec. Setup
// steps say what they do as they go, and a failure ends it with an "Error: ..." line and exit code 1.
QString setupScript(const Choice& choice, const RunnerSpec& spec, const QString& prefix, const Found& found);
// A host path as a Windows program under Wine sees it, on the Z: drive Wine maps to /:
// "/home/p/Games/x" is "Z:\home\p\Games\x". Empty stays empty.
QString windowsPath(const QString& hostPath);
// The runner's tokens for a Windows program: each path token ({gameDir} {gameExe} {gameExeDir}
// {runnerDir} {installDir} {cacheDir}) as windowsPath, the rest as they are.
QList<QPair<QString, QString>> windowsTokens(const QList<QPair<QString, QString>>& tokens);
// A value that holds a Z:\ path with forward slashes in it (a catalog value such as "{runnerDir}/cache"
// filled in), with backslashes; any other value as it is.
QString windowsValue(const QString& value);
// The runner's own arguments and environment for a Wine run: what processEnvironment and runArguments
// give with windowsTokens, each value through windowsValue. The folders its *_DIR variables name are
// made on the host side (processEnvironment with the host tokens), as on Windows.
struct RunnerCall {
    QStringList arguments;
    QProcessEnvironment environment;
};
RunnerCall windowsCall(const RunnerSpec& spec, const QList<QPair<QString, QString>>& hostTokens, const QStringList& argumentTemplate,
                       const QHash<QString, bool>& choices, const QVariantMap& overrides);
RunnerCall windowsCall(const RunnerSpec& spec, const QList<QPair<QString, QString>>& hostTokens, const QHash<QString, bool>& choices,
                       const QVariantMap& overrides);

// One argument for sh, in single quotes.
QString shellQuote(const QString& s);

// The player's choice as AppSettings keeps it.
Prefs prefs(const AppSettings& settings);

// Everything a Wine run of this runner needs, decided now: what this PC has, the tool, the prefix,
// the GPU vendor (for the runner's per-vendor environment), and why it cannot run (empty when it can:
// the tool's problem, or the setup tools the prefix still needs).
struct Launch {
    Found found;
    Choice choice;
    QString prefix;
    quint32 gpuVendorId = 0;
    QString problem;
};
Launch forRunner(const RunnerSpec& spec, const AppSettings& settings, const QProcessEnvironment& env);
// The folders a run shares with the container: the game's, the runner's install and home, the mods.
QStringList sharedFolders(const RunnerSpec& spec, const QString& gameDir);

}
