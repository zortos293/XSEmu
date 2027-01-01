#include "AppSettings.h"
#include "Paths.h"
#include "Runner.h"
#include "RunnerCatalog.h"
#include "RunnerDetect.h"
#include "RunnerManager.h"
#include "SaveStore.h"
#include "SaveSync.h"
#include "SaveTransfer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <atomic>
#include <chrono>
#include <filesystem>

using namespace Qt::StringLiterals;

namespace {

// A made-up title.
const SaveTransfer::Title kTitle{u"ContosoStudios.SaveFixture"_s, u"1A2B3C4D"_s, u"Save Fixture"_s};
const auto kProfile = u"1A2B3C4D/saves/0009000000000001/00000000-0000-0000-0000-00001a2b3c4d"_s;

bool put(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray read(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Every file and folder under root gets this time, so its save time reads the same on any format.
void stamp(const QString& root, const QDateTime& at)
{
    namespace fs = std::filesystem;
    const auto when = fs::file_time_type::clock::now() + std::chrono::milliseconds(at.toMSecsSinceEpoch() - QDateTime::currentMSecsSinceEpoch());
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    QStringList paths{root};
    while (it.hasNext())
        paths << it.next();
    for (const QString& p : paths)
        fs::last_write_time(fs::path(p.toStdWString()), when);
}

QString sha(const QByteArray& bytes) { return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()); }

Saves::Snapshot slot(const QString& name, const QByteArray& data)
{
    return {name, u"Fixture slot"_s, {}, {{u"Save Game Data"_s, data}, {u"Save Game Header"_s, "fixture header"}}};
}

// One save container in a runner's data folder, in the layout every larp and VIctory build keeps.
bool save(const QString& data, const Saves::Snapshot& snapshot)
{
    QString error;
    const bool ok = SaveStore::write(QDir(data).filePath(kProfile), SaveStore::Format::Victory, snapshot, &error);
    if (!ok)
        qWarning("%s", qPrintable(error));
    return ok;
}

// A game folder as a runner's own configure step leaves it: MicrosoftGame.config beside the program.
bool game(const QString& dir)
{
    return put(QDir(dir).filePath(u"MicrosoftGame.config"_s),
               "<?xml version=\"1.0\"?><Game configVersion=\"1\"><Identity Name=\"ContosoStudios.SaveFixture\" Publisher=\"CN=Contoso\" Version=\"1.0.0.0\"/>"
               "<TitleId>1A2B3C4D</TitleId><ShellVisuals DefaultDisplayName=\"Save Fixture\"/></Game>")
        && put(QDir(dir).filePath(u"game.exe"_s), "MZ fixture game");
}

// A PC with every kind of install set up before the launcher, laid out as the packages on XSEmu's R2
// bucket and the runners' GitHub releases unpack (their file names; the programs are stand-ins).
struct Pc {
    RunnerDetect::Places places;
    QString downloads, desktop, drive, appData, localAppData, runners;
    QString larp, larpAmd, community, communityAmd, gimzzy, gimzzyCache, sandbar, darner, clancy, vodka, jaxe, older;
    QString configuredGame, clancyGame, vodkaGame, jaxeGame, foundGame;
};

Pc buildPc(const QTemporaryDir& temp)
{
    Pc pc;
    const auto at = [&temp](const QString& rel) { return QDir::cleanPath(temp.filePath(rel)); };
    pc.downloads = at(u"Users/player/Downloads"_s);
    pc.desktop = at(u"Users/player/Desktop"_s);
    pc.drive = at(u"D"_s);
    pc.appData = at(u"Users/player/AppData/Roaming"_s);
    pc.localAppData = at(u"Users/player/AppData/Local"_s);
    pc.runners = at(u"Users/player/AppData/Local/XSEmu/runners"_s);

    // larp, XSEmu's repackaging of its author's larp-win64.zip, unpacked in Downloads and set up once
    pc.larp = pc.downloads + u"/larp-win64-xsemu"_s;
    pc.configuredGame = at(u"E/Deep/folders/the/game/lives/here"_s);
    put(pc.larp + u"/bin/larp.exe"_s, "larp stand-in");
    put(pc.larp + u"/bin/launch.ps1"_s, "");
    put(pc.larp + u"/BUILD.txt"_s, "larp.exe built 2026-12-05 18:12:45; checkout at commit 67a25de (cross-built and packed on Linux)\n");
    put(pc.larp + u"/XSEMU-PACKAGE.txt"_s, "XSEmu repackaging of larp 2026.12.06 (larp-win64.zip).\n");
    put(pc.larp + u"/options.ini"_s, ("frame_rate = 60\ngame_dir = " + QDir::toNativeSeparators(pc.configuredGame) + "\n").toUtf8());
    put(pc.larp + u"/cache/shaders/a.bin"_s, "translated");
    put(pc.larp + u"/cache/dstorage/b.bin"_s, "kept");
    save(pc.larp + u"/data"_s, slot(u"slot_1"_s, "larp"));
    game(pc.configuredGame);

    // larp-amd-fix-4.2.zip on the Desktop: everything under bin\, launcher.cmd beside it
    pc.larpAmd = pc.desktop + u"/larp-amd-fix-4.2"_s;
    put(pc.larpAmd + u"/bin/larp.exe"_s, "larp-amd stand-in");
    put(pc.larpAmd + u"/launcher.cmd"_s, "");
    put(pc.larpAmd + u"/BUILD.txt"_s, "larp.exe built 2026-12-05 from github.com/iceboerg00/larp-amd, commit f6954fc\n");

    // larp (Community)'s FULL zip in a games folder on another drive: one Larp\ folder
    pc.community = pc.drive + u"/Games/larp-v1.1.12/Larp"_s;
    put(pc.community + u"/bin/larp.exe"_s, "community stand-in");
    put(pc.community + u"/controls.example.ini"_s, "");
    put(pc.community + u"/BUILD.txt"_s, "Larp Community Enhanced Fork v1.1.12 (Windows NVIDIA)\n");

    // larp (Community)'s AMD FULL zip from the same release: the same files, its BUILD.txt names the build
    pc.communityAmd = pc.drive + u"/Games/larp-v1.3.0-amd/Larp"_s;
    put(pc.communityAmd + u"/bin/larp.exe"_s, "community amd stand-in");
    put(pc.communityAmd + u"/controls.example.ini"_s, "");
    put(pc.communityAmd + u"/BUILD.txt"_s, "LarpCity v1.3.0-amd - Windows AMD (FULL)\n");

    // GIMZZY's own install: Gimzzy-Larp1\ with play.cmd; saves in %APPDATA%\GimzzyLarp\data and the
    // shader cache where change-cache.cmd was told to put it
    pc.gimzzy = pc.downloads + u"/Gimzzy-Larp_3/Gimzzy-Larp1"_s;
    pc.gimzzyCache = pc.drive + u"/LarpCache/GimzzyLarpCache"_s;
    put(pc.gimzzy + u"/bin/larp.exe"_s, "gimzzy stand-in");
    put(pc.gimzzy + u"/play.cmd"_s, "");
    put(pc.gimzzy + u"/COPYRIGHT-GIMZZY.txt"_s, "");
    put(pc.gimzzy + u"/options.ini"_s, "frame_rate = 60\n");
    put(pc.appData + u"/GimzzyLarp/cache-dir.txt"_s, (QDir::toNativeSeparators(pc.gimzzyCache) + "\r\n").toUtf8());
    put(pc.gimzzyCache + u"/pipelines/p.bin"_s, "pipelines");
    save(pc.appData + u"/GimzzyLarp/data"_s, slot(u"slot_1"_s, "gimzzy"));

    // the SandBar release zip at a drive's root, its home the one every build of its lineage shares
    pc.sandbar = pc.drive + u"/VIctory-SandBar-0.3.2"_s;
    put(pc.sandbar + u"/victory.exe"_s, "sandbar stand-in");
    put(pc.sandbar + u"/SOURCE.txt"_s, "VIctory-SandBar 0.3.2\nBuilt from commit 5f53e6a5\n");
    save(pc.localAppData + u"/victory/data"_s, slot(u"slot_2"_s, "lineage"));

    // Clancy-1.6.5.zip unpacked in Downloads: its launcher beside bin\, which keeps the game folder in
    // launcher.ini and the saves in data\ beside it; clancy.exe started by hand once, with its own default home
    pc.clancy = pc.downloads + u"/Clancy"_s;
    pc.clancyGame = at(u"F/Elsewhere/deep/below/the/game"_s);
    put(pc.clancy + u"/bin/clancy.exe"_s, "clancy stand-in");
    put(pc.clancy + u"/Clancy Launcher.exe"_s, "");
    put(pc.clancy + u"/launcher.ini"_s, ("ui_language = en\r\ngame_dir = " + QDir::toNativeSeparators(pc.clancyGame) + "\r\nconsole = series-s\r\n").toUtf8());
    save(pc.clancy + u"/data"_s, slot(u"slot_4"_s, "clancy"));
    save(pc.localAppData + u"/clancy/data"_s, slot(u"slot_5"_s, "clancy by hand"));
    game(pc.clancyGame);

    // vodka-win64.zip unpacked in Downloads: its launcher beside vodka.exe, which keeps its config (naming
    // the game folder) and the saves in its app data folder; vodka.exe started by hand once, with larp's
    // own default home
    pc.vodka = pc.downloads + u"/vodka"_s;
    pc.vodkaGame = at(u"F/Elsewhere/vodka/the/game"_s);
    put(pc.vodka + u"/vodka.exe"_s, "vodka stand-in");
    put(pc.vodka + u"/vodka-launcher.exe"_s, "");
    const QJsonObject vodkaPaths{{u"gameDir"_s, QDir::toNativeSeparators(pc.vodkaGame)}, {u"larpExe"_s, QDir::toNativeSeparators(pc.vodka + u"/vodka.exe"_s)}};
    put(pc.appData + u"/app.skuza.vodka/launcher-config.json"_s, QJsonDocument(QJsonObject{{u"paths"_s, vodkaPaths}}).toJson());
    save(pc.appData + u"/app.skuza.vodka/data"_s, slot(u"slot_6"_s, "vodka"));
    save(pc.localAppData + u"/larp/data"_s, slot(u"slot_7"_s, "vodka by hand"));
    game(pc.vodkaGame);

    // jaxe-<tag>.zip unpacked in Downloads: its PowerShell launcher beside bin\, which keeps the game folder
    // in jaxe.ini (written with a byte order mark), the saves in data\ beside it and the shader cache in
    // %LOCALAPPDATA%\jaxe\cache; jaxe.exe started by hand once, with its own default home
    pc.jaxe = pc.downloads + u"/jaxe"_s;
    pc.jaxeGame = at(u"F/Elsewhere/jaxe/the/game"_s);
    put(pc.jaxe + u"/bin/jaxe.exe"_s, "jaxe stand-in");
    put(pc.jaxe + u"/jaxe Launcher.cmd"_s, "");
    put(pc.jaxe + u"/jaxe.ini"_s, ("\xEF\xBB\xBFGameDir=" + QDir::toNativeSeparators(pc.jaxeGame) + "\r\nProfile=Auto\r\nCacheDir=\r\n").toUtf8());
    save(pc.jaxe + u"/data"_s, slot(u"slot_8"_s, "jaxe"));
    save(pc.localAppData + u"/jaxe/data"_s, slot(u"slot_9"_s, "jaxe by hand"));
    put(pc.localAppData + u"/jaxe/cache/pipelines/created-pipelines.bin"_s, "pipelines");
    game(pc.jaxeGame);

    // Darner's release is its program alone
    pc.darner = pc.downloads + u"/darner"_s;
    put(pc.darner + u"/darner.exe"_s, "darner stand-in");

    // the runner folder of an earlier XSEmu copy, kept on the Desktop
    pc.older = pc.desktop + u"/xsemu-runners/larp-amd"_s;
    put(pc.older + u"/app/bin/larp.exe"_s, "older stand-in");
    put(pc.older + u"/runner.json"_s, R"({"id": "larp-amd", "version": "v2026.12.05-amd-3", "executable": "bin/larp.exe"})");
    save(pc.older + u"/data"_s, slot(u"slot_3"_s, "older"));

    // a game in a games folder, and the launcher's own runner folder, which is never searched
    pc.foundGame = pc.drive + u"/Games/Contoso"_s;
    game(pc.foundGame);
    put(pc.runners + u"/larp/app/bin/larp.exe"_s, "the launcher's own");

    pc.places.shallow = {pc.downloads, pc.desktop, pc.drive + u"/Games"_s};
    pc.places.drives = {pc.drive};
    pc.places.appData = pc.appData;
    pc.places.localAppData = pc.localAppData;
    pc.places.skip = {pc.runners};
    return pc;
}

QList<const RunnerSpec*> specs()
{
    QList<const RunnerSpec*> out;
    for (const RunnerSpec& r : Runners::curated())
        out << &r;
    return out;
}

const RunnerDetect::Install* byId(const RunnerDetect::Result& r, const QString& id, const QString& folder = {})
{
    for (const RunnerDetect::Install& i : r.installs) {
        if (i.runnerId == id && (folder.isEmpty() || i.folder == folder))
            return &i;
    }
    return nullptr;
}

QString env(const RunnerSpec& spec, const QString& name)
{
    QString value = spec.processEnvironment(spec.tokens({}, {}, kTitle.package, u"lockhart"_s, 0), {}, false).value(name);
    return QDir::cleanPath(value.replace(u'\\', u'/'));
}

// The built-in catalog with each runner changed by edit; restored by the destructor.
struct Catalog {
    explicit Catalog(const std::function<void(RunnerSpec&)>& edit)
    {
        RunnerCatalog c = RunnerCatalog::parse(RunnerCatalog::builtIn());
        for (RunnerSpec& r : c.runners)
            edit(r);
        Runners::useCatalog(c, RunnerCatalog::Source::BuiltIn, QDateTime::currentDateTimeUtc());
    }
    ~Catalog() { Runners::useCatalog(RunnerCatalog::parse(RunnerCatalog::builtIn()), RunnerCatalog::Source::BuiltIn, QDateTime::currentDateTimeUtc()); }
};

}

class TestRunnerDetect : public QObject {
    Q_OBJECT

