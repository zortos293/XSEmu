// EmulatorController and WarmupController against fake-xsemu: real processes, real pipe, real JSON.
#include "AppSettings.h"
#include "CustomRunner.h"
#include "DevFixtures.h"
#include "EmulatorBuild.h"
#include "EmulatorController.h"
#include "LaunchConfig.h"
#include "Library.h"
#include "ModDeploy.h"
#include "ModLibrary.h"
#include "Paths.h"
#include "ProcessGate.h"
#include "Runner.h"
#include "RunnerCatalog.h"
#include "RunnerManager.h"
#include "TitleConfig.h"
#include "WarmupController.h"

#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>

class TestControllers : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void init();
    void cleanup();
    void warmupFinishesThroughEveryPhase();
    void warmupCancel();
    void warmupFailure();
    void warmupFailureKeepsWhatItBuilt();
    void warmupContinueBuildsOnlyWhatIsLeft();
    void warmupFinishedWithLeftoversIsNotAFailure();
    void warmupResumeSurvivesTheLauncherClosing();
    void warmupRefused();
    void runnerPrecacheRunsEachStep();
    void runnerPrecacheCancelClosesStdin();
    void victoryConfigWrittenForPrecacheAndLaunch();
    void customRunnerPrecaches();
    void aOneConsoleRunnerStartsAsItsConsole();
    void modsPlayFromALinkedFolderAndLeaveWithTheRun();
    void warmWaitsForThePipelineBook();
    void precacheCheckFindsNothingToBuild();
    void silentPrecacheIsNotFinished();
    void eachRunnerTakesItsOwnGameSettings();
    void runnersGitHubLostComeFromTheirCopies();
    void liteSettingsReachItsRuns();
    void gameRunPauseResumeStop();
    void coreSettingsAreKeptPerGame();
    void consoleChoiceAndF3AgreeOnTheCoresConsole();
    void aConsoleTheCoreDidNotTakeIsLogged();
    void playAndWarmupShareTheRunEnvironment();
    void gameCrash();
    void gameFilesMissing();
    void oneProcessAtATime();
    void emulatorTooOldIsNeverStarted();
    void aRunnerWithoutPrecacheSaysSo();
    void warmupRefusesWithoutTheRuntime();
    void launchRefusalForTheMissingRuntimeReadsOnce();
    void aBrokenVersionMustUpdateAndANewVersionEmptiesItsCaches();
    void aRunnerPrecachesOnlyRecordedPipelines();
    void busyMarkerBlocksPlayAndWarmup();
    void runningEmulatorProcessBlocks();
    void probeChildIsNotAnotherEmulator();

private:
    // Runners built in initTestCase from a kept catalog entry, for mechanisms no runner of the catalog
    // has any more: a checked pre-cache that stops when its stdin closes (fake-xsemu plays it as
    // kelvaroq, by its program's name), a pre-cache step that waits for a recorded pipeline book
    // after its shaders step, a pre-cache that is only that step, and a choice passed as arguments
    // on a run fake-xsemu can play.
    inline static const QString kPrecompiler = QStringLiteral("precompiler");
    inline static const QString kPipelineBook = QStringLiteral("pipeline-book");
    inline static const QString kRecordedOnly = QStringLiteral("recorded-pipelines");
    inline static const QString kFrameCap = QStringLiteral("frame-cap");
    // A setting: a value it offers, its variable, and what a run gets without a choice (null: not set).
    struct SettingCase {
        QString key;
        QString value;
        QString variable;
        QString atDefault;
    };
    // An option: its default, and the variables a run gets with it on and with it off (null: not set).
    struct OptionCase {
        QString key;
        bool on;
        QList<QPair<QString, QString>> whenOn;
        QList<QPair<QString, QString>> whenOff;
    };
    // Every setting and option the runner declares is listed, and each reaches a run as its variable
    // only, at its default and at a chosen value, with the run's arguments its launch line.
    void checkRunsGet(const QString& id, const QString& deviceType, const QList<SettingCase>& settings, const QList<OptionCase>& options);
    Game fixtureGame(const QString& title) const;
    void installFakePrecompiler() const { installFakeRunner(kPrecompiler); }
    void installFakeRunner(const QString& id, const QString& version = {}) const;
    WarmupRun precache(const QString& id, const Game& game, QStringList* steps = nullptr);
    QTemporaryDir m_fixtures;
    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<AppSettings> m_settings;
    std::unique_ptr<ProcessGate> m_gate;
    GameList m_games;
};

void TestControllers::initTestCase()
{
    qputenv("XSEMU_EMULATOR", XSEMU_FAKE_EMULATOR_PATH);
    qputenv("FAKE_XSEMU_TICK_MS", "5");
    // runners at their curated pins on any OS, played by a copy of fake-xsemu (read before the list is first used)
    qputenv("XSEMU_RUNNERS_DIR", m_fixtures.filePath(QStringLiteral("runners")).toUtf8());
    QFile feed(m_fixtures.filePath(QStringLiteral("feed.json")));
    QVERIFY(feed.open(QIODevice::WriteOnly));
    feed.write(R"({"victory-lite": {"keep": true}, "larp": {"keep": true}})");
    feed.close();
    qputenv("XSEMU_RUNNER_FEED", feed.fileName().toUtf8());

    RunnerCatalog catalog = RunnerCatalog::parse(RunnerCatalog::builtIn());
    QVERIFY2(catalog.usable(), qPrintable(catalog.error));
    const auto entry = [&catalog](const QString& id) {
        for (const RunnerSpec& each : std::as_const(catalog.runners)) {
            if (each.id == id)
                return each;
        }
        return RunnerSpec{};
    };
    const auto copyOf = [&entry](const QString& id, const QString& as) {
        RunnerSpec r = entry(id);
        r.id = as;
        r.name = as;
        r.linuxBuild.support = RunnerSpec::LinuxSupport::Supported;
        return r;
    };
    QCOMPARE(entry(QStringLiteral("victory-lite")).precache.size(), 1);
    const RunnerSpec::PrecacheStep shaders = entry(QStringLiteral("victory-lite")).precache.first();

    RunnerSpec precompiler = copyOf(QStringLiteral("larp"), kPrecompiler);
    precompiler.executable = QStringLiteral("native/kelvaroq-engine.exe");
    RunnerSpec::PrecacheStep check;
    check.args = QStringList{QStringLiteral("precompile"), QStringLiteral("--check")};
    check.parser = QStringLiteral("kelvaroq");
    check.check = true;
    check.label = QStringLiteral("Checking what to build");
    check.nothingNote = QStringLiteral("Play once with the precompiler, then warm up.");
    RunnerSpec::PrecacheStep build;
    build.args = QStringList{QStringLiteral("precompile")};
    build.parser = QStringLiteral("kelvaroq");
    build.cancel = RunnerSpec::PrecacheCancel::CloseStdin;
    build.label = QStringLiteral("Building pipelines");
    precompiler.precache = {check, build};

    RunnerSpec::PrecacheStep warm;
    warm.args = QStringList{QStringLiteral("warm"), QStringLiteral("--used"), QStringLiteral("--jobs"), QStringLiteral("{jobs}")};
    warm.parser = QStringLiteral("victory-warm");
    warm.label = QStringLiteral("Building pipelines");
    warm.needs = QStringList{QStringLiteral("{cacheDir}/pipelines/known-pipelines.bin"), QStringLiteral("{cacheDir}/pipelines/early-pipelines.txt")};
    warm.nothingNote = QStringLiteral("Play once with the pipeline-book fork to record pipelines; the next warm-up builds them.");
    RunnerSpec book = copyOf(QStringLiteral("victory-lite"), kPipelineBook);
    book.precache = {shaders, warm};

    RunnerSpec::PrecacheStep recorded;
    recorded.args = QStringList{QStringLiteral("warm")};
    recorded.parser = QStringLiteral("victory-warm");
    recorded.label = QStringLiteral("Building pipelines");
    recorded.needs = QStringList{QStringLiteral("{cacheDir}/pipelines/known-pipelines.bin")};
    recorded.nothingNote = QStringLiteral("Play once with recorded-pipelines to record pipelines, then warm up.");
    RunnerSpec recordedOnly = copyOf(QStringLiteral("victory-lite"), kRecordedOnly);
    recordedOnly.precache = {recorded};

    // SandBar's frame cap, a --set after the run line, on a run fake-xsemu plays as VIctory
    RunnerSpec frameCap = copyOf(QStringLiteral("victory-lite"), kFrameCap);
    frameCap.settings.clear();
    for (const RunnerSpec::Setting& setting : entry(QStringLiteral("sandbar")).settings) {
        if (setting.key == QLatin1String("fps"))
            frameCap.settings << setting;
    }
    QCOMPARE(frameCap.settings.size(), 1);

    for (const RunnerSpec& r : {precompiler, book, recordedOnly, frameCap}) {
        catalog.runners << r;
        catalog.order << r.id;
    }
    Runners::useCatalog(catalog, RunnerCatalog::Source::BuiltIn, QDateTime::currentDateTimeUtc());
    for (const QString& id : {kPrecompiler, kPipelineBook, kRecordedOnly, kFrameCap})
        QVERIFY2(Runners::find(id), qPrintable(id));
    QVERIFY(DevFixtures::materialize(QStringLiteral(XSEMU_FIXTURES_DIR "/games"), m_fixtures.filePath(QStringLiteral("games"))));
    m_games = Library::scan({m_fixtures.filePath(QStringLiteral("games"))}, 3, false);
    QCOMPARE(m_games.size(), 4);
}

void TestControllers::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    qputenv("XCL_DATA_ROOT", m_dir->filePath(QStringLiteral("xcl")).toUtf8());
    qputenv("FAKE_XSEMU_SCENARIO", "ok");
    m_settings = std::make_unique<AppSettings>(m_dir->filePath(QStringLiteral("settings.ini")));
    m_settings->setLaunchNeedMb(0);
    m_settings->setXsemuWarmup(true);
    // these tests drive the protocol Core (fake-xsemu through XSEMU_EMULATOR): it is no default any
    // more, so every game asks for it here unless a test picks a runner
    m_settings->setDefaultRunner(QString::fromLatin1(Runners::kProtocolCore));
    m_gate = std::make_unique<ProcessGate>();
}

void TestControllers::cleanup()
{
    m_gate.reset();
    m_settings.reset();
    m_dir.reset();
}

Game TestControllers::fixtureGame(const QString& title) const
{
    for (const Game& g : m_games) {
        if (g.title() == title)
            return g;
    }
    return {};
}

void TestControllers::installFakeRunner(const QString& id, const QString& version) const
{
    const RunnerSpec* spec = Runners::find(id);
    QVERIFY(spec);
    const QString exe = QDir(spec->installDir()).filePath(spec->executable);
    QDir().mkpath(QFileInfo(exe).absolutePath());
    QFile::remove(exe);
    QVERIFY(QFile::copy(QStringLiteral(XSEMU_FAKE_EMULATOR_PATH), exe));
    QFile rec(QDir(spec->dataDir()).filePath(QStringLiteral("runner.json")));
    QVERIFY(rec.open(QIODevice::WriteOnly | QIODevice::Truncate));
    rec.write(QJsonDocument(QJsonObject{{QStringLiteral("id"), spec->id}, {QStringLiteral("version"), version.isEmpty() ? spec->pinnedVersion() : version},
                                        {QStringLiteral("executable"), spec->executable}})
                  .toJson());
}

