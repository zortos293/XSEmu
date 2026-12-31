#include "Game.h"
#include "Library.h"
#include "ModDeploy.h"
#include "ModLibrary.h"
#include "Paths.h"
#include "RunnerCatalog.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

// The mod library, each game's load order, and how ModDeploy puts a game's mods in place for each way a
// runner loads them, then takes them away (docs/launcher-mods.md).
class TestMods : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    void mappingFindsTheGamesPaths_data();
    void mappingFindsTheGamesPaths();
    void addsFromAFolderAndAZip();
    void refusesWhatIsNotAMod();
    void loadOrderDecidesConflicts();
    void linkedFolderLeavesTheGameByteIdentical();
    void pluginsAreCopiedAndPutBack();
    void aRunnerWithoutModsPlaysTheGame();
    void switchingRunnerUndoesTheLastOne();
    void anotherGamesPluginsAreTakenOutFirst();
    void aRunningLaunchersModsAreLeftAlone();
    void catalogDeclaresHowEachRunnerLoadsMods();
    void catalogRefusesABadModsField_data();
    void catalogRefusesABadModsField();

private:
    Game makeGame(const QString& name);
    static void write(const QString& path, const QByteArray& bytes);
    static QByteArray read(const QString& path);
    static QByteArray treeHash(const QString& root);
    static RunnerSpec runner(const QString& id, bool gameFiles, const QString& pluginsInto = {}, const QStringList& extensions = {});
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_mods;
};

void TestMods::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    qputenv("XSEMU_RUNNERS_DIR", m_dir->filePath(QStringLiteral("runners")).toUtf8());
    m_mods = m_dir->filePath(QStringLiteral("data/mods"));
}

void TestMods::cleanup() { m_dir.reset(); }

