#include "TreeCopy.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>

namespace {

constexpr int kMaxEntries = 4096;
constexpr qint64 kMaxBytes = 256 * 1024 * 1024;

bool fail(QString* error, const QString& why)
{
    if (error)
        *error = why;
    return false;
}

}

namespace TreeCopy {

bool copy(const QString& source, const QString& destination, QString* error)
{
    const QFileInfo from(source);
    if (!from.isDir() || !from.isReadable() || from.isSymLink() || from.isJunction())
        return fail(error, QStringLiteral("The folder to copy is missing, unreadable or is a link."));
    const QDir to(destination);
    if (!QDir().mkpath(destination) || !to.isEmpty())
        return fail(error, QStringLiteral("The copy destination is missing or not empty."));

    QDirIterator walk(source, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                      QDirIterator::Subdirectories);
    int entries = 0;
    qint64 bytes = 0;
    while (walk.hasNext()) {
        const QFileInfo info(walk.next());
        if (++entries > kMaxEntries)
            return fail(error, QStringLiteral("The folder holds too many entries to copy."));
        if (info.isSymLink() || info.isJunction())
            return fail(error, QStringLiteral("The folder holds a link, and links are not copied."));
        if (info.isDir()) {
            if (!info.isReadable())
                return fail(error, QStringLiteral("The folder holds a folder that cannot be read."));
            continue;
        }
        if (!info.isFile() || !info.isReadable())
            return fail(error, QStringLiteral("The folder holds something that is not a regular file."));
        bytes += info.size();
        if (bytes > kMaxBytes)
            return fail(error, QStringLiteral("The folder is too large to copy."));
    }

    const QDir fromDir(source);
    QDirIterator files(source, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    entries = 0;
    bytes = 0;
    while (files.hasNext()) {
        const QString path = files.next();
        const QFileInfo info(path);
        if (info.isSymLink() || info.isJunction())
            return fail(error, QStringLiteral("The folder holds a link, and links are not copied."));
        if (!info.isFile() || !info.isReadable())
            return fail(error, QStringLiteral("The folder holds something that is not a regular file."));
        if (++entries > kMaxEntries)
            return fail(error, QStringLiteral("The folder holds too many entries to copy."));
        bytes += info.size();
        if (bytes > kMaxBytes)
            return fail(error, QStringLiteral("The folder is too large to copy."));
        const QString target = to.filePath(fromDir.relativeFilePath(path));
        if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !QFile::copy(path, target))
            return fail(error, QStringLiteral("Could not copy %1.").arg(fromDir.relativeFilePath(path)));
    }
    return true;
}

}
