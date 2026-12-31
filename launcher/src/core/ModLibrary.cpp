#include "ModLibrary.h"

#include "Game.h"
#include "RunnerInstall.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>

namespace {

bool fail(QString* error, const QString& why)
{
    if (error)
        *error = why;
    return false;
}

QJsonDocument readJson(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll());
}

bool writeJson(const QString& path, const QJsonDocument& doc)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(doc.toJson(QJsonDocument::Indented));
    return f.commit();
}

std::optional<Mod> readMod(const QString& dir)
{
    const QJsonObject o = readJson(QDir(dir).filePath(QStringLiteral("mod.json"))).object();
    if (o.value(QLatin1String("id")).toString() != QFileInfo(dir).fileName())
        return std::nullopt;
    Mod m;
    m.id = o.value(QLatin1String("id")).toString();
    m.name = o.value(QLatin1String("name")).toString();
    m.version = o.value(QLatin1String("version")).toString();
    m.game = o.value(QLatin1String("game")).toString();
    m.package = o.value(QLatin1String("package")).toString();
    m.plugin = o.value(QLatin1String("plugin")).toBool();
    for (const QJsonValue& v : o.value(QLatin1String("files")).toArray())
        m.files << v.toString();
    m.bytes = qint64(o.value(QLatin1String("bytes")).toDouble());
    m.added = QDateTime::fromString(o.value(QLatin1String("added")).toString(), Qt::ISODateWithMs);
    return m;
}

QJsonObject toJson(const Mod& m)
{
    return {{QStringLiteral("id"), m.id},
            {QStringLiteral("name"), m.name},
            {QStringLiteral("version"), m.version},
            {QStringLiteral("game"), m.game},
            {QStringLiteral("package"), m.package},
            {QStringLiteral("plugin"), m.plugin},
            {QStringLiteral("files"), QJsonArray::fromStringList(m.files)},
            {QStringLiteral("bytes"), double(m.bytes)},
            {QStringLiteral("added"), m.added.toUTC().toString(Qt::ISODateWithMs)}};
}

// the game's files, relative and lowercase, for mapping a mod onto them
QStringList gameFiles(const QString& folder)
{
    QStringList out;
    if (folder.isEmpty())
        return out;
    const QDir root(folder);
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext())
        out << root.relativeFilePath(it.next()).toLower();
    return out;
}

QString slug(const QString& name)
{
    QString s = name.toLower();
    s.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("-"));
    s = s.mid(0, 40);
    while (s.startsWith(QLatin1Char('-')))
        s.remove(0, 1);
    while (s.endsWith(QLatin1Char('-')))
        s.chop(1);
    return s.isEmpty() ? QStringLiteral("mod") : s;
}

bool unpack(const QString& archive, const QString& into, QString* error)
{
    const QStringList cmd = RunnerInstall::unpackCommand(archive, into);
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(cmd.value(0), cmd.mid(1));
    if (!p.waitForStarted(30000))
        return fail(error, QStringLiteral("Could not start %1 to unpack the mod: %2").arg(cmd.value(0), p.errorString()));
    p.waitForFinished(-1);
    const QString output = QString::fromLocal8Bit(p.readAll());
    if (p.exitStatus() != QProcess::NormalExit || !RunnerInstall::finishedCleanly(cmd, p.exitCode(), output)) {
        const QString out = output.trimmed().split(QLatin1Char('\n')).mid(0, 3).join(QLatin1Char(' '));
        return fail(error, QStringLiteral("The mod could not be unpacked%1").arg(out.isEmpty() ? QStringLiteral(".") : QStringLiteral(": ") + out));
    }
    return true;
}

}

ModLibrary::ModLibrary(QString root)
    : m_root(std::move(root))
{
}

QString ModLibrary::filesDir(const QString& id) const { return QDir(m_root).filePath(QStringLiteral("library/%1/files").arg(id)); }

QString ModLibrary::orderPath(const QString& game) const { return QDir(m_root).filePath(QStringLiteral("order/%1.json").arg(game)); }

