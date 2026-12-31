// A runner's setup steps (RunnerSetup): each exit code's meaning, what is kept of each answer, and that a
// command runs as administrator only when asked to and then once, through the elevator (a stand-in here
// that runs fake-setup-step with FAKE_SETUP_ELEVATED=1, as Windows' prompt would run it as administrator).
#include "AppSettings.h"
#include "RunnerInstall.h"
#include "RunnerSetup.h"
#include "shell/LaunchErrors.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

namespace {

using Step = RunnerSpec::SetupStep;
using O = Step::Outcome;
using Mode = RunnerSetup::Mode;

class FakeElevator : public RunnerSetup::Elevator {
public:
    int calls = 0;
    QString decline; // set: the prompt is declined with this
    QStringList lastArgs;
    void run(const QString& program, const QStringList& args, const QString& workingDir, QObject* context,
             std::function<void(int, const QString&)> done) override
    {
        ++calls;
        lastArgs = args;
        const QString declined = decline;
        QTimer::singleShot(0, context, [program, args, workingDir, done, declined] {
            if (!declined.isEmpty()) {
                done(-1, declined);
                return;
            }
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("FAKE_SETUP_ELEVATED"), QStringLiteral("1"));
            p.setProcessEnvironment(env);
            p.setWorkingDirectory(workingDir);
            p.start(program, args);
            p.waitForFinished(30000);
            done(p.exitCode(), {});
        });
    }
};

Step::Command command(const QString& mode, const QHash<int, O>& codes) { return {{mode}, codes}; }

}

class TestRunnerSetup : public QObject {
    Q_OBJECT

private slots:
    void init();
    void itRunsAsAdministratorOnlyAfterNeedsAdminAndOnlyWhenAsked();
    void neverElevatesAStepThatSaysNever();
    void anAlwaysStepGoesStraightToTheElevatorAndUndoes();
    void anAlwaysStepWithNoCheckRunsNothingQuietly();
    void aDeclinedPromptIsAFailureThatSaysSo();
    void codesNotListedFailAndNotApplicableIsSettled();
    void aRunPastItsTimeIsStoppedAndSaysSo();
    void dueStepsFollowTheGpuAndWhatIsKept();
    void oneRunPerRunnerAtATime();
    void theRunnersClearedEnvironmentDoesNotReachIt();
    void aPowerShellScriptRunsThroughPowerShell();
    void anExitSaysTheHint();
    void anUndoAfterAnUpdateStillFindsWhatTheApplyKept();

private:
    // One runner with one step whose program is the stand-in; its "setting" lives in m_dir.
    RunnerSpec spec(const Step& step) const
    {
        RunnerSpec s;
        s.id = QStringLiteral("fake-runner");
        s.name = QStringLiteral("Fake runner");
        s.setup = {step};
        return s;
    }
    Step step(Step::Elevate elevate) const
    {
        Step st;
        st.key = QStringLiteral("driverSetting");
        st.label = QStringLiteral("driver setting");
        st.action = QStringLiteral("Set driver setting");
        st.program = QStringLiteral(XSEMU_FAKE_SETUP_STEP);
        st.apply = command(QStringLiteral("set"), {{0, O::Done}, {1, O::Failed}, {2, O::NeedsAdmin}, {3, O::NotApplicable}});
        st.elevate = elevate;
        return st;
    }
    RunnerSetup::Result runAndWait(RunnerSetup& setup, const RunnerSpec& s, const Step& st, Mode mode, bool mayElevate)
    {
        RunnerSetup::Result out;
        bool ended = false;
        if (!setup.run(s, st, mode, mayElevate, [&](const RunnerSetup::Result& r) {
                out = r;
                ended = true;
            }))
            return {O::Failed, -1, false, QStringLiteral("refused")};
        if (!QTest::qWaitFor([&] { return ended; }, 30000))
            return {O::Failed, -1, false, QStringLiteral("timed out")};
        return out;
    }
    QStringList log() const
    {
        QFile f(m_dir->filePath(QStringLiteral("log.txt")));
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
            return {};
        return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    }
    bool settingSet() const { return QFile::exists(m_dir->filePath(QStringLiteral("setting"))); }

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<AppSettings> m_settings;
    std::unique_ptr<RunnerSetup> m_setup;
    FakeElevator* m_elevator = nullptr;
};