void TestMods::write(const QString& path, const QByteArray& bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

QByteArray TestMods::read(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// every entry's path, kind, bytes and modified time: equal only when the folder is byte-identical
QByteArray TestMods::treeHash(const QString& root)
{
    QStringList lines;
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        const QString rel = QDir(root).relativeFilePath(info.filePath());
        lines << (info.isDir() ? QStringLiteral("d ") + rel
                               : QStringLiteral("f %1 %2 %3").arg(rel, QString::fromLatin1(QCryptographicHash::hash(read(info.filePath()), QCryptographicHash::Sha256).toHex()))
                                     .arg(info.lastModified().toMSecsSinceEpoch()));
    }
    lines.sort();
    return QCryptographicHash::hash(lines.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256);
}

Game TestMods::makeGame(const QString& name)
{
    const QString folder = m_dir->filePath(QStringLiteral("games/") + name);
    write(QDir(folder).filePath(QStringLiteral("MicrosoftGame.config")),
          QStringLiteral(R"(<?xml version="1.0" encoding="utf-8"?>
<Game configVersion="1">
  <Identity Name="Fixture.%1" Publisher="CN=Fixture" Version="1.0.0.0"/>
  <ExecutableList><Executable Name="Binaries\%1.exe" Id="Game"/></ExecutableList>
  <ShellVisuals DefaultDisplayName="%1"/>
</Game>
)").arg(name).toUtf8());
    write(QDir(folder).filePath(QStringLiteral("Binaries/%1.exe").arg(name)), "MZ game");
    write(QDir(folder).filePath(QStringLiteral("Data/world.pak")), "world v1");
    write(QDir(folder).filePath(QStringLiteral("Data/ui.pak")), "ui v1");
    write(QDir(folder).filePath(QStringLiteral("Movies/intro.bk2")), "intro");
    QDir().mkpath(QDir(folder).filePath(QStringLiteral("Empty")));
    return Library::readGame(folder);
}

RunnerSpec TestMods::runner(const QString& id, bool gameFiles, const QString& pluginsInto, const QStringList& extensions)
{
    RunnerSpec r;
    r.id = id;
    r.name = id;
    r.mods.gameFiles = gameFiles;
    r.mods.pluginsInto = pluginsInto;
    r.mods.pluginExtensions = extensions;
    return r;
}

namespace {

quint32 crc32(const QByteArray& bytes)
{
    quint32 crc = 0xFFFFFFFFu;
    for (const char c : bytes) {
        crc ^= static_cast<unsigned char>(c);
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// A stored ZIP of every file under root, the way a person zips a mod's folder.
QByteArray zipOf(const QString& root)
{
    const auto u16 = [](quint16 v) { QByteArray b(2, '\0'); qToLittleEndian(v, b.data()); return b; };
    const auto u32 = [](quint32 v) { QByteArray b(4, '\0'); qToLittleEndian(v, b.data()); return b; };
    QByteArray body, directory;
    quint16 count = 0;
    QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        const QByteArray bytes = file.readAll();
        const QByteArray name = QDir(root).relativeFilePath(path).toUtf8();
        const quint32 crc = crc32(bytes);
        const quint32 offset = quint32(body.size());
        const QByteArray common = u16(20) + u16(0x0800) + u16(0) + u16(0) + u16(0x21) + u32(crc) + u32(quint32(bytes.size()))
            + u32(quint32(bytes.size())) + u16(quint16(name.size())) + u16(0);
        body += u32(0x04034b50) + common + name + bytes;
        directory += u32(0x02014b50) + u16(20) + common + u16(0) + u16(0) + u16(0) + u32(0) + u32(offset) + name;
        ++count;
    }
    return body + directory + u32(0x06054b50) + u16(0) + u16(0) + u16(count) + u16(count) + u32(quint32(directory.size()))
        + u32(quint32(body.size())) + u16(0);
}

}

void TestMods::mappingFindsTheGamesPaths_data()
{
    QTest::addColumn<QStringList>("files");
    QTest::addColumn<QString>("strip");
    QTest::addColumn<QString>("add");
    const QStringList game{QStringLiteral("binaries/g.exe"), QStringLiteral("binaries/g.dll"), QStringLiteral("data/world.pak"), QStringLiteral("movies/intro.bk2")};
    Q_UNUSED(game)
    QTest::newRow("already the game's root") << QStringList{QStringLiteral("Data/world.pak")} << QString() << QString();
    QTest::newRow("in a wrapper folder") << QStringList{QStringLiteral("Sharper v2/Data/world.pak"), QStringLiteral("Sharper v2/readme.txt")}
                                         << QStringLiteral("Sharper v2/") << QString();
    QTest::newRow("two wrappers, another runner's layout") << QStringList{QStringLiteral("mods/Fixture/Data/world.pak")}
                                                           << QStringLiteral("mods/Fixture/") << QString();
    QTest::newRow("beside the executable") << QStringList{QStringLiteral("g.dll")} << QString() << QStringLiteral("Binaries/");
    QTest::newRow("new files under a folder the game has") << QStringList{QStringLiteral("Data/extra/new.pak")} << QString() << QString();
    QTest::newRow("new files in a wrapper") << QStringList{QStringLiteral("My Mod/Data/new.pak")} << QStringLiteral("My Mod/") << QString();
}

void TestMods::mappingFindsTheGamesPaths()
{
    QFETCH(QStringList, files);
    QFETCH(QString, strip);
    QFETCH(QString, add);
    const QStringList game{QStringLiteral("binaries/g.exe"), QStringLiteral("binaries/g.dll"), QStringLiteral("data/world.pak"), QStringLiteral("movies/intro.bk2")};
    const ModLibrary::Mapping m = ModLibrary::mapping(files, game, QStringLiteral("Binaries"));
    QCOMPARE(m.strip, strip);
    QCOMPARE(m.add, add);
}

void TestMods::addsFromAFolderAndAZip()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    QVERIFY(game.isValid());
    const ModLibrary lib(m_mods);

    const QString folder = m_dir->filePath(QStringLiteral("src/Brighter Nights"));
    write(QDir(folder).filePath(QStringLiteral("Brighter Nights/Data/world.pak")), "world brighter");
    write(QDir(folder).filePath(QStringLiteral("Brighter Nights/Data/sky.pak")), "sky");
    QString error;
    const auto fromFolder = lib.add(folder, game, {}, QStringLiteral("1.2"), &error);
    QVERIFY2(fromFolder, qPrintable(error));
    QCOMPARE(fromFolder->name, QStringLiteral("Brighter Nights"));
    QCOMPARE(fromFolder->version, QStringLiteral("1.2"));
    QCOMPARE(fromFolder->game, game.titleId());
    QCOMPARE(fromFolder->package, QStringLiteral("Fixture.Coastline"));
    QCOMPARE(fromFolder->files, (QStringList{QStringLiteral("Data/sky.pak"), QStringLiteral("Data/world.pak")}));
    QVERIFY(!fromFolder->plugin);
    QCOMPARE(read(QDir(lib.filesDir(fromFolder->id)).filePath(QStringLiteral("Data/world.pak"))), QByteArray("world brighter"));
    QVERIFY(QFileInfo::exists(QDir(folder).filePath(QStringLiteral("Brighter Nights/Data/world.pak")))); // the source is only read

    const QString zipSrc = m_dir->filePath(QStringLiteral("src/ultrawide"));
    write(QDir(zipSrc).filePath(QStringLiteral("dxgi.dll")), "proxy");
    const QString zip = m_dir->filePath(QStringLiteral("src/Ultrawide Fix.zip"));
    write(zip, zipOf(zipSrc));
    const auto fromZip = lib.add(zip, game, {}, {}, &error);
    QVERIFY2(fromZip, qPrintable(error));
    QCOMPARE(fromZip->name, QStringLiteral("Ultrawide Fix"));
    QCOMPARE(fromZip->files, QStringList{QStringLiteral("dxgi.dll")});
    QVERIFY(fromZip->plugin);

    QCOMPARE(lib.mods().size(), 2);
    QCOMPARE(lib.modsFor(game.titleId()).size(), 2);
    QCOMPARE(lib.modsFor(game.titleId()).first().id, fromFolder->id);
    QVERIFY(QDir(m_mods + QStringLiteral("/staging")).isEmpty());

    QVERIFY(lib.remove(fromFolder->id, &error));
    QCOMPARE(lib.order(game.titleId()).size(), 1);
    QVERIFY(!QFileInfo::exists(lib.filesDir(fromFolder->id)));
}

void TestMods::refusesWhatIsNotAMod()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    const ModLibrary lib(m_mods);
    QString error;
    const QString empty = m_dir->filePath(QStringLiteral("src/empty"));
    QDir().mkpath(empty);
    QVERIFY(!lib.add(empty, game, {}, {}, &error));
    QVERIFY2(error.contains(QStringLiteral("no files")), qPrintable(error));
    const QString text = m_dir->filePath(QStringLiteral("src/readme.txt"));
    write(text, "hi");
    QVERIFY(!lib.add(text, game, {}, {}, &error));
    QVERIFY2(error.contains(QStringLiteral(".zip")), qPrintable(error));
    const QString broken = m_dir->filePath(QStringLiteral("src/broken.zip"));
    write(broken, "not a zip");
    QVERIFY(!lib.add(broken, game, {}, {}, &error));
#ifndef Q_OS_WIN
    const QString linked = m_dir->filePath(QStringLiteral("src/linked"));
    write(QDir(linked).filePath(QStringLiteral("Data/a.pak")), "a");
    QVERIFY(QFile::link(game.folder, QDir(linked).filePath(QStringLiteral("game"))));
    QVERIFY(!lib.add(linked, game, {}, {}, &error));
    QVERIFY2(error.contains(QStringLiteral("link")), qPrintable(error));
#endif
    QVERIFY(lib.mods().isEmpty());
}

void TestMods::loadOrderDecidesConflicts()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    const ModLibrary lib(m_mods);
    QString error;
    const auto modWith = [&](const QString& name, const QList<QPair<QString, QByteArray>>& files) {
        const QString dir = m_dir->filePath(QStringLiteral("src/") + name);
        for (const auto& [path, bytes] : files)
            write(QDir(dir).filePath(path), bytes);
        const auto m = lib.add(dir, game, name, {}, &error);
        return m ? m->id : QString();
    };
    const QString a = modWith(QStringLiteral("A"), {{QStringLiteral("Data/world.pak"), "A"}, {QStringLiteral("Data/a.pak"), "a"}});
    const QString b = modWith(QStringLiteral("B"), {{QStringLiteral("data/WORLD.pak"), "B"}});
    QVERIFY(!a.isEmpty() && !b.isEmpty());

    ModDeploy::Plan plan = ModDeploy::plan(lib, game.titleId());
    QCOMPARE(plan.mods, (QStringList{a, b}));
    QCOMPARE(plan.conflicts.size(), 1); // the same file whatever its case, as Windows opens it
    QCOMPARE(plan.conflicts.first().mods, (QStringList{a, b}));
    const auto winner = [&plan](const QString& path) {
        for (const auto& f : std::as_const(plan.files)) {
            if (f.first.compare(path, Qt::CaseInsensitive) == 0)
                return read(f.second);
        }
        return QByteArray();
    };
    QCOMPARE(winner(QStringLiteral("Data/world.pak")), QByteArray("B"));

    QVERIFY(lib.move(game.titleId(), b, 0));
    plan = ModDeploy::plan(lib, game.titleId());
    QCOMPARE(plan.conflicts.first().mods, (QStringList{b, a}));
    QCOMPARE(winner(QStringLiteral("Data/world.pak")), QByteArray("A"));

    QVERIFY(lib.setEnabled(game.titleId(), a, false));
    plan = ModDeploy::plan(lib, game.titleId());
    QCOMPARE(plan.mods, QStringList{b});
    QVERIFY(plan.conflicts.isEmpty());
    QCOMPARE(winner(QStringLiteral("Data/world.pak")), QByteArray("B"));
    QCOMPARE(lib.order(game.titleId()).size(), 2);
    QVERIFY(!lib.order(game.titleId()).last().enabled);
}

