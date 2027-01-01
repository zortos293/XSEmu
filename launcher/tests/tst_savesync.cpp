#include "AppSettings.h"
#include "Paths.h"
#include "Runner.h"
#include "SaveArchive.h"
#include "SaveImport.h"
#include "SaveStore.h"
#include "SaveSync.h"
#include "SaveTransfer.h"
#include "SaveWgs.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QTest>
#include <QtEndian>

#include <chrono>
#include <filesystem>

using namespace Qt::StringLiterals;

namespace {

// A made-up title.
const SaveTransfer::Title kTitle{u"ContosoStudios.SaveFixture"_s, u"1A2B3C4D"_s, u"Save Fixture"_s};
const auto kScid = u"00000000-0000-0000-0000-00001a2b3c4d"_s;
const auto kBase = QDateTime::fromMSecsSinceEpoch(1795898716000LL, QTimeZone::utc());

Saves::Snapshot slot(const QString& name, const QByteArray& data, const QString& display = u"Fixture slot"_s)
{
    return {name, display, {}, {{u"Save Game Data"_s, data}, {u"Save Game Header"_s, "fixture header"}, {u"meta.bin"_s, QByteArray("\x00\x01\xff", 3)}}};
}

bool sameSave(const Saves::Snapshot& a, const Saves::Snapshot& b)
{
    return a.name == b.name && a.display == b.display && a.blobs == b.blobs;
}

bool put(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

// larp's game save layout, written and read here on their own from larp's source (its xgamesave
// module), not through the launcher's SaveStore, so the tests prove the two agree:
//   <data>/<title id>/saves/<XUID>/<SCID>/<name made safe, cut to 100>~<FNV-1a 64 of the name>/v<N>/
//     manifest  u32 LE length-prefixed strings: name, display name, then each blob name
//     0, 1, ... the blobs in manifest order, which is name order
namespace larp {

QString fileName(const QString& name)
{
    QString out;
    for (const char c : name.toUtf8()) {
        const auto b = static_cast<unsigned char>(c);
        if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || b == '-' || b == '_')
            out += QLatin1Char(c);
        else
            out += u'%' + QString::number(b, 16).toUpper().rightJustified(2, u'0');
    }
    return out;
}

QString folder(const QString& name)
{
    quint64 hash = 0xcbf29ce484222325ULL;
    for (const char c : name.toUtf8())
        hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ULL;
    return fileName(name).left(100) + u'~' + QString::number(hash, 16).rightJustified(16, u'0');
}

QString provider(const QString& dataDir)
{
    return QDir(dataDir).filePath(u"%1/saves/%2/%3"_s.arg(kTitle.id, u"0009000000000001"_s, fileName(kScid)));
}

QByteArray field(const QString& s)
{
    const QByteArray bytes = s.toUtf8();
    QByteArray out(4, '\0');
    qToLittleEndian(quint32(bytes.size()), out.data());
    return out + bytes;
}

bool write(const QString& root, const Saves::Snapshot& save, int version)
{
    const QString dir = QDir(root).filePath(folder(save.name) + u"/v"_s + QString::number(version));
    QByteArray manifest = field(save.name) + field(save.display);
    int i = 0;
    for (auto it = save.blobs.cbegin(); it != save.blobs.cend(); ++it, ++i) {
        manifest += field(it.key());
        if (!put(dir + u'/' + QString::number(i), it.value()))
            return false;
    }
    return put(dir + u"/manifest"_s, manifest);
}

QMap<QString, Saves::Snapshot> read(const QString& root)
{
    QMap<QString, Saves::Snapshot> out;
    for (const QFileInfo& container : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!container.fileName().contains(u'~'))
            continue;
        int newest = 0;
        for (const QString& v : QDir(container.filePath()).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            bool ok = false;
            const int n = v.startsWith(u'v') ? v.mid(1).toInt(&ok) : 0;
            if (ok)
                newest = qMax(newest, n);
        }
        QFile file(container.filePath() + u"/v"_s + QString::number(newest) + u"/manifest"_s);
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QByteArray bytes = file.readAll();
        QStringList fields;
        for (qsizetype at = 0; at + 4 <= bytes.size();) {
            const auto length = qFromLittleEndian<quint32>(bytes.constData() + at);
            fields << QString::fromUtf8(bytes.mid(at + 4, length));
            at += 4 + length;
        }
        if (fields.size() < 2 || folder(fields[0]) != container.fileName())
            continue;
        Saves::Snapshot save{fields[0], fields[1], {}, {}};
        for (qsizetype i = 2; i < fields.size(); ++i) {
            QFile blob(container.filePath() + u"/v"_s + QString::number(newest) + u'/' + QString::number(i - 2));
            if (blob.open(QIODevice::ReadOnly))
                save.blobs.insert(fields[i], blob.readAll());
        }
        out.insert(save.name, save);
    }
    return out;
}

}