void TestRunnerSetup::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    qputenv("FAKE_SETUP_STATE", m_dir->filePath(QStringLiteral("setting")).toUtf8());
    qputenv("FAKE_SETUP_LOG", m_dir->filePath(QStringLiteral("log.txt")).toUtf8());
    qunsetenv("FAKE_SETUP_ELEVATED");
    m_settings = std::make_unique<AppSettings>(m_dir->filePath(QStringLiteral("settings.ini")));
    m_setup = std::make_unique<RunnerSetup>(*m_settings);
    auto elevator = std::make_unique<FakeElevator>();
    m_elevator = elevator.get();
    m_setup->setElevator(std::move(elevator));
}

void TestRunnerSetup::itRunsAsAdministratorOnlyAfterNeedsAdminAndOnlyWhenAsked()
{
    const Step st = step(Step::Elevate::NeedsAdmin);
    const RunnerSpec s = spec(st);
    QVERIFY(!m_setup->state(s.id, st.key).outcome);

    // what Play runs unasked: the apply as the player, which says it needs administrator rights
    RunnerSetup::Result r = runAndWait(*m_setup, s, st, Mode::Quiet, true);
    QCOMPARE(r.outcome, O::NeedsAdmin);
    QCOMPARE(r.exitCode, 2);
    QVERIFY(!r.elevated);
    QCOMPARE(r.line, QStringLiteral("writing the setting needs administrator rights"));
    QCOMPARE(m_elevator->calls, 0);
    QCOMPARE(m_setup->state(s.id, st.key).outcome, O::NeedsAdmin);
    QVERIFY(!m_setup->state(s.id, st.key).settled());

    // an apply the player did not ask to elevate does not
    r = runAndWait(*m_setup, s, st, Mode::Apply, false);
    QCOMPARE(r.outcome, O::NeedsAdmin);
    QCOMPARE(m_elevator->calls, 0);
    QVERIFY(!settingSet());

    // asked: as the player first, then once as administrator, and it is kept as set
    r = runAndWait(*m_setup, s, st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::Done);
    QVERIFY(r.elevated);
    QCOMPARE(m_elevator->calls, 1);
    QVERIFY(settingSet());
    QCOMPARE(log(), (QStringList{QStringLiteral("set 0"), QStringLiteral("set 0"), QStringLiteral("set 0"), QStringLiteral("set 1")}));
    const RunnerSetup::State kept = m_setup->state(s.id, st.key);
    QCOMPARE(kept.outcome, O::Done);
    QVERIFY(kept.settled());
    QVERIFY(kept.at.isValid());

    // a fresh RunnerSetup reads the same answer (it is in the settings, not in memory)
    RunnerSetup again(*m_settings);
    QCOMPARE(again.state(s.id, st.key).outcome, O::Done);

    // set already: the player's run says so, and nothing more runs as administrator
    r = runAndWait(*m_setup, s, st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::Done);
    QVERIFY(!r.elevated);
    QCOMPARE(m_elevator->calls, 1);
}

void TestRunnerSetup::neverElevatesAStepThatSaysNever()
{
    const Step st = step(Step::Elevate::Never);
    const RunnerSetup::Result r = runAndWait(*m_setup, spec(st), st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::NeedsAdmin);
    QCOMPARE(m_elevator->calls, 0);
    QVERIFY(!settingSet());
}

void TestRunnerSetup::anAlwaysStepGoesStraightToTheElevatorAndUndoes()
{
    Step st = step(Step::Elevate::Always);
    st.check = command(QStringLiteral("status"), {{0, O::Done}, {1, O::NotDone}});
    st.undo = command(QStringLiteral("remove"), {{0, O::Done}, {2, O::NeedsAdmin}});
    st.undoAction = QStringLiteral("Remove driver setting");
    const RunnerSpec s = spec(st);

    // Play's quiet run is the check, never the script that needs administrator rights
    RunnerSetup::Result r = runAndWait(*m_setup, s, st, Mode::Quiet, true);
    QCOMPARE(r.outcome, O::NotDone);
    QCOMPARE(log(), QStringList{QStringLiteral("status 0")});

    r = runAndWait(*m_setup, s, st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::Done);
    QVERIFY(r.elevated);
    QCOMPARE(m_elevator->calls, 1);
    QCOMPARE(m_elevator->lastArgs, QStringList{QStringLiteral("set")});
    QCOMPARE(log(), (QStringList{QStringLiteral("status 0"), QStringLiteral("set 1")})); // no run as the player first
    QVERIFY(settingSet());

    r = runAndWait(*m_setup, s, st, Mode::Undo, true);
    QCOMPARE(r.outcome, O::Done);
    QCOMPARE(m_elevator->calls, 2);
    QCOMPARE(m_elevator->lastArgs, QStringList{QStringLiteral("remove")});
    QVERIFY(!settingSet());
    QCOMPARE(m_setup->state(s.id, st.key).outcome, O::NotDone); // undone: no longer set

    // without the player's word an undo does not elevate, and an elevated answer of needsAdmin is a failure
    r = runAndWait(*m_setup, s, st, Mode::Undo, false);
    QCOMPARE(r.outcome, O::NeedsAdmin);
    QCOMPARE(m_elevator->calls, 2);

    // a step with no undo has nothing to run
    Step noUndo = step(Step::Elevate::Always);
    QVERIFY(!m_setup->run(spec(noUndo), noUndo, Mode::Undo, true));
}

