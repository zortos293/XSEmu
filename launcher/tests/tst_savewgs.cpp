#include "SaveStore.h"
#include "SaveWgs.h"
#include "SaveImport.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QtEndian>

#include <utility>

using namespace Qt::StringLiterals;

namespace {

constexpr quint64 kFooter = 0x10000000ULL;
constexpr quint64 kEpochOffset100ns = 116444736000000000ULL;
const auto kModified = QDateTime::fromMSecsSinceEpoch(1795898716000LL, QTimeZone::utc());

QByteArray le32(quint32 value)
{
    QByteArray bytes(4, '\0');
    qToLittleEndian(value, bytes.data());
    return bytes;
}

QByteArray le64(quint64 value)
{
    QByteArray bytes(8, '\0');
    qToLittleEndian(value, bytes.data());
    return bytes;
}

QByteArray text(const QString& value)
{
    QByteArray bytes = le32(quint32(value.size()));
    for (QChar unit : value) {
        bytes.append(char(unit.unicode() & 0xFF));
        bytes.append(char((unit.unicode() >> 8) & 0xFF));
    }
    return bytes;
}

QByteArray fixedText(const QString& value)
{
    QByteArray bytes(128, '\0');
    for (qsizetype i = 0; i < value.size() && i < 64; ++i) {
        bytes[i * 2] = char(value.at(i).unicode() & 0xFF);
        bytes[i * 2 + 1] = char((value.at(i).unicode() >> 8) & 0xFF);
    }
    return bytes;
}

QByteArray guid(std::initializer_list<quint8> bytes)
{
    return QByteArray(reinterpret_cast<const char*>(bytes.begin()), qsizetype(bytes.size()));
}

QByteArray stamp(const QDateTime& time)
{
    return le64(quint64(time.toMSecsSinceEpoch()) * 10000 + kEpochOffset100ns);
}

struct Entry {
    Entry() = default;
    Entry(QString first_, QString second_, QString tag_, quint8 number_, quint32 state_,
          QByteArray folder_, QDateTime modified_, quint64 size_)
        : first(std::move(first_))
        , second(std::move(second_))
        , tag(std::move(tag_))
        , number(number_)
        , state(state_)
        , folder(std::move(folder_))
        , modified(std::move(modified_))
        , size(size_)
    {
    }

    QString first;
    QString second;
    QString tag = u"\"0x8DF26F0B0826728\""_s;
    quint8 number = 1;
    quint32 state = 1;
    QByteArray folder;
    QDateTime modified = kModified;
    quint64 size = 0;
    bool zeroTime = false;
};

struct Blob {
    QString name;
    QByteArray cloud;
    QByteArray local;
};

const QByteArray kFolderA = guid({0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
                                  0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF});
const QByteArray kFolderB = guid({0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                  0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00});
const QByteArray kBlobA = guid({0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04,
                                0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88});
const QByteArray kBlobB = guid({0xCA, 0xFE, 0xBA, 0xBE, 0x05, 0x06, 0x07, 0x08,
                                0x99, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22});
const QByteArray kBlobC = guid({0x0F, 0x1E, 0x2D, 0x3C, 0x4B, 0x5A, 0x69, 0x78,
                                0x87, 0x96, 0xA5, 0xB4, 0xC3, 0xD2, 0xE1, 0xF0});

const auto kFolderACompact = u"67452301AB89EFCD0123456789ABCDEF"_s;
const auto kFolderABraced = u"{67452301-AB89-EFCD-0123-456789ABCDEF}"_s;
const auto kFolderBCompact = u"443322116655887799AABBCCDDEEFF00"_s;
const auto kFolderBBraced = u"{44332211-6655-8877-99AA-BBCCDDEEFF00}"_s;
const auto kBlobACompact = u"EFBEADDE020104031122334455667788"_s;
const auto kBlobABraced = u"{EFBEADDE-0201-0403-1122-334455667788}"_s;
const auto kBlobBCompact = u"BEBAFECA060508079988776655443322"_s;
const auto kBlobBBraced = u"{BEBAFECA-0605-0807-9988-776655443322}"_s;
const auto kBlobCCompact = u"3C2D1E0F5A4B78698796A5B4C3D2E1F0"_s;

QByteArray header(quint32 version, quint32 count, const QString& process = u"process"_s,
                  const QString& aumid = u"Package_123!App"_s)
{
    QByteArray bytes;
    bytes += le32(version);
    bytes += le32(count);
    bytes += text(process);
    bytes += text(aumid);
    bytes += stamp(kModified);
    bytes += le32(2);
    bytes += text(u"00000000-0000-0000-0000-000000000001"_s);
    bytes += le64(kFooter);
    return bytes;
}

QByteArray entryBytes(const Entry& entry)
{
    QByteArray bytes;
    bytes += text(entry.first);
    bytes += text(entry.second);
    bytes += text(entry.tag);
    bytes += char(entry.number);
    bytes += le32(entry.state);
    bytes += entry.folder;
    bytes += entry.zeroTime ? le64(0) : stamp(entry.modified);
    bytes += le32(1);
    bytes += le32(0);
    bytes += le64(entry.size);
    return bytes;
}

QByteArray indexBytes(const QList<Entry>& entries, quint32 count = 0, quint32 version = 14)
{
    QByteArray bytes = header(version, count == 0 ? quint32(entries.size()) : count);
    for (const auto& entry : entries)
        bytes += entryBytes(entry);
    return bytes;
}

QByteArray containerBytes(const QList<Blob>& blobs, quint32 version = 4, quint32 count = 0)
{
    QByteArray bytes = le32(version);
    bytes += le32(count == 0 ? quint32(blobs.size()) : count);
    for (const auto& blob : blobs) {
        bytes += fixedText(blob.name);
        bytes += blob.cloud;
        bytes += blob.local;
    }
    return bytes;
}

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

QMap<QString, QByteArray> tree(const QString& root)
{
    QMap<QString, QByteArray> files;
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        files.insert(QDir(root).relativeFilePath(it.filePath()), get(it.filePath()));
    }
    return files;
}