void TestMods::linkedFolderLeavesTheGameByteIdentical()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    const ModLibrary lib(m_mods);
    QString error;
    const QString src = m_dir->filePath(QStringLiteral("src/mod"));
    write(QDir(src).filePath(QStringLiteral("Data/world.pak")), "world modded");
    write(QDir(src).filePath(QStringLiteral("Data/new/extra.pak")), "extra");
    QVERIFY2(lib.add(src, game, QStringLiteral("World"), {}, &error), qPrintable(error));
    const QByteArray before = treeHash(game.folder);

    const RunnerSpec spec = runner(QStringLiteral("linker"), true);
    const ModDeploy::Applied a = ModDeploy::apply(spec, ModDeploy::plan(lib, game.titleId()), m_mods, game, spec.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY2(a.ok(), qPrintable(a.error));
    QCOMPARE(a.files, 2);
    QCOMPARE(a.gameFolder, ModDeploy::linkedFolder(game));
    QVERIFY(!a.gameFolder.startsWith(game.folder + QLatin1Char('/')));
    QCOMPARE(ModDeploy::appliedFor(m_mods, game.titleId()), QStringLiteral("linker"));
    const QDir linked(a.gameFolder);
    QCOMPARE(read(linked.filePath(QStringLiteral("Data/world.pak"))), QByteArray("world modded"));
    QCOMPARE(read(linked.filePath(QStringLiteral("Data/new/extra.pak"))), QByteArray("extra"));
    QCOMPARE(read(linked.filePath(QStringLiteral("Data/ui.pak"))), QByteArray("ui v1"));
    QCOMPARE(read(linked.filePath(QStringLiteral("Binaries/Coastline.exe"))), QByteArray("MZ game"));
    QVERIFY(linked.exists(QStringLiteral("Empty")));
    QVERIFY(QFileInfo::exists(linked.filePath(QStringLiteral("MicrosoftGame.config"))));
    QCOMPARE(read(QDir(game.folder).filePath(QStringLiteral("Data/world.pak"))), QByteArray("world v1"));
    QCOMPARE(treeHash(game.folder), before);
    // the linked folder is not a game the library lists
    QCOMPARE(Library::scan({m_dir->filePath(QStringLiteral("games"))}, 3, false).size(), 1);

    QVERIFY2(ModDeploy::undo(m_mods, game.titleId(), &error), qPrintable(error));
    QVERIFY(!QFileInfo::exists(a.gameFolder));
    QVERIFY(!QFileInfo::exists(QFileInfo(a.gameFolder).path()));
    QVERIFY(ModDeploy::appliedFor(m_mods, game.titleId()).isEmpty());
    QCOMPARE(treeHash(game.folder), before);
    QVERIFY(ModDeploy::undo(m_mods, game.titleId(), &error)); // nothing left: nothing to do
}

