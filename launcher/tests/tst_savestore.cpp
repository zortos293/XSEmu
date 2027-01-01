#include "SaveStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#endif

using namespace Qt::StringLiterals;
using SaveStore::Format;

namespace {

const auto kPlayer = u"Player"_s;
const auto kVictoryPlayer = u"/Player~333dc56ddffd8ea0"_s;
const auto kCorePlayer = u"/Player/b/"_s;
const auto kMarker = u"~xclsave.current"_s;
const auto kSlot0 = u"~xclsave.0"_s;
const auto kSlot1 = u"~xclsave.1"_s;
const auto kData = u"Save Game Data"_s;
const auto kHeader = u"Save Game Header"_s;

bool put(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly)
        && file.write(bytes) == bytes.size() && file.flush();
}

QByteArray get(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

Saves::Snapshot sample()
{
    return {kPlayer, u"Fictional checkpoint"_s, {},
            {{kData, QByteArray::fromHex("007f80ff")}, {kHeader, QByteArray::fromHex("ff01beefff")}}};
}

QByteArray manifest(std::initializer_list<QByteArray> strings)
{
    QByteArray bytes;
    for (const auto& field : strings) {
        const auto length = qToLittleEndian(quint32(field.size()));
        bytes.append(reinterpret_cast<const char*>(&length), sizeof(length));
        bytes += field;
    }
    return bytes;
}

bool victoryFixture(const QString& path)
{
    const auto snap = sample();
    return put(path + u"/manifest"_s, manifest({"Player", "Fictional checkpoint", "Save Game Header", "Save Game Data"}))
        && put(path + u"/0"_s, snap.blobs.value(kHeader))
        && put(path + u"/1"_s, snap.blobs.value(kData));
}

// CNF's manifest: the container's name and display name, then the count of its blob names, then those names
QByteArray cnfManifest(const QByteArray& name, const QByteArray& display, std::initializer_list<QByteArray> blobs)
{
    QByteArray bytes = manifest({name, display});
    const auto count = qToLittleEndian(quint32(blobs.size()));
    bytes.append(reinterpret_cast<const char*>(&count), sizeof(count));
    for (const auto& blob : blobs)
        bytes += manifest({blob});
    return bytes;
}

}

class TestSaveStore : public QObject {
    Q_OBJECT
private slots:
    void roundTripBothWays();
    void corePointerSelectsExactly();
    void corePercentAndWindowsNames();
    void coreMarkerFailureRestoresInactiveSnapshot();
    void victoryOrderRecoveryAndWrite();
    void victoryHashesExactEncodedNames();
    void victoryCorruptManifest_data();
    void victoryCorruptManifest();
    void victoryLegacyIsReadOnly();
    void cnfReadsAndWritesItsOwnLayout();
    void cnfRefusesOtherManifests();
    void aliasesAreOccupied();
    void linksAreNotFollowed();
    void stagingFailureKeepsCommit_data();
    void stagingFailureKeepsCommit();
};

