#include "RunnerCatalog.h"

#include "Paths.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTimer>

#include <deque>
#include <utility>

QByteArray runnerCatalogBuiltIn(); // generated from runners/catalog.json (launcher/cmake/EmbedFile.cmake)

namespace {

// A fetch that hangs or trickles must not leave the page saying "Fetching" forever, and a catalog is a
// few hundred KB: anything far past that is not one.
constexpr int kTimeoutMs = 15000;
constexpr qint64 kMaxBytes = 4 * 1024 * 1024;

const QRegularExpression& pattern(const char* re)
{
    static QHash<const char*, QRegularExpression> cache;
    auto it = cache.find(re);
    if (it == cache.end())
        it = cache.insert(re, QRegularExpression(QString::fromLatin1(re)));
    return *it;
}

bool matches(const char* re, const QString& s) { return pattern(re).match(s).hasMatch(); }

constexpr const char* kId = "^[a-z0-9][a-z0-9-]{0,63}$";
constexpr const char* kSha256 = "^[0-9a-f]{64}$";
constexpr const char* kCommit = "^[0-9a-f]{40}$";
constexpr const char* kRepo = "^[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$";
constexpr const char* kTag = "^[0-9A-Za-z][0-9A-Za-z._+-]{0,63}$";
constexpr const char* kAsset = "^[0-9A-Za-z][0-9A-Za-z._+-]{0,127}$";
constexpr const char* kVariable = "^[A-Za-z_][A-Za-z0-9_]*$";
constexpr const char* kConfigKey = "^[A-Za-z0-9_.-]+$";
constexpr const char* kFileKey = "^[A-Za-z0-9_-]+(\\.[A-Za-z0-9_-]+)+$";
constexpr const char* kPluginExtension = "^[a-z0-9]{1,8}$";
constexpr const char* kWinetricksVerb = "^[a-z0-9_]{1,64}$";
const QStringList kToolchains = {QStringLiteral("git"), QStringLiteral("msvc"), QStringLiteral("rust"), QStringLiteral("cmake"), QStringLiteral("ninja")};

bool isHttps(const QString& url)
{
    const QUrl u(url, QUrl::StrictMode);
    return u.isValid() && u.scheme() == QLatin1String("https") && !u.host().isEmpty();
}

// A path inside an install or a checkout: relative, and never out of it.
bool isInside(const QString& path)
{
    if (path.isEmpty() || path.startsWith(QLatin1Char('/')) || path.startsWith(QLatin1Char('\\')) || QDir::isAbsolutePath(path)
        || (path.size() > 1 && path.at(1) == QLatin1Char(':')))
        return false;
    for (const QString& part : path.split(QRegularExpression(QStringLiteral("[/\\\\]"))))
        if (part == QLatin1String(".."))
            return false;
    return true;
}

// Reads one entry's fields by type, noting the first problem: a field of the wrong type is a problem,
// one that is missing takes the default, and fields it does not know are left alone (a newer catalog
// of the same schemaVersion may add optional ones).
class Reader {
public:
    explicit Reader(const QJsonObject& o, QString prefix = {})
        : m_o(o)
        , m_prefix(std::move(prefix))
    {
    }
    QString problem() const { return m_problem; }
    void fail(const QString& why)
    {
        if (m_problem.isEmpty())
            m_problem = why;
    }
    void failField(const QString& key, const QString& why) { fail(m_prefix + key + QLatin1Char(' ') + why); }
    bool has(const char* key) const { return m_o.contains(QLatin1String(key)); }

