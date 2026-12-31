#include "Runner.h"

#include "Paths.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QThread>
#include <QUrl>
#include <QRegularExpression>

#include <algorithm>

QString RunnerSpec::pinnedVersion() const
{
    if (isLocal())
        return QStringLiteral("local");
    if (install == Install::ReleaseAsset)
        return releaseTag;
    if (buildsFromArchive())
        return releaseTag;
    if (install == Install::BuildFromSource)
        return custom ? commit : commit.left(7);
    return {};
}

QStringList RunnerSpec::requiredTools() const
{
    QStringList out = toolchains;
    const auto add = [&out](const QString& tool) {
        if (!tool.isEmpty() && !out.contains(tool))
            out << tool;
    };
    for (const QStringList& step : buildSteps) {
        if (step.isEmpty())
            continue;
        const QString program = QFileInfo(step.first()).fileName().toLower();
        if (program == QLatin1String("cargo") || program == QLatin1String("rustc")) {
            add(QStringLiteral("rust"));
        } else if (program == QLatin1String("cmake")) {
            add(QStringLiteral("cmake"));
            // a cmake build runs the generator it was configured with; the launcher's builds are Ninja ones
            for (const QString& arg : step) {
                if (arg.contains(QLatin1String("ninja"), Qt::CaseInsensitive))
                    add(QStringLiteral("ninja"));
            }
        } else if (program == QLatin1String("ninja")) {
            add(QStringLiteral("ninja"));
        } else if (program == QLatin1String("git")) {
            add(QStringLiteral("git"));
        } else if (program.startsWith(QLatin1String("msbuild")) || program == QLatin1String("cl") || program == QLatin1String("link")) {
            add(QStringLiteral("msvc"));
        }
    }
    return out;
}

QString RunnerSpec::precacheUnsupportedReason() const
{
    return QStringLiteral("%1 has no shader pre-cache; it builds what it needs while the game runs.").arg(name);
}

QString RunnerSpec::runtimeProblem() const
{
    if (runtimeFile.isEmpty() || !Runners::onWindows10())
        return {};
    const QString path = QDir(installDir()).filePath(runtimeFile);
    if (QFileInfo::exists(path))
        return {};
    return QStringLiteral("%1 cannot start on Windows 10 without %2 beside it, and that file is not there. %3")
        .arg(name, QDir::toNativeSeparators(path), runtimeHint);
}

bool RunnerSpec::availableHere() const
{
#ifdef Q_OS_WIN
    return true;
#else
    return linuxBuild.support != LinuxSupport::None;
#endif
}

QString RunnerSpec::notHereReason() const
{
    if (availableHere())
        return {};
    return linuxBuild.note.isEmpty() ? QStringLiteral("Runs on Windows only.") : linuxBuild.note;
}

RunnerSpec RunnerSpec::forLinux() const
{
    RunnerSpec s = *this;
    LinuxBuild& l = s.linuxBuild;
    if (l.hasOwnPin()) {
        s.releaseTag = l.releaseTag;
        s.assetName = l.assetName;
        s.assetSha256 = l.assetSha256;
        s.assetUrl = l.assetUrl;
        if (!l.executable.isEmpty())
            s.executable = l.executable;
        s.fileSha256 = l.fileSha256;
        s.brokenVersions.clear();
        s.supersededVersions.clear();
        for (Mirror& m : s.mirrors)
            m.assetUrl.clear();
        s.mirrors.erase(std::remove_if(s.mirrors.begin(), s.mirrors.end(), [](const Mirror& m) { return m.repo.isEmpty(); }), s.mirrors.end());
        l.releaseTag.clear();
        l.assetName.clear();
        l.assetSha256.clear();
        l.assetUrl.clear();
        l.executable.clear();
        l.fileSha256.clear();
    }
    s.setup.erase(std::remove_if(s.setup.begin(), s.setup.end(), [&l](const SetupStep& step) { return l.skipSetup.contains(step.key); }), s.setup.end());
    if (!l.recommendFor.isEmpty()) {
        s.recommendFor = l.recommendFor.first();
        s.recommendAlsoFor = l.recommendFor.mid(1);
    } else {
        s.recommendFor = Vendor::Any;
        s.recommendAlsoFor.clear();
        s.recommendMaxVramBytes = 0;
    }
    if (l.support != LinuxSupport::None && !l.note.isEmpty() && !s.disclaimer.startsWith(l.note))
        s.disclaimer = s.disclaimer.isEmpty() ? l.note : l.note + QLatin1Char(' ') + s.disclaimer;
    return s;
}

bool RunnerSpec::isPinned() const
{
    if (!availableHere())
        return false;
    switch (install) {
    case Install::BuiltIn: return true;
    case Install::ReleaseAsset: return !releaseTag.isEmpty() && !assetName.isEmpty() && assetSha256.size() == 64;
    case Install::BuildFromSource:
        if (!localSource.isEmpty())
            return true;
        return buildsFromArchive() ? !releaseTag.isEmpty() && !assetName.isEmpty() && !assetUrl.isEmpty() && assetSha256.size() == 64
                                   : commit.size() == 40;
    }
    return false;
}

QString RunnerSpec::repoUrl() const
{
    QString root = forge.isEmpty() ? QStringLiteral("https://github.com") : forge;
    while (root.endsWith(QLatin1Char('/')))
        root.chop(1);
    return root + QLatin1Char('/') + repo;
}