void TestControllers::runnerPrecacheRunsEachStep()
{
    installFakePrecompiler();
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), kPrecompiler);
    RunnerManager runners;
    WarmupController w(*m_settings, *m_gate);
    w.setRunners(&runners);
    QCOMPARE(w.runnerFor(game)->id, kPrecompiler);
    QVERIFY2(w.checkStart(game).isEmpty(), qPrintable(w.checkStart(game)));
    QStringList steps;
    connect(&w, &WarmupController::progressChanged, this, [&] {
        if (steps.isEmpty() || steps.last() != w.progress().phase)
            steps << w.progress().phase;
    });
    QSignalSpy finished(&w, &WarmupController::finished);
    QString error;
    QVERIFY2(w.start(false, game, &error), qPrintable(error));
    QCOMPARE(m_gate->owner(), ProcessGate::Owner::Warmup);
    QVERIFY2(finished.wait(20000), qPrintable(w.stderrTail().join(QLatin1Char('|'))));
    QCOMPARE(w.state(), WarmupController::State::Finished);
    QCOMPARE(steps, (QStringList{QStringLiteral("Checking what to build"), QStringLiteral("Building pipelines")}));
    const WarmupRun run = *w.lastRun();
    QCOMPARE(run.runnerId, kPrecompiler);
    QCOMPARE(run.done, 812);
    QCOMPARE(run.total, 812);
    QCOMPARE(run.exitCode, 0);
    QVERIFY(m_gate->isFree());
    QCOMPARE(m_settings->recentWarmups().first().runnerId, kPrecompiler);
}

void TestControllers::runnerPrecacheCancelClosesStdin()
{
    qputenv("FAKE_XSEMU_TICK_MS", "40");
    installFakePrecompiler();
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), kPrecompiler);
    RunnerManager runners;
    WarmupController w(*m_settings, *m_gate);
    w.setRunners(&runners);
    QSignalSpy finished(&w, &WarmupController::finished);
    QVERIFY(w.start(false, game));
    QTRY_VERIFY_WITH_TIMEOUT(w.progress().step == 2 && w.progress().done > 0, 10000);
    w.cancel();
    QVERIFY(finished.wait(10000));
    QCOMPARE(w.state(), WarmupController::State::Cancelled);
    QCOMPARE(w.lastRun()->exitCode, 0); // closing stdin let it stop on its own; nothing was killed
    QVERIFY(w.lastRun()->done < 812);
    qputenv("FAKE_XSEMU_TICK_MS", "5");
}

WarmupRun TestControllers::precache(const QString& id, const Game& game, QStringList* steps)
{
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    RunnerManager runners;
    WarmupController w(*m_settings, *m_gate);
    w.setRunners(&runners);
    connect(&w, &WarmupController::progressChanged, this, [&] {
        if (steps && (steps->isEmpty() || steps->last() != w.progress().phase))
            *steps << w.progress().phase;
    });
    QSignalSpy finished(&w, &WarmupController::finished);
    QString error;
    if (!w.start(false, game, &error)) {
        qWarning() << error;
        return {};
    }
    if (!finished.wait(20000))
        qWarning() << "no result" << w.stderrTail();
    if (w.state() != WarmupController::State::Finished && w.state() != WarmupController::State::Failed)
        qWarning() << "state" << int(w.state());
    return w.lastRun().value_or(WarmupRun{});
}

static QString tomlString(const QString& path)
{
    QString s = QDir::toNativeSeparators(QDir::cleanPath(path));
    s.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
    return QLatin1Char('"') + s + QLatin1Char('"');
}

static QString readText(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

void TestControllers::victoryConfigWrittenForPrecacheAndLaunch()
{
    const QString id = QStringLiteral("victory-lite");
    installFakeRunner(id);
    const RunnerSpec* spec = Runners::find(id);
    const QString exe = QDir(spec->installDir()).filePath(spec->executable);
    const QString toml = QDir(spec->dataDir()).filePath(QStringLiteral("data/victory.toml"));
    QFile::remove(toml);

    // the stand-in stops as the fork does when VICTORY_CONFIG names a missing file
    QProcess bare;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("VICTORY_CONFIG"), toml);
    bare.setProcessEnvironment(env);
    bare.start(exe, {QStringLiteral("warm"), QStringLiteral("--no-rt"), QStringLiteral("--jobs"), QStringLiteral("2"), m_fixtures.path()});
    QVERIFY(bare.waitForFinished(10000));
    QCOMPARE(bare.exitCode(), 1);
    QVERIFY2(bare.readAllStandardError().contains("which does not exist"), "no config error");

    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    QStringList steps;
    const WarmupRun run = precache(id, game, &steps);
    QVERIFY2(run.result == WarmupRun::Result::Finished, qPrintable(run.message));
    QCOMPARE(run.exitCode, 0);
    QCOMPARE(run.done, 4210);
    QCOMPARE(run.total, 4210);
    QCOMPARE(steps, QStringList{QStringLiteral("Translating shaders")});
    const auto expected = [&](const QString& runnerDir) {
        return QStringLiteral("[paths]\ngame_dir = %1\ncache_dir = %2\ndata_dir = %3\n")
            .arg(tomlString(game.folder), tomlString(runnerDir + QStringLiteral("/cache")), tomlString(runnerDir + QStringLiteral("/data")));
    };
    QVERIFY2(readText(toml).endsWith(expected(spec->dataDir())), qPrintable(readText(toml)));
    QVERIFY(QFileInfo(QDir(spec->dataDir()).filePath(QStringLiteral("cache"))).isDir());

    // a launch writes it too, and the stand-in keeps running with it
    QFile::remove(toml);
    {
        RunnerManager runners;
        EmulatorController emu(*m_settings, *m_gate);
        emu.setRunners(&runners);
        QSignalSpy exited(&emu, &EmulatorController::exited);
        QString error;
        QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
        QVERIFY(QFileInfo::exists(toml));
        QVERIFY(!exited.wait(1500));
        QVERIFY(emu.isActive());
        emu.stop();
        QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Idle, 15000);
    }

    // moved elsewhere: the next run's file names the new folders
    const QString elsewhere = m_dir->filePath(QStringLiteral("D/runners"));
    {
        RunnerManager runners;
        runners.setSettings(m_settings.get());
        QSignalSpy moved(&runners, &RunnerManager::relocated);
        QString error;
        QVERIFY2(runners.relocate(id, elsewhere, RunnerManager::Relocation::Move, &error), qPrintable(error));
        QVERIFY(moved.count() == 1 || moved.wait(30000));
        QVERIFY2(moved.first().at(1).toBool(), qPrintable(moved.first().at(2).toString()));
    }
    const QString movedDir = QDir(elsewhere).filePath(id);
    QCOMPARE(QDir::cleanPath(spec->dataDir()), QDir::cleanPath(movedDir));
    QVERIFY(precache(id, game).result == WarmupRun::Result::Finished);
    const QString movedToml = QDir(movedDir).filePath(QStringLiteral("data/victory.toml"));
    QVERIFY2(readText(movedToml).endsWith(expected(movedDir)), qPrintable(readText(movedToml)));
    RunnerManager back;
    back.setSettings(m_settings.get());
    QSignalSpy home(&back, &RunnerManager::relocated);
    QVERIFY(back.relocate(id, Paths::runnersDir(), RunnerManager::Relocation::Move));
    QVERIFY(home.count() == 1 || home.wait(30000));
    QVERIFY(home.first().at(1).toBool());
}

void TestControllers::warmWaitsForThePipelineBook()
{
    const QString id = kPipelineBook;
    installFakeRunner(id);
    const RunnerSpec* spec = Runners::find(id);
    QDir pipelines(QDir(spec->dataDir()).filePath(QStringLiteral("cache/pipelines")));
    pipelines.removeRecursively();
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    const QString note = QStringLiteral("Play once with the pipeline-book fork to record pipelines; the next warm-up builds them.");

    // no book yet: shaders only, with the note
    QStringList steps;
    WarmupRun run = precache(id, game, &steps);
    QVERIFY2(run.result == WarmupRun::Result::Finished, qPrintable(run.message));
    QCOMPARE(steps, QStringList{QStringLiteral("Translating shaders")});
    QCOMPARE(run.done, 4210);
    QCOMPARE(run.message, note);
    QVERIFY(QFileInfo::exists(QDir(spec->dataDir()).filePath(QStringLiteral("data/victory.toml"))));

    // a book, but an empty early list: still skipped
    QVERIFY(QDir().mkpath(pipelines.path()));
    const auto write = [&](const QString& name, const QByteArray& bytes) {
        QFile f(pipelines.filePath(name));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(bytes);
    };
    write(QStringLiteral("known-pipelines.bin"), QByteArray(2000, '\n'));
    write(QStringLiteral("early-pipelines.txt"), {});
    steps.clear();
    run = precache(id, game, &steps);
    QCOMPARE(steps, QStringList{QStringLiteral("Translating shaders")});
    QCOMPARE(run.message, note);

    // both: the pipelines are built
    write(QStringLiteral("early-pipelines.txt"), "0011223344556677\n");
    steps.clear();
    run = precache(id, game, &steps);
    QVERIFY2(run.result == WarmupRun::Result::Finished, qPrintable(run.message));
    QCOMPARE(steps, (QStringList{QStringLiteral("Translating shaders"), QStringLiteral("Building pipelines")}));
    QCOMPARE(run.total, 1996);
    QVERIFY(run.message.isEmpty());
}

void TestControllers::precacheCheckFindsNothingToBuild()
{
    installFakePrecompiler();
    qputenv("FAKE_XSEMU_WAITING", "0");
    QStringList steps;
    const WarmupRun run = precache(kPrecompiler, fixtureGame(QStringLiteral("Signal Garden")), &steps);
    qunsetenv("FAKE_XSEMU_WAITING");
    QCOMPARE(run.result, WarmupRun::Result::NothingToBuild);
    QCOMPARE(run.exitCode, 0);
    QCOMPARE(run.message, QStringLiteral("Play once with the precompiler, then warm up."));
    QCOMPARE(steps, QStringList{QStringLiteral("Checking what to build")});
    QCOMPARE(m_settings->recentWarmups().first().result, WarmupRun::Result::NothingToBuild);
    QCOMPARE(m_settings->recentWarmups().first().message, run.message);
}

void TestControllers::silentPrecacheIsNotFinished()
{
    installFakeRunner(QStringLiteral("victory-lite"));
    qputenv("FAKE_XSEMU_SCENARIO", "silent");
    const WarmupRun run = precache(QStringLiteral("victory-lite"), fixtureGame(QStringLiteral("Signal Garden")));
    QCOMPARE(run.result, WarmupRun::Result::NothingToBuild);
    QCOMPARE(run.exitCode, 0);
    QVERIFY2(run.message.contains(QStringLiteral("finished without building anything")), qPrintable(run.message));
}

// what fake-xsemu recorded about its last invocation (FAKE_XSEMU_RECORD)
static QJsonObject lastRecord(const QString& path)
{
    const QStringList lines = readText(path).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    return lines.isEmpty() ? QJsonObject() : QJsonDocument::fromJson(lines.last().toUtf8()).object();
}

