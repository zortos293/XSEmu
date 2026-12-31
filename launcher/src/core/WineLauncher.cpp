#include "WineLauncher.h"

#include "AppSettings.h"
#include "HardwareInfo.h"
#include "Paths.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>

namespace WineLauncher {

namespace {

constexpr const char* kStampFile = "xsemu-prefix";
constexpr const char* kExperimental = "Proton - Experimental";

QString home(const QProcessEnvironment& env)
{
    const QString h = env.value(QStringLiteral("HOME"));
    return h.isEmpty() ? QDir::homePath() : h;
}

QString onPath(const QString& name, const QProcessEnvironment& env)
{
    const QStringList dirs = env.value(QStringLiteral("PATH")).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    return dirs.isEmpty() ? QString() : QStandardPaths::findExecutable(name, dirs);
}

// "GE-Proton11-17" after "GE-Proton11-3": runs of digits compare as numbers, the rest as text.
bool newerName(const QString& a, const QString& b)
{
    static const QRegularExpression part(QStringLiteral("\\d+|\\D+"));
    auto x = part.globalMatch(a);
    auto y = part.globalMatch(b);
    while (x.hasNext() && y.hasNext()) {
        const QString p = x.next().captured(0);
        const QString q = y.next().captured(0);
        if (p == q)
            continue;
        if (p.at(0).isDigit() && q.at(0).isDigit())
            return p.toULongLong() != q.toULongLong() ? p.toULongLong() > q.toULongLong() : p.size() < q.size();
        return p > q;
    }
    return x.hasNext() && !y.hasNext();
}

bool isProtonFolder(const QString& dir) { return QFileInfo(QDir(dir).filePath(QStringLiteral("proton"))).isFile(); }

// Folders in dir matching the filters that hold a proton script, newest first (numbers compared as numbers).
QList<ProtonBuild> protonsIn(const QString& dir, const QStringList& filters)
{
    QStringList names = QDir(dir).entryList(filters, QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(names.begin(), names.end(), newerName);
    QList<ProtonBuild> out;
    for (const QString& name : std::as_const(names)) {
        const QString path = QDir(dir).filePath(name);
        if (isProtonFolder(path))
            out << ProtonBuild{name, QDir::cleanPath(path)};
    }
    return out;
}

// Proton's own wine, for winetricks to use on its prefix: files/bin (Proton 5.13 and later), else dist/bin.
QString protonWine(const QString& proton, const char* program)
{
    for (const char* dir : {"files/bin/", "dist/bin/"}) {
        const QString path = QDir(proton).filePath(QLatin1String(dir) + QLatin1String(program));
        if (QFileInfo(path).isFile())
            return path;
    }
    return {};
}

QString readStamp(const QString& prefix)
{
    QFile f(QDir(prefix).filePath(QLatin1String(kStampFile)));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).trimmed() : QString();
}

QList<QPair<QString, QString>> wineEnvironment(const RunnerSpec& spec, quint32 gpuVendorId)
{
    QList<QPair<QString, QString>> out = spec.linuxBuild.environment;
    if (gpuVendorId == Runners::kVendorNvidia)
        out << spec.linuxBuild.nvidiaEnvironment;
    else if (gpuVendorId == Runners::kVendorAmd)
        out << spec.linuxBuild.amdEnvironment;
    return out;
}

}

QString toolKey(Tool tool)
{
    switch (tool) {
    case Tool::Auto: break;
    case Tool::Umu: return QStringLiteral("umu");
    case Tool::Proton: return QStringLiteral("proton");
    case Tool::Wine: return QStringLiteral("wine");
    }
    return QStringLiteral("auto");
}

Tool toolFromKey(const QString& key)
{
    for (Tool t : {Tool::Umu, Tool::Proton, Tool::Wine}) {
        if (key == toolKey(t))
            return t;
    }
    return Tool::Auto;
}

QStringList steamRoots(const QProcessEnvironment& env)
{
    const QString h = home(env);
    QString data = env.value(QStringLiteral("XDG_DATA_HOME"));
    if (data.isEmpty())
        data = h + QStringLiteral("/.local/share");
    QStringList out;
    QStringList seen;
    for (const QString& root : {data + QStringLiteral("/Steam"), h + QStringLiteral("/.steam/root"), h + QStringLiteral("/.steam/steam"),
                                h + QStringLiteral("/.var/app/com.valvesoftware.Steam/data/Steam")}) {
        const QString real = QFileInfo(root).canonicalFilePath();
        if (real.isEmpty() || seen.contains(real))
            continue;
        seen << real;
        out << real;
    }
    return out;
}

QStringList libraryFolders(const QString& vdf)
{
    static const QRegularExpression escaped(QStringLiteral("\\\\(.)"));
    static const QRegularExpression path(QStringLiteral("\"path\"\\s+\"((?:[^\"\\\\]|\\\\.)*)\""));
    QStringList out;
    for (auto it = path.globalMatch(vdf); it.hasNext();)
        out << it.next().captured(1).replace(escaped, QStringLiteral("\\1"));
    return out;
}

QList<ProtonBuild> findProtons(const QProcessEnvironment& env)
{
    QList<ProtonBuild> out;
    QStringList seen;
    const auto add = [&out, &seen](const QList<ProtonBuild>& builds) {
        for (const ProtonBuild& b : builds) {
            const QString real = QFileInfo(b.path).canonicalFilePath();
            if (seen.contains(real))
                continue;
            seen << real;
            out << b;
        }
    };
    const QStringList tools{QStringLiteral("*")};
    for (const QString& root : steamRoots(env)) {
        add(protonsIn(root + QStringLiteral("/compatibilitytools.d"), tools));
        QStringList libraries{root};
        for (const char* vdf : {"/steamapps/libraryfolders.vdf", "/config/libraryfolders.vdf"}) {
            QFile f(root + QLatin1String(vdf));
            if (f.open(QIODevice::ReadOnly))
                libraries << libraryFolders(QString::fromUtf8(f.readAll()));
        }
        for (const QString& library : std::as_const(libraries))
            add(protonsIn(library + QStringLiteral("/steamapps/common"), {QStringLiteral("Proton*")}));
    }
    QString system = env.value(QStringLiteral("XSEMU_SYSTEM_COMPAT_TOOLS"));
    if (system.isEmpty())
        system = QStringLiteral("/usr/share/steam/compatibilitytools.d");
    add(protonsIn(system, tools));
    return out;
}

Found discover(const QProcessEnvironment& env)
{
    Found f;
    f.umuRun = onPath(QStringLiteral("umu-run"), env);
    f.protons = findProtons(env);
    f.wine = onPath(QStringLiteral("wine"), env);
    f.winetricks = onPath(QStringLiteral("winetricks"), env);
    f.curl = onPath(QStringLiteral("curl"), env);
    f.sha256sum = onPath(QStringLiteral("sha256sum"), env);
    f.cabextract = onPath(QStringLiteral("cabextract"), env);
    f.steamRoot = steamRoots(env).value(0);
    return f;
}

bool autoPickable(const QString& protonName)
{
    static const QRegularExpression ge(QStringLiteral("^GE-Proton(\\d+)-(\\d+)$"));
    const QRegularExpressionMatch m = ge.match(protonName);
    if (!m.hasMatch())
        return true;
    const int major = m.captured(1).toInt();
    return major > 11 || (major == 11 && m.captured(2).toInt() >= 16);
}

ProtonBuild pickProton(const QList<ProtonBuild>& protons, quint32 gpuVendorId)
{
    const auto experimental = [&protons]() -> ProtonBuild {
        for (const ProtonBuild& b : protons) {
            if (b.name == QLatin1String(kExperimental))
                return b;
        }
        return {};
    };
    if (gpuVendorId == Runners::kVendorNvidia) {
        if (const ProtonBuild b = experimental(); !b.path.isEmpty())
            return b;
    } else if (gpuVendorId == Runners::kVendorAmd) {
        QList<ProtonBuild> fsr4;
        for (const ProtonBuild& b : protons) {
            if ((b.name.startsWith(QLatin1String("GE-Proton")) || b.name.startsWith(QLatin1String("proton-cachyos"))) && autoPickable(b.name))
                fsr4 << b;
        }
        std::stable_sort(fsr4.begin(), fsr4.end(), [](const ProtonBuild& a, const ProtonBuild& b) { return newerName(a.name, b.name); });
        if (!fsr4.isEmpty())
            return fsr4.first();
        if (const ProtonBuild b = experimental(); !b.path.isEmpty())
            return b;
    }
    for (const ProtonBuild& b : protons) {
        if (autoPickable(b.name))
            return b;
    }
    return {};
}

Choice choose(const Found& found, const Prefs& prefs, quint32 gpuVendorId)
{
    Choice c;
    // Wine chosen in Settings uses no Proton, so a Proton choice left from before never stands in its way
    QString proton;
    QString protonWhy;
    if (prefs.tool != Tool::Wine && !prefs.proton.isEmpty()) {
        if (!isProtonFolder(prefs.proton)) {
            c.problem = QStringLiteral("The Proton folder chosen in Settings, %1, has no proton script. Pick another in Settings > Linux.").arg(prefs.proton);
            return c;
        }
        proton = prefs.proton;
        protonWhy = QStringLiteral("%1, as chosen in Settings").arg(QFileInfo(proton).fileName());
    } else if (prefs.tool != Tool::Wine) {
        if (const ProtonBuild b = pickProton(found.protons, gpuVendorId); !b.path.isEmpty()) {
            proton = b.path;
            protonWhy = gpuVendorId == Runners::kVendorAmd || gpuVendorId == Runners::kVendorNvidia
                ? QStringLiteral("%1, picked for this %2 GPU").arg(b.name, Runners::vendorName(gpuVendorId))
                : QStringLiteral("%1, the first Proton found").arg(b.name);
        }
    }
    const QString umu = !prefs.umuRun.isEmpty() ? prefs.umuRun : found.umuRun;
    const QString wine = !prefs.wine.isEmpty() ? prefs.wine : found.wine;
    const bool umuOk = !umu.isEmpty() && QFileInfo(umu).isExecutable();
    const bool wineOk = !wine.isEmpty() && QFileInfo(wine).isExecutable();
    Tool tool = prefs.tool;
    if (tool == Tool::Auto)
        tool = umuOk ? Tool::Umu : !proton.isEmpty() ? Tool::Proton : wineOk ? Tool::Wine : Tool::Auto;
    switch (tool) {
    case Tool::Auto:
        c.problem = QStringLiteral("Windows runners need umu-run (umu-launcher), a Proton build from Steam, or Wine on Linux, and none was found. "
                                   "Install umu-launcher, or pick one in Settings > Linux.");
        return c;
    case Tool::Umu:
        if (!umuOk) {
            c.problem = QStringLiteral("umu-run was not found%1. Install umu-launcher, or pick another tool in Settings > Linux.")
                            .arg(prefs.umuRun.isEmpty() ? QString() : QStringLiteral(" at %1").arg(prefs.umuRun));
            return c;
        }
        c.program = umu;
        c.proton = proton;
        c.why = proton.isEmpty() ? QStringLiteral("umu-run with the Proton it fetches itself (no Proton build was found)")
                                 : QStringLiteral("umu-run with %1").arg(protonWhy);
        break;
    case Tool::Proton:
        if (proton.isEmpty()) {
            c.problem = QStringLiteral("No Proton build was found. Install Proton - Experimental through Steam, or pick a Proton folder in Settings > Linux.");
            return c;
        }
        c.program = QDir(proton).filePath(QStringLiteral("proton"));
        c.proton = proton;
        c.why = QStringLiteral("Proton %1 (no umu-run, so no container)").arg(protonWhy);
        break;
    case Tool::Wine:
        if (!wineOk) {
            c.problem = QStringLiteral("Wine was not found%1. Install Wine, or pick another tool in Settings > Linux.")
                            .arg(prefs.wine.isEmpty() ? QString() : QStringLiteral(" at %1").arg(prefs.wine));
            return c;
        }
        c.program = wine;
        c.why = QStringLiteral("Wine at %1 (Direct3D 12 needs vkd3d-proton in this Wine)").arg(wine);
        break;
    }
    c.tool = tool;
    return c;
}

QString prefixDir(const QString& runnerId) { return QDir(Paths::launcherDataDir()).filePath(QStringLiteral("prefixes/") + runnerId); }

QString driveC(const QString& prefix) { return QDir(prefix).filePath(QStringLiteral("pfx/drive_c")); }

QString recipeStamp(const RunnerSpec& spec, Tool tool)
{
    QStringList parts{QStringLiteral("1"), toolKey(tool), spec.linuxBuild.winetricks.join(QLatin1Char(','))};
    for (const RunnerSpec::LinuxBuild::PrefixFile& f : spec.linuxBuild.prefixFiles)
        parts << f.url << f.sha256 << f.cabMember << f.to << f.replaces.join(QLatin1Char(','));
    return QString::fromLatin1(QCryptographicHash::hash(parts.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

bool prefixReady(const RunnerSpec& spec, const QString& prefix, Tool tool) { return readStamp(prefix) == recipeStamp(spec, tool); }

namespace {
// Whether winetricks runs through umu-run (which brings its own): umu-run with no Proton folder known.
bool umuWinetricks(const Choice& c) { return c.tool == Tool::Umu && c.proton.isEmpty(); }
}

QStringList missingSetupTools(const RunnerSpec& spec, const QString& prefix, const Choice& choice, const Found& found)
{
    if (prefixReady(spec, prefix, choice.tool))
        return {};
    QStringList out;
    if (!spec.linuxBuild.winetricks.isEmpty() && !umuWinetricks(choice) && found.winetricks.isEmpty())
        out << QStringLiteral("winetricks");
    if (!spec.linuxBuild.prefixFiles.isEmpty()) {
        if (found.curl.isEmpty())
            out << QStringLiteral("curl");
        if (found.sha256sum.isEmpty())
            out << QStringLiteral("sha256sum");
        const bool cab = std::any_of(spec.linuxBuild.prefixFiles.cbegin(), spec.linuxBuild.prefixFiles.cend(),
                                     [](const RunnerSpec::LinuxBuild::PrefixFile& f) { return !f.cabMember.isEmpty(); });
        if (cab && found.cabextract.isEmpty())
            out << QStringLiteral("cabextract");
    }
    return out;
}

bool isWindowsProgram(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) && f.read(2) == "MZ";
}

QString shellQuote(const QString& s)
{
    QString out = s;
    out.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

QString setupScript(const Choice& choice, const RunnerSpec& spec, const QString& prefix, const Found& found)
{
    const auto q = shellQuote;
    const RunnerSpec::LinuxBuild& l = spec.linuxBuild;
    QStringList s;
    s << QStringLiteral("fail() { printf 'Error: %s\\n' \"$1\"; exit 1; }");
    s << QStringLiteral("P=%1").arg(q(prefix));
    const QString stamp = recipeStamp(spec, choice.tool);
    s << QStringLiteral("if [ \"$(cat \"$P/%1\" 2>/dev/null)\" != %2 ]; then").arg(QLatin1String(kStampFile), q(stamp));
    s << QStringLiteral("  echo %1").arg(q(QStringLiteral("Setting up the Wine prefix for %1 in %2 (once)...").arg(spec.name, prefix)));
    s << QStringLiteral("  mkdir -p \"$P\" || fail 'Could not make the prefix folder.'");
    QString init;
    switch (choice.tool) {
    case Tool::Proton: init = q(choice.program) + QStringLiteral(" run cmd /c exit 0"); break;
    case Tool::Umu:
    case Tool::Wine:
    case Tool::Auto: init = q(choice.program) + QStringLiteral(" cmd /c exit 0"); break;
    }
    s << QStringLiteral("  if [ ! -f \"$P/pfx/system.reg\" ]; then %1 || fail 'Could not create the Wine prefix.'; fi").arg(init);
    s << QStringLiteral("  [ -f \"$P/pfx/system.reg\" ] || fail 'The Wine prefix was not created (no pfx/system.reg).'");
    for (const QString& verb : l.winetricks) {
        QString cmd;
        if (umuWinetricks(choice)) {
            cmd = q(choice.program) + QStringLiteral(" winetricks -q ") + verb;
        } else {
            cmd = QStringLiteral("WINEPREFIX=\"$P/pfx\" ");
            const QString wine = choice.tool == Tool::Wine ? choice.program : protonWine(choice.proton, "wine");
            if (!wine.isEmpty())
                cmd += QStringLiteral("WINE=%1 ").arg(q(wine));
            if (const QString server = choice.tool == Tool::Wine ? QString() : protonWine(choice.proton, "wineserver"); !server.isEmpty())
                cmd += QStringLiteral("WINESERVER=%1 ").arg(q(server));
            cmd += q(found.winetricks.isEmpty() ? QStringLiteral("winetricks") : found.winetricks) + QStringLiteral(" -q ") + verb;
        }
        s << QStringLiteral("  echo %1").arg(q(QStringLiteral("winetricks %1...").arg(verb)));
        s << QStringLiteral("  %1 || fail %2").arg(cmd, q(QStringLiteral("winetricks %1 failed in %2.").arg(verb, prefix)));
    }
    s << QStringLiteral("  ok=1");
    for (const RunnerSpec::LinuxBuild::PrefixFile& f : l.prefixFiles) {
        const QString member = f.cabMember.toLower();
        const QString name = QFileInfo(f.to).fileName();
        QStringList hashes;
        for (const QString& h : f.replaces)
            hashes << h;
        s << QStringLiteral("  f=\"$P/pfx/drive_c/\"%1").arg(q(f.to));
        if (hashes.isEmpty())
            s << QStringLiteral("  if [ ! -e \"$f\" ]; then");
        else
            s << QStringLiteral("  if [ -f \"$f\" ] && case \"$(sha256sum \"$f\" | cut -d' ' -f1)\" in %1) true;; *) false;; esac; then").arg(hashes.join(QLatin1Char('|')));
        s << QStringLiteral("    echo %1").arg(q(QStringLiteral("Putting %1 in the prefix from %2...").arg(name, f.url)));
        s << QStringLiteral("    t=$(mktemp -d) && curl -fsSL --retry 3 -o \"$t/download\" %1").arg(q(f.url));
        s << QStringLiteral("    r=$?");
        if (!member.isEmpty()) {
            s << QStringLiteral("    [ $r -eq 0 ] && { cabextract -q -L -F %1 -d \"$t\" \"$t/download\"; r=$?; }").arg(q(member));
            s << QStringLiteral("    src=\"$t/\"%1").arg(q(member));
        } else {
            s << QStringLiteral("    src=\"$t/download\"");
        }
        s << QStringLiteral("    [ $r -eq 0 ] && { printf '%s  %s\\n' %1 \"$src\" | sha256sum -c --status; r=$?; }").arg(f.sha256);
        s << QStringLiteral("    [ $r -eq 0 ] && { mkdir -p \"$(dirname \"$f\")\" && { [ ! -f \"$f\" ] || cp -f \"$f\" \"$f.xsemu-replaced\"; } && cp -f \"$src\" \"$f.xsemu-new\" && mv -f \"$f.xsemu-new\" \"$f\"; r=$?; rm -f \"$f.xsemu-new\"; }");
        s << QStringLiteral("    rm -rf \"$t\"");
        s << QStringLiteral("    if [ $r -ne 0 ]; then ok=0; echo %1; fi")
                 .arg(q(QStringLiteral("Warning: %1 could not be put in the prefix (download, unpack or SHA-256 check failed); the next run tries again.").arg(name)));
        s << QStringLiteral("  fi");
    }
    s << QStringLiteral("  if [ $ok -eq 1 ]; then printf '%s\\n' %1 > \"$P/%2\" || fail 'Could not write the prefix stamp.'; fi").arg(q(stamp), QLatin1String(kStampFile));
    s << QStringLiteral("fi");
    switch (choice.tool) {
    case Tool::Proton: s << QStringLiteral("exec %1 run \"$@\"").arg(q(choice.program)); break;
    case Tool::Umu:
    case Tool::Wine:
    case Tool::Auto: s << QStringLiteral("exec %1 \"$@\"").arg(q(choice.program)); break;
    }
    return s.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString windowsPath(const QString& hostPath)
{
    if (hostPath.isEmpty())
        return {};
    QString clean = QDir::cleanPath(QDir::fromNativeSeparators(hostPath));
    if (!clean.startsWith(QLatin1Char('/')))
        clean = QDir::cleanPath(QDir::current().absoluteFilePath(clean));
    return QStringLiteral("Z:") + clean.replace(QLatin1Char('/'), QLatin1Char('\\'));
}

QList<QPair<QString, QString>> windowsTokens(const QList<QPair<QString, QString>>& tokens)
{
    static const QStringList paths{QStringLiteral("gameDir"), QStringLiteral("gameExe"), QStringLiteral("gameExeDir"),
                                   QStringLiteral("runnerDir"), QStringLiteral("installDir"), QStringLiteral("cacheDir")};
    QList<QPair<QString, QString>> out = tokens;
    for (auto& [name, value] : out) {
        if (paths.contains(name))
            value = windowsPath(value);
    }
    return out;
}

QString windowsValue(const QString& value)
{
    if (!value.startsWith(QLatin1String("Z:\\")))
        return value;
    QString out = value;
    return out.replace(QLatin1Char('/'), QLatin1Char('\\'));
}

RunnerCall windowsCall(const RunnerSpec& spec, const QList<QPair<QString, QString>>& hostTokens, const QStringList& argumentTemplate,
                       const QHash<QString, bool>& choices, const QVariantMap& overrides)
{
    spec.processEnvironment(hostTokens, choices, true, overrides); // the folders, on the host side
    const QList<QPair<QString, QString>> tokens = windowsTokens(hostTokens);
    RunnerCall call;
    call.environment = spec.processEnvironment(tokens, choices, false, overrides);
    for (const QString& name : call.environment.keys()) {
        const QString value = call.environment.value(name);
        if (const QString w = windowsValue(value); w != value)
            call.environment.insert(name, w);
    }
    // a path the runner's own entries name that no token gave, such as an adopted install's cache
    // folder (RunnerSpec::adoptedValue), is a host path too
    for (const auto& [name, unused] : spec.environment) {
        Q_UNUSED(unused);
        if (const QString value = call.environment.value(name); value.startsWith(QLatin1Char('/')))
            call.environment.insert(name, windowsPath(value));
    }
    for (const QString& arg : RunnerSpec::expand(argumentTemplate, tokens))
        call.arguments << windowsValue(arg);
    return call;
}

RunnerCall windowsCall(const RunnerSpec& spec, const QList<QPair<QString, QString>>& hostTokens, const QHash<QString, bool>& choices,
                       const QVariantMap& overrides)
{
    RunnerCall call = windowsCall(spec, hostTokens, {}, choices, overrides);
    for (const QString& arg : spec.runArguments(windowsTokens(hostTokens), choices, overrides))
        call.arguments << windowsValue(arg);
    return call;
}

Prefs prefs(const AppSettings& settings)
{
    return Prefs{toolFromKey(settings.linuxTool()), settings.linuxUmuRun(), settings.linuxProton(), settings.linuxWine()};
}

Launch forRunner(const RunnerSpec& spec, const AppSettings& settings, const QProcessEnvironment& env)
{
    Launch l;
    l.found = discover(env);
    l.gpuVendorId = HardwareInfo::read().gpuVendorId;
    l.choice = choose(l.found, prefs(settings), l.gpuVendorId);
    l.prefix = prefixDir(spec.id);
    if (!l.choice.problem.isEmpty()) {
        l.problem = l.choice.problem;
    } else if (const QStringList missing = missingSetupTools(spec, l.prefix, l.choice, l.found); !missing.isEmpty()) {
        l.problem = QStringLiteral("Setting up %1's Wine prefix needs %2, which %3 not installed. Install %4 with your distribution's package manager.")
                        .arg(spec.name, missing.join(QStringLiteral(", ")), missing.size() == 1 ? QStringLiteral("is") : QStringLiteral("are"),
                             missing.size() == 1 ? QStringLiteral("it") : QStringLiteral("them"));
    }
    return l;
}

QStringList sharedFolders(const RunnerSpec& spec, const QString& gameDir)
{
    QStringList out{gameDir, spec.installDir(), spec.homeDir(), Paths::modsDir()};
    out.removeAll(QString());
    out.removeDuplicates();
    return out;
}

Wrapped wrap(const Choice& choice, const RunnerSpec& spec, const QString& prefix, const QString& program, const QStringList& arguments,
             const QProcessEnvironment& env, quint32 gpuVendorId, const QStringList& sharedFolders,
             const QList<QPair<QString, QString>>& tokens, const Found& found)
{
    Wrapped w;
    w.environment = env;
    QProcessEnvironment& e = w.environment;
    switch (choice.tool) {
    case Tool::Umu:
        e.insert(QStringLiteral("WINEPREFIX"), prefix);
        if (!e.contains(QStringLiteral("GAMEID")))
            e.insert(QStringLiteral("GAMEID"), QStringLiteral("umu-default"));
        if (!choice.proton.isEmpty())
            e.insert(QStringLiteral("PROTONPATH"), choice.proton);
        break;
    case Tool::Proton:
        e.remove(QStringLiteral("WINEPREFIX"));
        e.insert(QStringLiteral("STEAM_COMPAT_DATA_PATH"), prefix);
        e.insert(QStringLiteral("STEAM_COMPAT_CLIENT_INSTALL_PATH"), found.steamRoot.isEmpty() ? prefix : found.steamRoot);
        break;
    case Tool::Wine:
    case Tool::Auto: e.insert(QStringLiteral("WINEPREFIX"), QDir(prefix).filePath(QStringLiteral("pfx"))); break;
    }
    if (choice.tool == Tool::Umu) {
        // pressure-vessel shares the home folder; anything outside it must be named to be writable inside
        const QString h = QDir::cleanPath(home(env)) + QLatin1Char('/');
        QStringList rw = e.value(QStringLiteral("PRESSURE_VESSEL_FILESYSTEMS_RW")).split(QLatin1Char(':'), Qt::SkipEmptyParts);
        for (const QString& folder : QStringList{prefix} + sharedFolders) {
            const QString clean = QDir::cleanPath(QFileInfo(folder).absoluteFilePath());
            if (!folder.isEmpty() && !(clean + QLatin1Char('/')).startsWith(h) && !rw.contains(clean))
                rw << clean;
        }
        if (!rw.isEmpty())
            e.insert(QStringLiteral("PRESSURE_VESSEL_FILESYSTEMS_RW"), rw.join(QLatin1Char(':')));
    }
    for (const auto& [name, value] : wineEnvironment(spec, gpuVendorId)) {
        const QString v = RunnerSpec::expand(value, tokens);
        e.insert(name, v);
        if ((name.endsWith(QLatin1String("_PATH")) || name.endsWith(QLatin1String("_DIR"))) && QDir::isAbsolutePath(v))
            QDir().mkpath(v);
    }
    w.program = QStringLiteral("/bin/sh");
    w.arguments = QStringList{QStringLiteral("-c"), setupScript(choice, spec, prefix, found), QStringLiteral("xsemu-wine"), program} + arguments;
    return w;
}

}
