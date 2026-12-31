#include "ModDeploy.h"

#include "Game.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSaveFile>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

QString journalPath(const QString& root, const QString& game) { return QDir(root).filePath(QStringLiteral("applied/%1.json").arg(game)); }
QString backupDir(const QString& root, const QString& game) { return QDir(root).filePath(QStringLiteral("applied/%1-backup").arg(game)); }

bool writeJournal(const QString& path, const QJsonObject& o)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return f.commit();
}

// a folder undo() may delete whole: only ever <parent>/.xsemu-mods/<game>
bool isLinkedFolder(const QString& path, const QString& game)
{
    const QFileInfo info(path);
    return !path.isEmpty() && info.fileName() == game && QFileInfo(info.path()).fileName() == QLatin1String(".xsemu-mods");
}

QString exts(const QStringList& extensions)
{
    QStringList dotted;
    for (const QString& e : extensions)
        dotted << QLatin1Char('.') + e;
    return dotted.join(QStringLiteral(", "));
}

QString pluginFolder(const QString& into)
{
    QString rel = into;
    for (const QLatin1String root : {QLatin1String("{installDir}/"), QLatin1String("{runnerDir}/")}) {
        if (rel.startsWith(root))
            rel = rel.mid(root.size());
    }
    return QDir::toNativeSeparators(rel) + QDir::separator();
}

}

namespace ModDeploy {

Plan plan(const ModLibrary& library, const QString& game)
{
    Plan p;
    QMap<QString, QPair<QString, QString>> files;   // lowercase path -> {path, source}
    QMap<QString, QPair<QString, QString>> plugins; // lowercase name -> {name, source}
    QMap<QString, QStringList> owners;              // "f:"/"p:" + key -> mods in load order
    for (const ModSlot& slot : library.order(game)) {
        if (!slot.enabled)
            continue;
        const auto mod = library.mod(slot.id);
        if (!mod)
            continue;
        p.mods << mod->id;
        if (mod->plugin)
            p.pluginMods << mod->id;
        const QDir dir(library.filesDir(mod->id));
        for (const QString& f : mod->files) {
            const QString name = mod->plugin ? QFileInfo(f).fileName() : f;
            const QString key = name.toLower();
            (mod->plugin ? plugins : files).insert(key, {name, dir.filePath(f)});
            QStringList& who = owners[(mod->plugin ? QStringLiteral("p:") : QStringLiteral("f:")) + key];
            if (who.isEmpty() || who.last() != mod->id)
                who << mod->id;
        }
    }
    for (auto it = files.cbegin(); it != files.cend(); ++it)
        p.files << it.value();
    for (auto it = plugins.cbegin(); it != plugins.cend(); ++it)
        p.plugins << it.value();
    for (auto it = owners.cbegin(); it != owners.cend(); ++it) {
        if (it.value().size() < 2)
            continue;
        const QString key = it.key().mid(2);
        const auto& source = it.key().startsWith(QLatin1Char('p')) ? plugins : files;
        p.conflicts << Conflict{source.value(key).first, it.value()};
    }
    return p;
}

QString linkedFolder(const Game& game)
{
    const QFileInfo folder(game.folder);
    return QDir(folder.absolutePath()).filePath(QStringLiteral(".xsemu-mods/") + game.titleId());
}

#ifdef Q_OS_WIN
const QString kLinkingDrive = QStringLiteral("an NTFS drive");
#else
const QString kLinkingDrive = QStringLiteral("a file system that keeps hard links (such as ext4, Btrfs or XFS; not FAT or exFAT)");
#endif

bool hardLink(const QString& existing, const QString& link)
{
#ifdef Q_OS_WIN
    return CreateHardLinkW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(link).utf16()),
                           reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(existing).utf16()), nullptr)
           != 0;
#else
    return ::link(QFile::encodeName(existing).constData(), QFile::encodeName(link).constData()) == 0;
#endif
}

