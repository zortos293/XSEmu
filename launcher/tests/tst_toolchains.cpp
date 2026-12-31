#include "Toolchains.h"

#include "Runner.h"

#include <QTest>

class TestToolchains : public QObject {
    Q_OBJECT
private slots:
    void everyToolReadySaysNothing();
    void rustMissingIsExplainedButDoesNotBlock();
    void rustWithoutADefaultToolchainSaysWhatToRun();
    void msvcMissingBlocksWhenTheLauncherCannotInstallIt();
    void msvcMissingIsInformativeWhenWingetIsThere();
    void aSdklessCppInstallBlocksAndAsksForTheSdk();
    void cmakeBlocksItsOwnRunners();
    void probeReadsTheThreeRustStates();
    void probeNeedsTheCppToolsAndTheirSdk();
    void buildFailuresAreExplained();
    void runnerRequirementsComeFromItsBuild();
};

namespace {

ToolchainReport reportWith(const QList<ToolCheck>& tools, bool winget = false)
{
    ToolchainReport r;
    r.checked = true;
    r.at = QDateTime::currentDateTimeUtc();
    r.winget = winget;
    r.tools = tools;
    return r;
}

ToolCheck check(const QString& tool, ToolCheck::State state)
{
    ToolCheck c;
    c.tool = tool;
    c.name = tool == QLatin1String("rust") ? QStringLiteral("Rust")
           : tool == QLatin1String("msvc") ? QStringLiteral("the Visual Studio C++ build tools")
           : tool == QLatin1String("git")  ? QStringLiteral("Git")
           : tool == QLatin1String("cmake") ? QStringLiteral("CMake")
                                            : QStringLiteral("Ninja");
    c.state = state;
    return c;
}

QList<RunnerTools> mandatoryVictory()
{
    return {RunnerTools{QStringLiteral("mandy"), QStringLiteral("Mandy"), {QStringLiteral("git"), QStringLiteral("msvc"), QStringLiteral("rust")}},
            RunnerTools{QStringLiteral("victory-nvidia"), QStringLiteral("VIctory"), {QStringLiteral("git"), QStringLiteral("msvc"), QStringLiteral("rust")}}};
}

}

void TestToolchains::everyToolReadySaysNothing()
{
    const ToolchainReport r = reportWith({check(QStringLiteral("rust"), ToolCheck::State::Ready), check(QStringLiteral("msvc"), ToolCheck::State::Ready),
                                          check(QStringLiteral("git"), ToolCheck::State::Ready)});
    const ToolchainNotice n = noticeFor(r, mandatoryVictory());
    QVERIFY2(n.text.isEmpty(), qPrintable(n.text));
    QVERIFY(n.blockedIds.isEmpty());
    QVERIFY(n.actions.isEmpty());
}

void TestToolchains::rustMissingIsExplainedButDoesNotBlock()
{
    // The launcher sets up its own Rust for a build (RunnerInstall::ensureRust), so a PC without Rust
    // can still install these runners; the notice says what will happen instead of claiming it cannot.
    const ToolchainReport r = reportWith({check(QStringLiteral("rust"), ToolCheck::State::Missing), check(QStringLiteral("msvc"), ToolCheck::State::Ready),
                                          check(QStringLiteral("git"), ToolCheck::State::Ready)});
    const ToolchainNotice n = noticeFor(r, mandatoryVictory());
    QVERIFY2(n.text.contains(QStringLiteral("Rust isn't installed")), qPrintable(n.text));
    QVERIFY2(n.text.contains(QStringLiteral("Mandy")), qPrintable(n.text));
    QVERIFY2(n.text.contains(QStringLiteral("VIctory")), qPrintable(n.text));
    QVERIFY2(n.text.contains(QStringLiteral("downloads its own copy")), qPrintable(n.text));
    QVERIFY(n.blockedIds.isEmpty());
}

void TestToolchains::rustWithoutADefaultToolchainSaysWhatToRun()
{
    const ToolchainReport r = reportWith({check(QStringLiteral("rust"), ToolCheck::State::NoDefaultToolchain), check(QStringLiteral("msvc"), ToolCheck::State::Ready),
                                          check(QStringLiteral("git"), ToolCheck::State::Ready)});
    const ToolchainNotice n = noticeFor(r, mandatoryVictory());
    QVERIFY2(n.text.contains(QStringLiteral("rustup default stable")), qPrintable(n.text));
    QVERIFY(n.blockedIds.isEmpty());
}