bool writeContainer(const QString& root, const QString& folder, quint8 number, const QByteArray& table,
                    const QList<QPair<QString, QByteArray>>& files)
{
    if (!put(QDir(root).filePath(folder + u"/container."_s + QString::number(number)), table))
        return false;
    for (const auto& file : files) {
        if (!put(QDir(root).filePath(folder + u'/' + file.first), file.second))
            return false;
    }
    return true;
}

}

class TestSaveWgs : public QObject {
    Q_OBJECT
private slots:
    void readsDocumentedLayout();
    void writesDecodedSnapshotToCore();
    void readsBracedGuidNames();
    void preservesLogicalNames();
    void emptyIndexAndEmptyContainer();
    void skipsDeletedAndRemote_data();
    void skipsDeletedAndRemote();
    void malformedIndex_data();
    void malformedIndex();
    void malformedContainer_data();
    void malformedContainer();
    void aliasesAreSkipped();
    void invalidRoot();
    void linksAreNotFollowed();
    void truncationNeverCrashes();
};

void TestSaveWgs::readsDocumentedLayout()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto data = QByteArray::fromHex("007f80ff");
    const auto meta = QByteArray::fromHex("ff01beefff");
    const auto slot = QByteArray::fromHex("00");

    const QList<Entry> entries{
        {u"SystemSave"_s, QString(), u"\"0x8DF26F0B0826728\""_s, 2, 1, kFolderA, kModified, 9},
        {u"save.001"_s, u"Slot One"_s, QString(), 1, 5, kFolderB, kModified.addSecs(60), 1},
    };
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes(entries)));
    QVERIFY(writeContainer(root.path(), kFolderACompact, 2,
                           containerBytes({{u"data"_s, kBlobA, kBlobA},
                                           {u"meta"_s, QByteArray(16, '\0'), kBlobB}}),
                           {{kBlobACompact, data}, {kBlobBCompact, meta}}));
    QVERIFY(writeContainer(root.path(), kFolderBCompact, 1,
                           containerBytes({{u"slot"_s, kBlobC, kBlobC}}),
                           {{kBlobCCompact, slot}}));

    const auto before = tree(root.path());
    QString error = u"old"_s;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(snapshots->size(), 2);
    QCOMPARE(tree(root.path()), before);

    const auto& first = snapshots->at(0);
    QCOMPARE(first.name, u"SystemSave"_s);
    QCOMPARE(first.display, u"SystemSave"_s);
    QCOMPARE(first.modified, kModified);
    QCOMPARE(first.modified.timeZone(), QTimeZone::utc());
    QCOMPARE(first.blobs.size(), 2);
    QCOMPARE(first.blobs.value(u"data"_s), data);
    QCOMPARE(first.blobs.value(u"meta"_s), meta);

    const auto& second = snapshots->at(1);
    QCOMPARE(second.name, u"save.001"_s);
    QCOMPARE(second.display, u"Slot One"_s);
    QCOMPARE(second.modified, kModified.addSecs(60));
    QCOMPARE(second.blobs.value(u"slot"_s), slot);

    QVERIFY(SaveWgs::read(root.path(), nullptr));
}

