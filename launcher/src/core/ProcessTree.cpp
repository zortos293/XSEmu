#include "ProcessTree.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <vector>
#else
#include <QCoreApplication>
#include <QHash>
#include <atomic>
#include <csignal>
#include <unistd.h>
#endif

ProcessTree::ProcessTree(QObject* parent)
    : QProcess(parent)
{
#ifdef Q_OS_WIN
    m_job = CreateJobObjectW(nullptr, nullptr);
    if (m_job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        // no console window for console programs (third-party runners, cargo, git): output is piped
        args->flags |= CREATE_SUSPENDED | CREATE_NO_WINDOW;
    });
#else
    static std::atomic<int> counter{0};
    m_tag = QStringLiteral("XSEMU_TREE=%1-%2").arg(QCoreApplication::applicationPid()).arg(++counter).toUtf8();
    setChildProcessModifier([] { ::setpgid(0, 0); });
#endif
    connect(this, &QProcess::started, this, &ProcessTree::onStarted);
}

ProcessTree::~ProcessTree()
{
    if (state() != QProcess::NotRunning) {
        killTree();
        waitForFinished(2000);
    }
#ifdef Q_OS_WIN
    if (m_job)
        CloseHandle(m_job);
#endif
}

void ProcessTree::startTree(const QString& program, const QStringList& arguments)
{
#ifndef Q_OS_WIN
    QProcessEnvironment env = processEnvironment();
    if (env.isEmpty())
        env = QProcessEnvironment::systemEnvironment();
    const int eq = m_tag.indexOf('=');
    env.insert(QString::fromUtf8(m_tag.left(eq)), QString::fromUtf8(m_tag.mid(eq + 1)));
    setProcessEnvironment(env);
#endif
    start(program, arguments);
}

QList<qint64> ProcessTree::treeMembers(const QList<Entry>& processes, qint64 root)
{
    QHash<qint64, QList<qint64>> children;
    QList<qint64> out;
    for (const Entry& e : processes) {
        children[e.ppid] << e.pid;
        if (e.pid == root || e.tagged)
            out << e.pid;
    }
    for (qsizetype i = 0; i < out.size(); ++i) {
        for (const qint64 child : children.value(out.at(i))) {
            if (!out.contains(child))
                out << child;
        }
    }
    return out;
}

void ProcessTree::onStarted()
{
#ifdef Q_OS_WIN
    const DWORD pid = static_cast<DWORD>(processId());
    HANDLE process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, pid);
    if (process && m_job)
        AssignProcessToJobObject(m_job, process);
    if (process)
        CloseHandle(process);
    // the child was created suspended so it joins the job before it can start anything: resume it
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID != pid)
                continue;
            HANDLE t = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
            if (t) {
                ResumeThread(t);
                CloseHandle(t);
            }
        }
        CloseHandle(snap);
    }
#endif
}

void ProcessTree::killTree()
{
#ifdef Q_OS_WIN
    if (m_job)
        TerminateJobObject(m_job, 1);
    kill();
#else
    const qint64 pid = processId();
    for (const qint64 member : pids()) {
        if (member != QCoreApplication::applicationPid())
            ::kill(static_cast<pid_t>(member), SIGKILL);
    }
    if (pid > 0)
        ::kill(-static_cast<pid_t>(pid), SIGKILL);
    kill();
#endif
}

void ProcessTree::terminateTree()
{
#ifdef Q_OS_WIN
    terminate();
#else
    for (const qint64 member : pids()) {
        if (member != QCoreApplication::applicationPid())
            ::kill(static_cast<pid_t>(member), SIGTERM);
    }
#endif
}

QList<qint64> ProcessTree::pids() const
{
    QList<qint64> out;
    if (state() == QProcess::NotRunning)
        return out;
#ifdef Q_OS_WIN
    if (!m_job)
        return out;
    std::vector<char> buf(sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 1024 * sizeof(ULONG_PTR));
    auto* list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buf.data());
    if (!QueryInformationJobObject(m_job, JobObjectBasicProcessIdList, list, static_cast<DWORD>(buf.size()), nullptr))
        return out;
    for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i)
        out << static_cast<qint64>(list->ProcessIdList[i]);
#else
    const qint64 root = processId();
    if (root <= 0)
        return out;
    const QDir proc(QStringLiteral("/proc"));
    QList<Entry> all;
    for (const QString& entry : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool isPid = false;
        const qint64 pid = entry.toLongLong(&isPid);
        if (!isPid)
            continue;
        QFile stat(proc.filePath(entry + QStringLiteral("/stat")));
        if (!stat.open(QIODevice::ReadOnly))
            continue;
        // "<pid> (<comm>) <state> <ppid> ...": comm may hold spaces and parentheses, so read after the last ')'
        const QByteArray line = stat.readAll();
        const QList<QByteArray> fields = line.mid(line.lastIndexOf(')') + 2).split(' ');
        Entry e{pid, fields.value(1).toLongLong(), false};
        QFile environ(proc.filePath(entry + QStringLiteral("/environ")));
        if (environ.open(QIODevice::ReadOnly))
            e.tagged = environ.readAll().split('\0').contains(m_tag);
        all << e;
    }
    out = treeMembers(all, root);