// CNF names a container's folder after the FNV-1a-64 hash of its name (or up to 15 above it while that is taken), keeps
// numbered versions v<N> in it, and counts the blob names in each version's manifest; a deleted container is renamed
// to <folder>.deleted and a version being written is v<N>.tmp.
void TestSaveStore::cnfReadsAndWritesItsOwnLayout()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto provider = root.path() + u"/scid-00000000-0000-0000-0000-00001a2b3c4d"_s;
    const auto original = sample();
    const auto folder = provider + u"/333dc56ddffd8ea0"_s;
    QVERIFY(put(folder + u"/v3/manifest"_s, cnfManifest("Player", "Fictional checkpoint", {"Save Game Header", "Save Game Data"})));
    QVERIFY(put(folder + u"/v3/0"_s, original.blobs.value(kHeader)));
    QVERIFY(put(folder + u"/v3/1"_s, original.blobs.value(kData)));
    QVERIFY(put(folder + u"/v4.tmp/manifest"_s, "half written"));
    QVERIFY(put(provider + u"/333dc56ddffd8ea1.deleted/v1/manifest"_s, cnfManifest("Player", "gone", {})));

    QString error;
    const auto entries = SaveStore::list(provider, Format::Cnf, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().name, kPlayer);
    QCOMPARE(entries.first().display, u"Fictional checkpoint"_s);
    QCOMPARE(entries.first().bytes, 9);
    QVERIFY(SaveStore::exists(provider, Format::Cnf, kPlayer));
    const auto read = SaveStore::read(provider, Format::Cnf, kPlayer, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs, original.blobs);

    // a new version goes in beside the old one, in cnf.exe's own form, and is the one read
    auto next = original;
    next.display = u"Later checkpoint"_s;
    next.blobs[kData] = QByteArray::fromHex("0102030405");
    QVERIFY2(SaveStore::write(provider, Format::Cnf, next, &error), qPrintable(error));
    QCOMPARE(get(folder + u"/v4/manifest"_s), cnfManifest("Player", "Later checkpoint", {"Save Game Data", "Save Game Header"}));
    QCOMPARE(get(folder + u"/v4/0"_s), next.blobs.value(kData));
    QCOMPARE(get(folder + u"/v4/1"_s), next.blobs.value(kHeader));
    QCOMPARE(QDir(folder + u"/v4"_s).entryList(QDir::Files).size(), 3);
    QVERIFY(QFileInfo::exists(folder + u"/v3/manifest"_s));
    const auto after = SaveStore::read(provider, Format::Cnf, kPlayer, &error);
    QVERIFY2(after, qPrintable(error));
    QCOMPARE(after->display, next.display);
    QCOMPARE(after->blobs, next.blobs);

    // into an empty provider: the hash's folder, version 1; and from there into the VIctory layout and back
    const auto fresh = root.path() + u"/fresh"_s;
    QVERIFY2(SaveStore::write(fresh, Format::Cnf, original, &error), qPrintable(error));
    QCOMPARE(QDir(fresh).entryList(QDir::Dirs | QDir::NoDotAndDotDot), QStringList{u"333dc56ddffd8ea0"_s});
    QCOMPARE(get(fresh + u"/333dc56ddffd8ea0/v1/manifest"_s), cnfManifest("Player", "Fictional checkpoint", {"Save Game Data", "Save Game Header"}));
    const auto victory = root.path() + u"/victory"_s;
    QVERIFY2(SaveStore::write(victory, Format::Victory, *SaveStore::read(fresh, Format::Cnf, kPlayer, &error), &error), qPrintable(error));
    const auto back = SaveStore::read(victory, Format::Victory, kPlayer, &error);
    QVERIFY2(back, qPrintable(error));
    QCOMPARE(back->blobs, original.blobs);

    // a container cnf.exe put one above its hash, as when the hash's folder was taken, is found by its manifest
    const auto moved = root.path() + u"/moved"_s;
    QVERIFY(put(moved + u"/333dc56ddffd8ea1/v1/manifest"_s, cnfManifest("Player", "Fictional checkpoint", {"Save Game Data"})));
    QVERIFY(put(moved + u"/333dc56ddffd8ea1/v1/0"_s, original.blobs.value(kData)));
    const auto found = SaveStore::read(moved, Format::Cnf, kPlayer, &error);
    QVERIFY2(found, qPrintable(error));
    QCOMPARE(found->blobs.value(kData), original.blobs.value(kData));
}

void TestSaveStore::cnfRefusesOtherManifests()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto sampleSave = sample();
    QString error;
    // a VIctory manifest (no count), a count past the names, bytes after them, and a file it does not name
    const QList<QByteArray> manifests{manifest({"Player", "Fictional checkpoint", "Save Game Header"}),
                                      cnfManifest("Player", "Fictional checkpoint", {"Save Game Header"}).replace(8 + 6 + 20, 1, "\x02"),
                                      cnfManifest("Player", "Fictional checkpoint", {"Save Game Header"}) + "x"};
    int index = 0;
    for (const QByteArray& bytes : manifests) {
        const auto provider = root.path() + u"/case"_s + QString::number(index++);
        QVERIFY(put(provider + u"/333dc56ddffd8ea0/v1/manifest"_s, bytes));
        QVERIFY(put(provider + u"/333dc56ddffd8ea0/v1/0"_s, sampleSave.blobs.value(kHeader)));
        QVERIFY2(!SaveStore::read(provider, Format::Cnf, kPlayer, &error), qPrintable(provider));
        // one it cannot read still holds the folder: nothing is written over it
        QVERIFY(SaveStore::exists(provider, Format::Cnf, kPlayer));
        QVERIFY(!SaveStore::write(provider, Format::Cnf, sampleSave, &error));
        QCOMPARE(get(provider + u"/333dc56ddffd8ea0/v1/manifest"_s), bytes);
    }
    const auto extra = root.path() + u"/extra"_s;
    QVERIFY(put(extra + u"/333dc56ddffd8ea0/v1/manifest"_s, cnfManifest("Player", "Fictional checkpoint", {"Save Game Header"})));
    QVERIFY(put(extra + u"/333dc56ddffd8ea0/v1/0"_s, sampleSave.blobs.value(kHeader)));
    QVERIFY(put(extra + u"/333dc56ddffd8ea0/v1/1"_s, sampleSave.blobs.value(kData)));
    QVERIFY(!SaveStore::read(extra, Format::Cnf, kPlayer, &error));
    // a folder of another hash is not this container's
    const auto other = root.path() + u"/other"_s;
    QVERIFY(put(other + u"/0000000000000001/v1/manifest"_s, cnfManifest("Player", "Fictional checkpoint", {})));
    QVERIFY(!SaveStore::exists(other, Format::Cnf, kPlayer));
}