void TestSaveWgs::writesDecodedSnapshotToCore()
{
    QTemporaryDir wgs;
    QVERIFY(wgs.isValid());
    const auto data = QByteArray::fromHex("007f80ff");
    const auto meta = QByteArray::fromHex("ff01beefff");
    const QList<Entry> entries{
        {u"Slot 1"_s, u"Fictional checkpoint"_s, QString(), 3, 1, kFolderA, kModified, 9},
    };
    QVERIFY(put(wgs.filePath(u"containers.index"_s), indexBytes(entries)));
    QVERIFY(writeContainer(wgs.path(), kFolderACompact, 3,
                           containerBytes({{u"data/0"_s, kBlobA, kBlobA},
                                           {u"meta"_s, QByteArray(16, '\0'), kBlobB}}),
                           {{kBlobACompact, data}, {kBlobBCompact, meta}}));

    QString error;
    const auto snapshots = SaveImport::read(wgs.path(), {}, &error);
    QVERIFY2(snapshots, qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(snapshots->snapshots.size(), 1);
    const auto& snapshot = snapshots->snapshots.first();
    QCOMPARE(snapshot.name, u"Slot 1"_s);
    QCOMPARE(snapshot.display, u"Fictional checkpoint"_s);

    QTemporaryDir core;
    QVERIFY(core.isValid());
    QVERIFY2(SaveStore::write(core.path(), SaveStore::Format::Core, snapshot, &error),
             qPrintable(error));

    const auto container = core.path() + u"/Slot 1"_s;
    QCOMPARE(get(container + u"/b/~xclsave.current"_s), QByteArrayLiteral("~xclsave.0"));
    QCOMPARE(get(container + u"/b/~xclsave.0/display"_s), QByteArrayLiteral("Fictional checkpoint"));
    QCOMPARE(get(container + u"/b/~xclsave.0/b/data%2F0"_s), data);
    QCOMPARE(get(container + u"/b/~xclsave.0/b/meta"_s), meta);
    QVERIFY(!QFileInfo::exists(container + u"/b/~xclsave.1"_s));
    QVERIFY(!QFileInfo::exists(container + u"/b/~xclsave.0/b/data/0"_s));

    const auto roundTrip = SaveStore::read(core.path(), SaveStore::Format::Core, u"Slot 1"_s, &error);
    QVERIFY2(roundTrip, qPrintable(error));
    QCOMPARE(roundTrip->name, snapshot.name);
    QCOMPARE(roundTrip->display, snapshot.display);
    QCOMPARE(roundTrip->blobs, snapshot.blobs);
}

void TestSaveWgs::readsBracedGuidNames()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto bytes = QByteArray::fromHex("10203040");
    const QList<Entry> entries{
        {u"Console"_s, QString(), QString(), 7, 1, kFolderA, kModified, 4},
    };
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes(entries)));
    QVERIFY(put(root.filePath(kFolderABraced + u"/container.7"_s),
                containerBytes({{u"blob"_s, QByteArray(16, '\0'), kBlobA}})));
    QVERIFY(put(root.filePath(kFolderABraced + u'/' + kBlobABraced), bytes));

    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(snapshots->size(), 1);
    QCOMPARE(snapshots->first().name, u"Console"_s);
    QCOMPARE(snapshots->first().blobs.value(u"blob"_s), bytes);
}