    QString str(const char* key, bool required = false)
    {
        const QJsonValue v = m_o.value(QLatin1String(key));
        if (v.isUndefined()) {
            if (required)
                failField(QLatin1String(key), QStringLiteral("is missing"));
            return {};
        }
        if (!v.isString()) {
            failField(QLatin1String(key), QStringLiteral("is not a string"));
            return {};
        }
        if (required && v.toString().isEmpty())
            failField(QLatin1String(key), QStringLiteral("is empty"));
        return v.toString();
    }
    QString str(const char* key, const char* re, const QString& what)
    {
        const QString s = str(key);
        if (!s.isEmpty() && !matches(re, s))
            failField(QLatin1String(key), what);
        return s;
    }
    bool flag(const char* key, bool fallback = false)
    {
        const QJsonValue v = m_o.value(QLatin1String(key));
        if (v.isUndefined())
            return fallback;
        if (!v.isBool())
            failField(QLatin1String(key), QStringLiteral("is not true or false"));
        return v.toBool(fallback);
    }
    qint64 integer(const char* key, qint64 fallback, qint64 max)
    {
        const QJsonValue v = m_o.value(QLatin1String(key));
        if (v.isUndefined())
            return fallback;
        const double d = v.toDouble(-1);
        if (!v.isDouble() || d < 0 || d > double(max) || d != double(qint64(d))) {
            failField(QLatin1String(key), QStringLiteral("is not a whole number from 0 to %1").arg(max));
            return fallback;
        }
        return qint64(d);
    }
    QStringList list(const char* key)
    {
        const QJsonValue v = m_o.value(QLatin1String(key));
        if (v.isUndefined())
            return {};
        return strings(v, QLatin1String(key));
    }
    QStringList strings(const QJsonValue& v, const QString& key)
    {
        QStringList out;
        if (!v.isArray()) {
            failField(key, QStringLiteral("is not a list of strings"));
            return out;
        }
        for (const QJsonValue& s : v.toArray()) {
            if (!s.isString()) {
                failField(key, QStringLiteral("is not a list of strings"));
                return {};
            }
            out << s.toString();
        }
        return out;
    }
    QJsonArray array(const char* key)
    {
        const QJsonValue v = m_o.value(QLatin1String(key));
        if (!v.isUndefined() && !v.isArray())
            failField(QLatin1String(key), QStringLiteral("is not a list"));
        return v.toArray();
    }
    QJsonObject object(const char* key)
    {
        const QJsonValue v = m_o.value(QLatin1String(key));
        if (!v.isUndefined() && !v.isObject())
            failField(QLatin1String(key), QStringLiteral("is not an object"));
        return v.toObject();
    }
    // ["NAME=value", ...], in order
    QList<QPair<QString, QString>> environment(const char* key)
    {
        QList<QPair<QString, QString>> out;
        for (const QString& line : list(key)) {
            const int eq = line.indexOf(QLatin1Char('='));
            if (eq <= 0 || !matches(kVariable, line.left(eq))) {
                failField(QLatin1String(key), QStringLiteral("holds \"%1\", which is not NAME=value").arg(line));
                continue;
            }
            out << qMakePair(line.left(eq), line.mid(eq + 1));
        }
        return out;
    }
    // {"path": "sha256", ...}
    QList<QPair<QString, QString>> map(const char* key)
    {
        QList<QPair<QString, QString>> out;
        const QJsonObject o = object(key);
        for (auto it = o.begin(); it != o.end(); ++it) {
            if (!it.value().isString())
                failField(QLatin1String(key) + QLatin1Char('.') + it.key(), QStringLiteral("is not a string"));
            out << qMakePair(it.key(), it.value().toString());
        }
        return out;
    }
    // [{"from": ..., "to": ...}]: both inside the install
    QList<QPair<QString, QString>> fromTo(const char* key)
    {
        QList<QPair<QString, QString>> out;
        for (const QJsonValue& v : array(key)) {
            Reader r(v.toObject(), QLatin1String(key) + QStringLiteral("[]."));
            const QString from = r.str("from", true);
            const QString to = r.str("to", true);
            if (r.problem().isEmpty() && (!isInside(from) || !isInside(to)))
                r.fail(QStringLiteral("%1 names a path outside the install").arg(QLatin1String(key)));
            fail(r.problem());
            out << qMakePair(from, to);
        }
        return out;
    }
    template <typename T>
    T choice(const char* key, std::initializer_list<std::pair<const char*, T>> values, T fallback, bool required = false)
    {
        const QString s = str(key, required);
        if (s.isEmpty())
            return fallback;
        for (const auto& [name, value] : values) {
            if (s == QLatin1String(name))
                return value;
        }
        failField(QLatin1String(key), QStringLiteral("\"%1\" is not one this launcher knows").arg(s));
        return fallback;
    }

private:
    QJsonObject m_o;
    QString m_prefix;
    QString m_problem;
};

// A path the launcher writes for a runner (its config file, its cache): inside the runner's own folder
// or its install, named through the token for it ("{runnerDir}/data/victory.toml").
bool isRunnerPath(const QString& path)
{
    for (const QLatin1String root : {QLatin1String("{runnerDir}/"), QLatin1String("{installDir}/")}) {
        if (path.startsWith(root))
            return isInside(path.mid(root.size())) && !path.mid(root.size()).contains(QLatin1Char('{'));
    }
    return false;
}

quint64 gib(qint64 n) { return quint64(n) * 1024ULL * 1024ULL * 1024ULL; }

// A path under a prefix's drive_c: relative, plain names, never out of it.
bool isUnderDriveC(const QString& path) { return isInside(path) && !path.contains(QLatin1Char('{')) && !path.contains(QLatin1Char(':')); }

// The entry's "linux" block (RunnerSpec::LinuxBuild); without one the runner is not available on Linux.
// "terms": each part's name, licence, link and where it comes from
QList<RunnerSpec::Term> readTerms(Reader& r)
{
    using From = RunnerSpec::Term::From;
    QList<RunnerSpec::Term> out;
    for (const QJsonValue& v : r.array("terms")) {
        Reader t(v.toObject(), QStringLiteral("terms[]."));
        RunnerSpec::Term term{t.str("name", true), t.str("licence", true), t.str("url"),
                              t.choice("from", {{"runner", From::Runner}, {"package", From::Package}, {"fetch", From::Fetch}, {"build", From::Build}, {"runtime", From::Runtime}},
                                       From::Package, true),
                              t.str("note")};
        if (!term.url.isEmpty() && !isHttps(term.url))
            t.failField(QStringLiteral("url"), QStringLiteral("is not an https URL"));
        else if (term.unknown() != term.url.isEmpty())
            t.failField(QStringLiteral("url"), term.unknown() ? QStringLiteral("is set for an unknown licence") : QStringLiteral("is missing"));
        r.fail(t.problem());
        out << term;
    }
    return out;
}

void readLinux(Reader& r, RunnerSpec* s)
{
    RunnerSpec::LinuxBuild& l = s->linuxBuild;
    if (!r.has("linux")) {
        l.support = RunnerSpec::LinuxSupport::None;
        return;
    }
    Reader x(r.object("linux"), QStringLiteral("linux."));
    l.support = x.choice("support", {{"none", RunnerSpec::LinuxSupport::None}, {"experimental", RunnerSpec::LinuxSupport::Experimental},
                                     {"supported", RunnerSpec::LinuxSupport::Supported}},
                         RunnerSpec::LinuxSupport::None, true);
    l.note = x.str("note");
    if (l.support != RunnerSpec::LinuxSupport::Supported && l.note.isEmpty())
        x.failField(QStringLiteral("note"), QStringLiteral("must say why when support is not \"supported\""));
    l.releaseTag = x.str("releaseTag", kTag, QStringLiteral("is not a plain version tag"));
    l.assetName = x.str("assetName", kAsset, QStringLiteral("is not a plain file name"));
    l.assetSha256 = x.str("assetSha256", kSha256, QStringLiteral("is not a lowercase SHA-256"));
    l.assetUrl = x.str("assetUrl");
    if (!l.assetUrl.isEmpty() && !isHttps(QString(l.assetUrl).replace(QLatin1String("{tag}"), QStringLiteral("t"))))
        x.failField(QStringLiteral("assetUrl"), QStringLiteral("is not an https URL"));
    const int pinned = int(!l.releaseTag.isEmpty()) + int(!l.assetName.isEmpty()) + int(!l.assetSha256.isEmpty());
    if (pinned != 0 && pinned != 3)
        x.fail(QStringLiteral("linux names releaseTag, assetName and assetSha256 together, or none of them"));
    if (pinned == 3 && s->install != RunnerSpec::Install::ReleaseAsset)
        x.fail(QStringLiteral("linux pins a release asset for a runner that is not installed from one"));
    if (pinned == 3 && l.assetUrl.isEmpty() && s->repo.isEmpty()
        && std::none_of(s->mirrors.cbegin(), s->mirrors.cend(), [](const RunnerSpec::Mirror& m) { return !m.repo.isEmpty(); }))
        x.fail(QStringLiteral("linux pins an asset with no repo or assetUrl to download it from"));
    if (!l.assetUrl.isEmpty() && pinned == 0)
        x.failField(QStringLiteral("assetUrl"), QStringLiteral("is set without a Linux pin"));
    l.executable = x.str("executable");
    if (!l.executable.isEmpty() && !isInside(l.executable))
        x.failField(QStringLiteral("executable"), QStringLiteral("is outside the install"));
    l.fileSha256 = x.map("fileSha256");
    for (const auto& [file, sha] : std::as_const(l.fileSha256)) {
        if (!isInside(file) || !matches(kSha256, sha))
            x.failField(QStringLiteral("fileSha256"), QStringLiteral("must map paths inside the asset to lowercase SHA-256s"));
    }
    for (const QString& vendor : x.list("recommendFor")) {
        if (vendor == QLatin1String("nvidia"))
            l.recommendFor << RunnerSpec::Vendor::Nvidia;
        else if (vendor == QLatin1String("amd"))
            l.recommendFor << RunnerSpec::Vendor::Amd;
        else
            x.failField(QStringLiteral("recommendFor"), QStringLiteral("holds \"%1\", which is not amd or nvidia").arg(vendor));
    }
    if (!l.recommendFor.isEmpty() && l.support != RunnerSpec::LinuxSupport::Supported)
        x.failField(QStringLiteral("recommendFor"), QStringLiteral("is set on a runner that is not supported on Linux"));
    if (x.has("wine")) {
        Reader w(x.object("wine"), QStringLiteral("linux.wine."));
        l.winetricks = w.list("winetricks");
        for (const QString& verb : std::as_const(l.winetricks)) {
            if (!matches(kWinetricksVerb, verb))
                w.failField(QStringLiteral("winetricks"), QStringLiteral("holds \"%1\", which is not a winetricks verb").arg(verb));
        }
        for (const QJsonValue& v : w.array("prefixFiles")) {
            Reader f(v.toObject(), QStringLiteral("linux.wine.prefixFiles[]."));
            RunnerSpec::LinuxBuild::PrefixFile file{f.str("url", true), f.str("sha256", kSha256, QStringLiteral("is not a lowercase SHA-256")),
                                                    f.str("cabMember", kAsset, QStringLiteral("is not a plain file name")), f.str("to", true), f.list("replaces")};
            if (file.sha256.isEmpty())
                f.failField(QStringLiteral("sha256"), QStringLiteral("is missing"));
            if (!file.url.isEmpty() && !isHttps(file.url))
                f.failField(QStringLiteral("url"), QStringLiteral("is not an https URL"));
            if (!file.to.isEmpty() && !isUnderDriveC(file.to))
                f.failField(QStringLiteral("to"), QStringLiteral("is not a path under the prefix's drive_c"));
            for (const QString& sha : std::as_const(file.replaces)) {
                if (!matches(kSha256, sha))
                    f.failField(QStringLiteral("replaces"), QStringLiteral("holds \"%1\", which is not a lowercase SHA-256").arg(sha));
            }
            w.fail(f.problem());
            l.prefixFiles << file;
        }
        l.environment = w.environment("environment");
        l.nvidiaEnvironment = w.environment("nvidiaEnvironment");
        l.amdEnvironment = w.environment("amdEnvironment");
        static const QStringList own{QStringLiteral("WINEPREFIX"), QStringLiteral("STEAM_COMPAT_DATA_PATH"), QStringLiteral("STEAM_COMPAT_CLIENT_INSTALL_PATH"),
                                     QStringLiteral("PROTONPATH"), QStringLiteral("GAMEID"), QStringLiteral("XSEMU_TREE")};
        for (const auto& [field, entries] : {std::pair{"environment", &l.environment}, std::pair{"nvidiaEnvironment", &l.nvidiaEnvironment},
                                             std::pair{"amdEnvironment", &l.amdEnvironment}}) {
            for (const auto& entry : std::as_const(*entries)) {
                if (own.contains(entry.first))
                    w.failField(QLatin1String(field), QStringLiteral("sets %1, which the launcher sets for the runner's prefix").arg(entry.first));
            }
        }
        l.skipSetup = w.list("skipSetup");
        for (const QString& key : std::as_const(l.skipSetup)) {
            if (std::none_of(s->setup.cbegin(), s->setup.cend(), [&key](const RunnerSpec::SetupStep& st) { return st.key == key; }))
                w.failField(QStringLiteral("skipSetup"), QStringLiteral("names %1, which is not one of its setup steps").arg(key));
        }
        x.fail(w.problem());
    }
    r.fail(x.problem());
}

// One entry as a RunnerSpec, or why it cannot be used.
QString readRunner(const QJsonObject& o, RunnerSpec* out)
{
    Reader r(o);
    RunnerSpec s;
    s.id = r.str("id", true);
    if (!s.id.isEmpty() && !matches(kId, s.id))
        r.failField(QStringLiteral("id"), QStringLiteral("is not lowercase letters, digits and dashes"));
    s.name = r.str("name", true);
    s.author = r.str("author");
    s.forge = r.str("forge");
    if (!s.forge.isEmpty() && !isHttps(s.forge))
        r.failField(QStringLiteral("forge"), QStringLiteral("is not an https URL"));
    s.repo = r.str("repo", kRepo, QStringLiteral("is not owner/name"));
    if (!s.forge.isEmpty() && s.repo.isEmpty())
        r.fail(QStringLiteral("forge names no repo on it"));
    {
        // a kind this launcher does not know yet is a website: its label still says where it is from
        Reader src(r.object("source"), QStringLiteral("source."));
        const QString kind = src.str("kind");
        s.source.kind = kind == QLatin1String("github")    ? RunnerSpec::Source::Kind::GitHub
                        : kind == QLatin1String("fluxer")  ? RunnerSpec::Source::Kind::Fluxer
                        : kind == QLatin1String("discord") ? RunnerSpec::Source::Kind::Discord
                        : kind.isEmpty()                   ? RunnerSpec::Source::Kind::None
                                                           : RunnerSpec::Source::Kind::Website;
        s.source.label = src.str("label");
        s.source.url = src.str("url");
        if (!s.source.url.isEmpty() && !isHttps(s.source.url))
            src.failField(QStringLiteral("url"), QStringLiteral("is not an https URL"));
        if (s.source.kind != RunnerSpec::Source::Kind::None && s.source.label.isEmpty())
            src.fail(QStringLiteral("source names no label"));
        r.fail(src.problem());
        // an entry from before "source" said where its repository is, and that is where it is from
        if (s.source.kind == RunnerSpec::Source::Kind::None && !s.repo.isEmpty()) {
            s.source = s.forge.isEmpty() ? RunnerSpec::Source{RunnerSpec::Source::Kind::GitHub, QStringLiteral("GitHub"), s.repoUrl()}
                                         : RunnerSpec::Source{RunnerSpec::Source::Kind::Website, s.forgeName(), s.repoUrl()};
        }
    }
    s.summary = r.str("summary", true);
    s.badge = r.str("badge");
    s.licence = r.str("licence", true);
    s.terms = readTerms(r);
    s.note = r.str("note");
    s.disclaimer = r.str("disclaimer");
    s.replacedBy = r.str("replacedBy");
    s.withdrawn = r.str("withdrawn");
    if (!s.withdrawn.isEmpty() && !s.replacedBy.isEmpty())
        r.failField(QStringLiteral("withdrawn"), QStringLiteral("is set on a replaced runner, whose replacement says where it went"));
    s.consoleOnly = r.choice<QString>("consoleOnly", {{"anaconda", QStringLiteral("anaconda")}, {"lockhart", QStringLiteral("lockhart")}}, {});
    s.recommendFor = r.choice("recommendFor", {{"amd", RunnerSpec::Vendor::Amd}, {"nvidia", RunnerSpec::Vendor::Nvidia}}, RunnerSpec::Vendor::Any);
    s.recommendWhy = r.str("recommendWhy");
    s.recommendMinRamBytes = gib(r.integer("recommendMinRamGiB", 0, 4096));
    s.recommendMinVramBytes = gib(r.integer("recommendMinVramGiB", 0, 4096));
    s.recommendMaxVramBytes = gib(r.integer("recommendMaxVramGiB", 0, 4096));
    s.recommendNeedsMeshShaders = r.flag("recommendNeedsMeshShaders");
    s.recommendNeedsGpuUploadHeaps = r.flag("recommendNeedsGpuUploadHeaps");

    s.install = r.choice("install", {{"release", RunnerSpec::Install::ReleaseAsset}, {"source", RunnerSpec::Install::BuildFromSource}},
                         RunnerSpec::Install::BuiltIn, true);
    s.releaseTag = r.str("releaseTag", kTag, QStringLiteral("is not a plain version tag"));
    s.assetName = r.str("assetName", kAsset, QStringLiteral("is not a plain file name"));
    s.assetSha256 = r.str("assetSha256", kSha256, QStringLiteral("is not a lowercase SHA-256"));
    s.assetUrl = r.str("assetUrl");
    if (!s.assetUrl.isEmpty() && !isHttps(QString(s.assetUrl).replace(QLatin1String("{tag}"), QStringLiteral("t"))))
        r.failField(QStringLiteral("assetUrl"), QStringLiteral("is not an https URL"));
    s.fileSha256 = r.map("fileSha256");
    for (const auto& [file, sha] : std::as_const(s.fileSha256)) {
        if (!isInside(file) || !matches(kSha256, sha))
            r.failField(QStringLiteral("fileSha256"), QStringLiteral("must map paths inside the asset to lowercase SHA-256s"));
    }
    s.copyFiles = r.fromTo("copyFiles");
    s.commit = r.str("commit", kCommit, QStringLiteral("is not a full commit id"));
    s.tree = r.str("tree", kCommit, QStringLiteral("is not a full tree id"));
    s.remotes = r.list("remotes");
    for (const QString& remote : std::as_const(s.remotes)) {
        if (!isHttps(remote))
            r.failField(QStringLiteral("remotes"), QStringLiteral("holds %1, which is not an https URL").arg(remote));
    }
    for (const QJsonValue& v : r.array("mirrors")) {
        if (!v.isObject()) {
            r.failField(QStringLiteral("mirrors"), QStringLiteral("is not a list of objects"));
            break;
        }
        Reader m(v.toObject(), QStringLiteral("mirrors[]."));
        RunnerSpec::Mirror mirror;
        mirror.forge = m.str("forge");
        if (!mirror.forge.isEmpty() && !isHttps(mirror.forge))
            m.failField(QStringLiteral("forge"), QStringLiteral("is not an https URL"));
        mirror.repo = m.str("repo", kRepo, QStringLiteral("is not owner/name"));
        mirror.assetUrl = m.str("assetUrl");
        if (!mirror.assetUrl.isEmpty() && !isHttps(QString(mirror.assetUrl).replace(QLatin1String("{tag}"), QStringLiteral("t"))))
            m.failField(QStringLiteral("assetUrl"), QStringLiteral("is not an https URL"));
        if (m.problem().isEmpty() && mirror.repo.isEmpty() && (!mirror.forge.isEmpty() || mirror.assetUrl.isEmpty()))
            m.fail(QStringLiteral("a mirror needs a repo, or an assetUrl alone"));
        r.fail(m.problem());
        s.mirrors << mirror;
    }
    s.toolchains = r.list("toolchains");
    for (const QString& tool : std::as_const(s.toolchains)) {
        if (!kToolchains.contains(tool))
            r.failField(QStringLiteral("toolchains"), QStringLiteral("names %1, which this launcher cannot set up").arg(tool));
    }
    for (const QJsonValue& v : r.array("fetches")) {
        Reader f(v.toObject(), QStringLiteral("fetches[]."));
        RunnerSpec::Fetch fetch{f.str("url", true), f.str("sha256", kSha256, QStringLiteral("is not a lowercase SHA-256")), f.str("to", true), f.str("member"),
                                f.str("archiveSha256", kSha256, QStringLiteral("is not a lowercase SHA-256"))};
        if (fetch.sha256.isEmpty())
            f.failField(QStringLiteral("sha256"), QStringLiteral("is missing"));
        if (!fetch.member.isEmpty() && !isInside(fetch.member))
            f.failField(QStringLiteral("member"), QStringLiteral("is not a path inside the archive"));
        if (fetch.member.isEmpty() != fetch.archiveSha256.isEmpty())
            f.failField(QStringLiteral("archiveSha256"), fetch.member.isEmpty() ? QStringLiteral("is set without a member") : QStringLiteral("is missing for the member"));
        if (!fetch.url.isEmpty() && !isHttps(fetch.url))
            f.failField(QStringLiteral("url"), QStringLiteral("is not an https URL"));
        if (!fetch.to.isEmpty() && !isInside(fetch.to))
            f.failField(QStringLiteral("to"), QStringLiteral("is outside the checkout"));
        r.fail(f.problem());
        s.fetches << fetch;
    }
    for (const QJsonValue& v : r.array("buildSteps")) {
        const QStringList step = r.strings(v, QStringLiteral("buildSteps[]"));
        if (step.isEmpty())
            r.failField(QStringLiteral("buildSteps"), QStringLiteral("holds an empty step"));
        s.buildSteps << step;
    }
    s.artifacts = r.fromTo("artifacts");
    s.buildNote = r.str("buildNote");
    s.executable = r.str("executable", true);
    if (!s.executable.isEmpty() && !isInside(s.executable))
        r.failField(QStringLiteral("executable"), QStringLiteral("is outside the install"));
    s.runtimeFile = r.str("runtimeFile");
    if (!s.runtimeFile.isEmpty() && !isInside(s.runtimeFile))
        r.failField(QStringLiteral("runtimeFile"), QStringLiteral("is outside the install"));
    s.runtimeHint = r.str("runtimeHint");
    s.runtimeFetchArgs = r.list("runtimeFetchArgs");
    s.runtimeFetchFromNuget = r.flag("runtimeFetchFromNuget");
    s.launchArgs = r.list("launchArgs");
    s.environment = r.environment("environment");
    s.clearEnvironment = r.list("clearEnvironment");
    for (const QJsonValue& v : r.array("options")) {
        Reader op(v.toObject(), QStringLiteral("options[]."));
        RunnerSpec::Option option;
        option.key = op.str("key", true);
        option.label = op.str("label", true);
        option.description = op.str("description");
        option.category = SettingCategories::fromName(op.str("category"));
        if (!op.has("on"))
            op.failField(QStringLiteral("on"), QStringLiteral("is missing"));
        option.on = op.flag("on");
        option.environment = op.environment("environment");
        option.arguments = op.list("arguments");
        option.offArguments = op.list("offArguments");
        r.fail(op.problem());
        s.options << option;
    }
    for (const QJsonValue& v : r.array("settings")) {
        Reader st(v.toObject(), QStringLiteral("settings[]."));
        RunnerSpec::Setting setting;
        setting.key = st.str("key", true);
        setting.label = st.str("label", true);
        setting.description = st.str("description");
        setting.category = SettingCategories::fromName(st.str("category"));
        setting.variable = st.str("variable");
        setting.arguments = st.list("arguments");
        setting.runnerArguments = st.list("runnerArguments");
        setting.file = st.str("file");
        setting.fileKey = st.str("fileKey");
        if (setting.file.isEmpty() != setting.fileKey.isEmpty())
            st.fail(QStringLiteral("settings[] names file and fileKey together, or neither"));
        if (!setting.file.isEmpty() && !isRunnerPath(setting.file))
            st.failField(QStringLiteral("file"), QStringLiteral("is not inside {runnerDir}/ or {installDir}/"));
        if (!setting.fileKey.isEmpty() && !matches(kFileKey, setting.fileKey))
            st.failField(QStringLiteral("fileKey"), QStringLiteral("is not a table and a key, each of letters, digits, _ and -"));
        if (!setting.file.isEmpty() && (!setting.variable.isEmpty() || !setting.arguments.isEmpty() || !setting.runnerArguments.isEmpty()))
            st.fail(QStringLiteral("settings[] sets a file key and also a variable or arguments"));
        const QJsonArray choices = st.array("choices");
        if (choices.size() < 2)
            st.failField(QStringLiteral("choices"), QStringLiteral("needs the default and at least one more"));
        for (const QJsonValue& c : choices) {
            Reader ch(c.toObject(), QStringLiteral("settings[].choices[]."));
            setting.labels << ch.str("label", true);
            if (!ch.has("value"))
                ch.failField(QStringLiteral("value"), QStringLiteral("is missing"));
            setting.values << ch.str("value");
            if (!setting.file.isEmpty() && (setting.values.last().contains(QLatin1Char('\n')) || setting.values.last().contains(QLatin1Char('\r'))))
                ch.failField(QStringLiteral("value"), QStringLiteral("is more than one line, which a file key cannot hold"));
            st.fail(ch.problem());
        }
        r.fail(st.problem());
        s.settings << setting;
    }
    for (const QJsonValue& v : r.array("setup")) {
        Reader st(v.toObject(), QStringLiteral("setup[]."));
        RunnerSpec::SetupStep step;
        step.key = st.str("key", true);
        step.label = st.str("label", true);
        step.description = st.str("description");
        step.action = st.str("action", true);
        step.gpu = st.choice("gpu", {{"amd", RunnerSpec::Vendor::Amd}, {"nvidia", RunnerSpec::Vendor::Nvidia}}, RunnerSpec::Vendor::Any);
        step.program = st.str("program");
        if (!step.program.isEmpty() && !isInside(step.program))
            st.failField(QStringLiteral("program"), QStringLiteral("is outside the install"));
        const auto command = [&st](const char* key, bool required) -> std::optional<RunnerSpec::SetupStep::Command> {
            if (!st.has(key)) {
                if (required)
                    st.failField(QLatin1String(key), QStringLiteral("is missing"));
                return std::nullopt;
            }
            Reader c(st.object(key), QStringLiteral("setup[].%1.").arg(QLatin1String(key)));
            RunnerSpec::SetupStep::Command cmd;
            cmd.args = c.list("args");
            const QJsonObject codes = c.object("exitCodes");
            if (codes.isEmpty())
                c.failField(QStringLiteral("exitCodes"), QStringLiteral("is missing"));
            for (auto it = codes.begin(); it != codes.end(); ++it) {
                bool number = false;
                const int code = it.key().toInt(&number);
                const QString meaning = it.value().toString();
                static const QHash<QString, RunnerSpec::SetupStep::Outcome> outcomes = {
                    {QStringLiteral("done"), RunnerSpec::SetupStep::Outcome::Done},
                    {QStringLiteral("notDone"), RunnerSpec::SetupStep::Outcome::NotDone},
                    {QStringLiteral("needsAdmin"), RunnerSpec::SetupStep::Outcome::NeedsAdmin},
                    {QStringLiteral("failed"), RunnerSpec::SetupStep::Outcome::Failed},
                    {QStringLiteral("notApplicable"), RunnerSpec::SetupStep::Outcome::NotApplicable}};
                if (!number || !outcomes.contains(meaning))
                    c.failField(QStringLiteral("exitCodes"), QStringLiteral("holds \"%1\": \"%2\", which is not an exit code and an outcome this launcher knows").arg(it.key(), meaning));
                else
                    cmd.exitCodes.insert(code, outcomes.value(meaning));
            }
            st.fail(c.problem());
            return cmd;
        };
        step.check = command("check", false);
        step.apply = command("apply", true).value_or(RunnerSpec::SetupStep::Command{});
        step.undo = command("undo", false);
        step.undoAction = st.str("undoAction");
        if (step.undo.has_value() != !step.undoAction.isEmpty())
            st.fail(QStringLiteral("setup[] names undo and undoAction together, or neither"));
        step.elevate = st.choice("elevate", {{"never", RunnerSpec::SetupStep::Elevate::Never}, {"needsAdmin", RunnerSpec::SetupStep::Elevate::NeedsAdmin},
                                             {"always", RunnerSpec::SetupStep::Elevate::Always}},
                                 RunnerSpec::SetupStep::Elevate::Never);
        step.checkEveryPlay = st.flag("checkEveryPlay");
        step.state = st.list("state");
        for (const QString& file : std::as_const(step.state)) {
            if (!isInside(file))
                st.failField(QStringLiteral("state"), QStringLiteral("names %1, which is outside the install").arg(file));
        }
        for (const RunnerSpec::SetupStep& other : std::as_const(s.setup)) {
            if (other.key == step.key)
                st.failField(QStringLiteral("key"), QStringLiteral("is used by another step"));
        }
        r.fail(st.problem());
        s.setup << step;
    }
    for (const QJsonValue& v : r.array("keys")) {
        Reader k(v.toObject(), QStringLiteral("keys[]."));
        s.keys << RunnerSpec::GameKey{k.str("keys", true), k.str("action", true)};
        r.fail(k.problem());
    }
    for (const QJsonValue& v : r.array("precache")) {
        Reader p(v.toObject(), QStringLiteral("precache[]."));
        RunnerSpec::PrecacheStep step;
        step.label = p.str("label");
        if (!p.has("args"))
            p.failField(QStringLiteral("args"), QStringLiteral("is missing"));
        step.args = p.list("args");
        step.rebuildArgs = p.list("rebuildArgs");
        step.parser = p.str("parser", true);
        step.check = p.flag("check");
        step.cancel = p.choice("cancel", {{"kill", RunnerSpec::PrecacheCancel::Kill}, {"closeStdin", RunnerSpec::PrecacheCancel::CloseStdin}},
                               RunnerSpec::PrecacheCancel::Kill);
        step.needs = p.list("needs");
        step.nothingNote = p.str("nothingNote");
        r.fail(p.problem());
        s.precache << step;
    }
    s.precacheMethod = r.str("precacheMethod");
    s.precacheNote = r.str("precacheNote");
    s.cacheDir = r.str("cacheDir");
    if (!s.cacheDir.isEmpty() && !isRunnerPath(s.cacheDir))
        r.failField(QStringLiteral("cacheDir"), QStringLiteral("is not inside {runnerDir}/ or {installDir}/"));
    s.brokenVersions = r.list("brokenVersions");
    if (s.brokenVersions.contains(QString()))
        r.failField(QStringLiteral("brokenVersions"), QStringLiteral("has an empty version"));
    else if (s.isBrokenVersion(s.pinnedVersion()))
        r.failField(QStringLiteral("brokenVersions"), QStringLiteral("names the pinned version"));
    else if (!s.brokenVersions.isEmpty() && !s.replacedBy.isEmpty())
        r.failField(QStringLiteral("brokenVersions"), QStringLiteral("is set on a replaced runner, which has no update to offer"));
    s.supersededVersions = r.list("supersededVersions");
    if (s.supersededVersions.contains(QString()))
        r.failField(QStringLiteral("supersededVersions"), QStringLiteral("has an empty version"));
    else if (s.isSupersededVersion(s.pinnedVersion()))
        r.failField(QStringLiteral("supersededVersions"), QStringLiteral("names the pinned version"));
    s.clearOnVersionChange = r.list("clearOnVersionChange");
    for (const QString& folder : s.clearOnVersionChange) {
        // a folder below the runner's own or its install, every name plain (RunnerSpec::isPlainFolder):
        // no short name, stream, trailing dot or "." that could name the install another way
        if (!RunnerSpec::isPlainFolder(folder))
            r.failField(QStringLiteral("clearOnVersionChange"), QStringLiteral("names %1, which is not a folder inside {runnerDir}/ or {installDir}/").arg(folder));
    }
    s.configFile = r.str("configFile");
    if (!s.configFile.isEmpty() && !isRunnerPath(s.configFile))
        r.failField(QStringLiteral("configFile"), QStringLiteral("is not inside {runnerDir}/ or {installDir}/"));
    for (const QJsonValue& v : r.array("configPaths")) {
        Reader c(v.toObject(), QStringLiteral("configPaths[]."));
        RunnerSpec::ConfigPath path{c.str("key", true), c.str("value"), c.flag("create")};
        if (!path.key.isEmpty() && !matches(kConfigKey, path.key))
            c.failField(QStringLiteral("key"), QStringLiteral("is not letters, digits, _ . and -"));
        // the game's own folder may be named, never made; anything else the launcher writes is the runner's
        if (path.value != QLatin1String("{gameDir}") && path.value != QLatin1String("{gameExeDir}") && !isRunnerPath(path.value))
            c.failField(QStringLiteral("value"), QStringLiteral("is not {gameDir}, {gameExeDir}, or inside {runnerDir}/ or {installDir}/"));
        else if (path.create && !isRunnerPath(path.value))
            c.failField(QStringLiteral("create"), QStringLiteral("may only make a folder inside the runner's own"));
        s.configPaths << path;
        r.fail(c.problem());
    }
    for (const QJsonValue& v : r.array("carrySettings")) {
        Reader c(v.toObject(), QStringLiteral("carrySettings[]."));
        RunnerSpec::SettingsCarry carry{c.str("fromRunner", true), c.str("fromFile", true), c.str("toFile", true), c.str("oldPrefix"), c.str("newPrefix")};
        if (!carry.fromRunner.isEmpty() && !matches(kId, carry.fromRunner))
            c.failField(QStringLiteral("fromRunner"), QStringLiteral("is not a runner id"));
        if (c.problem().isEmpty() && (!isInside(carry.fromFile) || !isInside(carry.toFile)))
            c.fail(QStringLiteral("carrySettings names a file outside the runner's folder"));
        r.fail(c.problem());
        s.carrySettings << carry;
    }
    if (r.has("mods")) {
        Reader m(r.object("mods"), QStringLiteral("mods."));
        s.mods.gameFiles = m.choice("gameFiles", {{"linkedFolder", true}}, false);
        s.mods.note = m.str("note");
        if (m.has("plugins")) {
            Reader p(m.object("plugins"), QStringLiteral("mods.plugins."));
            s.mods.pluginsInto = p.str("into", true);
            // a folder the runner owns: every plugin copied there is taken out after the run
            if (!s.mods.pluginsInto.isEmpty() && !isRunnerPath(s.mods.pluginsInto))
                p.failField(QStringLiteral("into"), QStringLiteral("is not inside {runnerDir}/ or {installDir}/"));
            s.mods.pluginExtensions = p.list("extensions");
            if (s.mods.pluginExtensions.isEmpty())
                p.failField(QStringLiteral("extensions"), QStringLiteral("is missing or empty"));
            for (const QString& ext : std::as_const(s.mods.pluginExtensions)) {
                if (!matches(kPluginExtension, ext))
                    p.failField(QStringLiteral("extensions"), QStringLiteral("holds \"%1\", which is not a lowercase extension without its dot").arg(ext));
            }
            m.fail(p.problem());
        }
        if (!s.mods.loadsMods())
            m.fail(QStringLiteral("mods names neither gameFiles nor plugins"));
        r.fail(m.problem());
    }
    s.windowReadyLine = r.str("windowReadyLine");
    s.stop = r.choice("stop", {{"controlPipe", RunnerSpec::Stop::ControlPipe}, {"closeWindow", RunnerSpec::Stop::CloseWindow},
                               {"sysCommandClose", RunnerSpec::Stop::SysCommandClose}, {"kill", RunnerSpec::Stop::Kill}},
                      RunnerSpec::Stop::CloseWindow);
    s.stopGraceMs = int(r.integer("stopGraceMs", 5000, 600000));
    s.embed = r.choice("embed", {{"hostHandle", RunnerSpec::Embed::HostHandle}, {"reparent", RunnerSpec::Embed::Reparent}, {"docked", RunnerSpec::Embed::Docked}},
                       RunnerSpec::Embed::Docked);
    s.canPause = r.flag("canPause");
    s.canOverlay = r.flag("canOverlay");
    readLinux(r, &s);

    // what it installs from, pinned: a release asset by its SHA-256, a commit by its id, a mirrored
    // source archive by its SHA-256
    if (r.problem().isEmpty()) {
        if (s.install == RunnerSpec::Install::ReleaseAsset) {
            if (s.releaseTag.isEmpty() || s.assetName.isEmpty() || s.assetSha256.isEmpty())
                r.fail(QStringLiteral("a release runner needs releaseTag, assetName and assetSha256"));
            else if (s.assetUrl.isEmpty() && s.repo.isEmpty())
                r.fail(QStringLiteral("a release runner needs a repo or an assetUrl to download from"));
        } else if (s.commit.isEmpty()) {
            if (s.releaseTag.isEmpty() || s.assetName.isEmpty() || s.assetSha256.isEmpty() || s.assetUrl.isEmpty())
                r.fail(QStringLiteral("a source build needs a commit, or a source archive's releaseTag, assetName, assetSha256 and assetUrl"));
        } else if (s.repo.isEmpty() && s.remotes.isEmpty()) {
            r.fail(QStringLiteral("a source build from a commit needs a repo or remotes to clone"));
        }
    }
    if (!r.problem().isEmpty())
        return r.problem();
    *out = s;
    return {};
}

// The list curated() answers from, with the documents it came from. Lists replaced by a newer
// catalog are kept, so a pointer into one stays valid for the rest of the run.
struct Store {
    std::deque<QList<RunnerSpec>> lists;
    QByteArray digest; // of the document in use
    Runners::CatalogState state;
};

// The protocol Core: a program that speaks the launcher's own protocol (run, --control-pipe,
// --progress-json) and runs inside the in-game view. Players never see it: it is in the list only
// while XSEMU_EMULATOR names its program, which is how the launcher's tests and a Core in development
// reach it. It is not in the catalog: it is part of the launcher, not a runner anyone installs.
RunnerSpec protocolCore()
{
    RunnerSpec core;
    core.id = QLatin1String(Runners::kProtocolCore);
    core.name = QStringLiteral("XSEmu Core (development)");
    core.summary = QStringLiteral("The program XSEMU_EMULATOR names, run through the launcher's protocol.");
    core.repo = QStringLiteral("zortos293/xsemu");
    core.licence = QStringLiteral("GPL-3.0-or-later");
    core.install = RunnerSpec::Install::BuiltIn;
    core.precacheMethod = QStringLiteral("Built-in warm-up");
    core.stop = RunnerSpec::Stop::ControlPipe;
    core.embed = RunnerSpec::Embed::HostHandle;
    core.canPause = true;
    core.canOverlay = true;
    return core;
}

// %XSEMU_RUNNER_FEED% names a JSON file that re-pins runners, for tests and the screenshot lever:
// {"darner": {"tag": "...", "asset": "...", "sha256": "...", "url": "file:///...", "executable": "...",
//   "launchArgs": [...], "precache": [{"args": [...], "parser": "...", "check": true, "closeStdin": true}],
//   "cacheDir": "..."}, "victory-lite": {"commit": "...", "repo": "file:///...", "buildSteps": [[...]],
//   "artifacts": {"built": "in-bin"}}}
// A "repo" is on GitHub unless the entry names its "forge" too. A re-pinned runner keeps none of the
// curated mirrors; "mirrors": [{"forge": "...", "repo": "...", "url": "file:///..."}] names its own.
// Nor does it keep the curated terms, which are the real package's: "terms": [...] as the catalog
// writes them names its own.
// A re-pinned runner the catalog withdrew installs again. {"keep": true} keeps the curated pin and only lifts the Linux limit. On Linux a runner the feed names
// keeps its catalog entry as Windows has it (RunnerSpec::forLinux is not applied): a stand-in plays it.
QStringList applyFeed(QList<RunnerSpec>& list)
{
    const QString path = qEnvironmentVariable("XSEMU_RUNNER_FEED");
    if (path.isEmpty())
        return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QStringList fed;
    const QJsonObject feed = QJsonDocument::fromJson(f.readAll()).object();
    auto strings = [](const QJsonValue& v) {
        QStringList out;
        for (const QJsonValue& s : v.toArray())
            out << s.toString();
        return out;
    };
    for (RunnerSpec& r : list) {
        const QJsonObject o = feed.value(r.id).toObject();
        if (o.isEmpty() || r.shipsWithLauncher())
            continue;
        fed << r.id;
        r.linuxBuild.support = RunnerSpec::LinuxSupport::Supported;
        // The pre-cache is a capability, not part of the pin: a feed may correct it on a platform
        // where it differs ("precache": [] says the runner has none) even while it keeps the pin.
        if (o.contains(QLatin1String("precache"))) {
            r.precache.clear();
            for (const QJsonValue& step : o.value(QLatin1String("precache")).toArray()) {
                const QJsonObject st = step.toObject();
                r.precache << RunnerSpec::PrecacheStep{strings(st.value(QLatin1String("args"))), st.value(QLatin1String("parser")).toString(r.id),
                                                       st.value(QLatin1String("check")).toBool(),
                                                       st.value(QLatin1String("closeStdin")).toBool() ? RunnerSpec::PrecacheCancel::CloseStdin : RunnerSpec::PrecacheCancel::Kill};
            }
        }
        if (o.value(QLatin1String("keep")).toBool())
            continue; // the curated pin as it is, on any OS: a stand-in program plays the runner
        // a re-pinned runner installs from the feed's pin, even one the catalog withdrew
        r.withdrawn.clear();
        // the curated mirrors serve the curated pin, not this one: only the feed's own are tried
        r.mirrors.clear();
        for (const QJsonValue& m : o.value(QLatin1String("mirrors")).toArray()) {
            const QJsonObject mirror = m.toObject();
            r.mirrors << RunnerSpec::Mirror{mirror.value(QLatin1String("forge")).toString(), mirror.value(QLatin1String("repo")).toString(),
                                            mirror.value(QLatin1String("url")).toString()};
        }
        if (o.contains(QLatin1String("commit"))) {
            r.install = RunnerSpec::Install::BuildFromSource;
            r.commit = o.value(QLatin1String("commit")).toString();
            if (o.contains(QLatin1String("repo"))) {
                r.repo = o.value(QLatin1String("repo")).toString();
                r.forge = o.value(QLatin1String("forge")).toString();
            }
            r.tree = o.value(QLatin1String("tree")).toString();
            r.remotes = strings(o.value(QLatin1String("remotes")));
        } else {
            r.install = RunnerSpec::Install::ReleaseAsset;
            r.releaseTag = o.value(QLatin1String("tag")).toString();
            r.assetName = o.value(QLatin1String("asset")).toString();
            r.assetSha256 = o.value(QLatin1String("sha256")).toString().toLower();
            r.assetUrl = o.value(QLatin1String("url")).toString();
        }
        r.executable = o.value(QLatin1String("executable")).toString(r.executable);
        if (o.contains(QLatin1String("launchArgs")))
            r.launchArgs = strings(o.value(QLatin1String("launchArgs")));
        r.cacheDir = o.value(QLatin1String("cacheDir")).toString(r.cacheDir);
        r.fileSha256.clear();
        r.copyFiles.clear();
        r.fetches.clear();
        // what the curated package comes under is not what a stand-in program does: a feed names its own
        if (o.contains(QLatin1String("terms"))) {
            Reader terms(o);
            r.terms = readTerms(terms);
        } else {
            r.terms.clear();
        }
        r.toolchains.clear();
        r.environment.clear();
        r.options.clear();
        r.settings.clear();
        r.setup.clear();
        r.configFile.clear();
        r.configPaths.clear();
        if (o.contains(QLatin1String("buildSteps"))) {
            r.buildSteps.clear();
            for (const QJsonValue& step : o.value(QLatin1String("buildSteps")).toArray())
                r.buildSteps << strings(step);
        }
        if (o.contains(QLatin1String("artifacts"))) {
            r.artifacts.clear();
            const QJsonObject art = o.value(QLatin1String("artifacts")).toObject();
            for (auto it = art.begin(); it != art.end(); ++it)
                r.artifacts << qMakePair(it.key(), it.value().toString());
        }
    }
    return fed;
}

QList<RunnerSpec> assemble(const QList<RunnerSpec>& catalog)
{
    QList<RunnerSpec> list;
    if (!qEnvironmentVariable("XSEMU_EMULATOR").trimmed().isEmpty())
        list << protocolCore();
    list << catalog;
    const QStringList fed = applyFeed(list);
#ifdef Q_OS_LINUX
    // a runner the feed names is played by a stand-in program as its catalog entry is, on any OS
    for (RunnerSpec& r : list) {
        if (!r.shipsWithLauncher() && !fed.contains(r.id))
            r = r.forLinux();
    }
#else
    Q_UNUSED(fed);
#endif
    return list;
}

QByteArray digestOf(const QByteArray& document) { return QCryptographicHash::hash(document, QCryptographicHash::Sha256); }

Store& store()
{
    static Store s = [] {
        Store st;
        QByteArray document;
        const RunnerCatalog catalog = RunnerCatalog::atStart(&st.state, &document);
        st.digest = digestOf(document);
        st.lists.push_back(assemble(catalog.runners));
        return st;
    }();
    return s;
}

QString jsonError(const QByteArray& json, QJsonDocument* doc)
{
    QJsonParseError error{};
    *doc = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError)
        return QStringLiteral("it is not JSON: %1 at byte %2").arg(error.errorString()).arg(error.offset);
    if (!doc->isObject())
        return QStringLiteral("it is not a JSON object");
    return {};
}

}