    QTemporaryDir m_temp;
    Pc m_pc;
    QString m_launcherData;

    // A launcher on the fixture PC: its own runner folders and data where the PC keeps them.
    void reset()
    {
        QDir(m_pc.runners).removeRecursively();
        QDir(m_launcherData).removeRecursively();
        Paths::setAdoptedRunners({});
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_temp.isValid());
        m_pc = buildPc(m_temp);
        m_launcherData = m_temp.filePath(u"launcher"_s);
        qputenv("XSEMU_RUNNERS_DIR", m_pc.runners.toUtf8());
        qputenv("XSEMU_LAUNCHER_DATA", m_launcherData.toUtf8());
    }

    void init() { reset(); }

    // Linux (docs/launcher-linux.md): installs inside Wine prefixes (Steam's compatdata, the launcher's
    // own) keep their homes in that prefix's AppData, larp's Linux package keeps its own under
    // ~/.local/share/larp and ~/.cache/larp, and Steam's game folders are never walked.
    void findsInstallsThroughWinePrefixesAndLinuxHomes()
    {
        QTemporaryDir root;
        const QString home = root.filePath(u"home"_s);
        const QString launcher = root.filePath(u"launcher"_s);
        const QString steam = home + u"/.local/share/Steam"_s;
        const QString user = steam + u"/steamapps/compatdata/4242/pfx/drive_c/users/steamuser"_s;
        // Darner unpacked in a Proton prefix's Downloads, its home where it puts it on Windows
        const QString darner = user + u"/Downloads/darner"_s;
        QVERIFY(put(darner + u"/darner.exe"_s, "darner stand-in"));
        QVERIFY(save(user + u"/AppData/Local/darner/data"_s, slot(u"slot_1"_s, "darner in a prefix")));
        // jaxe unpacked beside it, its shader cache moved to C:\JaxeCache, a path inside the prefix
        const QString jaxe = user + u"/Downloads/jaxe"_s;
        const QString driveC = steam + u"/steamapps/compatdata/4242/pfx/drive_c"_s;
        QVERIFY(put(jaxe + u"/bin/jaxe.exe"_s, "jaxe stand-in"));
        QVERIFY(put(jaxe + u"/jaxe.ps1"_s, ""));
        QVERIFY(put(jaxe + u"/jaxe.ini"_s, "GameDir=\r\nCacheDir=C:\\JaxeCache\r\n"));
        QVERIFY(QDir().mkpath(driveC + u"/JaxeCache/pipelines"_s));
        // larp (Community)'s Linux package in ~/Games, run by its own linux/run.sh before the launcher
        const QString community = home + u"/Games/larp-linux/Larp"_s;
        QVERIFY(put(community + u"/bin/larp.exe"_s, "community stand-in"));
        QVERIFY(put(community + u"/linux/run.sh"_s, "#!/usr/bin/env bash\n"));
        QVERIFY(put(community + u"/controls.example.ini"_s, ""));
        QVERIFY(put(community + u"/BUILD.txt"_s, "Larp Community Enhanced Fork v1.2.3 (Linux / Proton)\n"));
        QVERIFY(save(home + u"/.local/share/larp/data"_s, slot(u"slot_2"_s, "larp on Linux")));
        QVERIFY(QDir().mkpath(home + u"/.cache/larp/pipelines"_s));
        // the launcher's own prefix for SandBar, with the lineage's home in it and a copy of SandBar
        // the player unpacked into its drive_c\Games; the launcher's other data is never searched
        QVERIFY(save(launcher + u"/prefixes/sandbar/pfx/drive_c/users/steamuser/AppData/Local/victory/data"_s, slot(u"slot_3"_s, "sandbar's prefix")));
        const QString sandbar = launcher + u"/prefixes/sandbar/pfx/drive_c/Games/VIctory-SandBar-0.3.2"_s;
        QVERIFY(put(sandbar + u"/victory.exe"_s, "sandbar stand-in"));
        QVERIFY(put(sandbar + u"/SOURCE.txt"_s, "VIctory-SandBar 0.3.2\nBuilt from commit 5f53e6a5\n"));
        QVERIFY(put(launcher + u"/mods/m/darner.exe"_s, "a file in the mod library"));
        // a game Steam installed is not walked into
        QVERIFY(game(steam + u"/steamapps/common/Contoso"_s));
        QVERIFY(game(home + u"/Games/Fabrikam"_s));

        // a prefix copied from another PC, its profile another account's, reached through a link at ~/.wine
        // (a symbolic link: on Windows QFile::link makes a shortcut, so the prefix is put there itself)
        const QString copied = root.filePath(u"elsewhere/wine-prefix"_s);
        QVERIFY(QDir().mkpath(copied + u"/drive_c/users/alice/AppData/Local"_s));
        for (const QString& shared : {u"Public"_s, u"Default"_s, u"Default User"_s, u"All Users"_s})
            QVERIFY(QDir().mkpath(copied + u"/drive_c/users/"_s + shared));
        QVERIFY(QDir().mkpath(copied + u"/drive_c/Games/darner"_s));
        const QString wine = home + u"/.wine"_s;
#ifdef Q_OS_WIN
        QVERIFY(QDir().rename(copied, wine));
        const QString scanned = wine;
#else
        QVERIFY(QFile::link(copied, wine));
        const QString scanned = copied; // the link's target, the way a picked folder arrives
#endif

        QProcessEnvironment env;
        env.insert(u"HOME"_s, home);
        env.insert(u"USER"_s, u"player"_s);
        const RunnerDetect::Places places = RunnerDetect::Places::linuxPc(env, launcher);
        QCOMPARE(places.prefixes.size(), 3);
        const auto alice = places.prefixOf(scanned + u"/drive_c/Games/darner"_s); // the folder a scan was pointed at
        QVERIFY(alice);
        QCOMPARE(alice->localAppData, QDir::cleanPath(home + u"/.wine/drive_c/users/alice/AppData/Local"_s));
        QVERIFY(places.shallow.contains(QDir::cleanPath(user + u"/Downloads"_s)));
        QVERIFY(places.prefixOf(darner));
        QVERIFY(!places.prefixOf(community));

        const auto found = RunnerDetect::scan(places, specs());
        const auto* d = byId(found, u"darner"_s);
        QVERIFY(d);
        QCOMPARE(d->folder, QDir::cleanPath(darner));
        QCOMPARE(d->home, QDir::cleanPath(user + u"/AppData/Local/darner"_s));
        QCOMPARE(d->saves, 1);
        const auto* j = byId(found, u"jaxe"_s);
        QVERIFY(j);
        QCOMPARE(j->home, QDir::cleanPath(jaxe));
        QCOMPARE(j->cache, QDir::cleanPath(driveC + u"/JaxeCache"_s));
        const auto* sb = byId(found, u"sandbar"_s);
        QVERIFY(sb);
        QCOMPARE(sb->folder, QDir::cleanPath(sandbar));
        QCOMPARE(sb->home, QDir::cleanPath(launcher + u"/prefixes/sandbar/pfx/drive_c/users/steamuser/AppData/Local/victory"_s));
        QVERIFY(!byId(found, u"darner"_s, QDir::cleanPath(launcher + u"/mods/m"_s)));
        const auto* c = byId(found, u"larp-community"_s);
        QVERIFY(c);
        QCOMPARE(c->home, QDir::cleanPath(home + u"/.local/share/larp"_s));
        QCOMPARE(c->cache, QDir::cleanPath(home + u"/.cache/larp"_s));
        QCOMPARE(c->saves, 1);
        QStringList saveHomes;
        for (const RunnerDetect::SaveHome& s : found.saves)
            saveHomes << s.data;
        QVERIFY2(saveHomes.contains(QDir::cleanPath(launcher + u"/prefixes/sandbar/pfx/drive_c/users/steamuser/AppData/Local/victory/data"_s)),
                 qPrintable(saveHomes.join(u'\n')));
        QVERIFY(found.games.contains(QDir::cleanPath(home + u"/Games/Fabrikam"_s)));
        QVERIFY(!found.games.contains(QDir::cleanPath(steam + u"/steamapps/common/Contoso"_s)));
    }