// LITE 4 GB runs as a Series S only: even a saved Series X starts it as Series S, and the
// override is written to the title's launcher log rather than passing silently.
void TestControllers::aOneConsoleRunnerStartsAsItsConsole()
{
    const QString id = QStringLiteral("victory-lite");
    installFakeRunner(id);
    const QString record = m_dir->filePath(QStringLiteral("record.jsonl"));
    qputenv("FAKE_XSEMU_RECORD", record.toUtf8());
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    m_settings->setGameOverride(game.titleId(), QStringLiteral("device_type"), QStringLiteral("anaconda"));
    QCOMPARE(LaunchConfig::chosenDeviceType(*m_settings, game.titleId()), QStringLiteral("anaconda"));
    QCOMPARE(LaunchConfig::deviceType(*m_settings, game.titleId()), QStringLiteral("lockhart"));

    RunnerManager runners;
    EmulatorController emu(*m_settings, *m_gate);
    emu.setRunners(&runners);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QSignalSpy logged(&emu, &EmulatorController::logLine);
    QString error;
    QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
    // the fake records once its process is up, a moment after startTree returns
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(record), 5000);
    const QJsonArray args = lastRecord(record).value(QStringLiteral("args")).toArray();
    int flag = -1;
    for (int i = 0; i + 1 < args.size(); ++i) {
        if (args.at(i).toString() == QLatin1String("--console"))
            flag = i;
    }
    QVERIFY(flag >= 0);
    QCOMPARE(args.at(flag + 1).toString(), QStringLiteral("series-s"));
    QVERIFY(!exited.wait(1500));
    QVERIFY(emu.isActive());
    bool announced = false;
    for (const QList<QVariant>& line : logged) {
        if (line.value(0).toString().contains(QStringLiteral("Series S only")))
            announced = true;
    }
    QVERIFY2(announced, "the launch says the console was overridden");
    const QString launcherLog = QDir(Paths::logsDir(game.titleId())).filePath(QStringLiteral("launcher.log"));
    QVERIFY2(readText(launcherLog).contains(QStringLiteral("instead of Series X")), qPrintable(readText(launcherLog)));
    emu.stop();
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Idle, 15000);
    qunsetenv("FAKE_XSEMU_RECORD");
}

// A game with an enabled mod plays it with a runner that reads game files from the folder it is
// given: the run's game folder, its executable and its config are the linked folder, which holds the
// mod's file, and the linked folder is gone once the run ends.
void TestControllers::modsPlayFromALinkedFolderAndLeaveWithTheRun()
{
    const QString id = QStringLiteral("victory-lite");
    installFakeRunner(id);
    qputenv("XSEMU_LAUNCHER_DATA", m_dir->filePath(QStringLiteral("launcher")).toUtf8());
    const auto restore = qScopeGuard([] {
        qunsetenv("XSEMU_LAUNCHER_DATA");
        qunsetenv("FAKE_XSEMU_RECORD");
    });
    const QString record = m_dir->filePath(QStringLiteral("record.jsonl"));
    qputenv("FAKE_XSEMU_RECORD", record.toUtf8());
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    const QString src = m_dir->filePath(QStringLiteral("mod/Signal Garden HD"));
    QDir().mkpath(src);
    QFile file(QDir(src).filePath(QStringLiteral("hd.txt")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("hd");
    file.close();
    QString error;
    const auto mod = ModLibrary(Paths::modsDir()).add(src, game, {}, {}, &error);
    QVERIFY2(mod, qPrintable(error));

    RunnerManager runners;
    EmulatorController emu(*m_settings, *m_gate);
    emu.setRunners(&runners);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(record), 5000);
    const QString linked = ModDeploy::linkedFolder(game);
    const QJsonObject run = lastRecord(record);
    QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(run.value(QStringLiteral("env")).toObject().value(QStringLiteral("VICTORY_GAME_DIR")).toString())), linked);
    const QString exe = QDir::fromNativeSeparators(run.value(QStringLiteral("args")).toArray().at(1).toString());
    QVERIFY2(exe.startsWith(linked + QLatin1Char('/')), qPrintable(exe));
    QCOMPARE(QFile(QDir(linked).filePath(mod->files.first())).size(), 2);
    QVERIFY(!QFileInfo::exists(QDir(game.folder).filePath(mod->files.first())));
    QCOMPARE(ModDeploy::appliedFor(Paths::modsDir(), game.titleId()), id);
    emu.stop();
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Idle, 15000);
    QVERIFY(!QFileInfo::exists(linked));
    QVERIFY(ModDeploy::appliedFor(Paths::modsDir(), game.titleId()).isEmpty());
}

// A custom runner pre-caches with the command its own fork defines; the import reads that from the
// fork's source at the pinned commit, and the Warm-up run must reach the runner's binary with it.
void TestControllers::customRunnerPrecaches()
{
    const QJsonObject source{{QStringLiteral("commit"), QStringLiteral("64bd58f5fb794216894bc0e33e03a3a64d19c347")},
                             {QStringLiteral("tree"), QStringLiteral("34844940e7b4325f8c7cc5a202b29460d29cfa74")},
                             {QStringLiteral("needsTables"), false},
                             {QStringLiteral("precache"), QStringLiteral("warm")}};
    const auto spec = CustomRunner::victory(QStringLiteral("fixture/victory"), source);
    QVERIFY(spec);
    QVERIFY(spec->supportsPrecache());
    QCOMPARE(spec->precache.size(), 1);
    m_settings->setCustomRunner(spec->repo, source.toVariantMap());
    const QString exe = QDir(spec->installDir()).filePath(spec->executable);
    QDir().mkpath(QFileInfo(exe).absolutePath());
    QVERIFY(QFile::copy(QStringLiteral(XSEMU_FAKE_EMULATOR_PATH), exe));
    QFile record(QDir(spec->dataDir()).filePath(QStringLiteral("runner.json")));
    QVERIFY(record.open(QIODevice::WriteOnly | QIODevice::Truncate));
    record.write(QJsonDocument(QJsonObject{{QStringLiteral("id"), spec->id},
                                           {QStringLiteral("version"), spec->pinnedVersion()},
                                           {QStringLiteral("executable"), spec->executable}}).toJson());
    record.close();
    const QString recordFile = m_dir->filePath(QStringLiteral("custom-record.jsonl"));
    qputenv("FAKE_XSEMU_RECORD", recordFile.toUtf8());

    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), spec->id);
    RunnerManager runners;
    runners.setSettings(m_settings.get());
    QCOMPARE(runners.status(spec->id).state, RunnerManager::State::Installed);
    WarmupController w(*m_settings, *m_gate);
    w.setRunners(&runners);
    QSignalSpy finished(&w, &WarmupController::finished);
    QVERIFY2(w.start(false, game), qPrintable(w.checkStart(game)));
    QVERIFY(finished.wait(20000));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(recordFile), 5000);
    const QJsonArray args = lastRecord(recordFile).value(QStringLiteral("args")).toArray();
    QCOMPARE(args.at(0).toString(), QStringLiteral("warm"));
    QCOMPARE(args.at(1).toString(), QStringLiteral("--jobs"));
    QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(args.at(3).toString())), QDir::cleanPath(game.folder));
    qunsetenv("FAKE_XSEMU_RECORD");
}

// The switches a fork offers beyond the launcher's own, and only for the fork that reads one: its
// declaration carries the runner's own default (an empty value) and the form it reads it in, and a
// game's choice reaches that game's run in exactly that form. Nothing is invented for a fork whose
// pin offers no player switch.
// What a run's environment holds for name: expected null means the variable is not set at all.
static bool runGets(const QProcessEnvironment& env, const QString& name, const QString& expected)
{
    return expected.isNull() ? !env.contains(name) : env.contains(name) && env.value(name) == expected;
}

void TestControllers::eachRunnerTakesItsOwnGameSettings()
{
    const auto setting = [](const RunnerSpec& r, const QString& key) -> const RunnerSpec::Setting* {
        for (const RunnerSpec::Setting& s : r.settings) {
            if (s.key == key)
                return &s;
        }
        return nullptr;
    };
    for (const RunnerSpec& r : Runners::curated()) {
        for (const RunnerSpec::Setting& s : r.settings) {
            QVERIFY2(s.labels.size() == s.values.size(), qPrintable(r.id + QLatin1Char(' ') + s.key));
            QVERIFY2(!s.values.isEmpty() && s.values.first().isEmpty(), qPrintable(s.key));
            QCOMPARE(s.values.count(QString()), 1);
            // one way in: a variable, arguments, arguments for the runner itself, or a key of its own file
            QVERIFY2(int(!s.variable.isEmpty()) + int(!s.arguments.isEmpty()) + int(!s.runnerArguments.isEmpty()) + int(!s.fileKey.isEmpty()) == 1,
                     qPrintable(s.key));
            QVERIFY2(!s.label.isEmpty() && !s.description.isEmpty(), qPrintable(s.key));
        }
    }

    const RunnerSpec& legacy = *Runners::find(Runners::kProtocolCore);
    QVERIFY(legacy.settings.isEmpty());
    QVERIFY(legacy.options.isEmpty());

    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    const QString record = m_dir->filePath(QStringLiteral("record-settings.jsonl"));
    QFile::remove(record);
    qputenv("FAKE_XSEMU_RECORD", record.toUtf8());
    QJsonObject got;
    const auto launch = [&](const RunnerSpec& spec) {
        m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), spec.id);
        RunnerManager runners;
        EmulatorController emu(*m_settings, *m_gate);
        emu.setRunners(&runners);
        QSignalSpy exited(&emu, &EmulatorController::exited);
        QString error;
        QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
        QVERIFY(!exited.wait(1500));
        QVERIFY(emu.isActive());
        emu.stop();
        QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Idle, 15000);
        got = lastRecord(record);
    };

    // LITE 4 GB: the mouse sensitivity is the game's, and only when it chose a value the runner declares
    const RunnerSpec& lite = *Runners::find(QStringLiteral("victory-lite"));
    const RunnerSpec::Setting* sens = setting(lite, QStringLiteral("mouseSens"));
    QVERIFY(sens);
    QCOMPARE(sens->variable, QStringLiteral("VICTORY_MOUSE_SENS"));
    QVERIFY(sens->arguments.isEmpty());
    QVERIFY(sens->values.contains(QStringLiteral("1.5")));
    installFakeRunner(lite.id);
    m_settings->setGameOverride(game.titleId(), QStringLiteral("mouseSens"), QStringLiteral("1.5"));
    launch(lite);
    QCOMPARE(got.value(QStringLiteral("env")).toObject().value(QStringLiteral("VICTORY_MOUSE_SENS")).toString(), QStringLiteral("1.5"));
    QCOMPARE(got.value(QStringLiteral("args")).toArray().size(), 5); // the runner's own command line, unchanged
    m_settings->setGameOverride(game.titleId(), QStringLiteral("mouseSens"), QStringLiteral("9.9"));
    QFile::remove(record);
    launch(lite);
    QVERIFY(!got.value(QStringLiteral("env")).toObject().contains(QStringLiteral("VICTORY_MOUSE_SENS")));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("mouseSens"), QStringLiteral("1.5"));

    // a choice taken as arguments (SandBar's frame cap, here on a run fake-xsemu plays) goes after the
    // runner's own line; another runner's choice for the game is not passed on
    const RunnerSpec& capped = *Runners::find(kFrameCap);
    const RunnerSpec::Setting* fps = setting(capped, QStringLiteral("fps"));
    QVERIFY(fps);
    QVERIFY(fps->variable.isEmpty());
    QVERIFY(fps->values.contains(QStringLiteral("16667")));
    installFakeRunner(capped.id);
    m_settings->setGameOverride(game.titleId(), QStringLiteral("fps"), QStringLiteral("16667")); // 60 a second
    QFile::remove(record);
    launch(capped);
    QStringList args;
    for (const QJsonValue& a : got.value(QStringLiteral("args")).toArray())
        args << a.toString();
    QCOMPARE(args, (QStringList{QStringLiteral("run"), QDir::toNativeSeparators(QDir(game.folder).filePath(game.exe)), QStringLiteral("--console"),
                                QStringLiteral("series-s"), QStringLiteral("--execute"), QStringLiteral("--set"), QStringLiteral("VICTORY_FRAME_INTERVAL_US=16667")}));
    QVERIFY(!got.value(QStringLiteral("env")).toObject().contains(QStringLiteral("VICTORY_MOUSE_SENS")));
    m_settings->clearGameOverride(game.titleId(), QStringLiteral("mouseSens"));
    qunsetenv("FAKE_XSEMU_RECORD");
}