void TestRunnerSetup::anAlwaysStepWithNoCheckRunsNothingQuietly()
{
    Step st = step(Step::Elevate::Always);
    st.key = QStringLiteral("unchecked");
    const RunnerSpec s = spec(st);
    RunnerSetup::Result r = runAndWait(*m_setup, s, st, Mode::Quiet, true);
    QCOMPARE(r.outcome, O::NotDone);
    QVERIFY(log().isEmpty()); // the admin-only command never ran as the player
    QCOMPARE(m_setup->due(s, 0).size(), 1);

    r = runAndWait(*m_setup, s, st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::Done);
    QCOMPARE(log(), QStringList{QStringLiteral("set 1")});
    // set once: kept, and not due again
    QVERIFY(m_setup->due(s, 0).isEmpty());
    r = runAndWait(*m_setup, s, st, Mode::Quiet, true);
    QCOMPARE(r.outcome, O::Done);
    QCOMPARE(log(), QStringList{QStringLiteral("set 1")});
}

void TestRunnerSetup::aDeclinedPromptIsAFailureThatSaysSo()
{
    const Step st = step(Step::Elevate::NeedsAdmin);
    m_elevator->decline = QStringLiteral("The administrator prompt was declined, so nothing changed.");
    const RunnerSetup::Result r = runAndWait(*m_setup, spec(st), st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::Failed);
    QVERIFY(r.elevated);
    QCOMPARE(r.line, m_elevator->decline);
    const RunnerSetup::State kept = m_setup->state(QStringLiteral("fake-runner"), st.key);
    QCOMPARE(kept.outcome, O::Failed);
    QCOMPARE(kept.line, m_elevator->decline);
    QVERIFY(!settingSet());
}

void TestRunnerSetup::codesNotListedFailAndNotApplicableIsSettled()
{
    Step st = step(Step::Elevate::NeedsAdmin);
    st.apply.args = {QStringLiteral("odd")};
    RunnerSetup::Result r = runAndWait(*m_setup, spec(st), st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::Failed);
    QCOMPARE(r.exitCode, 42);
    QCOMPARE(m_elevator->calls, 0);

    st.apply.args = {QStringLiteral("na")};
    r = runAndWait(*m_setup, spec(st), st, Mode::Quiet, false);
    QCOMPARE(r.outcome, O::NotApplicable);
    QVERIFY(m_setup->state(QStringLiteral("fake-runner"), st.key).settled());

    // a program that is not there fails with why
    st.program = m_dir->filePath(QStringLiteral("missing.exe"));
    r = runAndWait(*m_setup, spec(st), st, Mode::Quiet, false);
    QCOMPARE(r.outcome, O::Failed);
    QVERIFY2(r.line.startsWith(QStringLiteral("It could not start")), qPrintable(r.line));
}

void TestRunnerSetup::aRunPastItsTimeIsStoppedAndSaysSo()
{
    Step st = step(Step::Elevate::Never);
    st.apply.args = {QStringLiteral("hang")};
    m_setup->setTimeoutMs(2000);
    const RunnerSetup::Result r = runAndWait(*m_setup, spec(st), st, Mode::Quiet, false);
    QCOMPARE(r.outcome, O::Failed);
    QCOMPARE(r.exitCode, -1);
    QCOMPARE(r.line, QStringLiteral("It did not finish within 2 seconds and was stopped."));
    QVERIFY(!m_setup->running(QStringLiteral("fake-runner")));
}