Applied apply(const RunnerSpec& spec, const Plan& plan, const QString& modsRoot, const Game& game,
              const QList<QPair<QString, QString>>& runnerTokens)
{
    Applied a;
    a.gameFolder = game.folder;
    const QString id = game.titleId();
    // what any earlier run left, for any game: plugins of another game may sit in this runner's folder
    const QDir applied(QDir(modsRoot).filePath(QStringLiteral("applied")));
    for (const QFileInfo& f : applied.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        if (ownerRunning(modsRoot, f.completeBaseName())) {
            a.error = QStringLiteral("Another XSEmu Launcher is playing a game with mods; close it before Play.");
            return a;
        }
        QString why;
        if (!undo(modsRoot, f.completeBaseName(), &why)) {
            a.error = QStringLiteral("The mods an earlier run put in place could not all be taken out: %1").arg(why);
            return a;
        }
    }
    if (plan.isEmpty())
        return a;
    if (!spec.mods.loadsMods()) {
        a.skipped << QStringLiteral("%1 doesn't load mods, so %2 plays without its %3 enabled.").arg(spec.name, game.title()).arg(plan.mods.size());
        return a;
    }
    const bool linkFiles = spec.mods.gameFiles && !plan.files.isEmpty();
    if (!spec.mods.gameFiles && !plan.files.isEmpty())
        a.skipped << QStringLiteral("%1 doesn't load mods that replace game files; %2 of them are left out.").arg(spec.name).arg(plan.files.size());
    QList<QPair<QString, QString>> plugins;
    for (const auto& plugin : plan.plugins) {
        if (spec.mods.pluginsInto.isEmpty())
            continue;
        if (spec.mods.pluginExtensions.contains(QFileInfo(plugin.first).suffix().toLower()))
            plugins << plugin;
        else
            a.skipped << QStringLiteral("%1 loads only %2 plugins, so %3 is left out.").arg(spec.name, exts(spec.mods.pluginExtensions), plugin.first);
    }
    if (spec.mods.pluginsInto.isEmpty() && !plan.plugins.isEmpty())
        a.skipped << QStringLiteral("%1 doesn't load plugin mods; %2 of them are left out.").arg(spec.name).arg(plan.plugins.size());
    if (!linkFiles && plugins.isEmpty())
        return a;

    // the record first, so whatever happens next can be undone
    const QString linked = linkFiles ? linkedFolder(game) : QString();
    const QString into = plugins.isEmpty() ? QString() : QDir::cleanPath(RunnerSpec::expand(spec.mods.pluginsInto, runnerTokens));
    QJsonObject journal{{QStringLiteral("runner"), spec.id}, {QStringLiteral("linked"), linked}, {QStringLiteral("into"), into},
                        {QStringLiteral("pid"), QCoreApplication::applicationPid()},
                        {QStringLiteral("started"), QString::number(processStartedAt(QCoreApplication::applicationPid()))}};
    QJsonArray entries;
    for (const auto& plugin : std::as_const(plugins))
        entries.append(QJsonObject{{QStringLiteral("name"), plugin.first}, {QStringLiteral("original"), QFileInfo::exists(QDir(into).filePath(plugin.first))}});
    journal.insert(QStringLiteral("plugins"), entries);
    journal.insert(QStringLiteral("createdInto"), !into.isEmpty() && !QFileInfo::exists(into));
    const QString record = journalPath(modsRoot, id);
    if (!writeJournal(record, journal)) {
        a.error = QStringLiteral("Could not write %1.").arg(QDir::toNativeSeparators(record));
        return a;
    }
    const auto failed = [&](const QString& message) {
        QString undoError;
        undo(modsRoot, id, &undoError);
        a.error = undoError.isEmpty() ? message : message + QLatin1Char(' ') + undoError;
        a.gameFolder = game.folder;
        a.files = a.plugins = 0;
        return a;
    };

    if (linkFiles) {
        QDir(linked).removeRecursively();
        if (!QDir().mkpath(linked))
            return failed(QStringLiteral("Could not make %1 for the game's mods.").arg(QDir::toNativeSeparators(linked)));
        QMap<QString, QString> replaced; // lowercase path -> the game's own spelling, else the mod's
        for (const auto& file : plan.files)
            replaced.insert(file.first.toLower(), file.first);
        const QDir root(game.folder);
        QDirIterator it(game.folder, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const QFileInfo info = it.fileInfo();
            const QString rel = root.relativeFilePath(info.filePath());
            const QString to = QDir(linked).filePath(rel);
            if (info.isDir()) {
                QDir().mkpath(to);
                continue;
            }
            if (const auto r = replaced.find(rel.toLower()); r != replaced.end()) {
                r.value() = rel;
                continue;
            }
            QDir().mkpath(QFileInfo(to).absolutePath());
            if (!hardLink(info.isSymLink() ? info.canonicalFilePath() : info.filePath(), to))
                return failed(QStringLiteral("Could not link %1 into %2: mods that replace game files need the game on %3 whose folder holding it can be written to.")
                                  .arg(QDir::toNativeSeparators(rel), QDir::toNativeSeparators(linked), kLinkingDrive));
        }
        for (const auto& file : plan.files) {
            const QString to = QDir(linked).filePath(replaced.value(file.first.toLower()));
            QDir().mkpath(QFileInfo(to).absolutePath());
            if (!hardLink(file.second, to) && !QFile::copy(file.second, to))
                return failed(QStringLiteral("Could not put the mod file %1 into %2.").arg(QDir::toNativeSeparators(file.first), QDir::toNativeSeparators(linked)));
            ++a.files;
        }
        a.gameFolder = linked;
    }

    if (!plugins.isEmpty()) {
        const QString backup = backupDir(modsRoot, id);
        QDir().mkpath(into);
        for (const auto& plugin : std::as_const(plugins)) {
            const QString target = QDir(into).filePath(plugin.first);
            if (QFileInfo::exists(target)) {
                QDir().mkpath(backup);
                if (!QFile::rename(target, QDir(backup).filePath(plugin.first)))
                    return failed(QStringLiteral("Could not move %1 aside for the plugin of that name.").arg(QDir::toNativeSeparators(target)));
            }
            if (!QFile::copy(plugin.second, target))
                return failed(QStringLiteral("Could not copy the plugin %1 into %2.").arg(plugin.first, QDir::toNativeSeparators(into)));
            ++a.plugins;
        }
    }
    return a;
}

