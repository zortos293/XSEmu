// The in-game view end to end: MainWindow launches fake-xsemu through EmulatorController with
// --host-hwnd and --control-pipe, and the test drives it with real clicks on the game bar and the
// exit screens, plus the launcher's own F1/F3/F11/Esc keys. A third-party runner (fake-xsemu playing
// a stand-in runner) is never embedded: it keeps its own window and the floating bar follows it.
#include "DevFixtures.h"
#include "EmulatorController.h"
#include "LaunchConfig.h"
#include "GameOverrides.h"
#include "Library.h"
#include "Paths.h"
#include "Runner.h"
#include "RunnerCatalog.h"
#include "RunnerManager.h"
#include "app/Services.h"
#include "shell/FloatingBar.h"
#include "shell/InGameView.h"
#include "pages/FirstLaunchPage.h"
#include "pages/GameDetailsPage.h"
#include "pages/GameSettingsPage.h"
#include "pages/RunsWithPicker.h"
#include "shell/LaunchErrors.h"
#include "pages/SettingsPage.h"
#include "shell/MainWindow.h"
#include "theme/Theme.h"
#include "TitleConfig.h"
#include "widgets/Badge.h"
#include "widgets/GameHero.h"
#include "widgets/Button.h"
#include "widgets/SegmentedControl.h"
#include "widgets/Text.h"
#include "widgets/Toggle.h"
#include "widgets/SearchBox.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGridLayout>
#include <QJsonArray>
#include <QLineEdit>
#include <QMap>
#include <QRegularExpression>
#include <QScrollArea>
#include <QShortcut>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPixmap>
#include <QVBoxLayout>
#include <QLabel>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using State = EmulatorController::State;

class TestInGame : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void init();
    void cleanup();
    void playPauseOverlayFullscreenBack();
    void stopReturnsToLibrary();
    void runnerKeepsItsOwnWindow();
    void crashScreen_data();
    void crashScreen();
    void xsemuWarmupIsOnByDefault();
    void xsemuWarmupTurnedOffOffersNothing();
    void theSettingsSwitchTurnsThePlayOfferOff();
    void playChecksFirstWithoutACount();
    void aStoppedCheckIsAskedAgain();
    void aPlayWaitingOnAStoppedCheckDoesNothing();
    void warmupFailureOffersContinueAndPlay();
    void playOffersAWarmUpWhileTheRecordHoldsUnwarmedPipelines();
    void consolePinnedForAOneConsoleRunner();
    void actionBarFitsTheSmallestWindow();
    void aCompactButtonKeepsItsLabelInTheTooltip();
    void qualityPresetsShowAndApply();
    void shippedDesignSurfaces();
    void longHeroNameKeepsItsActionsInside();
    void qualityPresetsOffWithoutCore();
    void runnerChoicesArePerGame();
    void overrideRowsFollowTheRunner();
    void runnerSwitchesArePerGame();
    void coreSettingsArePerGame();
    void gameSettingsOpensFromDetailsWithItsSummary();
    void categoriesCountTheRowsAndSearchFindsLaunchVariables();
    void modifiedOnlyListsChangesAndResetAllAsksFirst();
    void aRunnerChangeSaysWhatCarriedOver();
    void gameSettingsFitsTheSmallestWindow();

private:
    // A runner built in initTestCase from larp's entry, for what no kept runner has: no
    // switch or choice of its own, a pre-cache, and a line that says its window is up (fake-xsemu
    // plays it as kelvaroq, by its program's name)
    inline static const QString kStandIn = QStringLiteral("stand-in");
    QAbstractButton* button(const char* name) const;
    void click(const char* name);
    Game fixtureGame(const QString& title) const;
    QStringList settingCaptions() const;
    GameSettingsPage* openSettings(const Game& game);

    QTemporaryDir m_fixtures;
    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<Services> m_s;
    std::unique_ptr<MainWindow> m_w;
    GameList m_games;
};

void TestInGame::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    qputenv("XSEMU_EMULATOR", XSEMU_FAKE_EMULATOR_PATH);
    qputenv("FAKE_XSEMU_TICK_MS", "5");
    qputenv("XSEMU_RUNNERS_DIR", m_fixtures.filePath(QStringLiteral("runners")).toUtf8());
    RunnerCatalog catalog = RunnerCatalog::parse(RunnerCatalog::builtIn());
    QVERIFY2(catalog.usable(), qPrintable(catalog.error));
    RunnerSpec standIn;
    for (const RunnerSpec& r : std::as_const(catalog.runners)) {
        if (r.id == QLatin1String("larp"))
            standIn = r;
    }
    QVERIFY(!standIn.id.isEmpty());
    standIn.id = kStandIn;
    standIn.name = QStringLiteral("Stand-in fork");
    standIn.linuxBuild.support = RunnerSpec::LinuxSupport::Supported;
    standIn.executable = QStringLiteral("native/kelvaroq-engine.exe");
    standIn.windowReadyLine = QStringLiteral("presenting to a window");
    standIn.options.clear();
    standIn.settings.clear();
    standIn.setup.clear(); // larp's NVIDIA driver step is larp's own; the stand-in plays at once
    RunnerSpec::PrecacheStep precompile;
    precompile.args = QStringList{QStringLiteral("precompile")};
    precompile.parser = QStringLiteral("kelvaroq");
    precompile.cancel = RunnerSpec::PrecacheCancel::CloseStdin;
    precompile.label = QStringLiteral("Building pipelines");
    standIn.precache = {precompile};
    catalog.runners << standIn;
    catalog.order << standIn.id;
    Runners::useCatalog(catalog, RunnerCatalog::Source::BuiltIn, QDateTime::currentDateTimeUtc());
    QVERIFY(Runners::find(kStandIn));
    QVERIFY(DevFixtures::materialize(QStringLiteral(XSEMU_FIXTURES_DIR "/games"), m_fixtures.filePath(QStringLiteral("games"))));
    m_games = Library::scan({m_fixtures.filePath(QStringLiteral("games"))}, 3, false);
    QCOMPARE(m_games.size(), 4);
    Theme::instance().install(*qApp);
}

void TestInGame::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    qputenv("XCL_DATA_ROOT", m_dir->filePath(QStringLiteral("xcl")).toUtf8());
    qputenv("XSEMU_LAUNCHER_DATA", m_dir->filePath(QStringLiteral("launcher")).toUtf8()); // settings start fresh for each test
    qputenv("FAKE_XSEMU_SCENARIO", "ok");
    m_s = std::make_unique<Services>();
    m_s->settings.setLaunchNeedMb(0);
    m_s->settings.setFirstLaunchDone(true);
    m_s->settings.setGameFolders({m_fixtures.filePath(QStringLiteral("games"))});
    m_w = std::make_unique<MainWindow>(*m_s);
    m_w->resize(1280, 800);
    m_w->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_w.get()));
}

void TestInGame::cleanup()
{
    if (m_s->emulator.isActive()) {
        m_s->emulator.stop();
        QTRY_COMPARE_WITH_TIMEOUT(m_s->emulator.state(), State::Idle, 10000);
    }
    m_w.reset();
    m_s.reset();
    m_dir.reset();
}

QAbstractButton* TestInGame::button(const char* name) const
{
    return m_w->inGameView()->findChild<QAbstractButton*>(QLatin1String(name));
}

void TestInGame::click(const char* name)
{
    QAbstractButton* b = button(name);
    QVERIFY2(b, name);
    QTRY_VERIFY2_WITH_TIMEOUT(b->isVisible() && b->isEnabled(), qPrintable(QStringLiteral("%1 ingame=%2 view=%3 win=%4 visibleToView=%5 st=%6").arg(QLatin1String(name)).arg(m_w->isInGame()).arg(m_w->inGameView()->isVisible()).arg(m_w->isVisible()).arg(b->isVisibleTo(m_w->inGameView())).arg(int(m_s->emulator.state()))), 5000);
    QTest::mouseClick(b, Qt::LeftButton);
}

Game TestInGame::fixtureGame(const QString& title) const
{
    for (const Game& g : m_games) {
        if (g.title() == title)
            return g;
    }
    return {};
}

void TestInGame::playPauseOverlayFullscreenBack()
{
    EmulatorController& emu = m_s->emulator;
    m_w->play(fixtureGame(QStringLiteral("Signal Garden")));
    QVERIFY(m_w->isInGame());
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Running, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(emu.stats().fps.has_value(), 5000);

    click("barPause");
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Paused, 5000);
    click("pausedResume");
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Running, 5000);

    QVERIFY(!emu.overlayOn());
    click("barOverlay");
    QTRY_VERIFY_WITH_TIMEOUT(emu.overlayOn(), 5000);
    QVERIFY(button("barOverlay")->isChecked());
    m_w->inGameView()->handleKey(QStringLiteral("F3"));
    QTRY_VERIFY_WITH_TIMEOUT(!emu.overlayOn(), 5000);

    m_w->inGameView()->handleKey(QStringLiteral("F1"));
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Paused, 5000);
    m_w->inGameView()->handleKey(QStringLiteral("F1"));
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Running, 5000);

    click("barFullscreen");
    QTRY_VERIFY_WITH_TIMEOUT(m_w->inGameView()->isFullScreen(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(m_w->inGameView()->findChild<QWidget*>(QStringLiteral("keyHint"))->isVisible(), 5000);
    m_w->inGameView()->handleKey(QStringLiteral("Escape"));
    QTRY_VERIFY_WITH_TIMEOUT(!m_w->inGameView()->isFullScreen(), 5000);

    // Back to Library keeps the game, paused, under Now playing.
    click("barBack");
    QVERIFY(!m_w->isInGame());
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Paused, 5000);
    QVERIFY(emu.isActive());
}

