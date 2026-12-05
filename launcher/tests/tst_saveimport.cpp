#include "SaveArchive.h"
#include "SaveImport.h"
#include "SaveNativeZip.h"
#include "SaveTransfer.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

using namespace Qt::StringLiterals;

namespace {

const auto kPlayer = u"Player"_s;
const auto kDisplay = u"Fictional checkpoint"_s;
const auto kHeader = u"Save Game Header"_s;
const auto kPayload = u"Save Game Data"_s;
const QByteArray kHeaderBytes = QByteArray::fromHex("ff01beefff");
const QByteArray kPayloadBytes = QByteArray::fromHex("007f80ff");

bool put(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly)
        && file.write(bytes) == bytes.size() && file.flush();
}

bool flatCore(const QString& path)
{
    return put(path + u"/display"_s, kDisplay.toUtf8()) && put(path + u"/b/"_s + kHeader, kHeaderBytes)
        && put(path + u"/b/"_s + kPayload, kPayloadBytes);
}

QByteArray blobOnlyCoreZip()
{
    return QByteArray::fromBase64(
        "UEsDBBQAAAAIAAAAIVxAhN6PBwAAAAUAAAAZAAAAUGxheWVyL2IvU2F2ZSBHYW1lIEhlYWRlcvvPuO/9fwBQSwMEFAAAAAgAAAAhXLeH"
        "aGgGAAAABAAAABcAAABQbGF5ZXIvYi9TYXZlIEdhbWUgRGF0YWOob/gPAFBLAwQUAAAACAAAACFcD6KSPgwAAAAKAAAAEgAAAE5vdGVz"
        "L2IvcmVhZG1lLnR4dMvLL1FIVChOLEsFAFBLAQIUAxQAAAAIAAAAIVxAhN6PBwAAAAUAAAAZAAAAAAAAAAAAAACAAQAAAABQbGF5ZXIv"
        "Yi9TYXZlIEdhbWUgSGVhZGVyUEsBAhQDFAAAAAgAAAAhXLeHaGgGAAAABAAAABcAAAAAAAAAAAAAAIABPgAAAFBsYXllci9iL1NhdmUg"
        "R2FtZSBEYXRhUEsBAhQDFAAAAAgAAAAhXA+ikj4MAAAACgAAABIAAAAAAAAAAAAAAIABeQAAAE5vdGVzL2IvcmVhZG1lLnR4dFBLBQYA"
        "AAAAAwADAMwAAAC1AAAAAAA=");
}

QByteArray manifest()
{
    QByteArray out;
    for (const auto& value : {kPlayer, kDisplay, kHeader, kPayload}) {
        const QByteArray field = value.toUtf8();
        const auto length = qToLittleEndian(quint32(field.size()));
        out.append(reinterpret_cast<const char*>(&length), sizeof(length));
        out.append(field);
    }
    return out;
}

QByteArray wrappedVictoryStorage() { return QByteArrayLiteral("<settings><keep>1</keep></settings>"); }