bool undo(const QString& modsRoot, const QString& game, QString* error)
{
    const QString record = journalPath(modsRoot, game);
    if (!QFileInfo::exists(record))
        return true;
    if (ownerRunning(modsRoot, game)) {
        if (error)
            *error = QStringLiteral("another XSEmu Launcher that is still running put them in place.");
        return false;
    }
    QFile f(record);
    const QJsonObject o = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    f.close();
    if (o.isEmpty()) {
        if (error)
            *error = QStringLiteral("%1 could not be read.").arg(QDir::toNativeSeparators(record));
        return false;
    }
    QStringList problems;
    const QString into = o.value(QLatin1String("into")).toString();
    const QString backup = backupDir(modsRoot, game);
    for (const QJsonValue& v : o.value(QLatin1String("plugins")).toArray()) {
        const QString name = v.toObject().value(QLatin1String("name")).toString();
        if (name.isEmpty() || into.isEmpty() || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')))
            continue;
        const QString target = QDir(into).filePath(name);
        const QString kept = QDir(backup).filePath(name);
        if (QFileInfo::exists(kept)) {
            if (QFileInfo::exists(target) && !QFile::remove(target))
                problems << QStringLiteral("could not remove %1").arg(QDir::toNativeSeparators(target));
            else if (!QFile::rename(kept, target))
                problems << QStringLiteral("could not put %1 back").arg(QDir::toNativeSeparators(target));
        } else if (!v.toObject().value(QLatin1String("original")).toBool() && QFileInfo::exists(target) && !QFile::remove(target)) {
            problems << QStringLiteral("could not remove %1").arg(QDir::toNativeSeparators(target));
        }
    }
    if (o.value(QLatin1String("createdInto")).toBool() && !into.isEmpty())
        QDir().rmdir(into);
    if (problems.isEmpty())
        QDir(backup).removeRecursively();
    const QString linked = o.value(QLatin1String("linked")).toString();
    if (!linked.isEmpty()) {
        if (!isLinkedFolder(linked, game))
            problems << QStringLiteral("%1 is not a linked folder the launcher makes").arg(QDir::toNativeSeparators(linked));
        else if (QFileInfo::exists(linked) && !QDir(linked).removeRecursively())
            problems << QStringLiteral("could not remove %1").arg(QDir::toNativeSeparators(linked));
        else
            QDir().rmdir(QFileInfo(linked).path());
    }
    if (!problems.isEmpty()) {
        if (error)
            *error = problems.join(QStringLiteral("; ")) + QLatin1Char('.');
        return false;
    }
    QFile::remove(record);
    return true;
}

QStringList undoAll(const QString& modsRoot)
{
    QStringList left;
    const QDir dir(QDir(modsRoot).filePath(QStringLiteral("applied")));
    for (const QFileInfo& f : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        if (!undo(modsRoot, f.completeBaseName()))
            left << f.completeBaseName();
    }
    return left;
}

qint64 processStartedAt(qint64 pid)
{
    if (pid <= 0)
        return 0;
#ifdef Q_OS_WIN
    // PROCESS_QUERY_LIMITED_INFORMATION is granted for the same user's processes at any integrity
    // level, so a launcher of this user (whose data this is) can always be read
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h)
        return 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    DWORD code = 0;
    const bool ok = GetProcessTimes(h, &created, &exited, &kernel, &user) && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return ok ? qint64((quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime) : 0;
#else
    // field 22 of /proc/<pid>/stat, after the command name in parentheses: its start in clock ticks
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly))
        return 0;
    const QByteArray line = stat.readAll();
    const QList<QByteArray> fields = line.mid(line.lastIndexOf(')') + 2).split(' ');
    return fields.size() > 19 ? fields.at(19).toLongLong() : 0;