RunnerCatalog RunnerCatalog::parse(const QByteArray& json)
{
    RunnerCatalog out;
    QJsonDocument doc;
    if (const QString why = jsonError(json, &doc); !why.isEmpty()) {
        out.error = why;
        return out;
    }
    const QJsonObject root = doc.object();
    const QJsonValue version = root.value(QLatin1String("schemaVersion"));
    if (!version.isDouble() || version.toDouble() != double(version.toInt())) {
        out.error = QStringLiteral("it has no schemaVersion");
        return out;
    }
    if (version.toInt() != kSchemaVersion) {
        out.error = version.toInt() > kSchemaVersion
                        ? QStringLiteral("it is schema version %1, which needs a newer launcher").arg(version.toInt())
                        : QStringLiteral("it is schema version %1, which this launcher no longer reads").arg(version.toInt());
        return out;
    }
    if (!root.value(QLatin1String("runners")).isArray()) {
        out.error = QStringLiteral("it has no runners list");
        return out;
    }
    const QJsonArray runners = root.value(QLatin1String("runners")).toArray();
    QSet<QString> ids;
    for (int i = 0; i < runners.size(); ++i) {
        const QJsonObject entry = runners.at(i).toObject();
        const QString named = entry.value(QLatin1String("id")).toString();
        const QString label = named.isEmpty() ? QStringLiteral("entry %1").arg(i + 1) : named;
        const auto skip = [&](const QString& why) {
            out.skipped << QStringLiteral("%1: %2").arg(label, why);
            if (!named.isEmpty() && !ids.contains(named)) {
                out.skippedIds << named;
                out.order << named;
                ids.insert(named);
            }
        };
        if (!runners.at(i).isObject()) {
            skip(QStringLiteral("it is not an object"));
            continue;
        }
        if (ids.contains(named)) {
            out.skipped << QStringLiteral("%1: the id is taken").arg(label);
            continue;
        }
        // the protocol Core's id, and the ids the launcher gives runners a player adds
        if (named == QLatin1String(Runners::kProtocolCore) || named.startsWith(QLatin1String("custom-"))) {
            out.skipped << QStringLiteral("%1: the id is the launcher's own").arg(label);
            continue;
        }
        RunnerSpec spec;
        if (const QString why = readRunner(entry, &spec); !why.isEmpty()) {
            skip(why);
            continue;
        }
        ids.insert(spec.id);
        out.order << spec.id;
        out.runners << spec;
    }
    // a catalog with nothing this launcher can use would take every runner away: it is not used
    if (out.runners.isEmpty()) {
        out.error = runners.isEmpty() ? QStringLiteral("it lists no runners")
                                      : QStringLiteral("none of its %1 entries can be used (%2)").arg(runners.size()).arg(out.skipped.value(0));
        out.runners.clear();
    }
    return out;
}