void TestControllers::checkRunsGet(const QString& id, const QString& deviceType, const QList<SettingCase>& settings, const QList<OptionCase>& options)
{
    const RunnerSpec* r = Runners::find(id);
    QVERIFY2(r, qPrintable(id));
    const auto tokens = r->tokens(QStringLiteral("C:/g"), QStringLiteral("C:/g/game_scarlett_master.exe"), QStringLiteral("T"), deviceType, 0);
    const QStringList launch = RunnerSpec::expand(r->launchArgs, tokens);
    const auto env = [&](const QHash<QString, bool>& choices, const QVariantMap& overrides) { return r->processEnvironment(tokens, choices, false, overrides); };
    const auto shown = [](const QProcessEnvironment& e, const QString& name) { return name + (e.contains(name) ? QLatin1Char('=') + e.value(name) : QStringLiteral(" unset")); };

    QCOMPARE(r->settings.size(), settings.size());
    for (const SettingCase& c : settings) {
        const auto s = std::find_if(r->settings.begin(), r->settings.end(), [&c](const RunnerSpec::Setting& each) { return each.key == c.key; });
        QVERIFY2(s != r->settings.end(), qPrintable(c.key));
        QCOMPARE(s->variable, c.variable);
        QVERIFY2(s->arguments.isEmpty(), qPrintable(c.key));
        QCOMPARE(s->values.first(), QString());
        QCOMPARE(s->labels.size(), s->values.size());
        QVERIFY2(s->description.contains(c.variable), qPrintable(c.key)); // the tooltip names what it sets
        QVERIFY2(s->values.contains(c.value), qPrintable(c.key));
        // no choice: the runner's own value, or nothing at all
        QCOMPARE(r->runArguments(tokens, {}, {}), launch);
        const QProcessEnvironment plain = env({}, {});
        QVERIFY2(runGets(plain, c.variable, c.atDefault), qPrintable(c.key + QLatin1Char(' ') + shown(plain, c.variable)));
        // a choice: the variable, and the same command line
        const QVariantMap chosen{{c.key, c.value}};
        QCOMPARE(r->runArguments(tokens, {}, chosen), launch);
        const QProcessEnvironment picked = env({}, chosen);
        QVERIFY2(runGets(picked, c.variable, c.value), qPrintable(c.key + QLatin1Char(' ') + shown(picked, c.variable)));
    }

    QCOMPARE(r->options.size(), options.size());
    for (const OptionCase& c : options) {
        const auto o = std::find_if(r->options.begin(), r->options.end(), [&c](const RunnerSpec::Option& each) { return each.key == c.key; });
        QVERIFY2(o != r->options.end(), qPrintable(c.key));
        QCOMPARE(o->on, c.on);
        QVERIFY2(o->arguments.isEmpty() && o->offArguments.isEmpty(), qPrintable(c.key));
        QVERIFY2(!o->label.isEmpty() && !o->description.isEmpty(), qPrintable(c.key));
        const auto check = [&](const QHash<QString, bool>& choices, bool on) {
            QCOMPARE(r->runArguments(tokens, choices, {}), launch);
            const QProcessEnvironment e = env(choices, {});
            for (const auto& [name, value] : on ? c.whenOn : c.whenOff)
                QVERIFY2(runGets(e, name, value), qPrintable(c.key + (on ? QStringLiteral(" on: ") : QStringLiteral(" off: ")) + shown(e, name)));
        };
        check({}, c.on); // nothing chosen: its default
        check({{c.key, true}}, true);
        check({{c.key, false}}, false);
    }
}

// A runner whose GitHub home is gone (404, or the DMCA block's 451) comes from its copy on the
// community mirror: the repository the card names and asks for updates, every Git source, and the files a
// build fetches. A runner GitHub still serves keeps it first, with the copy after it. This feed keeps
// every curated source as it ships.
void TestControllers::runnersGitHubLostComeFromTheirCopies()
{
    const QString mirror = QStringLiteral("https://git.gtahub.st/");
    const RunnerSpec* lite = Runners::find(QStringLiteral("victory-lite"));
    QVERIFY(lite);
    QVERIFY(lite->forge.isEmpty());
    const QStringList urls = lite->fetchUrls();
    QCOMPARE(urls.size(), 2);
    QCOMPARE(urls.first(), lite->cloneUrl());
    QVERIFY2(urls.first().startsWith(QLatin1String("https://github.com/")), qPrintable(urls.first()));
    QVERIFY2(urls.last().startsWith(mirror), qPrintable(urls.last()));

    // no kept runner has lost its GitHub home: LITE 4 GB as it would be listed then, its copy as its
    // home and the one place its source comes from
    QCOMPARE(lite->mirrors.size(), 1);
    RunnerSpec lost = *lite;
    lost.forge = lite->mirrors.first().forge;
    lost.repo = lite->mirrors.first().repo;
    lost.author = lite->repo.section(QLatin1Char('/'), 0, 0);
    lost.remotes.clear();
    lost.mirrors.clear();
    QCOMPARE(lost.forge, QStringLiteral("https://git.gtahub.st"));
    QVERIFY2(lost.sourceLabel().startsWith(QLatin1String("community mirror: github/")), qPrintable(lost.sourceLabel()));
    QVERIFY2(lost.cloneUrl().startsWith(mirror), qPrintable(lost.cloneUrl()));
    QVERIFY(lost.fetchUrls().contains(lost.cloneUrl()));
    QVERIFY(!lost.author.isEmpty()); // the copy's path ("github/<owner>--<name>") names no owner to show
    // GitHub has no source of it left: every one is a copy
    for (const QString& url : lost.fetchUrls())
        QVERIFY2(url.startsWith(mirror), qPrintable(url));
}

// VIctory-LITE: its Play-4GB-VRAM.cmd values stay the defaults; its HUD and its 8gb profile are switches.
void TestControllers::liteSettingsReachItsRuns()
{
    const QString none;
    const RunnerSpec* lite = Runners::find(QStringLiteral("victory-lite"));
    QVERIFY(lite);
    // the HUD is the switch's, not the profile's, so a player can start without it
    QVERIFY(std::none_of(lite->environment.begin(), lite->environment.end(), [](const QPair<QString, QString>& e) { return e.first == QLatin1String("VICTORY_PANEL"); }));
    const auto displayMode = std::find_if(lite->settings.begin(), lite->settings.end(), [](const RunnerSpec::Setting& s) { return s.key == QLatin1String("displayMode"); });
    QVERIFY(displayMode != lite->settings.end());
    QVERIFY(!displayMode->values.contains(QStringLiteral("1280x720"))); // the display-mode trap its README warns of
    checkRunsGet(lite->id, QStringLiteral("lockhart"),
                 {{QStringLiteral("renderScale"), QStringLiteral("0.75"), QStringLiteral("VICTORY_RENDER_SCALE"), QStringLiteral("0.5")},
                  {QStringLiteral("upscaler"), QStringLiteral("0"), QStringLiteral("VICTORY_OWN_UPSCALER"), QStringLiteral("1")},
                  {QStringLiteral("displayMode"), QStringLiteral("2560x1440"), QStringLiteral("VICTORY_DISPLAY_MODE"), QStringLiteral("1920x1080")},
                  {QStringLiteral("textureMaxDim"), QStringLiteral("0"), QStringLiteral("VICTORY_TEXTURE_MAX_DIM"), QStringLiteral("512")},
                  {QStringLiteral("textureAuxDim"), QStringLiteral("128"), QStringLiteral("VICTORY_TEXTURE_MAX_DIM_AUX"), QStringLiteral("256")},
                  {QStringLiteral("dropMips"), QStringLiteral("1"), QStringLiteral("VICTORY_TEXTURE_DROP_MIPS"), QStringLiteral("0")},
                  {QStringLiteral("texturePressure"), QStringLiteral("0"), QStringLiteral("VICTORY_TEXTURE_PRESSURE_CAP"), QStringLiteral("1")},
                  {QStringLiteral("sharpen"), QStringLiteral("0"), QStringLiteral("VICTORY_SHARPEN"), QStringLiteral("0.55")},
                  {QStringLiteral("aniso"), QStringLiteral("16"), QStringLiteral("VICTORY_MAX_ANISO"), QStringLiteral("4")},
                  {QStringLiteral("ambient"), QStringLiteral("0.7"), QStringLiteral("VICTORY_AMBIENT"), QStringLiteral("1.0")},
                  {QStringLiteral("shadowLift"), QStringLiteral("0.8"), QStringLiteral("VICTORY_SHADOW_LIFT"), QStringLiteral("0")},
                  {QStringLiteral("ambientFloor"), QStringLiteral("0.05"), QStringLiteral("VICTORY_AMBIENT_FLOOR"), QStringLiteral("0")},
                  {QStringLiteral("mouseSens"), QStringLiteral("1.5"), QStringLiteral("VICTORY_MOUSE_SENS"), none},
                  {QStringLiteral("invertY"), QStringLiteral("1"), QStringLiteral("VICTORY_MOUSE_INVERT_Y"), none},
                  {QStringLiteral("windowMax"), QStringLiteral("1280x720"), QStringLiteral("VICTORY_WINDOW_MAX"), none}},
                 {{QStringLiteral("panel"), true, {{QStringLiteral("VICTORY_PANEL"), QStringLiteral("1")}}, {{QStringLiteral("VICTORY_PANEL"), none}}},
                  // its keyboard and mouse pad: off is its plain keyboard table, so nothing is set
                  {QStringLiteral("kbm"), true, {{QStringLiteral("VICTORY_KBM_GTA"), QStringLiteral("1")}}, {{QStringLiteral("VICTORY_KBM_GTA"), none}}},
                  // Play-4GB-VRAM.cmd 8gb, over the 16 GB profile's values
                  {QStringLiteral("ram8gb"), false,
                   {{QStringLiteral("VICTORY_DYNAMIC_SLOTS"), QStringLiteral("262144")}, {QStringLiteral("VICTORY_TEXTURE_STAGE_MB"), QStringLiteral("64")},
                    {QStringLiteral("VICTORY_TEXTURE_MAX_DIM"), QStringLiteral("256")},
                    {QStringLiteral("VICTORY_CARD_BUFFERS_MB"), QStringLiteral("128")}, {QStringLiteral("VICTORY_WINDOW_KB"), QStringLiteral("256")},
                    {QStringLiteral("VICTORY_WINDOW_IDLE_MS"), QStringLiteral("1000")}, {QStringLiteral("VICTORY_LIBRARY_IDLE_MS"), QStringLiteral("15000")},
                    {QStringLiteral("VICTORY_SEND_SPARE_MB"), QStringLiteral("16")}},
                   {{QStringLiteral("VICTORY_DYNAMIC_SLOTS"), QStringLiteral("524288")}, {QStringLiteral("VICTORY_TEXTURE_STAGE_MB"), QStringLiteral("256")},
                    {QStringLiteral("VICTORY_TEXTURE_MAX_DIM"), QStringLiteral("512")},
                    {QStringLiteral("VICTORY_CARD_BUFFERS_MB"), QStringLiteral("512")}, {QStringLiteral("VICTORY_WINDOW_KB"), QStringLiteral("512")},
                    {QStringLiteral("VICTORY_WINDOW_IDLE_MS"), QStringLiteral("2000")}, {QStringLiteral("VICTORY_LIBRARY_IDLE_MS"), QStringLiteral("120000")},
                    {QStringLiteral("VICTORY_SEND_SPARE_MB"), QStringLiteral("32")}}},
                  // scripts\play.ps1 -Safe: its two safe ways on, and none of the three newer ways the profile turns on
                  {QStringLiteral("safe"), false,
                   {{QStringLiteral("VICTORY_UNDER_WIDE"), QStringLiteral("0")}, {QStringLiteral("VICTORY_LAND_ECHO"), QStringLiteral("0")},
                    {QStringLiteral("VICTORY_THIN"), QStringLiteral("0")}, {QStringLiteral("VICTORY_JOIN_PARTS"), QStringLiteral("1")},
                    {QStringLiteral("VICTORY_UPLOAD_AHEAD"), QStringLiteral("0")}},
                   {{QStringLiteral("VICTORY_UNDER_WIDE"), none}, {QStringLiteral("VICTORY_LAND_ECHO"), none},
                    {QStringLiteral("VICTORY_THIN"), QStringLiteral("1")}, {QStringLiteral("VICTORY_JOIN_PARTS"), QStringLiteral("8")},
                    {QStringLiteral("VICTORY_UPLOAD_AHEAD"), QStringLiteral("1")}}}});
    // the other choices the audit added to existing rows reach the run too
    const auto tokens = lite->tokens(QStringLiteral("C:/g"), QStringLiteral("C:/g/game_scarlett_master.exe"), QStringLiteral("T"), QStringLiteral("lockhart"), 0);
    const QProcessEnvironment off = lite->processEnvironment(tokens, {}, false, {{QStringLiteral("ambient"), QStringLiteral("0")}, {QStringLiteral("aniso"), QStringLiteral("2")}});
    QCOMPARE(off.value(QStringLiteral("VICTORY_AMBIENT")), QStringLiteral("0"));
    QCOMPARE(off.value(QStringLiteral("VICTORY_MAX_ANISO")), QStringLiteral("2"));
    // a texture cap picked on Game settings wins over the 8 GB profile's
    const QProcessEnvironment both = lite->processEnvironment(tokens, {{QStringLiteral("ram8gb"), true}}, false, {{QStringLiteral("textureMaxDim"), QStringLiteral("1024")}});
    QCOMPARE(both.value(QStringLiteral("VICTORY_TEXTURE_MAX_DIM")), QStringLiteral("1024"));
    QCOMPARE(both.value(QStringLiteral("VICTORY_DYNAMIC_SLOTS")), QStringLiteral("262144"));
}