namespace {

// Forges people know by a name rather than their host. The community mirror keeps copies of runners
// whose own homes are gone.
struct NamedForge {
    QString host;
    QString name;
};

const QList<NamedForge>& namedForges()
{
    static const QList<NamedForge> forges{{QUrl(QStringLiteral("https://git.gtahub.st")).host(), QStringLiteral("community mirror")}};
    return forges;
}

QString forgeAlias(const QString& host)
{
    for (const NamedForge& forge : namedForges())
        if (host.compare(forge.host, Qt::CaseInsensitive) == 0)
            return forge.name;
    return {};
}

} // namespace

QString RunnerSpec::forgeName() const
{
    if (forge.isEmpty())
        return QStringLiteral("GitHub");
    const QString host = QUrl(forge).host();
    const QString alias = forgeAlias(host);
    return alias.isEmpty() ? host : QStringLiteral("the %1").arg(alias);
}

QString RunnerSpec::fromLabel() const
{
    return source.label.isEmpty() ? QString() : QStringLiteral("From %1").arg(source.label);
}

QString RunnerSpec::retiredReason() const
{
    if (!replacedBy.isEmpty()) {
        const RunnerSpec* successor = Runners::find(replacedBy);
        return QStringLiteral("%1 can no longer be installed: %2 replaces it.").arg(name, successor ? successor->name : replacedBy);
    }
    return withdrawn.isEmpty() ? QString() : QStringLiteral("%1: %2").arg(name, withdrawn);
}