// Every file and folder of a container gets this time, so its save time reads the same on any format.
void stamp(const QString& root, const QString& physical, const QDateTime& at)
{
    namespace fs = std::filesystem;
    const auto when = fs::file_time_type::clock::now() + std::chrono::milliseconds(at.toMSecsSinceEpoch() - QDateTime::currentMSecsSinceEpoch());
    const QString top = QDir(root).filePath(physical);
    QDirIterator it(top, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    QStringList paths{top};
    while (it.hasNext())
        paths << it.next();
    for (const QString& p : paths)
        fs::last_write_time(fs::path(p.toStdWString()), when);
}

struct Folders {
    SaveTransfer::Target larp, victory, core;
    QString data; // the launcher's data folder
};

Folders folders(const QTemporaryDir& temp)
{
    return {{u"larp"_s, larp::provider(temp.filePath(u"runners/larp/data"_s)), SaveStore::Format::Victory},
            {u"victory-nvidia"_s, temp.filePath(u"runners/victory-nvidia/data/1A2B3C4D/saves/0009000000000001/"_s + kScid), SaveStore::Format::Victory},
            {u"xsemu"_s, temp.filePath(u"core/ContosoStudios.SaveFixture/gamesave/"_s + kScid), SaveStore::Format::Core},
            temp.filePath(u"launcher"_s)};
}

std::optional<Saves::Snapshot> readSave(const SaveTransfer::Target& t, const QString& name)
{
    QString error;
    auto save = SaveStore::read(t.root, *t.format, name, &error);
    if (!save)
        qWarning("%s", qPrintable(error));
    return save;
}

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

// A stored (uncompressed) ZIP of every file under root, the way a person zips a save folder.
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

class TestSaveSync : public QObject {
    Q_OBJECT

private slots:
    // A runner is a larp build by what its catalog entry declares, LARP_DATA_DIR, not by its id: the
    // curated builds and any new one get the same save folder.
    void larpBuildsHaveASaveFolder()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        qputenv("XSEMU_LAUNCHER_DATA", temp.filePath(u"launcher"_s).toUtf8());
        qputenv("XSEMU_RUNNERS_DIR", temp.filePath(u"runners"_s).toUtf8());
        AppSettings settings(temp.filePath(u"settings.ini"_s));
        RunnerSpec next;
        next.id = u"larp-next"_s;
        next.name = u"larp (next)"_s;
        next.install = RunnerSpec::Install::ReleaseAsset;
        next.executable = u"bin/larp.exe"_s;
        next.environment = {{u"LARP_CACHE_DIR"_s, u"{runnerDir}/cache"_s}, {u"LARP_DATA_DIR"_s, u"{runnerDir}/data"_s}};
        QList<const RunnerSpec*> runners{&next};
        for (const RunnerSpec& spec : Runners::curated())
            runners << &spec;
        int larpBuilds = 0;
        for (const SaveTransfer::Target& target : SaveTransfer::targets(kTitle, settings, runners)) {
            const RunnerSpec* spec = *std::find_if(runners.cbegin(), runners.cend(), [&target](const RunnerSpec* r) { return r->id == target.runner; });
            const bool larp = std::any_of(spec->environment.cbegin(), spec->environment.cend(),
                                          [](const QPair<QString, QString>& e) { return e.first == u"LARP_DATA_DIR"_s; });
            if (!larp)
                continue;
            ++larpBuilds;
            QVERIFY2(target.format == SaveStore::Format::Victory, qPrintable(target.runner));
            QCOMPARE(QDir::cleanPath(target.root), QDir::cleanPath(larp::provider(QDir(Paths::runnerDir(target.runner)).filePath(u"data"_s))));
        }
        QVERIFY2(larpBuilds >= 2, "the made-up build and at least one curated larp build");
    }

    // Every runner in the catalog, larp (Community) included, has a save folder in its own runner folder,
    // and a save played on one reaches every other at Play, in turn around the whole catalog and back,
    // byte for byte, each replaced slot backed up.
    void everyCatalogRunnerSyncsAround()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        qputenv("XSEMU_LAUNCHER_DATA", temp.filePath(u"launcher"_s).toUtf8());
        qputenv("XSEMU_RUNNERS_DIR", temp.filePath(u"runners"_s).toUtf8());
        Paths::setKnownLocalAppDataDir(temp.filePath(u"local"_s));
        const auto known = qScopeGuard([] { Paths::setKnownLocalAppDataDir({}); });
        AppSettings settings(temp.filePath(u"settings.ini"_s));
        const QString data = temp.filePath(u"launcher"_s);
        QList<const RunnerSpec*> runners;
        for (const RunnerSpec& spec : Runners::curated())
            runners << &spec;
        const auto targets = SaveTransfer::targets(kTitle, settings, runners);
        QCOMPARE(targets.size(), runners.size());
        QStringList ids;
        for (const SaveTransfer::Target& t : targets) {
            ids << t.runner;
            // CNF keeps its saves in its own data folder, in its own layout
            const bool cnf = t.runner == u"cnf"_s;
            QVERIFY2(t.format == (cnf ? SaveStore::Format::Cnf : SaveStore::Format::Victory), qPrintable(t.runner));
            QVERIFY2(QDir::cleanPath(t.root).startsWith(QDir::cleanPath(cnf ? temp.path() : Paths::runnerDir(t.runner)) + u'/'), qPrintable(t.root));
        }
        QVERIFY(ids.contains(u"larp-community"_s));
        QVERIFY(ids.contains(u"cnf"_s));

        auto played = slot(u"slot_1"_s, "first");
        QString error;
        QVERIFY2(SaveStore::write(targets.first().root, *targets.first().format, played, &error), qPrintable(error));
        for (int lap = 0; lap < 2; ++lap) {
            for (qsizetype i = 1; i <= targets.size(); ++i) {
                const SaveTransfer::Target& next = targets.at(i % targets.size());
                QList<SaveTransfer::Target> others = targets;
                others.removeAt(i % targets.size());
                const auto plan = SaveSync::plan(kTitle, next, others, data);
                QVERIFY2(plan.warnings.isEmpty(), qPrintable(plan.warnings.join(u'\n')));
                QCOMPARE(plan.steps.size(), 1);
                QCOMPARE(plan.steps.front().kind, SaveSync::Step::Kind::Copy);
                const auto result = SaveSync::apply(plan, SaveSync::Resolve::Newest, data);
                QVERIFY2(result.errors.isEmpty(), qPrintable(result.errors.join(u'\n')));
                QVERIFY2(sameSave(*readSave(next, played.name), played), qPrintable(next.runner));
                // the runner plays on: a new save there is what the next one gets
                played = slot(u"slot_1"_s, QByteArray("played on ") + next.runner.toUtf8() + QByteArray::number(lap));
                QVERIFY2(SaveStore::write(next.root, *next.format, played, &error), qPrintable(error));
            }
        }
        for (const SaveTransfer::Target& t : targets)
            QVERIFY2(!SaveTransfer::backups(t, data).isEmpty(), qPrintable(t.runner));
    }

    // The launcher reads what larp writes (with an unfinished version and an older one beside it) and
    // larp reads what the launcher writes, names that need escaping included.
    void readsAndWritesLarpsLayout()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        const auto first = slot(u"slot_1"_s, "first");
        const auto second = slot(u"slot_1"_s, "second", u"Checkpoint \u00e9"_s);
        QVERIFY(larp::write(f.larp.root, first, 1));
        QVERIFY(larp::write(f.larp.root, second, 2));
        QVERIFY(put(QDir(f.larp.root).filePath(larp::folder(u"slot_1"_s) + u"/v3.new/0"_s), "half written"));
        QString warning;
        const auto entries = SaveStore::list(f.larp.root, SaveStore::Format::Victory, &warning);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.front().display, second.display);
        const auto read = readSave(f.larp, u"slot_1"_s);
        QVERIFY(read && sameSave(*read, second));

        const auto mine = slot(u"Saves/profile.dat"_s, QByteArray(70000, 'x'), u"Profile"_s);
        QString error;
        QVERIFY2(SaveStore::write(f.larp.root, SaveStore::Format::Victory, mine, &error), qPrintable(error));
        const auto seen = larp::read(f.larp.root);
        QCOMPARE(seen.size(), 2);
        QVERIFY(sameSave(seen.value(mine.name), mine));
        QVERIFY(sameSave(seen.value(second.name), second));
        QVERIFY2(SaveStore::write(f.larp.root, SaveStore::Format::Victory, first, &error), qPrintable(error));
        QVERIFY(sameSave(larp::read(f.larp.root).value(first.name), first));
    }

    // larp to every format the launcher writes or reads, and back, byte for byte.
    void roundTrips()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        const auto original = slot(u"slot_2"_s, QByteArray::fromHex("00ff10ee7f80"), u"Night drive"_s);
        QVERIFY(larp::write(f.larp.root, original, 4));
        QString error;
        const auto fromLarp = readSave(f.larp, original.name);
        QVERIFY(fromLarp && sameSave(*fromLarp, original));

        // a VIctory-lineage runner and the Core layout
        for (const SaveTransfer::Target& other : {f.victory, f.core}) {
            QVERIFY2(SaveTransfer::install(other, *fromLarp, f.data, {}, &error), qPrintable(error));
            const auto there = readSave(other, original.name);
            QVERIFY(there && sameSave(*there, original));
            const QString back = temp.filePath(u"back-"_s + other.runner);
            QVERIFY2(SaveStore::write(back, SaveStore::Format::Victory, *there, &error), qPrintable(error));
            QVERIFY(sameSave(larp::read(back).value(original.name), original));
        }

        // a Share ZIP
        const QString share = temp.filePath(u"share.zip"_s);
        QVERIFY2(SaveArchive::write(share, {u"larp"_s, {}, *fromLarp}, {}, &error), qPrintable(error));
        const auto package = SaveArchive::read(share, {}, &error);
        QVERIFY2(package, qPrintable(error));
        QCOMPARE(package->sourceRunner, u"larp"_s);
        QVERIFY(sameSave(package->snapshot, original));

        // a copied larp save folder, as a folder and zipped
        const auto folder = SaveImport::read(f.larp.root, {}, &error);
        QVERIFY2(folder && folder->size() == 1, qPrintable(error));
        QVERIFY(sameSave(folder->front(), original));
        const QString native = temp.filePath(u"native.zip"_s);
        QVERIFY(put(native, zipOf(QDir(temp.filePath(u"runners/larp/data"_s)).filePath(kTitle.id))));
        const auto zipped = SaveImport::read(native, {}, &error);
        QVERIFY2(zipped && zipped->size() == 1, qPrintable(error));
        QVERIFY(sameSave(zipped->front(), original));
        const QString imported = temp.filePath(u"imported"_s);
        QVERIFY2(SaveStore::write(imported, SaveStore::Format::Victory, zipped->front(), &error), qPrintable(error));
        QVERIFY(sameSave(larp::read(imported).value(original.name), original));
    }

    // A connected-storage (WGS) profile reads into larp's layout; the launcher reads WGS, never writes it.
    void wgsIntoLarp()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        const auto le32 = [](quint32 v) { QByteArray b(4, '\0'); qToLittleEndian(v, b.data()); return b; };
        const auto le64 = [](quint64 v) { QByteArray b(8, '\0'); qToLittleEndian(v, b.data()); return b; };
        const auto text = [&le32](const QString& v) {
            QByteArray b = le32(quint32(v.size()));
            for (QChar c : v)
                b.append(char(c.unicode() & 0xFF)).append(char(c.unicode() >> 8));
            return b;
        };
        const auto stampOf = [&le64](const QDateTime& t) { return le64(quint64(t.toMSecsSinceEpoch()) * 10000 + 116444736000000000ULL); };
        const QByteArray folderGuid = QByteArray::fromHex("0123456789abcdef0123456789abcdef");
        const QByteArray blobGuid = QByteArray::fromHex("deadbeef010203041122334455667788");
        QByteArray index = le32(14) + le32(1) + text(u"process"_s) + text(u"Package_123!App"_s) + stampOf(kBase) + le32(2)
            + text(u"00000000-0000-0000-0000-000000000001"_s) + le64(0x10000000ULL);
        index += text(u"slot_3"_s) + text(u"Harbour"_s) + text(u"\"0x8DF26F0B0826728\""_s) + char(1) + le32(1) + folderGuid
            + stampOf(kBase) + le32(1) + le32(0) + le64(4);
        QVERIFY(put(temp.filePath(u"wgs/containers.index"_s), index));
        QByteArray name(128, '\0');
        name[0] = 'd';
        name[2] = 'a';
        name[4] = 't';
        name[6] = 'a';
        QVERIFY(put(temp.filePath(u"wgs/67452301AB89EFCD0123456789ABCDEF/container.1"_s), le32(4) + le32(1) + name + blobGuid + blobGuid));
        QVERIFY(put(temp.filePath(u"wgs/67452301AB89EFCD0123456789ABCDEF/EFBEADDE020104031122334455667788"_s), QByteArray::fromHex("007f80ff")));
        QString error;
        const auto wgs = SaveWgs::read(temp.filePath(u"wgs"_s), &error);
        QVERIFY2(wgs && wgs->size() == 1, qPrintable(error));
        QVERIFY2(SaveTransfer::install(f.larp, wgs->front(), f.data, {}, &error), qPrintable(error));
        const auto inLarp = larp::read(f.larp.root).value(u"slot_3"_s);
        QCOMPARE(inLarp.display, u"Harbour"_s);
        QCOMPARE(inLarp.blobs.value(u"data"_s), QByteArray::fromHex("007f80ff"));
    }

    // Play with VIctory after larp: larp's save comes over; the record keeps the next Play from copying
    // again; back on larp, VIctory's newer save comes back, larp's old slot backed up and restorable.
    void followsPlayBetweenRunners()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        const auto played = slot(u"slot_1"_s, "played on larp");
        QVERIFY(larp::write(f.larp.root, played, 1));

        auto plan = SaveSync::plan(kTitle, f.victory, {f.larp, f.core}, f.data);
        QCOMPARE(plan.steps.size(), 1);
        QCOMPARE(plan.steps.front().kind, SaveSync::Step::Kind::Copy);
        QCOMPARE(plan.steps.front().source.runner, u"larp"_s);
        auto result = SaveSync::apply(plan, SaveSync::Resolve::Newest, f.data);
        QVERIFY2(result.errors.isEmpty(), qPrintable(result.errors.join(u'\n')));
        QCOMPARE(result.copied.size(), 1);
        QVERIFY(!result.copied.front().replaced);
        QVERIFY(sameSave(*readSave(f.victory, played.name), played));
        QVERIFY(SaveTransfer::backups(f.victory, f.data).isEmpty());
        QVERIFY(QFileInfo::exists(SaveSync::recordPath(kTitle, f.data)));

        // nothing changed: nothing to do, for either runner
        QVERIFY(SaveSync::plan(kTitle, f.victory, {f.larp, f.core}, f.data).steps.isEmpty());
        QVERIFY(SaveSync::plan(kTitle, f.larp, {f.victory, f.core}, f.data).steps.isEmpty());

        // VIctory plays on; switching back to larp brings that over without asking
        const auto later = slot(u"slot_1"_s, "played on VIctory");
        QString error;
        QVERIFY2(SaveStore::write(f.victory.root, *f.victory.format, later, &error), qPrintable(error));
        plan = SaveSync::plan(kTitle, f.larp, {f.victory, f.core}, f.data);
        QCOMPARE(plan.steps.size(), 1);
        QCOMPARE(plan.steps.front().kind, SaveSync::Step::Kind::Copy);
        result = SaveSync::apply(plan, SaveSync::Resolve::Newest, f.data);
        QCOMPARE(result.copied.size(), 1);
        QVERIFY(result.copied.front().replaced);
        QVERIFY(sameSave(larp::read(f.larp.root).value(played.name), later));
        const auto backups = SaveTransfer::backups(f.larp, f.data);
        QCOMPARE(backups.size(), 1);
        QVERIFY2(SaveTransfer::restore(f.larp, backups.front(), f.data, {}, &error), qPrintable(error));
        QVERIFY(sameSave(larp::read(f.larp.root).value(played.name), played));

        // and the Saves page can say what the last sync did
        const auto last = SaveSync::last(kTitle, f.data);
        QVERIFY(last);
        QCOMPARE(last->runner, u"larp"_s);
        QCOMPARE(last->copied.size(), 1);
        QCOMPARE(last->copied.front().from, u"victory-nvidia"_s);
    }

    // Of several runners that changed since the last sync, the newest save wins; the others are left
    // where they are and the record counts them as seen.
    void newestChangedCopyWins()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        const auto base = slot(u"slot_1"_s, "base");
        QString error;
        QVERIFY(SaveStore::write(f.victory.root, *f.victory.format, base, &error));
        SaveSync::apply(SaveSync::plan(kTitle, f.larp, {f.victory, f.core}, f.data), SaveSync::Resolve::Newest, f.data);
        SaveSync::apply(SaveSync::plan(kTitle, f.core, {f.victory, f.larp}, f.data), SaveSync::Resolve::Newest, f.data);
        QVERIFY(sameSave(*readSave(f.core, base.name), base));

        const auto older = slot(u"slot_1"_s, "older, on larp");
        const auto newer = slot(u"slot_1"_s, "newer, on the Core");
        QVERIFY(SaveStore::write(f.larp.root, *f.larp.format, older, &error));
        QVERIFY(SaveStore::write(f.core.root, *f.core.format, newer, &error));
        stamp(f.larp.root, larp::folder(u"slot_1"_s), kBase.addSecs(3600));
        stamp(f.core.root, u"slot_1"_s, kBase.addSecs(7200));
        auto plan = SaveSync::plan(kTitle, f.victory, {f.larp, f.core}, f.data);
        QCOMPARE(plan.steps.size(), 1);
        QCOMPARE(plan.steps.front().kind, SaveSync::Step::Kind::Copy);
        QCOMPARE(plan.steps.front().source.runner, u"xsemu"_s);
        SaveSync::apply(plan, SaveSync::Resolve::Newest, f.data);
        QVERIFY(sameSave(*readSave(f.victory, base.name), newer));
        QVERIFY(sameSave(larp::read(f.larp.root).value(base.name), older));
        QVERIFY(SaveSync::plan(kTitle, f.victory, {f.larp, f.core}, f.data).steps.isEmpty());

        // but larp's own diverged copy is a conflict when larp plays next
        plan = SaveSync::plan(kTitle, f.larp, {f.victory, f.core}, f.data);
        QVERIFY(plan.hasConflicts());
    }

    // Both sides changed since their last sync: ask. Defer writes nothing and asks again; keeping the
    // runner's copy settles it; Newest takes the newer save and backs up the replaced one.
    void bothChangedIsAConflict()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        const auto base = slot(u"slot_1"_s, "base");
        QVERIFY(larp::write(f.larp.root, base, 1));
        SaveSync::apply(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data), SaveSync::Resolve::Newest, f.data);

        const auto onLarp = slot(u"slot_1"_s, "larp side");
        const auto onVictory = slot(u"slot_1"_s, "VIctory side");
        QString error;
        QVERIFY(SaveStore::write(f.larp.root, *f.larp.format, onLarp, &error));
        QVERIFY(SaveStore::write(f.victory.root, *f.victory.format, onVictory, &error));
        stamp(f.larp.root, larp::folder(u"slot_1"_s), kBase.addSecs(100));
        stamp(f.victory.root, larp::folder(u"slot_1"_s), kBase.addSecs(50));

        auto plan = SaveSync::plan(kTitle, f.victory, {f.larp}, f.data);
        QVERIFY(plan.hasConflicts());
        auto result = SaveSync::apply(plan, SaveSync::Resolve::Defer, f.data);
        QCOMPARE(result.deferred.size(), 1);
        QVERIFY(sameSave(*readSave(f.victory, base.name), onVictory));
        QVERIFY(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data).hasConflicts());

        result = SaveSync::apply(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data), SaveSync::Resolve::Newest, f.data);
        QCOMPARE(result.copied.size(), 1);
        QVERIFY(sameSave(*readSave(f.victory, base.name), onLarp));
        const auto backups = SaveTransfer::backups(f.victory, f.data);
        QCOMPARE(backups.size(), 1);
        const auto backup = SaveArchive::read(backups.front().path, {}, &error);
        QVERIFY(backup && sameSave(backup->snapshot, onVictory));
        QVERIFY(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data).steps.isEmpty());

        // keep the runner's own: nothing written, and settled
        const auto again = slot(u"slot_1"_s, "VIctory again");
        const auto larpAgain = slot(u"slot_1"_s, "larp again");
        QVERIFY(SaveStore::write(f.victory.root, *f.victory.format, again, &error));
        QVERIFY(SaveStore::write(f.larp.root, *f.larp.format, larpAgain, &error));
        plan = SaveSync::plan(kTitle, f.victory, {f.larp}, f.data);
        QVERIFY(plan.hasConflicts());
        result = SaveSync::apply(plan, SaveSync::Resolve::KeepTarget, f.data);
        QCOMPARE(result.kept.size(), 1);
        QVERIFY(sameSave(*readSave(f.victory, base.name), again));
        QVERIFY(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data).steps.isEmpty());
    }

    // With no record yet, two runners with different saves are a conflict, not a guess.
    void firstSyncOfDivergedSavesAsks()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        QString error;
        QVERIFY(larp::write(f.larp.root, slot(u"slot_1"_s, "a"), 1));
        QVERIFY(SaveStore::write(f.victory.root, *f.victory.format, slot(u"slot_1"_s, "b"), &error));
        QVERIFY(SaveStore::write(f.victory.root, *f.victory.format, slot(u"slot_9"_s, "only here"), &error));
        const auto plan = SaveSync::plan(kTitle, f.larp, {f.victory}, f.data);
        QCOMPARE(plan.steps.size(), 2);
        QVERIFY(plan.hasConflicts());
        // the slot larp doesn't have is a plain copy beside the conflict
        const auto result = SaveSync::apply(plan, SaveSync::Resolve::Defer, f.data);
        QCOMPARE(result.copied.size(), 1);
        QCOMPARE(result.deferred.size(), 1);
        QVERIFY(larp::read(f.larp.root).contains(u"slot_9"_s));
        QCOMPARE(larp::read(f.larp.root).value(u"slot_1"_s).blobs.value(u"Save Game Data"_s), QByteArray("a"));
    }

    // A slot deleted in the runner after a sync isn't brought back by the unchanged copy elsewhere; a
    // later change there does come over.
    void deletedSlotStaysDeleted()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        QVERIFY(larp::write(f.larp.root, slot(u"slot_1"_s, "a"), 1));
        SaveSync::apply(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data), SaveSync::Resolve::Newest, f.data);
        QVERIFY(QDir(QDir(f.victory.root).filePath(larp::folder(u"slot_1"_s))).removeRecursively());
        QVERIFY(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data).steps.isEmpty());
        QString error;
        QVERIFY(SaveStore::write(f.larp.root, *f.larp.format, slot(u"slot_1"_s, "new"), &error));
        QCOMPARE(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data).steps.size(), 1);
    }

    // Matching copies with no record yet: a sync with nothing to copy still records them, so progress
    // in one runner later comes over without a question.
    void matchingCopiesSetTheBaseline()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        const auto same = slot(u"slot_1"_s, "same");
        QString error;
        QVERIFY(larp::write(f.larp.root, same, 1));
        QVERIFY(SaveStore::write(f.victory.root, *f.victory.format, same, &error));
        const auto plan = SaveSync::plan(kTitle, f.victory, {f.larp}, f.data);
        QVERIFY(plan.steps.isEmpty());
        QVERIFY(SaveSync::apply(plan, SaveSync::Resolve::Newest, f.data).errors.isEmpty());
        QVERIFY(SaveStore::write(f.larp.root, *f.larp.format, slot(u"slot_1"_s, "played"), &error));
        const auto next = SaveSync::plan(kTitle, f.victory, {f.larp}, f.data);
        QCOMPARE(next.steps.size(), 1);
        QCOMPARE(next.steps.front().kind, SaveSync::Step::Kind::Copy);
    }

    // A blob rewritten in place with the same length and the folder's time put back is still a change:
    // every sync hashes the saves themselves, never a folder's time or size.
    void sameSizeRewriteIsAChange()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        QVERIFY(larp::write(f.larp.root, slot(u"slot_1"_s, "aaaa"), 1));
        SaveSync::apply(SaveSync::plan(kTitle, f.victory, {f.larp}, f.data), SaveSync::Resolve::Newest, f.data);
        const QString container = larp::folder(u"slot_1"_s);
        stamp(f.larp.root, container, kBase);
        const auto blob = QDir(f.larp.root).filePath(container + u"/v1/0"_s); // "Save Game Data", first by name
        QVERIFY(put(blob, "bbbb"));
        stamp(f.larp.root, container, kBase);
        const auto plan = SaveSync::plan(kTitle, f.victory, {f.larp}, f.data);
        QCOMPARE(plan.steps.size(), 1);
        SaveSync::apply(plan, SaveSync::Resolve::Newest, f.data);
        QCOMPARE(readSave(f.victory, u"slot_1"_s)->blobs.value(u"Save Game Data"_s), QByteArray("bbbb"));
    }

    // A runner copy the launcher can't read is never replaced, and an unreadable source is skipped.
    void unreadableCopiesAreLeftAlone()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        QVERIFY(larp::write(f.larp.root, slot(u"slot_1"_s, "good"), 1));
        QVERIFY(put(QDir(f.victory.root).filePath(larp::folder(u"slot_1"_s) + u"/v1/manifest"_s), "\xff\xff\xff\xff broken"));
        const auto plan = SaveSync::plan(kTitle, f.victory, {f.larp}, f.data);
        QVERIFY(plan.steps.isEmpty());
        QVERIFY(!plan.warnings.isEmpty());
        SaveSync::apply(plan, SaveSync::Resolve::Newest, f.data);
        QFile manifest(QDir(f.victory.root).filePath(larp::folder(u"slot_1"_s) + u"/v1/manifest"_s));
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        QVERIFY(manifest.readAll().endsWith("broken"));
    }

    // Runners sharing one save folder (protocol Cores in one data root) are one folder; the record
    // lives in the launcher's data, one file per title, and says which package it is.
    void sharedFoldersAndRecord()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const Folders f = folders(temp);
        QString error;
        QVERIFY(SaveStore::write(f.core.root, *f.core.format, slot(u"slot_1"_s, "core"), &error));
        const SaveTransfer::Target twin{u"xsemu-dev"_s, f.core.root, SaveStore::Format::Core};
        const auto plan = SaveSync::plan(kTitle, f.core, {twin, f.larp}, f.data);
        QCOMPARE(plan.sources.size(), 1);
        QVERIFY(plan.steps.isEmpty());
        SaveSync::apply(SaveSync::plan(kTitle, f.larp, {f.core, twin}, f.data), SaveSync::Resolve::Newest, f.data);
        QFile record(SaveSync::recordPath(kTitle, f.data));
        QVERIFY(record.fileName().startsWith(f.data + u"/save-sync/"_s));
        QVERIFY(record.open(QIODevice::ReadOnly));
        const QJsonObject json = QJsonDocument::fromJson(record.readAll()).object();
        QCOMPARE(json.value(u"version"_s).toInt(), 1);
        QCOMPARE(json.value(u"package"_s).toString(), kTitle.package);
        QVERIFY(json.value(u"containers"_s).toObject().contains(u"slot_1"_s));

        // a damaged record makes every copy count as changed, never a silent overwrite
        record.close();
        QVERIFY(put(record.fileName(), "{not json"));
        QVERIFY(SaveStore::write(f.larp.root, *f.larp.format, slot(u"slot_1"_s, "larp changed"), &error));
        const auto damaged = SaveSync::plan(kTitle, f.larp, {f.core}, f.data);
        QVERIFY(damaged.hasConflicts());
        QVERIFY(!damaged.warnings.isEmpty());
    }

    void switchIsOnByDefault()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        AppSettings settings(temp.filePath(u"settings.ini"_s));
        QVERIFY(settings.saveSync());
        settings.setSaveSync(false);
        QVERIFY(!AppSettings(temp.filePath(u"settings.ini"_s)).saveSync());
    }
};

QTEST_GUILESS_MAIN(TestSaveSync)
#include "tst_savesync.moc"