void TestControllers::warmupFinishesThroughEveryPhase()
{
    WarmupController w(*m_settings, *m_gate);
    QStringList phases;
    connect(&w, &WarmupController::progressChanged, this, [&] {
        if (!w.progress().phase.isEmpty() && (phases.isEmpty() || phases.last() != w.progress().phase))
            phases << w.progress().phase;
    });
    QSignalSpy finished(&w, &WarmupController::finished);
    QString error;
    QVERIFY2(w.start(false, fixtureGame(QStringLiteral("Signal Garden")), &error), qPrintable(error));
    QCOMPARE(m_gate->owner(), ProcessGate::Owner::Warmup);
    QVERIFY2(finished.wait(20000), qPrintable(QStringLiteral("state %1 phase %2 done %3 stderr %4").arg(int(w.state())).arg(w.progress().phase).arg(w.progress().done).arg(w.stderrTail().join(QLatin1Char('|')))));
    QCOMPARE(w.state(), WarmupController::State::Finished);
    QCOMPARE(phases, WarmupController::phases());
    QCOMPARE(w.progress().targets, 3120 + 96);
    QVERIFY(m_gate->isFree());
    const QList<WarmupRun> runs = m_settings->recentWarmups();
    QCOMPARE(runs.size(), 1);
    QCOMPARE(runs.first().result, WarmupRun::Result::Finished);
    QCOMPARE(runs.first().titleId, QStringLiteral("NorthwindInteractive.SignalGarden"));
    QVERIFY(runs.first().done > 3000);
    // what a pass leaves is what it failed to build: the fake fails a random pipeline every so often
    QCOMPARE(runs.first().left, runs.first().failed);
    // the pass is over, so no checkpoint offers to continue it: only the builds it could not make are
    // left for a later pass
    QVERIFY(!m_settings->warmupInFlight().has_value());
    QCOMPARE(WarmupController::resumable(runs, m_settings->warmupInFlight(), runs.first().titleId, QString(), {}).has_value(),
             runs.first().left > 0);
}

void TestControllers::warmupFailureKeepsWhatItBuilt()
{
    qputenv("FAKE_XSEMU_SCENARIO", "warmup_fail");
    WarmupController w(*m_settings, *m_gate);
    QSignalSpy finished(&w, &WarmupController::finished);
    QVERIFY(w.start(false, fixtureGame(QStringLiteral("Signal Garden"))));
    QVERIFY2(finished.wait(20000), qPrintable(w.stderrTail().join(QLatin1Char('|'))));
    QCOMPARE(w.state(), WarmupController::State::Failed);
    const WarmupRun run = *w.lastRun();
    // a crash has no done line: what the pass built is what its last progress line said, and what it
    // left is unknown rather than zero, so the page cannot claim a count it does not have
    QVERIFY2(run.done > 0, qPrintable(QStringLiteral("done %1").arg(run.done)));
    QCOMPARE(run.left, qint64(-1));
    QVERIFY(run.message.contains(QStringLiteral("driver compile")));
    // a failed pass left a record the Warm-up page can offer Continue from
    const auto resume = WarmupController::resumable(m_settings->recentWarmups(), m_settings->warmupInFlight(),
                                                   run.titleId, QString(), {});
    QVERIFY(resume.has_value());
    QCOMPARE(resume->built, qint64(-1)); // a crash has no build count, only the phase it reached
    QVERIFY(!resume->full);
    // and the launcher is usable again: the gate is free for Play or another pass
    QVERIFY(m_gate->isFree());
}

void TestControllers::warmupContinueBuildsOnlyWhatIsLeft()
{
    // the cache the fake keeps its built count in, so it can go on from an earlier pass as the real
    // emulator's driver blobs do
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("XCL_DXIL_CACHE", cache.path().toUtf8());
    const auto restoreCache = qScopeGuard([] { qunsetenv("XCL_DXIL_CACHE"); });
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    qint64 firstTargets = 0;
    qint64 builtFirst = 0;
    {
        qputenv("FAKE_XSEMU_SCENARIO", "warmup_fail");
        WarmupController w(*m_settings, *m_gate);
        QSignalSpy finished(&w, &WarmupController::finished);
        QVERIFY(w.start(false, game));
        QVERIFY2(finished.wait(20000), qPrintable(w.stderrTail().join(QLatin1Char('|'))));
        QCOMPARE(w.state(), WarmupController::State::Failed);
        firstTargets = w.progress().targets;
        builtFirst = w.lastRun() ? w.lastRun()->done : 0;
        QVERIFY(firstTargets > 0);
        QVERIFY(builtFirst > 0);
        QVERIFY(builtFirst < firstTargets);
    }
    const auto resume = WarmupController::resumable(m_settings->recentWarmups(), m_settings->warmupInFlight(), game.titleId(), QString(), {});
    QVERIFY(resume.has_value());
    qputenv("FAKE_XSEMU_SCENARIO", "ok");
    {
        WarmupController w(*m_settings, *m_gate);
        QSignalSpy finished(&w, &WarmupController::finished);
        QSignalSpy progress(&w, &WarmupController::progressChanged);
        QVERIFY(w.start(resume->full, game));
        QVERIFY2(finished.wait(20000), qPrintable(w.stderrTail().join(QLatin1Char('|'))));
        QCOMPARE(w.state(), WarmupController::State::Finished);
        // the second pass is offered only what the first one did not build
        const qint64 left = firstTargets - builtFirst;
        QVERIFY2(qAbs(w.progress().targets - left) <= 200,
                 qPrintable(QStringLiteral("first pass %1, built %2, so about %3 left; the second pass took %4").arg(firstTargets).arg(builtFirst).arg(left).arg(w.progress().targets)));
        QVERIFY(w.progress().targets < firstTargets / 2);
        QVERIFY(w.lastRun()->left >= 0);
    }
}

void TestControllers::warmupFinishedWithLeftoversIsNotAFailure()
{
    // exit code 1 says some builds failed, not that the pass did not run: the game builds those when
    // it needs them, and Continue goes on with them
    qputenv("FAKE_XSEMU_SCENARIO", "warmup_partial");
    WarmupController w(*m_settings, *m_gate);
    QSignalSpy finished(&w, &WarmupController::finished);
    QVERIFY(w.start(false, fixtureGame(QStringLiteral("Signal Garden"))));
    QVERIFY2(finished.wait(20000), qPrintable(w.stderrTail().join(QLatin1Char('|'))));
    QCOMPARE(w.state(), WarmupController::State::Finished);
    const WarmupRun run = *w.lastRun();
    QCOMPARE(run.exitCode, 1);
    QVERIFY(run.failed > 0);
    QVERIFY(run.left > 0);
    QCOMPARE(m_settings->recentWarmups().first().result, WarmupRun::Result::Finished);
    // the pass went through everything, but the builds it could not make are still there to try again
    const auto resume = WarmupController::resumable(m_settings->recentWarmups(), m_settings->warmupInFlight(), run.titleId, QString(), {});
    QVERIFY(resume.has_value());
    QCOMPARE(resume->left, run.left);
}

void TestControllers::warmupResumeSurvivesTheLauncherClosing()
{
    // the launcher closing mid-pass kills the tree and never sees the result: the checkpoint it wrote
    // while the pass ran is what offers Continue next time
    qputenv("FAKE_XSEMU_TICK_MS", "40");
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    {
        WarmupController w(*m_settings, *m_gate);
        QVERIFY(w.start(false, game));
        QTRY_VERIFY_WITH_TIMEOUT(w.progress().phase == QLatin1String("bound") && w.progress().passDone > 100, 10000);
    }
    qputenv("FAKE_XSEMU_TICK_MS", "5");
    m_gate->release(ProcessGate::Owner::Warmup); // the launcher that held it is gone too
    QVERIFY(m_settings->recentWarmups().isEmpty());
    const auto pass = m_settings->warmupInFlight();
    QVERIFY2(pass.has_value(), "a pass the launcher did not see the end of leaves a checkpoint");
    QCOMPARE(pass->titleId, game.titleId());
    QVERIFY(!pass->phase.isEmpty());
    QVERIFY(!pass->full);
    // and it is what Continue runs, before any recorded run: the phase it had reached, and no count,
    // because progress counts pipelines the pass dealt with rather than pipelines it built
    const auto resume = WarmupController::resumable(m_settings->recentWarmups(), m_settings->warmupInFlight(), game.titleId(), QString(), {});
    QVERIFY(resume.has_value());
    QCOMPARE(resume->built, qint64(-1));
    QCOMPARE(resume->phase, pass->phase);
    // a pass that runs to its end drops it
    {
        WarmupController w(*m_settings, *m_gate);
        QSignalSpy finished(&w, &WarmupController::finished);
        QVERIFY(w.start(resume->full, game));
        QVERIFY2(finished.wait(20000), qPrintable(w.stderrTail().join(QLatin1Char('|'))));
    }
    QVERIFY(!m_settings->warmupInFlight().has_value());
}

void TestControllers::warmupCancel()
{
    qputenv("FAKE_XSEMU_TICK_MS", "40");
    WarmupController w(*m_settings, *m_gate);
    QSignalSpy progress(&w, &WarmupController::progressChanged);
    QSignalSpy finished(&w, &WarmupController::finished);
    QVERIFY(w.start(true, {}));
    QVERIFY(progress.wait(5000));
    w.cancel();
    QVERIFY(w.cancelRequested());
    QVERIFY(finished.wait(10000));
    QCOMPARE(w.state(), WarmupController::State::Cancelled);
    QVERIFY(w.doneLine().has_value());
    QVERIFY(w.doneLine()->cancelled);
    QVERIFY(w.progress().full);
    qputenv("FAKE_XSEMU_TICK_MS", "5");
}

