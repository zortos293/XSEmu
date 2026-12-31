#include "SaveSync.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QUrl>
#include <QtEndian>

#include <algorithm>

namespace {

constexpr int kRecordVersion = 1;

QString folderKey(const QString& root)
{
    QString key = QDir::cleanPath(QDir(root).absolutePath());
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    return key;
}

QJsonObject loadRecord(const QString& path, QString* warning)
{
    QFile file(path);
    if (!file.exists())
        return {};
    if (!file.open(QIODevice::ReadOnly)) {
        *warning = QStringLiteral("The save sync record couldn't be read; every runner's saves count as changed.");
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject() || doc.object().value(QStringLiteral("version")).toInt() != kRecordVersion) {
        *warning = QStringLiteral("The save sync record is damaged; every runner's saves count as changed.");
        return {};
    }
    return doc.object();
}

bool saveRecord(const QString& path, const QJsonObject& record)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(record).toJson(QJsonDocument::Indented));
    return file.commit();
}

QJsonArray outcomesJson(const QList<SaveSync::Outcome>& list)
{
    QJsonArray out;
    for (const SaveSync::Outcome& o : list)
        out.append(QJsonObject{{QStringLiteral("container"), o.container},
                               {QStringLiteral("display"), o.display},
                               {QStringLiteral("from"), o.from},
                               {QStringLiteral("modified"), o.modified.toUTC().toString(Qt::ISODateWithMs)},
                               {QStringLiteral("replaced"), o.replaced}});
    return out;
}

QList<SaveSync::Outcome> outcomesFrom(const QJsonArray& array)
{
    QList<SaveSync::Outcome> out;
    for (const QJsonValue& v : array) {
        const QJsonObject o = v.toObject();
        out.append({o.value(QStringLiteral("container")).toString(), o.value(QStringLiteral("display")).toString(),
                    o.value(QStringLiteral("from")).toString(),
                    QDateTime::fromString(o.value(QStringLiteral("modified")).toString(), Qt::ISODateWithMs),
                    o.value(QStringLiteral("replaced")).toBool()});
    }
    return out;
}

// What `viewer` saw of one container at its last sync: each runner's hash, and when.
struct View {
    bool exists = false;
    qint64 synced = 0;
    QHash<QString, QString> copies;
};

View viewOf(const QJsonObject& record, const QString& container, const QString& viewer)
{
    const QJsonObject v = record.value(QStringLiteral("containers")).toObject().value(container).toObject().value(viewer).toObject();
    View view;
    if (v.isEmpty())
        return view;
    view.exists = true;
    view.synced = v.value(QStringLiteral("synced")).toInteger();
    const QJsonObject copies = v.value(QStringLiteral("copies")).toObject();
    for (auto it = copies.begin(); it != copies.end(); ++it)
        view.copies.insert(it.key(), it.value().toString());
    return view;
}

// Whether `copy` changed since the viewer's last sync: its hash differs from the one seen then, and a
// runner the viewer never saw counts as changed.
bool changedSince(const View& view, const SaveSync::Copy& copy)
{
    if (!view.exists)
        return true;
    const auto seen = view.copies.constFind(copy.runner);
    return seen == view.copies.constEnd() || *seen != copy.hash;
}

// After a sync, every runner whose copy matches the target's is up to date as of now: its view becomes
// what every runner holds now.
void setViews(QJsonObject& record, const QString& container, const QList<SaveSync::Copy>& copies, const QString& current, qint64 at)
{
    QJsonObject containers = record.value(QStringLiteral("containers")).toObject();
    QJsonObject entry = containers.value(container).toObject();
    for (const SaveSync::Copy& viewer : copies) {
        if (viewer.hash != current)
            continue;
        QJsonObject seen = entry.value(viewer.runner).toObject().value(QStringLiteral("copies")).toObject();
        for (const SaveSync::Copy& c : copies)
            seen.insert(c.runner, c.hash);
        entry.insert(viewer.runner, QJsonObject{{QStringLiteral("synced"), at}, {QStringLiteral("copies"), seen}});
    }
    containers.insert(container, entry);
    record.insert(QStringLiteral("containers"), containers);
}

bool newer(const SaveSync::Copy& a, const SaveSync::Copy& b)
{
    if (!a.modified.isValid())
        return false;
    return !b.modified.isValid() || a.modified > b.modified;
}

}

bool SaveSync::Plan::hasConflicts() const
{
    return std::any_of(steps.cbegin(), steps.cend(), [](const Step& s) { return s.kind == Step::Kind::Conflict; });
}

