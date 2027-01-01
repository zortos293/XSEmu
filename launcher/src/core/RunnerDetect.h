#pragma once

#include "Runner.h"

#include <QList>
#include <QObject>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

// Runner installs the player set up before XSEmu Launcher: an unpacked larp, larp-amd or larp
// (Community) package, GIMZZY's own play.cmd install with its home in %APPDATA%\GimzzyLarp, a VIctory
// lineage folder with its home in %LOCALAPPDATA%, a runner folder an older XSEmu copy kept, and the
// game folders they are set up for. A scan walks a few known places a few levels down, never a whole
// disk, and can be cancelled between folders. RunnerManager::adopt takes what it finds.
//
//   const auto found = RunnerDetect::scan(RunnerDetect::Places::thisPc(), runners.specs(), &cancel);
namespace RunnerDetect {

// Where a scan looks. Places::thisPc() on a real PC; a fixture tree in tests.
struct Places {
    QStringList shallow;  // walked `depth` levels down: Downloads, Desktop, Documents, game folders
    QStringList drives;   // fixed drive roots, walked two levels down
    QString appData;      // %APPDATA%: GIMZZY's home
    QString localAppData; // %LOCALAPPDATA%: the VIctory lineage's homes, older XSEmu runner folders
    QStringList skip;     // never entered: the launcher's own runner folders
    // Linux: a Wine prefix whose drive_c may hold a runner install. An install inside one keeps its
    // home in that prefix's AppData, the way it would on Windows.
    struct Prefix {
        QString driveC;
        QString appData;      // drive_c/users/<user>/AppData/Roaming
        QString localAppData; // drive_c/users/<user>/AppData/Local
    };
    QList<Prefix> prefixes;
    // Linux: where larp's own linux/ scripts keep its data (LARP_LINUX_DATA: data/ and pfx/ inside)
    // and its cache (LARP_LINUX_CACHE): ~/.local/share/larp and ~/.cache/larp by default.
    QString larpLinuxHome;
    QString larpLinuxCache;
    // Linux: where CNF's own launch.sh keeps game.txt and the Wine prefix it runs in (prefix/): ~/.local/share/cnf
    QString cnfLinuxHome;
    static Places thisPc();
    // The Linux part of thisPc() under this home (HOME, XDG_DATA_HOME, XDG_CACHE_HOME from env): the
    // shallow folders (~/Games, Downloads, Desktop, Documents, ~/.local/share without Steam's and the
    // launcher's own folders), every Wine prefix (the launcher's own, each Steam install's
    // compatdata, ~/.wine, larp's) and larp's Linux homes. Also what a prefix's Downloads, Desktop,
    // Documents and drive_c/Games hold is walked.
    static Places linuxPc(const QProcessEnvironment& env, const QString& launcherData);
    // The prefix whose drive_c holds path, if any.
    std::optional<Prefix> prefixOf(const QString& path) const;
    // One folder the player picked ("Scan a folder…"), walked deeper, with the homes of thisPc().
    static Places folder(const QString& dir);
};

// An install of a catalog runner found on this PC.
struct Install {
    QString runnerId;
    QString folder;     // the package folder the player has
    QString executable; // its program, absolute
    // The folder whose <RunnerSpec::executable> is that program, which plays {installDir} when the
    // install is used in place; empty when its layout differs from the catalog's (copy only).
    QString program;
    // The catalog's pinned version when the program's SHA-256 is the catalog's (fileSha256, or
    // assetSha256 for a runner whose asset is its program), the version an XSEmu install record names,
    // else Runners::kCustomVersion.
    QString version;
    bool pinned = false;
    QString home;  // where it keeps data\ (saves and settings) and cache\: what {runnerDir} names
    QString cache; // its shader cache when that is not <home>\cache; empty otherwise
    QString how;   // what identified it, for people
    int saves = 0; // save containers in <home>\data (CNF's: in <home>\GameSave)
    QString dataDir() const;
};

// A data folder holding saves (<data>\<title id>\saves\...) of a runner the launcher does not run
// from there: what the save sync reads as a source (SaveTransfer::retiredTargets).
struct SaveHome {
    QString label; // for people: "larp (GIMZZY) in C:\Users\…\GimzzyLarp"
    QString data;
    int saves = 0;
};

struct Result {
    QList<Install> installs;
    QList<SaveHome> saves;
    QStringList games; // game folders, each holding MicrosoftGame.config
    bool cancelled = false;
};

inline constexpr int kDefaultDepth = 4;
inline constexpr int kFolderDepth = 6;

Result scan(const Places& places, const QList<const RunnerSpec*>& specs, const std::atomic_bool* cancel = nullptr,
            int depth = kDefaultDepth);
// What the program at exe is, or none when no catalog runner has a program of that name.
std::optional<Install> identify(const QString& exe, const Places& places, const QList<const RunnerSpec*>& specs);
// The save containers under a data folder: <data>\<title id>\saves\<user>\<SCID>\<container>.
int saveCount(const QString& data);
// The folder an install's game folder setting names (options.ini's or victory.toml's game_dir), as
// the game root holding MicrosoftGame.config; empty when it names none.
QString configuredGame(const QString& folder);

// Copies a folder into to (which must not exist), leaving out the top-level names in skip; links are
// not followed. Checks the count and bytes of what landed. False with *error on failure or cancel, and
// nothing is left at to.
bool copyTree(const QString& from, const QString& to, const QStringList& skip, const std::function<void(qint64, qint64)>& progress,
              const std::atomic_bool* cancel, QString* error);
qint64 treeBytes(const QString& dir, const QStringList& skip = {});

// One scan at a time on a worker thread, for the pages: start() cancels the one before; finished()
// follows on the UI thread with result(), also after a cancel (Result::cancelled).
class InstallScan : public QObject {
    Q_OBJECT
public:
    explicit InstallScan(QObject* parent = nullptr);
    ~InstallScan() override;
    // The launcher's own runner folders are added to places.skip.
    void start(Places places, const QList<const RunnerSpec*>& specs, int depth = kDefaultDepth);
    void cancel();
    bool running() const { return m_running; }
    bool done() const { return m_generation > 0 && !m_running; }
    const Result& result() const { return m_result; }
    // Screenshot fixtures: show this result as if a scan had found it.
    void setResult(const Result& result);
signals:
    void started();
    void finished();

private:
    std::shared_ptr<std::atomic_bool> m_cancel;
    bool m_running = false;
    quint64 m_generation = 0;
    Result m_result;
};

}
