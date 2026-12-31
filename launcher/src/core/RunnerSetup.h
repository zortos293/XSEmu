#pragma once

#include "Runner.h"

#include <QDateTime>
#include <QObject>
#include <QSet>

#include <functional>
#include <memory>

class AppSettings;

// A runner's setup steps (RunnerSpec::setup): what each last answered on this PC, and running one with
// the runner's own program. A command runs as the player first; it runs as administrator only through
// run(..., mayElevate = true), which the player's click on its button or its Play prompt asks for, and
// then through Windows' own prompt (Elevator). Nothing here ever elevates on its own.
//
//   for (const RunnerSpec::SetupStep& step : setup.due(spec, gpuVendorId))       // before Play
//       setup.run(spec, step, RunnerSetup::Mode::Quiet, false, [](const RunnerSetup::Result& r) { ... });
//   setup.run(spec, step, RunnerSetup::Mode::Apply, true, done);                  // its button
class RunnerSetup : public QObject {
    Q_OBJECT
public:
    using Step = RunnerSpec::SetupStep;
    using Outcome = Step::Outcome;

    // Quiet: the step's check, else its apply as the player, never elevated: what Play runs unasked. A
    // step with no check that only runs as administrator (Elevate::Always) runs nothing quietly: it keeps
    // the answer of its last apply, NotDone until there is one.
    enum class Mode { Quiet, Apply, Undo };

    // Runs a program as administrator and says how it ended: Windows asks the player first (ShellExecuteEx
    // "runas", one prompt). done(exitCode, error) on the context's thread; error is set when it did not
    // run or its end is not known (the prompt was declined), and exitCode then means nothing. done comes only
    // once the process has ended: past kTimeoutMs it is ended first, so nothing runs beside it.
    class Elevator {
    public:
        virtual ~Elevator() = default;
        virtual void run(const QString& program, const QStringList& args, const QString& workingDir, QObject* context,
                         std::function<void(int exitCode, const QString& error)> done) = 0;
    };
    // Windows' own (ShellExecuteEx "runas"); elsewhere one that says it cannot.
    static std::unique_ptr<Elevator> systemElevator();

    // What a step last answered here. outcome is empty before its first run.
    struct State {
        std::optional<Outcome> outcome;
        QDateTime at;
        QString line;  // the program's last output line, or why it did not run
        bool settled() const { return outcome == Outcome::Done || outcome == Outcome::NotApplicable; }
    };
    struct Result {
        Outcome outcome = Outcome::Failed;
        int exitCode = -1;
        bool elevated = false; // the answer came from the run as administrator
        QString line;          // as State::line
    };

    explicit RunnerSetup(AppSettings& settings, QObject* parent = nullptr);
    ~RunnerSetup() override;

    void setElevator(std::unique_ptr<Elevator> elevator) { m_elevator = std::move(elevator); }

    State state(const QString& runnerId, const QString& key) const;
    // Whether the step is for a PC with this GPU vendor (0: not known yet, which every step is for).
    static bool applies(const Step& step, quint32 gpuVendorId);
    // The steps Play runs first: those for this PC that are not settled, and settled ones that ask to be
    // checked before every Play.
    QList<Step> due(const RunnerSpec& spec, quint32 gpuVendorId) const;
    // The first step for this PC that is not settled; nullptr when none.
    const Step* unsettled(const RunnerSpec& spec, quint32 gpuVendorId) const;

    // The program a step runs, inside the runner's install.
    static QString programPath(const RunnerSpec& spec, const Step& step);
    // How a program is started: itself, or a .ps1 through Windows PowerShell.
    static QPair<QString, QStringList> commandLine(const QString& program, const QStringList& args);
    // The words for an outcome on the runner's page ("Set", "Not set").
    static QString describe(const Step& step, const State& state);

    // Run the step's command for this mode; done(result) once it ended, after the answer is kept. With
    // mayElevate a command the step allows to run as administrator does (Elevate::Always at once, NeedsAdmin
    // after it answered so). An Undo that is done leaves the step NotDone. One run per runner at a time:
    // false (and no done) while that runner has one.
    bool run(const RunnerSpec& spec, const Step& step, Mode mode, bool mayElevate, std::function<void(const Result&)> done = {});
    bool running(const QString& runnerId) const { return m_running.contains(runnerId); }

    static constexpr int kTimeoutMs = 120000;
    // How long a run as the player may take before it is ended (kTimeoutMs; tests shorten it).
    void setTimeoutMs(int ms) { m_timeoutMs = ms; }

signals:
    void changed(const QString& runnerId);

private:
    void runAsPlayer(const RunnerSpec& spec, const QString& program, const QStringList& args, std::function<void(int, const QString&, const QString&)> done);
    void finish(const QString& runnerId, const Step& step, Mode mode, const Result& result, const std::function<void(const Result&)>& done);

    AppSettings& m_settings;
    std::unique_ptr<Elevator> m_elevator;
    QSet<QString> m_running;
    int m_timeoutMs = kTimeoutMs;
};
