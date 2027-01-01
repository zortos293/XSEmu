#include "RunnerDetect.h"

#include "Paths.h"
#include "WineLauncher.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QPointer>
#include <QStorageInfo>
#include <QThreadPool>

#include <algorithm>
#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

using namespace RunnerDetect;

QString clean(const QString& path) { return path.isEmpty() ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(path)); }

// A path as the file system tells paths apart.
QString pathKey(const QString& path)
{
#ifdef Q_OS_WIN
    return clean(path).toCaseFolded();
#else
    return clean(path);
#endif
}

bool inside(const QString& path, const QString& dir)
{
    const QString p = pathKey(path);
    const QString d = pathKey(dir);
    return !d.isEmpty() && (p == d || p.startsWith(d.endsWith(QLatin1Char('/')) ? d : d + QLatin1Char('/')));
}

bool endsWithPath(const QString& path, const QString& rel)
{
    return pathKey(path).endsWith(QLatin1Char('/') + pathKey(rel).toLower(), Qt::CaseInsensitive);
}

QString baseName(const QString& rel) { return clean(rel).section(QLatin1Char('/'), -1); }

QString sha256(const QString& path)
{
    QFile f(path);
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!f.open(QIODevice::ReadOnly) || !h.addData(&f))
        return {};
    return QString::fromLatin1(h.result().toHex());
}

bool has(const QString& dir, const QString& name) { return QFileInfo(QDir(dir).filePath(name)).isFile(); }

// The first lines of a small text file: enough for a build note's marks.
QString head(const QString& dir, const QString& name)
{
    QFile f(QDir(dir).filePath(name));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.read(4096));
}

bool says(const QString& dir, const QString& name, const QString& text) { return head(dir, name).contains(text, Qt::CaseInsensitive); }

// vodka-rdna's package is VODKA's layout (vodka.exe beside VODKA's launcher) with its own play.ps1
bool vodkaRdnaPackage(const QString& pkg)
{
    return has(pkg, QStringLiteral("vodka-launcher.exe")) && (has(pkg, QStringLiteral("play.ps1")) || says(pkg, QStringLiteral("README.md"), QStringLiteral("vodka-rdna")));
}

// larp-more-better's package: larp's layout (bin\larp.exe, launcher.cmd) with a BUILD.txt naming it, or from
// v0.8.0 a bin\BUILD.txt naming LarpMoreBetter; larp (GIMZZY) builds on it and keeps its own COPYRIGHT-GIMZZY.txt
bool larpMoreBetterPackage(const QString& pkg)
{
    return (says(pkg, QStringLiteral("BUILD.txt"), QStringLiteral("larp-more-better")) || says(pkg, QStringLiteral("bin/BUILD.txt"), QStringLiteral("LarpMoreBetter")))
        && !has(pkg, QStringLiteral("COPYRIGHT-GIMZZY.txt"));
}

// Leila's engine folder: the files its launcher (leila.exe too) writes into <its install>\engines\<build>\,
// with an engine.txt whose first line is "leila"; XSEmu's package of them is that folder
bool leilaEngine(const QString& dir) { return head(dir, QStringLiteral("engine.txt")).section(QLatin1Char('\n'), 0, 0).trimmed() == QLatin1String("leila"); }

// The folder Leila's launcher names after a build in its engines\ and caches\ (paths.rs folder_name)
QString leilaFolderName(const QString& build)
{
    QString name;
    for (const QChar c : build.trimmed())
        name += (c.unicode() < 128 && c.isLetterOrNumber()) || c == QLatin1Char('-') || c == QLatin1Char('_') || c == QLatin1Char('.') ? c.toLower() : QLatin1Char('_');
    name.truncate(48);
    while (name.startsWith(QLatin1Char('.')))
        name.remove(0, 1);
    while (name.endsWith(QLatin1Char('.')))
        name.chop(1);
    static const QRegularExpression reservedName(QStringLiteral("^(con|prn|aux|nul|com[1-9]|lpt[1-9])$"), QRegularExpression::CaseInsensitiveOption);
    const bool reserved = reservedName.match(name.section(QLatin1Char('.'), 0, 0)).hasMatch();
    if (!name.isEmpty() && !reserved && name == build)
        return name;
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(build.toUtf8(), QCryptographicHash::Sha256).left(4).toHex());
    return name.isEmpty() ? QStringLiteral("build-") + hash : reserved ? QStringLiteral("build-%1-%2").arg(name, hash) : name + QLatin1Char('-') + hash;
}

// Leila's launcher's safe_name: a build's name from a line of engine.txt
QString leilaSafeName(const QString& line)
{
    QString out;
    for (const QChar c : line)
        out += (c.unicode() < 128 && c.isLetterOrNumber()) || c == QLatin1Char('-') || c == QLatin1Char('.') ? c : QLatin1Char('-');
    return out;
}

// Leila's config.json in %APPDATA%\Leila: the install folder it keeps its engines, data and caches in
// (installDir, else %LOCALAPPDATA%\Leila) and the game folder (gameDir)
QJsonObject leilaConfig(const QString& appData)
{
    QFile f(QDir(appData).filePath(QStringLiteral("Leila/config.json")));
    if (appData.isEmpty() || !f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.read(1 << 20)).object();
}

// A Windows path a program in a Wine prefix saved, as a path here: C: is the prefix's drive_c, Z: the host's root;
// outside a prefix (driveC empty) it is left as it is
QString hostPath(const QString& saved, const QString& driveC)
{
    const QString path = clean(QString(saved).replace(QLatin1Char('\\'), QLatin1Char('/')));
    static const QRegularExpression drive(QStringLiteral("^([A-Za-z]):(/.*)?$"));
    const auto m = drive.match(path);
    if (driveC.isEmpty() || !m.hasMatch())
        return path;
    const QChar letter = m.captured(1).at(0).toUpper();
    return letter == QLatin1Char('C') ? clean(driveC + m.captured(2)) : letter == QLatin1Char('Z') ? clean(QLatin1Char('/') + m.captured(2)) : QString();
}

QStringList leilaRoots(const QString& appData, const QString& localAppData, const QString& driveC)
{
    QStringList roots;
    const QString named = hostPath(leilaConfig(appData).value(QStringLiteral("installDir")).toString(), driveC);
    if (QDir::isAbsolutePath(named))
        roots << named;
    if (!localAppData.isEmpty())
        roots << clean(QDir(localAppData).filePath(QStringLiteral("Leila")));
    return roots;
}

