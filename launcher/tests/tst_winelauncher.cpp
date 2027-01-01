// WineLauncher and the Linux process tree (docs/launcher-linux.md): finding umu-run, Proton and Wine,
// the Proton pick, the prefix's setup script run end to end against fake-wine-tool standing in for
// umu-run, proton, wine and winetricks, and a run's whole tree tracked and killed, a detached daemon
// (the way wineserver leaves) included. Linux only.
#include "core/Paths.h"
#include "core/ProcessTree.h"
#include "core/Runner.h"
#include "core/WineLauncher.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <csignal>
#include <unistd.h>

using namespace WineLauncher;

namespace {

void touch(const QString& path, const QByteArray& content = {})
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(content);
}

// A Proton folder named name under dir: its proton script is the fake, and files/bin/wine beside it.
QString makeProton(const QString& dir, const QString& name)
{
    const QString folder = QDir(dir).filePath(name);
    QDir().mkpath(folder + QStringLiteral("/files/bin"));
    QFile::link(QStringLiteral(XSEMU_FAKE_WINE_TOOL), folder + QStringLiteral("/proton"));
    QFile::link(QStringLiteral(XSEMU_FAKE_WINE_TOOL), folder + QStringLiteral("/files/bin/wine"));
    return folder;
}

QString sha256(const QByteArray& bytes) { return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()); }

bool alive(qint64 pid)
{
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly))
        return false;
    // a process on its way out reads as an empty stat
    const QByteArray line = stat.readAll();
    const QByteArray state = line.mid(line.lastIndexOf(')') + 2, 1);
    return !state.isEmpty() && state != "Z" && state != "X";
}

}

class TestWineLauncher : public QObject {
    Q_OBJECT

    QTemporaryDir m_tmp;
    QString m_bin;
    QString m_log;

    QProcessEnvironment environment(const QString& home, bool umu = true, bool wine = true) const
    {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        // what a developer's shell may export would change what wrap passes on
        for (const QString& name : env.keys()) {
            if (name.startsWith(QLatin1String("PROTON")) || name.startsWith(QLatin1String("WINE")) || name.startsWith(QLatin1String("STEAM_"))
                || name.startsWith(QLatin1String("PRESSURE_VESSEL")) || name.startsWith(QLatin1String("VKD3D")) || name.startsWith(QLatin1String("DXVK"))
                || name == QLatin1String("AMD_VULKAN_ICD") || name == QLatin1String("GAMEID"))
                env.remove(name);
        }
        const QString bin = QDir(home).filePath(QStringLiteral("bin"));
        QDir().mkpath(bin);
        if (umu)
            QFile::link(QStringLiteral(XSEMU_FAKE_WINE_TOOL), bin + QStringLiteral("/umu-run"));
        if (wine)
            QFile::link(QStringLiteral(XSEMU_FAKE_WINE_TOOL), bin + QStringLiteral("/wine"));
        QFile::link(QStringLiteral(XSEMU_FAKE_WINE_TOOL), bin + QStringLiteral("/winetricks"));
        // the real shell tools the script uses, and nothing else from the system
        for (const char* tool : {"sh", "cat", "mkdir", "printf", "cut", "cp", "mv", "rm", "mktemp", "dirname", "curl", "sha256sum"}) {
            const QString real = QStandardPaths::findExecutable(QLatin1String(tool));
            if (!real.isEmpty())
                QFile::link(real, bin + QLatin1Char('/') + QLatin1String(tool));
        }
        env.insert(QStringLiteral("HOME"), home);
        env.remove(QStringLiteral("XDG_DATA_HOME"));
        env.insert(QStringLiteral("PATH"), bin);
        env.insert(QStringLiteral("XSEMU_SYSTEM_COMPAT_TOOLS"), QDir(home).filePath(QStringLiteral("system-tools")));
        env.insert(QStringLiteral("FAKE_WINE_LOG"), m_log);
        return env;
    }