void TestControllers::warmupFailure()
{
    qputenv("FAKE_XSEMU_SCENARIO", "warmup_fail");
    WarmupController w(*m_settings, *m_gate);
    QSignalSpy finished(&w, &WarmupController::finished);
    QVERIFY(w.start(false, {}));
    QVERIFY(finished.wait(20000));
    QCOMPARE(w.state(), WarmupController::State::Failed);
    QCOMPARE(w.lastRun()->exitCode, 3);
    QVERIFY2(w.lastRun()->message.contains(QStringLiteral("driver compile")), qPrintable(w.lastRun()->message));
}

void TestControllers::warmupRefused()
{
    qputenv("FAKE_XSEMU_SCENARIO", "warmup_refuse");
    WarmupController w(*m_settings, *m_gate);
    QSignalSpy finished(&w, &WarmupController::finished);
    QVERIFY(w.start(false, {}));
    QVERIFY(finished.wait(10000));
    QCOMPARE(w.state(), WarmupController::State::Failed);
    QCOMPARE(w.lastRun()->exitCode, 3);
    QCOMPARE(w.lastRun()->message, QStringLiteral("another XSEmu process is running (XSEmu.exe 1234)"));
}

void TestControllers::gameRunPauseResumeStop()
{
    EmulatorController emu(*m_settings, *m_gate);
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    QVERIFY(emu.checkLaunch(game).ok());
    QSignalSpy states(&emu, &EmulatorController::stateChanged);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QString error;
    QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
    QCOMPARE(emu.state(), EmulatorController::State::Booting);
    QCOMPARE(TitleConfig(Paths::xclToml(game.titleId())).value(QStringLiteral("device_type")).toString(), QStringLiteral("lockhart"));
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Running, 10000);
    QVERIFY(emu.hello().has_value());
    QCOMPARE(emu.hello()->proto, 1);
    QTRY_VERIFY_WITH_TIMEOUT(emu.stats().fps.has_value(), 5000);
    QVERIFY(emu.stats().ramFreeMb.has_value());

    emu.pause();
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Paused, 5000);
    QVERIFY(m_gate->ownerPaused());
    QTRY_VERIFY_WITH_TIMEOUT(emu.stats().heldBytes > 0, 5000);
    emu.resume();
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Running, 5000);
    // each protocol stats message is one sample; an overlay toggle is not a new one
    QVERIFY(emu.stats().sample > 0);
    const quint64 before = emu.stats().sample;
    emu.setOverlay(true);
    QCOMPARE(emu.stats().sample, before);
    QTRY_VERIFY_WITH_TIMEOUT(emu.stats().sample > before, 5000);
    emu.stop();
    QCOMPARE(emu.state(), EmulatorController::State::Stopping);
    QVERIFY(exited.wait(10000));
    const auto info = exited.first().first().value<EmulatorController::ExitInfo>();
    QCOMPARE(info.kind, EmulatorController::ExitInfo::Kind::Stopped);
    QVERIFY(info.sawExitLine);
    QVERIFY(!info.killed);
    QCOMPARE(emu.state(), EmulatorController::State::Idle);
    QVERIFY(m_gate->isFree());
    QVERIFY(m_settings->lastPlayed(game.titleId()).isValid());
}

// protocol v2: every value the Core reports changed lands in the game's settings file, and the next run
// starts with it (fake-xsemu's "settings" scenario reads --settings back into its values)
void TestControllers::coreSettingsAreKeptPerGame()
{
    qputenv("FAKE_XSEMU_SCENARIO", "settings");
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    const Game other = fixtureGame(QStringLiteral("Coastline Drive"));
    const QString file = Paths::coreSettingsToml(game.titleId());
    QVERIFY(!QFileInfo::exists(file));
    EmulatorController emu(*m_settings, *m_gate);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QSignalSpy refused(&emu, &EmulatorController::coreSettingError);
    QString error;
    QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(emu.coreSettingsSchema().size(), 4, 10000);
    QCOMPARE(emu.hello()->proto, 2);
    QCOMPARE(emu.coreSettingsSchema().first().id, QStringLiteral("present.vsync"));
    QCOMPARE(emu.coreSettingValues().value(QStringLiteral("present.frame_cap")), QJsonValue(0));

    // the player turns vsync off in the overlay
    QTRY_COMPARE_WITH_TIMEOUT(TitleConfig(file).value(QStringLiteral("present.vsync")), QVariant(false), 10000);
    QCOMPARE(emu.coreSettingValues().value(QStringLiteral("present.vsync")), QJsonValue(false));
    // the launcher sets a frame cap past the range: the Core clamps it, and the clamped value is kept
    emu.setCoreSetting(QStringLiteral("present.frame_cap"), 500);
    QTRY_COMPARE_WITH_TIMEOUT(TitleConfig(file).value(QStringLiteral("present.frame_cap")), QVariant(qlonglong(360)), 5000);
    QCOMPARE(emu.coreSettingValues().value(QStringLiteral("present.frame_cap")), QJsonValue(360));
    emu.setCoreSetting(QStringLiteral("overlay.corner"), QStringLiteral("right"));
    QTRY_COMPARE_WITH_TIMEOUT(TitleConfig(file).value(QStringLiteral("overlay.corner")), QVariant(QStringLiteral("right")), 5000);
    // a setting the Core does not have is refused, and nothing is saved
    emu.setCoreSetting(QStringLiteral("present.nope"), 1);
    QVERIFY(refused.wait(5000));
    QCOMPARE(refused.first().at(0).toString(), QStringLiteral("present.nope"));
    QCOMPARE(refused.first().at(1).toString(), QStringLiteral("no setting is called present.nope"));
    QVERIFY(!TitleConfig(file).contains(QStringLiteral("present.nope")));
    QFile saved(file);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(saved.readAll()),
             QStringLiteral("\"console.profile\" = \"series_s\"\n\"present.vsync\" = false\n\"present.frame_cap\" = 360\n\"overlay.corner\" = \"right\"\n"));
    QVERIFY(!QFileInfo::exists(Paths::coreSettingsToml(other.titleId())));
    emu.stop();
    QVERIFY(exited.wait(10000));

    // the next run passes the file with --settings, and the Core starts with what was saved
    QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(emu.coreSettingsSchema().size(), 4, 10000);
    const QJsonObject values = emu.coreSettingValues();
    QCOMPARE(values.value(QStringLiteral("present.vsync")), QJsonValue(false));
    QCOMPARE(values.value(QStringLiteral("present.frame_cap")), QJsonValue(360));
    QCOMPARE(values.value(QStringLiteral("overlay.corner")), QJsonValue(QStringLiteral("right")));
    emu.stop();
    QVERIFY(exited.wait(10000));
}

// The game's Console choice reaches the Core as console.profile in its settings file; a Series X
// picked in F3 becomes the game's Console choice, so the next launch starts as Series X again
void TestControllers::consoleChoiceAndF3AgreeOnTheCoresConsole()
{
    qputenv("FAKE_XSEMU_SCENARIO", "settings");
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    const QString id = game.titleId();
    const QString file = Paths::coreSettingsToml(id);
    const QString profile = QLatin1String(LaunchConfig::kConsoleProfile);
    EmulatorController emu(*m_settings, *m_gate);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QString error;
    const auto run = [&](const char* device, const char* choice) {
        QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(emu.coreSettingsSchema().size(), 4, 10000);
        QCOMPARE(emu.hello()->deviceType, QLatin1String(device));
        QCOMPARE(emu.coreSettingValues().value(profile), QJsonValue(QLatin1String(choice)));
        QCOMPARE(TitleConfig(file).value(profile), QVariant(QLatin1String(choice)));
    };
    const auto stop = [&] {
        emu.stop();
        QVERIFY(exited.wait(10000));
    };

    // Game details: this game is a Series X
    m_settings->setGameOverride(id, QStringLiteral("device_type"), QStringLiteral("anaconda"));
    run("anaconda", "series_x");
    if (QTest::currentTestFailed())
        return;
    stop();
    if (QTest::currentTestFailed())
        return;

    // back to Series S on Game details while nothing runs: the next launch rewrites the file
    m_settings->setGameOverride(id, QStringLiteral("device_type"), QStringLiteral("lockhart"));
    run("lockhart", "series_s");
    if (QTest::currentTestFailed())
        return;
    // F3 picks Series X (a restart setting): saved in the file and in the game's Console choice
    emu.setCoreSetting(profile, QStringLiteral("series_x"));
    QTRY_COMPARE_WITH_TIMEOUT(TitleConfig(file).value(profile), QVariant(QStringLiteral("series_x")), 5000);
    QCOMPARE(m_settings->gameOverrides(id).value(QStringLiteral("device_type")).toString(), QStringLiteral("anaconda"));
    QCOMPARE(LaunchConfig::chosenDeviceType(*m_settings, id), QStringLiteral("anaconda"));
    stop();
    if (QTest::currentTestFailed())
        return;

    // the next launch keeps what F3 picked instead of reverting it
    run("anaconda", "series_x");
    if (QTest::currentTestFailed())
        return;
    stop();
    if (QTest::currentTestFailed())
        return;
}

// A hand-edited [console] table outvotes the line the launcher writes: the Core's hello names another
// console than the game's Console choice, and the run's log says where to look
void TestControllers::aConsoleTheCoreDidNotTakeIsLogged()
{
    qputenv("FAKE_XSEMU_SCENARIO", "settings");
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    const QString file = Paths::coreSettingsToml(game.titleId());
    QVERIFY(QDir().mkpath(QFileInfo(file).absolutePath()));
    QFile f(file);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("[console]\nprofile = \"series_x\"\n");
    f.close();
    EmulatorController emu(*m_settings, *m_gate);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QSignalSpy logged(&emu, &EmulatorController::logLine);
    QString error;
    QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(emu.hello().has_value(), 10000);
    QCOMPARE(emu.hello()->deviceType, QStringLiteral("anaconda"));
    QCOMPARE(TitleConfig(file).value(QLatin1String(LaunchConfig::kConsoleProfile)), QVariant(QStringLiteral("series_s")));
    const auto mismatch = [&logged] {
        for (const QList<QVariant>& line : logged) {
            if (line.first().toString().startsWith(QLatin1String("XSEmu Core started as Series X, not the Series S")))
                return true;
        }
        return false;
    };
    QVERIFY(mismatch());
    emu.stop();
    QVERIFY(exited.wait(10000));
}