// CNF's data folder: the known folder %LOCALAPPDATA%\cnf, which no variable moves and every CNF build on the PC
// shares, with its settings, saves (GameSave\) and game.txt, the game's program its configure script chose
QString cnfData(const QString& localAppData) { return localAppData.isEmpty() ? QString() : clean(QDir(localAppData).filePath(QStringLiteral("cnf"))); }

// The data folder in the Wine prefix CNF's own launch.sh runs it in (GE-Proton's steamuser)
QString cnfLinuxData(const Places& places)
{
    return places.cnfLinuxHome.isEmpty() ? QString() : clean(QDir(places.cnfLinuxHome).filePath(QStringLiteral("prefix/pfx/drive_c/users/steamuser/AppData/Local/cnf")));
}

// CNF's build folder: its README.txt opens with "cnf", beside its launch.cmd
bool cnfBuild(const QString& pkg)
{
    return has(pkg, QStringLiteral("launch.cmd")) && head(pkg, QStringLiteral("README.txt")).section(QLatin1Char('\n'), 0, 0).trimmed() == QLatin1String("cnf");
}

// One "key = value" line's value in an ini or toml file (quotes and doubled backslashes undone); empty
// when the file or the key is missing. A UTF-8 byte order mark (PowerShell's Set-Content writes one)
// does not hide a key on the first line.
QString readSetting(const QString& file, const QString& key)
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QRegularExpression line(QStringLiteral("^\\x{FEFF}?\\s*%1\\s*=\\s*\"?([^\"\\r\\n]+?)\"?\\s*$").arg(QRegularExpression::escape(key)),
                                  QRegularExpression::MultilineOption);
    const auto m = line.match(QString::fromUtf8(f.read(1 << 16)));
    if (!m.hasMatch())
        return {};
    QString value = m.captured(1).trimmed();
    value.replace(QLatin1String("\\\\"), QLatin1String("\\"));
    return value;
}

// What a runner's package carries beside its program, by catalog id: how two builds with the same
// program name (bin\larp.exe) are told apart when the program is not the pinned one.
bool marked(const QString& id, const QString& pkg)
{
    if (id == QLatin1String("larp-gimzzy"))
        return has(pkg, QStringLiteral("COPYRIGHT-GIMZZY.txt")) || has(pkg, QStringLiteral("change-cache.cmd"));
    if (id == QLatin1String("larp-community-amd"))
        return says(pkg, QStringLiteral("BUILD.txt"), QStringLiteral("Windows AMD"));
    if (id == QLatin1String("larp-community"))
        return (has(pkg, QStringLiteral("controls.example.ini")) || says(pkg, QStringLiteral("BUILD.txt"), QStringLiteral("Community")))
            && !says(pkg, QStringLiteral("BUILD.txt"), QStringLiteral("Windows AMD"));
    if (id == QLatin1String("larp-amd"))
        return (has(pkg, QStringLiteral("launcher.cmd")) || says(pkg, QStringLiteral("BUILD.txt"), QStringLiteral("larp-amd"))) && !larpMoreBetterPackage(pkg);
    if (id == QLatin1String("larp-more-better"))
        return larpMoreBetterPackage(pkg);
    if (id == QLatin1String("larp"))
        return says(pkg, QStringLiteral("XSEMU-PACKAGE.txt"), QStringLiteral("repackaging of larp ")) || says(pkg, QStringLiteral("BUILD.txt"), QStringLiteral("cross-built"));
    if (id == QLatin1String("sandbar"))
        return says(pkg, QStringLiteral("SOURCE.txt"), QStringLiteral("SandBar"));
    if (id == QLatin1String("xiaohu"))
        return has(pkg, QStringLiteral("Xiaohu-Launcher.cmd")) || has(pkg, QStringLiteral(".xiaohu-root"));
    if (id == QLatin1String("clancy"))
        return has(pkg, QStringLiteral("Clancy Launcher.exe"));
    if (id == QLatin1String("vodka"))
        return has(pkg, QStringLiteral("vodka-launcher.exe")) && !vodkaRdnaPackage(pkg);
    if (id == QLatin1String("vodka-rdna"))
        return vodkaRdnaPackage(pkg);
    if (id == QLatin1String("jaxe"))
        return has(pkg, QStringLiteral("jaxe Launcher.cmd")) || has(pkg, QStringLiteral("jaxe.ps1"));
    if (id == QLatin1String("leila"))
        return leilaEngine(pkg);
    if (id == QLatin1String("cnf"))
        return cnfBuild(pkg);
    return false;
}

bool isDir(const QString& path) { return !path.isEmpty() && QFileInfo(path).isDir(); }

// jaxe's launcher keeps its data\ in %LOCALAPPDATA%\jaxe, shared by every install, from v2026.12.17.3 on
// (its version.txt); earlier ones keep it beside the package
bool jaxeSharesData(const QString& pkg)
{
    static const QRegularExpression version(QStringLiteral("^\\s*(\\d+)\\.(\\d+)\\.(\\d+)\\.(\\d+)"));
    const auto m = version.match(head(pkg, QStringLiteral("version.txt")));
    if (!m.hasMatch())
        return false;
    const QList<int> at{m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt(), m.captured(4).toInt()};
    return at >= QList<int>{2026, 12, 17, 3};
}