void TestSaveWgs::preservesLogicalNames()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto bytes = QByteArray::fromHex("c3a9");
    const QList<Entry> entries{
        {u"Café ☃😀"_s, QString(), QString(), 1, 1, kFolderA, kModified, 2},
    };
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes(entries)));
    QVERIFY(writeContainer(root.path(), kFolderACompact, 1,
                           containerBytes({{u"données/雪 ☃😀.bin"_s, kBlobA, kBlobA}}),
                           {{kBlobACompact, bytes}}));

    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(snapshots->size(), 1);
    QCOMPARE(snapshots->first().name, u"Café ☃😀"_s);
    QCOMPARE(snapshots->first().display, u"Café ☃😀"_s);
    QCOMPARE(snapshots->first().blobs.size(), 1);
    QCOMPARE(snapshots->first().blobs.value(u"données/雪 ☃😀.bin"_s), bytes);
}

void TestSaveWgs::emptyIndexAndEmptyContainer()
{
    QTemporaryDir empty;
    QVERIFY(empty.isValid());
    QVERIFY(put(empty.filePath(u"containers.index"_s), indexBytes({})));
    QString error = u"old"_s;
    const auto none = SaveWgs::read(empty.path(), &error);
    QVERIFY(none);
    QVERIFY(none->isEmpty());
    QVERIFY2(error.isEmpty(), qPrintable(error));

    QTemporaryDir root;
    QVERIFY(root.isValid());
    Entry emptyEntry{u"Empty"_s, QString(), QString(), 1, 5, kFolderA, QDateTime(), 0};
    emptyEntry.zeroTime = true;
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes({emptyEntry})));
    QVERIFY(put(root.filePath(kFolderACompact + u"/container.1"_s), containerBytes({})));

    const auto one = SaveWgs::read(root.path(), &error);
    QVERIFY2(one, qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(one->size(), 1);
    QCOMPARE(one->first().name, u"Empty"_s);
    QCOMPARE(one->first().display, u"Empty"_s);
    QVERIFY(!one->first().modified.isValid());
    QVERIFY(one->first().blobs.isEmpty());
}

void TestSaveWgs::skipsDeletedAndRemote_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("deleted") << u"deleted"_s;
    QTest::newRow("missing folder") << u"missing"_s;
    QTest::newRow("missing local blob") << u"missing blob"_s;
    QTest::newRow("zero local blob") << u"zero local"_s;
}

void TestSaveWgs::skipsDeletedAndRemote()
{
    QFETCH(QString, kind);
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto good = QByteArray::fromHex("01");
    const auto cloud = QByteArray::fromHex("02");

    QList<Entry> entries{
        {u"Good"_s, QString(), QString(), 1, 1, kFolderA, kModified, 1},
    };
    QVERIFY(writeContainer(root.path(), kFolderACompact, 1,
                           containerBytes({{u"data"_s, kBlobA, kBlobA}}), {{kBlobACompact, good}}));

    if (kind == u"deleted") {
        entries.append({u"Old"_s, QString(), QString(), 1, 3, kFolderB, kModified, 1});
        QVERIFY(writeContainer(root.path(), kFolderBCompact, 1,
                               containerBytes({{u"data"_s, kBlobB, kBlobB}}),
                               {{kBlobBCompact, cloud}}));
    } else if (kind == u"missing") {
        entries.append({u"CloudOnly"_s, QString(), QString(), 1, 1, kFolderB, kModified, 1});
    } else if (kind == u"missing blob") {
        entries.append({u"Broken"_s, QString(), QString(), 2, 1, kFolderB, kModified, 1});
        QVERIFY(put(root.filePath(kFolderBCompact + u"/container.2"_s),
                    containerBytes({{u"data"_s, kBlobC, kBlobC}})));
    } else if (kind == u"zero local") {
        entries.append({u"Remote"_s, QString(), QString(), 2, 1, kFolderB, kModified, 1});
        QVERIFY(put(root.filePath(kFolderBCompact + u"/container.2"_s),
                    containerBytes({{u"data"_s, kBlobC, QByteArray(16, '\0')}})));
        QVERIFY(put(root.filePath(kFolderBCompact + u'/' + kBlobCCompact), cloud));
    }

    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes(entries)));
    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QCOMPARE(snapshots->size(), 1);
    QCOMPARE(snapshots->first().name, u"Good"_s);
    QCOMPARE(snapshots->first().blobs.value(u"data"_s), good);
    if (kind == u"deleted") {
        QVERIFY(error.isEmpty());
        const auto complete = SaveImport::read(root.path(), {}, &error);
        QVERIFY2(complete, qPrintable(error));
        QCOMPARE(complete->snapshots.size(), 1);
    } else {
        QVERIFY2((error.contains(u"Skipped"_s)
                  && error.contains(u"not on this PC"_s, Qt::CaseInsensitive))
                     || error.contains(u"no local copy"_s),
                 qPrintable(error));
        QVERIFY(!SaveImport::read(root.path(), {}, &error));
        QVERIFY(error.contains(u"Skipped"_s));
    }
}