QString RunnerSpec::termsKey() const
{
    if (terms.isEmpty())
        return {};
    // each part as a JSON pair, so no name or licence can run into the next
    QStringList parts;
    for (const Term& t : terms)
        parts << QString::fromUtf8(QJsonDocument(QJsonArray{t.name, t.licence}).toJson(QJsonDocument::Compact));
    parts.sort();
    return QString::fromLatin1(QCryptographicHash::hash(parts.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString RunnerSpec::placeLabel(const QUrl& url)
{
    const QString alias = forgeAlias(url.host());
    if (alias.isEmpty())
        return url.host() + url.path();
    const QString path = url.path().mid(1);
    return path.isEmpty() ? alias : QStringLiteral("%1: %2").arg(alias, path);
}

QString RunnerSpec::forPeople(const QString& text)
{
    QString out = text;
    for (const NamedForge& forge : namedForges()) {
        const QRegularExpression address(QStringLiteral(R"((?<![\w.-])(?:https?://)?%1(?![\w-]|\.\w)(/[^\s'"<>]*)?)").arg(QRegularExpression::escape(forge.host)),
                                         QRegularExpression::CaseInsensitiveOption);
        QString replaced;
        qsizetype at = 0;
        for (auto it = address.globalMatch(out); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            replaced += out.mid(at, m.capturedStart() - at);
            replaced += placeLabel(QUrl(QStringLiteral("https://") + forge.host + m.captured(1)));
            at = m.capturedEnd();
        }
        out = replaced + out.mid(at);
    }
    return out;
}

QString RunnerSpec::downloadUrl() const
{
    if (!assetUrl.isEmpty())
        return QString(assetUrl).replace(QLatin1String("{tag}"), releaseTag);
    // Gitea and Forgejo serve release assets at the same path GitHub does
    return QStringLiteral("%1/releases/download/%2/%3").arg(repoUrl(), releaseTag, assetName);
}

QString RunnerSpec::sourceLabel() const
{
    if (isLocal())
        return QDir::toNativeSeparators(localSource);
    return placeLabel(QUrl(repo.isEmpty() ? downloadUrl() : repoUrl()));
}

QString RunnerSpec::dataDir() const { return Paths::runnerDir(id); }
QString RunnerSpec::installDir() const
{
    if (!launcherCopy) {
        if (const auto adopted = Paths::adoptedRunner(id); adopted && !adopted->program.isEmpty())
            return adopted->program;
    }
    return QDir(dataDir()).filePath(install == Install::BuildFromSource ? QStringLiteral("bin") : QStringLiteral("app"));
}

QString RunnerSpec::packageDir() const
{
    const QString app = installDir();
    if (executable.isEmpty() || QDir::cleanPath(app) != QDir::cleanPath(QDir(dataDir()).filePath(QStringLiteral("app"))))
        return app;
    QFile record(QDir(dataDir()).filePath(QStringLiteral("runner.json")));
    if (!record.open(QIODevice::ReadOnly))
        return app;
    const QString recorded = QDir::fromNativeSeparators(QJsonDocument::fromJson(record.readAll()).object().value(QLatin1String("executable")).toString());
    const QString tail = QLatin1Char('/') + QDir::fromNativeSeparators(executable);
    return recorded.endsWith(tail) ? QDir(app).filePath(recorded.chopped(tail.size())) : app;
}

QString RunnerSpec::homeDir() const
{
    const auto adopted = Paths::adoptedRunner(id);
    return adopted && !adopted->home.isEmpty() ? adopted->home : dataDir();
}

QString RunnerSpec::adoptedValue(const QString& value) const
{
    const auto adopted = Paths::adoptedRunner(id);
    if (!adopted || adopted->cache.isEmpty())
        return value;
    for (const QString& prefix : {QStringLiteral("{runnerDir}/cache"), QStringLiteral("{runnerDir}\\cache")}) {
        if (value == prefix || value.startsWith(prefix + QLatin1Char('/')) || value.startsWith(prefix + QLatin1Char('\\')))
            return QDir::toNativeSeparators(adopted->cache) + value.mid(prefix.size());
    }
    return value;
}

QString RunnerSpec::checkoutDir() const { return QDir(dataDir()).filePath(QStringLiteral("s")); }
QString RunnerSpec::targetDir() const { return QDir(dataDir()).filePath(QStringLiteral("t")); }

QList<QPair<QString, QString>> RunnerSpec::tokens(const QString& gameDir, const QString& gameExe, const QString& titleId,
                                                  const QString& deviceType, quintptr hostHwnd) const
{
    const auto native = [](const QString& path) { return QDir::toNativeSeparators(path); };
    return {{QStringLiteral("gameDir"), native(gameDir)},
            {QStringLiteral("gameExe"), native(gameExe)},
            {QStringLiteral("gameExeDir"), gameExe.isEmpty() ? QString() : native(QFileInfo(gameExe).absolutePath())},
            {QStringLiteral("titleId"), titleId},
            {QStringLiteral("console"), deviceType == QLatin1String("anaconda") ? QStringLiteral("series-x") : QStringLiteral("series-s")},
            {QStringLiteral("consoleType"), deviceType == QLatin1String("anaconda") ? QStringLiteral("anaconda") : QStringLiteral("lockhart")},
            {QStringLiteral("consoleModel"), deviceType == QLatin1String("anaconda") ? QStringLiteral("series_x") : QStringLiteral("series_s")},
            {QStringLiteral("seriesS"), deviceType == QLatin1String("anaconda") ? QString() : QStringLiteral("--series-s")},
            {QStringLiteral("runnerDir"), native(homeDir())},
            {QStringLiteral("installDir"), native(packageDir())},
            {QStringLiteral("cacheDir"), native(resolvedCacheDir())},
            {QStringLiteral("jobs"), QString::number(qMax(1, QThread::idealThreadCount()))},
            {QStringLiteral("hostHwnd"), QStringLiteral("0x%1").arg(hostHwnd, 0, 16)}};
}

QString RunnerSpec::resolvedCacheDir() const
{
    if (cacheDir.isEmpty())
        return {};
    const QString d = QDir::cleanPath(QDir::fromNativeSeparators(expand(adoptedValue(cacheDir), {{QStringLiteral("runnerDir"), homeDir()}, {QStringLiteral("installDir"), packageDir()}})));
    return QDir::isAbsolutePath(d) ? d : QDir(Paths::localAppDataDir()).filePath(d);
}

SettingCategory SettingCategories::fromName(const QString& name)
{
    static const QHash<QString, SettingCategory> names{
        {QStringLiteral("graphics"), SettingCategory::Graphics}, {QStringLiteral("performance"), SettingCategory::Performance},
        {QStringLiteral("display"), SettingCategory::Display},   {QStringLiteral("controls"), SettingCategory::Controls},
        {QStringLiteral("gameplay"), SettingCategory::Gameplay}, {QStringLiteral("console"), SettingCategory::Console},
    };
    return names.value(name, SettingCategory::Other);
}

QString SettingCategories::label(SettingCategory category)
{
    switch (category) {
    case SettingCategory::Graphics: return QStringLiteral("Graphics");
    case SettingCategory::Performance: return QStringLiteral("Performance");
    case SettingCategory::Display: return QStringLiteral("Display");
    case SettingCategory::Controls: return QStringLiteral("Controls");
    case SettingCategory::Gameplay: return QStringLiteral("Gameplay");
    case SettingCategory::Console: return QStringLiteral("Console");
    case SettingCategory::Other: break;
    }
    return QStringLiteral("Other");
}

QString RunnerSpec::settingValue(const Setting& setting, const QVariantMap& overrides)
{
    const QString value = overrides.value(setting.key).toString();
    // only what the runner declares: a stale or hand-edited choice is the runner's own default
    return setting.values.contains(value) ? value : QString();
}

QList<QPair<QString, QString>> RunnerSpec::settingEnvironment(const QVariantMap& overrides) const
{
    QList<QPair<QString, QString>> out;
    for (const Setting& s : settings) {
        const QString value = settingValue(s, overrides);
        if (!s.variable.isEmpty() && !value.isEmpty())
            out << qMakePair(s.variable, value);
    }
    return out;
}

QStringList RunnerSpec::runArguments(const QList<QPair<QString, QString>>& tokens, const QHash<QString, bool>& choices, const QVariantMap& overrides) const
{
    QStringList out = expand(launchArgs, tokens);
    for (const Option& o : options)
        out << expand(optionOn(o, choices) ? o.arguments : o.offArguments, tokens);
    for (const Setting& s : settings) {
        const QString value = settingValue(s, overrides);
        if (s.arguments.isEmpty() || value.isEmpty())
            continue;
        QList<QPair<QString, QString>> values = tokens;
        values << qMakePair(QStringLiteral("value"), value);
        out << expand(s.arguments, values);
    }
    QStringList runner;
    for (const Setting& s : settings) {
        const QString value = settingValue(s, overrides);
        if (s.runnerArguments.isEmpty() || value.isEmpty())
            continue;
        QList<QPair<QString, QString>> values = tokens;
        values << qMakePair(QStringLiteral("value"), value);
        runner << expand(s.runnerArguments, values);
    }
    const qsizetype title = out.indexOf(QStringLiteral("--"));
    for (qsizetype i = 0; i < runner.size(); ++i)
        out.insert(title < 0 ? out.size() : title + i, runner.at(i));
    return out;
}

QProcessEnvironment RunnerSpec::processEnvironment(const QList<QPair<QString, QString>>& values, const QHash<QString, bool>& choices,
                                                   bool prepareDirectories, const QVariantMap& overrides) const
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const QString& name : clearEnvironment)
        env.remove(name);
    // what an option or a setting sets is the launcher's to choose: off, or at its default, a value
    // inherited from the launcher's own environment would otherwise still reach the runner
    for (const Option& o : options) {
        for (const auto& [name, value] : o.environment)
            env.remove(name);
    }
    for (const Setting& setting : settings) {
        if (!setting.variable.isEmpty())
            env.remove(setting.variable);
    }
    QList<QPair<QString, QString>> all = environment;
    for (const Option& o : options) {
        if (optionOn(o, choices))
            all += o.environment;
    }
    all += settingEnvironment(overrides);
    bool victory = executable.startsWith(QLatin1String("victory"), Qt::CaseInsensitive)
                   || this->name.contains(QLatin1String("victory"), Qt::CaseInsensitive)
                   || repo.contains(QLatin1String("victory"), Qt::CaseInsensitive) || id.startsWith(QLatin1String("victory"));
    for (const auto& [name, value] : all) {
        const QString v = expand(adoptedValue(value), values);
        env.insert(name, v);
        if (prepareDirectories && !v.isEmpty() && name.endsWith(QLatin1String("_DIR")))
            QDir().mkpath(v);
        victory = victory || name.startsWith(QLatin1String("VICTORY_"));
    }
    // The launcher's Warm-up page owns cache building and its progress. Do not let VIctory's
    // first-start frame-generation preload hide the same work inside Play, even if the user's
    // inherited environment or a future runner setting asks for it.
    if (victory)
        env.insert(QStringLiteral("VICTORY_WARMUP_RESTART"), QStringLiteral("0"));
    return env;
}