QList<Mod> ModLibrary::mods() const
{
    QList<Mod> out;
    const QDir lib(QDir(m_root).filePath(QStringLiteral("library")));
    for (const QString& id : lib.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (auto m = readMod(lib.filePath(id)))
            out << *m;
    }
    std::sort(out.begin(), out.end(), [](const Mod& a, const Mod& b) {
        const int g = QString::compare(a.game, b.game, Qt::CaseInsensitive);
        return g != 0 ? g < 0 : QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

std::optional<Mod> ModLibrary::mod(const QString& id) const
{
    if (id.isEmpty() || id.contains(QLatin1Char('/')) || id.contains(QLatin1Char('\\')) || id.startsWith(QLatin1Char('.')))
        return std::nullopt;
    return readMod(QDir(m_root).filePath(QStringLiteral("library/") + id));
}

QStringList ModLibrary::relativeFiles(const QString& dir, QString* error)
{
    QStringList out;
    const QDir root(dir);
    QDirIterator it(dir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        if (info.isSymLink() || info.isJunction()) {
            fail(error, QStringLiteral("The mod holds a link (%1); add its files instead.").arg(root.relativeFilePath(info.filePath())));
            return {};
        }
        if (info.isFile())
            out << root.relativeFilePath(info.filePath());
    }
    std::sort(out.begin(), out.end());
    return out;
}

ModLibrary::Mapping ModLibrary::mapping(const QStringList& files, const QStringList& gameFiles, const QString& exeDir)
{
    // the wrapper folders every file shares, outermost first
    QStringList strips{QString()};
    if (!files.isEmpty()) {
        const QStringList first = files.first().split(QLatin1Char('/'));
        for (qsizetype depth = 0; depth + 1 < first.size(); ++depth) {
            const QString prefix = first.mid(0, depth + 1).join(QLatin1Char('/')) + QLatin1Char('/');
            const bool shared = std::all_of(files.cbegin(), files.cend(), [&prefix](const QString& f) { return f.startsWith(prefix) && f.size() > prefix.size(); });
            if (!shared)
                break;
            strips << prefix;
        }
    }
    QStringList adds{QString()};
    if (!exeDir.isEmpty() && exeDir != QLatin1String("."))
        adds << exeDir + QLatin1Char('/');
    const QSet<QString> game(gameFiles.cbegin(), gameFiles.cend());
    Mapping best;
    int bestScore = 0;
    for (const QString& add : std::as_const(adds)) {
        for (const QString& strip : std::as_const(strips)) {
            int score = 0;
            for (const QString& f : files) {
                if (game.contains((add + f.mid(strip.size())).toLower()))
                    ++score;
            }
            if (score > bestScore) {
                bestScore = score;
                best = {strip, add, score};
            }
        }
    }
    if (bestScore > 0)
        return best;
    // no file replaces one the game has: take off the one folder they all sit in, unless the game's
    // root has a folder of that name
    QSet<QString> topFolders;
    for (const QString& f : gameFiles) {
        const qsizetype slash = f.indexOf(QLatin1Char('/'));
        if (slash > 0)
            topFolders.insert(f.left(slash));
    }
    Mapping fallback;
    if (gameFiles.isEmpty())
        return fallback;
    if (strips.size() > 1 && !topFolders.contains(strips.at(1).chopped(1).toLower()))
        fallback.strip = strips.at(1);
    return fallback;
}

std::optional<Mod> ModLibrary::add(const QString& source, const Game& game, const QString& name, const QString& version, QString* error) const
{
    const QFileInfo src(source);
    const bool zip = src.isFile() && src.suffix().compare(QLatin1String("zip"), Qt::CaseInsensitive) == 0;
    if (!src.isDir() && !zip) {
        fail(error, QStringLiteral("Choose a .zip file or a folder."));
        return std::nullopt;
    }
    if (!game.isValid()) {
        fail(error, QStringLiteral("Choose the game the mod is for."));
        return std::nullopt;
    }
    Mod m;
    m.name = name.trimmed().isEmpty() ? (zip ? src.completeBaseName() : src.fileName()) : name.trimmed();
    m.version = version.trimmed();
    m.game = game.titleId();
    m.package = game.identityName;
    m.added = QDateTime::currentDateTimeUtc();
    const QString base = slug(m.name);
    const QDir lib(QDir(m_root).filePath(QStringLiteral("library")));
    m.id = base;
    for (int n = 2; lib.exists(m.id); ++n)
        m.id = QStringLiteral("%1-%2").arg(base).arg(n);

    const QString staging = QDir(m_root).filePath(QStringLiteral("staging/") + m.id);
    QDir(staging).removeRecursively();
    QDir().mkpath(staging);
    const auto abandon = [&staging, error](const QString& why) {
        QDir(staging).removeRecursively();
        fail(error, why);
        return std::nullopt;
    };
    QString why;
    if (zip) {
        if (!unpack(src.absoluteFilePath(), staging, &why))
            return abandon(why);
    } else {
        const QStringList files = relativeFiles(src.absoluteFilePath(), &why);
        if (!why.isEmpty())
            return abandon(why);
        for (const QString& f : files) {
            const QString to = QDir(staging).filePath(f);
            QDir().mkpath(QFileInfo(to).absolutePath());
            if (!QFile::copy(QDir(src.absoluteFilePath()).filePath(f), to))
                return abandon(QStringLiteral("Could not copy %1 from the mod's folder.").arg(f));
        }
    }
    const QStringList files = relativeFiles(staging, &why);
    if (!why.isEmpty())
        return abandon(why);
    if (files.isEmpty())
        return abandon(QStringLiteral("The mod holds no files."));

    const QString exeDir = QFileInfo(game.exe).path();
    const Mapping map = mapping(files, gameFiles(game.folder), exeDir == QLatin1String(".") ? QString() : exeDir);
    const QString from = map.strip.isEmpty() ? staging : QDir(staging).filePath(map.strip.chopped(1));
    const QString filesTo = filesDir(m.id);
    const QString to = map.add.isEmpty() ? filesTo : QDir(filesTo).filePath(map.add.chopped(1));
    QDir().mkpath(QFileInfo(to).absolutePath());
    if (!QDir().rename(from, to))
        return abandon(QStringLiteral("Could not move the mod into %1.").arg(QDir::toNativeSeparators(to)));
    QDir(staging).removeRecursively();
    m.files = relativeFiles(filesTo, &why);
    m.plugin = map.matches == 0 && std::all_of(m.files.cbegin(), m.files.cend(), [](const QString& f) {
        const QString ext = QFileInfo(f).suffix().toLower();
        return ext == QLatin1String("dll") || ext == QLatin1String("asi");
    });
    for (const QString& f : std::as_const(m.files))
        m.bytes += QFileInfo(QDir(filesTo).filePath(f)).size();
    if (!writeJson(QDir(lib.filePath(m.id)).filePath(QStringLiteral("mod.json")), QJsonDocument(toJson(m)))) {
        QDir(lib.filePath(m.id)).removeRecursively();
        fail(error, QStringLiteral("Could not write the mod's record in %1.").arg(QDir::toNativeSeparators(lib.filePath(m.id))));
        return std::nullopt;
    }
    return m;
}

bool ModLibrary::remove(const QString& id, QString* error) const
{
    const auto m = mod(id);
    if (!m)
        return fail(error, QStringLiteral("No mod %1 in the library.").arg(id));
    QList<ModSlot> entries = order(m->game);
    entries.removeIf([&id](const ModSlot& s) { return s.id == id; });
    const QString dir = QDir(m_root).filePath(QStringLiteral("library/") + id);
    if (!QDir(dir).removeRecursively())
        return fail(error, QStringLiteral("Could not remove %1.").arg(QDir::toNativeSeparators(dir)));
    saveOrder(m->game, entries);
    return true;
}

QList<ModSlot> ModLibrary::order(const QString& game) const
{
    QList<Mod> all = mods();
    all.removeIf([&game](const Mod& m) { return m.game != game; });
    std::stable_sort(all.begin(), all.end(), [](const Mod& a, const Mod& b) { return a.added < b.added; });
    QList<ModSlot> out;
    QSet<QString> seen;
    for (const QJsonValue& v : readJson(orderPath(game)).array()) {
        const QString id = v.toObject().value(QLatin1String("id")).toString();
        const bool known = std::any_of(all.cbegin(), all.cend(), [&id](const Mod& m) { return m.id == id; });
        if (!known || seen.contains(id))
            continue;
        seen.insert(id);
        out << ModSlot{id, v.toObject().value(QLatin1String("enabled")).toBool(true)};
    }
    for (const Mod& m : std::as_const(all)) {
        if (!seen.contains(m.id))
            out << ModSlot{m.id, true};
    }
    return out;
}

QList<Mod> ModLibrary::modsFor(const QString& game) const
{
    QList<Mod> out;
    for (const ModSlot& s : order(game)) {
        if (auto m = mod(s.id))
            out << *m;
    }
    return out;
}

bool ModLibrary::saveOrder(const QString& game, const QList<ModSlot>& entries) const
{
    QJsonArray a;
    for (const ModSlot& s : entries)
        a.append(QJsonObject{{QStringLiteral("id"), s.id}, {QStringLiteral("enabled"), s.enabled}});
    return writeJson(orderPath(game), QJsonDocument(a));
}

bool ModLibrary::setEnabled(const QString& game, const QString& id, bool enabled) const
{
    QList<ModSlot> entries = order(game);
    for (ModSlot& s : entries) {
        if (s.id == id) {
            s.enabled = enabled;
            return saveOrder(game, entries);
        }
    }
    return false;
}

bool ModLibrary::move(const QString& game, const QString& id, int to) const
{
    QList<ModSlot> entries = order(game);
    const auto it = std::find_if(entries.cbegin(), entries.cend(), [&id](const ModSlot& s) { return s.id == id; });
    if (it == entries.cend())
        return false;
    const qsizetype from = it - entries.cbegin();
    entries.move(from, std::clamp<qsizetype>(to, 0, entries.size() - 1));
    return saveOrder(game, entries);
}
