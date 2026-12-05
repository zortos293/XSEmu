#include "SaveImport.h"

#include "SaveArchive.h"
#include "SaveNativeZip.h"
#include "SaveStore.h"
#include "SaveWgs.h"
#include "TreeCopy.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>

using namespace Qt::StringLiterals;

namespace {

constexpr int kMaxDepth = 10;
constexpr int kMaxDirectories = 4096;
constexpr qint64 kMaxBytes = 256 * 1024 * 1024;

bool linked(const QFileInfo& info) { return info.isSymLink() || info.isJunction(); }

const QRegularExpression hashedContainer(u"~[0-9a-f]{16}\\z"_s);

auto reject(QString* error, const QString& why)
{
    if (error)
        *error = why;
    return std::nullopt;
}

std::optional<SaveStore::Format> nativeFormat(const QDir& dir)
{
    static const QRegularExpression config(u"\\A[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\\z"_s);
    static const QRegularExpression account(u"\\A[0-9a-fA-F]{16}\\z"_s);

    if (QFileInfo::exists(dir.filePath(u"b/~xclsave.current"_s))
        || (QFileInfo(dir.filePath(u"b"_s)).isDir() && QFileInfo::exists(dir.filePath(u"display"_s))))
        return SaveStore::Format::Core;
    if (QFileInfo::exists(dir.filePath(u".display"_s)))
        return SaveStore::Format::Victory;
    if (hashedContainer.match(dir.dirName()).hasMatch())
        return SaveStore::Format::Victory;

    QDir parent(dir);
    if (parent.cdUp() && config.match(parent.dirName()).hasMatch() && parent.cdUp()) {
        if (parent.dirName().compare(u"gamesave"_s, Qt::CaseInsensitive) == 0
            && (QFileInfo(dir.filePath(u"b"_s)).isDir() || QFileInfo::exists(dir.filePath(u"display"_s))))
            return SaveStore::Format::Core;
        if (account.match(parent.dirName()).hasMatch() && parent.cdUp()
            && parent.dirName().compare(u"saves"_s, Qt::CaseInsensitive) == 0)
            return SaveStore::Format::Victory;
    }

    const QFileInfo storage(dir.filePath(u"b"_s));
    if (storage.isDir() && !linked(storage)) {
        const QDir blobs(storage.absoluteFilePath());
        const QFileInfo header(blobs.filePath(u"Save Game Header"_s));
        const QFileInfo data(blobs.filePath(u"Save Game Data"_s));
        if (header.isFile() && data.isFile() && !linked(header) && !linked(data))
            return SaveStore::Format::Core;
    }
    return std::nullopt;
}

// A versioned Victory container found inside a `saves` folder also marks where the source keeps
// the title's persistent local storage: the runner's data folder holds them side by side, and its
// own save export carries both. Containers found on their own (a legacy copy, a bare container)
// say nothing about a storage part.
void noteStorage(const QFileInfo& container, QSet<QString>& candidates)
{
    if (!hashedContainer.match(container.fileName()).hasMatch())
        return;
    QDir up(container.absolutePath());
    if (up.cdUp() && up.cdUp() && up.dirName().compare(u"saves"_s, Qt::CaseInsensitive) == 0) {
        const QFileInfo found(QDir::cleanPath(up.filePath(u"../storage"_s)));
        if (found.isDir() && !linked(found))
            candidates.insert(found.absoluteFilePath());
    }
}

std::optional<QList<Saves::Snapshot>> readFolder(const QString& root, QString* storage, QString* error)
{
    struct Folder {
        QString path;
        int depth;
    };
    QList<Folder> pending{{root, 0}};
    QList<Saves::Snapshot> snapshots;
    QSet<QString> names;
    QSet<QString> storageParts;
    QString scope;
    int visited = 0;
    qint64 size = 0;
    const auto append = [&](QList<Saves::Snapshot> incoming, const QString& provider) {
        if (incoming.isEmpty())
            return true;
        if (!scope.isEmpty() && scope != provider) {
            if (error)
                *error = u"This source contains saves from multiple providers. Choose one profile or provider folder at a time."_s;
            return false;
        }
        scope = provider;
        for (auto& save : incoming) {
            const auto name = save.name.toCaseFolded();
            if (names.contains(name)) {
                if (error)
                    *error = u"This source has more than one save with the same slot name."_s;
                return false;
            }
            for (const auto& blob : save.blobs) {
                if (blob.size() > kMaxBytes - size) {
                    if (error)
                        *error = u"The combined saves exceed the import size limit."_s;
                    return false;
                }
                size += blob.size();
            }
            names.insert(name);
            snapshots.append(std::move(save));
        }
        return true;
    };
    while (!pending.isEmpty()) {
        const auto folder = pending.takeLast();
        if (++visited > kMaxDirectories || folder.depth > kMaxDepth)
            return reject(error, u"This folder is too broad to find the saves safely. Choose a folder closer to the saved slots."_s);
        const QFileInfo info(folder.path);
        if (linked(info) || !info.isDir() || !info.isReadable())
            continue;
        const auto leaf = info.fileName();
        if (leaf.startsWith(u"~xsemu-save-"_s) || leaf.startsWith(u"~xcltmp."_s) || leaf.endsWith(u".gone"_s))
            continue;
        const QDir dir(folder.path);
        if (QFileInfo::exists(dir.filePath(u"containers.index"_s))) {
            QString issue;
            auto package = SaveWgs::read(folder.path, &issue);
            if (!package || !issue.isEmpty())
                return reject(error, issue);
            if (!append(std::move(*package), folder.path))
                return std::nullopt;
            continue;
        }
        if (const auto format = nativeFormat(dir)) {
            auto save = SaveStore::readContainer(folder.path, *format, error);
            if (!save || !append({std::move(*save)}, info.absolutePath()))
                return std::nullopt;
            if (*format == SaveStore::Format::Victory)
                noteStorage(info, storageParts);
            continue;
        }
        QDirIterator children(folder.path, QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        while (children.hasNext()) {
            const QFileInfo child(children.next());
            if (!linked(child) && child.isDir()) {
                if (visited + pending.size() >= kMaxDirectories)
                    return reject(error, u"This folder contains too many directories. Choose a single save provider."_s);
                pending.append({child.absoluteFilePath(), folder.depth + 1});
            }
        }
    }
    if (snapshots.isEmpty())
        return reject(error, u"No supported save structure was found. Choose an XSEmu share ZIP, a native runner save, or a supported connected-storage export."_s);
    if (storageParts.size() > 1)
        return reject(error, u"This source holds more than one storage part. Choose one title's folder at a time."_s);
    if (storage)
        *storage = storageParts.isEmpty() ? QString() : *storageParts.cbegin();
    return snapshots;
}

}

std::optional<SaveImport::Source> SaveImport::read(const QString& path, const Saves::Progress& progress, QString* error)
{
    if (error)
        error->clear();
    const QFileInfo input(path);
    if (linked(input) || !input.exists())
        return reject(error, u"Choose a regular save ZIP or folder, not a link."_s);
    if (input.isDir()) {
        QString storagePart;
        auto snapshots = readFolder(input.absoluteFilePath(), &storagePart, error);
        if (!snapshots)
            return std::nullopt;
        SaveImport::Source source;
        source.snapshots = std::move(*snapshots);
        if (!storagePart.isEmpty()) {
            source.storage = std::make_unique<QTemporaryDir>();
            if (!source.storage->isValid())
                return reject(error, u"Could not create a temporary folder for the storage part."_s);
            if (!TreeCopy::copy(storagePart, source.storage->filePath(u"storage"_s), error))
                return std::nullopt;
        }
        return source;
    }
    if (!input.isFile())
        return reject(error, u"Choose a regular save ZIP or folder."_s);

    QString shareError;
    if (auto share = SaveArchive::read(path, progress, &shareError)) {
        SaveImport::Source source;
        source.snapshots.append(std::move(share->snapshot));
        return source;
    }
    auto stage = std::make_unique<QTemporaryDir>();
    if (!stage->isValid())
        return reject(error, u"Could not create a temporary folder for the save ZIP."_s);
    if (!SaveNativeZip::extract(path, stage->path(), progress, error))
        return std::nullopt;
    if (QFileInfo::exists(stage->filePath(u"manifest.json"_s)))
        return reject(error, shareError);
    QString storagePart;
    auto snapshots = readFolder(stage->path(), &storagePart, error);
    if (!snapshots)
        return std::nullopt;
    SaveImport::Source source;
    source.snapshots = std::move(*snapshots);
    if (!storagePart.isEmpty()) {
        const QString expected = stage->filePath(u"storage"_s);
        if (storagePart != expected && !QDir().rename(storagePart, expected))
            return reject(error, u"Could not stage the storage part from the save ZIP."_s);
        source.storage = std::move(stage);
    }
    return source;
}