QString SaveSync::hash(const Saves::Snapshot& snapshot)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    const auto field = [&h](const QByteArray& bytes) {
        const quint64 size = qToLittleEndian(quint64(bytes.size()));
        h.addData(QByteArrayView(reinterpret_cast<const char*>(&size), sizeof(size)));
        h.addData(bytes);
    };
    field(snapshot.name.toUtf8());
    field(snapshot.display.toUtf8());
    for (auto it = snapshot.blobs.cbegin(); it != snapshot.blobs.cend(); ++it) {
        field(it.key().toUtf8());
        field(it.value());
    }
    return QString::fromLatin1(h.result().toHex());
}

QString SaveSync::recordPath(const SaveTransfer::Title& title, const QString& launcherData)
{
    return QDir(launcherData).filePath(QStringLiteral("save-sync/%1.json").arg(QString::fromLatin1(QUrl::toPercentEncoding(title.package))));
}

SaveSync::Plan SaveSync::plan(const SaveTransfer::Title& title, const SaveTransfer::Target& target, const QList<SaveTransfer::Target>& others,
                              const QString& launcherData)
{
    Plan plan{title, target, {}, {}, {}, {}};
    if (!target.format || target.root.isEmpty())
        return plan;
    QString warning;
    const QJsonObject record = loadRecord(recordPath(title, launcherData), &warning);
    if (!warning.isEmpty())
        plan.warnings << warning;

    QSet<QString> roots{folderKey(target.root)};
    for (const SaveTransfer::Target& other : others) {
        if (!other.format || other.root.isEmpty() || other.runner == target.runner || roots.contains(folderKey(other.root)))
            continue;
        roots.insert(folderKey(other.root));
        plan.sources << other;
    }

    // every container's readable copies, the target's first, then in source order
    QMap<QString, QList<Copy>> copies;
    QMap<QString, QString> displays;
    QSet<QString> blocked; // the target holds a copy the launcher can't read: nothing may replace it
    const QList<SaveTransfer::Target> folders = QList<SaveTransfer::Target>{target} + plan.sources;
    for (const SaveTransfer::Target& folder : folders) {
        const bool isTarget = &folder == &folders.front();
        QString listWarning;
        const QList<SaveStore::Entry> entries = SaveStore::list(folder.root, *folder.format, &listWarning);
        if (!listWarning.isEmpty())
            plan.warnings << QStringLiteral("%1: %2").arg(folder.runner, listWarning);
        for (const SaveStore::Entry& entry : entries) {
            QString error;
            const auto snapshot = SaveStore::read(folder.root, *folder.format, entry.name, &error);
            if (!snapshot) {
                plan.warnings << QStringLiteral("%1: %2: %3").arg(folder.runner, entry.name, error);
                if (isTarget)
                    blocked.insert(entry.name);
                continue;
            }
            const Copy copy{folder.runner, hash(*snapshot), entry.modified, entry.bytes};
            copies[entry.name].append(copy);
            if (!displays.contains(entry.name) || isTarget)
                displays.insert(entry.name, entry.display);
        }
    }

    // a slot the target holds but couldn't list (damaged, or a layout the launcher won't overwrite)
    for (auto it = copies.cbegin(); it != copies.cend(); ++it) {
        if (it.value().front().runner != target.runner && SaveStore::exists(target.root, *target.format, it.key())) {
            plan.warnings << QStringLiteral("%1: %2: the slot there can't be read, so nothing replaces it").arg(target.runner, it.key());
            blocked.insert(it.key());
        }
    }
    for (const QString& name : blocked)
        copies.remove(name);
    for (auto it = copies.cbegin(); it != copies.cend(); ++it) {
        const QString& name = it.key();
        const QList<Copy>& all = it.value();
        const View view = viewOf(record, name, target.runner);
        std::optional<Copy> own;
        if (all.front().runner == target.runner)
            own = all.front();
        // a container the target never synced and doesn't have takes the newest copy anywhere; once
        // the target has synced it, only copies changed since then come over (a slot deleted in the
        // target isn't brought back by an old copy elsewhere)
        const bool fresh = !own && !view.copies.contains(target.runner);
        std::optional<Copy> best;
        for (const Copy& c : all) {
            if (c.runner == target.runner || (own && c.hash == own->hash) || (!fresh && !changedSince(view, c)))
                continue;
            if (!best || newer(c, *best))
                best = c;
        }
        if (best) {
            const bool conflict = own && changedSince(view, *own);
            plan.steps.append({conflict ? Step::Kind::Conflict : Step::Kind::Copy, name, displays.value(name), *best, own});
        }
    }
    plan.copies = copies;
    return plan;
}

