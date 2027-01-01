#include "SaveTransfer.h"

#include "AppSettings.h"
#include "LaunchConfig.h"
#include "Paths.h"
#include "Runner.h"
#include "SaveArchive.h"
#include "WineLauncher.h"

#include <QCryptographicHash>
#include <QDir>
#include <algorithm>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>

namespace {

QString backupFolder(const SaveTransfer::Target& target, const QString& launcherData)
{
    QString root = QDir::cleanPath(target.root);
#ifdef Q_OS_WIN
    root = root.toCaseFolded();
#endif
    const QString profile = QString::fromLatin1(QCryptographicHash::hash(root.toUtf8(), QCryptographicHash::Sha256).toHex());
    return QDir(launcherData).filePath(QStringLiteral("save-backups/%1/%2").arg(target.runner, profile));
}

bool cleanParents(const QString& path)
{
    QString cursor = QDir(path).absolutePath();
    while (true) {
        const QFileInfo info(cursor);
        if (info.isSymLink() || info.isJunction() || (info.exists() && !info.isDir()))
            return false;
        if (QDir(cursor).isRoot())
            return true;
        const QString parent = info.absolutePath();
        if (parent == cursor)
            return false;
        cursor = parent;
    }
}

bool fail(QString* error, const QString& reason)
{
    if (error)
        *error = reason;
    return false;
}

}

QString SaveTransfer::Title::scid() const { return QStringLiteral("00000000-0000-0000-0000-0000") + id.toLower(); }

