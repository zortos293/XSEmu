#include "RunnerUpdate.h"

#include "Paths.h"
#include "Release.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>

#include <utility>

namespace {

// A check that hangs must not leave the page saying "Checking" forever.
constexpr int kTimeoutMs = 15000;

QString hexDigest(const QJsonValue& value)
{
    static const QRegularExpression notHex(QStringLiteral("[^0-9a-f]"));
    QString s = value.toString().trimmed().toLower();
    if (s.startsWith(QLatin1String("sha256:")))
        s = s.mid(7);
    return s.size() == 64 && !s.contains(notHex) ? s : QString();
}

// The "owner/name" a REST path needs, from the GitHub repository a spec names. Empty for a source
// that is not on github.com (a feed's local checkout): there is no API to ask about it.
QString githubRepo(const QString& repo)
{
    QString path = repo.trimmed();
    if (path.startsWith(QLatin1String("https://github.com/"), Qt::CaseInsensitive))
        path = path.mid(19);
    else if (path.contains(QLatin1String("://")) || QDir::isAbsolutePath(path))
        return {};
    if (path.endsWith(QLatin1String(".git"), Qt::CaseInsensitive))
        path.chop(4);
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    return parts.size() == 2 ? parts.join(QLatin1Char('/')) : QString();
}

QString suffixOf(const QString& name)
{
    if (name.endsWith(QLatin1String(".tar.gz"), Qt::CaseInsensitive))
        return QStringLiteral(".tar.gz");
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    return dot > 0 ? name.mid(dot).toLower() : QString();
}

// The asset of a release that stands in for the pinned one: the same name, else the pinned name with
// its version replaced by the new tag, else the one asset with the pinned asset's kind of file.
QJsonObject pickAsset(const QJsonArray& assets, const RunnerSpec& spec, const QString& tag)
{
    QList<QJsonObject> usable;
    for (const QJsonValue& value : assets) {
        const QJsonObject o = value.toObject();
        if (o.value(QLatin1String("name")).toString().isEmpty())
            continue;
        if (o.value(QLatin1String("state")).toString(QLatin1String("uploaded")) != QLatin1String("uploaded"))
            continue;
        usable << o;
    }
    const auto byName = [&usable](const QString& name) {
        for (const QJsonObject& o : usable) {
            if (o.value(QLatin1String("name")).toString() == name)
                return o;
        }
        return QJsonObject{};
    };
    if (const QJsonObject exact = byName(spec.assetName); !exact.isEmpty())
        return exact;
    if (!spec.releaseTag.isEmpty() && spec.assetName.contains(spec.releaseTag)) {
        QString expected = spec.assetName;
        expected.replace(spec.releaseTag, tag);
        if (const QJsonObject renamed = byName(expected); !renamed.isEmpty())
            return renamed;
    }
    const QString suffix = suffixOf(spec.assetName);
    if (!suffix.isEmpty()) {
        QList<QJsonObject> sameKind;
        for (const QJsonObject& o : usable) {
            if (o.value(QLatin1String("name")).toString().endsWith(suffix, Qt::CaseInsensitive))
                sameKind << o;
        }
        if (sameKind.size() == 1)
            return sameKind.first();
    }
    return {};
}

// Empty when the body is a release; else why it is not.
QString readRelease(const QByteArray& body, const RunnerSpec& spec, RunnerUpdate::Entry* entry)
{
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
        return QStringLiteral("GitHub's answer was not a release");
    const QJsonObject release = doc.object();
    const QString tag = release.value(QLatin1String("tag_name")).toString().trimmed();
    if (tag.isEmpty())
        return QStringLiteral("the release has no tag");
    entry->kind = RunnerUpdate::Kind::Release;
    entry->tag = tag;
    entry->publishedAt = QDateTime::fromString(release.value(QLatin1String("published_at")).toString(), Qt::ISODate);
    const QJsonObject asset = pickAsset(release.value(QLatin1String("assets")).toArray(), spec, tag);
    if (asset.isEmpty())
        return {}; // a release nothing here can take: version() stays empty and no update is offered
    entry->assetName = asset.value(QLatin1String("name")).toString();
    entry->assetUrl = asset.value(QLatin1String("browser_download_url")).toString();
    // Assets uploaded before GitHub published digests have none: the update is then unverified.
    entry->sha256 = hexDigest(asset.value(QLatin1String("digest")));
    return {};
}

QString readCommit(const QByteArray& body, RunnerUpdate::Entry* entry)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isArray())
        return QStringLiteral("GitHub's answer was not a list of commits");
    entry->kind = RunnerUpdate::Kind::Commit;
    const QJsonArray commits = doc.array();
    if (commits.isEmpty())
        return {};
    const QJsonObject first = commits.first().toObject();
    const QString sha = first.value(QLatin1String("sha")).toString().trimmed().toLower();
    static const QRegularExpression notHex(QStringLiteral("[^0-9a-f]"));
    if (sha.size() != 40 || sha.contains(notHex))
        return QStringLiteral("the newest commit has no id");
    entry->commit = sha;
    entry->publishedAt = QDateTime::fromString(first.value(QLatin1String("commit")).toObject()
                                                   .value(QLatin1String("committer")).toObject()
                                                   .value(QLatin1String("date")).toString(),
                                               Qt::ISODate);
    return {};
}