// Where a standalone install keeps its data\ and cache\, as its own scripts set them.
void placeHome(Install& found, const Places& places)
{
    found.home = found.folder;
    // an install inside a Wine prefix keeps its home in that prefix's AppData, as on Windows
    const std::optional<Places::Prefix> prefix = places.prefixOf(found.folder);
    const QString appData = prefix ? prefix->appData : places.appData;
    const QString localAppData = prefix ? prefix->localAppData : places.localAppData;
    const QString victory = localAppData.isEmpty() ? QString() : QDir(localAppData).filePath(QStringLiteral("victory"));
    if (found.runnerId.startsWith(QLatin1String("larp")) && found.runnerId != QLatin1String("larp-gimzzy") && isDir(QDir(found.folder).filePath(QStringLiteral("linux")))
        && !places.larpLinuxHome.isEmpty() && isDir(QDir(places.larpLinuxHome).filePath(QStringLiteral("data")))) {
        // a Linux package run by its own linux/run.sh: LARP_DATA_DIR is <LARP_LINUX_DATA>/data and
        // LARP_CACHE_DIR is LARP_LINUX_CACHE
        found.home = places.larpLinuxHome;
        if (isDir(places.larpLinuxCache) && pathKey(places.larpLinuxCache) != pathKey(QDir(found.home).filePath(QStringLiteral("cache"))))
            found.cache = clean(places.larpLinuxCache);
    } else if (found.runnerId == QLatin1String("larp-gimzzy")) {
        // bin\launch.ps1: LARP_DATA_DIR is %APPDATA%\GimzzyLarp\data (data\ beside the package is copied
        // there at its first start); the shader cache is the folder %APPDATA%\GimzzyLarp\cache-dir.txt
        // names, or cache\ in the package ("default", or not asked yet)
        const QString gimzzy = appData.isEmpty() ? QString() : QDir(appData).filePath(QStringLiteral("GimzzyLarp"));
        if (isDir(QDir(gimzzy).filePath(QStringLiteral("data"))))
            found.home = gimzzy;
        QString cache = QDir(found.folder).filePath(QStringLiteral("cache"));
        const QString saved = head(gimzzy, QStringLiteral("cache-dir.txt")).section(QLatin1Char('\n'), 0, 0).trimmed();
        if (!saved.isEmpty() && saved.compare(QLatin1String("default"), Qt::CaseInsensitive) != 0 && QDir::isAbsolutePath(QDir::fromNativeSeparators(saved)))
            cache = saved;
        if (pathKey(cache) != pathKey(QDir(found.home).filePath(QStringLiteral("cache"))))
            found.cache = clean(cache);
    } else if (found.runnerId == QLatin1String("vodka") || found.runnerId == QLatin1String("vodka-rdna") || found.runnerId == QLatin1String("vodka-continued")) {
        // its launcher's LARP_DATA_DIR (and vodka-rdna's play.ps1's): data\ beside it when its
        // launcher-config.json is there (portable), else data\ in its app data folder, which Vodka
        // Continued's launcher shares with VODKA's
        const QString app = found.runnerId == QLatin1String("vodka-rdna") ? QStringLiteral("app.vglalala.vodka-rdna") : QStringLiteral("app.skuza.vodka");
        const QString vodka = appData.isEmpty() ? QString() : QDir(appData).filePath(app);
        if (!has(found.folder, QStringLiteral("launcher-config.json")) && isDir(QDir(vodka).filePath(QStringLiteral("data"))))
            found.home = vodka;
    } else if (found.runnerId == QLatin1String("tequila")) {
        // its launcher's LARP_DATA_DIR: data\ beside it when a portable marker or its launcher-config.json
        // is there, else data\ in its app data folder
        const QString tequila = appData.isEmpty() ? QString() : QDir(appData).filePath(QStringLiteral("app.tequila.launcher"));
        const bool portable = has(found.folder, QStringLiteral("launcher-config.json")) || has(found.folder, QStringLiteral("tequila-portable.txt"))
                           || has(found.folder, QStringLiteral("vodka-portable.txt"));
        if (!portable && isDir(QDir(tequila).filePath(QStringLiteral("data"))))
            found.home = tequila;
    } else if (found.runnerId == QLatin1String("jaxe")) {
        // its launcher keeps data\ beside the package, or from v2026.12.17.3 on in %LOCALAPPDATA%\jaxe (the
        // data\ beside the package is copied there at its first start), and one shader cache for every jaxe
        // install, %LOCALAPPDATA%\jaxe\cache, or the folder jaxe.ini's CacheDir names
        const QString shared = localAppData.isEmpty() ? QString() : QDir(localAppData).filePath(QStringLiteral("jaxe"));
        if (jaxeSharesData(found.folder) && isDir(QDir(shared).filePath(QStringLiteral("data"))))
            found.home = shared;
        // inside a Wine prefix its paths are Windows ones
        const QString saved = hostPath(readSetting(QDir(found.folder).filePath(QStringLiteral("jaxe.ini")), QStringLiteral("CacheDir")), prefix ? prefix->driveC : QString());
        const QString cache = QDir::isAbsolutePath(saved) ? saved : localAppData.isEmpty() ? QString() : QDir(localAppData).filePath(QStringLiteral("jaxe/cache"));
        if (isDir(cache) && pathKey(cache) != pathKey(QDir(found.home).filePath(QStringLiteral("cache"))))
            found.cache = clean(cache);
    } else if (found.runnerId == QLatin1String("larp-more-better")) {
        // data\ beside the package. The shader cache: from v0.8.0 its larp-launcher.exe's, the folder lmb.toml's
        // cache_dir names, else %LOCALAPPDATA%\larp-more-better\cache-<cache_slot> (one per shader epoch, as an older
        // epoch's translations are of no use to it); before, bin\launch.ps1's (bin\tracks.ps1),
        // %LOCALAPPDATA%\larp-epoch3-frontier\cache-v06, shared by every install, else cache-v06\ in the package
        const QString lmb = QDir(found.folder).filePath(QStringLiteral("lmb.toml"));
        QStringList caches;
        if (QFileInfo(lmb).isFile()) {
            const QString named = clean(readSetting(lmb, QStringLiteral("cache_dir")));
            static const QRegularExpression epoch(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,31}$"));
            const QString slot = readSetting(lmb, QStringLiteral("cache_slot"));
            if (QDir::isAbsolutePath(named))
                caches << named;
            if (!localAppData.isEmpty() && epoch.match(slot).hasMatch() && !slot.endsWith(QLatin1Char('.')))
                caches << QDir(localAppData).filePath(QStringLiteral("larp-more-better/cache-") + slot);
        } else {
            if (!localAppData.isEmpty())
                caches << QDir(localAppData).filePath(QStringLiteral("larp-epoch3-frontier/cache-v06"));
            caches << QDir(found.folder).filePath(QStringLiteral("cache-v06"));
        }
        for (const QString& cache : std::as_const(caches)) {
            if (isDir(cache)) {
                found.cache = clean(cache);
                break;
            }
        }
    } else if (found.runnerId == QLatin1String("darner")) {
        // DARNER_HOME's default; its first start moves %LOCALAPPDATA%\victory there
        const QString darner = localAppData.isEmpty() ? QString() : QDir(localAppData).filePath(QStringLiteral("darner"));
        found.home = isDir(darner) ? darner : isDir(victory) ? victory : found.folder;
    } else if (found.runnerId == QLatin1String("leila")) {
        // its launcher's LEILA_DATA_DIR and LEILA_CACHE_DIR: data\ and caches\<build>\ in its install folder,
        // the one above engines\<build>\ (an engine folder anywhere else keeps them beside it); the build is
        // engine.txt's third line, else its second
        const QString engines = clean(QFileInfo(found.folder).absolutePath());
        if (QFileInfo(engines).fileName().compare(QLatin1String("engines"), Qt::CaseInsensitive) == 0) {
            // and keeps the runtimes the engine reads (nvidia\, xess\, mfg-unlocker\) beside engines\, not in the
            // engine folder where the catalog names them: it is copied into XSEmu, never used in place, and the
            // copy is offered its pin again for the files the catalog fetches
            found.program.clear();
            found.home = clean(QFileInfo(engines).absolutePath());
            const QStringList lines = head(found.folder, QStringLiteral("engine.txt")).split(QLatin1Char('\n'));
            const QString build = lines.size() > 2 && !lines.at(2).trimmed().isEmpty() ? lines.at(2).trimmed() : lines.value(1).trimmed();
            const QString cache = QDir(found.home).filePath(QStringLiteral("caches/") + leilaFolderName(leilaSafeName(build)));
            if (!build.isEmpty() && isDir(cache))
                found.cache = clean(cache);
        }
    } else if (found.runnerId == QLatin1String("cnf")) {
        // cnf.exe's data folder; on Linux a build outside any prefix runs through its own launch.sh, in its own prefix
        const QString data = prefix || places.cnfLinuxHome.isEmpty() ? cnfData(localAppData) : cnfLinuxData(places);
        if (isDir(data))
            found.home = data;
    } else if (found.runnerId == QLatin1String("sandbar") || found.runnerId == QLatin1String("victory-lite") || found.runnerId == QLatin1String("xiaohu")) {
        // VICTORY_HOME's default, which every VIctory build shares
        if (isDir(victory))
            found.home = victory;
    }
    found.home = clean(found.home);
}