QString RunnerSpec::renamedSettings(const QString& text, const QString& oldPrefix, const QString& newPrefix)
{
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString& line : lines) {
        qsizetype indent = 0;
        while (indent < line.size() && line.at(indent).isSpace())
            ++indent;
        if (QStringView(line).mid(indent).startsWith(oldPrefix))
            line.replace(indent, oldPrefix.size(), newPrefix);
    }
    return lines.join(QLatin1Char('\n'));
}

namespace {

bool startsWithPath(const QStringList& path, const QStringList& prefix)
{
    return path.size() >= prefix.size() && path.mid(0, prefix.size()) == prefix;
}

// The key path at s[pos] ("a.\"b c\".d", a header's inside), its parts unquoted, with pos moved past it; empty when
// it is not one.
QStringList tomlKeyPath(const QString& s, qsizetype& pos)
{
    const auto skipSpace = [&] {
        while (pos < s.size() && (s.at(pos) == QLatin1Char(' ') || s.at(pos) == QLatin1Char('\t')))
            ++pos;
    };
    QStringList parts;
    for (;;) {
        skipSpace();
        if (pos >= s.size())
            return {};
        const QChar quote = s.at(pos);
        QString part;
        if (quote == QLatin1Char('"') || quote == QLatin1Char('\'')) {
            ++pos;
            bool closed = false;
            while (pos < s.size() && !closed) {
                const QChar c = s.at(pos++);
                if (c == quote)
                    closed = true;
                else if (quote == QLatin1Char('"') && c == QLatin1Char('\\') && pos < s.size())
                    part += s.at(pos++);
                else
                    part += c;
            }
            if (!closed)
                return {};
        } else {
            while (pos < s.size() && s.at(pos).unicode() < 128
                   && (s.at(pos).isLetterOrNumber() || s.at(pos) == QLatin1Char('_') || s.at(pos) == QLatin1Char('-')))
                part += s.at(pos++);
            if (part.isEmpty())
                return {};
        }
        parts << part;
        skipSpace();
        if (pos >= s.size() || s.at(pos) != QLatin1Char('.'))
            return parts;
        ++pos;
    }
}

// How deep a line leaves the brackets and braces it opens, outside strings and comments.
int tomlDepth(const QString& s, int depth)
{
    QChar quote;
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (!quote.isNull()) {
            if (c == QLatin1Char('\\') && quote == QLatin1Char('"'))
                ++i;
            else if (c == quote)
                quote = QChar();
        } else if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            quote = c;
        } else if (c == QLatin1Char('#')) {
            break;
        } else if (c == QLatin1Char('[') || c == QLatin1Char('{')) {
            ++depth;
        } else if (c == QLatin1Char(']') || c == QLatin1Char('}')) {
            --depth;
        }
    }
    return depth;
}

} // namespace