void TestInGame::runnerKeepsItsOwnWindow()
{
    const RunnerSpec* spec = Runners::find(kStandIn);
    QVERIFY(spec);
    const QString exe = QDir(spec->installDir()).filePath(spec->executable);
    QDir().mkpath(QFileInfo(exe).absolutePath());
    QFile::remove(exe);
    QVERIFY(QFile::copy(QStringLiteral(XSEMU_FAKE_EMULATOR_PATH), exe));
    QFile rec(QDir(spec->dataDir()).filePath(QStringLiteral("runner.json")));
    QVERIFY(rec.open(QIODevice::WriteOnly | QIODevice::Truncate));
    rec.write(QJsonDocument(QJsonObject{{QStringLiteral("id"), spec->id}, {QStringLiteral("version"), spec->pinnedVersion()}, {QStringLiteral("executable"), spec->executable}}).toJson());
    rec.close();

    const Game game = fixtureGame(QStringLiteral("Signal Garden"));
    m_s->settings.setGameOverride(game.titleId(), QStringLiteral("runner"), kStandIn);
    EmulatorController& emu = m_s->emulator;
    m_w->play(game);
    QVERIFY(emu.isActive());
    QCOMPARE(emu.runner().id, kStandIn);
    QVERIFY(!m_w->isInGame()); // never embedded: the library stays, the game gets its own window
    QVERIFY(!emu.canPause() && !emu.canOverlay());
    if (QGuiApplication::platformName() != QLatin1String("xcb") && QGuiApplication::platformName() != QLatin1String("windows")) {
        emu.stop();
        QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Idle, 15000);
        QSKIP("finding the runner's own window needs X11 or Windows");
    }
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Running, 10000);
    QVERIFY(emu.gameWindow() != 0);
    FloatingBar* bar = m_w->floatingBar();
    QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 5000);
    auto* stop = bar->findChild<QAbstractButton*>(QStringLiteral("floatingStop"));
    QVERIFY(stop);
    QTest::mouseClick(stop, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(emu.state(), State::Idle, 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 5000);
}

void TestInGame::stopReturnsToLibrary()
{
    qputenv("FAKE_XSEMU_SCENARIO", "slow_boot");
    m_w->play(fixtureGame(QStringLiteral("Signal Garden")));
    QCOMPARE(m_s->emulator.state(), State::Booting);
    QTRY_VERIFY_WITH_TIMEOUT(m_s->emulator.hello().has_value(), 10000);
    QCOMPARE(m_s->emulator.state(), State::Booting);
    click("barStop");
    QTRY_COMPARE_WITH_TIMEOUT(m_s->emulator.state(), State::Idle, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!m_w->isInGame(), 5000);
    QVERIFY(!m_w->inGameView()->showingExit());
}

void TestInGame::crashScreen_data()
{
    QTest::addColumn<QByteArray>("scenario");
    QTest::addColumn<QString>("relaunchText");
    QTest::newRow("crash") << QByteArray("crash") << QStringLiteral("Relaunch");
    QTest::newRow("device_removed") << QByteArray("device_removed") << QStringLiteral("Relaunch");
    QTest::newRow("files_missing") << QByteArray("files_missing") << QStringLiteral("Try again");
}

void TestInGame::crashScreen()
{
    QFETCH(QByteArray, scenario);
    QFETCH(QString, relaunchText);
    qputenv("FAKE_XSEMU_SCENARIO", scenario);
    const Game game = fixtureGame(QStringLiteral("Coastline Drive"));
    m_w->play(game);
    QTRY_COMPARE_WITH_TIMEOUT(m_s->emulator.state(), State::Idle, 15000);
    QVERIFY(m_w->isInGame());
    QTRY_VERIFY_WITH_TIMEOUT(m_w->inGameView()->showingExit(), 5000);
    QCOMPARE(button("exitRelaunch")->text(), relaunchText);

    // Restart from the exit screen launches the same game again.
    qputenv("FAKE_XSEMU_SCENARIO", "ok");
    click("exitRelaunch");
    QTRY_COMPARE_WITH_TIMEOUT(m_s->emulator.state(), State::Running, 10000);
    QCOMPARE(m_s->emulator.game().titleId(), game.titleId());
    QVERIFY(!m_w->inGameView()->showingExit());
    m_s->emulator.stop();
    QTRY_VERIFY_WITH_TIMEOUT(!m_w->isInGame(), 10000);
}

// The XSEmu warm-up is on in fresh settings, and Play asks for it once the check finds pipelines no
// warm-up has tried.
void TestInGame::xsemuWarmupIsOnByDefault()
{
    QVERIFY(m_s->settings.xsemuWarmup());
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    qputenv("FAKE_XSEMU_UNWARMED", "12");
    m_s->warmup.check(garden);
    QTRY_COMPARE_WITH_TIMEOUT(m_s->warmup.unwarmed(garden.titleId()).value_or(-1), qint64(12), 10000);
    qunsetenv("FAKE_XSEMU_UNWARMED");
    QVERIFY(LaunchErrors::shadersCold(*m_s, garden));
}

// Settings > Shaders > Offer a warm-up at Play turns the setting off and on, and off Play no longer asks
// though the check still finds unwarmed pipelines.
void TestInGame::theSettingsSwitchTurnsThePlayOfferOff()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    qputenv("FAKE_XSEMU_UNWARMED", "12");
    m_s->warmup.check(garden);
    QTRY_COMPARE_WITH_TIMEOUT(m_s->warmup.unwarmed(garden.titleId()).value_or(-1), qint64(12), 10000);
    qunsetenv("FAKE_XSEMU_UNWARMED");
    QVERIFY(LaunchErrors::shadersCold(*m_s, garden));

    m_w->showPage(Page::Settings);
    m_w->settingsPage()->showSection(SettingsPage::Section::Shaders);
    QApplication::processEvents();
    auto* offer = m_w->settingsPage()->findChild<QAbstractButton*>(QStringLiteral("xsemuWarmup"));
    QVERIFY(offer);
    QVERIFY(offer->isChecked());
    QTRY_VERIFY_WITH_TIMEOUT(offer->isVisible(), 5000);
    QTest::mouseClick(offer, Qt::LeftButton);
    QVERIFY(!offer->isChecked());
    QVERIFY(!m_s->settings.xsemuWarmup());
    QVERIFY(!LaunchErrors::shadersCold(*m_s, garden));
    bool played = false;
    bool warmedUp = false;
    LaunchErrors::confirmPlay(m_w.get(), *m_s, garden, [&] { played = true; }, [&] { warmedUp = true; });
    QVERIFY(played);
    QVERIFY(!warmedUp);

    QTest::mouseClick(offer, Qt::LeftButton);
    QVERIFY(m_s->settings.xsemuWarmup());
    QVERIFY2(!m_s->warmup.unwarmed(garden.titleId()), "a count from before the switch went off is dropped: runs while off went unchecked");
    qputenv("FAKE_XSEMU_UNWARMED", "3");
    m_s->warmup.check(garden);
    QTRY_COMPARE_WITH_TIMEOUT(m_s->warmup.unwarmed(garden.titleId()).value_or(-1), qint64(3), 10000);
    qunsetenv("FAKE_XSEMU_UNWARMED");
    QVERIFY(LaunchErrors::shadersCold(*m_s, garden));

    m_s->settings.setXsemuWarmup(false);
    QVERIFY(!offer->isChecked());
}

// Play on a game with no count yet (the switch just turned on, or a check was stopped) asks XSEmu Core
// first and decides on its answer.
void TestInGame::playChecksFirstWithoutACount()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    m_s->settings.setGameOverride(garden.titleId(), QStringLiteral("alwaysWarmUp"), true);
    QVERIFY(!m_s->warmup.unwarmed(garden.titleId()));
    qputenv("FAKE_XSEMU_UNWARMED", "5");
    bool played = false;
    bool warmedUp = false;
    LaunchErrors::confirmPlay(m_w.get(), *m_s, garden, [&] { played = true; }, [&] { warmedUp = true; });
    QVERIFY(!played && !warmedUp);
    QTRY_VERIFY_WITH_TIMEOUT(warmedUp, 10000);
    QVERIFY(!played);
    QCOMPARE(m_s->warmup.unwarmed(garden.titleId()).value_or(-1), qint64(5));

    m_s->settings.setXsemuWarmup(false);
    m_s->settings.setXsemuWarmup(true);
    qputenv("FAKE_XSEMU_UNWARMED", "0");
    played = warmedUp = false;
    LaunchErrors::confirmPlay(m_w.get(), *m_s, garden, [&] { played = true; }, [&] { warmedUp = true; });
    QTRY_VERIFY_WITH_TIMEOUT(played, 10000);
    QVERIFY(!warmedUp);
    qunsetenv("FAKE_XSEMU_UNWARMED");
}

// A check stopped before it answered (a game or a warm-up started) leaves the game unasked, so Game
// details asks again the next time.
void TestInGame::aStoppedCheckIsAskedAgain()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    qputenv("FAKE_XSEMU_UNWARMED", "5");
    qputenv("FAKE_XSEMU_CHECK_DELAY_MS", "5000");
    m_s->warmup.check(garden);
    QVERIFY(m_s->warmup.checking(garden.titleId()));
    QVERIFY(m_s->warmup.asked(garden.titleId()));
    m_s->warmup.stopCheck();
    qunsetenv("FAKE_XSEMU_CHECK_DELAY_MS");
    qunsetenv("FAKE_XSEMU_UNWARMED");
    QTRY_VERIFY_WITH_TIMEOUT(!m_s->warmup.asked(garden.titleId()), 5000);
    QVERIFY(!m_s->warmup.unwarmed(garden.titleId()));
}