void TestSaveStore::roundTripBothWays()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto src = root.path() + u"/first/core"_s;
    const auto mid = root.path() + u"/victory"_s;
    const auto dst = root.path() + u"/second/core"_s;
    const auto original = sample();
    QString error;
    QVERIFY(!SaveStore::exists(src, Format::Core, kPlayer));
    QVERIFY(!SaveStore::read(src, Format::Core, kPlayer, &error));
    QVERIFY(error.contains(u"not found"_s, Qt::CaseInsensitive));
    QVERIFY2(SaveStore::write(src, Format::Core, original, &error), qPrintable(error));
    const auto initial = SaveStore::read(src, Format::Core, kPlayer, &error);
    QVERIFY2(initial, qPrintable(error));
    QCOMPARE(initial->blobs, original.blobs);
    QVERIFY2(SaveStore::write(mid, Format::Victory, *initial, &error), qPrintable(error));
    QCOMPARE(get(mid + kVictoryPlayer + u"/v1/0"_s), original.blobs.value(kData));
    QCOMPARE(get(mid + kVictoryPlayer + u"/v1/1"_s), original.blobs.value(kHeader));
    const auto cross = SaveStore::read(mid, Format::Victory, kPlayer, &error);
    QVERIFY2(cross, qPrintable(error));
    QCOMPARE(cross->blobs, original.blobs);
    QVERIFY2(SaveStore::write(dst, Format::Core, *cross, &error), qPrintable(error));
    const auto back = SaveStore::read(dst, Format::Core, kPlayer, &error);
    QVERIFY2(back, qPrintable(error));
    QCOMPARE(back->blobs, original.blobs);
    QCOMPARE(back->display, original.display);
    QVERIFY(back->modified.isValid());
    const auto entries = SaveStore::list(dst, Format::Core, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().name, kPlayer);
    QCOMPARE(entries.first().bytes, 9);
}