    QStringList logLines() const
    {
        QFile f(m_log);
        if (!f.open(QIODevice::ReadOnly))
            return {};
        return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    }

    // Runs a wrapped command to its end; its output, and its exit code in *code.
    static QString runToEnd(const Wrapped& w, int* code)
    {
        QProcess p;
        p.setProcessEnvironment(w.environment);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(w.program, w.arguments);
        p.waitForFinished(30000);
        *code = p.exitCode();
        return QString::fromUtf8(p.readAll());
    }

    RunnerSpec larpLike() const
    {
        RunnerSpec spec;
        spec.id = QStringLiteral("fixture-wine");
        spec.name = QStringLiteral("Fixture runner");
        spec.linuxBuild.winetricks = {QStringLiteral("d3dcompiler_47")};
        spec.linuxBuild.environment = {{QStringLiteral("VKD3D_CONFIG"), QStringLiteral("pipeline_library_app_cache")}};
        spec.linuxBuild.nvidiaEnvironment = {{QStringLiteral("PROTON_FORCE_NVAPI"), QStringLiteral("1")},
                                             {QStringLiteral("__GL_SHADER_DISK_CACHE_PATH"), QStringLiteral("{runnerDir}/cache/gl")}};
        spec.linuxBuild.amdEnvironment = {{QStringLiteral("AMD_VULKAN_ICD"), QStringLiteral("RADV")}};
        return spec;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_tmp.isValid());
        m_log = m_tmp.filePath(QStringLiteral("wine.log"));
    }

    void init() { QFile::remove(m_log); }

    void libraryFoldersAreRead()
    {
        const QString vdf = QStringLiteral("\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"/home/p/.local/share/Steam\"\n\t\t\"label\"\t\t\"\"\n\t}\n"
                                           "\t\"1\"\n\t{\n\t\t\"path\"\t\t\"/mnt/games/a\\\\b \\\"c\\\"\"\n\t}\n}\n");
        QCOMPARE(libraryFolders(vdf), (QStringList{QStringLiteral("/home/p/.local/share/Steam"), QStringLiteral("/mnt/games/a\\b \"c\"")}));
    }

    void protonsAreFoundAndPickedByGpu()
    {
        QTemporaryDir home;
        const QString steam = home.filePath(QStringLiteral(".local/share/Steam"));
        makeProton(steam + QStringLiteral("/compatibilitytools.d"), QStringLiteral("GE-Proton11-3"));
        makeProton(steam + QStringLiteral("/compatibilitytools.d"), QStringLiteral("GE-Proton11-17"));
        makeProton(steam + QStringLiteral("/steamapps/common"), QStringLiteral("Proton - Experimental"));
        const QString library = home.filePath(QStringLiteral("library"));
        makeProton(library + QStringLiteral("/steamapps/common"), QStringLiteral("Proton 9.0 (Beta)"));
        touch(steam + QStringLiteral("/steamapps/libraryfolders.vdf"), QStringLiteral("\"0\" { \"path\" \"%1\" }").arg(library).toUtf8());
        QDir().mkpath(home.filePath(QStringLiteral(".steam")));
        QFile::link(steam, home.filePath(QStringLiteral(".steam/root"))); // the same install twice: found once
        makeProton(home.filePath(QStringLiteral("system-tools")), QStringLiteral("proton-cachyos-11.0"));
        QDir().mkpath(home.filePath(QStringLiteral("compatibilitytools.d")));

        const QProcessEnvironment env = environment(home.path());
        QCOMPARE(steamRoots(env), QStringList{QFileInfo(steam).canonicalFilePath()});
        QStringList names;
        for (const ProtonBuild& b : findProtons(env))
            names << b.name;
        QCOMPARE(names, (QStringList{QStringLiteral("GE-Proton11-17"), QStringLiteral("GE-Proton11-3"), QStringLiteral("Proton - Experimental"),
                                     QStringLiteral("Proton 9.0 (Beta)"), QStringLiteral("proton-cachyos-11.0")}));

        QVERIFY(!autoPickable(QStringLiteral("GE-Proton11-3")));
        QVERIFY(!autoPickable(QStringLiteral("GE-Proton10-29")));
        QVERIFY(autoPickable(QStringLiteral("GE-Proton11-16")));
        QVERIFY(autoPickable(QStringLiteral("Proton 9.0 (Beta)")));
        const QList<ProtonBuild> protons = findProtons(env);
        QCOMPARE(pickProton(protons, Runners::kVendorNvidia).name, QStringLiteral("Proton - Experimental"));
        QCOMPARE(pickProton(protons, Runners::kVendorAmd).name, QStringLiteral("proton-cachyos-11.0"));
        QCOMPARE(pickProton(protons, Runners::kVendorIntel).name, QStringLiteral("GE-Proton11-17"));
        QList<ProtonBuild> old{{QStringLiteral("GE-Proton11-3"), QStringLiteral("/x")}, {QStringLiteral("Proton - Experimental"), QStringLiteral("/y")}};
        QCOMPARE(pickProton(old, Runners::kVendorAmd).name, QStringLiteral("Proton - Experimental")); // never the old GE build
        QVERIFY(pickProton({{QStringLiteral("GE-Proton11-3"), QStringLiteral("/x")}}, 0).path.isEmpty());
    }

    void theToolIsChosen()
    {
        QTemporaryDir home;
        const QString proton = makeProton(home.filePath(QStringLiteral(".local/share/Steam/steamapps/common")), QStringLiteral("Proton - Experimental"));
        Found found = discover(environment(home.path()));
        QVERIFY(!found.umuRun.isEmpty());
        QVERIFY(!found.wine.isEmpty());

        Choice c = choose(found, {}, Runners::kVendorNvidia);
        QCOMPARE(c.tool, Tool::Umu);
        QCOMPARE(c.proton, QFileInfo(proton).canonicalFilePath());
        QVERIFY2(c.why.contains(QStringLiteral("umu-run with Proton - Experimental")), qPrintable(c.why));

        found.umuRun.clear();
        c = choose(found, {}, Runners::kVendorNvidia);
        QCOMPARE(c.tool, Tool::Proton);
        QCOMPARE(QFileInfo(c.program).fileName(), QStringLiteral("proton"));

        found.protons.clear();
        c = choose(found, {}, 0);
        QCOMPARE(c.tool, Tool::Wine);

        found.wine.clear();
        c = choose(found, {}, 0);
        QVERIFY(c.problem.contains(QStringLiteral("umu-launcher")));

        // a choice made in Settings is kept, and says why it cannot run
        found = discover(environment(home.path()));
        c = choose(found, Prefs{Tool::Wine, {}, {}, {}}, Runners::kVendorNvidia);
        QCOMPARE(c.tool, Tool::Wine);
        c = choose(found, Prefs{Tool::Umu, home.filePath(QStringLiteral("nowhere/umu-run")), {}, {}}, 0);
        QVERIFY2(c.problem.contains(QStringLiteral("umu-run was not found at")), qPrintable(c.problem));
        c = choose(found, Prefs{Tool::Auto, {}, home.path(), {}}, 0);
        QVERIFY2(c.problem.contains(QStringLiteral("has no proton script")), qPrintable(c.problem));
        // a Proton folder chosen before and gone since does not stop Wine once Wine is the choice
        c = choose(found, Prefs{Tool::Wine, {}, home.filePath(QStringLiteral("gone")), {}}, 0);
        QVERIFY2(c.problem.isEmpty(), qPrintable(c.problem));
        QCOMPARE(c.tool, Tool::Wine);
        QVERIFY(c.proton.isEmpty());
        found.protons.clear();
        c = choose(found, {}, 0);
        QCOMPARE(c.tool, Tool::Umu);
        QVERIFY(c.proton.isEmpty());
        QVERIFY(c.why.contains(QStringLiteral("fetches itself")));

        QCOMPARE(toolFromKey(toolKey(Tool::Proton)), Tool::Proton);
        QCOMPARE(toolFromKey(QStringLiteral("nonsense")), Tool::Auto);
    }

    void windowsProgramsAreToldApart()
    {
        QTemporaryDir dir;
        touch(dir.filePath(QStringLiteral("runner.exe")), QByteArray("MZ\x90\0"));
        touch(dir.filePath(QStringLiteral("stand-in.exe")), QByteArray("\x7f" "ELF"));
        QVERIFY(isWindowsProgram(dir.filePath(QStringLiteral("runner.exe"))));
        QVERIFY(!isWindowsProgram(dir.filePath(QStringLiteral("stand-in.exe"))));
        QVERIFY(!isWindowsProgram(dir.filePath(QStringLiteral("missing.exe"))));
    }

    // The first run sets the prefix up (create, winetricks, a file replaced), stamps it, then runs the
    // program through umu-run; the second only runs it.
    void umuRunSetsThePrefixUpOnceThenRuns()
    {
        QTemporaryDir home;
        const QString proton = makeProton(home.filePath(QStringLiteral(".local/share/Steam/steamapps/common")), QStringLiteral("Proton - Experimental"));
        const QProcessEnvironment env = environment(home.path());
        const Found found = discover(env);
        if (found.curl.isEmpty() || found.sha256sum.isEmpty())
            QSKIP("curl and sha256sum are needed for the prefix file step");
        const Choice choice = choose(found, {}, Runners::kVendorNvidia);
        RunnerSpec spec = larpLike();
        const QByteArray old("old compiler"), fresh("new compiler");
        touch(home.filePath(QStringLiteral("download/compiler.dll")), fresh);
        spec.linuxBuild.prefixFiles = {{QUrl::fromLocalFile(home.filePath(QStringLiteral("download/compiler.dll"))).toString(), sha256(fresh), {},
                                        QStringLiteral("windows/system32/d3dcompiler_47.dll"), {sha256(old)}}};
        const QString prefix = home.filePath(QStringLiteral("prefixes/fixture-wine"));
        QVERIFY(!prefixReady(spec, prefix, choice.tool));
        QVERIFY(missingSetupTools(spec, prefix, choice, found).isEmpty());
        // the file the prefix's own setup left, which the pinned one replaces
        touch(driveC(prefix) + QStringLiteral("/windows/system32/d3dcompiler_47.dll"), old);

        const QString exe = home.filePath(QStringLiteral("runner/bin/runner.exe"));
        touch(exe, "MZ");
        const QList<QPair<QString, QString>> tokens{{QStringLiteral("runnerDir"), home.filePath(QStringLiteral("runner"))}};
        QProcessEnvironment runEnv = env;
        runEnv.insert(QStringLiteral("FAKE_WINE_EXIT_MS"), QStringLiteral("10"));
        runEnv.insert(QStringLiteral("FAKE_WINE_EXIT"), QStringLiteral("7"));
        const Wrapped w = wrap(choice, spec, prefix, exe, {QStringLiteral("run"), QStringLiteral("/games/a b/game.exe")}, runEnv, Runners::kVendorNvidia,
                               {QStringLiteral("/mnt/games/x"), home.filePath(QStringLiteral("inside"))}, tokens, found);
        QCOMPARE(w.program, QStringLiteral("/bin/sh"));
        QCOMPARE(w.environment.value(QStringLiteral("WINEPREFIX")), prefix);
        QCOMPARE(w.environment.value(QStringLiteral("GAMEID")), QStringLiteral("umu-default"));
        QCOMPARE(w.environment.value(QStringLiteral("PROTONPATH")), QFileInfo(proton).canonicalFilePath());
        QCOMPARE(w.environment.value(QStringLiteral("PRESSURE_VESSEL_FILESYSTEMS_RW")), QStringLiteral("/mnt/games/x"));
        QCOMPARE(w.environment.value(QStringLiteral("PROTON_FORCE_NVAPI")), QStringLiteral("1"));
        QVERIFY(!w.environment.contains(QStringLiteral("AMD_VULKAN_ICD")));
        QCOMPARE(w.environment.value(QStringLiteral("__GL_SHADER_DISK_CACHE_PATH")), home.filePath(QStringLiteral("runner/cache/gl")));
        QVERIFY(QFileInfo(home.filePath(QStringLiteral("runner/cache/gl"))).isDir());

        int code = -1;
        QString out = runToEnd(w, &code);
        QCOMPARE(code, 7);
        QVERIFY2(out.contains(QStringLiteral("Setting up the Wine prefix for Fixture runner")), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral(" run /games/a b/game.exe")), qPrintable(out));
        QVERIFY(QFileInfo::exists(prefix + QStringLiteral("/pfx/system.reg")));
        QVERIFY(QFileInfo::exists(driveC(prefix) + QStringLiteral("/windows/system32/d3dcompiler_47.verb")));
        QFile dll(driveC(prefix) + QStringLiteral("/windows/system32/d3dcompiler_47.dll"));
        QVERIFY(dll.open(QIODevice::ReadOnly));
        QCOMPARE(dll.readAll(), fresh);
        QVERIFY(QFileInfo::exists(dll.fileName() + QStringLiteral(".xsemu-replaced")));
        QVERIFY(prefixReady(spec, prefix, choice.tool));
        QVERIFY(!prefixReady(spec, prefix, Tool::Proton)); // another tool sets it up again
        const QStringList calls = logLines();
        QCOMPARE(calls.size(), 3);
        QVERIFY2(calls.at(0).startsWith(QStringLiteral("umu-run\tcmd\t/c\texit\t0\t")), qPrintable(calls.at(0)));
        QVERIFY2(calls.at(1).startsWith(QStringLiteral("winetricks\t-q\td3dcompiler_47\t")), qPrintable(calls.at(1)));
        QVERIFY2(calls.at(1).contains(QStringLiteral("\tWINE=") + QFileInfo(proton).canonicalFilePath() + QStringLiteral("/files/bin/wine")), qPrintable(calls.at(1)));
        QVERIFY2(calls.at(2).startsWith(QStringLiteral("umu-run\t") + exe + QStringLiteral("\trun\t/games/a b/game.exe\t")), qPrintable(calls.at(2)));

        QFile::remove(m_log);
        out = runToEnd(w, &code);
        QCOMPARE(code, 7);
        QVERIFY2(!out.contains(QStringLiteral("Setting up")), qPrintable(out));
        QCOMPARE(logLines().size(), 1);
    }

    void aFailedSetupStepEndsTheRunWithAnError()
    {
        QTemporaryDir home;
        QProcessEnvironment env = environment(home.path());
        const Found found = discover(env);
        const Choice choice = choose(found, {}, 0); // umu-run with no Proton: winetricks goes through umu-run
        QVERIFY(choice.proton.isEmpty());
        const RunnerSpec spec = larpLike();
        const QString prefix = home.filePath(QStringLiteral("prefix"));
        env.insert(QStringLiteral("FAKE_WINE_FAIL"), QStringLiteral("winetricks"));
        int code = -1;
        const QString out = runToEnd(wrap(choice, spec, prefix, home.filePath(QStringLiteral("r.exe")), {}, env, 0, {}, {}, found), &code);
        QCOMPARE(code, 1);
        QVERIFY2(out.contains(QStringLiteral("Error: winetricks d3dcompiler_47 failed")), qPrintable(out));
        QVERIFY(!prefixReady(spec, prefix, choice.tool));
        QVERIFY2(logLines().value(1).startsWith(QStringLiteral("umu-run\twinetricks\t-q\td3dcompiler_47")), qPrintable(logLines().join(QLatin1Char('|'))));
    }

    void protonAndWineRunTheirWay()
    {
        QTemporaryDir home;
        makeProton(home.filePath(QStringLiteral(".local/share/Steam/steamapps/common")), QStringLiteral("Proton - Experimental"));
        QProcessEnvironment env = environment(home.path(), false);
        env.insert(QStringLiteral("FAKE_WINE_EXIT_MS"), QStringLiteral("10"));
        env.insert(QStringLiteral("WINEPREFIX"), QStringLiteral("/somewhere/else"));
        const Found found = discover(env);
        RunnerSpec spec = larpLike();
        spec.linuxBuild.winetricks.clear();
        const QString exe = home.filePath(QStringLiteral("r.exe"));

        Choice choice = choose(found, {}, 0);
        QCOMPARE(choice.tool, Tool::Proton);
        const QString prefix = home.filePath(QStringLiteral("prefix-proton"));
        Wrapped w = wrap(choice, spec, prefix, exe, {QStringLiteral("a")}, env, 0, {}, {}, found);
        QVERIFY(!w.environment.contains(QStringLiteral("WINEPREFIX")));
        QCOMPARE(w.environment.value(QStringLiteral("STEAM_COMPAT_DATA_PATH")), prefix);
        QVERIFY(!w.environment.contains(QStringLiteral("PRESSURE_VESSEL_FILESYSTEMS_RW")));
        int code = -1;
        runToEnd(w, &code);
        QCOMPARE(code, 0);
        QVERIFY(QFileInfo::exists(prefix + QStringLiteral("/pfx/system.reg")));
        QVERIFY2(logLines().value(1).startsWith(QStringLiteral("proton\trun\t") + exe + QStringLiteral("\ta\t")), qPrintable(logLines().join(QLatin1Char('|'))));

        QFile::remove(m_log);
        choice = choose(found, Prefs{Tool::Wine, {}, {}, {}}, 0);
        const QString winePrefix = home.filePath(QStringLiteral("prefix-wine"));
        w = wrap(choice, spec, winePrefix, exe, {}, env, 0, {}, {}, found);
        QCOMPARE(w.environment.value(QStringLiteral("WINEPREFIX")), winePrefix + QStringLiteral("/pfx"));
        runToEnd(w, &code);
        QCOMPARE(code, 0);
        QVERIFY(QFileInfo::exists(winePrefix + QStringLiteral("/pfx/system.reg")));
        QVERIFY2(logLines().value(1).startsWith(QStringLiteral("wine\t") + exe), qPrintable(logLines().join(QLatin1Char('|'))));
    }

    void missingSetupToolsAreNamed()
    {
        QTemporaryDir home;
        makeProton(home.filePath(QStringLiteral(".local/share/Steam/steamapps/common")), QStringLiteral("Proton - Experimental"));
        Found found = discover(environment(home.path()));
        const Choice choice = choose(found, {}, 0);
        RunnerSpec spec = larpLike();
        spec.linuxBuild.prefixFiles = {{QStringLiteral("https://example.invalid/a.cab"), QString(64, QLatin1Char('a')), QStringLiteral("member"),
                                        QStringLiteral("windows/system32/a.dll"), {}}};
        found.winetricks.clear();
        found.cabextract.clear();
        found.curl = QStringLiteral("/fixture/curl");
        found.sha256sum = QStringLiteral("/fixture/sha256sum");
        QCOMPARE(missingSetupTools(spec, home.filePath(QStringLiteral("p")), choice, found), (QStringList{QStringLiteral("winetricks"), QStringLiteral("cabextract")}));
    }

    // A CNF started outside the launcher (its own launch.sh, or by hand) counts as another runner playing,
    // so nothing writes into the saves it shares with the launcher's CNF while it runs.
    void aStandaloneCnfIsAnotherRunnerPlaying()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString program = dir.filePath(QStringLiteral("cnf.exe"));
        QVERIFY(QFile::link(QStringLiteral("/bin/sleep"), program));
        QProcess cnf;
        cnf.start(program, {QStringLiteral("30")});
        QVERIFY(cnf.waitForStarted());
        const QString entry = QStringLiteral("cnf.exe %1").arg(cnf.processId());
        QTRY_VERIFY_WITH_TIMEOUT(runningEmulatorProcesses(-1, true).contains(entry), 5000);
        QVERIFY(!runningEmulatorProcesses(-1, false).contains(entry));
        cnf.kill();
        cnf.waitForFinished();
    }

    void treeMembersFollowParentsAndTheTag()
    {
        const QList<ProcessTree::Entry> all{{10, 1, false}, {11, 10, false}, {12, 11, false}, {20, 1, true}, {21, 20, false}, {30, 1, false}, {31, 30, false}};
        QList<qint64> members = ProcessTree::treeMembers(all, 10);
        std::sort(members.begin(), members.end());
        QCOMPARE(members, (QList<qint64>{10, 11, 12, 20, 21}));
    }

    // A run's daemon that left its session and lost its parent (wineserver) is still in the tree, and
    // killing the tree ends it.
    void theTreeHoldsADetachedDaemonAndKillsIt()
    {
        ProcessTree p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("FAKE_WINE_DAEMON"), QStringLiteral("1"));
        p.setProcessEnvironment(env);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.startTree(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("exec \"$0\" game.exe"), QStringLiteral(XSEMU_FAKE_WINE_TOOL)});
        QVERIFY(p.waitForStarted());
        QString out;
        QTRY_VERIFY_WITH_TIMEOUT((out += QString::fromUtf8(p.readAll())).contains(QStringLiteral("fake run")), 10000);
        const qint64 daemon = out.section(QStringLiteral("daemon "), 1).section(QLatin1Char('\n'), 0, 0).toLongLong();
        QVERIFY2(daemon > 0, qPrintable(out));
        QVERIFY(alive(daemon));
        QVERIFY(::getsid(pid_t(daemon)) != ::getsid(pid_t(p.processId())));
        QVERIFY(p.pids().contains(daemon));
        QVERIFY(p.pids().contains(p.processId()));
        p.killTree();
        QVERIFY(p.waitForFinished(5000));
        QTRY_VERIFY_WITH_TIMEOUT(!alive(daemon), 5000);
    }

    // A Windows program under Wine gets its paths on Z:, with backslashes, and the folders its *_DIR
    // variables name are made where the host keeps them.
    void hostPathsReachTheRunnerOnZ()
    {
        QCOMPARE(windowsPath(QStringLiteral("/home/p/Games/x")), QStringLiteral("Z:\\home\\p\\Games\\x"));
        QCOMPARE(windowsPath(QStringLiteral("/home/p/Games/x/../y/")), QStringLiteral("Z:\\home\\p\\Games\\y"));
        QCOMPARE(windowsPath(QString()), QString());
        QCOMPARE(windowsValue(QStringLiteral("Z:\\r/cache")), QStringLiteral("Z:\\r\\cache"));
        QCOMPARE(windowsValue(QStringLiteral("a/b")), QStringLiteral("a/b"));

        QTemporaryDir temp;
        const QString runnerDir = temp.filePath(QStringLiteral("runners/fixture"));
        const QString gameDir = temp.filePath(QStringLiteral("Games/Contoso"));
        RunnerSpec spec;
        spec.id = QStringLiteral("fixture");
        spec.environment = {{QStringLiteral("FIXTURE_CACHE_DIR"), QStringLiteral("{runnerDir}/cache")},
                            {QStringLiteral("FIXTURE_BINDINGS"), QStringLiteral("{installDir}\\bindings.ini")},
                            {QStringLiteral("FIXTURE_MODE"), QStringLiteral("fast/smooth")}};
        spec.launchArgs = {QStringLiteral("--game"), QStringLiteral("{gameDir}"), QStringLiteral("--title"), QStringLiteral("{titleId}")};
        const QList<QPair<QString, QString>> tokens{{QStringLiteral("gameDir"), gameDir},
                                                    {QStringLiteral("runnerDir"), runnerDir},
                                                    {QStringLiteral("installDir"), runnerDir + QStringLiteral("/app")},
                                                    {QStringLiteral("titleId"), QStringLiteral("1A2B3C4D")}};
        const RunnerCall call = windowsCall(spec, tokens, {}, {});
        QCOMPARE(call.environment.value(QStringLiteral("FIXTURE_CACHE_DIR")), windowsPath(runnerDir) + QStringLiteral("\\cache"));
        QCOMPARE(call.environment.value(QStringLiteral("FIXTURE_BINDINGS")), windowsPath(runnerDir) + QStringLiteral("\\app\\bindings.ini"));
        QCOMPARE(call.environment.value(QStringLiteral("FIXTURE_MODE")), QStringLiteral("fast/smooth"));
        QVERIFY(QFileInfo(runnerDir + QStringLiteral("/cache")).isDir());
        QVERIFY(!QFileInfo(QStringLiteral("Z:")).exists());
        QCOMPARE(call.arguments, (QStringList{QStringLiteral("--game"), windowsPath(gameDir), QStringLiteral("--title"), QStringLiteral("1A2B3C4D")}));

        // an install used in place whose cache is elsewhere (larp's Linux package: ~/.cache/larp)
        const QString cache = temp.filePath(QStringLiteral("dot-cache/larp"));
        Paths::setAdoptedRunners({{spec.id, Paths::AdoptedRunner{runnerDir + QStringLiteral("/app"), runnerDir, runnerDir, cache}}});
        const RunnerCall adopted = windowsCall(spec, tokens, {}, {});
        Paths::setAdoptedRunners({});
        QCOMPARE(adopted.environment.value(QStringLiteral("FIXTURE_CACHE_DIR")), windowsPath(cache));
        QVERIFY(QFileInfo(cache).isDir());
        QCOMPARE(adopted.environment.value(QStringLiteral("HOME")), qEnvironmentVariable("HOME")); // the launcher's own stay as they are

        const RunnerCall warm = windowsCall(spec, tokens, {QStringLiteral("--warm"), QStringLiteral("{gameDir}/MicrosoftGame.config")}, {}, {});
        QCOMPARE(warm.arguments, (QStringList{QStringLiteral("--warm"), windowsPath(gameDir) + QStringLiteral("\\MicrosoftGame.config")}));
    }

    // Stop during a prefix's first setup: the shell runs its step (a download, winetricks) as a
    // foreground child and dies on SIGTERM without passing it on, so the whole tree is asked to end.
    void terminatingTheTreeEndsTheSetupStepsToo()
    {
        ProcessTree p;
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.startTree(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("sleep 60 & echo step $!; wait")});
        QVERIFY(p.waitForStarted());
        QString out;
        QTRY_VERIFY_WITH_TIMEOUT((out += QString::fromUtf8(p.readAll())).contains(QStringLiteral("step ")), 10000);
        const qint64 step = out.section(QStringLiteral("step "), 1).section(QLatin1Char('\n'), 0, 0).toLongLong();
        QVERIFY2(step > 0, qPrintable(out));
        QTRY_VERIFY_WITH_TIMEOUT(p.pids().contains(step), 5000);
        p.terminateTree();
        QVERIFY(p.waitForFinished(5000));
        QTRY_VERIFY_WITH_TIMEOUT(!alive(step), 5000);
    }

    void aWindowsPathInArgvIsSplit()
    {
        // a stand-in whose argv[0] is a Windows path, the way Wine shows a process
        QProcess p;
        const QString bash = QStandardPaths::findExecutable(QStringLiteral("bash"));
        if (bash.isEmpty())
            QSKIP("bash is needed to start a process under another argv[0]");
        p.setProgram(bash);
        p.setArguments({QStringLiteral("-c"), QStringLiteral("exec -a 'Z:\\games\\xcl.exe' sleep 30")});
        p.start();
        QVERIFY(p.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(runningEmulatorProcesses().join(QLatin1Char(' ')).contains(QStringLiteral("xcl.exe %1").arg(p.processId())), 5000);
        p.kill();
        p.waitForFinished();
    }
};

QTEST_GUILESS_MAIN(TestWineLauncher)
#include "tst_winelauncher.moc"
