#include "SaveImport.h"

#include "SaveArchive.h"
#include "SaveNativeZip.h"
#include "SaveStore.h"
#include "SaveWgs.h"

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

std::optional<QList<Saves::Snapshot>> reject(QString* error, const QString& why)
{
    if (error)
        *error = why;
    return std::nullopt;
}

std::optional<SaveStore::Format> nativeFormat(const QDir& dir)
{
    static const QRegularExpression config(u"\\A[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\\z"_s);
    static const QRegularExpression hashed(u"~[0-9a-f]{16}\\z"_s);
    static const QRegularExpression account(u"\\A[0-9a-fA-F]{16}\\z"_s);

    if (QFileInfo::exists(dir.filePath(u"b/~xclsave.current"_s))
        || (QFileInfo(dir.filePath(u"b"_s)).isDir() && QFileInfo::exists(dir.filePath(u"display"_s))))
        return SaveStore::Format::Core;
    if (QFileInfo::exists(dir.filePath(u".display"_s)))
        return SaveStore::Format::Victory;
    if (hashed.match(dir.dirName()).hasMatch())
        return SaveStore::Format::Victory;

    QDir parent(dir);
    // CNF's container: a folder named by its name's hash, in GameSave\<XUID>\scid-<SCID>
    if (account.match(dir.dirName()).hasMatch() && parent.cdUp() && parent.dirName().startsWith(u"scid-"_s, Qt::CaseInsensitive))
        return SaveStore::Format::Cnf;
    parent = QDir(dir);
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

std::optional<QList<Saves::Snapshot>> readFolder(const QString& root, QString* error)
{
    struct Folder {
        QString path;
        int depth;
    };
    QList<Folder> pending{{root, 0}};
    QList<Saves::Snapshot> snapshots;
    QSet<QString> names;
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
    return snapshots;
}

}

std::optional<QList<Saves::Snapshot>> SaveImport::read(const QString& path, const Saves::Progress& progress, QString* error)
{
    if (error)
        error->clear();
    const QFileInfo input(path);
    if (linked(input) || !input.exists())
        return reject(error, u"Choose a regular save ZIP or folder, not a link."_s);
    if (input.isDir())
        return readFolder(input.absoluteFilePath(), error);
    if (!input.isFile())
        return reject(error, u"Choose a regular save ZIP or folder."_s);

    QString shareError;
    if (auto share = SaveArchive::read(path, progress, &shareError))
        return QList<Saves::Snapshot>{std::move(share->snapshot)};
    QTemporaryDir stage;
    if (!stage.isValid())
        return reject(error, u"Could not create a temporary folder for the save ZIP."_s);
    if (!SaveNativeZip::extract(path, stage.path(), progress, error))
        return std::nullopt;
    if (QFileInfo::exists(stage.filePath(u"manifest.json"_s)))
        return reject(error, shareError);
    return readFolder(stage.path(), error);
}