void TestRunnerSetup::dueStepsFollowTheGpuAndWhatIsKept()
{
    Step st = step(Step::Elevate::NeedsAdmin);
    st.gpu = RunnerSpec::Vendor::Nvidia;
    RunnerSpec s = spec(st);
    QVERIFY(RunnerSetup::applies(st, 0)); // the GPU not known yet: the step's own check decides
    QVERIFY(RunnerSetup::applies(st, Runners::kVendorNvidia));
    QVERIFY(!RunnerSetup::applies(st, Runners::kVendorAmd));
    QCOMPARE(m_setup->due(s, Runners::kVendorNvidia).size(), 1);
    QVERIFY(m_setup->due(s, Runners::kVendorAmd).isEmpty());
    QVERIFY(m_setup->unsettled(s, Runners::kVendorNvidia));
    QVERIFY(!m_setup->unsettled(s, Runners::kVendorAmd));

    QVERIFY(QFile(m_dir->filePath(QStringLiteral("setting"))).open(QIODevice::WriteOnly));
    QCOMPARE(runAndWait(*m_setup, s, st, Mode::Quiet, false).outcome, O::Done);
    // set: no longer due before Play, unless the step asks to be checked every time
    QVERIFY(m_setup->due(s, Runners::kVendorNvidia).isEmpty());
    QVERIFY(!m_setup->unsettled(s, Runners::kVendorNvidia));
    s.setup.first().checkEveryPlay = true;
    QCOMPARE(m_setup->due(s, Runners::kVendorNvidia).size(), 1);
    QVERIFY(!m_setup->unsettled(s, Runners::kVendorNvidia));
}

void TestRunnerSetup::oneRunPerRunnerAtATime()
{
    const Step st = step(Step::Elevate::NeedsAdmin);
    const RunnerSpec s = spec(st);
    QSignalSpy changed(m_setup.get(), &RunnerSetup::changed);
    bool ended = false;
    QVERIFY(m_setup->run(s, st, Mode::Quiet, false, [&ended](const RunnerSetup::Result&) { ended = true; }));
    QVERIFY(m_setup->running(s.id));
    QVERIFY(!m_setup->run(s, st, Mode::Apply, true));
    QVERIFY(QTest::qWaitFor([&ended] { return ended; }, 30000));
    QVERIFY(!m_setup->running(s.id));
    QCOMPARE(changed.count(), 2); // started, ended
    QCOMPARE(changed.first().first().toString(), s.id);
    QCOMPARE(m_elevator->calls, 0);
}

void TestRunnerSetup::theRunnersClearedEnvironmentDoesNotReachIt()
{
    Step st = step(Step::Elevate::Never);
    st.apply.args = {QStringLiteral("na")};
    RunnerSpec s = spec(st);
    qputenv("FAKE_SETUP_CLEARED", "1");
    RunnerSetup::Result r = runAndWait(*m_setup, s, st, Mode::Quiet, false);
    QCOMPARE(r.outcome, O::NotApplicable);
    QCOMPARE(r.line, QStringLiteral("FAKE_SETUP_CLEARED reached the command"));
    s.clearEnvironment = {QStringLiteral("FAKE_SETUP_CLEARED")};
    r = runAndWait(*m_setup, s, st, Mode::Quiet, false);
    qunsetenv("FAKE_SETUP_CLEARED");
    QCOMPARE(r.outcome, O::NotApplicable);
    QCOMPARE(r.line, QStringLiteral("nothing to set here"));
}