std::optional<QString> RunnerSpec::withTomlValue(const QString& text, const QString& fileKey, const QString& value)
{
    const QStringList target = fileKey.split(QLatin1Char('.'));
    const QStringList table = target.mid(0, target.size() - 1);
    const bool crlf = text.contains(QLatin1String("\r\n"));
    const QString cr = crlf ? QStringLiteral("\r") : QString();
    QStringList lines = text.split(QLatin1Char('\n'));
    const auto bare = [&lines](qsizetype i) {
        QString line = lines.at(i);
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        return line;
    };
    // every table header in turn, the root first; last: its header or its last line holding a key and value
    struct Section {
        QStringList path;
        bool array = false;
        qsizetype last = -1;
    };
    QList<Section> sections{Section{}};
    qsizetype tableSection = -1;  // the target's [table]
    qsizetype dottedSection = -1; // a section whose dotted keys define the target's table
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString line = bare(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
            continue;
        if (trimmed.startsWith(QLatin1Char('['))) {
            const bool array = trimmed.startsWith(QLatin1String("[["));
            qsizetype pos = line.indexOf(QLatin1Char('[')) + (array ? 2 : 1);
            const QStringList path = tomlKeyPath(line, pos);
            // an array of tables over the key, or a table at the key itself: a layout this does not edit
            if ((array && startsWithPath(target, path)) || (!array && startsWithPath(path, target)))
                return std::nullopt;
            sections << Section{path, array, i};
            if (!array && path == table && tableSection < 0)
                tableSection = sections.size() - 1;
            continue;
        }
        qsizetype pos = 0;
        const QStringList key = tomlKeyPath(line, pos);
        if (key.isEmpty() || line.indexOf(QLatin1Char('='), pos) != pos)
            continue;
        const qsizetype keyEnd = pos;
        QString rest = line.mid(pos + 1).trimmed();
        // a value over more than one line: a multi-line string, or an array or inline table left open
        const qsizetype first = i;
        bool plain = !rest.startsWith(QLatin1Char('{'));
        if (rest.startsWith(QLatin1String("\"\"\"")) || rest.startsWith(QLatin1String("'''"))) {
            const QString delimiter = rest.left(3);
            if (!rest.mid(3).contains(delimiter)) {
                plain = false;
                while (i + 1 < lines.size() && !bare(++i).contains(delimiter)) {
                }
            }
        } else if (int depth = tomlDepth(rest, 0); depth > 0) {
            plain = false;
            while (depth > 0 && i + 1 < lines.size())
                depth = tomlDepth(bare(++i), depth);
        }
        Section& section = sections.last();
        section.last = i;
        if (section.array)
            continue;
        const QStringList full = section.path + key;
        if (full == target) {
            if (!plain)
                return std::nullopt;
            qsizetype start = 0;
            while (start < line.size() && line.at(start).isSpace())
                ++start;
            // the key as the file spells it ("gamma", graphics.motion_blur), its indentation kept
            lines[first] = line.left(start) + line.mid(start, keyEnd - start).trimmed() + QStringLiteral(" = ") + value
                           + (lines.at(first).endsWith(QLatin1Char('\r')) ? QStringLiteral("\r") : QString());
            return lines.join(QLatin1Char('\n'));
        }
        if (startsWithPath(target, full))
            return std::nullopt; // a value or an inline table holds the key's table
        if (dottedSection < 0 && section.path.size() < table.size() && startsWithPath(full, table))
            dottedSection = sections.size() - 1;
    }
    const auto insertAfter = [&](qsizetype last, const QString& entry) {
        if (last + 1 < lines.size()) {
            lines.insert(last + 1, entry + cr);
        } else {
            if (!lines[last].endsWith(QLatin1Char('\r')))
                lines[last] += cr;
            lines << entry;
        }
        return lines.join(QLatin1Char('\n'));
    };
    const QString key = target.last();
    if (tableSection >= 0)
        return insertAfter(sections.at(tableSection).last, key + QStringLiteral(" = ") + value);
    if (dottedSection >= 0) {
        const Section& s = sections.at(dottedSection);
        return insertAfter(s.last, target.mid(s.path.size()).join(QLatin1Char('.')) + QStringLiteral(" = ") + value);
    }
    const QString eol = cr + QLatin1Char('\n');
    QString out = text;
    if (!out.isEmpty() && !out.endsWith(QLatin1Char('\n')))
        out += eol;
    if (!out.trimmed().isEmpty())
        out += eol;
    return out + QLatin1Char('[') + table.join(QLatin1Char('.')) + QLatin1Char(']') + eol + key + QStringLiteral(" = ") + value + eol;
}