void TestSaveStore::corePointerSelectsExactly()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto storage = root.path() + kCorePlayer;
    QVERIFY(put(storage + kData, "legacy"));
    QVERIFY(put(root.path() + u"/Player/display"_s, "Old display"));
    QString error;
    auto read = SaveStore::read(root.path(), Format::Core, kPlayer, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->display, u"Old display"_s);
    QCOMPARE(read->blobs.value(kData), "legacy");

    QVERIFY(put(storage + kSlot0 + u"/b/"_s + kData, "zero"));
    QVERIFY(put(storage + kSlot1 + u"/b/"_s + kData, "one"));
    QVERIFY(put(storage + kMarker, "~xclsave.0"));
    read = SaveStore::read(root.path(), Format::Core, kPlayer, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs.value(kData), "zero");
    QVERIFY(put(storage + kMarker, "~xclsave.0\n"));
    QVERIFY(!SaveStore::read(root.path(), Format::Core, kPlayer, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(SaveStore::exists(root.path(), Format::Core, kPlayer));
    QVERIFY(!SaveStore::write(root.path(), Format::Core, sample(), &error));
    QCOMPARE(get(storage + kMarker), "~xclsave.0\n");
    QVERIFY(put(storage + kMarker, "~xclsave.1"));
    QVERIFY(QDir(storage + kSlot1).removeRecursively());
    QVERIFY(!SaveStore::read(root.path(), Format::Core, kPlayer, &error));
    QVERIFY(!SaveStore::write(root.path(), Format::Core, sample(), &error));
    QCOMPARE(get(storage + kSlot0 + u"/b/"_s + kData), "zero");
    QVERIFY(put(storage + kMarker, "~xclsave.0"));
    QVERIFY2(SaveStore::write(root.path(), Format::Core, sample(), &error), qPrintable(error));
    QCOMPARE(get(storage + kMarker), "~xclsave.1");
    QCOMPARE(get(storage + kSlot0 + u"/b/"_s + kData), "zero");
    auto next = sample();
    next.blobs[kData] = "third commit";
    QVERIFY2(SaveStore::write(root.path(), Format::Core, next, &error), qPrintable(error));
    QCOMPARE(get(storage + kMarker), "~xclsave.0");
    QCOMPARE(get(storage + kSlot0 + u"/b/"_s + kData), "third commit");
}

void TestSaveStore::corePercentAndWindowsNames()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto maxName = QString(255, u'z');
    const Saves::Snapshot snapshot{u"héllo/slot."_s, u"\uFEFFUTF-8 ✓"_s, {},
                                   {{u"CON.dat"_s, "device"}, {u"save "_s, "space"},
                                    {u".."_s, "dots"}, {u"data%/é"_s, "percent"}, {maxName, "long"}}};
    QString error;
    QVERIFY2(SaveStore::write(root.path(), Format::Core, snapshot, &error), qPrintable(error));
    const auto blobs = root.path() + u"/h%C3%A9llo%2Fslot%2E/b/~xclsave.0/b/"_s;
    QCOMPARE(get(blobs + u"%43ON.dat"_s), "device");
    QCOMPARE(get(blobs + u"save%20"_s), "space");
    QCOMPARE(get(blobs + u"%2E%2E"_s), "dots");
    QCOMPARE(get(blobs + u"data%25%2F%C3%A9"_s), "percent");
    QCOMPARE(get(blobs + maxName), "long");
    const auto read = SaveStore::read(root.path(), Format::Core, snapshot.name, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs, snapshot.blobs);
    QCOMPARE(read->display, snapshot.display);
}

void TestSaveStore::coreMarkerFailureRestoresInactiveSnapshot()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto storage = root.path() + kCorePlayer;
    QVERIFY(put(storage + kSlot0 + u"/b/"_s + kData, "active"));
    QVERIFY(put(storage + kSlot1 + u"/b/"_s + kData, "previous"));
    const auto marker = storage + kMarker;
    QVERIFY(put(marker, "~xclsave.0"));
    const auto permissions = QFile::permissions(marker);
    QVERIFY(QFile::setPermissions(marker, QFileDevice::ReadOwner | QFileDevice::ReadUser));
    if (QFileInfo(marker).isWritable()) {
        QVERIFY(QFile::setPermissions(marker, permissions));
        QSKIP("The test process can still write the read-only marker.", 0);
    }
    QString error;
    const bool wrote = SaveStore::write(root.path(), Format::Core, sample(), &error);
    QVERIFY(QFile::setPermissions(marker, permissions));
    QVERIFY(!wrote);
    QVERIFY(error.contains(u"marker"_s));
    QCOMPARE(get(marker), "~xclsave.0");
    QCOMPARE(get(storage + kSlot0 + u"/b/"_s + kData), "active");
    QCOMPARE(get(storage + kSlot1 + u"/b/"_s + kData), "previous");
}

void TestSaveStore::victoryOrderRecoveryAndWrite()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.path() + kVictoryPlayer;
    QVERIFY(victoryFixture(path + u"/v10"_s));
    QVERIFY(victoryFixture(path + u"/v9"_s));
    QVERIFY(put(path + u"/v9/0"_s, "older header"));
    QVERIFY(put(path + u"/v11.new/manifest"_s, "unfinished"));
    QString error;
    auto read = SaveStore::read(root.path(), Format::Victory, kPlayer, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs, sample().blobs);

    QVERIFY(put(path + u"/v11/manifest"_s, manifest({"Player", "Broken", "Missing"})));
    const auto entries = SaveStore::list(root.path(), Format::Victory, &error);
    QCOMPARE(entries.size(), 1);
    QVERIFY(!error.isEmpty());
    read = SaveStore::read(root.path(), Format::Victory, kPlayer, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs, sample().blobs);
    QVERIFY(!SaveStore::write(root.path(), Format::Victory, sample(), &error));
    QVERIFY(!QFileInfo::exists(path + u"/v12"_s));
    QVERIFY(QDir(path + u"/v11"_s).removeRecursively());

    auto replacement = sample();
    replacement.blobs[kHeader] = "replacement";
    QVERIFY2(SaveStore::write(root.path(), Format::Victory, replacement, &error), qPrintable(error));
    QCOMPARE(get(path + u"/v11/1"_s), "replacement");
    QCOMPARE(get(path + u"/v10/0"_s), sample().blobs.value(kHeader));
    QCOMPARE(get(path + u"/v11.new/manifest"_s), "unfinished");
}