QByteArray wrappedVictoryExport()
{
    return QByteArray::fromBase64(
        "UEsDBBQAAAAIAApshV3LnGMbPAAAAEgAAABnAAAAd3JhcHBlZC9zYXZlcy8wMDA5MDAwMDAwMDAwMDAxLzAwMDAwMDAwLTAw"
        "MDAtMDAwMC0wMDAwLTAwMDAwMDAwMDAwMS9QbGF5ZXJ+MzMzZGM1NmRkZmZkOGVhMC92MS9tYW5pZmVzdGNjYGAIyEmsTC0S"
        "AbLcMpNLMvPzEnMUkjNSk7ML8jPzSgSA4sGJZakK7om5qQoeqYkpqUV8KGIuiSWJAFBLAwQUAAAACAAKbIVdQITejwcAAAAF"
        "AAAAYAAAAHdyYXBwZWQvc2F2ZXMvMDAwOTAwMDAwMDAwMDAwMS8wMDAwMDAwMC0wMDAwLTAwMDAtMDAwMC0wMDAwMDAwMDAw"
        "MDEvUGxheWVyfjMzM2RjNTZkZGZmZDhlYTAvdjEvMPvPuO/9fwBQSwMEFAAAAAgACmyFXbeHaGgGAAAABAAAAGAAAAB3cmFw"
        "cGVkL3NhdmVzLzAwMDkwMDAwMDAwMDAwMDEvMDAwMDAwMDAtMDAwMC0wMDAwLTAwMDAtMDAwMDAwMDAwMDAxL1BsYXllcn4z"
        "MzNkYzU2ZGRmZmQ4ZWEwL3YxLzFjqG/4DwBQSwMEFAAAAAgACmyFXYO+86waAAAAIwAAABwAAAB3cmFwcGVkL3N0b3JhZ2Uv"
        "c2V0dGluZ3MueG1ssylOLSnJzEsvtrPJTk0tsDO00QfTNvpwCQBQSwMEFAAAAAgACmyFXUO/pqMEAAAAAgAAABUAAAB3cmFw"
        "cGVkL2dhbWVpbmZvLmpzb26rrgUAUEsBAhQDFAAAAAgACmyFXcucYxs8AAAASAAAAGcAAAAAAAAAAAAAAIABAAAAAHdyYXBw"
        "ZWQvc2F2ZXMvMDAwOTAwMDAwMDAwMDAwMS8wMDAwMDAwMC0wMDAwLTAwMDAtMDAwMC0wMDAwMDAwMDAwMDEvUGxheWVyfjMz"
        "M2RjNTZkZGZmZDhlYTAvdjEvbWFuaWZlc3RQSwECFAMUAAAACAAKbIVdQITejwcAAAAFAAAAYAAAAAAAAAAAAAAAgAHBAAAA"
        "d3JhcHBlZC9zYXZlcy8wMDA5MDAwMDAwMDAwMDAxLzAwMDAwMDAwLTAwMDAtMDAwMC0wMDAwLTAwMDAwMDAwMDAwMS9QbGF5"
        "ZXJ+MzMzZGM1NmRkZmZkOGVhMC92MS8wUEsBAhQDFAAAAAgACmyFXbeHaGgGAAAABAAAAGAAAAAAAAAAAAAAAIABRgEAAHdy"
        "YXBwZWQvc2F2ZXMvMDAwOTAwMDAwMDAwMDAwMS8wMDAwMDAwMC0wMDAwLTAwMDAtMDAwMC0wMDAwMDAwMDAwMDEvUGxheWVy"
        "fjMzM2RjNTZkZGZmZDhlYTAvdjEvMVBLAQIUAxQAAAAIAApshV2DvvOsGgAAACMAAAAcAAAAAAAAAAAAAACAAcoBAAB3cmFw"
        "cGVkL3N0b3JhZ2Uvc2V0dGluZ3MueG1sUEsBAhQDFAAAAAgACmyFXUO/pqMEAAAAAgAAABUAAAAAAAAAAAAAAIABHgIAAHdy"
        "YXBwZWQvZ2FtZWluZm8uanNvblBLBQYAAAAABQAFAD4CAABVAgAAAAA=");
}