QString RunnerSpec::writeConfig(const QList<QPair<QString, QString>>& values, const QVariantMap& overrides) const
{
    for (const SettingsCarry& carry : carrySettings) {
        const QString to = QDir(homeDir()).filePath(carry.toFile);
        const QString from = QDir(Paths::runnerDir(carry.fromRunner)).filePath(carry.fromFile);
        if (QFileInfo::exists(to) || !QFileInfo::exists(from))
            continue;
        QFile in(from);
        if (!in.open(QIODevice::ReadOnly))
            continue; // the other runner's file is a convenience, never a reason to refuse a run
        const QString text = renamedSettings(QString::fromUtf8(in.readAll()), carry.oldPrefix, carry.newPrefix);
        QDir().mkpath(QFileInfo(to).absolutePath());
        QSaveFile out(to);
        if (!out.open(QIODevice::WriteOnly) || out.write(text.toUtf8()) < 0 || !out.commit())
            return QStringLiteral("XSEmu Launcher could not write %1: %2").arg(QDir::toNativeSeparators(to), out.errorString());
    }
    // each file once, with every chosen key set in it; a setting at its default leaves the file alone
    QList<QPair<QString, QList<QPair<QString, QString>>>> files;
    for (const Setting& s : settings) {
        const QString value = settingValue(s, overrides);
        if (s.file.isEmpty() || s.fileKey.isEmpty() || value.isEmpty())
            continue;
        const QString file = QDir::cleanPath(QDir::fromNativeSeparators(expand(adoptedValue(s.file), values)));
        auto it = std::find_if(files.begin(), files.end(), [&file](const auto& f) { return f.first == file; });
        if (it == files.end())
            it = files.insert(files.end(), qMakePair(file, QList<QPair<QString, QString>>{}));
        it->second << qMakePair(s.fileKey, value);
    }
    for (const auto& [file, keys] : files) {
        static const QByteArray bom("\xEF\xBB\xBF");
        QString before;
        bool marked = false; // QString::fromUtf8 drops a byte order mark, which the file keeps
        const bool exists = QFileInfo::exists(file);
        if (exists) {
            QFile in(file);
            if (!in.open(QIODevice::ReadOnly))
                return QStringLiteral("XSEmu Launcher could not read %1: %2").arg(QDir::toNativeSeparators(file), in.errorString());
            const QByteArray bytes = in.readAll();
            marked = bytes.startsWith(bom);
            before = QString::fromUtf8(marked ? bytes.mid(bom.size()) : bytes);
        }
        QString text = before;
        for (const auto& [key, value] : keys) {
            if (const std::optional<QString> edited = withTomlValue(text, key, value))
                text = *edited;
            else
                qWarning("runner settings: %s is left as it is in %s, which holds it in a form the launcher does not edit "
                         "(an inline table, a value over several lines, or an array of tables)",
                         qUtf8Printable(key), qUtf8Printable(QDir::toNativeSeparators(file)));
        }
        if (exists && text == before)
            continue;
        QDir().mkpath(QFileInfo(file).absolutePath());
        QSaveFile out(file);
        if (!out.open(QIODevice::WriteOnly) || out.write((marked ? bom : QByteArray()) + text.toUtf8()) < 0 || !out.commit())
            return QStringLiteral("XSEmu Launcher could not write %1: %2").arg(QDir::toNativeSeparators(file), out.errorString());
    }
    if (configFile.isEmpty())
        return {};
    const auto quoted = [](QString s) {
        s.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('"'), QLatin1String("\\\""));
        return QLatin1Char('"') + s + QLatin1Char('"');
    };
    QString text = QStringLiteral("# Written by XSEmu Launcher before every run and pre-cache of %1; changes here are replaced.\n[paths]\n").arg(name);
    for (const ConfigPath& p : configPaths) {
        const QString value = expand(adoptedValue(p.value), values);
        if (value.isEmpty())
            continue;
        const QString path = QDir::toNativeSeparators(QDir::cleanPath(value));
        if (p.create && !QDir().mkpath(path))
            return QStringLiteral("XSEmu Launcher could not create %1.").arg(path);
        text += p.key + QStringLiteral(" = ") + quoted(path) + QLatin1Char('\n');
    }
    const QString file = QDir::cleanPath(QDir::fromNativeSeparators(expand(adoptedValue(configFile), values)));
    QDir().mkpath(QFileInfo(file).absolutePath());
    QSaveFile f(file);
    if (!f.open(QIODevice::WriteOnly) || f.write(text.toUtf8()) < 0 || !f.commit())
        return QStringLiteral("XSEmu Launcher could not write %1: %2").arg(QDir::toNativeSeparators(file), f.errorString());
    return {};
}