void TestMods::pluginsAreCopiedAndPutBack()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    const ModLibrary lib(m_mods);
    QString error;
    const QString src = m_dir->filePath(QStringLiteral("src/plugins"));
    write(QDir(src).filePath(QStringLiteral("x64/dxgi.dll")), "proxy");
    write(QDir(src).filePath(QStringLiteral("x64/fps.asi")), "asi");
    const auto plugin = lib.add(src, game, QStringLiteral("Plugins"), {}, &error);
    QVERIFY2(plugin && plugin->plugin, qPrintable(error));

    const RunnerSpec spec = runner(QStringLiteral("dll-only"), true, QStringLiteral("{runnerDir}/mods"), {QStringLiteral("dll")});
    const QString into = QDir(Paths::runnerDir(spec.id)).filePath(QStringLiteral("mods"));
    write(QDir(into).filePath(QStringLiteral("dxgi.dll")), "the runner's own");
    write(QDir(into).filePath(QStringLiteral("theirs.dll")), "the player's");
    const QByteArray before = treeHash(Paths::runnerDir(spec.id));
    const QByteArray game0 = treeHash(game.folder);

    const ModDeploy::Applied a = ModDeploy::apply(spec, ModDeploy::plan(lib, game.titleId()), m_mods, game, spec.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY2(a.ok(), qPrintable(a.error));
    QCOMPARE(a.plugins, 1);
    QCOMPARE(a.files, 0);
    QCOMPARE(a.gameFolder, game.folder); // no game-file mod: the game's own folder
    QCOMPARE(a.skipped.size(), 1);
    QVERIFY2(a.skipped.first().contains(QStringLiteral("fps.asi")), qPrintable(a.skipped.first()));
    QCOMPARE(read(QDir(into).filePath(QStringLiteral("dxgi.dll"))), QByteArray("proxy"));
    QVERIFY(!QFileInfo::exists(QDir(into).filePath(QStringLiteral("fps.asi"))));

    QVERIFY2(ModDeploy::undo(m_mods, game.titleId(), &error), qPrintable(error));
    QCOMPARE(read(QDir(into).filePath(QStringLiteral("dxgi.dll"))), QByteArray("the runner's own"));
    QCOMPARE(treeHash(Paths::runnerDir(spec.id)), before);
    QCOMPARE(treeHash(game.folder), game0);

    // a folder the runner did not have yet is made for the run and gone after it
    const RunnerSpec fresh = runner(QStringLiteral("fresh"), false, QStringLiteral("{installDir}/mods"), {QStringLiteral("dll"), QStringLiteral("asi")});
    const QString freshInto = QDir(fresh.installDir()).filePath(QStringLiteral("mods"));
    const ModDeploy::Applied b = ModDeploy::apply(fresh, ModDeploy::plan(lib, game.titleId()), m_mods, game, fresh.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY2(b.ok(), qPrintable(b.error));
    QCOMPARE(b.plugins, 2);
    QVERIFY(ModDeploy::undo(m_mods, game.titleId(), &error));
    QVERIFY(!QFileInfo::exists(freshInto));
}

void TestMods::aRunnerWithoutModsPlaysTheGame()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    const ModLibrary lib(m_mods);
    QString error;
    const QString src = m_dir->filePath(QStringLiteral("src/mod"));
    write(QDir(src).filePath(QStringLiteral("Data/world.pak")), "world modded");
    write(QDir(m_dir->filePath(QStringLiteral("src/plugin"))).filePath(QStringLiteral("dxgi.dll")), "proxy");
    QVERIFY(lib.add(src, game, QStringLiteral("World"), {}, &error));
    QVERIFY(lib.add(m_dir->filePath(QStringLiteral("src/plugin")), game, QStringLiteral("Proxy"), {}, &error));
    const QByteArray before = treeHash(game.folder);

    const RunnerSpec none = runner(QStringLiteral("none"), false);
    QCOMPARE(ModDeploy::describe(none), QStringLiteral("This runner doesn't load mods."));
    const ModDeploy::Applied a = ModDeploy::apply(none, ModDeploy::plan(lib, game.titleId()), m_mods, game, none.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY(a.ok());
    QCOMPARE(a.gameFolder, game.folder);
    QCOMPARE(a.files + a.plugins, 0);
    QVERIFY2(a.skipped.join(QLatin1Char(' ')).contains(QStringLiteral("doesn't load mods")), qPrintable(a.skipped.join(QLatin1Char(' '))));
    QVERIFY(ModDeploy::appliedFor(m_mods, game.titleId()).isEmpty());

    // game files only: the plugin is left out and said so
    const RunnerSpec files = runner(QStringLiteral("files"), true);
    const ModDeploy::Applied b = ModDeploy::apply(files, ModDeploy::plan(lib, game.titleId()), m_mods, game, files.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY(b.ok());
    QCOMPARE(b.files, 1);
    QVERIFY2(b.skipped.join(QLatin1Char(' ')).contains(QStringLiteral("plugin")), qPrintable(b.skipped.join(QLatin1Char(' '))));
    QVERIFY(ModDeploy::undo(m_mods, game.titleId(), &error));
    QCOMPARE(treeHash(game.folder), before);
}

// What a run left in place (the launcher stopped mid-run) is undone before the game plays again,
// whichever runner plays it, and by undoAll at the next start.
void TestMods::switchingRunnerUndoesTheLastOne()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    const ModLibrary lib(m_mods);
    QString error;
    write(QDir(m_dir->filePath(QStringLiteral("src/mod"))).filePath(QStringLiteral("Data/world.pak")), "world modded");
    write(QDir(m_dir->filePath(QStringLiteral("src/plugin"))).filePath(QStringLiteral("dxgi.dll")), "proxy");
    QVERIFY(lib.add(m_dir->filePath(QStringLiteral("src/mod")), game, QStringLiteral("World"), {}, &error));
    QVERIFY(lib.add(m_dir->filePath(QStringLiteral("src/plugin")), game, QStringLiteral("Proxy"), {}, &error));
    const QByteArray before = treeHash(game.folder);

    const RunnerSpec first = runner(QStringLiteral("first"), true, QStringLiteral("{runnerDir}/mods"), {QStringLiteral("dll")});
    const RunnerSpec second = runner(QStringLiteral("second"), true, QStringLiteral("{installDir}/plugins"), {QStringLiteral("dll")});
    const QString firstInto = QDir(Paths::runnerDir(first.id)).filePath(QStringLiteral("mods"));
    const QString secondInto = QDir(second.installDir()).filePath(QStringLiteral("plugins"));
    const ModDeploy::Plan plan = ModDeploy::plan(lib, game.titleId());
    QVERIFY(ModDeploy::apply(first, plan, m_mods, game, first.tokens(game.folder, {}, {}, {}, 0)).ok());
    QVERIFY(QFileInfo::exists(QDir(firstInto).filePath(QStringLiteral("dxgi.dll"))));

    const ModDeploy::Applied b = ModDeploy::apply(second, plan, m_mods, game, second.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY2(b.ok(), qPrintable(b.error));
    QVERIFY(!QFileInfo::exists(firstInto));
    QVERIFY(QFileInfo::exists(QDir(secondInto).filePath(QStringLiteral("dxgi.dll"))));
    QCOMPARE(ModDeploy::appliedFor(m_mods, game.titleId()), QStringLiteral("second"));

    QVERIFY(ModDeploy::undoAll(m_mods).isEmpty());
    QVERIFY(!QFileInfo::exists(secondInto));
    QVERIFY(!QFileInfo::exists(b.gameFolder));
    QCOMPARE(treeHash(game.folder), before);
}

// A plugin of one game's run that could not be taken out sits in a folder another game's runner loads
// every DLL from: the next Play, of any game, takes it out first.
void TestMods::anotherGamesPluginsAreTakenOutFirst()
{
    const Game a = makeGame(QStringLiteral("Coastline"));
    const Game b = makeGame(QStringLiteral("Harbour"));
    const ModLibrary lib(m_mods);
    QString error;
    write(QDir(m_dir->filePath(QStringLiteral("src/plugin"))).filePath(QStringLiteral("fps.dll")), "plugin");
    QVERIFY(lib.add(m_dir->filePath(QStringLiteral("src/plugin")), a, QStringLiteral("FPS"), {}, &error));
    const RunnerSpec spec = runner(QStringLiteral("dll-loader"), true, QStringLiteral("{runnerDir}/mods"), {QStringLiteral("dll")});
    const QString into = QDir(Paths::runnerDir(spec.id)).filePath(QStringLiteral("mods"));
    QVERIFY(ModDeploy::apply(spec, ModDeploy::plan(lib, a.titleId()), m_mods, a, spec.tokens(a.folder, {}, {}, {}, 0)).ok());
    QVERIFY(QFileInfo::exists(QDir(into).filePath(QStringLiteral("fps.dll"))));

    const ModDeploy::Applied run = ModDeploy::apply(spec, ModDeploy::plan(lib, b.titleId()), m_mods, b, spec.tokens(b.folder, {}, {}, {}, 0));
    QVERIFY2(run.ok(), qPrintable(run.error));
    QCOMPARE(run.gameFolder, b.folder);
    QVERIFY(!QFileInfo::exists(QDir(into).filePath(QStringLiteral("fps.dll"))));
    QVERIFY(ModDeploy::appliedFor(m_mods, a.titleId()).isEmpty());
}

// Another launcher still running put a game's mods in place: its game may be playing from them, so a
// start leaves them and Play here refuses until that launcher is gone.
void TestMods::aRunningLaunchersModsAreLeftAlone()
{
    const Game game = makeGame(QStringLiteral("Coastline"));
    const ModLibrary lib(m_mods);
    QString error;
    write(QDir(m_dir->filePath(QStringLiteral("src/mod"))).filePath(QStringLiteral("Data/world.pak")), "world modded");
    QVERIFY(lib.add(m_dir->filePath(QStringLiteral("src/mod")), game, QStringLiteral("World"), {}, &error));
    const RunnerSpec spec = runner(QStringLiteral("linker"), true);
    const ModDeploy::Applied first = ModDeploy::apply(spec, ModDeploy::plan(lib, game.titleId()), m_mods, game, spec.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY(first.ok());

    QProcess other;
#ifdef Q_OS_WIN
    other.start(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("ping -n 30 127.0.0.1 >nul")});
#else
    other.start(QStringLiteral("sleep"), {QStringLiteral("30")});
#endif
    QVERIFY(other.waitForStarted());
    const qint64 started = ModDeploy::processStartedAt(other.processId());
    QVERIFY(started != 0);
    QCOMPARE(ModDeploy::processStartedAt(other.processId()), started);
    const QString record = m_mods + QStringLiteral("/applied/") + game.titleId() + QStringLiteral(".json");
    QFile f(record);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QJsonObject journal = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    // the same pid with another start time is a program that reused it, not the launcher
    journal.insert(QStringLiteral("pid"), double(other.processId()));
    journal.insert(QStringLiteral("started"), QString::number(started + 1));
    write(record, QJsonDocument(journal).toJson());
    QVERIFY(!ModDeploy::ownerRunning(m_mods, game.titleId()));
    journal.insert(QStringLiteral("started"), QString::number(started));
    write(record, QJsonDocument(journal).toJson());

    QVERIFY(ModDeploy::ownerRunning(m_mods, game.titleId()));
    QCOMPARE(ModDeploy::undoAll(m_mods), QStringList{game.titleId()});
    QVERIFY(QFileInfo::exists(first.gameFolder));
    const ModDeploy::Applied refused = ModDeploy::apply(spec, ModDeploy::plan(lib, game.titleId()), m_mods, game, spec.tokens(game.folder, {}, {}, {}, 0));
    QVERIFY(!refused.ok());
    QVERIFY2(refused.error.contains(QStringLiteral("Another XSEmu Launcher")), qPrintable(refused.error));
    QVERIFY(QFileInfo::exists(first.gameFolder));
    QVERIFY(!ModDeploy::undo(m_mods, game.titleId(), &error)); // never under a running launcher's game
    QVERIFY(QFileInfo::exists(first.gameFolder));

    other.kill();
    QVERIFY(other.waitForFinished());
    QVERIFY(!ModDeploy::ownerRunning(m_mods, game.titleId()));
    QVERIFY(ModDeploy::undoAll(m_mods).isEmpty());
    QVERIFY(!QFileInfo::exists(first.gameFolder));
}

void TestMods::catalogDeclaresHowEachRunnerLoadsMods()
{
    const RunnerCatalog c = RunnerCatalog::parse(RunnerCatalog::builtIn());
    QVERIFY2(c.usable() && c.skipped.isEmpty(), qPrintable(c.error + c.skipped.join(QLatin1Char('\n'))));
    QHash<QString, RunnerSpec::ModLoading> by;
    for (const RunnerSpec& r : c.runners)
        by.insert(r.id, r.mods);
    for (const QString& id : by.keys())
        QVERIFY2(by.value(id).gameFiles, qPrintable(id)); // every runner reads the game from the folder it is given
    QCOMPARE(by.value(QStringLiteral("larp")).pluginsInto, QString());
    QCOMPARE(by.value(QStringLiteral("victory-lite")).pluginsInto, QString());
    QCOMPARE(by.value(QStringLiteral("larp-amd")).pluginsInto, QStringLiteral("{installDir}/mods"));
    QCOMPARE(by.value(QStringLiteral("larp-amd")).pluginExtensions, (QStringList{QStringLiteral("dll"), QStringLiteral("asi")}));
    QCOMPARE(by.value(QStringLiteral("larp-community")).pluginsInto, QStringLiteral("{installDir}/Larp/mods"));
    QCOMPARE(by.value(QStringLiteral("larp-gimzzy")).pluginsInto, QStringLiteral("{installDir}/Gimzzy-Larp1/mods"));
    QCOMPARE(by.value(QStringLiteral("darner")).pluginsInto, QStringLiteral("{installDir}/mods"));
    QCOMPARE(by.value(QStringLiteral("darner")).pluginExtensions, (QStringList{QStringLiteral("dll"), QStringLiteral("asi")}));
    QCOMPARE(by.value(QStringLiteral("sandbar")).pluginExtensions, QStringList{QStringLiteral("dll")});
}

void TestMods::catalogRefusesABadModsField_data()
{
    QTest::addColumn<QByteArray>("mods");
    QTest::addColumn<QString>("why");
    QTest::newRow("neither") << QByteArray(R"({"note": "x"})") << QStringLiteral("neither gameFiles nor plugins");
    QTest::newRow("unknown way") << QByteArray(R"({"gameFiles": "overlay"})") << QStringLiteral("gameFiles");
    QTest::newRow("plugins outside the runner") << QByteArray(R"({"plugins": {"into": "{gameDir}/mods", "extensions": ["dll"]}})") << QStringLiteral("into");
    QTest::newRow("plugins up and out") << QByteArray(R"({"plugins": {"into": "{runnerDir}/../x", "extensions": ["dll"]}})") << QStringLiteral("into");
    QTest::newRow("dotted extension") << QByteArray(R"({"plugins": {"into": "{runnerDir}/mods", "extensions": [".dll"]}})") << QStringLiteral("extensions");
    QTest::newRow("no extensions") << QByteArray(R"({"plugins": {"into": "{runnerDir}/mods"}})") << QStringLiteral("extensions");
}

void TestMods::catalogRefusesABadModsField()
{
    QFETCH(QByteArray, mods);
    QFETCH(QString, why);
    const QByteArray entry = R"({"id": "modded", "name": "modded", "summary": "s", "licence": "MIT", "install": "release", "releaseTag": "v1", "assetName": "m.zip",
        "assetSha256": ")" + QByteArray(64, 'a') + R"(", "assetUrl": "https://example.com/{tag}/m.zip", "executable": "m.exe", "launchArgs": ["{gameExe}"], "mods": )" + mods + "}";
    const RunnerCatalog good = RunnerCatalog::parse(R"({"schemaVersion": 1, "runners": [)" + QByteArray(entry).replace(mods, R"({"gameFiles": "linkedFolder"})") + R"(, {"id": "other", "name": "other", "summary": "s", "licence": "MIT", "install": "release", "releaseTag": "v1", "assetName": "o.zip", "assetSha256": ")" + QByteArray(64, 'b') + R"(", "assetUrl": "https://example.com/{tag}/o.zip", "executable": "o.exe", "launchArgs": ["{gameExe}"]}]})");
    QVERIFY2(good.usable() && good.skipped.isEmpty(), qPrintable(good.error + good.skipped.join(QLatin1Char('\n'))));
    QVERIFY(good.runners.first().mods.gameFiles);
    QVERIFY(!good.runners.last().mods.loadsMods());
    const RunnerCatalog bad = RunnerCatalog::parse(R"({"schemaVersion": 1, "runners": [)" + entry + R"(, {"id": "other", "name": "other", "summary": "s", "licence": "MIT", "install": "release", "releaseTag": "v1", "assetName": "o.zip", "assetSha256": ")" + QByteArray(64, 'b') + R"(", "assetUrl": "https://example.com/{tag}/o.zip", "executable": "o.exe", "launchArgs": ["{gameExe}"]}]})");
    QVERIFY2(bad.usable(), qPrintable(bad.error));
    QCOMPARE(bad.skippedIds, QStringList{QStringLiteral("modded")});
    QVERIFY2(bad.skipped.first().contains(why), qPrintable(bad.skipped.first()));
}

QTEST_GUILESS_MAIN(TestMods)
#include "tst_mods.moc"