    // Every kind of install is found where its player left it and named as the runner it is.
    void findsEachKind()
    {
        const auto found = RunnerDetect::scan(m_pc.places, specs());
        QVERIFY(!found.cancelled);

        const auto* larp = byId(found, u"larp"_s);
        QVERIFY(larp);
        QCOMPARE(larp->folder, m_pc.larp);
        QCOMPARE(larp->program, m_pc.larp);
        QCOMPARE(larp->home, m_pc.larp);
        QVERIFY(larp->cache.isEmpty());
        QCOMPARE(larp->version, QString::fromLatin1(Runners::kCustomVersion));
        QVERIFY(!larp->pinned);
        QCOMPARE(larp->saves, 1);

        const auto* amd = byId(found, u"larp-amd"_s, m_pc.larpAmd);
        QVERIFY(amd);
        QCOMPARE(amd->program, m_pc.larpAmd);

        const auto* community = byId(found, u"larp-community"_s);
        QVERIFY(community);
        QCOMPARE(community->folder, m_pc.community);
        // the catalog's program is Larp/bin/larp.exe: the folder above Larp\ plays {installDir}
        QCOMPARE(community->program, QFileInfo(m_pc.community).absolutePath());
        QCOMPARE(community->home, m_pc.community);

        const auto* communityAmd = byId(found, u"larp-community-amd"_s);
        QVERIFY(communityAmd);
        QCOMPARE(communityAmd->folder, m_pc.communityAmd);
        QCOMPARE(communityAmd->program, QFileInfo(m_pc.communityAmd).absolutePath());

        const auto* gimzzy = byId(found, u"larp-gimzzy"_s);
        QVERIFY(gimzzy);
        QCOMPARE(gimzzy->folder, m_pc.gimzzy);
        QCOMPARE(gimzzy->program, QFileInfo(m_pc.gimzzy).absolutePath());
        QCOMPARE(gimzzy->home, m_pc.appData + u"/GimzzyLarp"_s);
        QCOMPARE(gimzzy->cache, m_pc.gimzzyCache);
        QCOMPARE(gimzzy->saves, 1);

        const auto* sandbar = byId(found, u"sandbar"_s);
        QVERIFY(sandbar);
        QCOMPARE(sandbar->program, m_pc.sandbar);
        QCOMPARE(sandbar->home, m_pc.localAppData + u"/victory"_s);
        QCOMPARE(sandbar->saves, 1);

        const auto* darner = byId(found, u"darner"_s);
        QVERIFY(darner);
        QCOMPARE(darner->program, m_pc.darner);

        // Clancy's package keeps its home beside it, and its launcher names the game folder
        const auto* clancy = byId(found, u"clancy"_s);
        QVERIFY(clancy);
        QCOMPARE(clancy->folder, m_pc.clancy);
        QCOMPARE(clancy->program, m_pc.clancy);
        QCOMPARE(clancy->home, m_pc.clancy);
        QCOMPARE(clancy->saves, 1);
        QVERIFY(found.games.contains(m_pc.clancyGame));

        // VODKA's package keeps its home in its launcher's app data folder, whose config names the game folder
        const auto* vodka = byId(found, u"vodka"_s);
        QVERIFY(vodka);
        QCOMPARE(vodka->folder, m_pc.vodka);
        QCOMPARE(vodka->program, m_pc.vodka);
        QCOMPARE(vodka->home, m_pc.appData + u"/app.skuza.vodka"_s);
        QCOMPARE(vodka->saves, 1);
        QVERIFY(found.games.contains(m_pc.vodkaGame));

        // jaxe's package keeps its home beside it and its cache in the shared folder, and jaxe.ini names
        // the game folder past its byte order mark
        const auto* jaxe = byId(found, u"jaxe"_s);
        QVERIFY(jaxe);
        QCOMPARE(jaxe->folder, m_pc.jaxe);
        QCOMPARE(jaxe->program, m_pc.jaxe);
        QCOMPARE(jaxe->home, m_pc.jaxe);
        QCOMPARE(jaxe->cache, m_pc.localAppData + u"/jaxe/cache"_s);
        QCOMPARE(jaxe->saves, 1);
        QVERIFY(found.games.contains(m_pc.jaxeGame));

        // an earlier XSEmu copy's runner folder says what it holds in its install record
        const auto* older = byId(found, u"larp-amd"_s, m_pc.older);
        QVERIFY(older);
        QCOMPARE(older->program, m_pc.older + u"/app"_s);
        QCOMPARE(older->home, m_pc.older);
        QCOMPARE(older->version, u"v2026.12.05-amd-3"_s);
        QVERIFY(!older->pinned);

        // the launcher's own runner folder is not an install found on the PC
        for (const auto& i : found.installs)
            QVERIFY2(!i.folder.startsWith(m_pc.runners), qPrintable(i.folder));
        QCOMPARE(found.installs.size(), 11);

        // the game in a games folder, and the one larp's options.ini names far below any searched level
        QVERIFY(found.games.contains(m_pc.foundGame));
        QVERIFY(found.games.contains(m_pc.configuredGame));

        // every data folder with saves, the found installs' homes and the lineage's shared one
        QStringList data;
        for (const auto& home : found.saves)
            data << home.data;
        QVERIFY(data.contains(m_pc.larp + u"/data"_s));
        QVERIFY(data.contains(m_pc.appData + u"/GimzzyLarp/data"_s));
        QVERIFY(data.contains(m_pc.localAppData + u"/victory/data"_s));
        QVERIFY(data.contains(m_pc.older + u"/data"_s));
        QVERIFY(data.contains(m_pc.clancy + u"/data"_s));
        QVERIFY(data.contains(m_pc.localAppData + u"/clancy/data"_s));
        QVERIFY(data.contains(m_pc.appData + u"/app.skuza.vodka/data"_s));
        QVERIFY(data.contains(m_pc.localAppData + u"/larp/data"_s));
        QVERIFY(data.contains(m_pc.jaxe + u"/data"_s));
        QVERIFY(data.contains(m_pc.localAppData + u"/jaxe/data"_s));
        QCOMPARE(data.size(), 10);
    }

    // vodka-rdna's package is VODKA's layout with its own play.ps1 (or its README), and each is named as
    // itself. Its launcher keeps its home in its own app data folder, whose config names the game folder,
    // or beside it when its config is there; play.ps1 keeps the game's program in play.txt beside vodka.exe.
    void tellsVodkaRdnaFromVodka()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QString vodka = at(u"Downloads/vodka"_s);
        const QString rdna = at(u"Downloads/vodka-rdna"_s);
        const QString portable = at(u"Downloads/vodka-rdna-portable"_s);
        for (const QString& pkg : {vodka, rdna, portable}) {
            QVERIFY(put(pkg + u"/vodka.exe"_s, "vodka stand-in"));
            QVERIFY(put(pkg + u"/vodka-launcher.exe"_s, ""));
        }
        QVERIFY(put(rdna + u"/play.ps1"_s, ""));
        QVERIFY(put(portable + u"/README.md"_s, "# vodka-rdna\n"));
        const QString launcherGame = at(u"F/Elsewhere/rdna/game"_s);
        const QString playedGame = at(u"G/Played/from/play"_s);
        QVERIFY(game(launcherGame) && game(playedGame));
        const QJsonObject paths{{u"gameDir"_s, QDir::toNativeSeparators(launcherGame)}};
        QVERIFY(put(places.appData + u"/app.vglalala.vodka-rdna/launcher-config.json"_s, QJsonDocument(QJsonObject{{u"paths"_s, paths}}).toJson()));
        QVERIFY(save(places.appData + u"/app.vglalala.vodka-rdna/data"_s, slot(u"slot_1"_s, "vodka-rdna")));
        QVERIFY(put(portable + u"/launcher-config.json"_s, "{}"));
        QVERIFY(save(portable + u"/data"_s, slot(u"slot_2"_s, "portable")));
        QVERIFY(put(portable + u"/play.txt"_s, "\xEF\xBB\xBF" + QDir::toNativeSeparators(playedGame + u"/game.exe"_s).toUtf8() + "\r\n"));