// A Play waiting on its check does nothing once that check is stopped for another game or a warm-up,
// neither at once nor when its wait would have run out.
void TestInGame::aPlayWaitingOnAStoppedCheckDoesNothing()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    qputenv("FAKE_XSEMU_UNWARMED", "5");
    qputenv("FAKE_XSEMU_CHECK_DELAY_MS", "3000");
    bool played = false;
    bool warmedUp = false;
    LaunchErrors::confirmPlay(m_w.get(), *m_s, garden, [&] { played = true; }, [&] { warmedUp = true; });
    QVERIFY(m_s->warmup.checking(garden.titleId()));
    m_s->warmup.stopCheck();
    qunsetenv("FAKE_XSEMU_CHECK_DELAY_MS");
    qunsetenv("FAKE_XSEMU_UNWARMED");
    QTest::qWait(6000);
    QVERIFY(!played);
    QVERIFY(!warmedUp);
    QVERIFY(!QApplication::activeModalWidget());

    qputenv("FAKE_XSEMU_CHECK_DELAY_MS", "3000");
    LaunchErrors::confirmPlay(m_w.get(), *m_s, garden, [&] { played = true; }, [&] { warmedUp = true; });
    QVERIFY(m_s->warmup.checking(garden.titleId()));
    m_s->settings.setXsemuWarmup(false);
    qunsetenv("FAKE_XSEMU_CHECK_DELAY_MS");
    QTRY_VERIFY_WITH_TIMEOUT(played, 10000);
    QVERIFY(!warmedUp);
}

// The XSEmu warm-up turned off: it can't start, Play never asks for it, and the Warm-up page and Game
// details offer none, even for a game whose last warm-up failed (which asks once it is on).
void TestInGame::xsemuWarmupTurnedOffOffersNothing()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    m_s->settings.setXsemuWarmup(false);
    WarmupRun failed;
    failed.titleId = garden.titleId();
    failed.titleName = garden.title();
    failed.result = WarmupRun::Result::Failed;
    failed.finishedAt = QDateTime::currentDateTime();
    m_s->settings.addRecentWarmup(failed);

    QString error;
    QVERIFY(!m_s->warmup.start(false, garden, &error));
    QCOMPARE(error, QStringLiteral("The XSEmu Core warm-up is turned off in Settings."));
    QVERIFY(m_s->gate.isFree());
    QCOMPARE(m_s->warmup.state(), WarmupController::State::Idle);

    QVERIFY(!LaunchErrors::shadersCold(*m_s, garden));
    bool played = false;
    bool warmedUp = false;
    LaunchErrors::confirmPlay(m_w.get(), *m_s, garden, [&] { played = true; }, [&] { warmedUp = true; });
    QVERIFY(played);
    QVERIFY(!warmedUp);

    const auto visibleText = [](const QWidget* root) {
        QStringList out;
        for (const QAbstractButton* b : root->findChildren<QAbstractButton*>()) {
            if (b->isVisibleTo(root))
                out << b->text();
        }
        for (const QLabel* l : root->findChildren<QLabel*>()) {
            if (l->isVisibleTo(root))
                out << l->text();
        }
        return out.join(QLatin1Char('\n'));
    };
    m_w->showGameDetails(garden);
    QApplication::processEvents();
    const QString details = visibleText(m_w->gameDetailsPage());
    QVERIFY2(!details.contains(QLatin1String("Warm up")) && !details.contains(QLatin1String("Warm-up failed")), qPrintable(details));
    m_w->showPage(Page::Warmup);
    QApplication::processEvents();
    QWidget* warmupPage = nullptr;
    for (QWidget* child : m_w->gameDetailsPage()->parentWidget()->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
        if (QByteArray(child->metaObject()->className()) == "WarmupPage")
            warmupPage = child;
    }
    QVERIFY(warmupPage);
    const QString page = visibleText(warmupPage);
    QVERIFY2(page.contains(QLatin1String("The XSEmu Core warm-up is turned off in Settings.")), qPrintable(page));
    QVERIFY2(!page.contains(QLatin1String("Start warm-up")) && !page.contains(QLatin1String("Warm up ")) && !page.contains(QLatin1String("Retry")), qPrintable(page));

    m_s->settings.setXsemuWarmup(true);
    QVERIFY(LaunchErrors::shadersCold(*m_s, garden));
}

// XSEmu Core's warm-up --check decides Play's question once it has answered: asked while the game's
// pipeline record holds pipelines no warm-up built on this PC, not once none are left.
void TestInGame::playOffersAWarmUpWhileTheRecordHoldsUnwarmedPipelines()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    m_s->settings.setXsemuWarmup(true);
    QVERIFY(!m_s->warmup.unwarmed(garden.titleId()));

    qputenv("FAKE_XSEMU_UNWARMED", "12");
    m_s->warmup.check(garden);
    QTRY_COMPARE_WITH_TIMEOUT(m_s->warmup.unwarmed(garden.titleId()).value_or(-1), qint64(12), 10000);
    QVERIFY(LaunchErrors::shadersCold(*m_s, garden));

    qputenv("FAKE_XSEMU_UNWARMED", "0");
    QTRY_VERIFY_WITH_TIMEOUT((m_s->warmup.check(garden), m_s->warmup.unwarmed(garden.titleId()) == qint64(0)), 10000);
    qunsetenv("FAKE_XSEMU_UNWARMED");
    QVERIFY(!LaunchErrors::shadersCold(*m_s, garden));
    bool played = false;
    LaunchErrors::confirmPlay(m_w.get(), *m_s, garden, [&] { played = true; }, [] {});
    QVERIFY(played);
}

// A warm-up that failed leaves the page usable: what is left is named, Continue continues that pass,
// a full pass is one click away, and Play stays available (the gate is free once the pass ended).
void TestInGame::warmupFailureOffersContinueAndPlay()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    m_s->settings.setXsemuWarmup(true);

    WarmupRun run;
    run.titleId = garden.titleId();
    run.titleName = garden.title();
    run.done = 2180;
    run.total = 3120;
    run.tookS = 96;
    run.exitCode = 3;
    run.result = WarmupRun::Result::Failed;
    run.finishedAt = QDateTime::currentDateTime();
    WarmupController::Progress progress;
    progress.targets = 3120;
    progress.done = 2180;
    progress.total = 3120;
    progress.phase = QStringLiteral("bound");
    progress.passDone = 2180;
    m_s->settings.clearRecentWarmups();
    m_s->settings.addRecentWarmup(run);
    m_s->warmup.simulateForScreenshot(WarmupController::State::Failed, garden, progress,
                                      QStringLiteral("the driver compile crashed (0xC0000005)"), run);
    m_w->showPage(Page::Warmup);
    QApplication::processEvents();

    QWidget* warmupPage = nullptr;
    for (QWidget* child : m_w->gameDetailsPage()->parentWidget()->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
        if (QByteArray(child->metaObject()->className()) == "WarmupPage")
            warmupPage = child;
    }
    QVERIFY(warmupPage);
    QStringList shown;
    for (const QAbstractButton* b : warmupPage->findChildren<QAbstractButton*>()) {
        if (b->isVisibleTo(warmupPage) && b->isEnabled())
            shown << b->text();
    }
    QStringList labels;
    for (const QLabel* l : warmupPage->findChildren<QLabel*>()) {
        if (l->isVisibleTo(warmupPage))
            labels << l->text();
    }
    const QString page = labels.join(QLatin1Char('\n'));
    // a crash has no done line, so the card says where it stopped rather than claiming a total
    QVERIFY2(page.contains(QLatin1String("stopped in bound pipelines at 2,180 of 3,120")), qPrintable(page));
    QVERIFY2(page.contains(QLatin1String("XSEmu Core exited with code 3")), qPrintable(page));
    QVERIFY2(page.contains(QLatin1String("Continue goes on from where this pass stopped")), qPrintable(page));
    // Continue, Play and a full pass are all offered, and nothing is stuck: no Cancel, no running bar
    QVERIFY2(shown.contains(QStringLiteral("Continue")), qPrintable(shown.join(QLatin1Char('|'))));
    QVERIFY2(shown.contains(QStringLiteral("Play Signal Garden")), qPrintable(shown.join(QLatin1Char('|'))));
    QVERIFY2(!shown.contains(QStringLiteral("Cancel")), qPrintable(shown.join(QLatin1Char('|'))));
    QVERIFY(m_s->gate.isFree());

    // the same for a pass the 20-minute budget stopped: Continue carries on, and a full pass is offered
    // because that is the one result a full pass answers
    run.result = WarmupRun::Result::StoppedPartWay;
    run.left = 3120 - 2180;
    m_s->settings.clearRecentWarmups();
    m_s->settings.addRecentWarmup(run);
    m_s->warmup.simulateForScreenshot(WarmupController::State::StoppedPartWay, garden, progress, {}, run);
    QApplication::processEvents();
    shown.clear();
    labels.clear();
    for (const QAbstractButton* b : warmupPage->findChildren<QAbstractButton*>()) {
        if (b->isVisibleTo(warmupPage) && b->isEnabled())
            shown << b->text();
    }
    for (const QLabel* l : warmupPage->findChildren<QLabel*>()) {
        if (l->isVisibleTo(warmupPage))
            labels << l->text();
    }
    const QString stopped = labels.join(QLatin1Char('\n'));
    QVERIFY2(stopped.contains(QStringLiteral("2,180 built · 940 left")), qPrintable(stopped));
    QVERIFY2(shown.contains(QStringLiteral("Continue")), qPrintable(shown.join(QLatin1Char('|'))));
    QVERIFY2(shown.contains(QStringLiteral("Full pass")), qPrintable(shown.join(QLatin1Char('|'))));
    QVERIFY2(shown.contains(QStringLiteral("Play Signal Garden")), qPrintable(shown.join(QLatin1Char('|'))));

    // Continue runs the pass that stopped: this one was a full pass, so the pass it starts is full too
    // (the budgeted one it would otherwise start filters stale pipelines and has a time limit)
    run.full = true;
    m_s->settings.clearRecentWarmups();
    m_s->settings.addRecentWarmup(run);
    m_s->warmup.simulateForScreenshot(WarmupController::State::StoppedPartWay, garden, progress, {}, run);
    QApplication::processEvents();
    QAbstractButton* cont = nullptr;
    for (QAbstractButton* b : warmupPage->findChildren<QAbstractButton*>()) {
        if (b->isVisibleTo(warmupPage) && b->text() == QLatin1String("Continue"))
            cont = b;
    }
    QVERIFY(cont);
    cont->click();
    QTRY_VERIFY_WITH_TIMEOUT(m_s->warmup.isActive(), 10000);
    QVERIFY2(m_s->warmup.progress().full, "Continue kept the pass the stop belonged to");
    m_s->warmup.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!m_s->warmup.isActive(), 20000);

    // the idle card's Continue is the same promise: it is the warm-up button with another label, and
    // it too must run the pass that stopped rather than a budgeted one
    QComboBox* games = warmupPage->findChild<QComboBox*>();
    QVERIFY(games);
    const QString idleTitle = games->currentData().toString();
    QVERIFY(!idleTitle.isEmpty());
    WarmupRun idleRun = run;
    idleRun.titleId = idleTitle;
    m_s->settings.clearRecentWarmups();
    m_s->settings.addRecentWarmup(idleRun);
    m_s->warmup.simulateForScreenshot(WarmupController::State::Idle, Game{}, WarmupController::Progress{});
    QApplication::processEvents();
    QAbstractButton* idleContinue = nullptr;
    for (QAbstractButton* b : warmupPage->findChildren<QAbstractButton*>()) {
        if (b->isVisibleTo(warmupPage) && b->isEnabled() && b->text().startsWith(QLatin1String("Continue")))
            idleContinue = b;
    }
    QVERIFY2(idleContinue, "the idle card offers Continue for a pass that stopped");
    idleContinue->click();
    QTRY_VERIFY_WITH_TIMEOUT(m_s->warmup.isActive(), 10000);
    QVERIFY2(m_s->warmup.progress().full, "the idle Continue kept the pass the stop belonged to");
    m_s->warmup.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!m_s->warmup.isActive(), 20000);
}

