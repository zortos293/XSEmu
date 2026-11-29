#pragma once

#include "Runner.h"

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;

// What a runner's own GitHub repository has published past the version installed on this PC: the
// newest release for a ReleaseAsset runner (its tag and the asset to download) or the newest commit
// on the default branch for a BuildFromSource one. The compiled pin stays the fresh-install default;
// this only reports what upstream has, so a person can choose to update.
//
// Nothing is downloaded or installed here. One pass makes one unauthenticated request per runner and
// caches the answers in <launcher data>\runner-updates.json with the time of the last clean check, so
// a start reads them without a request. A 403/429 rate limit or a network failure keeps the previous
// result and shows up as failed() with quietError() set: something to say quietly, never an error to
// act on. A pass must be asked for (launcher start, or the Runners page's button); nothing polls.
class RunnerUpdate : public QObject {
    Q_OBJECT
public:
    enum class Kind { None, Release, Commit };

    struct Entry {
        Kind kind = Kind::None;
        QString tag;       // Release: the tag as GitHub writes it ("v0.2.1")
        QString commit;    // Commit: the full sha
        QString assetName; // Release: the asset to download
        QString assetUrl;  // Release: its browser_download_url
        QString sha256;    // Release: lowercase hex of the asset's published digest; empty: none published
        QDateTime publishedAt;

        // The version a card shows: the tag, or "commit 1a2b3c4". Empty when there is nothing to
        // install (a release without an asset we know how to take, no commits).
        QString version() const;
        // A release is verified by its published SHA-256 digest, a commit by its id itself.
        bool verified() const;
        // True when this replaces what is installed. Releases compare by version; a commit only says
        // "not the one installed", because commit ids have no order.
        bool isNewerThan(const QString& installed) const;
    };

    explicit RunnerUpdate(QObject* parent = nullptr);

    // The REST root: XSEMU_GITHUB_API, else https://api.github.com. Read when a pass starts, so a
    // test can point it at its own server.
    static QUrl apiBase();
    // True when candidate names a newer version than installed: semver order when both parse
    // ("v0.2.1" above "v0.2.0", and a release above its own pre-releases), else numeric components
    // ("v2026.11.28.03" above "v2026.11.27.09"). Equal or incomparable is not newer, so a check can
    // never offer a downgrade.
    static bool isNewerTag(const QString& candidate, const QString& installed);

    QString cachePath() const;
    // Read the cache; the constructor does this too. Emits nothing.
    void load();
    // One pass over these runners, one request each. False when a pass is already running or there is
    // nothing to ask. finished() follows the last answer.
    bool check(const QList<const RunnerSpec*>& runners);
    bool checking() const { return m_outstanding > 0; }
    QDateTime checkedAt() const { return m_checkedAt; } // the last clean pass, not a failed one
    bool failed() const { return !m_quietError.isEmpty(); } // the last pass could not ask everyone
    QString quietError() const { return m_quietError; }
    Entry entry(const QString& id) const { return m_entries.value(id); }

    // Screenshot fixtures: show these results (and this time) as if a pass had just finished, until
    // the next real pass. Nothing is fetched or written.
    void simulateForScreenshot(const QHash<QString, Entry>& entries, const QDateTime& checkedAt, const QString& quietError = {});

signals:
    void changed();
    // One pass ended. ok is false when a request was refused or failed; error says why, quietly.
    void finished(bool ok, const QString& error);

private:
    struct Pending {
        QString id;
        RunnerSpec spec;
    };
    void ask(const RunnerSpec& spec, bool release);
    void answer(QNetworkReply* reply, const Pending& pending);
    void finishPass();
    void save() const;

    QNetworkAccessManager* m_net = nullptr;
    QHash<QString, Entry> m_entries;
    int m_outstanding = 0;
    bool m_anyFailed = false;
    QString m_firstError;
    QDateTime m_checkedAt;
    QString m_quietError;
    bool m_simulated = false;
};