SaveSync::Result SaveSync::apply(const Plan& plan, Resolve conflicts, const QString& launcherData)
{
    Result result;
    result.at = QDateTime::currentDateTimeUtc();
    result.runner = plan.target.runner;
    if (!plan.target.format)
        return result;
    const QString path = recordPath(plan.title, launcherData);
    QString warning;
    QJsonObject record = loadRecord(path, &warning);
    const qint64 now = result.at.toMSecsSinceEpoch();
    for (auto it = plan.copies.cbegin(); it != plan.copies.cend(); ++it) {
        const QString& name = it.key();
        QList<Copy> all = it.value();
        const auto step = std::find_if(plan.steps.cbegin(), plan.steps.cend(), [&name](const Step& s) { return s.container == name; });
        const QString own = all.front().runner == plan.target.runner ? all.front().hash : QString();
        if (step == plan.steps.cend()) {
            if (!own.isEmpty())
                setViews(record, name, all, own, now);
            continue;
        }
        if (step->kind == Step::Kind::Conflict) {
            if (conflicts == Resolve::Defer) {
                result.deferred.append({name, step->display, step->source.runner, step->source.modified, false});
                continue;
            }
            if (conflicts == Resolve::KeepTarget || !newer(step->source, *step->target)) {
                result.kept.append({name, step->display, plan.target.runner, step->target->modified, false});
                setViews(record, name, all, own, now);
                continue;
            }
        }
        const auto source = std::find_if(plan.sources.cbegin(), plan.sources.cend(), [&step](const SaveTransfer::Target& t) { return t.runner == step->source.runner; });
        QString error;
        const auto snapshot = source == plan.sources.cend() ? std::nullopt : SaveStore::read(source->root, *source->format, name, &error);
        if (!snapshot || hash(*snapshot) != step->source.hash) {
            result.errors << QStringLiteral("%1: the copy in %2 changed or couldn't be read since it was checked%3")
                                 .arg(name, step->source.runner, error.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(error));
            continue;
        }
        if (!SaveTransfer::install(plan.target, *snapshot, launcherData, {}, &error)) {
            result.errors << QStringLiteral("%1: %2").arg(name, error);
            continue;
        }
        const auto written = SaveStore::read(plan.target.root, *plan.target.format, name, &error);
        const QString writtenHash = written ? hash(*written) : QString();
        if (writtenHash != step->source.hash) {
            result.errors << QStringLiteral("%1: the converted copy in %2 doesn't match its source; the slot it replaced is in the backups")
                                 .arg(name, plan.target.runner);
            continue;
        }
        all.removeIf([&plan](const Copy& c) { return c.runner == plan.target.runner; });
        qint64 bytes = 0;
        for (const QByteArray& blob : written->blobs)
            bytes += blob.size();
        all.prepend(Copy{plan.target.runner, writtenHash, written->modified, bytes});
        setViews(record, name, all, writtenHash, now);
        result.copied.append({name, step->display, step->source.runner, step->source.modified, step->target.has_value()});
    }
    record.insert(QStringLiteral("version"), kRecordVersion);
    record.insert(QStringLiteral("package"), plan.title.package);
    if (!result.changedNothing())
        record.insert(QStringLiteral("last"), QJsonObject{{QStringLiteral("at"), result.at.toString(Qt::ISODateWithMs)},
                                                          {QStringLiteral("runner"), result.runner},
                                                          {QStringLiteral("copied"), outcomesJson(result.copied)},
                                                          {QStringLiteral("kept"), outcomesJson(result.kept)},
                                                          {QStringLiteral("deferred"), outcomesJson(result.deferred)},
                                                          {QStringLiteral("errors"), QJsonArray::fromStringList(result.errors)}});
    if (!saveRecord(path, record))
        result.errors << QStringLiteral("The save sync record couldn't be written; the next sync compares every runner again.");
    return result;
}

std::optional<SaveSync::Result> SaveSync::last(const SaveTransfer::Title& title, const QString& launcherData)
{
    QString warning;
    const QJsonObject last = loadRecord(recordPath(title, launcherData), &warning).value(QStringLiteral("last")).toObject();
    if (last.isEmpty())
        return std::nullopt;
    Result result;
    result.at = QDateTime::fromString(last.value(QStringLiteral("at")).toString(), Qt::ISODateWithMs);
    result.runner = last.value(QStringLiteral("runner")).toString();
    result.copied = outcomesFrom(last.value(QStringLiteral("copied")).toArray());
    result.kept = outcomesFrom(last.value(QStringLiteral("kept")).toArray());
    result.deferred = outcomesFrom(last.value(QStringLiteral("deferred")).toArray());
    for (const QJsonValue& v : last.value(QStringLiteral("errors")).toArray())
        result.errors << v.toString();
    return result;
}