const RunnerSpec* findSpec(const QList<const RunnerSpec*>& specs, const QString& id)
{
    for (const RunnerSpec* s : specs) {
        if (s && s->id == id)
            return s;
    }
    return nullptr;
}

bool detectable(const RunnerSpec* s) { return s && !s->shipsWithLauncher() && !s->custom && !s->executable.isEmpty(); }

// VODKA's launcher-config.json names the game folder as paths.gameDir
QString readJsonGameDir(const QString& file)
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return clean(QJsonDocument::fromJson(f.read(1 << 20)).object().value(QStringLiteral("paths")).toObject().value(QStringLiteral("gameDir")).toString());
}

// vodka-rdna's play.txt: the game's program, on its first line; larp-more-better's game-dir.txt (before v0.8.0): the game's folder
QString readFirstLine(const QString& file)
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QString line = QString::fromUtf8(f.read(4096)).section(QLatin1Char('\n'), 0, 0).trimmed();
    if (line.startsWith(QChar(0xFEFF)))
        line.remove(0, 1);
    return clean(line);
}

// game_dir in larp's options.ini, Clancy's launcher.ini and larp-more-better's lmb.toml; GameDir in jaxe's jaxe.ini
QString readGameDir(const QString& file)
{
    const QString value = readSetting(file, QStringLiteral("game_dir"));
    return clean(value.isEmpty() ? readSetting(file, QStringLiteral("GameDir")) : value);
}

QString gameRoot(const QString& dir)
{
    if (dir.isEmpty() || !QDir::isAbsolutePath(dir))
        return {};
    for (QString d = dir, last; !d.isEmpty() && d != last; last = d, d = QFileInfo(d).absolutePath()) {
        if (has(d, QStringLiteral("MicrosoftGame.config")))
            return clean(d);
        if (pathKey(d) != pathKey(dir))
            break; // the folder named and the one above it
    }
    return {};
}

void addGame(Result& r, QSet<QString>& seen, const QString& dir)
{
    if (!dir.isEmpty() && !seen.contains(pathKey(dir))) {
        seen.insert(pathKey(dir));
        r.games << dir;
    }
}

void addSaves(Result& r, QSet<QString>& seen, const QString& label, const QString& data)
{
    if (data.isEmpty() || seen.contains(pathKey(data)))
        return;
    const int count = saveCount(data);
    if (count == 0)
        return;
    seen.insert(pathKey(data));
    r.saves << SaveHome{label, clean(data), count};
}

bool skippedName(const QString& name)
{
    static const QStringList names = {QStringLiteral("Windows"),         QStringLiteral("Program Files"), QStringLiteral("Program Files (x86)"),
                                      QStringLiteral("ProgramData"),     QStringLiteral("$Recycle.Bin"),  QStringLiteral("System Volume Information"),
                                      QStringLiteral("node_modules"),    QStringLiteral(".git"),          QStringLiteral("shader-replace"),
                                      QStringLiteral("WindowsApps"),     QStringLiteral("AppData"),       QStringLiteral("cache")};
    return names.contains(name, Qt::CaseInsensitive);
}

}

QString RunnerDetect::Install::dataDir() const { return runnerId == QLatin1String("cnf") ? home : QDir(home).filePath(QStringLiteral("data")); }

RunnerDetect::Places RunnerDetect::Places::thisPc()
{
    Places p;
    for (const auto location : {QStandardPaths::DownloadLocation, QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation}) {
        const QString dir = QStandardPaths::writableLocation(location);
        if (!dir.isEmpty() && !p.shallow.contains(dir))
            p.shallow << clean(dir);
    }
    p.shallow << clean(QDir::home().filePath(QStringLiteral("Games")));
#ifdef Q_OS_WIN
    p.appData = clean(qEnvironmentVariable("APPDATA"));
    p.localAppData = clean(qEnvironmentVariable("LOCALAPPDATA"));
    for (const QStorageInfo& volume : QStorageInfo::mountedVolumes()) {
        const QString root = volume.rootPath();
        if (!volume.isValid() || !volume.isReady() || GetDriveTypeW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(root).utf16())) != DRIVE_FIXED)
            continue;
        p.drives << clean(root);
        for (const QString& name : {QStringLiteral("Games"), QStringLiteral("XboxGames")})
            p.shallow << clean(QDir(root).filePath(name));
    }
#else
    p.appData = clean(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
    p.localAppData = clean(Paths::localAppDataDir());
#endif
#ifdef Q_OS_LINUX
    const Places here = linuxPc(QProcessEnvironment::systemEnvironment(), Paths::launcherDataDir());
    for (const QString& dir : here.shallow) {
        if (!p.shallow.contains(dir))
            p.shallow << dir;
    }
    p.skip << here.skip;
    p.prefixes = here.prefixes;
    p.larpLinuxHome = here.larpLinuxHome;
    p.larpLinuxCache = here.larpLinuxCache;
    p.cnfLinuxHome = here.cnfLinuxHome;
#endif
    p.skip << Paths::runnersDir();
    return p;
}