#endif
    return out;
}

qint64 ProcessTree::heldBytes() const
{
    if (state() == QProcess::NotRunning)
        return -1;
    qint64 total = 0;
    for (const qint64 pid : pids()) {
#ifdef Q_OS_WIN
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
        if (!h)
            continue;
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        if (GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
            total += static_cast<qint64>(pmc.PrivateUsage);
        CloseHandle(h);
#else
        QFile status(QStringLiteral("/proc/%1/status").arg(pid));
        if (!status.open(QIODevice::ReadOnly))
            continue;
        for (const QByteArray& line : status.readAll().split('\n')) {
            if (line.startsWith("RssAnon:") || line.startsWith("VmSwap:")) {
                const QList<QByteArray> parts = line.simplified().split(' ');
                if (parts.size() >= 2)
                    total += parts.at(1).toLongLong() * 1024;
            }
        }
#endif
    }
    return total;
}

namespace {

QMutex helpersLock;

QSet<qint64>& helpers()
{
    static QSet<qint64> pids;
    return pids;
}

QSet<qint64> helperPids()
{
    const QMutexLocker lock(&helpersLock);
    return helpers();
}

}

qint64 startHelper(QProcess& p, const QString& program, const QStringList& arguments)
{
#ifdef Q_OS_WIN
    // Not under the lock while the process starts: CreateProcess blocks for as long as Windows takes
    // to decide it cannot load the program, and the scan only needs the pid recorded by the time it
    // looks. Every child of this process is ours anyway (see runningEmulatorProcesses), so a helper
    // the scan meets before it is recorded still cannot be mistaken for another launcher's emulator.
    p.start(program, arguments);
    const qint64 pid = p.processId();
    if (pid > 0) {
        const QMutexLocker lock(&helpersLock);
        helpers().insert(pid);
    }
    return pid;
#else
    // fork and exec are quick here, so the pid is recorded before the scan can see the child: on this
    // platform every child of the launcher is not skipped, because a second emulator started by hand
    // is still another emulator even when this process started it.
    const QMutexLocker lock(&helpersLock);
    p.start(program, arguments);
    const qint64 pid = p.processId();
    if (pid > 0)
        helpers().insert(pid);
    return pid;
#endif
}

void forgetHelper(qint64 pid)
{
    const QMutexLocker lock(&helpersLock);
    helpers().remove(pid);
}

QStringList runningEmulatorProcesses(qint64 excludePid, bool includeRunners)
{
    // A helper seen alive during the scan was recorded before the scan began or, since startHelper
    // records under the lock it starts under, by the time the scan ends.
    const QSet<qint64> ownBefore = helperPids();
    QList<QPair<QString, qint64>> found;
    QStringList known{QStringLiteral("XSEmu.exe"), QStringLiteral("xcl.exe"), QStringLiteral("game_scarlett_master.exe")};
    if (includeRunners)
        known << QStringLiteral("victory.exe") << QStringLiteral("leonida.exe") << QStringLiteral("kelvaroq-engine.exe") << QStringLiteral("xvboot.exe")
              << QStringLiteral("openscarlett.exe") << QStringLiteral("cnf.exe");
#ifdef Q_OS_WIN
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return {};
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        const QString name = QString::fromWCharArray(pe.szExeFile);
        if (static_cast<qint64>(pe.th32ProcessID) == excludePid)
            continue;
        // Our own children are the launcher's helpers and the game it started: the gate owns those,
        // and only something outside this launcher is "another emulator".
        if (pe.th32ParentProcessID == GetCurrentProcessId())
            continue;
        if (known.contains(name, Qt::CaseInsensitive))
            found.append({name, static_cast<qint64>(pe.th32ProcessID)});
    }
    CloseHandle(snap);
#else
    const QDir proc(QStringLiteral("/proc"));
    for (const QString& entry : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool isPid = false;
        const qint64 pid = entry.toLongLong(&isPid);
        if (!isPid || pid == excludePid)
            continue;
        QFile cmdline(proc.filePath(entry + QStringLiteral("/cmdline")));
        if (!cmdline.open(QIODevice::ReadOnly))
            continue;
        // a Wine process's argv[0] is a Windows path ("Z:\\...\\name.exe"), which QFileInfo does not split here
        const QString name = QString::fromLocal8Bit(cmdline.readAll().split('\0').value(0)).section(QRegularExpression(QStringLiteral("[/\\\\]")), -1);
        if (known.contains(name, Qt::CaseInsensitive))
            found.append({name, pid});
    }
#endif
    const QSet<qint64> own = ownBefore | helperPids();
    QStringList out;
    for (const auto& [name, pid] : std::as_const(found))
        if (!own.contains(pid))
            out << QStringLiteral("%1 %2").arg(name).arg(pid);
    return out;
}
