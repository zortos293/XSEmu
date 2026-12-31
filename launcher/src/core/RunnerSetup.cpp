#include "RunnerSetup.h"

#include "AppSettings.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>

#include <objbase.h>
#include <shellapi.h>
#endif

namespace {

using Outcome = RunnerSpec::SetupStep::Outcome;

const QList<QPair<Outcome, QString>>& outcomeNames()
{
    static const QList<QPair<Outcome, QString>> names = {{Outcome::Done, QStringLiteral("done")},
                                                         {Outcome::NotDone, QStringLiteral("notDone")},
                                                         {Outcome::NeedsAdmin, QStringLiteral("needsAdmin")},
                                                         {Outcome::Failed, QStringLiteral("failed")},
                                                         {Outcome::NotApplicable, QStringLiteral("notApplicable")}};
    return names;
}

QString outcomeName(Outcome o)
{
    for (const auto& [outcome, name] : outcomeNames()) {
        if (outcome == o)
            return name;
    }
    return {};
}

std::optional<Outcome> outcomeFrom(const QString& name)
{
    for (const auto& [outcome, n] : outcomeNames()) {
        if (n == name)
            return outcome;
    }
    return std::nullopt;
}

QString lastLine(const QByteArray& output)
{
    const QStringList lines = QString::fromLocal8Bit(output).split(QLatin1Char('\n'));
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        const QString line = it->trimmed();
        if (!line.isEmpty())
            return line.left(400);
    }
    return {};
}

#ifdef Q_OS_WIN
// One argument as CommandLineToArgvW reads it back.
QString quoted(const QString& arg)
{
    if (!arg.isEmpty() && !arg.contains(QRegularExpression(QStringLiteral("[\\s\"]"))))
        return arg;
    QString out = QStringLiteral("\"");
    int slashes = 0;
    for (const QChar c : arg) {
        if (c == QLatin1Char('\\')) {
            ++slashes;
            continue;
        }
        out += QString(c == QLatin1Char('"') ? slashes * 2 + 1 : slashes, QLatin1Char('\\'));
        slashes = 0;
        out += c;
    }
    out += QString(slashes * 2, QLatin1Char('\\'));
    return out + QLatin1Char('"');
}

class WindowsElevator final : public RunnerSetup::Elevator {
public:
    void run(const QString& program, const QStringList& args, const QString& workingDir, QObject* context,
             std::function<void(int, const QString&)> done) override
    {
        QStringList parts;
        for (const QString& a : args)
            parts << quoted(a);
        const QString params = parts.join(QLatin1Char(' '));
        const QString file = QDir::toNativeSeparators(program);
        const QString dir = QDir::toNativeSeparators(workingDir);
        QPointer<QObject> ctx(context);
        QThread* t = QThread::create([file, params, dir, ctx, done] {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof(info);
            info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            info.lpVerb = L"runas";
            info.lpFile = reinterpret_cast<LPCWSTR>(file.utf16());
            info.lpParameters = reinterpret_cast<LPCWSTR>(params.utf16());
            info.lpDirectory = reinterpret_cast<LPCWSTR>(dir.utf16());
            info.nShow = SW_HIDE;
            int code = -1;
            QString error;
            if (!ShellExecuteExW(&info)) {
                const DWORD e = GetLastError();
                error = e == ERROR_CANCELLED ? QStringLiteral("The administrator prompt was declined, so nothing changed.")
                                             : QStringLiteral("Windows could not start it as administrator (error %1).").arg(e);
            } else if (!info.hProcess) {
                error = QStringLiteral("Windows started it as administrator but gave no way to see how it ended.");
            } else {
                // past the time limit it is ended; the runner stays busy until it really has, as an
                // administrator process still running could change what the step sets after a retry
                DWORD waited = WaitForSingleObject(info.hProcess, DWORD(RunnerSetup::kTimeoutMs));
                if (waited == WAIT_TIMEOUT) {
                    TerminateProcess(info.hProcess, 1);
                    waited = WaitForSingleObject(info.hProcess, INFINITE);
                    error = QStringLiteral("It did not finish within %1 minutes as administrator and was stopped.").arg(RunnerSetup::kTimeoutMs / 60000);
                } else if (waited != WAIT_OBJECT_0) {
                    error = QStringLiteral("Windows could not say how it ended as administrator (error %1).").arg(GetLastError());
                } else {
                    DWORD exitCode = 0;
                    GetExitCodeProcess(info.hProcess, &exitCode);
                    code = int(exitCode);
                }
                CloseHandle(info.hProcess);
            }
            if (SUCCEEDED(com))
                CoUninitialize();
            if (QObject* receiver = ctx.data())
                QMetaObject::invokeMethod(receiver, [done, code, error] { done(code, error); }, Qt::QueuedConnection);
        });
        QObject::connect(t, &QThread::finished, t, &QObject::deleteLater);
        t->start();
    }
};
#else
class NoElevator final : public RunnerSetup::Elevator {
public:
    void run(const QString&, const QStringList&, const QString&, QObject* context, std::function<void(int, const QString&)> done) override
    {
        QMetaObject::invokeMethod(context, [done] { done(-1, QStringLiteral("Running as administrator is only offered on Windows.")); }, Qt::QueuedConnection);
    }
};
#endif

}