void TestSaveWgs::malformedIndex_data()
{
    const QList<Entry> one{
        {u"One"_s, QString(), QString(), 1, 1, kFolderA, kModified, 1},
    };
    const auto valid = indexBytes(one);
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("needle");

    QTest::newRow("version") << header(13, 0) << u"format 13"_s;
    QTest::newRow("future version") << header(15, 0) << u"format 15"_s;
    QTest::newRow("too many containers") << header(14, 4097) << u"too many"_s;
    QTest::newRow("truncated header") << valid.left(2) << u"truncated"_s;
    QTest::newRow("truncated entry") << valid.left(valid.size() - 3) << u"past the end"_s;
    QTest::newRow("trailing bytes") << valid + QByteArrayLiteral("x") << u"trailing"_s;
    QTest::newRow("missing entry") << header(14, 2) << u"past the end"_s;
    QTest::newRow("long name") << indexBytes({{QString(256, u'a'), QString(), QString(), 1, 1,
                                               kFolderA, kModified, 1}})
                               << u"longer"_s;
    QTest::newRow("long header text") << header(14, 0, QString(1025, u'a')) << u"longer"_s;
    QTest::newRow("oversized declaration")
        << indexBytes({{u"One"_s, QString(), QString(), 1, 1, kFolderA, kModified,
                        256ULL * 1024 * 1024 + 1}})
        << u"more bytes"_s;

    QByteArray badUtf16 = le32(14);
    badUtf16 += le32(0);
    badUtf16 += le32(1);
    badUtf16 += char(0x00);
    badUtf16 += char(0xD8);
    badUtf16 += text(QStringLiteral("Package!App"));
    badUtf16 += stamp(kModified);
    badUtf16 += le32(2);
    badUtf16 += text(QStringLiteral("00000000-0000-0000-0000-000000000001"));
    badUtf16 += le64(kFooter);
    QTest::newRow("invalid utf16") << badUtf16 << u"UTF-16"_s;
}

void TestSaveWgs::malformedIndex()
{
    QFETCH(QByteArray, bytes);
    QFETCH(QString, needle);
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(put(root.filePath(u"containers.index"_s), bytes));
    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY(!snapshots);
    QVERIFY2(error.contains(needle, Qt::CaseInsensitive), qPrintable(error));
}

void TestSaveWgs::malformedContainer_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("version") << u"version"_s;
    QTest::newRow("count") << u"count"_s;
    QTest::newRow("table size") << u"size"_s;
    QTest::newRow("empty name") << u"empty"_s;
    QTest::newRow("duplicate names") << u"names"_s;
    QTest::newRow("duplicate files") << u"files"_s;
    QTest::newRow("padding") << u"padding"_s;
    QTest::newRow("invalid utf16") << u"utf16"_s;
    QTest::newRow("both name forms") << u"ambiguous"_s;
    QTest::newRow("both folder forms") << u"folders"_s;
}

