#pragma once

#include <QProcess>
#include <QStringList>

// A QProcess whose whole process tree can be measured and killed: on Windows the child starts
// suspended, joins a job object with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, then resumes, so every
// process it starts is in the job too (and dies with the launcher); elsewhere the child leads its
// own process group and carries XSEMU_TREE=<tag> in its environment, which every process it starts
// inherits: the tree is the child, its descendants and every process with the tag, with theirs. So
// a process that left the group and its parent (Wine's wineserver, which detaches into a session of
// its own, or what pressure-vessel starts) still counts and is still killed.
class ProcessTree : public QProcess {
    Q_OBJECT
public:
    explicit ProcessTree(QObject* parent = nullptr);
    ~ProcessTree() override;

    void startTree(const QString& program, const QStringList& arguments);

    // Kill every process in the tree at once.
    void killTree();

    // Ask the tree to end: SIGTERM to every process in it, so the children of a shell that dies on it
    // (a Wine prefix's first setup: winetricks, curl) end too; on Windows terminate(), as before.
    void terminateTree();

    // Private memory held by the tree's processes (Windows: sum of PrivateUsage over the job's
    // processes; Linux: RssAnon + VmSwap over the process group). -1 when it cannot be measured.
    qint64 heldBytes() const;

    // Every process in the tree now (Windows: the job's processes; elsewhere: treeMembers over /proc).
    QList<qint64> pids() const;

    // The environment entry the tree carries ("XSEMU_TREE=<launcher pid>-<n>"); empty on Windows.
    QByteArray tag() const { return m_tag; }

    // One process as /proc shows it: its parent, and whether its environment holds the tree's tag.
    struct Entry {
        qint64 pid = 0;
        qint64 ppid = 0;
        bool tagged = false;
    };
    // The tree among these processes: root and every tagged process, then each one's descendants.
    static QList<qint64> treeMembers(const QList<Entry>& processes, qint64 root);

private:
    void onStarted();
#ifdef Q_OS_WIN
    void* m_job = nullptr;
#endif
    QByteArray m_tag;
};

// Other XSEmu trees on this machine (XSEmu.exe, xcl.exe, game_scarlett_master.exe; Windows ToolHelp,
// elsewhere argv[0] in /proc), as "name pid" strings. The launcher's own helpers never count.
QStringList runningEmulatorProcesses(qint64 excludePid = 0, bool includeRunners = false);

// A short-lived helper the launcher starts itself, such as the emulator asked --version. startHelper
// starts it and records its pid in one step, so runningEmulatorProcesses() on another thread never
// mistakes it for another emulator; forgetHelper drops the pid once the helper has exited. Any thread.
qint64 startHelper(QProcess& p, const QString& program, const QStringList& arguments);
void forgetHelper(qint64 pid);