        const auto found = RunnerDetect::scan(places, specs());
        QCOMPARE(found.installs.size(), 3);
        const auto* v = byId(found, u"vodka"_s);
        QVERIFY(v);
        QCOMPARE(v->folder, vodka);
        QCOMPARE(v->home, vodka);
        const auto* r = byId(found, u"vodka-rdna"_s, rdna);
        QVERIFY(r);
        QCOMPARE(r->program, rdna);
        QCOMPARE(r->home, places.appData + u"/app.vglalala.vodka-rdna"_s);
        QCOMPARE(r->saves, 1);
        const auto* p = byId(found, u"vodka-rdna"_s, portable);
        QVERIFY(p);
        QCOMPARE(p->home, portable);
        QCOMPARE(p->saves, 1);
        QVERIFY(found.games.contains(launcherGame));
        QVERIFY(found.games.contains(playedGame));
        QStringList data;
        for (const auto& home : found.saves)
            data << home.data;
        QVERIFY(data.contains(places.appData + u"/app.vglalala.vodka-rdna/data"_s));
        QVERIFY(data.contains(portable + u"/data"_s));
        QCOMPARE(data.size(), 2);
    }

    // Vodka Continued's package is found by its own program, vodka-continued.exe, beside its own launcher. That
    // launcher keeps VODKA's app id, so its home is VODKA's app data folder, whose config names the game folder,
    // or beside it when its config is there (a portable install). A VODKA folder it was unpacked over, as its
    // README asks, is one install, found as Vodka Continued with that home.
    void findsVodkaContinued()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QString continued = at(u"Downloads/vodka-continued"_s);
        const QString over = at(u"Downloads/vodka"_s);
        const QString portable = at(u"Downloads/vodka-continued-portable"_s);
        for (const QString& pkg : {continued, over, portable}) {
            QVERIFY(put(pkg + u"/vodka-continued.exe"_s, "vodka-continued stand-in"));
            QVERIFY(put(pkg + u"/vodka-continued-launcher.exe"_s, ""));
        }
        QVERIFY(put(over + u"/vodka.exe"_s, "vodka stand-in"));
        QVERIFY(put(over + u"/vodka-launcher.exe"_s, ""));
        const QString launcherGame = at(u"F/Elsewhere/continued/game"_s);
        QVERIFY(game(launcherGame));
        const QJsonObject paths{{u"gameDir"_s, QDir::toNativeSeparators(launcherGame)}};
        QVERIFY(put(places.appData + u"/app.skuza.vodka/launcher-config.json"_s, QJsonDocument(QJsonObject{{u"paths"_s, paths}}).toJson()));
        QVERIFY(save(places.appData + u"/app.skuza.vodka/data"_s, slot(u"slot_1"_s, "continued")));
        QVERIFY(put(portable + u"/launcher-config.json"_s, "{}"));
        QVERIFY(save(portable + u"/data"_s, slot(u"slot_2"_s, "portable")));

        const auto found = RunnerDetect::scan(places, specs());
        QCOMPARE(found.installs.size(), 3);
        const auto* c = byId(found, u"vodka-continued"_s, continued);
        QVERIFY(c);
        QCOMPARE(c->program, continued);
        QCOMPARE(c->executable, continued + u"/vodka-continued.exe"_s);
        QCOMPARE(c->home, places.appData + u"/app.skuza.vodka"_s);
        QCOMPARE(c->saves, 1);
        const auto* o = byId(found, u"vodka-continued"_s, over);
        QVERIFY(o);
        QCOMPARE(o->home, places.appData + u"/app.skuza.vodka"_s);
        QCOMPARE(o->executable, over + u"/vodka-continued.exe"_s);
        QVERIFY(!byId(found, u"vodka"_s));
        const auto* p = byId(found, u"vodka-continued"_s, portable);
        QVERIFY(p);
        QCOMPARE(p->home, portable);
        QCOMPARE(p->saves, 1);
        QVERIFY(found.games.contains(launcherGame));
        QStringList data;
        for (const auto& home : found.saves)
            data << home.data;
        QVERIFY(data.contains(places.appData + u"/app.skuza.vodka/data"_s));
        QVERIFY(data.contains(portable + u"/data"_s));
        QCOMPARE(data.size(), 2);
    }

    // Tequila's package is found by its own program, tequila.exe. Its launcher's home is %APPDATA%\app.tequila.launcher,
    // whose config names the game folder, or the package folder when a portable marker or its config is beside it.
    void findsTequila()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QString installed = at(u"Downloads/tequila"_s);
        const QString portable = at(u"Downloads/tequila-portable"_s);
        for (const QString& pkg : {installed, portable}) {
            QVERIFY(put(pkg + u"/tequila.exe"_s, "tequila stand-in"));
            QVERIFY(put(pkg + u"/tequila-launcher.exe"_s, ""));
        }
        const QString launcherGame = at(u"F/Elsewhere/tequila/game"_s);
        QVERIFY(game(launcherGame));
        const QJsonObject paths{{u"gameDir"_s, QDir::toNativeSeparators(launcherGame)}};
        QVERIFY(put(places.appData + u"/app.tequila.launcher/launcher-config.json"_s, QJsonDocument(QJsonObject{{u"paths"_s, paths}}).toJson()));
        QVERIFY(save(places.appData + u"/app.tequila.launcher/data"_s, slot(u"slot_1"_s, "tequila")));
        QVERIFY(put(portable + u"/tequila-portable.txt"_s, ""));
        QVERIFY(save(portable + u"/data"_s, slot(u"slot_2"_s, "portable")));

        const auto found = RunnerDetect::scan(places, specs());
        QCOMPARE(found.installs.size(), 2);
        const auto* t = byId(found, u"tequila"_s, installed);
        QVERIFY(t);
        QCOMPARE(t->program, installed);
        QCOMPARE(t->executable, installed + u"/tequila.exe"_s);
        QCOMPARE(t->home, places.appData + u"/app.tequila.launcher"_s);
        QCOMPARE(t->saves, 1);
        const auto* p = byId(found, u"tequila"_s, portable);
        QVERIFY(p);
        QCOMPARE(p->home, portable);
        QCOMPARE(p->saves, 1);
        QVERIFY(found.games.contains(launcherGame));
        QStringList data;
        for (const auto& home : found.saves)
            data << home.data;
        QVERIFY(data.contains(places.appData + u"/app.tequila.launcher/data"_s));
        QVERIFY(data.contains(portable + u"/data"_s));
        QCOMPARE(data.size(), 2);
    }

    // Xiaohu's package keeps its program in target\release\victory.exe below the folder with its own launcher,
    // Xiaohu-Launcher.cmd, and is found as Xiaohu, not as another VIctory build named victory.exe. Its launcher keeps
    // the game folder in game_dir.txt beside it, and VICTORY_HOME's default, %LOCALAPPDATA%\victory, is its home.
    void findsXiaohu()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QString pkg = at(u"Downloads/Xiaohu-Victory-Nvidia"_s);
        QVERIFY(put(pkg + u"/target/release/victory.exe"_s, "xiaohu stand-in"));
        QVERIFY(put(pkg + u"/Xiaohu-Launcher.cmd"_s, ""));
        const QString theGame = at(u"F/Elsewhere/xiaohu/game"_s);
        QVERIFY(game(theGame));
        QVERIFY(put(pkg + u"/game_dir.txt"_s, QDir::toNativeSeparators(theGame).toUtf8()));
        QVERIFY(save(places.localAppData + u"/victory/data"_s, slot(u"slot_1"_s, "xiaohu")));

        // an earlier XSEmu copy's runner folder, with its install record and saves above app\target\release
        const QString copy = at(u"Downloads/xiaohu"_s);
        QVERIFY(put(copy + u"/app/target/release/victory.exe"_s, "xiaohu stand-in"));
        QVERIFY(put(copy + u"/runner.json"_s, R"({"id": "xiaohu", "version": "v4.1.1", "executable": "target/release/victory.exe"})"));
        QVERIFY(save(copy + u"/data"_s, slot(u"slot_2"_s, "xiaohu copy")));

        const auto found = RunnerDetect::scan(places, specs());
        QCOMPARE(found.installs.size(), 2);
        const auto* c = byId(found, u"xiaohu"_s, copy);
        QVERIFY(c);
        QCOMPARE(c->home, copy);
        QCOMPARE(c->program, copy + u"/app"_s);
        QCOMPARE(c->saves, 1);
        const auto* x = byId(found, u"xiaohu"_s, pkg);
        QVERIFY(x);
        QCOMPARE(x->folder, pkg);
        QCOMPARE(x->program, pkg);
        QCOMPARE(x->executable, pkg + u"/target/release/victory.exe"_s);
        QCOMPARE(x->home, places.localAppData + u"/victory"_s);
        QCOMPARE(x->saves, 1);
        QVERIFY(!byId(found, u"sandbar"_s));
        QVERIFY(found.games.contains(theGame));
    }

    // Leila's launcher writes its engine into <its install>\engines\<build>\ (leila.exe, beside an engine.txt
    // naming leila), with data\ and caches\<build>\ in the install folder: %LOCALAPPDATA%\Leila, or the one its
    // %APPDATA%\Leila\config.json names, which also names the game folder. Its launcher, a leila.exe too, is not
    // an install, and XSEmu's package of the engine folder, unpacked by hand, keeps data\ beside it.
    void findsLeila()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QByteArray mark = "leila\nleila-2.5.1-98ac5728\nk6-b27-7dbbe6dd\n";
        const QString usual = places.localAppData + u"/Leila"_s;
        const QString usualEngine = usual + u"/engines/leila-2.5.1-98ac5728"_s;
        const QString moved = at(u"D/Games/Leila"_s);
        const QString movedEngine = moved + u"/engines/leila-2.5.0-5d2d88de"_s;
        for (const QString& engine : {usualEngine, movedEngine}) {
            QVERIFY(put(engine + u"/leila.exe"_s, "leila stand-in"));
            QVERIFY(put(engine + u"/engine.txt"_s, mark));
        }
        QVERIFY(QDir().mkpath(moved + u"/caches/k6-b27-7dbbe6dd/pipelines"_s));
        QVERIFY(save(moved + u"/data"_s, slot(u"slot_1"_s, "leila")));
        QVERIFY(save(usual + u"/data"_s, slot(u"slot_2"_s, "leila before the move")));
        const QString theGame = at(u"F/Elsewhere/leila/game"_s);
        QVERIFY(game(theGame));
        const QJsonObject config{{u"installDir"_s, QDir::toNativeSeparators(moved)}, {u"gameDir"_s, QDir::toNativeSeparators(theGame)}};
        QVERIFY(put(places.appData + u"/Leila/config.json"_s, QJsonDocument(config).toJson()));
        QVERIFY(put(at(u"Downloads/leila.exe"_s), "Leila's launcher"));
        const QString pkg = at(u"Downloads/Leila-v2.5.1-xsemu"_s);
        QVERIFY(put(pkg + u"/leila.exe"_s, "leila stand-in"));
        QVERIFY(put(pkg + u"/engine.txt"_s, mark));
        QVERIFY(put(pkg + u"/XSEMU-PACKAGE.txt"_s, "XSEmu's package of Leila v2.5.1"));

        const auto found = RunnerDetect::scan(places, specs());
        QCOMPARE(found.installs.size(), 3);
        const auto* m = byId(found, u"leila"_s, movedEngine);
        QVERIFY(m);
        QVERIFY(m->program.isEmpty()); // its runtimes are beside engines\, so it is copied, never used in place
        QCOMPARE(m->executable, movedEngine + u"/leila.exe"_s);
        QCOMPARE(m->home, moved);
        QCOMPARE(m->cache, moved + u"/caches/k6-b27-7dbbe6dd"_s);
        QCOMPARE(m->saves, 1);
        const auto* u = byId(found, u"leila"_s, usualEngine);
        QVERIFY(u);
        QCOMPARE(u->home, usual);
        QVERIFY(u->cache.isEmpty());
        QCOMPARE(u->saves, 1);
        const auto* p = byId(found, u"leila"_s, pkg);
        QVERIFY(p);
        QCOMPARE(p->program, pkg);
        QCOMPARE(p->home, pkg);
        QVERIFY(found.games.contains(theGame));
        QStringList data;
        for (const auto& home : found.saves)
            data << home.data;
        QVERIFY(data.contains(moved + u"/data"_s));
        QVERIFY(data.contains(usual + u"/data"_s));

        // its own install is not laid out as the catalog's: the launcher copies it instead
        AppSettings settings(m_temp.filePath(u"settings-leila.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        runners.acceptTerms(u"leila"_s, runners.spec(u"leila"_s)->termsKey());
        QString error;
        QVERIFY(!runners.adopt(*m, RunnerManager::Adoption::InPlace, &error));
        QVERIFY2(error.contains(u"Copy it into XSEmu"_s), qPrintable(error));
        QVERIFY(!runners.hasInstall(u"leila"_s));
    }

    // A CNF build is one folder: bin\cnf.exe with a README.txt that opens with "cnf" and launch.cmd beside bin\. Every
    // build keeps its settings, saves (GameSave\) and game.txt, the game's program its configure script chose, in
    // the known folder %LOCALAPPDATA%\cnf, which is also where the launcher's own CNF keeps them: no other saves.
    void findsCnf()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QString pkg = at(u"Downloads/cnf-ee424ca0e9"_s);
        QVERIFY(put(pkg + u"/bin/cnf.exe"_s, "cnf stand-in"));
        QVERIFY(put(pkg + u"/launch.cmd"_s, "@echo off\r\n"));
        QVERIFY(put(pkg + u"/README.txt"_s, "cnf\n\nRuns the game on PC, on D3D12.\n"));
        const QString theGame = at(u"F/Elsewhere/cnf/game"_s);
        QVERIFY(game(theGame));
        const QString data = places.localAppData + u"/cnf"_s;
        QVERIFY(put(data + u"/game.txt"_s, QDir::toNativeSeparators(theGame + u"/game.exe"_s).toUtf8() + "\r\n"));
        QString error;
        QVERIFY2(SaveStore::write(data + u"/GameSave/000900002C4E0001/scid-00000000-0000-0000-0000-00001a2b3c4d"_s, SaveStore::Format::Cnf,
                                  slot(u"slot_1"_s, "cnf"), &error),
                 qPrintable(error));

        const auto found = RunnerDetect::scan(places, specs());
        const auto* c = byId(found, u"cnf"_s, pkg);
        QVERIFY(c);
        QCOMPARE(c->executable, pkg + u"/bin/cnf.exe"_s);
        QCOMPARE(c->program, pkg);
        QCOMPARE(c->home, data);
        QCOMPARE(c->saves, 1);
        QVERIFY2(found.games.contains(theGame), qPrintable(found.games.join(u", "_s)));
        for (const auto& home : found.saves)
            QVERIFY2(QDir::cleanPath(home.data) != data, qPrintable(home.data));

        // used in place, {installDir} is the build folder
        AppSettings settings(m_temp.filePath(u"settings-cnf.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        runners.acceptTerms(u"cnf"_s, runners.spec(u"cnf"_s)->termsKey());
        QVERIFY2(runners.adopt(*c, RunnerManager::Adoption::InPlace, &error), qPrintable(error));
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(runners.spec(u"cnf"_s)->packageDir())), pkg);
        QSignalSpy gone(&runners, &RunnerManager::uninstalled);
        QVERIFY2(runners.uninstall(u"cnf"_s, &error), qPrintable(error));
        QVERIFY(gone.wait(10000));
        QVERIFY(QFileInfo::exists(pkg + u"/bin/cnf.exe"_s));
    }

    // In a Wine prefix CNF's data folder is the prefix's AppData\Local\cnf, with game.txt naming a Windows path, and
    // its saves there are a source for the launcher's save sync in CNF's own layout.
    void findsCnfInAWinePrefix()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        const QString driveC = at(u"pfx/drive_c"_s);
        const QString user = driveC + u"/users/steamuser"_s;
        RunnerDetect::Places places;
        places.prefixes = {{driveC, user + u"/AppData/Roaming"_s, user + u"/AppData/Local"_s}};
        places.shallow = {driveC + u"/Games"_s};
        const QString pkg = driveC + u"/Games/cnf-ee424ca0e9"_s;
        QVERIFY(put(pkg + u"/bin/cnf.exe"_s, "cnf stand-in"));
        QVERIFY(put(pkg + u"/launch.cmd"_s, ""));
        QVERIFY(put(pkg + u"/README.txt"_s, "cnf\n"));
        const QString theGame = driveC + u"/Games/cnf/game"_s;
        QVERIFY(game(theGame));