void TestToolchains::msvcMissingBlocksWhenTheLauncherCannotInstallIt()
{
    const ToolchainReport r = reportWith({check(QStringLiteral("rust"), ToolCheck::State::Ready), check(QStringLiteral("msvc"), ToolCheck::State::Missing),
                                          check(QStringLiteral("git"), ToolCheck::State::Ready)});
    const ToolchainNotice n = noticeFor(r, mandatoryVictory());
    QVERIFY2(n.text.contains(QStringLiteral("can't be built on this PC")), qPrintable(n.text));
    QVERIFY2(n.blockedIds.contains(QStringLiteral("mandy")), qPrintable(n.blockedIds.join(QLatin1Char(','))));
    QVERIFY(n.blockedIds.contains(QStringLiteral("victory-nvidia")));
    QVERIFY2(n.text.contains(QStringLiteral("Check again")), qPrintable(n.text));
    // the page's link list names the page that fixes it
    bool msvcLink = false;
    for (const QString& action : n.actions)
        msvcLink = msvcLink || action.startsWith(QStringLiteral("the Visual Studio C++ build tools|https://visualstudio.microsoft.com"));
    QVERIFY(msvcLink);
}

void TestToolchains::msvcMissingIsInformativeWhenWingetIsThere()
{
    // with winget the launcher installs the build tools on the way to the build, so nothing is blocked
    const ToolchainReport r = reportWith({check(QStringLiteral("rust"), ToolCheck::State::Ready), check(QStringLiteral("msvc"), ToolCheck::State::Missing),
                                          check(QStringLiteral("git"), ToolCheck::State::Ready)},
                                         true);
    const ToolchainNotice n = noticeFor(r, mandatoryVictory());
    QVERIFY2(n.text.contains(QStringLiteral("installs them with winget")), qPrintable(n.text));
    QVERIFY(n.blockedIds.isEmpty());
}

void TestToolchains::aSdklessCppInstallBlocksAndAsksForTheSdk()
{
    // winget cannot fix this one: ensureMsvc installs the whole build tools only when they are absent,
    // so the notice must not promise an automatic repair
    const ToolchainReport r = reportWith({check(QStringLiteral("rust"), ToolCheck::State::Ready),
                                          check(QStringLiteral("msvc"), ToolCheck::State::MissingWindowsSdk), check(QStringLiteral("git"), ToolCheck::State::Ready)},
                                         true);
    const ToolchainNotice n = noticeFor(r, mandatoryVictory());
    QVERIFY2(n.text.contains(QStringLiteral("their Windows SDK isn't")), qPrintable(n.text));
    QVERIFY2(n.text.contains(QStringLiteral("Install the Windows SDK")), qPrintable(n.text));
    QVERIFY2(!n.text.contains(QStringLiteral("winget")), qPrintable(n.text));
    QVERIFY2(!n.text.contains(QStringLiteral("Install the Visual Studio C++ build tools")), qPrintable(n.text));
    QVERIFY(n.blockedIds.contains(QStringLiteral("mandy")));
}

void TestToolchains::cmakeBlocksItsOwnRunners()
{
    // the launcher cannot install CMake, so a runner that builds with it waits for the user
    const QList<RunnerTools> runners = {RunnerTools{QStringLiteral("custom-cmake"), QStringLiteral("My build"), {QStringLiteral("git"), QStringLiteral("cmake")}}};
    const ToolchainReport r = reportWith({check(QStringLiteral("git"), ToolCheck::State::Ready), check(QStringLiteral("cmake"), ToolCheck::State::Missing)}, true);
    const ToolchainNotice n = noticeFor(r, runners);
    QCOMPARE(n.blockedIds, QStringList{QStringLiteral("custom-cmake")});
    QVERIFY2(n.text.contains(QStringLiteral("CMake isn't installed")), qPrintable(n.text));
}