QByteArray RunnerCatalog::builtIn() { return runnerCatalogBuiltIn(); }

QList<RunnerSpec> RunnerCatalog::withFallback(const QList<RunnerSpec>& previous) const
{
    QList<RunnerSpec> out;
    for (const QString& id : order) {
        const QList<RunnerSpec>& from = skippedIds.contains(id) ? previous : runners;
        for (const RunnerSpec& r : from) {
            if (r.id == id) {
                out << r;
                break;
            }
        }
    }
    return out;
}

// next to the saved copy: the digest of the built-in list it was saved under
static QString builtInStampPath() { return RunnerCatalog::cachePath() + QStringLiteral(".builtin"); }

static QByteArray builtInStamp() { return QCryptographicHash::hash(RunnerCatalog::builtIn(), QCryptographicHash::Sha256).toHex(); }

bool RunnerCatalog::save(const QByteArray& document)
{
    QDir().mkpath(QFileInfo(cachePath()).absolutePath());
    QSaveFile cache(cachePath());
    if (!cache.open(QIODevice::WriteOnly) || cache.write(document) != document.size() || !cache.commit())
        return false;
    QSaveFile stamp(builtInStampPath());
    return stamp.open(QIODevice::WriteOnly) && stamp.write(builtInStamp()) > 0 && stamp.commit();
}