void TestRunnerSetup::aPowerShellScriptRunsThroughPowerShell()
{
    const auto [program, args] = RunnerSetup::commandLine(QStringLiteral("/runners/x/app/bin/profile.ps1"), {QStringLiteral("-Status")});
    QVERIFY2(program.contains(QStringLiteral("powershell"), Qt::CaseInsensitive) || program == QLatin1String("pwsh"), qPrintable(program));
    QCOMPARE(args.mid(0, 4), (QStringList{QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"), QStringLiteral("-File")}));
    QVERIFY(args.at(4).endsWith(QStringLiteral("profile.ps1")));
    QCOMPARE(args.last(), QStringLiteral("-Status"));
    const auto exe = RunnerSetup::commandLine(QStringLiteral("/runners/x/app/bin/larp.exe"), {QStringLiteral("nvprofile")});
    QCOMPARE(exe.first, QStringLiteral("/runners/x/app/bin/larp.exe"));
    QCOMPARE(exe.second, QStringList{QStringLiteral("nvprofile")});

    RunnerSpec s;
    s.id = QStringLiteral("larp");
    s.executable = QStringLiteral("bin/larp.exe");
    Step own;
    QVERIFY(RunnerSetup::programPath(s, own).endsWith(QStringLiteral("app/bin/larp.exe")));
    own.program = QStringLiteral("Gimzzy-Larp1/bin/nvidia-profile.ps1");
    QVERIFY(RunnerSetup::programPath(s, own).endsWith(QStringLiteral("app/Gimzzy-Larp1/bin/nvidia-profile.ps1")));
}

void TestRunnerSetup::anExitSaysTheHint()
{
    EmulatorController::ExitInfo info;
    info.kind = EmulatorController::ExitInfo::Kind::DeviceRemoved;
    const QString plain = LaunchErrors::describeExit(info).body;
    info.hint = QStringLiteral("larp needs the NVIDIA driver profile, which is not set on this PC.");
    const QString hinted = LaunchErrors::describeExit(info).body;
    QCOMPARE(hinted, plain + QLatin1Char(' ') + info.hint);
}


// A step whose apply keeps a backup inside the install (its state): an update moves the runner to a new
// copy and keeps the old one for a rollback, and carries the backup into the new copy, so Remove run
// from there still finds it and puts the setting back. A rollback carries it the other way.
void TestRunnerSetup::anUndoAfterAnUpdateStillFindsWhatTheApplyKept()
{
    qputenv("XSEMU_RUNNERS_DIR", m_dir->filePath(QStringLiteral("runners")).toUtf8());
    Step st = step(Step::Elevate::Always);
    st.check = command(QStringLiteral("status"), {{0, O::Done}, {1, O::NotDone}});
    st.undo = command(QStringLiteral("remove"), {{0, O::Done}, {2, O::NeedsAdmin}});
    st.undoAction = QStringLiteral("Remove driver setting");
    st.state = {QStringLiteral("kept/profile-backup.txt")};
    RunnerSpec s = spec(st);
    s.install = RunnerSpec::Install::ReleaseAsset;
    s.linuxBuild.support = RunnerSpec::LinuxSupport::Supported;
    s.executable = QStringLiteral("engine.exe");
    s.assetName = QStringLiteral("engine.exe");
    const auto install = [this, &s](const QString& tag, const QByteArray& bytes) {
        const QString asset = m_dir->filePath(tag + QStringLiteral(".exe"));
        QFile f(asset);
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
            return QStringLiteral("could not write the asset");
        f.close();
        s.releaseTag = tag;
        s.assetUrl = QUrl::fromLocalFile(asset).toString();
        s.assetSha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        RunnerInstall in(s);
        QSignalSpy done(&in, &RunnerInstall::finished);
        in.start();
        if (!done.wait(30000))
            return QStringLiteral("timed out");
        return done.first().at(0).toBool() ? QString() : done.first().at(1).toString();
    };
    QString failed = install(QStringLiteral("v1"), "first build\n");
    QVERIFY2(failed.isEmpty(), qPrintable(failed));
    const QString app = s.installDir();
    const QString backup = QDir(app).filePath(st.state.first());
    QVERIFY(QDir().mkpath(QFileInfo(backup).absolutePath()));
    qputenv("FAKE_SETUP_BACKUP", backup.toUtf8());

    RunnerSetup::Result r = runAndWait(*m_setup, s, st, Mode::Apply, true);
    QCOMPARE(r.outcome, O::Done);
    QVERIFY(settingSet());
    QVERIFY(QFile::exists(backup));

    failed = install(QStringLiteral("v2"), "second build\n");
    QVERIFY2(failed.isEmpty(), qPrintable(failed));
    QFile exe(QDir(app).filePath(s.executable));
    QVERIFY(exe.open(QIODevice::ReadOnly));
    QCOMPARE(exe.readAll(), QByteArray("second build\n"));
    QVERIFY(QFile::exists(backup));                                               // carried into the new copy
    QVERIFY(QFile::exists(QDir(app + QStringLiteral(".old")).filePath(st.state.first()))); // and kept in the old one

    r = runAndWait(*m_setup, s, st, Mode::Undo, true);
    QCOMPARE(r.outcome, O::Done);
    QVERIFY(!settingSet()); // the backup was found, so the setting was put back
    QVERIFY(!QFile::exists(backup));

    // a rollback makes the restored copy hold what the copy it puts aside holds: nothing, now
    QVERIFY(RunnerInstall::carrySetupState(s, app, app + QStringLiteral(".old")));
    QVERIFY(!QFile::exists(QDir(app + QStringLiteral(".old")).filePath(st.state.first())));
    qunsetenv("FAKE_SETUP_BACKUP");
    qunsetenv("XSEMU_RUNNERS_DIR");
}

QTEST_MAIN(TestRunnerSetup)
#include "tst_runnersetup.moc"