// fake-xsemu writes the XCL_* environment it was started with (FAKE_XSEMU_ENV_DUMP); the warm-up must
// see exactly what Play sees, or it fills a shader cache generation the game never reads
void TestControllers::playAndWarmupShareTheRunEnvironment()
{
    const QString dumps = m_dir->filePath(QStringLiteral("env"));
    QVERIFY(QDir().mkpath(dumps));
    qputenv("FAKE_XSEMU_ENV_DUMP", dumps.toUtf8());
    const auto cleanup = qScopeGuard([] { qunsetenv("FAKE_XSEMU_ENV_DUMP"); });
    const auto read = [&dumps](const QString& mode) {
        QFile f(QDir(dumps).filePath(mode + QStringLiteral(".env")));
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).split(QLatin1Char('\n')) : QStringList();
    };
    const auto runBoth = [&](const Game& game) {
        QFile::remove(QDir(dumps).filePath(QStringLiteral("warm-up.env")));
        QFile::remove(QDir(dumps).filePath(QStringLiteral("run.env")));
        WarmupController warmup(*m_settings, *m_gate);
        QSignalSpy finished(&warmup, &WarmupController::finished);
        QString error;
        QVERIFY2(warmup.start(false, game, &error), qPrintable(error));
        QVERIFY(finished.wait(20000));
        EmulatorController emu(*m_settings, *m_gate);
        QSignalSpy exited(&emu, &EmulatorController::exited);
        QVERIFY2(emu.start(game, 0, &error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(emu.state(), EmulatorController::State::Running, 10000);
        emu.stop();
        QVERIFY(exited.wait(10000));
    };

    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    runBoth(garden);
    const QString defaults = LaunchConfig::profileIdentity(*m_settings, garden.titleId());
    QCOMPARE(m_settings->recentWarmups().first().profile, defaults);
    const QStringList played = read(QStringLiteral("run"));
    QCOMPARE(read(QStringLiteral("warm-up")), played);
    for (const QString& line : AppSettings::defaultRunProfile())
        QVERIFY2(played.contains(line), qPrintable(line));
    QVERIFY(played.contains(QStringLiteral("XCL_NETWORK=0")));

    // the game's own profile replaces the global one in both
    m_settings->setGameOverride(garden.titleId(), QStringLiteral("runProfile"), QStringList{QStringLiteral("XCL_LOOP_GUARD=4096")});
    QVERIFY(LaunchConfig::profileIdentity(*m_settings, garden.titleId()) != defaults);
    runBoth(garden);
    QCOMPARE(m_settings->recentWarmups().first().profile, LaunchConfig::profileIdentity(*m_settings, garden.titleId()));
    const QStringList own = read(QStringLiteral("run"));
    QCOMPARE(read(QStringLiteral("warm-up")), own);
    QVERIFY(own.contains(QStringLiteral("XCL_LOOP_GUARD=4096")));
    QVERIFY(!own.contains(QStringLiteral("XCL_SHADER_BACKEND=dxil")));
}

void TestControllers::gameCrash()
{
    qputenv("FAKE_XSEMU_SCENARIO", "crash");
    EmulatorController emu(*m_settings, *m_gate);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QVERIFY(emu.start(fixtureGame(QStringLiteral("Coastline Drive"))));
    QVERIFY(exited.wait(15000));
    const auto info = exited.first().first().value<EmulatorController::ExitInfo>();
    QCOMPARE(info.kind, EmulatorController::ExitInfo::Kind::Crash);
    QVERIFY(info.message.contains(QStringLiteral("ACCESS_VIOLATION")));
}

void TestControllers::gameFilesMissing()
{
    EmulatorController emu(*m_settings, *m_gate);
    const Game noExe = fixtureGame(QStringLiteral("Tide Pools"));
    const auto check = emu.checkLaunch(noExe);
    QCOMPARE(check.problem, EmulatorController::LaunchCheck::Problem::GameFilesMissing);
    QVERIFY(check.reason.contains(QStringLiteral("TidePools.exe")));
    QVERIFY(!emu.start(noExe));

    qputenv("FAKE_XSEMU_SCENARIO", "files_missing");
    QSignalSpy exited(&emu, &EmulatorController::exited);
    QVERIFY(emu.start(fixtureGame(QStringLiteral("Signal Garden"))));
    QVERIFY(exited.wait(10000));
    const auto info = exited.first().first().value<EmulatorController::ExitInfo>();
    QCOMPARE(info.kind, EmulatorController::ExitInfo::Kind::Error);
    QCOMPARE(info.exitCode, 2);
    QVERIFY(info.message.contains(QStringLiteral("game files missing")));
}

void TestControllers::oneProcessAtATime()
{
    m_settings->setLaunchNeedMb(1 << 30);
    EmulatorController emu(*m_settings, *m_gate);
    const auto ram = emu.checkLaunch(fixtureGame(QStringLiteral("Signal Garden")));
    QVERIFY2(ram.problem == EmulatorController::LaunchCheck::Problem::NotEnoughRam,
             qPrintable(QStringLiteral("problem %1 need %2 free %3 setting %4: %5").arg(int(ram.problem)).arg(ram.needMb).arg(ram.freeMb).arg(m_settings->launchNeedMb()).arg(ram.reason)));
    QVERIFY(ram.needMb > ram.freeMb);
    m_settings->setLaunchNeedMb(0);

    WarmupController w(*m_settings, *m_gate);
    QVERIFY(emu.start(fixtureGame(QStringLiteral("Signal Garden"))));
    QString error;
    QVERIFY(!w.start(false, {}, &error));
    QVERIFY2(error.contains(QStringLiteral("Stop it to warm up")), qPrintable(error));
    QCOMPARE(emu.checkLaunch(fixtureGame(QStringLiteral("Coastline Drive"))).problem, EmulatorController::LaunchCheck::Problem::Busy);
    QSignalSpy exited(&emu, &EmulatorController::exited);
    m_gate->stopOwner();
    QVERIFY(exited.wait(10000));
    QVERIFY(m_gate->isFree());
    QVERIFY(w.checkStart().isEmpty());
}

void TestControllers::emulatorTooOldIsNeverStarted()
{
    QVERIFY(EmulatorBuild::speaksProtocol(QStringLiteral("XSEmu 0.9.0"), QStringLiteral("run [--control-pipe <name>] ... warm-up [--progress-json]")));
    QVERIFY(!EmulatorBuild::speaksProtocol(QStringLiteral("xcl 0.1.0"), QStringLiteral("--control-pipe --progress-json")));
    QVERIFY(!EmulatorBuild::speaksProtocol(QStringLiteral("XSEmu 0.8.0"), QStringLiteral("run <game folder>")));
    const EmulatorBuild fake = EmulatorBuild::probe(QStringLiteral(XSEMU_FAKE_EMULATOR_PATH));
    QVERIFY2(fake.capable, qPrintable(fake.version));
#ifdef Q_OS_WIN
    QSKIP("the old emulator stand-in is a shell script");
#else
    // an older xcl: answers --version and --help, and would start the game for anything else
    const QString started = m_dir->filePath(QStringLiteral("started"));
    const QString old = m_dir->filePath(QStringLiteral("xcl.exe"));
    QFile script(old);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write(QStringLiteral("#!/bin/sh\ncase \"$1\" in\n--version) echo 'xcl 0.1.0' ;;\n--help) echo 'usage: xcl run <game folder>' ;;\n*) touch '%1' ;;\nesac\n").arg(started).toUtf8());
    script.close();
    script.setPermissions(script.permissions() | QFileDevice::ExeOwner);
    const QByteArray saved = qgetenv("XSEMU_EMULATOR");
    qputenv("XSEMU_EMULATOR", old.toUtf8());

    const EmulatorBuild build = EmulatorBuild::probe(old);
    QVERIFY(build.found);
    QCOMPARE(build.version, QStringLiteral("xcl 0.1.0"));
    QVERIFY(!build.capable);
    EmulatorController emu(*m_settings, *m_gate);
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    const auto check = emu.checkLaunch(game);
    QCOMPARE(check.problem, EmulatorController::LaunchCheck::Problem::EmulatorTooOld);
    QVERIFY2(check.reason.contains(QStringLiteral("too old")), qPrintable(check.reason));
    QString error;
    QVERIFY(!emu.start(game, 0, &error));
    WarmupController w(*m_settings, *m_gate);
    QVERIFY2(w.checkStart(game).contains(QStringLiteral("too old")), qPrintable(w.checkStart(game)));
    QVERIFY(!w.start(false, game, &error));
    QTest::qWait(200);
    QVERIFY(!QFile::exists(started));
    QVERIFY(m_gate->isFree());
    qputenv("XSEMU_EMULATOR", saved);
#endif
}

// A runner that declares no shader pre-cache refuses a warm-up with that capability's own sentence,
// which is also what the disabled "Precaching unsupported" control shows; the words live in one place.
void TestControllers::aRunnerWithoutPrecacheSaysSo()
{
    const QString id = QStringLiteral("larp");
    const RunnerSpec* spec = Runners::find(id);
    QVERIFY(spec);
    QVERIFY2(!spec->supportsPrecache(), qPrintable(spec->id));
    installFakeRunner(id);
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    RunnerManager runners;
    WarmupController w(*m_settings, *m_gate);
    w.setRunners(&runners);
    QCOMPARE(w.runnerFor(game)->id, id);
    QCOMPARE(w.checkStart(game), spec->precacheUnsupportedReason());
    QString error;
    QVERIFY(!w.start(false, game, &error));
    QCOMPARE(error, spec->precacheUnsupportedReason());
    QVERIFY(m_gate->isFree());
}

// The Windows 10 Direct3D 12 gate covers the warm-up too: a pre-cache runs the same program and would
// fail in its first pipeline compile, so it refuses with the launch refusal's own sentence.
void TestControllers::warmupRefusesWithoutTheRuntime()
{
    const QString id = QStringLiteral("victory-lite");
    const RunnerSpec* spec = Runners::find(id);
    QVERIFY(spec);
    QCOMPARE(spec->runtimeFile, QStringLiteral("D3D12/D3D12Core.dll"));
    installFakeRunner(id);
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    RunnerManager runners;
    WarmupController w(*m_settings, *m_gate);
    w.setRunners(&runners);
    QVERIFY2(w.checkStart(game).isEmpty(), qPrintable(w.checkStart(game)));

    qputenv("XSEMU_WINDOWS_BUILD", "19045");
    const auto unset = qScopeGuard([] { qunsetenv("XSEMU_WINDOWS_BUILD"); });
    const QString why = w.checkStart(game);
    QVERIFY2(why.contains(QStringLiteral("Windows 10")) && why.contains(QStringLiteral("D3D12Core.dll")), qPrintable(why));
    QString error;
    QVERIFY(!w.start(false, game, &error));
    QCOMPARE(error, why);
    QVERIFY(m_gate->isFree());
}

// The refusal's sentence is the runtime problem plus one closing line; the problem's own hint already
// ends in a period, so the joined text must not show two.
void TestControllers::launchRefusalForTheMissingRuntimeReadsOnce()
{
    const QString id = QStringLiteral("victory-lite");
    const RunnerSpec* spec = Runners::find(id);
    QVERIFY(spec);
    installFakeRunner(id);
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    RunnerManager runners;
    EmulatorController emu(*m_settings, *m_gate);
    emu.setRunners(&runners);

    qputenv("XSEMU_WINDOWS_BUILD", "19045");
    const auto unset = qScopeGuard([] { qunsetenv("XSEMU_WINDOWS_BUILD"); });
    const auto check = emu.checkLaunch(game);
    QCOMPARE(check.problem, EmulatorController::LaunchCheck::Problem::RunnerRuntimeMissing);
    QCOMPARE(check.reason, spec->runtimeProblem() + QStringLiteral(" Nothing was started."));
    QVERIFY2(!check.reason.contains(QStringLiteral("..")), qPrintable(check.reason));
    QString error;
    QVERIFY(!emu.start(game, 0, &error));
    QCOMPARE(error, check.reason);
    QVERIFY(m_gate->isFree());
}

// larp 2026.12.05 shipped an empty shader-replace folder: the catalog lists it in brokenVersions, so a
// copy at it is refused until it is updated, and the first run of the new version empties the cache
// folders clearOnVersionChange names (what the old version made) and nothing else.
void TestControllers::aBrokenVersionMustUpdateAndANewVersionEmptiesItsCaches()
{
    const QString id = QStringLiteral("larp");
    const RunnerSpec* spec = Runners::find(id);
    QVERIFY(spec);
    const QString broken = QStringLiteral("2026.12.05");
    QVERIFY(spec->isBrokenVersion(broken));
    QVERIFY(!spec->isBrokenVersion(spec->pinnedVersion()));
    installFakeRunner(id, broken);
    const QDir dir(spec->dataDir());
    const auto seed = [&dir](const QString& file) {
        QVERIFY(dir.mkpath(QFileInfo(dir.filePath(file)).path()));
        QFile f(dir.filePath(file));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("made by an earlier version\n");
    };
    const QStringList cleared = {QStringLiteral("cache/shaders/0a/translation"), QStringLiteral("cache/pipelines/blobs/ab/blob")};
    const QStringList kept = {QStringLiteral("cache/dstorage/decoded"), QStringLiteral("cache/images/patched"), QStringLiteral("data/settings")};
    for (const QString& file : cleared + kept)
        seed(file);

    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    RunnerManager runners;
    const RunnerManager::Status st = runners.status(id);
    QCOMPARE(st.state, RunnerManager::State::UpdateAvailable);
    QVERIFY(st.mustUpdate);
    QCOMPARE(st.updateVersion, spec->pinnedVersion());
    QVERIFY(runners.isRunnable(id));
    EmulatorController emu(*m_settings, *m_gate);
    emu.setRunners(&runners);
    const auto check = emu.checkLaunch(game);
    QCOMPARE(check.problem, EmulatorController::LaunchCheck::Problem::RunnerMustUpdate);
    QVERIFY2(check.reason.contains(broken) && check.reason.contains(spec->pinnedVersion()), qPrintable(check.reason));
    QString error;
    QVERIFY(!emu.start(game, 0, &error));
    QCOMPARE(error, check.reason);
    QVERIFY(m_gate->isFree());
    WarmupController w(*m_settings, *m_gate);
    w.setRunners(&runners);
    QCOMPARE(w.checkStart(game), check.reason);
    for (const QString& file : cleared + kept)
        QVERIFY2(QFileInfo::exists(dir.filePath(file)), qPrintable(file)); // nothing is touched by a refusal

    // the stand-in ends its run at once: the clear happens before the program starts, and larp's stop
    // would otherwise wait out its 10 s grace on Windows
    qputenv("FAKE_XSEMU_SCENARIO", "files_missing");
    const auto play = [&] {
        QSignalSpy exited(&emu, &EmulatorController::exited);
        QString why;
        QVERIFY2(emu.start(game, 0, &why), qPrintable(why));
        QVERIFY(exited.wait(15000));
        QTRY_VERIFY_WITH_TIMEOUT(m_gate->isFree(), 15000);
    };
    installFakeRunner(id); // updated to the pin
    QVERIFY(!runners.status(id).mustUpdate);
    QVERIFY(emu.checkLaunch(game).ok());
    play();
    for (const QString& file : cleared)
        QVERIFY2(!QFileInfo::exists(dir.filePath(file)), qPrintable(file));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("cache/shaders"))));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("cache/pipelines"))));
    for (const QString& file : kept)
        QVERIFY2(QFileInfo::exists(dir.filePath(file)), qPrintable(file));
    QFile marker(dir.filePath(QStringLiteral("caches-version")));
    QVERIFY(marker.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(marker.readAll()).trimmed(), spec->pinnedVersion());
    marker.close();

    // the next run of the same version keeps what the first one made
    for (const QString& file : cleared)
        seed(file);
    play();
    for (const QString& file : cleared)
        QVERIFY2(QFileInfo::exists(dir.filePath(file)), qPrintable(file));
}