#ifdef Q_OS_WIN
        const QByteArray gameExe = "C:\\Games\\cnf\\game\\game.exe";
#else
        const QByteArray gameExe = "Z:" + QString(theGame + u"/game.exe"_s).replace(u'/', u'\\').toUtf8();
#endif
        const QString data = user + u"/AppData/Local/cnf"_s;
        QVERIFY(put(data + u"/game.txt"_s, gameExe + "\r\n"));
        const QString provider = data + u"/GameSave/000900002C4E0001/scid-00000000-0000-0000-0000-00001a2b3c4d"_s;
        QString error;
        QVERIFY2(SaveStore::write(provider, SaveStore::Format::Cnf, slot(u"slot_1"_s, "cnf in a prefix"), &error), qPrintable(error));

        const auto found = RunnerDetect::scan(places, specs());
        const auto* c = byId(found, u"cnf"_s, pkg);
        QVERIFY(c);
        QCOMPARE(c->home, data);
        QCOMPARE(c->saves, 1);
        QVERIFY2(found.games.contains(theGame), qPrintable(found.games.join(u", "_s)));
        QMap<QString, QString> homes;
        for (const auto& home : found.saves)
            homes.insert(home.label, home.data);
        QCOMPARE(homes.size(), 1);
        QCOMPARE(QDir::cleanPath(homes.first()), data);

        AppSettings settings(m_temp.filePath(u"settings-cnf-prefix.ini"_s));
        settings.addFoundSaves(homes);
        const auto sources = SaveTransfer::retiredTargets(kTitle, settings, specs());
        QCOMPARE(sources.size(), 1);
        QCOMPARE(sources.first().format, SaveStore::Format::Cnf);
        QCOMPARE(QDir::cleanPath(sources.first().root), provider);
        QVERIFY(SaveStore::read(sources.first().root, SaveStore::Format::Cnf, u"slot_1"_s, &error));
    }

    // Inside a Wine prefix Leila's config.json names Windows paths: C:\ is the prefix's drive_c.
    void findsLeilaInAWinePrefix()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        const QString driveC = at(u"pfx/drive_c"_s);
        const QString user = driveC + u"/users/steamuser"_s;
        RunnerDetect::Places places;
        places.prefixes = {{driveC, user + u"/AppData/Roaming"_s, user + u"/AppData/Local"_s}};
        const QString install = driveC + u"/LeilaPrivate/Runner"_s;
        const QString engine = install + u"/engines/leila-2.5.1-98ac5728"_s;
        QVERIFY(put(engine + u"/leila.exe"_s, "leila stand-in"));
        QVERIFY(put(engine + u"/engine.txt"_s, "leila\nleila-2.5.1-98ac5728\nk6-b27-7dbbe6dd\n"));
        QVERIFY(save(install + u"/data"_s, slot(u"slot_1"_s, "leila in a prefix")));
        const QString theGame = driveC + u"/Games/leila"_s;
        QVERIFY(game(theGame));
#ifdef Q_OS_WIN
        const QString gameDir = u"C:\\Games\\leila"_s;
#else
        const QString gameDir = u"Z:"_s + QString(theGame).replace(u'/', u'\\');