void TestInGame::consolePinnedForAOneConsoleRunner()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    m_s->settings.setGameOverride(garden.titleId(), QStringLiteral("device_type"), QStringLiteral("anaconda"));
    m_s->settings.setGameOverride(garden.titleId(), QStringLiteral("runner"), QStringLiteral("victory-lite"));
    GameSettingsPage* page = openSettings(garden);
    page->showCategory(SettingCategory::Console);

    SegmentedControl* console = nullptr;
    for (SegmentedControl* seg : page->findChildren<SegmentedControl*>()) {
        if (seg->items().contains(QStringLiteral("Series S")) && seg->items().contains(QStringLiteral("Series X")) && seg->objectName() == QLatin1String("override-device_type"))
            console = seg;
    }
    QVERIFY2(console, "Game settings has a console row");
    QCOMPARE(console->currentIndex(), 1);
    QVERIFY(console->isItemEnabled(1));
    QVERIFY(!console->isItemEnabled(2));
    bool note = false;
    for (QLabel* label : page->findChildren<QLabel*>()) {
        if (label->isVisible() && label->text().contains(QStringLiteral("supports Series S only")))
            note = true;
    }
    QVERIFY2(note, "the console row says why it is pinned");
    // showing the pin never writes an override
    QCOMPARE(m_s->settings.gameOverrides(garden.titleId()).value(QStringLiteral("device_type")).toString(), QStringLiteral("anaconda"));

    // another runner brings the saved Series X back
    m_s->settings.setGameOverride(garden.titleId(), QStringLiteral("runner"), QStringLiteral("larp"));
    // the saved Series X shows again, and every segment is choosable again
    QTRY_COMPARE(console->currentIndex(), 2);
    QVERIFY(console->isItemEnabled(1));
    QVERIFY(console->isItemEnabled(2));
    QCOMPARE(LaunchConfig::chosenDeviceType(m_s->settings, garden.titleId()), QStringLiteral("anaconda"));
}

// The action bar has one line and a fixed height: a long runner name must not push the pre-cache
// button's text out of its frame or the runs-with picker under its own chevron.
// The cards on the details page, widest first: a layout failure that names what did not fit says
// more than the two the assertion happens to look at.
static QString widestCards(const QWidget* page)
{
    QList<QPair<int, QString>> cards;
    for (const QWidget* w : page->findChildren<QWidget*>(QString(), Qt::FindChildrenRecursively)) {
        const QString cls = QString::fromLatin1(w->metaObject()->className());
        if (!w->isVisible() || !(cls.startsWith(QStringLiteral("Shell")) || cls.endsWith(QStringLiteral("Card"))))
            continue;
        const int min = w->minimumSizeHint().width();
        QString title;
        for (const QLabel* child : w->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (child->isVisible() && !child->text().isEmpty()) {
                title = child->text();
                break;
            }
        }
        if (min > 0)
            cards.append({min, QStringLiteral("%1(%2)=%3").arg(cls, title.left(18)).arg(min)});
    }
    std::sort(cards.begin(), cards.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    QStringList out;
    for (int i = 0; i < qMin(4, cards.size()); ++i)
        out << cards[i].second;
    return out.join(QLatin1Char(' '));
}

void TestInGame::aCompactButtonKeepsItsLabelInTheTooltip()
{
    // The bar's stages reapply on every refresh, and a refresh also reassigns the buttons' tooltips
    // (an empty one is a real state, meaning the button needs no explanation). The icon-only button
    // must still explain itself afterwards, so the fallback is part of setCompact, not a one-off.
    Button b(QStringLiteral("Pre-cache"), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("download"));
    b.setCompact(true);
    QVERIFY(b.isCompact());
    QCOMPARE(b.toolTip(), QStringLiteral("Pre-cache"));
    b.setToolTip({});
    b.setCompact(true);
    QCOMPARE(b.toolTip(), QStringLiteral("Pre-cache"));
    b.setCompact(false);
    QVERIFY(!b.isCompact());
    QVERIFY2(b.toolTip().isEmpty(), "the label is visible again, so the tooltip it stood in for goes");
}

void TestInGame::actionBarFitsTheSmallestWindow()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    m_s->settings.setGameOverride(garden.titleId(), QStringLiteral("runner"), kStandIn);
    m_w->showGameDetails(garden);
    QApplication::processEvents();

    Button* precache = nullptr;
    for (Button* b : m_w->gameDetailsPage()->findChildren<Button*>()) {
        if (b->isVisible() && b->text() == QStringLiteral("Pre-cache"))
            precache = b;
    }
    QVERIFY2(precache, "the runner's pre-cache button says Pre-cache, not the runner's whole name");
    QVERIFY2(precache->toolTip().contains(QStringLiteral("Stand-in fork")), qPrintable(precache->toolTip()));
    RunsWithSelector* picker = m_w->gameDetailsPage()->runsWith();
    QVERIFY(picker);
    QVERIFY2(picker->minimumSizeHint().width() < picker->sizeHint().width(), "the picker can give up room to its name");

    // the smallest window the launcher allows: every bar control still fits inside its own frame
    m_w->resize(960, 700);
    // the details page's scroll area re-lays its contents out on the pass after the window's own resize
    QWidget* contents = m_w->gameDetailsPage()->findChild<QWidget*>(QStringLiteral("scrollContents"));
    QVERIFY(contents);
    QTRY_VERIFY2_WITH_TIMEOUT(contents->width() <= m_w->gameDetailsPage()->width(),
                              qPrintable(QStringLiteral("the details content needs %1 px, the page has %2").arg(contents->width()).arg(m_w->gameDetailsPage()->width())), 2000);
    QVERIFY2(precache->width() >= precache->sizeHint().width(), qPrintable(QStringLiteral("%1 of %2").arg(precache->width()).arg(precache->sizeHint().width())));
    QVERIFY2(precache->mapTo(m_w.get(), QPoint(precache->width(), 0)).x() <= m_w->width(), "the pre-cache button stays inside the window");
    QVERIFY2(picker->width() >= picker->minimumSizeHint().width(), qPrintable(QStringLiteral("%1 of %2").arg(picker->width()).arg(picker->minimumSizeHint().width())));
    QVERIFY2(picker->mapTo(m_w.get(), QPoint(picker->width(), 0)).x() <= m_w->width(), "the runs-with picker stays inside the window");

    // the cards stack under the bar at this width, and sit in two columns again on a wide window
    auto* gameCard = m_w->gameDetailsPage()->findChild<QWidget*>(QStringLiteral("gameCard"));
    auto* cacheCard = m_w->gameDetailsPage()->findChild<QWidget*>(QStringLiteral("cacheCard"));
    QVERIFY(gameCard && cacheCard);
    QCOMPARE(gameCard->mapTo(m_w->gameDetailsPage(), QPoint()).x(), cacheCard->mapTo(m_w->gameDetailsPage(), QPoint()).x());
    m_w->resize(1900, 900);
    QTRY_VERIFY_WITH_TIMEOUT(contents->width() <= m_w->gameDetailsPage()->width(), 2000);
    QTRY_VERIFY2_WITH_TIMEOUT(cacheCard->mapTo(m_w->gameDetailsPage(), QPoint()).x() > gameCard->mapTo(m_w->gameDetailsPage(), QPoint()).x(),
                              qPrintable(QStringLiteral("two columns on a wide window: page %1, columns %2, widest cards %3")
                                             .arg(m_w->gameDetailsPage()->width())
                                             .arg(m_w->gameDetailsPage()->findChild<QWidget*>(QStringLiteral("detailsColumns"))->minimumSizeHint().width())
                                             .arg(widestCards(m_w->gameDetailsPage()))),
                              2000);
    QVERIFY2(picker->mapTo(m_w.get(), QPoint(picker->width(), 0)).x() <= m_w->width(), "the bar still fits at 1900");
    m_w->resize(1280, 800);
}