QList<qint64> numericParts(const QString& tag)
{
    QString text = tag.trimmed();
    if (text.startsWith(QLatin1Char('v')) || text.startsWith(QLatin1Char('V')))
        text.remove(0, 1);
    QList<qint64> parts;
    for (const QString& part : text.split(QRegularExpression(QStringLiteral("[^0-9]+")), Qt::SkipEmptyParts)) {
        bool ok = false;
        const qint64 n = part.toLongLong(&ok);
        if (!ok || parts.size() == 8)
            return {};
        parts << n;
    }
    return parts;
}

}

QString RunnerUpdate::Entry::version() const
{
    switch (kind) {
    case Kind::Release: return assetName.isEmpty() || assetUrl.isEmpty() ? QString() : tag;
    case Kind::Commit: return commit.isEmpty() ? QString() : QStringLiteral("commit ") + commit.left(7);
    case Kind::None: break;
    }
    return {};
}

bool RunnerUpdate::Entry::verified() const
{
    if (kind == Kind::Commit)
        return commit.size() == 40;
    return kind == Kind::Release && sha256.size() == 64;
}

bool RunnerUpdate::Entry::isNewerThan(const QString& installed) const
{
    const QString current = installed.trimmed();
    if (version().isEmpty() || current.isEmpty())
        return false;
    if (kind == Kind::Commit)
        return !commit.startsWith(current, Qt::CaseInsensitive) && !current.startsWith(commit, Qt::CaseInsensitive);
    return isNewerTag(tag, current);
}

RunnerUpdate::RunnerUpdate(QObject* parent)
    : QObject(parent)
    , m_net(new QNetworkAccessManager(this))
{
    load();
}

QUrl RunnerUpdate::apiBase()
{
    QString base = qEnvironmentVariable("XSEMU_GITHUB_API").trimmed();
    if (base.isEmpty())
        base = QStringLiteral("https://api.github.com");
    return QUrl(base);
}

bool RunnerUpdate::isNewerTag(const QString& candidate, const QString& installed)
{
    const QString a = candidate.trimmed();
    const QString b = installed.trimmed();
    if (a.isEmpty() || b.isEmpty())
        return false;
    const ReleaseVersion va = ReleaseVersion::parse(a);
    const ReleaseVersion vb = ReleaseVersion::parse(b);
    if (va.valid() && vb.valid())
        return newerThan(a, b);
    const QList<qint64> pa = numericParts(a);
    const QList<qint64> pb = numericParts(b);
    if (pa.isEmpty() || pb.isEmpty())
        return false;
    for (int i = 0; i < qMin(pa.size(), pb.size()); ++i) {
        if (pa[i] != pb[i])
            return pa[i] > pb[i];
    }
    return pa.size() > pb.size();
}

QString RunnerUpdate::cachePath() const { return QDir(Paths::launcherDataDir()).filePath(QStringLiteral("runner-updates.json")); }

void RunnerUpdate::load()
{
    m_entries.clear();
    m_checkedAt = {};
    m_quietError.clear();
    m_simulated = false;
    QFile f(cachePath());
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    m_checkedAt = QDateTime::fromString(root.value(QLatin1String("checkedAt")).toString(), Qt::ISODate);
    const QJsonObject runners = root.value(QLatin1String("runners")).toObject();
    for (auto it = runners.begin(); it != runners.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        Entry entry;
        const QString kind = o.value(QLatin1String("kind")).toString();
        if (kind == QLatin1String("release")) {
            entry.kind = Kind::Release;
            entry.tag = o.value(QLatin1String("tag")).toString();
            entry.assetName = o.value(QLatin1String("asset")).toString();
            entry.assetUrl = o.value(QLatin1String("url")).toString();
            entry.sha256 = o.value(QLatin1String("sha256")).toString();
        } else if (kind == QLatin1String("commit")) {
            entry.kind = Kind::Commit;
            entry.commit = o.value(QLatin1String("commit")).toString();
        } else {
            continue;
        }
        entry.publishedAt = QDateTime::fromString(o.value(QLatin1String("publishedAt")).toString(), Qt::ISODate);
        if (entry.version().isEmpty())
            continue;
        m_entries.insert(it.key(), entry);
    }
}