#endif
        const QJsonObject config{{u"installDir"_s, u"C:\\LeilaPrivate\\Runner"_s}, {u"gameDir"_s, gameDir}};
        QVERIFY(put(user + u"/AppData/Roaming/Leila/config.json"_s, QJsonDocument(config).toJson()));

        const auto found = RunnerDetect::scan(places, specs());
        const auto* l = byId(found, u"leila"_s, engine);
        QVERIFY(l);
        QCOMPARE(l->home, install);
        QCOMPARE(l->saves, 1);
        QVERIFY2(found.games.contains(theGame), qPrintable(found.games.join(u", "_s)));
    }

    // larp-more-better's package is larp's layout (bin\larp.exe, launcher.cmd) with a BUILD.txt naming it, and
    // is found as itself, not as larp (AMD), whose packages also carry launcher.cmd. Its launchers keep the game
    // folder in game-dir.txt and the saves in data\ beside it, and one shader cache for every install in
    // %LOCALAPPDATA%\larp-epoch3-frontier\cache-v06, else cache-v06\ in the package.
    void findsLarpMoreBetter()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QString shared = at(u"Downloads/larp-more-better-v0.6.3-universal"_s);
        const QString own = at(u"Downloads/larp-more-better-v0.6.0-universal"_s);
        const QString amd = at(u"Downloads/larp-amd-fix-4.2"_s);
        for (const QString& pkg : {shared, own, amd}) {
            QVERIFY(put(pkg + u"/bin/larp.exe"_s, "larp stand-in"));
            QVERIFY(put(pkg + u"/launcher.cmd"_s, ""));
        }
        QVERIFY(put(shared + u"/BUILD.txt"_s, "larp-more-better v0.6.3 for Windows x64\nversion=v0.6.3\n"));
        QVERIFY(put(own + u"/BUILD.txt"_s, "larp-more-better v0.6.0 for Windows x64\n"));
        QVERIFY(put(amd + u"/BUILD.txt"_s, "larp.exe built 2026-12-05 from github.com/iceboerg00/larp-amd, commit f6954fc\n"));
        const QString theGame = at(u"F/Elsewhere/lmb/game"_s);
        QVERIFY(game(theGame));
        QVERIFY(put(shared + u"/game-dir.txt"_s, "\xEF\xBB\xBF" + QDir::toNativeSeparators(theGame).toUtf8() + "\r\n"));
        QVERIFY(save(shared + u"/data"_s, slot(u"slot_1"_s, "larp-more-better")));
        QVERIFY(put(own + u"/cache-v06/shaders.data"_s, "pack"));

        // the shared cache is not there yet: each install's own cache-v06
        auto found = RunnerDetect::scan(places, specs());
        QCOMPARE(found.installs.size(), 3);
        const auto* a = byId(found, u"larp-amd"_s);
        QVERIFY(a);
        QCOMPARE(a->folder, amd);
        const auto* o = byId(found, u"larp-more-better"_s, own);
        QVERIFY(o);
        QCOMPARE(o->program, own);
        QCOMPARE(o->home, own);
        QCOMPARE(o->cache, own + u"/cache-v06"_s);

        QVERIFY(put(places.localAppData + u"/larp-epoch3-frontier/cache-v06/shaders.data"_s, "pack"));
        found = RunnerDetect::scan(places, specs());
        const auto* l = byId(found, u"larp-more-better"_s, shared);
        QVERIFY(l);
        QCOMPARE(l->program, shared);
        QCOMPARE(l->home, shared);
        QCOMPARE(l->cache, places.localAppData + u"/larp-epoch3-frontier/cache-v06"_s);
        QCOMPARE(l->saves, 1);
        QVERIFY(found.games.contains(theGame));
        QStringList data;
        for (const auto& home : found.saves)
            data << home.data;
        QCOMPARE(data, QStringList{shared + u"/data"_s});

        // from v0.8.0 the package has no launcher.cmd and no game-dir.txt: its bin\BUILD.txt names LarpMoreBetter, and
        // the lmb.toml its launcher writes beside it names the game folder and the shader cache's epoch, whose cache is
        // %LOCALAPPDATA%\larp-more-better\cache-<epoch>, never the 0.6 one
        const QString current = at(u"Downloads/LarpMoreBetter-0.8.0"_s);
        QVERIFY(put(current + u"/bin/larp.exe"_s, "larp stand-in 0.8"));
        QVERIFY(put(current + u"/larp-launcher.exe"_s, ""));
        QVERIFY(put(current + u"/bin/BUILD.txt"_s, "LarpMoreBetter 0.8.0 for Windows x64\nversion=0.8.0\n"));
        const QString newGame = at(u"F/Elsewhere/lmb8/game"_s);
        QVERIFY(game(newGame));
        const QByteArray gameDir = QDir::toNativeSeparators(newGame).replace(QLatin1Char('\\'), u"\\\\"_s).toUtf8();
        QVERIFY(put(current + u"/lmb.toml"_s, "[meta]\ngame_dir = \"" + gameDir + "\"\ncache_dir = \"\"\ncache_slot = \"v080-a\"\nold_cache_dir = \"C:\\\\old\"\n"));
        QVERIFY(save(current + u"/data"_s, slot(u"slot_2"_s, "larp-more-better")));
        found = RunnerDetect::scan(places, specs());
        const auto* fresh = byId(found, u"larp-more-better"_s, current);
        QVERIFY(fresh);
        QCOMPARE(fresh->home, current);
        QVERIFY(fresh->cache.isEmpty()); // its epoch's cache is not there yet, and the 0.6 one is of no use to it
        QVERIFY(put(places.localAppData + u"/larp-more-better/cache-v080-a/shaders/a.bin"_s, "shader"));
        found = RunnerDetect::scan(places, specs());
        fresh = byId(found, u"larp-more-better"_s, current);
        QVERIFY(fresh);
        QCOMPARE(fresh->cache, places.localAppData + u"/larp-more-better/cache-v080-a"_s);
        QCOMPARE(fresh->saves, 1);
        QVERIFY(found.games.contains(newGame));
        QVERIFY(!byId(found, u"larp-amd"_s, current));
    }

    // jaxe's launcher keeps the saves in data\ beside its package up to v2026.12.17.2; from v2026.12.17.3 on
    // (its version.txt) in %LOCALAPPDATA%\jaxe\data, shared by every install, where it copies data\ beside
    // the package at its first start. Both keep the shader cache in %LOCALAPPDATA%\jaxe\cache.
    void findsJaxeSharedData()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto at = [&root](const QString& rel) { return QDir::cleanPath(root.filePath(rel)); };
        RunnerDetect::Places places;
        places.shallow = {at(u"Downloads"_s)};
        places.appData = at(u"AppData/Roaming"_s);
        places.localAppData = at(u"AppData/Local"_s);
        const QString shared = at(u"Downloads/jaxe-v2026.12.18.5"_s);
        const QString own = at(u"Downloads/jaxe-v2026.12.17.1"_s);
        for (const QString& pkg : {shared, own}) {
            QVERIFY(put(pkg + u"/bin/jaxe.exe"_s, "jaxe stand-in"));
            QVERIFY(put(pkg + u"/jaxe.ps1"_s, ""));
            QVERIFY(save(pkg + u"/data"_s, slot(u"slot_1"_s, "jaxe beside its package")));
        }
        QVERIFY(put(shared + u"/version.txt"_s, "2026.12.18.5"));
        QVERIFY(put(own + u"/version.txt"_s, "2026.12.17.1"));
        const QString cache = places.localAppData + u"/jaxe/cache"_s;
        QVERIFY(put(cache + u"/pipelines/created-pipelines.bin"_s, "pipelines"));

        // the newer launcher has not started yet: data\ beside each package
        auto found = RunnerDetect::scan(places, specs());
        QCOMPARE(found.installs.size(), 2);
        for (const QString& pkg : {shared, own}) {
            const auto* j = byId(found, u"jaxe"_s, pkg);
            QVERIFY(j);
            QCOMPARE(j->home, pkg);
            QCOMPARE(j->cache, cache);
        }

        QVERIFY(save(places.localAppData + u"/jaxe/data"_s, slot(u"slot_2"_s, "jaxe's shared data")));
        found = RunnerDetect::scan(places, specs());
        const auto* s = byId(found, u"jaxe"_s, shared);
        QVERIFY(s);
        QCOMPARE(s->program, shared);
        QCOMPARE(s->home, places.localAppData + u"/jaxe"_s);
        QVERIFY(s->cache.isEmpty());
        QCOMPARE(s->saves, 1);
        const auto* o = byId(found, u"jaxe"_s, own);
        QVERIFY(o);
        QCOMPARE(o->home, own);
        QCOMPARE(o->cache, cache);
    }

    // A program whose SHA-256 is the catalog's is the pinned version; a runner whose asset is its program
    // matches on the asset's SHA-256.
    void pinnedProgramsMatch()
    {
        const QString larpSha = sha(read(m_pc.larp + u"/bin/larp.exe"_s));
        const QString darnerSha = sha(read(m_pc.darner + u"/darner.exe"_s));
        Catalog catalog([&](RunnerSpec& r) {
            if (r.id == u"larp"_s)
                r.fileSha256 = {{u"bin/larp.exe"_s, larpSha}};
            if (r.id == u"darner"_s)
                r.assetSha256 = darnerSha;
        });
        const auto found = RunnerDetect::scan(m_pc.places, specs());
        const auto* larp = byId(found, u"larp"_s);
        QVERIFY(larp && larp->pinned);
        QCOMPARE(larp->version, Runners::find(u"larp"_s)->pinnedVersion());
        const auto* darner = byId(found, u"darner"_s);
        QVERIFY(darner && darner->pinned);
        QCOMPARE(darner->version, Runners::find(u"darner"_s)->pinnedVersion());
        // the hash wins over every other mark: larp-amd's package with larp's program is larp
        const QString amd = m_temp.filePath(u"amd-with-larp"_s);
        put(amd + u"/bin/larp.exe"_s, read(m_pc.larp + u"/bin/larp.exe"_s));
        put(amd + u"/launcher.cmd"_s, "");
        const auto swapped = RunnerDetect::identify(amd + u"/bin/larp.exe"_s, m_pc.places, specs());
        QVERIFY(swapped);
        QCOMPARE(swapped->runnerId, u"larp"_s);
        QVERIFY(swapped->pinned);
    }

    void cancels()
    {
        std::atomic_bool stop{true};
        const auto found = RunnerDetect::scan(m_pc.places, specs(), &stop);
        QVERIFY(found.cancelled);
        QVERIFY(found.installs.isEmpty());
    }

    // "Scan a folder…" walks deeper than the known places.
    void scansAPickedFolder()
    {
        const QString deep = m_temp.filePath(u"F/a/b/c/d/larp-amd-fix-4.2"_s);
        put(deep + u"/bin/larp.exe"_s, "larp-amd stand-in");
        put(deep + u"/launcher.cmd"_s, "");
        RunnerDetect::Places places = m_pc.places;
        places.shallow = {m_temp.filePath(u"F"_s)};
        places.drives.clear();
        QVERIFY(RunnerDetect::scan(places, specs()).installs.isEmpty());
        const auto found = RunnerDetect::scan(places, specs(), nullptr, RunnerDetect::kFolderDepth);
        QVERIFY(byId(found, u"larp-amd"_s, QDir::cleanPath(deep)));
    }

    // Use in place: installed where it is, its saves, settings and cache where they were; an uninstall
    // removes only the launcher's records.
    void usesAnInstallInPlace()
    {
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        const auto found = RunnerDetect::scan(m_pc.places, specs());
        const auto* larp = byId(found, u"larp"_s);
        QVERIFY(larp);
        QString error;
        QSignalSpy adopted(&runners, &RunnerManager::adopted);
        // nothing is adopted until the player accepts the terms its files come under
        QVERIFY(!runners.adopt(*larp, RunnerManager::Adoption::InPlace, &error));
        QVERIFY2(error.contains(u"Accept the terms"_s), qPrintable(error));
        QVERIFY(!runners.hasInstall(u"larp"_s));
        runners.acceptTerms((*larp).runnerId, runners.spec((*larp).runnerId)->termsKey());
        QVERIFY2(runners.adopt(*larp, RunnerManager::Adoption::InPlace, &error), qPrintable(error));
        QCOMPARE(adopted.count(), 1);

        const auto status = runners.status(u"larp"_s);
        // a custom version is offered the pin (larp is pinned on Windows only)
        QCOMPARE(status.state, runners.spec(u"larp"_s)->isPinned() ? RunnerManager::State::UpdateAvailable : RunnerManager::State::Installed);
        QCOMPARE(status.installedVersion, QString::fromLatin1(Runners::kCustomVersion));
        QCOMPARE(QDir::cleanPath(status.executable), m_pc.larp + u"/bin/larp.exe"_s);
        QCOMPARE(status.adoptedProgram, m_pc.larp);
        QVERIFY(runners.isRunnable(u"larp"_s));

        const RunnerSpec& spec = *runners.spec(u"larp"_s);
        QCOMPARE(QDir::cleanPath(spec.installDir()), m_pc.larp);
        QCOMPARE(env(spec, u"LARP_DATA_DIR"_s), m_pc.larp + u"/data"_s);
        QCOMPARE(env(spec, u"LARP_CACHE_DIR"_s), m_pc.larp + u"/cache"_s);
        QCOMPARE(env(spec, u"LARP_DLSS_PATH"_s), m_pc.larp + u"/bin/dlss"_s);
        QCOMPARE(QDir::cleanPath(spec.resolvedCacheDir()), m_pc.larp + u"/cache"_s);

        // its first run here empties nothing of the cache it made
        QVERIFY(spec.clearCachesOfOtherVersions().isEmpty());
        QVERIFY(QFileInfo::exists(m_pc.larp + u"/cache/shaders/a.bin"_s));

        // its saves are the runner's own: the save sync reads and writes them where they are
        const auto targets = SaveTransfer::targets(kTitle, settings, {&spec});
        QCOMPARE(QDir::cleanPath(targets.first().root), QDir::cleanPath(m_pc.larp + u"/data/"_s + kProfile));

        // the launcher never moves or rolls back the player's folder
        QVERIFY(!runners.relocate(u"larp"_s, m_temp.filePath(u"elsewhere"_s), RunnerManager::Relocation::Move, &error));
        QVERIFY(!runners.rollback(u"larp"_s, &error));

        QSignalSpy gone(&runners, &RunnerManager::uninstalled);
        QVERIFY2(runners.uninstall(u"larp"_s, &error), qPrintable(error));
        QVERIFY(gone.wait(10000));
        QVERIFY(gone.first().at(1).toBool());
        QVERIFY(!runners.hasInstall(u"larp"_s));
        QVERIFY(!Paths::adoptedRunner(u"larp"_s));
        for (const QString& kept : {u"/bin/larp.exe"_s, u"/options.ini"_s, u"/cache/shaders/a.bin"_s, u"/data/"_s + kProfile})
            QVERIFY2(QFileInfo::exists(m_pc.larp + kept), qPrintable(kept));
        QCOMPARE(QDir::cleanPath(runners.spec(u"larp"_s)->installDir()), QDir::cleanPath(m_pc.runners + u"/larp/app"_s));
    }

    // GIMZZY's install runs with its saves in %APPDATA% and the shader cache it was given.
    void usesGimzzyInPlace()
    {
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        const auto found = RunnerDetect::scan(m_pc.places, specs());
        QString error;
        runners.acceptTerms((*byId(found, u"larp-gimzzy"_s)).runnerId, runners.spec((*byId(found, u"larp-gimzzy"_s)).runnerId)->termsKey());
        QVERIFY2(runners.adopt(*byId(found, u"larp-gimzzy"_s), RunnerManager::Adoption::InPlace, &error), qPrintable(error));
        const RunnerSpec& spec = *runners.spec(u"larp-gimzzy"_s);
        QCOMPARE(QDir::cleanPath(runners.status(spec.id).executable), m_pc.gimzzy + u"/bin/larp.exe"_s);
        QCOMPARE(env(spec, u"LARP_DATA_DIR"_s), m_pc.appData + u"/GimzzyLarp/data"_s);
        QCOMPARE(env(spec, u"LARP_CACHE_DIR"_s), m_pc.gimzzyCache);
        QCOMPARE(env(spec, u"LARP_DLSS_PATH"_s), m_pc.gimzzy + u"/bin/dlss"_s);
        QVERIFY(spec.clearCachesOfOtherVersions().isEmpty());
        QVERIFY(QFileInfo::exists(m_pc.gimzzyCache + u"/pipelines/p.bin"_s));
        const auto targets = SaveTransfer::targets(kTitle, settings, {&spec});
        QCOMPARE(QDir::cleanPath(targets.first().root), QDir::cleanPath(m_pc.appData + u"/GimzzyLarp/data/"_s + kProfile));
    }

    // Copy into XSEmu: the package as the catalog lays it out, its saves and cache beside it; the
    // original stays as it was.
    void copiesAnInstall()
    {
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        const auto found = RunnerDetect::scan(m_pc.places, specs());
        QSignalSpy adopted(&runners, &RunnerManager::adopted);
        QString error;
        runners.acceptTerms((*byId(found, u"larp-gimzzy"_s)).runnerId, runners.spec((*byId(found, u"larp-gimzzy"_s)).runnerId)->termsKey());
        QVERIFY2(runners.adopt(*byId(found, u"larp-gimzzy"_s), RunnerManager::Adoption::Copy, &error), qPrintable(error));
        QCOMPARE(runners.status(u"larp-gimzzy"_s).state, RunnerManager::State::Installing);
        QVERIFY(!runners.busyReason(u"larp-gimzzy"_s).isEmpty());
        QVERIFY(adopted.wait(20000));
        QVERIFY2(adopted.first().at(1).toBool(), qPrintable(adopted.first().at(2).toString()));
        const QString own = m_pc.runners + u"/larp-gimzzy"_s;
        const auto status = runners.status(u"larp-gimzzy"_s);
        QCOMPARE(QDir::cleanPath(status.executable), own + u"/app/Gimzzy-Larp1/bin/larp.exe"_s);
        QVERIFY(status.adoptedProgram.isEmpty());
        QCOMPARE(read(status.executable), QByteArray("gimzzy stand-in"));
        QVERIFY(QFileInfo::exists(own + u"/app/Gimzzy-Larp1/play.cmd"_s));
        QVERIFY(QFileInfo::exists(own + u"/data/"_s + kProfile));
        QCOMPARE(read(own + u"/cache/pipelines/p.bin"_s), QByteArray("pipelines"));
        const RunnerSpec& spec = *runners.spec(u"larp-gimzzy"_s);
        QCOMPARE(env(spec, u"LARP_DATA_DIR"_s), own + u"/data"_s);
        // nothing of the original moved
        QVERIFY(QFileInfo::exists(m_pc.gimzzy + u"/bin/larp.exe"_s));
        QVERIFY(QFileInfo::exists(m_pc.appData + u"/GimzzyLarp/data/"_s + kProfile));
        QVERIFY(QFileInfo::exists(m_pc.gimzzyCache + u"/pipelines/p.bin"_s));
        // a second adoption of an installed runner is refused
        QVERIFY(!runners.adopt(*byId(found, u"larp-gimzzy"_s), RunnerManager::Adoption::InPlace, &error));
    }

    // An earlier XSEmu copy's runner folder copies as it is laid out: its app\ is the program, its data folder
    // the saves.
    void copiesAnEarlierXsemuFolder()
    {
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        const auto found = RunnerDetect::scan(m_pc.places, specs());
        const auto* older = byId(found, u"larp-amd"_s, m_pc.older);
        QVERIFY(older);
        QSignalSpy adopted(&runners, &RunnerManager::adopted);
        QString error;
        runners.acceptTerms((*older).runnerId, runners.spec((*older).runnerId)->termsKey());
        QVERIFY2(runners.adopt(*older, RunnerManager::Adoption::Copy, &error), qPrintable(error));
        QVERIFY(adopted.wait(20000));
        QVERIFY2(adopted.first().at(1).toBool(), qPrintable(adopted.first().at(2).toString()));
        const QString own = m_pc.runners + u"/larp-amd"_s;
        QCOMPARE(QDir::cleanPath(runners.status(u"larp-amd"_s).executable), own + u"/app/bin/larp.exe"_s);
        QCOMPARE(read(own + u"/app/bin/larp.exe"_s), QByteArray("older stand-in"));
        QVERIFY(QFileInfo::exists(own + u"/data/"_s + kProfile));
        QCOMPARE(runners.status(u"larp-amd"_s).installedVersion, u"v2026.12.05-amd-3"_s);
        QVERIFY(QFileInfo::exists(m_pc.older + u"/app/bin/larp.exe"_s));
    }

    // Cancel stops a copy between files and takes away what it made; the original is untouched.
    void cancelStopsACopy()
    {
        const QString big = m_temp.filePath(u"big/larp-amd-fix"_s);
        put(big + u"/bin/larp.exe"_s, "larp-amd stand-in");
        put(big + u"/launcher.cmd"_s, "");
        for (int i = 0; i < 3000; ++i)
            put(big + u"/cache/shaders/"_s + QString::number(i) + u".bin"_s, QByteArray(256, 'x'));
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        const auto found = RunnerDetect::identify(big + u"/bin/larp.exe"_s, m_pc.places, specs());
        QVERIFY(found && found->runnerId == u"larp-amd"_s);
        QSignalSpy adopted(&runners, &RunnerManager::adopted);
        QString error;
        runners.acceptTerms((*found).runnerId, runners.spec((*found).runnerId)->termsKey());
        QVERIFY2(runners.adopt(*found, RunnerManager::Adoption::Copy, &error), qPrintable(error));
        runners.cancel();
        QVERIFY(adopted.wait(20000));
        QVERIFY(!adopted.first().at(1).toBool());
        QVERIFY(adopted.first().at(2).toString().isEmpty()); // stopped by the player: no error to show
        QVERIFY(!runners.hasInstall(u"larp-amd"_s));
        QVERIFY(runners.busyReason(u"larp-amd"_s).isEmpty());
        const QString own = m_pc.runners + u"/larp-amd"_s;
        for (const QString& made : {u"/app"_s, u"/app.part"_s, u"/cache"_s, u"/cache.part"_s})
            QVERIFY2(!QFileInfo::exists(own + made), qPrintable(made));
        QVERIFY(QFileInfo::exists(big + u"/cache/shaders/2999.bin"_s));
        QVERIFY(runners.status(u"larp-amd"_s).error.isEmpty());
    }

    // An install whose layout is not the catalog's cannot run in place, and says so.
    void refusesInPlaceForAnotherLayout()
    {
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        const QString renamed = m_temp.filePath(u"renamed/MyLarp"_s);
        put(renamed + u"/bin/larp.exe"_s, "community stand-in");
        put(renamed + u"/controls.example.ini"_s, "");
        const auto found = RunnerDetect::identify(renamed + u"/bin/larp.exe"_s, m_pc.places, specs());
        QVERIFY(found);
        QCOMPARE(found->runnerId, u"larp-community"_s);
        QVERIFY(found->program.isEmpty());
        QString error;
        runners.acceptTerms((*found).runnerId, runners.spec((*found).runnerId)->termsKey());
        QVERIFY(!runners.adopt(*found, RunnerManager::Adoption::InPlace, &error));
        QVERIFY2(error.contains(u"Copy it into XSEmu"_s), qPrintable(error));
        QVERIFY(!runners.hasInstall(u"larp-community"_s));
    }

    // An install used in place and older than the pin updates to the launcher's own copy and keeps its
    // saves and settings; the shaders the old version translated are emptied as for any version change.
    void updateKeepsTheData()
    {
        const QString asset = m_temp.filePath(u"assets/larp.exe"_s);
        put(asset, "the pinned larp");
        Catalog catalog([&](RunnerSpec& r) {
            if (r.id != u"larp"_s)
                return;
            r.linuxBuild.support = RunnerSpec::LinuxSupport::Supported;
            r.assetName = u"larp.exe"_s;
            r.assetUrl = QUrl::fromLocalFile(asset).toString();
            r.assetSha256 = sha(read(asset));
            r.fileSha256.clear();
            r.executable = u"larp.exe"_s;
        });
        const QString player = m_temp.filePath(u"player-larp"_s);
        put(player + u"/larp.exe"_s, "an older larp");
        put(player + u"/cache/shaders/old.bin"_s, "old translation");
        put(player + u"/cache/dstorage/keep.bin"_s, "kept");
        QVERIFY(save(player + u"/data"_s, slot(u"slot_1"_s, "progress")));
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        RunnerManager runners;
        runners.setSettings(&settings);
        const auto found = RunnerDetect::identify(player + u"/larp.exe"_s, m_pc.places, specs());
        QVERIFY(found && !found->pinned);
        QString error;
        runners.acceptTerms((*found).runnerId, runners.spec((*found).runnerId)->termsKey());
        QVERIFY2(runners.adopt(*found, RunnerManager::Adoption::InPlace, &error), qPrintable(error));
        QCOMPARE(runners.status(u"larp"_s).updateVersion, runners.spec(u"larp"_s)->pinnedVersion());

        QSignalSpy done(&runners, &RunnerManager::installFinished);
        QVERIFY2(runners.install(u"larp"_s, &error), qPrintable(error));
        QVERIFY(done.wait(30000));
        QVERIFY2(done.first().at(1).toBool(), qPrintable(done.first().at(2).toString()));
        const auto status = runners.status(u"larp"_s);
        QCOMPARE(status.state, RunnerManager::State::Installed);
        QCOMPARE(QDir::cleanPath(status.executable), m_pc.runners + u"/larp/app/larp.exe"_s);
        QVERIFY(status.adoptedProgram.isEmpty());
        QCOMPARE(status.adoptedHome, QDir::cleanPath(player));
        QCOMPARE(read(player + u"/larp.exe"_s), QByteArray("an older larp")); // never written to
        const RunnerSpec& spec = *runners.spec(u"larp"_s);
        QCOMPARE(env(spec, u"LARP_DATA_DIR"_s), QDir::cleanPath(player + u"/data"_s));
        QVERIFY(spec.clearCachesOfOtherVersions().isEmpty());
        QVERIFY(!QFileInfo::exists(player + u"/cache/shaders/old.bin"_s));
        QVERIFY(QFileInfo::exists(player + u"/cache/dstorage/keep.bin"_s));
        QVERIFY(QFileInfo::exists(player + u"/data/"_s + kProfile));

        QSignalSpy gone(&runners, &RunnerManager::uninstalled);
        QVERIFY(runners.uninstall(u"larp"_s, &error));
        QVERIFY(gone.wait(10000));
        QVERIFY(QFileInfo::exists(player + u"/data/"_s + kProfile));
    }

    // The saves of found installs are sources of the save sync: at Play the newest copy is converted
    // into the runner's folder, what it replaces is backed up, and the found folder is never written.
    void foundSavesReachTheSync()
    {
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        const auto found = RunnerDetect::scan(m_pc.places, specs());
        QMap<QString, QString> homes;
        for (const auto& home : found.saves)
            homes.insert(home.label, home.data);
        settings.addFoundSaves(homes);
        settings.addFoundSaves(homes); // a second scan adds nothing
        QCOMPARE(settings.foundSaves().size(), 10);

        const RunnerSpec* community = Runners::find(u"larp-community"_s);
        const auto target = SaveTransfer::targets(kTitle, settings, {community}).first();
        QVERIFY(save(QDir(Paths::runnerDir(community->id)).filePath(u"data"_s), slot(u"slot_1"_s, "older in the runner")));
        const QList<SaveTransfer::Target> sources = SaveTransfer::retiredTargets(kTitle, settings, specs());
        QStringList names;
        for (const auto& s : sources)
            names << SaveTransfer::retiredName(s.runner);
        QVERIFY2(names.join(u'|').contains(u"GimzzyLarp"_s), qPrintable(names.join(u'|')));

        // the found copy is the newer one
        for (const auto& s : sources) {
            if (s.root.contains(u"GimzzyLarp"_s))
                stamp(s.root, QDateTime::currentDateTimeUtc().addSecs(3600));
        }
        // the two copies differ and were never synced: the newer one wins when the player says so (the
        // dialog at Play), and the slot it replaces is backed up
        const auto plan = SaveSync::plan(kTitle, target, sources, m_launcherData);
        QVERIFY(plan.hasConflicts());
        // every found folder offers what it has: GIMZZY's slot_1 against the runner's own, the lineage's
        // slot_2, the earlier XSEmu folder's slot_3, Clancy's slot_4 and slot_5, VODKA's slot_6 and slot_7
        // and jaxe's slot_8 and slot_9
        QCOMPARE(plan.steps.size(), 9);
        for (const auto& step : plan.steps) {
            if (step.container == u"slot_1"_s) {
                QCOMPARE(step.kind, SaveSync::Step::Kind::Conflict);
                QVERIFY2(SaveTransfer::retiredName(step.source.runner).contains(u"GimzzyLarp"_s), qPrintable(step.source.runner));
            } else {
                QCOMPARE(step.kind, SaveSync::Step::Kind::Copy);
            }
        }
        const auto result = SaveSync::apply(plan, SaveSync::Resolve::Newest, m_launcherData);
        QVERIFY2(result.errors.isEmpty(), qPrintable(result.errors.join(u'\n')));
        QCOMPARE(result.copied.size(), 9);
        QCOMPARE(std::count_if(result.copied.cbegin(), result.copied.cend(), [](const SaveSync::Outcome& o) { return o.replaced; }), 1);
        QString error;
        const auto now = SaveStore::read(target.root, SaveStore::Format::Victory, u"slot_1"_s, &error);
        QVERIFY2(now, qPrintable(error));
        QCOMPARE(now->blobs.value(u"Save Game Data"_s), QByteArray("gimzzy"));
        // the slot it replaced is in a backup
        QCOMPARE(SaveTransfer::backups(target, m_launcherData).size(), 1);
        // and the found copy is as it was
        const auto kept = SaveStore::read(QDir(m_pc.appData).filePath(u"GimzzyLarp/data/"_s + kProfile), SaveStore::Format::Victory, u"slot_1"_s, &error);
        QVERIFY(kept && kept->blobs.value(u"Save Game Data"_s) == QByteArray("gimzzy"));
    }

    // A runner the catalog no longer lists leaves its folder in the Runners folder: its saves are a source.
    void removedRunnersAreSources()
    {
        AppSettings settings(m_temp.filePath(u"settings.ini"_s));
        const QString left = m_pc.runners + u"/victory-nvidia"_s;
        put(left + u"/runner.json"_s, R"({"id": "victory-nvidia", "version": "v2026.11.29.04", "executable": "victory.exe"})");
        QVERIFY(save(left + u"/data"_s, slot(u"slot_9"_s, "removed")));
        const auto sources = SaveTransfer::retiredTargets(kTitle, settings, specs());
        const auto it = std::find_if(sources.cbegin(), sources.cend(), [](const SaveTransfer::Target& t) { return t.runner == u"removed:victory-nvidia"_s; });
        QVERIFY(it != sources.cend());
        QCOMPARE(QDir::cleanPath(it->root), QDir::cleanPath(left + u"/data/"_s + kProfile));
        QCOMPARE(SaveTransfer::retiredName(it->runner), u"victory-nvidia (removed)"_s);
        // a curated runner's own folder is not one
        QVERIFY(std::none_of(sources.cbegin(), sources.cend(), [](const SaveTransfer::Target& t) { return t.runner == u"removed:larp"_s; }));
    }
};

QTEST_MAIN(TestRunnerDetect)
#include "tst_runnerdetect.moc"