namespace {

bool isLink(const QFileInfo& fi) { return fi.isSymLink() || fi.isJunction(); }

// The folder a path names, as the file system tells folders apart: on Windows any case and without the
// trailing dots and spaces Win32 drops from each name.
QString pathIdentity(const QString& path)
{
    QString p = QDir::cleanPath(path);
#ifdef Q_OS_WIN
    QStringList names = p.split(QLatin1Char('/'));
    for (QString& name : names) {
        while (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
            name.chop(1);
    }
    p = names.join(QLatin1Char('/')).toLower();
#endif
    return p;
}

// Deletes path and what is under it without going through a link: a link is removed, never what it
// points at.
bool removeTree(const QString& path)
{
    const QFileInfo fi(path);
    if (isLink(fi))
        return QFile::remove(path) || QDir().rmdir(path);
    if (!fi.isDir())
        return QFile::remove(path);
    bool ok = true;
    for (const QFileInfo& entry : QDir(path).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
        ok = removeTree(entry.filePath()) && ok;
    return QDir().rmdir(path) && ok;
}

} // namespace

bool RunnerSpec::isPlainFolder(const QString& folder)
{
    static const QRegularExpression plain(QStringLiteral("^\\{(runnerDir|installDir)\\}(/[A-Za-z0-9_-]+(\\.[A-Za-z0-9_-]+)*)+$"));
    return plain.match(folder).hasMatch();
}

QString RunnerSpec::clearCachesOfOtherVersions() const
{
    if (clearOnVersionChange.isEmpty())
        return {};
    const QDir dir(dataDir());
    QFile record(dir.filePath(QStringLiteral("runner.json")));
    if (!record.open(QIODevice::ReadOnly))
        return {};
    const QString version = QJsonDocument::fromJson(record.readAll()).object().value(QLatin1String("version")).toString();
    if (version.isEmpty())
        return {};
    const QString marker = dir.filePath(QStringLiteral("caches-version"));
    QFile last(marker);
    if (last.open(QIODevice::ReadOnly) && QString::fromUtf8(last.readAll()).trimmed() == version)
        return {};
    last.close();
    const auto adopted = Paths::adoptedRunner(id);
    for (const QString& folder : clearOnVersionChange) {
        const bool inInstall = folder.startsWith(QLatin1String("{installDir}/"));
        QString path = inInstall ? installDir() : homeDir();
        QString rest = folder.mid(folder.indexOf(QLatin1Char('/')) + 1);
        // an adopted install's own shader cache, wherever the player put it
        if (!inInstall && adopted && !adopted->cache.isEmpty()
            && (rest == QLatin1String("cache") || rest.startsWith(QLatin1String("cache/")))) {
            path = adopted->cache;
            rest = rest.mid(QStringLiteral("cache").size());
        }
        const QStringList parts = rest.split(QRegularExpression(QStringLiteral("[/\\\\]")), Qt::SkipEmptyParts);
        // a folder reached through a link below the runner's own (a cache moved elsewhere) is left alone
        bool throughLink = inInstall && isLink(QFileInfo(path));
        const QString target = pathIdentity(QDir(path).filePath(parts.join(QLatin1Char('/'))));
        const auto holds = [&target](const QString& kept) {
            const QString k = pathIdentity(kept);
            return k == target || k.startsWith(target + QLatin1Char('/'));
        };
        // never the runner's folder, its install or the copy kept for rollback, or the launcher's own records
        if (!isPlainFolder(folder) || parts.isEmpty() || holds(dataDir()) || holds(homeDir()) || holds(installDir()) || holds(installDir() + QStringLiteral(".old"))
            || (adopted && (holds(adopted->folder) || holds(adopted->cache))) || holds(record.fileName()) || holds(marker))
            continue;
        for (int i = 0; i < parts.size() && !throughLink; ++i) {
            path = QDir(path).filePath(parts.at(i));
            throughLink = i + 1 < parts.size() && isLink(QFileInfo(path));
        }
        const QFileInfo fi(path);
        if (throughLink || (!fi.exists() && !fi.isSymLink()))
            continue;
        if (!removeTree(path))
            return QStringLiteral("XSEmu Launcher could not empty %1 before the first run of %2 %3. Close anything that has files open in it and try again.")
                .arg(QDir::toNativeSeparators(path), name, version);
    }
    QSaveFile out(marker);
    if (!out.open(QIODevice::WriteOnly) || out.write(version.toUtf8() + '\n') < 0 || !out.commit())
        return QStringLiteral("XSEmu Launcher could not write %1: %2").arg(QDir::toNativeSeparators(marker), out.errorString());
    return {};
}

QString RunnerSpec::cloneUrl() const
{
    if (repo.contains(QLatin1String("://")) || QDir::isAbsolutePath(repo))
        return repo; // a feed may point at a local repository
    return repoUrl() + QStringLiteral(".git");
}

QStringList RunnerSpec::fetchUrls() const
{
    QStringList urls = remotes.isEmpty() ? QStringList{cloneUrl()} : remotes;
    for (const RunnerSpec& home : homes().mid(1)) {
        const QString url = home.cloneUrl();
        if (!home.repo.isEmpty() && !urls.contains(url, Qt::CaseInsensitive))
            urls << url;
    }
    return urls;
}

QList<RunnerSpec> RunnerSpec::homes() const
{
    QList<RunnerSpec> out{*this};
    out.first().mirrors.clear();
    for (const Mirror& mirror : mirrors) {
        RunnerSpec home = out.first();
        home.forge = mirror.forge;
        home.repo = mirror.repo;
        home.assetUrl = mirror.assetUrl;
        out << home;
    }
    return out;
}

QStringList RunnerSpec::downloadUrls() const
{
    QStringList urls;
    for (const RunnerSpec& home : homes()) {
        if (home.repo.isEmpty() && home.assetUrl.isEmpty())
            continue;
        const QString url = home.downloadUrl();
        if (!urls.contains(url, Qt::CaseInsensitive))
            urls << url;
    }
    return urls;
}

QString RunnerSpec::labelFor(const QString& url) const
{
    // Only a mirror gets its own label: the runner's own repository, its assetUrl and its remotes all
    // count as the runner's own home.
    if (remotes.contains(url, Qt::CaseInsensitive))
        return sourceLabel();
    const QList<RunnerSpec> all = homes();
    for (qsizetype i = 0; i < all.size(); ++i) {
        const RunnerSpec& home = all.at(i);
        const bool served = (!home.repo.isEmpty() || !home.assetUrl.isEmpty()) && url.compare(home.downloadUrl(), Qt::CaseInsensitive) == 0;
        const bool inRepo = !home.repo.isEmpty() && (url.startsWith(home.repoUrl() + QLatin1Char('/'), Qt::CaseInsensitive)
                                                     || url.compare(home.cloneUrl(), Qt::CaseInsensitive) == 0);
        if (inRepo || (served && (i == 0 || !home.repo.isEmpty())))
            return home.sourceLabel();
        if (served) {
            const QUrl parsed(url); // a mirror that is only a download address
            return parsed.host().isEmpty() ? url : placeLabel(parsed);
        }
    }
    return sourceLabel();
}

QString RunnerSpec::expand(const QString& arg, const QList<QPair<QString, QString>>& values)
{
    QString a = arg;
    for (const auto& [key, value] : values)
        a.replace(QLatin1Char('{') + key + QLatin1Char('}'), value);
    return a;
}

QStringList RunnerSpec::expand(const QStringList& args, const QList<QPair<QString, QString>>& values)
{
    QStringList out;
    out.reserve(args.size());
    for (const QString& a : args) {
        const QString value = expand(a, values);
        if (!value.isEmpty())
            out << value;
    }
    return out;
}

namespace Runners {

int windowsBuild()
{
    // tests and the screenshot lever stand in for the OS, as %XSEMU_GPU% stands in for the GPU (read
    // every time, so a test may change it; the real probe is read once)
    const QByteArray forced = qgetenv("XSEMU_WINDOWS_BUILD");
    if (!forced.isEmpty())
        return forced.toInt();
    static const int build = [] {
#ifdef Q_OS_WIN
        // GetVersionEx reports Windows 8.1 without a manifest; RtlGetVersion reports the real build
        using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
        if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
            if (const auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")))) {
                RTL_OSVERSIONINFOW info{};
                info.dwOSVersionInfoSize = sizeof(info);
                if (rtlGetVersion(&info) == 0)
                    return int(info.dwBuildNumber);
            }
        }
        return 0;
#else
        return 0;
#endif
    }();
    return build;
}

bool onWindows10()
{
    const int build = windowsBuild();
    return build > 0 && build < 22000;
}

bool gpuRunsMeshShaders(quint32 vendorId, const QString& gpuName)
{
    if (gpuName.isEmpty())
        return false;
    switch (vendorId) {
    case kVendorNvidia:
        // Turing and later: RTX 20xx and up (workstation RTX names too), and the GTX 16xx line.
        // GTX 10xx and older, TITAN and Quadro P are Pascal or earlier, with no mesh shaders.
        return gpuName.contains(QLatin1String("RTX"), Qt::CaseInsensitive) || gpuName.contains(QLatin1String("GTX 16"), Qt::CaseInsensitive);
    case kVendorAmd:
        // RDNA 2 and later: RX 6000/7000/9000. RX 5000 and older, RX Vega and Radeon VII are not.
        if (!gpuName.contains(QLatin1String("RX "), Qt::CaseInsensitive))
            return false;
        for (const QString& word : gpuName.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            bool digits = false;
            const uint model = word.toUInt(&digits);
            if (digits)
                return model >= 6000;
        }
        return false;
    case kVendorIntel: return gpuName.contains(QLatin1String("Arc"), Qt::CaseInsensitive);
    default: return false;
    }
}

QString gpuUploadHeapsProblem(int windowsBuild, quint32 vendorId, const QString& gpuName, GpuUploadHeaps reported)
{
    const QString gpu = gpuName.isEmpty() ? QStringLiteral("this PC's GPU") : gpuName;
    if (reported == GpuUploadHeaps::Supported)
        return {};
    if (reported == GpuUploadHeaps::Unsupported)
        return QStringLiteral("Direct3D 12 on this PC offers no GPU upload heaps for %1 (resizable BAR is off, or not all of the card's memory is visible through it).").arg(gpu);
    if (windowsBuild < kUploadHeapsBuild)
        return windowsBuild > 0 ? QStringLiteral("this PC runs Windows build %1, and GPU upload heaps need Windows 11 24H2 (build %2) or newer.").arg(windowsBuild).arg(kUploadHeapsBuild)
                                : QStringLiteral("GPU upload heaps need Windows 11 24H2 (build %1) or newer, and this PC's Windows version could not be read.").arg(kUploadHeapsBuild);
    if (vendorId != kVendorNvidia)
        return QStringLiteral("%1 is not a GeForce RTX card.").arg(gpu);
    static const QRegularExpression turing(QStringLiteral("\\bRTX\\s*20\\d\\d\\b|\\bGTX\\s*16\\d\\d\\b|\\bTITAN RTX\\b|\\bQuadro RTX\\b"),
                                           QRegularExpression::CaseInsensitiveOption);
    if (turing.match(gpuName).hasMatch())
        return QStringLiteral("%1 is an RTX 20 or GTX 16 card, which NVIDIA gives no resizable BAR support.").arg(gpu);
    if (!gpuRunsMeshShaders(vendorId, gpuName) || gpuName.contains(QLatin1String("GTX"), Qt::CaseInsensitive))
        return QStringLiteral("%1 is not a GeForce RTX 30 or newer card.").arg(gpu);
    return {};
}

QString vendorName(quint32 vendorId)
{
    switch (vendorId) {
    case kVendorNvidia: return QStringLiteral("NVIDIA");
    case kVendorAmd: return QStringLiteral("AMD");
    case kVendorIntel: return QStringLiteral("Intel");
    default: return {};
    }
}

}