RunnerCatalog RunnerCatalog::atStart(Runners::CatalogState* state, QByteArray* document)
{
    *state = {};
    const QByteArray built = builtIn();
    RunnerCatalog fallback = parse(built);
    QFile cache(cachePath());
    QFile stamp(builtInStampPath());
    const bool sameLauncher = stamp.open(QIODevice::ReadOnly) && stamp.readAll().trimmed() == builtInStamp();
    if (sameLauncher && cache.open(QIODevice::ReadOnly)) {
        const QByteArray saved = cache.readAll();
        const RunnerCatalog catalog = parse(saved);
        if (catalog.usable()) {
            *document = saved;
            state->source = Source::Cache;
            state->at = QFileInfo(cache).lastModified().toUTC();
            state->skipped = catalog.skipped;
            RunnerCatalog merged = catalog;
            merged.runners = catalog.withFallback(fallback.runners);
            return merged;
        }
        state->problem = QStringLiteral("The saved runner list could not be used (%1), so the one built into the launcher is.").arg(catalog.error);
    }
    *document = built;
    state->skipped = fallback.skipped;
    return fallback;
}

QString RunnerCatalog::cachePath() { return QDir(Paths::launcherDataDir()).filePath(QStringLiteral("runner-catalog.json")); }

QList<QUrl> RunnerCatalog::defaultUrls()
{
    return {QUrl(QStringLiteral("https://raw.githubusercontent.com/zortos293/XSEmu/main/runners/catalog.json")),
            QUrl(QStringLiteral("https://api.github.com/repos/zortos293/XSEmu/contents/runners/catalog.json?ref=main"))};
}