// A runner whose one pre-cache step builds the pipelines earlier runs recorded: with no book yet it
// finishes at once with its note, and with one it builds them.
void TestControllers::aRunnerPrecachesOnlyRecordedPipelines()
{
    const QByteArray oldBuild = qgetenv("XSEMU_WINDOWS_BUILD");
    const auto restore = qScopeGuard([&] {
        if (oldBuild.isEmpty())
            qunsetenv("XSEMU_WINDOWS_BUILD");
        else
            qputenv("XSEMU_WINDOWS_BUILD", oldBuild);
    });
    qputenv("XSEMU_WINDOWS_BUILD", "22000");
    const QString id = kRecordedOnly;
    installFakeRunner(id);
    const RunnerSpec* spec = Runners::find(id);
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_settings->setGameOverride(game.titleId(), QStringLiteral("runner"), id);
    RunnerManager runners;
    WarmupController warmup(*m_settings, *m_gate);
    warmup.setRunners(&runners);
    QString error;
    QSignalSpy finished(&warmup, &WarmupController::finished);
    QVERIFY2(warmup.start(false, game, &error), qPrintable(error));
    QCOMPARE(finished.count(), 1);
    QVERIFY(warmup.lastRun().has_value());
    QVERIFY(warmup.lastRun()->result == WarmupRun::Result::NothingToBuild);
    QVERIFY(warmup.lastRun()->message.startsWith(QStringLiteral("Play once")));

    const QString book = QDir(spec->resolvedCacheDir()).filePath(QStringLiteral("pipelines/known-pipelines.bin"));
    QVERIFY(QDir().mkpath(QFileInfo(book).absolutePath()));
    QFile file(book);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(QByteArray(1996, '\n')), 1996);
    file.close();

    const WarmupRun run = precache(id, game);
    QVERIFY2(run.result == WarmupRun::Result::Finished, qPrintable(run.message));
    QCOMPARE(run.done, 1996);
    QCOMPARE(run.total, 1996);
}

void TestControllers::busyMarkerBlocksPlayAndWarmup()
{
    const QString marker = m_dir->filePath(QStringLiteral("game-pending"));
    m_settings->setBusyMarker(marker);
#ifdef XSEMU_DEV_BUSY_MARKER
    QCOMPARE(m_settings->busyMarker(), marker);
    qputenv("XSEMU_BUSY_MARKER", "/elsewhere/marker");
    QCOMPARE(m_settings->busyMarker(), QStringLiteral("/elsewhere/marker"));
#else
    QVERIFY(m_settings->busyMarker().isEmpty());
    qputenv("XSEMU_BUSY_MARKER", marker.toUtf8());
    QVERIFY(m_settings->busyMarker().isEmpty());
#endif
    qunsetenv("XSEMU_BUSY_MARKER");
    m_gate->setBusyMarker(m_settings->busyMarker());

    EmulatorController emu(*m_settings, *m_gate);
    WarmupController w(*m_settings, *m_gate);
    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    QVERIFY(emu.checkLaunch(game).ok());
#ifdef XSEMU_DEV_BUSY_MARKER
    QSignalSpy changed(m_gate.get(), &ProcessGate::changed);
#endif
    QFile f(marker);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.close();
#ifdef XSEMU_DEV_BUSY_MARKER
    QVERIFY(changed.wait(3000));
    const auto check = emu.checkLaunch(game);
    QCOMPARE(check.problem, EmulatorController::LaunchCheck::Problem::OtherEmulatorRunning);
    QCOMPARE(check.marker, marker);
    QVERIFY2(check.reason.startsWith(QStringLiteral("Emulator busy")), qPrintable(check.reason));
    QVERIFY(w.checkStart(game).startsWith(QStringLiteral("Emulator busy")));
    QString error;
    QVERIFY(!emu.start(game, 0, &error));
    QVERIFY(!w.start(false, game, &error));
    QVERIFY(m_gate->isFree());
    QVERIFY(QFile::remove(marker));
    QVERIFY(changed.wait(3000));
#else
    m_gate->setBusyMarker(marker);
    QVERIFY(m_gate->busyMarker().isEmpty());
    QVERIFY(ProcessGate::externalFor(marker).marker.isEmpty());
#endif
    QVERIFY(emu.checkLaunch(game).ok());
    QVERIFY(w.checkStart(game).isEmpty());
}

void TestControllers::runningEmulatorProcessBlocks()
{
#ifdef Q_OS_WIN
    QSKIP("needs a long-running stand-in named xcl.exe");
#else
    const QString sleep = QStandardPaths::findExecutable(QStringLiteral("sleep"));
    if (sleep.isEmpty())
        QSKIP("no sleep binary");
    const QString xcl = m_dir->filePath(QStringLiteral("xcl.exe"));
    QVERIFY(QFile::copy(sleep, xcl));
    QSignalSpy changed(m_gate.get(), &ProcessGate::changed);
    QProcess p;
    p.start(xcl, {QStringLiteral("30")});
    QVERIFY(p.waitForStarted());
    EmulatorController emu(*m_settings, *m_gate);
    const auto check = emu.checkLaunch(fixtureGame(QStringLiteral("Signal Garden")));
    QCOMPARE(check.problem, EmulatorController::LaunchCheck::Problem::OtherEmulatorRunning);
    QVERIFY2(check.processes.contains(QStringLiteral("xcl.exe %1").arg(p.processId())), qPrintable(check.processes.join(QLatin1Char(','))));
    QVERIFY(changed.wait(3000));
    p.kill();
    p.waitForFinished();
    QVERIFY(emu.checkLaunch(fixtureGame(QStringLiteral("Signal Garden"))).ok());
#endif
}

QTEST_GUILESS_MAIN(TestControllers)
void TestControllers::probeChildIsNotAnotherEmulator()
{
    // The launcher's own XSEmu.exe --version child matches the names of another emulator; while it
    // answers, the gate stays free. The copies sit beside the fake so they find the same libraries.
    const QDir fakeDir = QFileInfo(QStringLiteral(XSEMU_FAKE_EMULATOR_PATH)).dir();
    const QString exe = fakeDir.filePath(QStringLiteral("XSEmu.exe"));
    const QString abandoned = fakeDir.filePath(QStringLiteral("XSEmu-abandoned.exe"));
    for (const QString& copy : {exe, abandoned}) {
        QFile::remove(copy);
        QVERIFY(QFile::copy(QStringLiteral(XSEMU_FAKE_EMULATOR_PATH), copy));
    }
    const auto removeCopies = qScopeGuard([exe, abandoned] {
        QFile::remove(exe);
        QFile::remove(abandoned);
    });
    qputenv("FAKE_XSEMU_VERSION_DELAY_MS", "1500");
    const auto unset = qScopeGuard([] { qunsetenv("FAKE_XSEMU_VERSION_DELAY_MS"); });

    QElapsedTimer clock;
    clock.start();
    std::future<EmulatorBuild> probe = std::async(std::launch::async, [exe] { return EmulatorBuild::probe(exe); });
    const auto answering = [&probe] { return probe.wait_for(std::chrono::seconds(0)) != std::future_status::ready; };
    QSignalSpy changed(m_gate.get(), &ProcessGate::changed);
    QTest::qWait(500);
    QVERIFY2(answering(), "the --version child should still be answering");
    QStringList seen;
    while (answering()) {
        seen << m_gate->external().processes;
        QTest::qWait(100);
    }
    const EmulatorBuild answer = probe.get();
    QVERIFY2(seen.isEmpty(), qPrintable(seen.join(QLatin1Char(','))));
    QVERIFY(clock.elapsed() >= 1500);
    QVERIFY2(answer.capable, qPrintable(answer.version));
    QCOMPARE(changed.count(), 0);
    QVERIFY(m_gate->isFree());

    // a launch starting while it asks abandons the question; nothing is kept, so it is asked again later
    std::atomic<bool> launched = false;
    clock.restart();
    probe = std::async(std::launch::async, [abandoned, &launched] { return EmulatorBuild::probe(abandoned, [&launched] { return launched.load(); }); });
    QTest::qWait(300);
    launched = true;
    const EmulatorBuild cut = probe.get();
    QVERIFY2(clock.elapsed() < 1200, qPrintable(QString::number(clock.elapsed())));
    QVERIFY(!cut.found);
    QVERIFY(!EmulatorBuild::cached(abandoned).found);
}

#include "tst_controllers.moc"