QByteArray deflatedVictoryExport()
{
    return QByteArray::fromBase64(
        "UEsDBBQAAAAIAAAAIVzLnGMbPAAAAEgAAABfAAAAc2F2ZXMvMDAwOTAwMDAwMDAwMDAwMS8wMDAwMDAwMC0wMDAwLTAwMDAtMDAwMC0w"
        "MDAwMDAwMDAwMDEvUGxheWVyfjMzM2RjNTZkZGZmZDhlYTAvdjEvbWFuaWZlc3RjY2BgCMhJrEwtEgGy3DKTSzLz8xJzFJIzUpOzC/Iz"
        "80oEgOLBiWWpCu6JuakKHqmJKalFfChiLokliQBQSwMEFAAAAAgAAAAhXECE3o8HAAAABQAAAFgAAABzYXZlcy8wMDA5MDAwMDAwMDAw"
        "MDAxLzAwMDAwMDAwLTAwMDAtMDAwMC0wMDAwLTAwMDAwMDAwMDAwMS9QbGF5ZXJ+MzMzZGM1NmRkZmZkOGVhMC92MS8w+8+47/1/AFBL"
        "AwQUAAAACAAAACFct4doaAYAAAAEAAAAWAAAAHNhdmVzLzAwMDkwMDAwMDAwMDAwMDEvMDAwMDAwMDAtMDAwMC0wMDAwLTAwMDAtMDAw"
        "MDAwMDAwMDAxL1BsYXllcn4zMzNkYzU2ZGRmZmQ4ZWEwL3YxLzFjqG/4DwBQSwMEFAAAAAgAAAAhXETQIYgOAAAADAAAABQAAABzdG9y"
        "YWdlL3NldHRpbmdzLnhtbLMprswryUgtyUzWtwMAUEsDBBQAAAAIAAAAIVxDv6ajBAAAAAIAAAANAAAAZ2FtZWluZm8uanNvbquuBQBQ"
        "SwECFAMUAAAACAAAACFcy5xjGzwAAABIAAAAXwAAAAAAAAAAAAAAgAEAAAAAc2F2ZXMvMDAwOTAwMDAwMDAwMDAwMS8wMDAwMDAwMC0w"
        "MDAwLTAwMDAtMDAwMC0wMDAwMDAwMDAwMDEvUGxheWVyfjMzM2RjNTZkZGZmZDhlYTAvdjEvbWFuaWZlc3RQSwECFAMUAAAACAAAACFc"
        "QITejwcAAAAFAAAAWAAAAAAAAAAAAAAAgAG5AAAAc2F2ZXMvMDAwOTAwMDAwMDAwMDAwMS8wMDAwMDAwMC0wMDAwLTAwMDAtMDAwMC0w"
        "MDAwMDAwMDAwMDEvUGxheWVyfjMzM2RjNTZkZGZmZDhlYTAvdjEvMFBLAQIUAxQAAAAIAAAAIVy3h2hoBgAAAAQAAABYAAAAAAAAAAAA"
        "AACAATYBAABzYXZlcy8wMDA5MDAwMDAwMDAwMDAxLzAwMDAwMDAwLTAwMDAtMDAwMC0wMDAwLTAwMDAwMDAwMDAwMS9QbGF5ZXJ+MzMz"
        "ZGM1NmRkZmZkOGVhMC92MS8xUEsBAhQDFAAAAAgAAAAhXETQIYgOAAAADAAAABQAAAAAAAAAAAAAAIABsgEAAHN0b3JhZ2Uvc2V0dGlu"
        "Z3MueG1sUEsBAhQDFAAAAAgAAAAhXEO/pqMEAAAAAgAAAA0AAAAAAAAAAAAAAIAB8gEAAGdhbWVpbmZvLmpzb25QSwUGAAAAAAUABQAW"
        "AgAAIQIAAAAA");
}

}

class TestSaveImport : public QObject {
    Q_OBJECT

private slots:
    void importsKnownCoreLayout_data();
    void importsKnownCoreLayout();
    void importsBlobOnlySlotInNativeProvider();
    void preservesPreviousSlotBeforeImport();
    void doesNotFallBackFromInvalidShareMetadata();
    void rejectsAmbiguousAndUnrecognizedFolders();
    void carriesStorageIntoVictoryTarget();
    void carriesWrappedZipStorageIntoVictoryTarget();
    void keepsExistingStorage();
    void replacesEmptyStorage();
};

void TestSaveImport::importsKnownCoreLayout_data()
{
    QTest::addColumn<QString>("format");
    for (const char* source : {"share-zip", "core-current", "core-legacy", "core-legacy-blobs-folder", "core-legacy-blobs-zip",
                               "victory-versioned", "victory-legacy", "victory-deflate-zip"})
        QTest::newRow(source) << QString::fromLatin1(source);
}