RunnerDetect::Places RunnerDetect::Places::linuxPc(const QProcessEnvironment& env, const QString& launcherData)
{
    Places p;
    const QString home = env.value(QStringLiteral("HOME"), QDir::homePath());
    QString data = env.value(QStringLiteral("XDG_DATA_HOME"));
    if (data.isEmpty())
        data = home + QStringLiteral("/.local/share");
    QString cache = env.value(QStringLiteral("XDG_CACHE_HOME"));
    if (cache.isEmpty())
        cache = home + QStringLiteral("/.cache");
    for (const char* name : {"Games", "Downloads", "Desktop", "Documents"})
        p.shallow << clean(QDir(home).filePath(QLatin1String(name)));
    p.shallow << clean(data);
    // what ~/.local/share holds that is never a runner install: the Steam client's games and caches,
    // the bin, Flatpak's apps, and the launcher's own data but its prefixes, which a player may unpack a
    // runner or a game into
    p.skip << clean(QDir(data).filePath(QStringLiteral("Trash"))) << clean(QDir(data).filePath(QStringLiteral("flatpak")))
           << clean(QDir(data).filePath(QStringLiteral("containers")));
    for (const QFileInfo& own : QDir(launcherData).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) {
        if (own.fileName() != QLatin1String("prefixes"))
            p.skip << clean(own.filePath());
    }
    QStringList candidates;
    for (const QFileInfo& dir : QDir(QDir(launcherData).filePath(QStringLiteral("prefixes"))).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
        candidates << QDir(dir.filePath()).filePath(QStringLiteral("pfx"));
    for (const QString& root : WineLauncher::steamRoots(env)) {
        QStringList libraries{root};
        for (const char* vdf : {"/steamapps/libraryfolders.vdf", "/config/libraryfolders.vdf"}) {
            QFile f(root + QLatin1String(vdf));
            if (f.open(QIODevice::ReadOnly))
                libraries << WineLauncher::libraryFolders(QString::fromUtf8(f.readAll()));
        }
        for (const QString& library : std::as_const(libraries)) {
            for (const char* sub : {"common", "shadercache", "downloading", "temp", "workshop"})
                p.skip << clean(QDir(library).filePath(QStringLiteral("steamapps/") + QLatin1String(sub)));
            for (const QFileInfo& app : QDir(QDir(library).filePath(QStringLiteral("steamapps/compatdata"))).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
                candidates << QDir(app.filePath()).filePath(QStringLiteral("pfx"));
        }
    }
    candidates << QDir(home).filePath(QStringLiteral(".wine")) << QDir(data).filePath(QStringLiteral("larp/pfx/pfx"))
               << QDir(data).filePath(QStringLiteral("cnf/prefix/pfx"));
    QStringList seen;
    const QString user = env.value(QStringLiteral("USER"));
    for (const QString& candidate : std::as_const(candidates)) {
        const QString driveC = QDir(candidate).filePath(QStringLiteral("drive_c"));
        const QString real = QFileInfo(driveC).canonicalFilePath();
        if (real.isEmpty() || seen.contains(real))
            continue;
        seen << real;
        // Proton's steamuser, else this account's, else the profile the prefix has (a copied prefix)
        QString users = QDir(driveC).filePath(QStringLiteral("users/steamuser"));
        if (!isDir(users) && !user.isEmpty())
            users = QDir(driveC).filePath(QStringLiteral("users/") + user);
        if (!isDir(users)) {
            static const QStringList shared{QStringLiteral("Public"), QStringLiteral("Default"), QStringLiteral("Default User"), QStringLiteral("All Users")};
            for (const QString& profile : QDir(QDir(driveC).filePath(QStringLiteral("users"))).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                if (!shared.contains(profile, Qt::CaseInsensitive)) {
                    users = QDir(driveC).filePath(QStringLiteral("users/") + profile);
                    break;
                }
            }
        }
        p.prefixes << Prefix{clean(driveC), clean(QDir(users).filePath(QStringLiteral("AppData/Roaming"))), clean(QDir(users).filePath(QStringLiteral("AppData/Local")))};
        for (const char* name : {"Downloads", "Desktop", "Documents"}) {
            const QString dir = QDir(users).filePath(QLatin1String(name));
            if (isDir(dir))
                p.shallow << clean(dir);
        }
        if (isDir(QDir(driveC).filePath(QStringLiteral("Games"))))
            p.shallow << clean(QDir(driveC).filePath(QStringLiteral("Games")));
    }
    p.larpLinuxHome = clean(QDir(data).filePath(QStringLiteral("larp")));
    p.larpLinuxCache = clean(QDir(cache).filePath(QStringLiteral("larp")));
    p.cnfLinuxHome = clean(QDir(data).filePath(QStringLiteral("cnf")));
    return p;
}

std::optional<RunnerDetect::Places::Prefix> RunnerDetect::Places::prefixOf(const QString& path) const
{
    // through links too: ~/.wine may be a link to the folder a scan was pointed at
    const QString real = QFileInfo(path).canonicalFilePath();
    for (const Prefix& prefix : prefixes) {
        const QString driveC = QFileInfo(prefix.driveC).canonicalFilePath();
        if (inside(path, prefix.driveC) || (!real.isEmpty() && !driveC.isEmpty() && inside(real, driveC)))
            return prefix;
    }
    return std::nullopt;
}

RunnerDetect::Places RunnerDetect::Places::folder(const QString& dir)
{
    Places p = thisPc();
    p.shallow = {clean(dir)};
    p.drives.clear();
    return p;
}

int RunnerDetect::saveCount(const QString& data)
{
    int count = 0;
    // CNF's: GameSave\<XUID>\scid-<SCID>\<container>, a deleted container's folder with an extension
    const QDir cnf(QDir(data).filePath(QStringLiteral("GameSave")));
    if (cnf.exists()) {
        for (const QFileInfo& user : cnf.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            for (const QFileInfo& scid : QDir(user.filePath()).entryInfoList({QStringLiteral("scid-*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
                for (const QString& container : QDir(scid.filePath()).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
                    count += container.contains(QLatin1Char('.')) ? 0 : 1;
            }
        }
        return count;
    }
    for (const QFileInfo& title : QDir(data).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        for (const QFileInfo& user : QDir(QDir(title.filePath()).filePath(QStringLiteral("saves"))).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            for (const QFileInfo& scid : QDir(user.filePath()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
                count += int(QDir(scid.filePath()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size());
        }
    }
    return count;
}

QString RunnerDetect::configuredGame(const QString& folder)
{
    // options.ini: larp's scripts; launcher.ini: Clancy's own launcher; jaxe.ini: jaxe's; lmb.toml: larp-more-better's
    // from v0.8.0; launcher-config.json: VODKA's, vodka-rdna's, Vodka Continued's and Tequila's; play.txt: vodka-rdna's play.ps1; game-dir.txt:
    // larp-more-better's launchers before v0.8.0; game_dir.txt: Xiaohu's
    for (const QString& file : {QStringLiteral("options.ini"), QStringLiteral("launcher.ini"), QStringLiteral("jaxe.ini"), QStringLiteral("lmb.toml"),
                                QStringLiteral("data/victory.toml"), QStringLiteral("victory.toml")}) {
        const QString root = gameRoot(readGameDir(QDir(folder).filePath(file)));
        if (!root.isEmpty())
            return root;
    }
    for (const QString& root : {gameRoot(readJsonGameDir(QDir(folder).filePath(QStringLiteral("launcher-config.json")))),
                                gameRoot(readFirstLine(QDir(folder).filePath(QStringLiteral("play.txt")))),
                                gameRoot(readFirstLine(QDir(folder).filePath(QStringLiteral("game-dir.txt")))),
                                gameRoot(readFirstLine(QDir(folder).filePath(QStringLiteral("game_dir.txt"))))}) {
        if (!root.isEmpty())
            return root;
    }
    return {};
}

std::optional<RunnerDetect::Install> RunnerDetect::identify(const QString& exe, const Places& places, const QList<const RunnerSpec*>& specs)
{
    const QFileInfo program(exe);
    if (!program.isFile())
        return std::nullopt;
    const QString path = clean(program.absoluteFilePath());
    const QString dir = clean(program.absolutePath());
    Install found;
    found.executable = path;
    // the package is the folder above bin\ (larp's layout), or above target\release\ (a VIctory build's, Xiaohu's)
    const QString parent = clean(QFileInfo(dir).absolutePath());
    found.folder = QFileInfo(dir).fileName().compare(QLatin1String("bin"), Qt::CaseInsensitive) == 0 ? parent
                 : endsWithPath(dir, QStringLiteral("target/release"))                               ? clean(QFileInfo(parent).absolutePath())
                                                                                                      : dir;

    // a runner folder an XSEmu copy kept, up to the one above app\target\release (Xiaohu's): its install record says what it is
    QString up = dir;
    for (int i = 0; i < 4 && !up.isEmpty(); ++i, up = clean(QFileInfo(up).absolutePath())) {
        if (!has(up, QStringLiteral("runner.json")))
            continue;
        QFile f(QDir(up).filePath(QStringLiteral("runner.json")));
        if (!f.open(QIODevice::ReadOnly))
            break;
        const QJsonObject json = QJsonDocument::fromJson(f.read(1 << 16)).object();
        QHash<QString, QString> record;
        for (const QString& name : {QStringLiteral("id"), QStringLiteral("version"), QStringLiteral("executable")}) {
            if (json.value(name).isString())
                record.insert(name, json.value(name).toString());
        }
        for (const QString& sub : {QStringLiteral("app"), QStringLiteral("bin")}) {
            const QString recorded = QDir(QDir(up).filePath(sub)).filePath(record.value(QStringLiteral("executable")));
            if (record.value(QStringLiteral("executable")).isEmpty() || pathKey(recorded) != pathKey(path))
                continue;
            const RunnerSpec* spec = findSpec(specs, record.value(QStringLiteral("id")));
            found.runnerId = detectable(spec) ? spec->id : QString();
            found.folder = up;
            found.home = up;
            found.program = detectable(spec) && pathKey(QDir(QDir(up).filePath(sub)).filePath(spec->executable)) == pathKey(path) ? clean(QDir(up).filePath(sub)) : QString();
            found.version = record.value(QStringLiteral("version"), QString::fromLatin1(Runners::kCustomVersion));
            found.pinned = spec && found.version.compare(spec->pinnedVersion(), Qt::CaseInsensitive) == 0;
            found.how = QStringLiteral("A runner folder of an earlier XSEmu copy (%1 %2)").arg(record.value(QStringLiteral("id")), found.version);
            found.saves = saveCount(found.dataDir());
            return found;
        }
        break;
    }

    QList<const RunnerSpec*> candidates;
    for (const RunnerSpec* s : specs) {
        // Leila's own launcher is a leila.exe too, with no engine folder around it
        if (detectable(s) && baseName(s->executable).compare(program.fileName(), Qt::CaseInsensitive) == 0
            && (s->id != QLatin1String("leila") || leilaEngine(dir)))
            candidates << s;
    }
    if (candidates.isEmpty())
        return std::nullopt;
    const QString hash = sha256(path);
    const RunnerSpec* best = nullptr;
    int bestScore = -1;
    for (const RunnerSpec* s : candidates) {
        int score = 0;
        bool pinned = false;
        for (const auto& [file, sha] : s->fileSha256) {
            if (pathKey(file) == pathKey(s->executable) && sha.compare(hash, Qt::CaseInsensitive) == 0)
                pinned = true;
        }
        if (s->assetName.compare(program.fileName(), Qt::CaseInsensitive) == 0 && s->assetSha256.compare(hash, Qt::CaseInsensitive) == 0)
            pinned = true;
        if (pinned)
            score += 100;
        if (endsWithPath(path, s->executable))
            score += 2;
        if (marked(s->id, found.folder))
            score += 3;
        if (score > bestScore) {
            best = s;
            bestScore = score;
            found.pinned = pinned;
        }
    }
    found.runnerId = best->id;
    found.program = endsWithPath(path, best->executable) ? clean(path.left(path.size() - clean(best->executable).size() - 1)) : QString();
    found.version = found.pinned ? best->pinnedVersion() : QString::fromLatin1(Runners::kCustomVersion);
    found.how = found.pinned ? QStringLiteral("Its program is the catalog's %1 %2 (SHA-256)").arg(best->name, found.version)
              : bestScore >= 3 ? QStringLiteral("Its files are %1's; its program is not the pinned one").arg(best->name)
                               : QStringLiteral("Its program is named like %1's; its version is not the pinned one").arg(best->name);
    placeHome(found, places);
    found.saves = saveCount(found.dataDir());
    return found;
}

RunnerDetect::Result RunnerDetect::scan(const Places& places, const QList<const RunnerSpec*>& specs, const std::atomic_bool* cancel, int depth)
{
    Result r;
    QSet<QString> programs;
    for (const RunnerSpec* s : specs) {
        if (detectable(s))
            programs.insert(baseName(s->executable).toLower());
    }
    const QStringList& skip = places.skip;
    QSet<QString> seenInstalls, seenGames, seenSaves, visited;
    const auto stopped = [&] { return cancel && cancel->load(); };
    // a runner's program the scan came to: whether it is a package's
    const auto consider = [&](const QString& exe) {
        const auto found = identify(exe, places, specs);
        if (!found)
            return false;
        if (seenInstalls.contains(pathKey(found->folder)))
            return true;
        seenInstalls.insert(pathKey(found->folder));
        if (found->runnerId.isEmpty()) {
            addSaves(r, seenSaves, QStringLiteral("An earlier XSEmu runner folder, %1").arg(QDir::toNativeSeparators(found->folder)), found->dataDir());
            return true;
        }
        r.installs << *found;
        for (const QString& configured : {configuredGame(found->folder), configuredGame(found->home)})
            addGame(r, seenGames, configured);
        return true;
    };
    const auto walk = [&](const QString& root, int levels) {
        QList<QPair<QString, int>> stack{{clean(root), 0}};
        while (!stack.isEmpty()) {
            if (stopped()) {
                r.cancelled = true;
                return;
            }
            const auto [dir, level] = stack.takeLast();
            if (visited.contains(pathKey(dir)) || std::any_of(skip.cbegin(), skip.cend(), [&dir](const QString& s) { return inside(dir, s); }))
                continue;
            visited.insert(pathKey(dir));
            const QFileInfoList entries = QDir(dir).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::DirsFirst);
            if (std::any_of(entries.cbegin(), entries.cend(), [](const QFileInfo& e) {
                    return e.isFile() && e.fileName().compare(QLatin1String("MicrosoftGame.config"), Qt::CaseInsensitive) == 0;
                })) {
                addGame(r, seenGames, dir); // a game's own folders are not searched further
                continue;
            }
            bool package = false;
            for (const QFileInfo& e : entries) {
                if (e.isFile() && programs.contains(e.fileName().toLower()) && consider(e.absoluteFilePath()))
                    package = true;
            }
            if (package || level >= levels)
                continue;
            for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
                if (it->isDir() && !it->isSymLink() && !it->isJunction() && !skippedName(it->fileName()))
                    stack.append({clean(it->absoluteFilePath()), level + 1});
            }
        }
    };
    for (const QString& root : places.shallow) {
        if (isDir(root))
            walk(root, depth);
    }
    for (const QString& root : places.drives) {
        if (isDir(root))
            walk(root, 2);
    }
    // Leila's engines live in its install folder, %LOCALAPPDATA%\Leila unless its config.json names another
    // (in AppData, which the walk does not enter), on Windows and inside each Wine prefix
    QList<Places::Prefix> leilaHomes{{QString(), places.appData, places.localAppData}};
    leilaHomes << places.prefixes;
    QStringList leilaInstalls;
    for (const auto& [driveC, appData, localAppData] : std::as_const(leilaHomes)) {
        if (stopped()) {
            r.cancelled = true;
            break;
        }
        for (const QString& root : leilaRoots(appData, localAppData, driveC)) {
            if (leilaInstalls.contains(pathKey(root)))
                continue;
            leilaInstalls << pathKey(root);
            for (const QFileInfo& engine : QDir(QDir(root).filePath(QStringLiteral("engines"))).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                if (has(engine.filePath(), QStringLiteral("leila.exe")))
                    consider(QDir(engine.filePath()).filePath(QStringLiteral("leila.exe")));
            }
            addSaves(r, seenSaves, QStringLiteral("Leila in %1").arg(QDir::toNativeSeparators(root)), QDir(root).filePath(QStringLiteral("data")));
        }
        addGame(r, seenGames, gameRoot(hostPath(leilaConfig(appData).value(QStringLiteral("gameDir")).toString(), driveC)));
    }
    // CNF's data folders: the game its configure script chose (game.txt), and the saves of those the launcher's own
    // CNF does not run in: on Linux its own launch.sh's prefix and other prefixes (on Windows the one folder is its own)
    struct CnfHome {
        QString data;
        QString driveC;
        bool saves;
    };
    QList<CnfHome> cnfHomes{{cnfData(places.localAppData), QString(), false}};
    for (const Places::Prefix& prefix : places.prefixes) {
        if (!inside(prefix.driveC, WineLauncher::prefixDir(QStringLiteral("cnf"))))
            cnfHomes << CnfHome{cnfData(prefix.localAppData), prefix.driveC, true};
    }
    if (!places.cnfLinuxHome.isEmpty())
        addGame(r, seenGames, gameRoot(readFirstLine(QDir(places.cnfLinuxHome).filePath(QStringLiteral("game.txt")))));
    for (const CnfHome& home : std::as_const(cnfHomes)) {
        if (home.data.isEmpty())
            continue;
        addGame(r, seenGames, gameRoot(hostPath(readFirstLine(QDir(home.data).filePath(QStringLiteral("game.txt"))), home.driveC)));
        if (home.saves)
            addSaves(r, seenSaves, QStringLiteral("CNF in %1").arg(home.data), home.data);
    }
    if (r.cancelled)
        return r;
    for (const Install& found : std::as_const(r.installs)) {
        const RunnerSpec* spec = findSpec(specs, found.runnerId);
        if (found.runnerId == QLatin1String("cnf") && pathKey(found.home) == pathKey(cnfData(places.localAppData)))
            continue; // the launcher's own CNF keeps its saves there too
        addSaves(r, seenSaves, QStringLiteral("%1 in %2").arg(spec ? spec->name : found.runnerId, QDir::toNativeSeparators(found.home)), found.dataDir());
    }
    // the homes standalone installs keep, even when the program itself is somewhere the scan did not go
    if (!places.appData.isEmpty()) {
        addSaves(r, seenSaves, QStringLiteral("larp (GIMZZY) in %1").arg(QDir::toNativeSeparators(QDir(places.appData).filePath(QStringLiteral("GimzzyLarp")))),
                 QDir(places.appData).filePath(QStringLiteral("GimzzyLarp/data")));
        addSaves(r, seenSaves, QStringLiteral("VODKA or Vodka Continued in %1").arg(QDir::toNativeSeparators(QDir(places.appData).filePath(QStringLiteral("app.skuza.vodka")))),
                 QDir(places.appData).filePath(QStringLiteral("app.skuza.vodka/data")));
        addSaves(r, seenSaves, QStringLiteral("vodka-rdna in %1").arg(QDir::toNativeSeparators(QDir(places.appData).filePath(QStringLiteral("app.vglalala.vodka-rdna")))),
                 QDir(places.appData).filePath(QStringLiteral("app.vglalala.vodka-rdna/data")));
        addSaves(r, seenSaves, QStringLiteral("Tequila in %1").arg(QDir::toNativeSeparators(QDir(places.appData).filePath(QStringLiteral("app.tequila.launcher")))),
                 QDir(places.appData).filePath(QStringLiteral("app.tequila.launcher/data")));
    }
    // before %LOCALAPPDATA%'s larp\, which on Linux is this same folder
    if (!places.larpLinuxHome.isEmpty())
        addSaves(r, seenSaves, QStringLiteral("larp's Linux saves in %1").arg(places.larpLinuxHome), QDir(places.larpLinuxHome).filePath(QStringLiteral("data")));
    if (!places.localAppData.isEmpty()) {
        // clancy: clancy.exe's own default when started without its launcher; larp: larp.exe's and
        // vodka.exe's; jaxe: jaxe.exe's; leila: Leila's engine's
        for (const QString& folder : {QStringLiteral("victory"), QStringLiteral("darner"), QStringLiteral("clancy"), QStringLiteral("larp"), QStringLiteral("jaxe"), QStringLiteral("leila")}) {
            const QString home = QDir(places.localAppData).filePath(folder);
            addSaves(r, seenSaves, QStringLiteral("A runner's saves in %1").arg(QDir::toNativeSeparators(home)), QDir(home).filePath(QStringLiteral("data")));
        }
    }
    // the same homes inside each Wine prefix
    for (const Places::Prefix& prefix : places.prefixes) {
        addSaves(r, seenSaves, QStringLiteral("larp (GIMZZY) in %1").arg(QDir(prefix.appData).filePath(QStringLiteral("GimzzyLarp"))),
                 QDir(prefix.appData).filePath(QStringLiteral("GimzzyLarp/data")));
        addSaves(r, seenSaves, QStringLiteral("VODKA or Vodka Continued in %1").arg(QDir(prefix.appData).filePath(QStringLiteral("app.skuza.vodka"))),
                 QDir(prefix.appData).filePath(QStringLiteral("app.skuza.vodka/data")));
        addSaves(r, seenSaves, QStringLiteral("vodka-rdna in %1").arg(QDir(prefix.appData).filePath(QStringLiteral("app.vglalala.vodka-rdna"))),
                 QDir(prefix.appData).filePath(QStringLiteral("app.vglalala.vodka-rdna/data")));
        addSaves(r, seenSaves, QStringLiteral("Tequila in %1").arg(QDir(prefix.appData).filePath(QStringLiteral("app.tequila.launcher"))),
                 QDir(prefix.appData).filePath(QStringLiteral("app.tequila.launcher/data")));
        for (const QString& folder : {QStringLiteral("victory"), QStringLiteral("darner"), QStringLiteral("clancy"), QStringLiteral("larp"), QStringLiteral("jaxe"), QStringLiteral("leila")}) {
            const QString home = QDir(prefix.localAppData).filePath(folder);
            addSaves(r, seenSaves, QStringLiteral("A runner's saves in %1").arg(home), QDir(home).filePath(QStringLiteral("data")));
        }
    }
    return r;
}

qint64 RunnerDetect::treeBytes(const QString& dir, const QStringList& skip)
{
    qint64 bytes = 0;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QString rel = QDir(dir).relativeFilePath(it.filePath());
        if (!skip.contains(rel.section(QLatin1Char('/'), 0, 0), Qt::CaseInsensitive) && !it.fileInfo().isSymLink())
            bytes += it.fileInfo().size();
    }
    return bytes;
}

bool RunnerDetect::copyTree(const QString& from, const QString& to, const QStringList& skip, const std::function<void(qint64, qint64)>& progress,
                            const std::atomic_bool* cancel, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (!isDir(from))
        return fail(QStringLiteral("%1 is not a folder any more.").arg(QDir::toNativeSeparators(from)));
    if (QFileInfo::exists(to))
        return fail(QStringLiteral("%1 is there already.").arg(QDir::toNativeSeparators(to)));
    struct File {
        QString rel;
        qint64 size;
    };
    QList<File> files;
    qint64 total = 0;
    QDirIterator it(from, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QString rel = QDir(from).relativeFilePath(it.filePath());
        if (skip.contains(rel.section(QLatin1Char('/'), 0, 0), Qt::CaseInsensitive) || it.fileInfo().isSymLink())
            continue;
        files.append({rel, it.fileInfo().size()});
        total += it.fileInfo().size();
    }
    const QString staging = to + QStringLiteral(".part");
    QDir(staging).removeRecursively();
    if (!QDir().mkpath(staging))
        return fail(QStringLiteral("Could not create %1.").arg(QDir::toNativeSeparators(staging)));
    qint64 done = 0;
    for (const File& f : std::as_const(files)) {
        if (cancel && cancel->load()) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Stopped."));
        }
        const QString dst = QDir(staging).filePath(f.rel);
        if (!QDir().mkpath(QFileInfo(dst).absolutePath()) || !QFile::copy(QDir(from).filePath(f.rel), dst) || QFileInfo(dst).size() != f.size) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Could not copy %1.").arg(QDir::toNativeSeparators(QDir(from).filePath(f.rel))));
        }
        done += f.size;
        if (progress)
            progress(done, total);
    }
    if (treeBytes(staging) != total || !QDir().rename(staging, to)) {
        QDir(staging).removeRecursively();
        return fail(QStringLiteral("The copy in %1 did not check out.").arg(QDir::toNativeSeparators(to)));
    }
    return true;
}

RunnerDetect::InstallScan::InstallScan(QObject* parent)
    : QObject(parent)
{
}

RunnerDetect::InstallScan::~InstallScan() { cancel(); }

void RunnerDetect::InstallScan::start(Places places, const QList<const RunnerSpec*>& specs, int depth)
{
    cancel();
    QList<RunnerSpec> copies;
    for (const RunnerSpec* s : specs) {
        if (!s)
            continue;
        copies << *s;
        if (!s->shipsWithLauncher())
            places.skip << Paths::runnerDir(s->id); // what the launcher keeps is not "found"
    }
    m_cancel = std::make_shared<std::atomic_bool>(false);
    m_running = true;
    const quint64 generation = ++m_generation;
    emit started();
    const QPointer<InstallScan> self = this;
    QThreadPool::globalInstance()->start([self, places, copies, depth, generation, stop = m_cancel] {
        QList<const RunnerSpec*> pointers;
        for (const RunnerSpec& s : copies)
            pointers << &s;
        Result result = scan(places, pointers, stop.get(), depth);
        QMetaObject::invokeMethod(qApp, [self, generation, result = std::move(result)] {
            if (!self || self->m_generation != generation)
                return;
            self->m_running = false;
            self->m_result = result;
            emit self->finished();
        });
    });
}

void RunnerDetect::InstallScan::cancel()
{
    if (m_cancel)
        m_cancel->store(true);
    if (m_running) {
        ++m_generation;
        m_running = false;
        m_result = Result{};
        m_result.cancelled = true;
        emit finished();
    }
}

void RunnerDetect::InstallScan::setResult(const Result& result)
{
    if (m_cancel)
        m_cancel->store(true);
    ++m_generation;
    m_running = false;
    m_result = result;
    emit finished();
}