std::optional<SaveTransfer::Title> SaveTransfer::titleOf(const Game& game)
{
    QString id = game.xboxTitleId;
    if (id.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        id.remove(0, 2);
    static const QRegularExpression hex(QStringLiteral("^[0-9A-Fa-f]{1,8}$"));
    if (game.identityName.isEmpty() || !hex.match(id).hasMatch())
        return std::nullopt;
    return Title{game.titleId(), id.rightJustified(8, QLatin1Char('0')).toUpper(), game.title()};
}

QList<SaveTransfer::Title> SaveTransfer::titles(const GameList& games)
{
    QList<Title> result;
    for (const Game& game : games) {
        const auto title = titleOf(game);
        if (title && std::none_of(result.cbegin(), result.cend(), [&title](const Title& t) { return t.package == title->package; }))
            result.append(*title);
    }
    return result;
}

namespace {

// CNF keeps its data in the known folder %LOCALAPPDATA%\cnf whatever it is started with (no variable moves it), on
// Linux that folder in the runner's own Wine prefix, and its saves in GameSave\<XUID>\scid-<SCID> there, under
// the one XUID it answers with.
bool isCnf(const RunnerSpec& spec) { return QFileInfo(spec.executable).fileName().compare(QLatin1String("cnf.exe"), Qt::CaseInsensitive) == 0; }

QString cnfData(const RunnerSpec& spec, const AppSettings& settings)
{
#ifdef Q_OS_WIN
    Q_UNUSED(spec);
    Q_UNUSED(settings);
    const QString local = Paths::knownLocalAppDataDir();
    return local.isEmpty() ? QString() : QDir(local).filePath(QStringLiteral("cnf"));
#else
    // the profile the prefix has, else the one the tool that runs CNF makes: Proton's steamuser, plain Wine's this account
    const QDir users(QDir(WineLauncher::driveC(WineLauncher::prefixDir(spec.id))).filePath(QStringLiteral("users")));
    const QString account = qEnvironmentVariable("USER");
    QString user = QStringLiteral("steamuser");
    if (!QFileInfo(users.filePath(user)).isDir() && !account.isEmpty()) {
        const WineLauncher::Prefs prefs = WineLauncher::prefs(settings);
        const WineLauncher::Tool tool = prefs.tool != WineLauncher::Tool::Auto
            ? prefs.tool
            : WineLauncher::choose(WineLauncher::discover(QProcessEnvironment::systemEnvironment()), prefs, 0).tool;
        if (QFileInfo(users.filePath(account)).isDir() || tool == WineLauncher::Tool::Wine)
            user = account;
    }
    return users.filePath(user + QStringLiteral("/AppData/Local/cnf"));
#endif
}

QString cnfProvider(const QString& data, const SaveTransfer::Title& title)
{
    return QDir(data).filePath(QStringLiteral("GameSave/000900002C4E0001/scid-") + title.scid());
}

QString coreDataRoot(const SaveTransfer::Title& title, const AppSettings& settings)
{
    const auto env = LaunchConfig::runEnvironment(QProcessEnvironment::systemEnvironment(), settings, title.package);
    const QString configured = QDir::fromNativeSeparators(env.value(QStringLiteral("XCL_DATA_ROOT")));
    return configured.isEmpty() ? Paths::dataRoot() : QDir(QFileInfo(settings.emulatorPath()).absolutePath()).absoluteFilePath(configured);
}

}

QString SaveTransfer::retiredName(const QString& runner)
{
    if (runner == QLatin1String("xsemu-core"))
        return QStringLiteral("XSEmu Core (removed)");
    if (runner == QLatin1String("xsemu"))
        return QStringLiteral("XSEmu Core legacy (removed)");
    if (runner.startsWith(QLatin1String("removed:")))
        return QStringLiteral("%1 (removed)").arg(runner.mid(8));
    if (runner.startsWith(QLatin1String("found:")))
        return runner.mid(6);
    return {};
}

QList<SaveTransfer::Target> SaveTransfer::retiredTargets(const Title& title, const AppSettings& settings, const QList<const RunnerSpec*>& runners)
{
    const QList<Target> candidates = {
        Target{QStringLiteral("xsemu-core"),
               QDir(Paths::runnerDir(QStringLiteral("xsemu-core"))).filePath(QStringLiteral("data/%1/saves/0009000000000001/%2").arg(title.id, title.scid())),
               SaveStore::Format::Victory},
        Target{QStringLiteral("xsemu"), QDir(coreDataRoot(title, settings)).filePath(title.package + QStringLiteral("/gamesave/") + title.scid()), SaveStore::Format::Core}};
    QList<Target> result;
    for (const Target& t : candidates) {
        const bool known = std::any_of(runners.cbegin(), runners.cend(), [&t](const RunnerSpec* r) { return r && r->id == t.runner; });
        if (!known && QFileInfo(t.root).isDir())
            result.append(t);
    }
    const QString profile = QStringLiteral("%1/saves/0009000000000001/%2").arg(title.id, title.scid());
    // the folders of runners the catalog no longer lists, left in the Runners folder with their saves
    for (const QFileInfo& dir : QDir(Paths::runnersDir()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
        const QString id = dir.fileName();
        const bool known = id.startsWith(QLatin1Char('_')) || id == QLatin1String("xsemu-core") || id == QLatin1String("xsemu")
            || std::any_of(runners.cbegin(), runners.cend(), [&id](const RunnerSpec* r) { return r && r->id == id; });
        const QString root = QDir(dir.filePath()).filePath(QStringLiteral("data/") + profile);
        if (!known && QFileInfo::exists(QDir(dir.filePath()).filePath(QStringLiteral("runner.json"))) && QFileInfo(root).isDir())
            result.append(Target{QStringLiteral("removed:") + id, root, SaveStore::Format::Victory});
    }
    // the homes of installs set up before the launcher (RunnerDetect)
    const QMap<QString, QString> found = settings.foundSaves();
    for (auto it = found.cbegin(); it != found.cend(); ++it) {
        const QString root = QDir(it.value()).filePath(profile);
        const QString cnf = cnfProvider(it.value(), title);
        if (QFileInfo(root).isDir())
            result.append(Target{QStringLiteral("found:") + it.key(), root, SaveStore::Format::Victory});
        else if (QFileInfo(cnf).isDir())
            result.append(Target{QStringLiteral("found:") + it.key(), cnf, SaveStore::Format::Cnf});
    }
    return result;
}

QList<SaveTransfer::Target> SaveTransfer::targets(const Title& title, const AppSettings& settings, const QList<const RunnerSpec*>& runners)
{
    const QString scid = title.scid();
    const QString coreData = coreDataRoot(title, settings);
    QList<Target> result;
    for (const RunnerSpec* spec : runners) {
        if (!spec)
            continue;
        if (spec->speaksCoreProtocol()) {
            result.append(Target{spec->id, QDir(coreData).filePath(title.package + QStringLiteral("/gamesave/") + scid), SaveStore::Format::Core});
            continue;
        }
        if (isCnf(*spec)) {
            result.append(Target{spec->id, cnfProvider(cnfData(*spec, settings), title), SaveStore::Format::Cnf});
            continue;
        }
        // a runner's save layout is what its own spec declares: the VIctory lineage names
        // VICTORY_DATA_DIR (DARNER_DATA_DIR since Darner's rename) for its profile, Leonida's runtime
        // LEONIDA_DATA_DIR, larp (and every build of it) LARP_DATA_DIR, and its descendants Clancy
        // CLANCY_DATA_DIR, jaxe JAXE_DATA_DIR and Leila LEILA_DATA_DIR. All seven keep the same container layout under
        // <data>/<title id>/saves/<XUID>/<SCID>. Only a declared entry counts —
        // the same variable in the launcher's own environment (a standalone install on the machine)
        // is not that runner's storage, so a runner that declares none has no layout to write into.
        static const QStringList profileVariables = {QStringLiteral("VICTORY_DATA_DIR"), QStringLiteral("DARNER_DATA_DIR"),
                                                     QStringLiteral("LEONIDA_DATA_DIR"), QStringLiteral("LARP_DATA_DIR"), QStringLiteral("CLANCY_DATA_DIR"),
                                                     QStringLiteral("JAXE_DATA_DIR"), QStringLiteral("LEILA_DATA_DIR")};
        QString dataVariable;
        for (const QString& name : profileVariables) {
            if (std::any_of(spec->environment.cbegin(), spec->environment.cend(),
                            [&name](const QPair<QString, QString>& entry) { return entry.first == name; })) {
                dataVariable = name;
                break;
            }
        }
        const auto tokens = spec->tokens({}, {}, title.package, QStringLiteral("lockhart"), 0);
        const QString victoryData = dataVariable.isEmpty()
            ? QString()
            : QDir::fromNativeSeparators(spec->processEnvironment(tokens, settings.runnerOptions(spec->id), false).value(dataVariable));
        if (!victoryData.isEmpty() && QDir::isAbsolutePath(victoryData))
            result.append(Target{spec->id, QDir(victoryData).filePath(QStringLiteral("%1/saves/0009000000000001/%2").arg(title.id, scid)), SaveStore::Format::Victory});
        else
            result.append(Target{spec->id, {}, std::nullopt});
    }
    return result;
}

QList<SaveTransfer::Backup> SaveTransfer::backups(const Target& target, const QString& launcherData)
{
    if (!target.format)
        return {};
    const QDir folder(backupFolder(target, launcherData));
    if (!cleanParents(folder.path()))
        return {};
    QList<Backup> result;
    for (const QFileInfo& file : folder.entryInfoList({QStringLiteral("*.zip")}, QDir::Files | QDir::NoSymLinks, QDir::Time)) {
        if (file.isFile() && !file.isJunction()) {
            const QString slot = QString::fromUtf8(QByteArray::fromBase64(file.completeBaseName().mid(37).toLatin1(), QByteArray::Base64UrlEncoding));
            result.append(Backup{file.absoluteFilePath(), file.lastModified(), slot});
        }
    }
    return result;
}

bool SaveTransfer::install(const Target& target, const Saves::Snapshot& snapshot, const QString& launcherData,
                           const Saves::Progress& progress, QString* error)
{
    if (!target.format)
        return fail(error, QStringLiteral("This runner doesn't have a verified save format for this title."));
    if (SaveStore::exists(target.root, *target.format, snapshot.name)) {
        const auto old = SaveStore::read(target.root, *target.format, snapshot.name, error);
        if (!old)
            return false;
        const QString folder = backupFolder(target, launcherData);
        if (!cleanParents(folder) || !QDir().mkpath(folder))
            return fail(error, QStringLiteral("Couldn't create a safe backup folder. The target save wasn't changed."));
        const QString slot = QString::fromLatin1(old->name.left(40).toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
        const QString path = QDir(folder).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + QLatin1Char('_') + slot + QStringLiteral(".zip"));
        if (!SaveArchive::write(path, {target.runner, {}, *old}, progress, error))
            return false;
        const auto verified = SaveArchive::read(path, {}, error);
        if (!verified || verified->sourceRunner != target.runner || verified->snapshot.name != old->name
            || verified->snapshot.display != old->display || verified->snapshot.blobs != old->blobs)
            return fail(error, QStringLiteral("Couldn't verify the backup. The target save wasn't changed."));
    }
    return SaveStore::write(target.root, *target.format, snapshot, error);
}

bool SaveTransfer::restore(const Target& target, const Backup& backup, const QString& launcherData,
                           const Saves::Progress& progress, QString* error)
{
    const QString folder = QDir(backupFolder(target, launcherData)).absolutePath();
    const QFileInfo file(backup.path);
    if (!target.format || file.absolutePath() != folder || !cleanParents(folder) || !file.isFile()
        || file.isSymLink() || file.isJunction() || file.suffix() != QLatin1String("zip"))
        return fail(error, QStringLiteral("This isn't a backup for the selected runner and save folder."));
    const auto package = SaveArchive::read(backup.path, progress, error);
    if (!package)
        return false;
    if (package->sourceRunner != target.runner)
        return fail(error, QStringLiteral("This backup belongs to another runner."));
    return install(target, package->snapshot, launcherData, {}, error);
}