void TestSaveStore::victoryHashesExactEncodedNames()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    auto snapshot = sample();
    snapshot.name = u"path_0/slot.1"_s;
    QString error;
    QVERIFY2(SaveStore::write(root.path(), Format::Victory, snapshot, &error), qPrintable(error));
    QCOMPARE(get(root.path() + u"/path_0%2Fslot%2E1~f80e992fd55cf3c3/v1/0"_s), snapshot.blobs.value(kData));
    const auto longPrefix = QString(99, u'a');
    snapshot.name = longPrefix + u"/slot"_s;
    QVERIFY2(SaveStore::write(root.path(), Format::Victory, snapshot, &error), qPrintable(error));
    QCOMPARE(get(root.path() + u'/' + longPrefix + u"%~2a926db8435bba8b/v1/1"_s), snapshot.blobs.value(kHeader));
    const auto read = SaveStore::read(root.path(), Format::Victory, snapshot.name, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs, snapshot.blobs);
    QCOMPARE(SaveStore::list(root.path(), Format::Victory, &error).size(), 2);
}

void TestSaveStore::victoryCorruptManifest_data()
{
    QTest::addColumn<QByteArray>("bytes");
    QTest::newRow("truncated-length") << (manifest({"Player", "Title"}) + QByteArray::fromHex("ffff"));
    QTest::newRow("truncated-field") << QByteArray::fromHex("ffffffff");
    QTest::newRow("wrong-container") << manifest({"Different", "Title", "Data"});
    QTest::newRow("invalid-utf8") << manifest({"Player", QByteArray::fromHex("c080")});
    QTest::newRow("blob-case-alias") << manifest({"Player", "Title", "Data", "data"});
}