void TestSaveWgs::malformedContainer()
{
    QFETCH(QString, kind);
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto good = QByteArray::fromHex("01");
    const QList<Entry> entries{
        {u"Good"_s, QString(), QString(), 1, 1, kFolderA, kModified, 1},
        {u"Bad"_s, QString(), QString(), 2, 1, kFolderB, kModified, 1},
    };
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes(entries)));
    QVERIFY(writeContainer(root.path(), kFolderACompact, 1,
                           containerBytes({{u"data"_s, kBlobA, kBlobA}}), {{kBlobACompact, good}}));
    QVERIFY(put(root.filePath(kFolderBCompact + u"/container.2"_s),
                containerBytes({{u"data"_s, kBlobB, kBlobB}})));
    QVERIFY(put(root.filePath(kFolderBCompact + u'/' + kBlobBCompact), good));

    QByteArray table;
    if (kind == u"version") {
        table = containerBytes({}, 5, 0);
    } else if (kind == u"count") {
        table = containerBytes({}, 4, 1025);
    } else if (kind == u"size") {
        table = containerBytes({{u"data"_s, kBlobB, kBlobB}}) + QByteArrayLiteral("x");
    } else if (kind == u"empty") {
        table = containerBytes({{QString(), kBlobB, kBlobB}});
    } else if (kind == u"names") {
        table = containerBytes({{u"data"_s, kBlobB, kBlobB}, {u"Data"_s, kBlobC, kBlobC}});
    } else if (kind == u"files") {
        table = containerBytes({{u"one"_s, kBlobB, kBlobB}, {u"two"_s, kBlobC, kBlobB}});
    } else if (kind == u"padding") {
        QByteArray name(128, '\0');
        name[0] = 'x';
        name[4] = 'y';
        table = le32(4) + le32(1) + name + kBlobB + kBlobB;
    } else if (kind == u"utf16") {
        QByteArray name(128, '\0');
        name[0] = char(0x00);
        name[1] = char(0xD8);
        table = le32(4) + le32(1) + name + kBlobB + kBlobB;
    } else if (kind == u"ambiguous") {
        QVERIFY(put(root.filePath(kFolderBCompact + u'/' + kBlobBBraced), good));
        table = containerBytes({{u"data"_s, kBlobB, kBlobB}});
    } else if (kind == u"folders") {
        QVERIFY(QDir().mkpath(root.filePath(kFolderBBraced)));
        table = containerBytes({{u"data"_s, kBlobB, kBlobB}});
    }
    QVERIFY(put(root.filePath(kFolderBCompact + u"/container.2"_s), table));

    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QCOMPARE(snapshots->size(), 1);
    QCOMPARE(snapshots->first().name, u"Good"_s);
    QVERIFY2(error.contains(u"Skipped"_s) && error.contains(u"Bad"_s), qPrintable(error));
}

void TestSaveWgs::aliasesAreSkipped()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto bytesA = QByteArray::fromHex("aa");
    const auto bytesB = QByteArray::fromHex("bb");
    const QList<Entry> entries{
        {u"Same"_s, QString(), QString(), 1, 1, kFolderA, kModified, 1},
        {u"same"_s, QString(), QString(), 1, 1, kFolderB, kModified, 1},
        {u"Other"_s, QString(), QString(), 2, 1, kFolderA, kModified, 1},
    };
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes(entries)));
    QVERIFY(writeContainer(root.path(), kFolderACompact, 1,
                           containerBytes({{u"data"_s, kBlobA, kBlobA}}), {{kBlobACompact, bytesA}}));
    QVERIFY(put(root.filePath(kFolderACompact + u"/container.2"_s),
                containerBytes({{u"other"_s, kBlobB, kBlobB}})));
    QVERIFY(put(root.filePath(kFolderACompact + u'/' + kBlobBCompact), bytesB));
    QVERIFY(writeContainer(root.path(), kFolderBCompact, 1,
                           containerBytes({{u"data"_s, kBlobB, kBlobB}}), {{kBlobBCompact, bytesB}}));

    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QCOMPARE(snapshots->size(), 1);
    QCOMPARE(snapshots->first().name, u"Same"_s);
    QCOMPARE(snapshots->first().blobs.value(u"data"_s), bytesA);
    QVERIFY2(error.contains(u"same name"_s) && error.contains(u"same folder ID"_s),
             qPrintable(error));
}

void TestSaveWgs::invalidRoot()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes({})));
    QString error;

    QVERIFY(!SaveWgs::read(QString(), &error));
    QVERIFY(error.contains(u"Invalid"_s));

    QVERIFY(!SaveWgs::read(root.path() + u"/.."_s, &error));
    QVERIFY2(error.contains(u"parent traversal"_s), qPrintable(error));

    QVERIFY(!SaveWgs::read(root.path() + u"/missing"_s, &error));
    QVERIFY2(error.contains(u"containers.index"_s), qPrintable(error));

    QVERIFY(put(root.filePath(u"file"_s), QByteArrayLiteral("x")));
    QVERIFY(!SaveWgs::read(root.filePath(u"file"_s), &error));
}

