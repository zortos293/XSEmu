#pragma once

#include <QHash>
#include <QString>

#include <optional>

// Every file location the launcher reads or writes, mirroring the emulator (crates/xcl/src/launcher.rs,
// config.rs Boot::logs_dir/cache_dir, gpu/recomp/dxc.rs cache_dir). Functions of the environment and,
// for runners, of the folders the user chose (RunnerManager::setSettings applies them).
namespace Paths {

// %XCL_DATA_ROOT%, else %LOCALAPPDATA%\XCL (Linux: $XCL_DATA_ROOT, else ~/.local/share/XCL).
QString dataRoot();

// The emulator's per-title folder name: the Identity Name of MicrosoftGame.config (else the game
// folder's name) with every character outside [A-Za-z0-9._-] (Unicode letters and digits allowed) as '_'.
QString titleDirName(const QString& identityOrFolderName);

QString titleDir(const QString& titleDirName);
QString xclToml(const QString& titleDirName);
// <title>\core-settings.toml: the XSEmu Core's settings for this title, which the launcher keeps from the
// Core's v2 `setting` lines and passes back with `run --settings` (docs/launcher-protocol.md).
QString coreSettingsToml(const QString& titleDirName);
QString logsDir(const QString& titleDirName);    // <title>\logs (xcl.log, xcl.prev.log, report.json)
QString cacheDir(const QString& titleDirName);   // <title>\cache (boot.json)
QString reportJson(const QString& titleDirName); // <title>\logs\report.json
QString xclLog(const QString& titleDirName);     // <title>\logs\xcl.log

// Machine-wide shader cache: %XCL_DXIL_CACHE%, else %LOCALAPPDATA%\xcl\dxil.
QString dxilCacheDir();
QString pipelineManifestDir(); // <dxil>\pipelines (pipelines.bin, shaders\, runs, created.bin)
QString driverBlobDir();       // <dxil>\driver\<vendor-device-umd>\*.pso

// Launcher-owned data: %XSEMU_LAUNCHER_DATA%, else QStandardPaths::AppLocalDataLocation (%LOCALAPPDATA%\XSEmu).
QString launcherDataDir();
QString settingsFile(); // <launcher data>\settings.ini
QString coverCacheDir(); // <launcher data>\covers
QString modsDir();       // <launcher data>\mods: the mod library, each game's load order and what a run applied (ModLibrary, ModDeploy)

// Third-party runners: %XSEMU_RUNNERS_DIR%, else the Runners folder the user chose, else
// %LOCALAPPDATA%\\XSEmu\\runners (Linux: ~/.local/share/XSEmu/runners). The Rust toolchain cache
// (_toolchains) lives here.
QString runnersDir();
QString defaultRunnersDir();
// The Rust toolchain the launcher keeps for its own source builds: <runners>\_toolchains, with
// cargo\ (CARGO_HOME) and rustup\ (RUSTUP_HOME) in it. A build runs cargo from cargo\bin with both
// set, so this is the Rust a build really uses, not whatever is on PATH.
QString toolchainsDir();
bool runnersDirFromEnvironment();
void setRunnersFolder(const QString& dir); // empty: the default
// Per runner: the folder the user moved it to, which holds <folder>\\<id>; it wins over the rest.
void setRunnerLocations(const QHash<QString, QString>& folderById);
QString runnerLocation(const QString& runnerId); // the folder that holds runnerDir(runnerId)
QString localAppDataDir(); // %LOCALAPPDATA% (Linux: ~/.local/share), where runners keep their caches
// The known folder Local AppData (SHGetKnownFolderPath, whatever LOCALAPPDATA says), where a runner that asks
// Windows for it keeps its data; elsewhere localAppDataDir(). A test sets its own with setKnownLocalAppDataDir.
QString knownLocalAppDataDir();
void setKnownLocalAppDataDir(const QString& dir); // empty: the PC's
QString runnerDir(const QString& runnerId); // <runnerLocation(id)>\\<id>
// A runner the player set up before the launcher, adopted where it is (RunnerManager::adopt): its
// adopted.json in runnerDir(id). The launcher keeps its records in runnerDir(id) and never deletes
// these folders.
struct AdoptedRunner {
    QString program; // the folder that plays {installDir}; empty once the launcher installed its own copy
    QString folder;  // the package folder the player has (what Runners shows and measures)
    QString home;    // the folder that plays {runnerDir}: where it keeps data\ (saves, settings) and cache\ for itself
    QString cache;   // its shader cache when that is not <home>\cache; empty otherwise
};
void setAdoptedRunners(const QHash<QString, AdoptedRunner>& byId);
std::optional<AdoptedRunner> adoptedRunner(const QString& runnerId);

// The folder the launcher runs from: its own folder, which holds the Qt runtime and the bundled
// XSEmu Core in core\.
QString appDir();
// The bundled XSEmu Core: <launcher dir>\core (Linux: core/fake-xsemu).
QString coreDir();
// The emulator program's file name: XSEmu.exe (Linux: fake-xsemu).
QString emulatorExecutableName();

// The emulator executable's default location: the bundled Core at <launcher dir>\core\XSEmu.exe,
// else XSEmu.exe next to the launcher (a copy placed by hand, the layout of the 0.1.0 release), else
// where the bundled Core would be.
QString defaultEmulatorPath();

}