void TestSaveImport::importsKnownCoreLayout()
{
    QFETCH(QString, format);
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const QString root = work.filePath(u"source"_s);
    QString input = root;
    QString error;
    QString display = kDisplay;

    if (format == u"share-zip"_s) {
        input = work.filePath(u"share.zip"_s);
        QVERIFY2(SaveArchive::write(input, {u"fixture"_s, {}, {kPlayer, kDisplay, {}, {{kHeader, kHeaderBytes}, {kPayload, kPayloadBytes}}}},
                                    {}, &error), qPrintable(error));
    } else if (format == u"core-current"_s) {
        const QString slot = root + u"/gamesave/00000000-0000-0000-0000-000000000001/Player/b"_s;
        QVERIFY(put(slot + u"/~xclsave.current"_s, "~xclsave.1"));
        QVERIFY(put(slot + u"/~xclsave.0/b/old"_s, "inactive"));
        QVERIFY(flatCore(slot + u"/~xclsave.1"_s));
    } else if (format == u"core-legacy"_s) {
        input = root + u"/Player"_s;
        QVERIFY(flatCore(input));
    } else if (format == u"core-legacy-blobs-folder"_s) {
        QVERIFY(put(root + u"/Player/b/"_s + kHeader, kHeaderBytes));
        QVERIFY(put(root + u"/Player/b/"_s + kPayload, kPayloadBytes));
        QVERIFY(put(root + u"/Notes/b/readme.txt"_s, "not a save"));
        display = kPlayer;
    } else if (format == u"core-legacy-blobs-zip"_s) {
        input = work.filePath(u"core-blobs.zip"_s);
        QVERIFY(put(input, blobOnlyCoreZip()));
        display = kPlayer;
    } else if (format == u"victory-versioned"_s) {
        const QString slot = root + u"/fixture/saves/0000000000000001/00000000-0000-0000-0000-000000000001/Player~333dc56ddffd8ea0/v10"_s;
        QVERIFY(put(slot + u"/manifest"_s, manifest()));
        QVERIFY(put(slot + u"/0"_s, kHeaderBytes));
        QVERIFY(put(slot + u"/1"_s, kPayloadBytes));
    } else if (format == u"victory-legacy"_s) {
        input = root + u"/Player"_s;
        QVERIFY(put(input + u"/.display"_s, kDisplay.toUtf8()));
        QVERIFY(put(input + u"/Save%20Game%20Header"_s, kHeaderBytes));
        QVERIFY(put(input + u"/Save%20Game%20Data"_s, kPayloadBytes));
    } else {
        input = work.filePath(u"runner-export.zip"_s);
        QVERIFY(put(input, deflatedVictoryExport()));
    }

    const auto imported = SaveImport::read(input, {}, &error);
    QVERIFY2(imported, qPrintable(error));
    QCOMPARE(imported->snapshots.size(), 1);
    const SaveTransfer::Target core{u"xsemu"_s, work.filePath(u"target/gamesave/PROVIDER"_s), SaveStore::Format::Core};
    QVERIFY2(SaveTransfer::install(core, imported->snapshots.first(), work.filePath(u"launcher"_s), {}, &error), qPrintable(error));
    const QMap<QString, QByteArray> expected{
        {u"Player/b/~xclsave.current"_s, "~xclsave.0"},
        {u"Player/b/~xclsave.0/display"_s, display.toUtf8()},
        {u"Player/b/~xclsave.0/b/Save Game Header"_s, kHeaderBytes},
        {u"Player/b/~xclsave.0/b/Save Game Data"_s, kPayloadBytes},
    };
    QMap<QString, QByteArray> actual;
    QDirIterator files(core.root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        QFile file(files.next());
        QVERIFY(file.open(QIODevice::ReadOnly));
        actual.insert(QDir(core.root).relativeFilePath(file.fileName()), file.readAll());
    }
    QCOMPARE(actual, expected);
}

void TestSaveImport::importsBlobOnlySlotInNativeProvider()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const auto slot = work.filePath(u"gamesave/00000000-0000-0000-0000-000000000001/Player"_s);
    QVERIFY(put(slot + u"/b/opaque"_s, kPayloadBytes));
    QString error;
    const auto imported = SaveImport::read(work.path(), {}, &error);
    QVERIFY2(imported, qPrintable(error));
    QCOMPARE(imported->snapshots.size(), 1);
    QVERIFY(!imported->storage);
    QCOMPARE(imported->snapshots.first().name, kPlayer);
    QCOMPARE(imported->snapshots.first().blobs.value(u"opaque"_s), kPayloadBytes);
}

void TestSaveImport::preservesPreviousSlotBeforeImport()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const QString archive = work.filePath(u"runner.zip"_s);
    QVERIFY(put(archive, deflatedVictoryExport()));
    const SaveTransfer::Target target{u"xsemu"_s, work.filePath(u"core"_s), SaveStore::Format::Core};
    const QString appData = work.filePath(u"app-data"_s);
    const Saves::Snapshot previous{kPlayer, u"Previous checkpoint"_s, {}, {{kPayload, "previous bytes"}}};
    QString error;
    QVERIFY2(SaveStore::write(target.root, *target.format, previous, &error), qPrintable(error));
    const auto imported = SaveImport::read(archive, {}, &error);
    QVERIFY2(imported, qPrintable(error));
    QCOMPARE(imported->snapshots.size(), 1);
    QVERIFY(imported->storage);
    const auto unwriteableBackupRoot = work.filePath(u"not-a-directory"_s);
    QVERIFY(put(unwriteableBackupRoot, "blocked"));
    QVERIFY(!SaveTransfer::install(target, imported->snapshots.first(), unwriteableBackupRoot, {}, &error));
    QVERIFY2(error.contains(u"backup"_s), qPrintable(error));
    const auto unchanged = SaveStore::read(target.root, *target.format, kPlayer, &error);
    QVERIFY2(unchanged, qPrintable(error));
    QCOMPARE(unchanged->blobs, previous.blobs);
    QVERIFY2(SaveTransfer::install(target, imported->snapshots.first(), appData, {}, &error), qPrintable(error));
    const auto backups = SaveTransfer::backups(target, appData);
    QCOMPARE(backups.size(), 1);
    const auto backup = SaveArchive::read(backups.first().path, {}, &error);
    QVERIFY2(backup, qPrintable(error));
    QCOMPARE(backup->snapshot.blobs, previous.blobs);
    QCOMPARE(backup->snapshot.display, previous.display);
    QVERIFY2(SaveTransfer::restore(target, backups.first(), appData, {}, &error), qPrintable(error));
    const auto restored = SaveStore::read(target.root, *target.format, kPlayer, &error);
    QVERIFY2(restored, qPrintable(error));
    QCOMPARE(restored->blobs, previous.blobs);
}