void TestSaveWgs::linksAreNotFollowed()
{
#ifndef Q_OS_UNIX
    QSKIP("This fixture creates POSIX symbolic links.", 0);
#else
    QTemporaryDir root;
    QTemporaryDir external;
    QVERIFY(root.isValid() && external.isValid());
    const auto bytes = QByteArray::fromHex("01");
    const QList<Entry> entries{
        {u"Good"_s, QString(), QString(), 1, 1, kFolderA, kModified, 1},
        {u"Linked"_s, QString(), QString(), 2, 1, kFolderB, kModified, 1},
    };
    QVERIFY(put(root.filePath(u"containers.index"_s), indexBytes(entries)));
    QVERIFY(writeContainer(root.path(), kFolderACompact, 1,
                           containerBytes({{u"data"_s, kBlobA, kBlobA}}), {{kBlobACompact, bytes}}));
    QVERIFY(put(external.filePath(u"container.2"_s),
                containerBytes({{u"data"_s, kBlobB, kBlobB}})));
    QVERIFY(put(external.filePath(kBlobBCompact), bytes));
    QVERIFY(QFile::link(external.path(), root.filePath(kFolderBCompact)));

    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QCOMPARE(snapshots->size(), 1);
    QCOMPARE(snapshots->first().name, u"Good"_s);
    QVERIFY2(error.contains(u"Linked"_s) && error.contains(u"link"_s, Qt::CaseInsensitive),
             qPrintable(error));

    QVERIFY(QFile::remove(root.filePath(kFolderBCompact)));
    QVERIFY(put(root.filePath(kFolderBCompact + u"/container.2"_s),
                containerBytes({{u"data"_s, kBlobB, kBlobB}})));
    QVERIFY(QFile::link(external.filePath(kBlobBCompact),
                        root.filePath(kFolderBCompact + u'/' + kBlobBCompact)));
    const auto linkedBlob = SaveWgs::read(root.path(), &error);
    QVERIFY2(linkedBlob, qPrintable(error));
    QCOMPARE(linkedBlob->size(), 1);
    QCOMPARE(linkedBlob->first().name, u"Good"_s);
    QVERIFY(error.contains(u"Linked"_s));

    QTemporaryDir linkedRoot;
    QVERIFY(linkedRoot.isValid());
    QVERIFY(QDir(linkedRoot.path()).mkdir(u"target"_s));
    QVERIFY(put(linkedRoot.filePath(u"target/containers.index"_s), indexBytes({})));
    QVERIFY(QFile::link(linkedRoot.filePath(u"target"_s), linkedRoot.filePath(u"link"_s)));
    QVERIFY(!SaveWgs::read(linkedRoot.filePath(u"link"_s), &error));

    QTemporaryDir indexLink;
    QVERIFY(indexLink.isValid());
    QVERIFY(put(indexLink.filePath(u"real.index"_s), indexBytes({})));
    QVERIFY(QFile::link(indexLink.filePath(u"real.index"_s), indexLink.filePath(u"containers.index"_s)));
    QVERIFY(!SaveWgs::read(indexLink.path(), &error));
#endif
}

void TestSaveWgs::truncationNeverCrashes()
{
    const QList<Entry> entries{
        {u"One"_s, u"First"_s, QString(), 1, 1, kFolderA, kModified, 4},
    };
    const auto index = indexBytes(entries);
    const auto table = containerBytes({{u"data"_s, kBlobA, kBlobA}});
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(put(root.filePath(kFolderACompact + u'/' + kBlobACompact),
                QByteArray::fromHex("01020304")));

    for (qsizetype length = 0; length <= index.size(); ++length) {
        QVERIFY(put(root.filePath(u"containers.index"_s), index.left(length)));
        QString error;
        SaveWgs::read(root.path(), &error);
    }
    QVERIFY(put(root.filePath(u"containers.index"_s), index));
    for (qsizetype length = 0; length <= table.size(); ++length) {
        QVERIFY(put(root.filePath(kFolderACompact + u"/container.1"_s), table.left(length)));
        QString error;
        SaveWgs::read(root.path(), &error);
    }
    QVERIFY(put(root.filePath(kFolderACompact + u"/container.1"_s), table));
    QString error;
    const auto snapshots = SaveWgs::read(root.path(), &error);
    QVERIFY2(snapshots, qPrintable(error));
    QCOMPARE(snapshots->size(), 1);
    QCOMPARE(snapshots->first().blobs.value(u"data"_s), QByteArray::fromHex("01020304"));
}

QTEST_GUILESS_MAIN(TestSaveWgs)
#include "tst_savewgs.moc"