// Every shipped page feature has a surface in the redesigned pages: a console pin on the runner
// card, the picker line and the first-run list; the runner's own per-game option card; the update
// check and last-check line on Runners, the update badge and Versions control on each card; the
// save location cards on Saves.
void TestInGame::shippedDesignSurfaces()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    m_s->settings.setGameOverride(garden.titleId(), QStringLiteral("runner"), QStringLiteral("victory-lite"));
    m_s->settings.setRunnerExpanded(QStringLiteral("victory-lite"), true); // the card open: the pin is inside it
    m_w->showPage(Page::Runners);
    QApplication::processEvents();

    QWidget* lite = m_w->findChild<QWidget*>(QStringLiteral("runner-victory-lite"));
    QVERIFY(lite);
    auto* console = lite->findChild<Badge*>(QStringLiteral("runnerConsole"));
    QVERIFY2(console && console->isVisibleTo(lite), "the Series S pin is on the runner card");
    QCOMPARE(console->text(), QStringLiteral("Series S only"));
    QVERIFY2(m_w->findChild<QAbstractButton*>(QStringLiteral("checkRunnerUpdates")), "Check for updates is on Runners");
    QVERIFY2(m_w->findChild<QLabel*>(QStringLiteral("runnerUpdateChecked")), "the last-check line is on Runners");
    QVERIFY2(lite->findChild<QWidget*>(QStringLiteral("runnerUpdateVerify")), "each card can show an update badge");
    QVERIFY2(lite->findChild<QWidget*>(QStringLiteral("versions-") + QStringLiteral("victory-lite")), "each card has a Versions control");
    auto* options = m_w->findChild<QWidget*>(QStringLiteral("option-victory-lite-panel"));
    QVERIFY2(options, "a fork's own switches are on its card");

    // the first-run runner list carries the same pin
    FirstLaunchPage quick(*m_s);
    quick.setStep(FirstLaunchPage::RunnerStep);
    quick.resize(1100, 760);
    quick.show();
    auto* quickConsole = quick.findChild<Badge*>(QStringLiteral("runnerConsole"));
    QVERIFY2(quickConsole && quickConsole->isVisibleTo(&quick), "the first-run list says Series S only");

    // and so does the runs-with line on the game's details
    m_w->showGameDetails(garden);
    QApplication::processEvents();
    RunsWithSelector* picker = m_w->gameDetailsPage()->runsWith();
    picker->openPicker();
    QWidget* row = m_w->findChild<QWidget*>(QStringLiteral("runsWith-victory-lite"));
    QVERIFY(row && row->isVisible());
    bool pinnedLine = false;
    for (QLabel* label : row->findChildren<QLabel*>())
        pinnedLine = pinnedLine || (label->isVisible() && label->text().contains(QStringLiteral("Series S only")));
    QVERIFY2(pinnedLine, "the picker line says Series S only");
    QTest::keyClick(m_w.get(), Qt::Key_Escape);

    // the runner's own per-game choices are rows of Game settings, which Game details opens (#85)
    m_s->settings.setGameOverride(garden.titleId(), QStringLiteral("runner"), QStringLiteral("darner"));
    GameSettingsPage* page = openSettings(garden);
    page->showCategory(SettingCategory::Performance);
    QTRY_VERIFY_WITH_TIMEOUT(page->findChild<QComboBox*>(QStringLiteral("runnerSetting-frameRate")), 5000);
    QVERIFY(page->findChild<QComboBox*>(QStringLiteral("runnerSetting-frameRate"))->isVisibleTo(page));
}

void TestInGame::qualityPresetsShowAndApply()
{
    qputenv("XSEMU_QUALITY_PRESETS", "1"); // the test stands in for a Core that reads the switches
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    GameSettingsPage* page = openSettings(garden);

    auto* preset = page->findChild<QComboBox*>(QStringLiteral("override-qualityPreset"));
    QVERIFY2(preset, "Game settings has a quality preset row");
    QVERIFY(preset->findText(QStringLiteral("Quality")) > 0);
    QCOMPARE(preset->currentIndex(), 0);

    const QString id = garden.titleId();
    preset->setCurrentIndex(1); // Quality
    QTRY_COMPARE(m_s->settings.gameOverrides(id).value(QStringLiteral("qualityPreset")).toString(), QStringLiteral("quality"));
    QCOMPARE(LaunchConfig::titleValues(m_s->settings, id).value(QStringLiteral("title_memory_mb")).toLongLong(), 8192);
    const QProcessEnvironment env = LaunchConfig::runEnvironment(QProcessEnvironment(), m_s->settings, id);
    QCOMPARE(env.value(QStringLiteral("XCL_UPSCALER")), QStringLiteral("dlss"));
    QCOMPARE(env.value(QStringLiteral("XCL_DLSS_MODE")), QStringLiteral("quality"));
    const auto labelWith = [page](const QString& text) {
        for (const Label* label : page->findChildren<Label*>()) {
            if (label->text().contains(text))
                return label->text();
        }
        return QString();
    };
    QTRY_VERIFY2(!labelWith(QStringLiteral("XCL_DLSS_MODE=quality")).isEmpty(), "the active preset names the switches it sets");

    preset->setCurrentIndex(0); // Default (blit)
    QTRY_VERIFY(!m_s->settings.gameOverrides(id).contains(QStringLiteral("qualityPreset")));
    // the budget the preset wrote goes back to the standard one
    QTRY_COMPARE(m_s->settings.gameOverrides(id).value(QStringLiteral("title_memory_mb")).toLongLong(), 0);
    QCOMPARE(LaunchConfig::titleValues(m_s->settings, id).value(QStringLiteral("title_memory_mb")).toLongLong(), 0);
    QVERIFY(!LaunchConfig::runEnvironment(QProcessEnvironment(), m_s->settings, id).contains(QStringLiteral("XCL_UPSCALER")));
    QVERIFY(!LaunchConfig::runEnvironment(QProcessEnvironment(), m_s->settings, id).contains(QStringLiteral("XCL_DLSS_MODE")));
    QTRY_VERIFY2(!labelWith(QStringLiteral("XCL_UPSCALER and XCL_DLSS_MODE unset")).isEmpty(), "Default says the switches are unset");

    // Reset all takes the preset, and the budget it wrote, with everything else
    QTRY_COMPARE(preset->currentIndex(), 0);
    preset->setCurrentIndex(2); // Balanced
    QTRY_COMPARE(m_s->settings.gameOverrides(id).value(QStringLiteral("qualityPreset")).toString(), QStringLiteral("balanced"));
    page->setModifiedOnly(true);
    auto* resetAll = page->findChild<QAbstractButton*>(QStringLiteral("resetAll"));
    QTRY_VERIFY2(resetAll && resetAll->isVisibleTo(page), "Modified only has Reset all");
    resetAll->click();
    auto* confirm = page->findChild<QAbstractButton*>(QStringLiteral("resetAllConfirmButton"));
    QVERIFY(confirm && confirm->isVisibleTo(page));
    confirm->click();
    QTRY_VERIFY(!m_s->settings.gameOverrides(id).contains(QStringLiteral("qualityPreset")));
    QTRY_COMPARE(m_s->settings.gameOverrides(id).value(QStringLiteral("title_memory_mb")).toLongLong(), 0);
    QVERIFY(!LaunchConfig::runEnvironment(QProcessEnvironment(), m_s->settings, id).contains(QStringLiteral("XCL_DLSS_MODE")));
    qunsetenv("XSEMU_QUALITY_PRESETS");
}

// No Core build reads XCL_UPSCALER or XCL_DLSS_MODE, so the row is disabled and a stored choice
// applies neither switch nor a smaller title budget.
void TestInGame::qualityPresetsOffWithoutCore()
{
    qunsetenv("XSEMU_QUALITY_PRESETS");
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    m_s->settings.setGameOverride(id, QStringLiteral("qualityPreset"), QStringLiteral("performance"));
    GameSettingsPage* page = openSettings(garden);

    auto* preset = page->findChild<QComboBox*>(QStringLiteral("override-qualityPreset"));
    QVERIFY2(preset && preset->findText(QStringLiteral("Quality")) > 0, "Game settings has a quality preset row");
    QVERIFY2(!preset->isEnabled(), "the row stays off until Core reads the switches");
    QVERIFY(!LaunchConfig::qualityPreset(m_s->settings, id));
    QVERIFY(!LaunchConfig::runEnvironment(QProcessEnvironment(), m_s->settings, id).contains(QStringLiteral("XCL_UPSCALER")));
    QVERIFY(!LaunchConfig::titleValues(m_s->settings, id).contains(QStringLiteral("title_memory_mb")));
}

// The runner's own choices for this game (RunnerSpec::settings) get a row each on Game settings, for
// the runner the game runs with only; the choice is stored in the game's overrides, Default clears
// it, and a runner that takes none leaves the row away. XSEmu Core's own keys stay where they are.
void TestInGame::runnerChoicesArePerGame()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    GameSettingsPage* page = openSettings(garden);
    const QString id = garden.titleId();
    QVERIFY2(!page->findChild<QComboBox*>(QStringLiteral("runnerSetting-frameRate")), "Core takes no runner choices");

    // Darner takes a frame cap for one game, and nothing is chosen until the player chooses
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), QStringLiteral("darner"));
    QTRY_VERIFY_WITH_TIMEOUT(page->findChild<QComboBox*>(QStringLiteral("runnerSetting-frameRate")), 5000);
    page->showCategory(SettingCategory::Performance);
    auto* fps = page->findChild<QComboBox*>(QStringLiteral("runnerSetting-frameRate"));
    QVERIFY2(fps->isVisibleTo(page), "the runner's row is shown in its category");
    QCOMPARE(fps->currentIndex(), 0);
    QVERIFY2(fps->itemText(0).startsWith(QStringLiteral("Default")), qPrintable(fps->itemText(0)));
    const int sixty = fps->findText(QStringLiteral("60"));
    QVERIFY(sixty > 0);
    fps->setCurrentIndex(sixty);
    QTRY_COMPARE(m_s->settings.gameOverrides(id).value(QStringLiteral("frameRate")).toString(), QStringLiteral("60"));
    QTRY_COMPARE(fps->currentIndex(), sixty);

    // its Default takes the choice out of the game's overrides
    fps->setCurrentIndex(0);
    QTRY_VERIFY(!m_s->settings.gameOverrides(id).contains(QStringLiteral("frameRate")));

    // a runner whose pin offers no switch of its own leaves the page without it again
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), kStandIn);
    QTRY_VERIFY_WITH_TIMEOUT(!page->findChild<QComboBox*>(QStringLiteral("runnerSetting-frameRate")), 5000);
    QVERIFY2(!m_s->settings.gameOverrides(id).contains(QStringLiteral("frameRate")), "another runner's choice is left as it was");
}