QString RunnerCatalog::urlProblem(const QUrl& url)
{
    if (!url.isValid() || url.host().isEmpty())
        return QStringLiteral("The runner list address is not a web address.");
    if (url.scheme() == QLatin1String("https"))
        return {};
    const QHostAddress host(url.host());
    if (url.scheme() == QLatin1String("http") && (url.host() == QLatin1String("localhost") || host.isLoopback()))
        return {};
    return QStringLiteral("The runner list is only fetched over https.");
}

namespace Runners {

const QList<RunnerSpec>& curated() { return store().lists.back(); }

const RunnerSpec* find(const QString& id)
{
    for (const RunnerSpec& r : curated()) {
        if (r.id == id)
            return &r;
    }
    return nullptr;
}

const CatalogState& catalogState() { return store().state; }

QStringList useCatalog(const RunnerCatalog& catalog, RunnerCatalog::Source source, const QDateTime& at)
{
    Store& st = store();
    QStringList changed;
    QList<RunnerSpec> next = assemble(catalog.withFallback(st.lists.back()));
    st.state.source = source;
    st.state.at = at;
    st.state.skipped = catalog.skipped;
    st.state.problem.clear();
    st.state.from.clear();
    for (const RunnerSpec& r : st.lists.back())
        changed << r.id;
    for (const RunnerSpec& r : next) {
        if (!changed.contains(r.id))
            changed << r.id;
    }
    st.lists.push_back(std::move(next));
    return changed;
}

}