std::unique_ptr<RunnerSetup::Elevator> RunnerSetup::systemElevator()
{
#ifdef Q_OS_WIN
    return std::make_unique<WindowsElevator>();
#else
    return std::make_unique<NoElevator>();
#endif
}

RunnerSetup::RunnerSetup(AppSettings& settings, QObject* parent)
    : QObject(parent)
    , m_settings(settings)
    , m_elevator(systemElevator())
{
}

RunnerSetup::~RunnerSetup() = default;

RunnerSetup::State RunnerSetup::state(const QString& runnerId, const QString& key) const
{
    const QVariantMap m = m_settings.runnerSetup(runnerId).value(key).toMap();
    State s;
    s.outcome = outcomeFrom(m.value(QStringLiteral("outcome")).toString());
    s.at = QDateTime::fromString(m.value(QStringLiteral("at")).toString(), Qt::ISODate);
    s.line = m.value(QStringLiteral("line")).toString();
    return s;
}

bool RunnerSetup::applies(const Step& step, quint32 gpuVendorId)
{
    switch (step.gpu) {
    case RunnerSpec::Vendor::Any: return true;
    case RunnerSpec::Vendor::Nvidia: return gpuVendorId == 0 || gpuVendorId == Runners::kVendorNvidia;
    case RunnerSpec::Vendor::Amd: return gpuVendorId == 0 || gpuVendorId == Runners::kVendorAmd;
    }
    return true;
}

QList<RunnerSpec::SetupStep> RunnerSetup::due(const RunnerSpec& spec, quint32 gpuVendorId) const
{
    QList<Step> out;
    for (const Step& step : spec.setup) {
        if (applies(step, gpuVendorId) && (step.checkEveryPlay || !state(spec.id, step.key).settled()))
            out << step;
    }
    return out;
}

const RunnerSpec::SetupStep* RunnerSetup::unsettled(const RunnerSpec& spec, quint32 gpuVendorId) const
{
    for (const Step& step : spec.setup) {
        if (applies(step, gpuVendorId) && !state(spec.id, step.key).settled())
            return &step;
    }
    return nullptr;
}

QString RunnerSetup::programPath(const RunnerSpec& spec, const Step& step)
{
    return QDir::cleanPath(QDir(spec.installDir()).filePath(step.program.isEmpty() ? spec.executable : step.program));
}