#endif
}

bool ownerRunning(const QString& modsRoot, const QString& game)
{
    QFile f(journalPath(modsRoot, game));
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    const qint64 pid = qint64(o.value(QLatin1String("pid")).toDouble());
    const qint64 started = o.value(QLatin1String("started")).toString().toLongLong(); // a string: a FILETIME does not fit a double
    // the pid alone may belong to another program by now (a reboot, a crash long ago): it is the
    // launcher that wrote the record only while the process with that pid started when it did
    return pid != QCoreApplication::applicationPid() && started != 0 && processStartedAt(pid) == started;
}

QString appliedFor(const QString& modsRoot, const QString& game)
{
    QFile f(journalPath(modsRoot, game));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object().value(QLatin1String("runner")).toString();
}

QString describe(const RunnerSpec& spec)
{
    const RunnerSpec::ModLoading& m = spec.mods;
    QString text;
    if (!m.loadsMods())
        text = QStringLiteral("This runner doesn't load mods.");
    else if (m.gameFiles && !m.pluginsInto.isEmpty())
        text = QStringLiteral("Mods that replace game files play from a linked copy of the game's folder; plugin mods (%1) go in its %2 folder for the run.")
                   .arg(exts(m.pluginExtensions), pluginFolder(m.pluginsInto));
    else if (m.gameFiles)
        text = QStringLiteral("Mods that replace game files play from a linked copy of the game's folder. It loads no plugin mods.");
    else
        text = QStringLiteral("Plugin mods (%1) go in its %2 folder for the run. It loads no mods that replace game files.")
                   .arg(exts(m.pluginExtensions), pluginFolder(m.pluginsInto));
    return m.note.isEmpty() ? text : text + QLatin1Char(' ') + m.note;
}

}