RunnerCatalogFetch::RunnerCatalogFetch(QObject* parent)
    : QObject(parent)
    , m_net(new QNetworkAccessManager(this))
    , m_deadline(new QTimer(this))
{
    // the whole fetch, not only a stall between bytes: a server that trickles one byte at a time ends too
    m_deadline->setSingleShot(true);
    m_deadline->setInterval(kTimeoutMs);
    connect(m_deadline, &QTimer::timeout, this, [this] {
        if (m_reply) {
            m_abortReason = QStringLiteral("%1 did not send the runner list in time").arg(m_reply->url().host());
            m_reply->abort();
        }
    });
}

bool RunnerCatalogFetch::fetch(const QList<QUrl>& urls)
{
    if (m_reply)
        return false;
    m_urls = urls;
    m_index = -1;
    m_refused.clear();
    m_anyRejected = false;
    m_error.clear();
    m_rejected = false;
    m_deadline->start(); // one deadline for every address in turn
    if (!tryNext())
        return false;
    emit started();
    return true;
}

bool RunnerCatalogFetch::tryNext()
{
    QUrl url;
    if (m_index >= 0 && !m_deadline->isActive()) {
        m_refused << QStringLiteral("No time was left to ask the next address.");
        m_index = int(m_urls.size());
    }
    while (++m_index < m_urls.size()) {
        const QString why = RunnerCatalog::urlProblem(m_urls.at(m_index));
        if (why.isEmpty()) {
            url = m_urls.at(m_index);
            break;
        }
        m_refused << why;
    }
    if (url.isEmpty()) {
        m_deadline->stop();
        m_error = m_refused.isEmpty() ? QStringLiteral("There is no address to fetch the runner list from.") : m_refused.join(QStringLiteral("; "));
        m_rejected = m_anyRejected;
        emit finished(false, {});
        return false;
    }
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("XSEmuLauncher/%1").arg(QStringLiteral(XSEMU_VERSION)));
    // GitHub's API sends the file itself, not its description, when asked for raw
    if (url.host() == QLatin1String("api.github.com"))
        request.setRawHeader("Accept", "application/vnd.github.raw");
    // every hop is held to the same rule as the address itself
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    request.setTransferTimeout(kTimeoutMs);
    m_abortReason.clear();
    m_reply = m_net->get(request);
    QNetworkReply* reply = m_reply;
    connect(reply, &QNetworkReply::redirected, this, [this, reply](const QUrl& to) {
        const QUrl target = reply->url().resolved(to);
        if (const QString why = RunnerCatalog::urlProblem(target); !why.isEmpty()) {
            m_abortReason = QStringLiteral("%1 sent the runner list on to %2, which is refused: %3").arg(reply->url().host(), target.toString(), why);
            reply->abort();
            return;
        }
        emit reply->redirectAllowed();
    });
    connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
        if (reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > kMaxBytes) {
            m_abortReason = QStringLiteral("%1 sent more than a runner list").arg(reply->url().host());
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::downloadProgress, this, [this, reply](qint64 received, qint64) {
        if (received > kMaxBytes) {
            m_abortReason = QStringLiteral("%1 sent more than a runner list").arg(reply->url().host());
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, &RunnerCatalogFetch::answer);
    return true;
}

void RunnerCatalogFetch::refuse(const QString& why, bool rejected)
{
    m_refused << why;
    m_anyRejected = m_anyRejected || rejected;
    tryNext();
}

void RunnerCatalogFetch::answer()
{
    QNetworkReply* reply = std::exchange(m_reply, nullptr);
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString host = reply->url().host();
    if (!m_abortReason.isEmpty()) {
        refuse(m_abortReason);
        return;
    }
    const QByteArray body = reply->isOpen() ? reply->read(kMaxBytes + 1) : QByteArray();
    if (body.size() > kMaxBytes) {
        refuse(QStringLiteral("%1 sent more than a runner list").arg(host));
        return;
    }
    if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
        refuse(status >= 300 ? QStringLiteral("%1 answered %2").arg(host).arg(status) : reply->errorString());
        return;
    }
    const RunnerCatalog catalog = RunnerCatalog::parse(body);
    if (!catalog.usable()) {
        refuse(QStringLiteral("The runner list from %1 was not used: %2.").arg(host, catalog.error), true);
        return;
    }
    // The cache is what the next start uses before it can fetch: write it before using the list, and
    // whole or not at all.
    m_deadline->stop();
    const bool saved = RunnerCatalog::save(body);
    const QByteArray digest = digestOf(body);
    Store& st = store();
    QStringList changed;
    if (digest != st.digest) {
        changed = Runners::useCatalog(catalog, RunnerCatalog::Source::Fetched, QDateTime::currentDateTimeUtc());
        st.digest = digest;
    } else {
        st.state.source = RunnerCatalog::Source::Fetched;
        st.state.at = QDateTime::currentDateTimeUtc();
        st.state.problem.clear();
    }
    st.state.from = m_index > 0 ? host : QString();
    m_rejected = false;
    m_error.clear();
    if (!saved)
        m_error = QStringLiteral("The runner list was fetched but could not be saved for the next start.");
    emit finished(true, changed);
}