QPair<QString, QStringList> RunnerSetup::commandLine(const QString& program, const QStringList& args)
{
    if (!program.endsWith(QLatin1String(".ps1"), Qt::CaseInsensitive))
        return {program, args};
#ifdef Q_OS_WIN
    const QString shell = QDir(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows"))).filePath(QStringLiteral("System32/WindowsPowerShell/v1.0/powershell.exe"));
#else
    const QString shell = QStringLiteral("pwsh");
#endif
    return {QDir::toNativeSeparators(shell),
            QStringList{QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"), QStringLiteral("-File"), QDir::toNativeSeparators(program)}
                + args};
}

QString RunnerSetup::describe(const Step& step, const State& state)
{
    Q_UNUSED(step);
    if (!state.outcome)
        return QStringLiteral("Not checked on this PC yet");
    const QString when = state.at.isValid() ? QStringLiteral(" \u00B7 checked %1").arg(QLocale().toString(state.at.toLocalTime(), QLocale::ShortFormat)) : QString();
    switch (*state.outcome) {
    case Outcome::Done: return QStringLiteral("Set") + when;
    case Outcome::NotApplicable: return QStringLiteral("Not needed on this PC") + when;
    case Outcome::NotDone: return QStringLiteral("Not set") + when;
    case Outcome::NeedsAdmin: return QStringLiteral("Not set: writing it needs administrator rights") + when;
    case Outcome::Failed: return QStringLiteral("Failed") + when;
    }
    return {};
}

void RunnerSetup::runAsPlayer(const RunnerSpec& spec, const QString& program, const QStringList& args,
                              std::function<void(int, const QString&, const QString&)> done)
{
    auto* p = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const QString& name : spec.clearEnvironment)
        env.remove(name);
    p->setProcessEnvironment(env);
    p->setWorkingDirectory(QFileInfo(program).absolutePath());
    p->setProcessChannelMode(QProcess::MergedChannels);
    auto ended = std::make_shared<bool>(false);
    auto end = [p, ended, done](int code, const QString& error) {
        if (*ended)
            return;
        *ended = true;
        const QString line = lastLine(p->readAll());
        p->deleteLater();
        done(code, line, error);
    };
    auto* timer = new QTimer(p);
    timer->setSingleShot(true);
    auto timedOut = std::make_shared<bool>(false);
    const QString late = QStringLiteral("It did not finish within %1 seconds and was stopped.").arg(m_timeoutMs / 1000);
    connect(timer, &QTimer::timeout, p, [p, end, timedOut, late] {
        *timedOut = true;
        p->kill();
        if (!p->waitForFinished(10000))
            end(-1, late);
    });
    connect(p, &QProcess::finished, p, [end, timedOut, late](int code, QProcess::ExitStatus status) {
        end(*timedOut ? -1 : code, *timedOut ? late : status == QProcess::CrashExit ? QStringLiteral("It crashed (exit code %1).").arg(code) : QString());
    });
    connect(p, &QProcess::errorOccurred, p, [p, end](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            end(-1, QStringLiteral("It could not start: %1").arg(p->errorString()));
    });
    const auto [exe, argv] = commandLine(program, args);
    timer->start(m_timeoutMs);
    p->start(exe, argv);
}

bool RunnerSetup::run(const RunnerSpec& spec, const Step& step, Mode mode, bool mayElevate, std::function<void(const Result&)> done)
{
    if (m_running.contains(spec.id) || (mode == Mode::Undo && !step.undo))
        return false;
    // a step that only works as administrator and has no check cannot be asked quietly: it is not set
    // until the player sets it
    if (mode == Mode::Quiet && !step.check && step.elevate == Step::Elevate::Always) {
        Result r;
        r.outcome = state(spec.id, step.key).settled() ? *state(spec.id, step.key).outcome : Outcome::NotDone;
        r.line = r.outcome == Outcome::NotDone ? QStringLiteral("Not set by the launcher yet; it has no check of its own.") : state(spec.id, step.key).line;
        m_running.insert(spec.id);
        QMetaObject::invokeMethod(this, [this, runnerId = spec.id, step, mode, r, done] { finish(runnerId, step, mode, r, done); }, Qt::QueuedConnection);
        return true;
    }
    const Step::Command command = mode == Mode::Undo ? *step.undo : mode == Mode::Quiet && step.check ? *step.check : step.apply;
    const bool elevating = mode != Mode::Quiet && mayElevate;
    const QString program = programPath(spec, step);
    const QString runnerId = spec.id;
    m_running.insert(runnerId);
    emit changed(runnerId);

    auto elevated = [this, runnerId, step, mode, command, program, done] {
        const auto [exe, argv] = commandLine(program, command.args);
        m_elevator->run(exe, argv, QFileInfo(program).absolutePath(), this, [this, runnerId, step, mode, command, done](int code, const QString& error) {
            Result r;
            r.elevated = true;
            r.exitCode = code;
            if (!error.isEmpty()) {
                r.line = error;
            } else {
                r.outcome = command.outcome(code);
                // as administrator it cannot need administrator rights: something else is wrong
                if (r.outcome == Outcome::NeedsAdmin)
                    r.outcome = Outcome::Failed;
                if (r.outcome != Outcome::Done && r.outcome != Outcome::NotApplicable)
                    r.line = QStringLiteral("As administrator it ended with exit code %1.").arg(code);
            }
            finish(runnerId, step, mode, r, done);
        });
    };
    if (elevating && step.elevate == Step::Elevate::Always) {
        elevated();
        return true;
    }
    runAsPlayer(spec, program, command.args, [this, runnerId, step, mode, command, elevating, elevated, done](int code, const QString& line, const QString& error) {
        Result r;
        r.exitCode = code;
        r.line = error.isEmpty() ? line : error;
        r.outcome = error.isEmpty() ? command.outcome(code) : Outcome::Failed;
        if (r.outcome == Outcome::NeedsAdmin && elevating && step.elevate != Step::Elevate::Never) {
            elevated();
            return;
        }
        finish(runnerId, step, mode, r, done);
    });
    return true;
}

void RunnerSetup::finish(const QString& runnerId, const Step& step, Mode mode, const Result& result, const std::function<void(const Result&)>& done)
{
    State kept = state(runnerId, step.key);
    if (mode == Mode::Undo) {
        if (result.outcome == Outcome::Done || result.outcome == Outcome::NotApplicable)
            kept.outcome = Outcome::NotDone;
    } else {
        kept.outcome = result.outcome;
    }
    kept.at = QDateTime::currentDateTimeUtc();
    kept.line = result.line;
    m_settings.setRunnerSetup(runnerId, step.key,
                              {{QStringLiteral("outcome"), kept.outcome ? outcomeName(*kept.outcome) : QString()},
                               {QStringLiteral("at"), kept.at.toString(Qt::ISODate)},
                               {QStringLiteral("line"), kept.line}});
    m_running.remove(runnerId);
    emit changed(runnerId);
    if (done)
        done(result);
}