void TestSaveImport::doesNotFallBackFromInvalidShareMetadata()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const QString path = work.filePath(u"invalid-share.zip"_s);
    auto bytes = deflatedVictoryExport();
    QCOMPARE(bytes.count("gameinfo.json"), 2);
    bytes.replace("gameinfo.json", "manifest.json");
    QVERIFY(put(path, bytes));
    QString error;
    QVERIFY(!SaveImport::read(path, {}, &error));
    QVERIFY2(error.contains(u"Share ZIP"_s), qPrintable(error));
}

void TestSaveImport::rejectsAmbiguousAndUnrecognizedFolders()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    QString error;
    QVERIFY(put(work.filePath(u"unknown/data"_s), "not a known save"));
    QVERIFY(put(work.filePath(u"unknown/Player/b/~xcltmp.discarded"_s), "uncommitted"));
    QVERIFY(put(work.filePath(u"unknown/Notes/b/readme.txt"_s), "not a save"));
    QVERIFY(put(work.filePath(u"unknown/Incomplete/b/Save Game Header"_s), kHeaderBytes));
    QVERIFY(!SaveImport::read(work.filePath(u"unknown"_s), {}, &error));
    QVERIFY2(error.contains(u"No supported save structure"_s), qPrintable(error));
    QVERIFY(flatCore(work.filePath(u"copies/provider-one/Player"_s)));
    QVERIFY(flatCore(work.filePath(u"copies/provider-two/Player"_s)));
    QVERIFY(!SaveImport::read(work.filePath(u"copies"_s), {}, &error));
    QVERIFY2(error.contains(u"multiple providers"_s), qPrintable(error));
}

void TestSaveImport::carriesStorageIntoVictoryTarget()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const QString archive = work.filePath(u"runner-export.zip"_s);
    QVERIFY(put(archive, deflatedVictoryExport()));
    QString error;
    const auto imported = SaveImport::read(archive, {}, &error);
    QVERIFY2(imported, qPrintable(error));
    QCOMPARE(imported->snapshots.size(), 1);
    QVERIFY(imported->storage);
    const SaveTransfer::Target target{u"victory-nvidia"_s,
        work.filePath(u"runner/data/1A2B3C4D/saves/0009000000000001/00000000-0000-0000-0000-00001a2b3c4d"_s),
        SaveStore::Format::Victory};
    QVERIFY2(SaveTransfer::install(target, imported->snapshots.first(), work.filePath(u"launcher"_s), {}, &error),
             qPrintable(error));
    QVERIFY2(SaveTransfer::installStorage(target, imported->storage->filePath(u"storage"_s), &error), qPrintable(error));

    QTemporaryDir scratch;
    QVERIFY(scratch.isValid());
    QVERIFY2(SaveNativeZip::extract(archive, scratch.path(), {}, &error), qPrintable(error));
    QFile expected(scratch.filePath(u"storage/settings.xml"_s));
    QVERIFY(expected.open(QIODevice::ReadOnly));
    const QString storage = work.filePath(u"runner/data/1A2B3C4D/storage"_s);
    QFile actual(storage + u"/settings.xml"_s);
    QVERIFY(actual.open(QIODevice::ReadOnly));
    QCOMPARE(actual.readAll(), expected.readAll());
    QVERIFY(!QFileInfo::exists(storage + u"/gameinfo.json"_s));
    const auto slot = SaveStore::read(target.root, *target.format, kPlayer, &error);
    QVERIFY2(slot, qPrintable(error));
    QCOMPARE(slot->blobs.value(kHeader), kHeaderBytes);
    QCOMPARE(slot->blobs.value(kPayload), kPayloadBytes);
}