// A long display name must not impose its whole width on the Library hero: its actions sit in the
// same row, and the page's horizontal scrollbar is off.
void TestInGame::longHeroNameKeepsItsActionsInside()
{
    QWidget host;
    auto* column = new QVBoxLayout(&host);
    column->setContentsMargins(0, 0, 0, 0);
    auto* hero = new GameHero(QSize(56, 70), &host);
    column->addWidget(hero);
    auto* play = new Button(QStringLiteral("Play"), Button::Variant::Primary, Button::Size::Small);
    hero->addAction(play);
    hero->setGame(QStringLiteral("The Long Quiet Between Lighthouses And The Coastline Drive At Night With A Very Long Name"),
                  QPixmap(56, 70), {});
    host.resize(520, 220);
    host.show();
    QApplication::processEvents();
    QVERIFY(play->isVisible());
    QVERIFY2(play->mapTo(&host, QPoint(play->width(), 0)).x() <= host.width(), "the action stays inside the row");
    // the page can be 520 wide: the hero must not force the scroll content wider than that
    QVERIFY2(hero->minimumSizeHint().width() <= 520, qPrintable(QString::number(hero->minimumSizeHint().width())));
}

// The caption of every row of Game settings, category by category in the rail's order and top to
// bottom in each. A row whose control shows without its caption fails the test: that is how the rows
// once lost their labels on a runner's game.
QStringList TestInGame::settingCaptions() const
{
    GameSettingsPage* page = m_w->gameSettingsPage();
    QApplication::processEvents();
    const SettingCategory was = page->category();
    QStringList out;
    for (int c = int(SettingCategory::Graphics); c <= int(SettingCategory::Other); ++c) {
        auto* item = page->findChild<QAbstractButton*>(QStringLiteral("category-") + SettingCategories::label(SettingCategory(c)));
        if (!item || !item->isVisibleTo(page))
            continue;
        page->showCategory(SettingCategory(c));
        QList<QWidget*> rows;
        for (QWidget* row : page->findChildren<QWidget*>(QRegularExpression(QStringLiteral("^settingRow-")))) {
            if (row->isVisibleTo(page))
                rows << row;
        }
        std::sort(rows.begin(), rows.end(), [](QWidget* a, QWidget* b) { return a->y() < b->y(); });
        for (QWidget* row : rows) {
            auto* name = row->findChild<QLabel*>(QStringLiteral("settingName"));
            out << (name && name->isVisibleTo(page) && !name->text().isEmpty() ? name->text() : QStringLiteral("<no caption>"));
        }
    }
    page->showCategory(was);
    return out;
}

GameSettingsPage* TestInGame::openSettings(const Game& game)
{
    m_w->showGameSettings(game);
    QApplication::processEvents();
    return m_w->gameSettingsPage();
}

// Game settings shows what the game's runner takes, every row with its caption and under its catalog
// category: the console and the Core's settings for the XSEmu Core; the console and the runner's own
// switches and choices for a runner, with nothing that says it is not in the Core yet.
void TestInGame::overrideRowsFollowTheRunner()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    GameSettingsPage* page = openSettings(garden);
    const auto notInBuild = [page] {
        for (QLabel* label : page->findChildren<QLabel*>()) {
            if (label->isVisibleTo(page) && label->text().contains(QStringLiteral("Not in this XSEmu Core build")))
                return true;
        }
        return false;
    };

    QStringList captions = settingCaptions();
    QVERIFY2(!captions.contains(QStringLiteral("<no caption>")), qPrintable(captions.join(QLatin1Char('|'))));
    QVERIFY2(captions.contains(QStringLiteral("Console")), qPrintable(captions.join(QLatin1Char('|'))));
    QVERIFY2(captions.contains(QStringLiteral("Ray tracing")), qPrintable(captions.join(QLatin1Char('|'))));

    for (const QString& runnerId : {QStringLiteral("sandbar"), kStandIn, QStringLiteral("darner")}) {
        const RunnerSpec* runner = Runners::find(runnerId);
        QVERIFY(runner);
        m_s->settings.setGameOverride(id, QStringLiteral("runner"), runner->id);
        // the console, then the switches and the choices, each in its category in the rail's order
        QList<QPair<SettingCategory, QString>> rows{{SettingCategory::Console, QStringLiteral("Console")}};
        for (const RunnerSpec::Option& option : runner->options)
            rows << qMakePair(option.category, option.label);
        for (const RunnerSpec::Setting& setting : runner->settings)
            rows << qMakePair(setting.category, setting.label);
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        QStringList want;
        for (const auto& row : rows)
            want << row.second;
        QTRY_COMPARE_WITH_TIMEOUT(settingCaptions(), want, 5000);
        QVERIFY2(!notInBuild(), qPrintable(runnerId));
        auto* coreRow = page->findChild<QWidget*>(QStringLiteral("coreSetting-gpu.raytracing"));
        QVERIFY2(!coreRow || !coreRow->isVisibleTo(page), qPrintable(runnerId));
    }
}

// A runner's switch is set on the Runners page for every game and on Game settings for one game:
// Default there is the Runners page's choice, and the game's own choice reaches its runs only.
void TestInGame::runnerSwitchesArePerGame()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    const RunnerSpec* larp = Runners::find(QStringLiteral("larp"));
    QVERIFY(larp);
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), larp->id);
    GameSettingsPage* page = openSettings(garden);
    QTRY_VERIFY_WITH_TIMEOUT(page->findChild<Toggle*>(QStringLiteral("runnerOption-skipIntro")), 5000);
    page->showCategory(SettingCategory::Gameplay);
    auto* skip = page->findChild<Toggle*>(QStringLiteral("runnerOption-skipIntro"));
    auto* reset = page->findChild<QAbstractButton*>(QStringLiteral("reset-runnerOption-skipIntro"));
    QVERIFY(reset);
    QVERIFY2(skip->isChecked(), "Default is the Runners page's choice, on");
    QVERIFY2(!reset->isVisibleTo(page), "nothing to reset before the game chooses");

    const auto tokens = larp->tokens(garden.folder, QDir(garden.folder).filePath(garden.exe), id, QStringLiteral("lockhart"), 0);
    const auto args = [&] { return larp->runArguments(tokens, m_s->settings.runnerOptions(larp->id, id), m_s->settings.gameOverrides(id)); };
    QVERIFY2(args().contains(QStringLiteral("-skipToIIS")), qPrintable(args().join(QLatin1Char(' '))));

    // Off for this game: kept with the game, and its runs leave the switch out
    skip->click();
    QTRY_COMPARE(m_s->settings.gameOverrides(id).value(AppSettings::gameOptionKey(larp->id, QStringLiteral("skipIntro"))), QVariant(false));
    QVERIFY2(!args().contains(QStringLiteral("-skipToIIS")), qPrintable(args().join(QLatin1Char(' '))));
    QVERIFY2(m_s->settings.runnerOptions(larp->id).isEmpty(), "the Runners page's choice is left as it was");
    QTRY_VERIFY(reset->isVisibleTo(page));

    // Reset follows the Runners page again
    reset->click();
    QTRY_VERIFY(!m_s->settings.gameOverrides(id).contains(AppSettings::gameOptionKey(larp->id, QStringLiteral("skipIntro"))));
    m_s->settings.setRunnerOption(larp->id, QStringLiteral("skipIntro"), false);
    QTRY_VERIFY(!skip->isChecked());
    QVERIFY(!args().contains(QStringLiteral("-skipToIIS")));
    skip->click();
    QTRY_VERIFY(args().contains(QStringLiteral("-skipToIIS")));
}