void TestSaveStore::victoryCorruptManifest()
{
    QFETCH(QByteArray, bytes);
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.path() + kVictoryPlayer + u"/v1"_s;
    QVERIFY(put(path + u"/manifest"_s, bytes));
    QVERIFY(put(path + u"/0"_s, "opaque"));
    QVERIFY(put(path + u"/1"_s, "opaque"));
    QString error;
    QVERIFY(SaveStore::exists(root.path(), Format::Victory, kPlayer));
    QVERIFY(!SaveStore::read(root.path(), Format::Victory, kPlayer, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!SaveStore::write(root.path(), Format::Victory, sample(), &error));
    QCOMPARE(get(path + u"/manifest"_s), bytes);
    QVERIFY(SaveStore::list(root.path(), Format::Victory, &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

void TestSaveStore::victoryLegacyIsReadOnly()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.path() + u"/Player"_s;
    QVERIFY(put(path + u"/.display"_s, "Legacy display"));
    QVERIFY(put(path + u"/Save%20Game%20Data"_s, "opaque"));
    QString error;
    QVERIFY(SaveStore::exists(root.path(), Format::Victory, kPlayer));
    auto read = SaveStore::read(root.path(), Format::Victory, kPlayer, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs.value(kData), "opaque");
    QCOMPARE(read->display, u"Legacy display"_s);
    QVERIFY(!SaveStore::write(root.path(), Format::Victory, sample(), &error));
    QCOMPARE(get(path + u"/Save%20Game%20Data"_s), "opaque");
    QVERIFY(!QFileInfo::exists(root.path() + kVictoryPlayer));
    QVERIFY(put(path + u"/Save%20Game%20%44ata"_s, "alias"));
    QVERIFY(!SaveStore::read(root.path(), Format::Victory, kPlayer, &error));
    QVERIFY(SaveStore::list(root.path(), Format::Victory, &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

void TestSaveStore::aliasesAreOccupied()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QString error;
    QVERIFY(put(root.path() + u"/player/b/"_s + kData, "lower"));
    QVERIFY(SaveStore::exists(root.path(), Format::Core, kPlayer));
    QVERIFY(!SaveStore::read(root.path(), Format::Core, kPlayer, &error));
    QVERIFY(!SaveStore::write(root.path(), Format::Core, sample(), &error));
    QCOMPARE(get(root.path() + u"/player/b/"_s + kData), "lower");

    auto invalid = sample();
    invalid.blobs[u"save game data"_s] = "alias";
    QVERIFY(!SaveStore::write(root.path() + u"/new"_s, Format::Core, invalid, &error));
    QVERIFY(!QFileInfo::exists(root.path() + u"/new"_s));
    QVERIFY(!SaveStore::write(root.path() + u"/new"_s, Format::Victory, invalid, &error));
    QVERIFY(!QFileInfo::exists(root.path() + u"/new"_s));
}

void TestSaveStore::linksAreNotFollowed()
{
#ifndef Q_OS_UNIX
    QSKIP("This fixture creates POSIX symbolic links.", 0);
#else
    QTemporaryDir root;
    QTemporaryDir external;
    QVERIFY(root.isValid() && external.isValid());
    const auto target = external.path() + u"/data"_s;
    QVERIFY(put(target, "outside"));
    QVERIFY(QFile::link(external.path(), root.path() + u"/linked"_s));
    QString error;
    QVERIFY(!SaveStore::write(root.path() + u"/linked/new"_s, Format::Core, sample(), &error));
    QVERIFY(!QFileInfo::exists(external.path() + u"/new"_s));
    QVERIFY(QDir().mkpath(root.path() + kCorePlayer));
    QVERIFY(QFile::link(target, root.path() + kCorePlayer + kData));
    QVERIFY(SaveStore::exists(root.path(), Format::Core, kPlayer));
    QVERIFY(!SaveStore::read(root.path(), Format::Core, kPlayer, &error));
    QVERIFY(!SaveStore::write(root.path(), Format::Core, sample(), &error));
    const auto version = root.path() + kVictoryPlayer + u"/v1"_s;
    QVERIFY(put(version + u"/manifest"_s, manifest({"Player", "", "Data"})));
    QVERIFY(QFile::link(target, version + u"/0"_s));
    QVERIFY(!SaveStore::read(root.path(), Format::Victory, kPlayer, &error));
    QVERIFY(!SaveStore::write(root.path(), Format::Victory, sample(), &error));
    QCOMPARE(get(target), "outside");
#endif
}

void TestSaveStore::stagingFailureKeepsCommit_data()
{
    QTest::addColumn<bool>("victory");
    QTest::newRow("core") << false;
    QTest::newRow("victory") << true;
}

void TestSaveStore::stagingFailureKeepsCommit()
{
#ifndef Q_OS_LINUX
    QSKIP("This fixture injects an actual file write error with RLIMIT_FSIZE.", 0);
#else
    QFETCH(bool, victory);
    const auto format = victory ? Format::Victory : Format::Core;
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QString error;
    const auto original = sample();
    QVERIFY2(SaveStore::write(root.path(), format, original, &error), qPrintable(error));
    auto replacement = original;
    replacement.blobs[kHeader] = QByteArray(8192, 'x');

    rlimit limits;
    QVERIFY(getrlimit(RLIMIT_FSIZE, &limits) == 0);
    const auto oldSignal = std::signal(SIGXFSZ, SIG_IGN);
    const rlimit restricted{1024, limits.rlim_max};
    const bool installed = setrlimit(RLIMIT_FSIZE, &restricted) == 0;
    const bool published = installed && SaveStore::write(root.path(), format, replacement, &error);
    const bool restored = !installed || setrlimit(RLIMIT_FSIZE, &limits) == 0;
    std::signal(SIGXFSZ, oldSignal);
    QVERIFY(installed && restored);
    QVERIFY(!published);
    QVERIFY(!error.isEmpty());
    const auto read = SaveStore::read(root.path(), format, kPlayer, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->blobs, original.blobs);
    if (victory)
        QVERIFY(!QFileInfo::exists(root.path() + kVictoryPlayer + u"/v2"_s));
    else {
        QCOMPARE(get(root.path() + kCorePlayer + kMarker), "~xclsave.0");
        QVERIFY(!QFileInfo::exists(root.path() + kCorePlayer + kSlot1));
    }
#endif
}

QTEST_GUILESS_MAIN(TestSaveStore)
#include "tst_savestore.moc"