void TestSaveImport::carriesWrappedZipStorageIntoVictoryTarget()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const QString archive = work.filePath(u"wrapped-export.zip"_s);
    QVERIFY(put(archive, wrappedVictoryExport()));
    QString error;
    const auto imported = SaveImport::read(archive, {}, &error);
    QVERIFY2(imported, qPrintable(error));
    QCOMPARE(imported->snapshots.size(), 1);
    QVERIFY(imported->storage);
    const SaveTransfer::Target target{u"victory-nvidia"_s,
        work.filePath(u"runner/data/1A2B3C4D/saves/0009000000000001/00000000-0000-0000-0000-00001a2b3c4d"_s),
        SaveStore::Format::Victory};
    QVERIFY2(SaveTransfer::install(target, imported->snapshots.first(), work.filePath(u"launcher"_s), {}, &error),
             qPrintable(error));
    QVERIFY2(SaveTransfer::installStorage(target, imported->storage->filePath(u"storage"_s), &error), qPrintable(error));
    QFile actual(work.filePath(u"runner/data/1A2B3C4D/storage/settings.xml"_s));
    QVERIFY(actual.open(QIODevice::ReadOnly));
    QCOMPARE(actual.readAll(), wrappedVictoryStorage());
    QVERIFY(!QFileInfo::exists(work.filePath(u"runner/data/1A2B3C4D/storage/gameinfo.json"_s)));
    const auto slot = SaveStore::read(target.root, *target.format, kPlayer, &error);
    QVERIFY2(slot, qPrintable(error));
    QCOMPARE(slot->blobs.value(kHeader), kHeaderBytes);
    QCOMPARE(slot->blobs.value(kPayload), kPayloadBytes);
}

void TestSaveImport::keepsExistingStorage()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const QString archive = work.filePath(u"runner-export.zip"_s);
    QVERIFY(put(archive, deflatedVictoryExport()));
    QString error;
    const auto imported = SaveImport::read(archive, {}, &error);
    QVERIFY2(imported, qPrintable(error));
    const SaveTransfer::Target target{u"victory-nvidia"_s,
        work.filePath(u"runner/data/1A2B3C4D/saves/0009000000000001/00000000-0000-0000-0000-00001a2b3c4d"_s),
        SaveStore::Format::Victory};
    QVERIFY2(SaveTransfer::install(target, imported->snapshots.first(), work.filePath(u"launcher"_s), {}, &error),
             qPrintable(error));
    const QString storage = work.filePath(u"runner/data/1A2B3C4D/storage"_s);
    QVERIFY(put(storage + u"/keep.bin"_s, "previous"));
    QVERIFY(!SaveTransfer::installStorage(target, imported->storage->filePath(u"storage"_s), &error));
    QVERIFY2(error.contains(u"already holds persistent storage"_s), qPrintable(error));
    QFile kept(storage + u"/keep.bin"_s);
    QVERIFY(kept.open(QIODevice::ReadOnly));
    QCOMPARE(kept.readAll(), QByteArray("previous"));
    QVERIFY(!QFileInfo::exists(storage + u"/settings.xml"_s));
}

void TestSaveImport::replacesEmptyStorage()
{
    QTemporaryDir work;
    QVERIFY(work.isValid());
    const QString archive = work.filePath(u"runner-export.zip"_s);
    QVERIFY(put(archive, deflatedVictoryExport()));
    QString error;
    const auto imported = SaveImport::read(archive, {}, &error);
    QVERIFY2(imported, qPrintable(error));
    const SaveTransfer::Target target{u"victory-nvidia"_s,
        work.filePath(u"runner/data/1A2B3C4D/saves/0009000000000001/00000000-0000-0000-0000-00001a2b3c4d"_s),
        SaveStore::Format::Victory};
    QVERIFY2(SaveTransfer::install(target, imported->snapshots.first(), work.filePath(u"launcher"_s), {}, &error),
             qPrintable(error));
    const QString storage = work.filePath(u"runner/data/1A2B3C4D/storage"_s);
    QVERIFY(QDir().mkpath(storage + u"/empty/nested"_s));
    QVERIFY2(SaveTransfer::installStorage(target, imported->storage->filePath(u"storage"_s), &error), qPrintable(error));
    QVERIFY(QFileInfo::exists(storage + u"/settings.xml"_s));
    QVERIFY(!QFileInfo::exists(storage + u"/empty"_s));
}

QTEST_GUILESS_MAIN(TestSaveImport)
#include "tst_saveimport.moc"