// The XSEmu Core's settings for one game go into its core-settings.toml, which the Core reads at
// start: ray tracing before any Core has sent its schema, then every setting the schema declares
// but the console and the overlay at start (the launcher's rows) and the synthetic title's. Reset
// takes the line out of the file.
void TestInGame::coreSettingsArePerGame()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    GameSettingsPage* page = openSettings(garden);
    const TitleConfig file(Paths::coreSettingsToml(id));

    page->showCategory(SettingCategory::Graphics);
    auto* rt = page->findChild<Toggle*>(QStringLiteral("coreSetting-gpu.raytracing"));
    QVERIFY2(rt && rt->isVisibleTo(page), "ray tracing is offered before the Core has sent its schema");
    QVERIFY2(!rt->isChecked(), "Default is the Core's own, off");
    rt->click();
    QTRY_COMPARE(file.value(QStringLiteral("gpu.raytracing")), QVariant(true));
    auto* rtReset = page->findChild<QAbstractButton*>(QStringLiteral("reset-coreSetting-gpu.raytracing"));
    QTRY_VERIFY(rtReset && rtReset->isVisibleTo(page));
    rtReset->click();
    QTRY_VERIFY(!file.contains(QStringLiteral("gpu.raytracing")));

    // the schema a Core sent replaces the stand-in
    QJsonArray schema = GameOverrides::fallbackCoreSchema();
    for (const char* entry : {R"({"id":"present.frame_cap","group":"Present","label":"Frame cap","help":"0: no cap.","apply":"live","default":0,"type":"int","min":0,"max":360,"unit":"fps"})",
                              R"({"id":"audio.output","group":"Audio","label":"Output","help":"","apply":"restart","default":"wasapi","type":"choice","options":["wasapi","null"]})",
                              R"({"id":"console.profile","group":"System","label":"Console","help":"","apply":"restart","default":"series_s","type":"choice","options":["series_s","series_x"]})",
                              R"({"id":"harness.title","group":"Harness","label":"Synthetic title","help":"","apply":"restart","default":false,"type":"bool"})",
                              R"({"id":"overlay.open","group":"Overlay","label":"Open at start","help":"","apply":"restart","default":false,"type":"bool"})"})
        schema.append(QJsonDocument::fromJson(entry).object());
    m_s->settings.setCoreSettingsSchema(schema);
    QTRY_VERIFY_WITH_TIMEOUT(page->findChild<QLineEdit*>(QStringLiteral("coreSetting-present.frame_cap")), 5000);
    // Graphics: the preset and ray tracing; Display: the overlay at start and the frame cap; Console; Other: the audio output
    QCOMPARE(settingCaptions(), (QStringList{QStringLiteral("Quality preset"), QStringLiteral("Ray tracing"), QStringLiteral("Overlay at start"),
                                             QStringLiteral("Frame cap"), QStringLiteral("Console"), QStringLiteral("Output")}));

    QLineEdit* cap = page->findChild<QLineEdit*>(QStringLiteral("coreSetting-present.frame_cap"));
    QCOMPARE(cap->placeholderText(), QStringLiteral("Default (0 fps)"));
    cap->setText(QStringLiteral("500"));
    emit cap->editingFinished();
    QTRY_COMPARE(file.value(QStringLiteral("present.frame_cap")).toLongLong(), 360); // clamped into its range
    cap->setText({});
    emit cap->editingFinished();
    QTRY_VERIFY(!file.contains(QStringLiteral("present.frame_cap")));

    auto* output = page->findChild<QComboBox*>(QStringLiteral("coreSetting-audio.output"));
    QVERIFY(output);
    output->setCurrentIndex(output->findText(QStringLiteral("null")));
    QTRY_COMPARE(file.value(QStringLiteral("audio.output")).toString(), QStringLiteral("null"));

    // a value F3 saved shows as the game's choice, and Reset all takes it away with the rest
    QVERIFY(TitleConfig(Paths::coreSettingsToml(id)).set(QStringLiteral("gpu.raytracing"), true));
    m_s->settings.setGameOverride(id, QStringLiteral("overlay"), true);
    QTRY_VERIFY(rt->isChecked());
    page->setModifiedOnly(true);
    auto* resetAll = page->findChild<QAbstractButton*>(QStringLiteral("resetAll"));
    QTRY_VERIFY(resetAll && resetAll->isVisibleTo(page));
    resetAll->click();
    page->findChild<QAbstractButton*>(QStringLiteral("resetAllConfirmButton"))->click();
    QTRY_VERIFY(!file.contains(QStringLiteral("gpu.raytracing")));
    QVERIFY(!file.contains(QStringLiteral("audio.output")));
    QVERIFY(!m_s->settings.gameOverrides(id).contains(QStringLiteral("overlay")));
    QTRY_VERIFY(!rt->isChecked());
}

// Game details sums the game's settings up in its Game settings card, and its button opens the page
// for that game, whose back link returns to it.
void TestInGame::gameSettingsOpensFromDetailsWithItsSummary()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    const RunnerSpec* gimzzy = Runners::find(QStringLiteral("larp-gimzzy"));
    QVERIFY(gimzzy);
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), gimzzy->id);
    m_w->showGameDetails(garden);
    QApplication::processEvents();
    GameDetailsPage* details = m_w->gameDetailsPage();
    auto* summary = details->findChild<QLabel*>(QStringLiteral("settingsSummary"));
    QVERIFY(summary);
    QTRY_COMPARE(summary->text(), QStringLiteral("No changes \u00B7 Runs with %1").arg(gimzzy->name));
    m_s->settings.setGameOverride(id, QStringLiteral("rayTracing"), QStringLiteral("reduced"));
    m_s->settings.setGameOverride(id, AppSettings::gameOptionKey(gimzzy->id, QStringLiteral("hdr10")), true);
    QTRY_COMPARE(summary->text(), QStringLiteral("2 changed \u00B7 Runs with %1").arg(gimzzy->name));

    auto* open = details->findChild<QAbstractButton*>(QStringLiteral("openGameSettings"));
    QVERIFY(open && open->isVisibleTo(details));
    open->click();
    GameSettingsPage* page = m_w->gameSettingsPage();
    QTRY_VERIFY(page->isVisible());
    QCOMPARE(page->game().titleId(), id);
    auto* back = page->findChild<QAbstractButton*>(QStringLiteral("backToGame"));
    QVERIFY(back);
    QCOMPARE(back->text(), garden.title());
    back->click();
    QTRY_VERIFY(details->isVisible());
}

// The rail lists the categories that have a row, each with its count; the search matches a row's
// name or its launch variable and narrows the rail with it. Ctrl+F goes to the search.
void TestInGame::categoriesCountTheRowsAndSearchFindsLaunchVariables()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    const RunnerSpec* gimzzy = Runners::find(QStringLiteral("larp-gimzzy"));
    QVERIFY(gimzzy);
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), gimzzy->id);
    m_s->settings.setGameOverride(id, QStringLiteral("rayTracing"), QStringLiteral("reduced"));

    // the counts are the catalog's rows by category, and the console
    QMap<SettingCategory, int> want{{SettingCategory::Console, 1}};
    for (const RunnerSpec::Option& option : gimzzy->options)
        ++want[option.category];
    for (const RunnerSpec::Setting& setting : gimzzy->settings)
        ++want[setting.category];
    const QList<GameOverrides::Row> rows = GameOverrides::rows(m_s->settings, id, gimzzy);
    QMap<SettingCategory, int> counted;
    int modified = 0;
    for (const GameOverrides::Category& c : GameOverrides::categories(rows)) {
        counted.insert(c.category, c.rows);
        modified += c.modified;
    }
    QCOMPARE(counted, want);
    QCOMPARE(modified, 1);
    QCOMPARE(GameOverrides::categories(rows, {}, true).size(), 1); // Modified only: the one category with a change

    GameSettingsPage* page = openSettings(garden);
    const auto railShows = [page] {
        QStringList out;
        for (int c = int(SettingCategory::Graphics); c <= int(SettingCategory::Other); ++c) {
            auto* item = page->findChild<QAbstractButton*>(QStringLiteral("category-") + SettingCategories::label(SettingCategory(c)));
            if (item && item->isVisibleTo(page))
                out << SettingCategories::label(SettingCategory(c));
        }
        return out;
    };
    QStringList categories;
    for (auto it = want.cbegin(); it != want.cend(); ++it)
        categories << SettingCategories::label(it.key());
    QTRY_COMPARE(railShows(), categories);

    // a launch variable finds its row, in its own category
    page->searchBox()->setText(QStringLiteral("larp_hdr"));
    QTRY_COMPARE(railShows(), QStringList{QStringLiteral("Graphics")});
    QCOMPARE(page->category(), SettingCategory::Graphics);
    // HDR10 and the HDR page's rows, each set through a LARP_HDR* variable
    QStringList hdrRows;
    for (const RunnerSpec::Option& option : gimzzy->options) {
        if (std::any_of(option.environment.cbegin(), option.environment.cend(), [](const auto& v) { return v.first.startsWith(QLatin1String("LARP_HDR")); }))
            hdrRows << option.label;
    }
    for (const RunnerSpec::Setting& setting : gimzzy->settings) {
        if (setting.variable.startsWith(QLatin1String("LARP_HDR")))
            hdrRows << setting.label;
    }
    QVERIFY(hdrRows.contains(QStringLiteral("HDR10")) && hdrRows.size() > 1);
    QStringList found = settingCaptions();
    found.sort();
    hdrRows.sort();
    QCOMPARE(found, hdrRows);
    // and words of a name, in any order and case
    page->searchBox()->setText(QStringLiteral("RATE frame"));
    QTRY_COMPARE(railShows(), QStringList{QStringLiteral("Performance")});
    QCOMPARE(page->category(), SettingCategory::Performance);
    QVERIFY(settingCaptions().contains(QStringLiteral("Frame rate")));
    // nothing matches: the card says so
    page->searchBox()->setText(QStringLiteral("no such setting"));
    auto* none = page->findChild<QLabel*>(QStringLiteral("noMatch"));
    QTRY_VERIFY(none && none->isVisibleTo(page));
    QVERIFY(none->text().contains(QStringLiteral("no such setting")));
    page->searchBox()->setText({});
    QTRY_COMPARE(railShows(), categories);
    QVERIFY(none->isHidden());

    // Ctrl+F (the platform's Find) puts the focus in the search; the shortcut is fired by hand, as a
    // window under xvfb without a window manager is never active to get the key
    QShortcut* find = nullptr;
    for (QShortcut* shortcut : page->findChildren<QShortcut*>()) {
        if (shortcut->key() == QKeySequence(QKeySequence::Find))
            find = shortcut;
    }
    QVERIFY2(find, "the page has Find");
    QCOMPARE(find->context(), Qt::WidgetWithChildrenShortcut);
    emit find->activated();
    QTRY_COMPARE(m_w->focusWidget(), page->searchBox()->lineEdit());
}