void TestToolchains::probeReadsTheThreeRustStates()
{
    // no launcher copy, no cargo at all
    {
        ProbeMachine m;
        m.run = [](const QString&, const QStringList&) { return ProbeRun{}; };
        const ToolchainReport r = probeToolchains({QStringLiteral("rust")}, m);
        QCOMPARE(r.find(QStringLiteral("rust"))->state, ToolCheck::State::Missing);
        QVERIFY(r.checked);
    }
    // a rustup shim whose toolchain is not set up: what the tester's build died on
    {
        ProbeMachine m;
        m.run = [](const QString& program, const QStringList&) {
            ProbeRun p;
            p.started = true;
            p.exitCode = program == QLatin1String("cargo") ? 1 : 1;
            p.err = QStringLiteral("error: rustup could not choose a version of cargo to run, because one wasn't specified explicitly, and no default is configured.\n"
                                   "help: run 'rustup default stable' to download the latest stable release of Rust and set it as your default toolchain.");
            return p;
        };
        const ToolchainReport r = probeToolchains({QStringLiteral("rust")}, m);
        QCOMPARE(r.find(QStringLiteral("rust"))->state, ToolCheck::State::NoDefaultToolchain);
    }
    // a working Rust, and the launcher's own copy
    {
        ProbeMachine m;
        m.run = [](const QString&, const QStringList&) {
            ProbeRun p;
            p.started = true;
            p.exitCode = 0;
            p.out = QStringLiteral("cargo 1.96.0\n");
            return p;
        };
        QCOMPARE(probeToolchains({QStringLiteral("rust")}, m).find(QStringLiteral("rust"))->state, ToolCheck::State::Ready);
        m.managedRust = true;
        m.run = [](const QString&, const QStringList&) { return ProbeRun{}; };
        QCOMPARE(probeToolchains({QStringLiteral("rust")}, m).find(QStringLiteral("rust"))->state, ToolCheck::State::Ready);
    }
}

void TestToolchains::probeNeedsTheCppToolsAndTheirSdk()
{
    ProbeMachine m;
    m.vswhere = [](const QStringList&) {
        ProbeRun p;
        p.started = true;
        p.exitCode = 0;
        p.out = QStringLiteral("C:/Program Files/Microsoft Visual Studio/2022/BuildTools\n");
        return p;
    };
    m.windowsSdks = [] { return QStringList{QStringLiteral("10.0.26100.0")}; };
    QCOMPARE(probeToolchains({QStringLiteral("msvc")}, m).find(QStringLiteral("msvc"))->state, ToolCheck::State::Ready);
    // the build tools without a Windows SDK cannot link, and that is its own state: the remedy is the
    // SDK component, not the build tools the launcher would install
    m.windowsSdks = [] { return QStringList(); };
    const ToolchainReport sdkless = probeToolchains({QStringLiteral("msvc")}, m);
    const ToolCheck* c = sdkless.find(QStringLiteral("msvc"));
    QCOMPARE(c->state, ToolCheck::State::MissingWindowsSdk);
    QVERIFY2(c->detail.contains(QStringLiteral("Windows SDK")), qPrintable(c->detail));
    // and vswhere missing altogether
    m.vswhere = [](const QStringList&) { return ProbeRun{}; };
    QCOMPARE(probeToolchains({QStringLiteral("msvc")}, m).find(QStringLiteral("msvc"))->state, ToolCheck::State::Missing);
}

void TestToolchains::buildFailuresAreExplained()
{
    QVERIFY(explainBuildFailure(QStringLiteral("error: rustup could not choose a version of cargo to run\nhelp: run 'rustup default stable'"))
                .contains(QStringLiteral("no toolchain")));
    QVERIFY(explainBuildFailure(QStringLiteral("error: linker `link.exe` not found")).contains(QStringLiteral("C++ build tools")));
    QVERIFY(explainBuildFailure(QStringLiteral("LINK : fatal error LNK1181: cannot open input file")).contains(QStringLiteral("C++ build tools")));
    QVERIFY(explainBuildFailure(QStringLiteral("'cargo' is not recognized as an internal or external command")).contains(QStringLiteral("rustup.rs")));
    QVERIFY(explainBuildFailure(QStringLiteral("error[E0308]: mismatched types")).isEmpty());
}

void TestToolchains::runnerRequirementsComeFromItsBuild()
{
    // LITE 4 GB: a cargo build with the pinned toolchains the specs declare
    const RunnerSpec* lite = Runners::find(QStringLiteral("victory-lite"));
    QVERIFY(lite);
    const QStringList tools = lite->requiredTools();
    QVERIFY(tools.contains(QStringLiteral("rust")));
    QVERIFY(tools.contains(QStringLiteral("msvc")));
    QVERIFY(tools.contains(QStringLiteral("git")));
    QVERIFY(!tools.contains(QStringLiteral("cmake")));
    // a runner that builds with CMake and Ninja declares both through its steps
    RunnerSpec custom;
    custom.buildSteps = {{QStringLiteral("cmake"), QStringLiteral("-G"), QStringLiteral("Ninja"), QStringLiteral("..")}};
    QCOMPARE(custom.requiredTools(), (QStringList{QStringLiteral("cmake"), QStringLiteral("ninja")}));
}

QTEST_GUILESS_MAIN(TestToolchains)
#include "tst_toolchains.moc"