bool RunnerUpdate::check(const QList<const RunnerSpec*>& runners)
{
    if (m_outstanding > 0)
        return false;
    QList<const RunnerSpec*> todo;
    QStringList seen;
    for (const RunnerSpec* runner : runners) {
        if (!runner || runner->isBuiltIn() || seen.contains(runner->id) || githubRepo(runner->repo).isEmpty())
            continue;
        if (runner->install != RunnerSpec::Install::ReleaseAsset && runner->install != RunnerSpec::Install::BuildFromSource)
            continue;
        seen << runner->id;
        todo << runner;
    }
    if (todo.isEmpty())
        return false;
    if (m_simulated) {
        // a real pass replaces invented screenshot results rather than mixing with them
        m_entries.clear();
        m_checkedAt = {};
        m_simulated = false;
    }
    m_anyFailed = false;
    m_firstError.clear();
    m_quietError.clear();
    for (const RunnerSpec* runner : std::as_const(todo))
        ask(*runner, runner->install == RunnerSpec::Install::ReleaseAsset);
    emit changed(); // after the requests are counted, so the page shows it is asking from the first moment
    return true;
}

void RunnerUpdate::ask(const RunnerSpec& spec, bool release)
{
    QUrl url = apiBase();
    QString path = url.path();
    if (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    const QString repo = githubRepo(spec.repo);
    url.setPath(path + (release ? QStringLiteral("/repos/%1/releases/latest").arg(repo)
                               : QStringLiteral("/repos/%1/commits").arg(repo)));
    if (!release)
        url.setQuery(QStringLiteral("per_page=1"));
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("XSEmuLauncher/%1").arg(QStringLiteral(XSEMU_VERSION)));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kTimeoutMs);

    const Pending pending{spec.id, spec};
    QNetworkReply* reply = m_net->get(request);
    ++m_outstanding;
    connect(reply, &QNetworkReply::finished, this, [this, reply, pending] { answer(reply, pending); });
}

void RunnerUpdate::answer(QNetworkReply* reply, const Pending& pending)
{
    reply->deleteLater();
    --m_outstanding;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    const bool answered = reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;
    if (!answered) {
        if (status == 404) {
            // No releases (or no such repository): an answer, not a failure. Nothing to offer.
            m_entries.remove(pending.id);
        } else {
            m_anyFailed = true;
            if (m_firstError.isEmpty()) {
                if (status == 403 || status == 429)
                    m_firstError = QStringLiteral("GitHub's rate limit was reached");
                else if (status > 0)
                    m_firstError = QStringLiteral("GitHub answered %1").arg(status);
                else
                    m_firstError = reply->errorString();
            }
        }
    } else {
        Entry entry;
        const QString why = pending.spec.install == RunnerSpec::Install::ReleaseAsset ? readRelease(body, pending.spec, &entry)
                                                                                       : readCommit(body, &entry);
        if (!why.isEmpty()) {
            m_anyFailed = true;
            if (m_firstError.isEmpty())
                m_firstError = why;
        } else if (entry.version().isEmpty()) {
            m_entries.remove(pending.id);
        } else {
            m_entries.insert(pending.id, entry);
        }
    }
    if (m_outstanding == 0)
        finishPass();
    else
        emit changed();
}

void RunnerUpdate::finishPass()
{
    m_quietError = m_anyFailed ? (m_firstError.isEmpty() ? QStringLiteral("the check did not finish") : m_firstError) : QString();
    // The time on the page is the last time every answer came back: a failed pass keeps the previous
    // one so "checked 2 h ago" never reads as if this pass had found nothing new.
    if (!m_anyFailed)
        m_checkedAt = QDateTime::currentDateTimeUtc();
    save();
    emit changed();
    emit finished(!m_anyFailed, m_anyFailed ? QStringLiteral("Couldn't check for updates: %1.").arg(m_quietError) : QString());
}

void RunnerUpdate::save() const
{
    if (m_simulated)
        return;
    QDir().mkpath(QFileInfo(cachePath()).absolutePath());
    QJsonObject runners;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
        const Entry& entry = it.value();
        if (entry.version().isEmpty())
            continue;
        QJsonObject o{{QStringLiteral("kind"), entry.kind == Kind::Release ? QStringLiteral("release") : QStringLiteral("commit")}};
        if (entry.kind == Kind::Release) {
            o.insert(QStringLiteral("tag"), entry.tag);
            o.insert(QStringLiteral("asset"), entry.assetName);
            o.insert(QStringLiteral("url"), entry.assetUrl);
            o.insert(QStringLiteral("sha256"), entry.sha256);
        } else {
            o.insert(QStringLiteral("commit"), entry.commit);
        }
        if (entry.publishedAt.isValid())
            o.insert(QStringLiteral("publishedAt"), entry.publishedAt.toUTC().toString(Qt::ISODate));
        runners.insert(it.key(), o);
    }
    QSaveFile file(cachePath());
    if (!file.open(QIODevice::WriteOnly))
        return;
    const QJsonObject root{{QStringLiteral("checkedAt"), m_checkedAt.toUTC().toString(Qt::ISODate)},
                           {QStringLiteral("runners"), runners}};
    if (file.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) > 0)
        file.commit();
}

void RunnerUpdate::simulateForScreenshot(const QHash<QString, Entry>& entries, const QDateTime& checkedAt, const QString& quietError)
{
    m_entries = entries;
    m_checkedAt = checkedAt;
    m_quietError = quietError;
    m_simulated = true;
    emit changed();
}