// Modified only lists every changed setting with its default and this game's value. Reset takes one
// back; Reset all asks first, and resets only this game's settings.
void TestInGame::modifiedOnlyListsChangesAndResetAllAsksFirst()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    const Game coast = fixtureGame(QStringLiteral("Coastline Drive"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    const RunnerSpec* gimzzy = Runners::find(QStringLiteral("larp-gimzzy"));
    QVERIFY(gimzzy);
    const QString hdr = AppSettings::gameOptionKey(gimzzy->id, QStringLiteral("hdr10"));
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), gimzzy->id);
    m_s->settings.setGameOverride(id, QStringLiteral("rayTracing"), QStringLiteral("reduced"));
    m_s->settings.setGameOverride(id, QStringLiteral("frameRate"), QStringLiteral("40"));
    m_s->settings.setGameOverride(id, hdr, true);
    m_s->settings.setGameOverride(coast.titleId(), QStringLiteral("frameRate"), QStringLiteral("40"));
    m_s->settings.setRunnerOption(gimzzy->id, QStringLiteral("detailedLog"), true);

    GameSettingsPage* page = openSettings(garden);
    auto* chip = page->findChild<QAbstractButton*>(QStringLiteral("modifiedOnly"));
    QVERIFY(chip);
    QTRY_COMPARE(chip->accessibleName(), QStringLiteral("Modified only, 3"));
    chip->click();
    QVERIFY(page->modifiedOnly());
    const auto listed = [page] {
        QStringList out;
        for (QWidget* control : page->findChildren<QWidget*>(QRegularExpression(QStringLiteral("^modified-")))) {
            if (control->isVisibleTo(page))
                out << control->objectName();
        }
        out.sort();
        return out;
    };
    QTRY_COMPARE(listed(), (QStringList{QStringLiteral("modified-runnerOption-hdr10"), QStringLiteral("modified-runnerSetting-frameRate"),
                                        QStringLiteral("modified-runnerSetting-rayTracing")}));
    // the table names each row's launch variable and where its default comes from
    QStringList texts;
    for (QLabel* label : page->findChildren<QLabel*>()) {
        if (label->isVisibleTo(page))
            texts << label->text();
    }
    QVERIFY2(texts.contains(QStringLiteral("LARP_HDR")), qPrintable(texts.join(QLatin1Char('|'))));
    QVERIFY(texts.contains(QStringLiteral("Runners page")));
    QVERIFY(texts.contains(QStringLiteral("Runner default")));
    QVERIFY(texts.contains(QStringLiteral("3 modified settings")));

    // one row's Reset
    page->findChild<QAbstractButton*>(QStringLiteral("reset-modified-runnerSetting-frameRate"))->click();
    QTRY_VERIFY(!m_s->settings.gameOverrides(id).contains(QStringLiteral("frameRate")));
    QTRY_COMPARE(listed().size(), 2);

    // Reset all asks first, and Cancel keeps everything
    auto* resetAll = page->findChild<QAbstractButton*>(QStringLiteral("resetAll"));
    QCOMPARE(resetAll->text(), QStringLiteral("Reset all 2"));
    resetAll->click();
    QWidget* confirm = page->findChild<QWidget*>(QStringLiteral("resetAllConfirm"));
    QVERIFY(confirm && confirm->isVisibleTo(page));
    bool says = false;
    for (QLabel* label : confirm->findChildren<QLabel*>())
        says = says || label->text() == QStringLiteral("Other games and global runner settings will stay the same.");
    QVERIFY2(says, "the question says what stays");
    page->findChild<QAbstractButton*>(QStringLiteral("resetAllCancel"))->click();
    QVERIFY(!confirm->isVisibleTo(page));
    QCOMPARE(m_s->settings.gameOverrides(id).value(hdr), QVariant(true));

    resetAll->click();
    page->findChild<QAbstractButton*>(QStringLiteral("resetAllConfirmButton"))->click();
    QTRY_VERIFY(!m_s->settings.gameOverrides(id).contains(hdr));
    QVERIFY(!m_s->settings.gameOverrides(id).contains(QStringLiteral("rayTracing")));
    QCOMPARE(m_s->settings.gameOverrides(id).value(QStringLiteral("runner")).toString(), gimzzy->id);
    QCOMPARE(m_s->settings.gameOverrides(coast.titleId()).value(QStringLiteral("frameRate")).toString(), QStringLiteral("40"));
    QCOMPARE(m_s->settings.runnerOptions(gimzzy->id).value(QStringLiteral("detailedLog")), true);
    QTRY_VERIFY(listed().isEmpty());
    QCOMPARE(chip->accessibleName(), QStringLiteral("Modified only, 0"));
}

// After Runs with moves the game to another runner, Game settings says which changed settings came
// along (a choice both take, under the same key) and which stay saved for the other runner.
void TestInGame::aRunnerChangeSaysWhatCarriedOver()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    const RunnerSpec* gimzzy = Runners::find(QStringLiteral("larp-gimzzy"));
    const RunnerSpec* clancy = Runners::find(QStringLiteral("clancy"));
    QVERIFY(gimzzy && clancy);
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), gimzzy->id);
    m_s->settings.setGameOverride(id, QStringLiteral("frameRate"), QStringLiteral("40"));
    m_s->settings.setGameOverride(id, AppSettings::gameOptionKey(gimzzy->id, QStringLiteral("hdr10")), true);
    m_s->settings.setGameOverride(id, QStringLiteral("device_type"), QStringLiteral("anaconda"));

    const GameOverrides::RunnerSwitch change = GameOverrides::runnerSwitch(m_s->settings, id, gimzzy, clancy);
    QCOMPARE(change.kept.size(), 1);
    QCOMPARE(change.kept.first().key, QStringLiteral("frameRate"));
    QCOMPARE(change.left.size(), 1);
    QCOMPARE(change.left.first().label, QStringLiteral("HDR10"));
    const QString clancyFrameRate = [&] {
        for (const RunnerSpec::Setting& s : clancy->settings) {
            if (s.key == QLatin1String("frameRate"))
                return s.label;
        }
        return QString();
    }();
    const QString expected = QStringLiteral("%1 kept %2 (40). HDR10 is saved for %3 and won't apply here.").arg(clancy->name, clancyFrameRate, gimzzy->name);
    QCOMPARE(GameOverrides::switchNotice(change, gimzzy->name, clancy->name), expected);
    QVERIFY(GameOverrides::switchNotice(GameOverrides::runnerSwitch(m_s->settings, id, gimzzy, gimzzy), gimzzy->name, gimzzy->name).isEmpty());

    GameSettingsPage* page = openSettings(garden);
    QVERIFY(page->notice().isEmpty());
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), clancy->id);
    QTRY_COMPARE(page->notice(), expected);
    // nothing was written: HDR10 is still saved for larp (GIMZZY), and the frame rate is the same key
    QCOMPARE(m_s->settings.gameOverrides(id).value(AppSettings::gameOptionKey(gimzzy->id, QStringLiteral("hdr10"))), QVariant(true));
    QCOMPARE(m_s->settings.gameOverrides(id).value(QStringLiteral("frameRate")).toString(), QStringLiteral("40"));
    auto* dismiss = page->findChild<QAbstractButton*>(QStringLiteral("dismissNotice"));
    QVERIFY(dismiss);
    dismiss->click();
    QVERIFY(page->notice().isEmpty());

    // Game details says it too, when the change is made there
    m_w->showGameDetails(garden);
    QApplication::processEvents();
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), gimzzy->id);
    auto* note = m_w->gameDetailsPage()->findChild<QWidget*>(QStringLiteral("runnerSwitchNotice"));
    QVERIFY(note);
    QTRY_VERIFY(note->isVisibleTo(m_w->gameDetailsPage()));
}

// At the smallest window the launcher allows, every control of Game settings stays inside the page,
// in both views, for the runner with the most rows: nothing is pushed out past the scroll area's edge.
void TestInGame::gameSettingsFitsTheSmallestWindow()
{
    const Game garden = fixtureGame(QStringLiteral("Signal Garden"));
    QTRY_VERIFY_WITH_TIMEOUT(m_s->library.game(garden.titleId()).isValid(), 10000);
    const QString id = garden.titleId();
    const RunnerSpec* widest = nullptr;
    for (const RunnerSpec& r : Runners::curated()) {
        if (!widest || r.options.size() + r.settings.size() > widest->options.size() + widest->settings.size())
            widest = &r;
    }
    QVERIFY(widest);
    m_s->settings.setGameOverride(id, QStringLiteral("runner"), widest->id);
    for (const RunnerSpec::Setting& setting : widest->settings)
        m_s->settings.setGameOverride(id, setting.key, setting.values.last());
    for (const RunnerSpec::Option& option : widest->options)
        m_s->settings.setGameOverride(id, AppSettings::gameOptionKey(widest->id, option.key), !option.on);
    m_w->resize(m_w->minimumSize());
    GameSettingsPage* page = openSettings(garden);
    auto* scroll = page->findChild<QScrollArea*>();
    QVERIFY(scroll);
    const auto outside = [page, scroll] {
        QStringList out;
        const int right = scroll->viewport()->mapTo(page, QPoint(scroll->viewport()->width(), 0)).x();
        for (QWidget* w : page->findChildren<QWidget*>()) {
            if (!w->isVisibleTo(page) || !(qobject_cast<QAbstractButton*>(w) || qobject_cast<QComboBox*>(w) || qobject_cast<SegmentedControl*>(w)))
                continue;
            const int edge = w->mapTo(page, QPoint(w->width(), 0)).x();
            if (edge > right)
                out << QStringLiteral("%1 %2 ends at %3 past %4").arg(QString::fromLatin1(w->metaObject()->className()), w->objectName()).arg(edge).arg(right);
        }
        return out;
    };
    for (int c = int(SettingCategory::Graphics); c <= int(SettingCategory::Other); ++c) {
        page->showCategory(SettingCategory(c));
        QApplication::processEvents();
        QVERIFY2(outside().isEmpty(), qPrintable(outside().join(QLatin1Char('\n'))));
    }
    page->setModifiedOnly(true);
    QApplication::processEvents();
    QVERIFY2(outside().isEmpty(), qPrintable(outside().join(QLatin1Char('\n'))));
}

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("XSEmuLauncherTest"));
    TestInGame t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_ingame.moc"
