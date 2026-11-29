#include "Runner.h"

#include "Paths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QThread>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

QString RunnerSpec::pinnedVersion() const
{
    if (install == Install::ReleaseAsset)
        return releaseTag;
    if (install == Install::BuildFromSource)
        return custom ? commit : commit.left(7);
    return {};
}

QString RunnerSpec::precacheUnsupportedReason() const
{
    return QStringLiteral("%1 has no shader pre-cache; it builds what it needs while the game runs.").arg(name);
}

bool RunnerSpec::isPinned() const
{
#ifndef Q_OS_WIN
    if (windowsOnly)
        return false;
#endif
    switch (install) {
    case Install::BuiltIn: return true;
    case Install::ReleaseAsset: return !releaseTag.isEmpty() && !assetName.isEmpty() && assetSha256.size() == 64;
    case Install::BuildFromSource: return commit.size() == 40;
    }
    return false;
}

QString RunnerSpec::downloadUrl() const
{
    if (!assetUrl.isEmpty())
        return assetUrl;
    return QStringLiteral("https://github.com/%1/releases/download/%2/%3").arg(repo, releaseTag, assetName);
}

QString RunnerSpec::dataDir() const { return Paths::runnerDir(id); }
QString RunnerSpec::installDir() const
{
    return QDir(dataDir()).filePath(install == Install::BuildFromSource ? QStringLiteral("bin") : QStringLiteral("app"));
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
            {QStringLiteral("runnerDir"), native(dataDir())},
            {QStringLiteral("installDir"), native(installDir())},
            {QStringLiteral("cacheDir"), native(resolvedCacheDir())},
            {QStringLiteral("jobs"), QString::number(qMax(1, QThread::idealThreadCount()))},
            {QStringLiteral("rtFlag"), QStringLiteral("--no-rt")},
            {QStringLiteral("hostHwnd"), QStringLiteral("0x%1").arg(hostHwnd, 0, 16)}};
}

QString RunnerSpec::resolvedCacheDir() const
{
    if (cacheDir.isEmpty())
        return {};
    const QString d = QDir::cleanPath(expand(cacheDir, {{QStringLiteral("runnerDir"), dataDir()}, {QStringLiteral("installDir"), installDir()}}));
    return QDir::isAbsolutePath(d) ? d : QDir(Paths::localAppDataDir()).filePath(d);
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

QStringList RunnerSpec::settingArguments(const QVariantMap& overrides, const QList<QPair<QString, QString>>& tokens) const
{
    QStringList out;
    for (const Setting& s : settings) {
        const QString value = settingValue(s, overrides);
        if (s.arguments.isEmpty() || value.isEmpty())
            continue;
        QList<QPair<QString, QString>> values = tokens;
        values << qMakePair(QStringLiteral("value"), value);
        out << expand(s.arguments, values);
    }
    return out;
}

QProcessEnvironment RunnerSpec::processEnvironment(const QList<QPair<QString, QString>>& values, const QHash<QString, bool>& choices,
                                                   bool prepareDirectories, const QVariantMap& overrides) const
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const QString& name : clearEnvironment)
        env.remove(name);
    QList<QPair<QString, QString>> all = environment;
    for (const Option& o : options) {
        if (optionOn(o, choices))
            all += o.environment;
    }
    all += settingEnvironment(overrides);
    for (const auto& [name, value] : all) {
        const QString v = expand(value, values);
        env.insert(name, v);
        if (prepareDirectories && !v.isEmpty() && name.endsWith(QLatin1String("_DIR")))
            QDir().mkpath(v);
    }
    return env;
}

QString RunnerSpec::writeConfig(const QList<QPair<QString, QString>>& values) const
{
    if (configFile.isEmpty())
        return {};
    const auto quoted = [](QString s) {
        s.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('"'), QLatin1String("\\\""));
        return QLatin1Char('"') + s + QLatin1Char('"');
    };
    QString text = QStringLiteral("# Written by XSEmu Launcher before every run and pre-cache of %1; changes here are replaced.\n[paths]\n").arg(name);
    for (const ConfigPath& p : configPaths) {
        const QString value = expand(p.value, values);
        if (value.isEmpty())
            continue;
        const QString path = QDir::toNativeSeparators(QDir::cleanPath(value));
        if (p.create && !QDir().mkpath(path))
            return QStringLiteral("XSEmu Launcher could not create %1.").arg(path);
        text += p.key + QStringLiteral(" = ") + quoted(path) + QLatin1Char('\n');
    }
    const QString file = QDir::cleanPath(expand(configFile, values));
    QDir().mkpath(QFileInfo(file).absolutePath());
    QSaveFile f(file);
    if (!f.open(QIODevice::WriteOnly) || f.write(text.toUtf8()) < 0 || !f.commit())
        return QStringLiteral("XSEmu Launcher could not write %1: %2").arg(QDir::toNativeSeparators(file), f.errorString());
    return {};
}

QString RunnerSpec::cloneUrl() const
{
    if (repo.contains(QLatin1String("://")) || QDir::isAbsolutePath(repo))
        return repo; // a feed may point at a local repository
    return QStringLiteral("https://github.com/%1.git").arg(repo);
}

QStringList RunnerSpec::fetchUrls() const { return remotes.isEmpty() ? QStringList{cloneUrl()} : remotes; }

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
    for (const QString& a : args)
        out << expand(a, values);
    return out;
}

namespace Runners {

namespace {

QList<RunnerSpec> build()
{
    QList<RunnerSpec> list;

    RunnerSpec x;
    x.id = QLatin1String(XSEmu);
    x.name = QStringLiteral("XSEmu Core");
    x.summary = QStringLiteral("Built in. Embeds the game in this window.");
    x.repo = QStringLiteral("zortos293/xsemu");
    x.licence = QStringLiteral("GPL-3.0-or-later");
    x.install = RunnerSpec::Install::BuiltIn;
    x.precacheMethod = QStringLiteral("Built-in warm-up");
    x.stop = RunnerSpec::Stop::ControlPipe;
    x.embed = RunnerSpec::Embed::HostHandle;
    x.canPause = true;
    x.canOverlay = true;
    list << x;

    // Third-party runners, read from each repository at the pinned commit or release. Both VIctory
    // forks publish no releases: they are built on this PC from the pinned commit (we never
    // redistribute builds). Neither may be reparented: the game's top-level window lives on its game
    // thread, which stalls for seconds, and keyboard input is gated on it being the foreground window.
    // Both read [paths] from VICTORY_CONFIG and stop when it names a file that is not there, and both
    // refuse keys they do not know: only game_dir, cache_dir and data_dir are written. The cache and data
    // sit beside the install (bin\), so they move with the runner.
    const QString victoryCache = QStringLiteral("{runnerDir}/cache");
    const QList<QPair<QString, QString>> victoryEnvironment = {{QStringLiteral("VICTORY_CONFIG"), QStringLiteral("{runnerDir}/data/victory.toml")},
                                                               {QStringLiteral("VICTORY_CACHE_DIR"), victoryCache},
                                                               {QStringLiteral("VICTORY_DATA_DIR"), QStringLiteral("{runnerDir}/data")}};
    const QList<RunnerSpec::ConfigPath> victoryPaths = {{QStringLiteral("game_dir"), QStringLiteral("{gameDir}"), false},
                                                        {QStringLiteral("cache_dir"), victoryCache, true},
                                                        {QStringLiteral("data_dir"), QStringLiteral("{runnerDir}/data"), true}};
    RunnerSpec v1;
    v1.id = QStringLiteral("victory-7900xtx");
    v1.name = QStringLiteral("VIctory 7900 XTX");
    v1.repo = QStringLiteral("avatarmanz/VIctory-7900XTX");
    v1.badge = QStringLiteral("AMD");
    v1.recommendFor = RunnerSpec::Vendor::Amd;
    v1.recommendWhy = QStringLiteral("VIctory 7900 XTX has code paths written for Radeon GPUs");
    v1.recommendMinRamBytes = 64ULL * 1024 * 1024 * 1024;
    v1.summary = QStringLiteral("VIctory fork with code paths for Radeon GPUs.");
    v1.licence = QStringLiteral("GPL-3.0");
    v1.note = QStringLiteral("Needs 64 GB of RAM. Its GitHub repository was deleted; XSEmu Launcher builds the audited commit from the upstream VIctory repository.");
    v1.windowsOnly = true;
    v1.install = RunnerSpec::Install::BuildFromSource;
    v1.commit = QStringLiteral("c9c932cbcc38defd8f1683d62dd298187f565031");
    v1.tree = QStringLiteral("2c208def544ad8df2b06a6da082522554b73f8cf");
    // the fork's own GitHub repository (and its author's account) is gone: the pinned commit is fetched
    // from the upstream VIctory repository, which carries it, and from a mirror of the fork
    v1.remotes = {QStringLiteral("https://github.com/Marvisak/VIctory.git"),
                  QStringLiteral("https://git.gtahub.st/github/avatarmanz--VIctory-7900XTX.git")};
    v1.toolchains = {QStringLiteral("git"), QStringLiteral("msvc"), QStringLiteral("rust")};
    v1.buildSteps = {{QStringLiteral("cargo"), QStringLiteral("build"), QStringLiteral("--locked"), QStringLiteral("--profile"), QStringLiteral("diag"),
                      QStringLiteral("-p"), QStringLiteral("victory"), QStringLiteral("--features"), QStringLiteral("diagnostics")}};
    v1.artifacts = {{QStringLiteral("diag/victory.exe"), QStringLiteral("victory.exe")}};
    v1.executable = QStringLiteral("victory.exe");
    v1.buildNote = QStringLiteral("VIctory 7900 XTX is built from source on this PC. It needs Git, Rust and the Visual Studio C++ build tools (installed if missing) and can take a while; build times have not been measured yet.");
    v1.launchArgs = {QStringLiteral("run"), QStringLiteral("{gameExe}"), QStringLiteral("--execute"), QStringLiteral("--console"), QStringLiteral("{console}")};
    // runs with VICTORY_PIPELINE_BOOK=1 write every pipeline the title creates to known-pipelines.bin, and
    // the library lists those it drew with in early-pipelines.txt; "warm --used" builds keys in both
    v1.environment = victoryEnvironment + QList<QPair<QString, QString>>{{QStringLiteral("VICTORY_PIPELINE_BOOK"), QStringLiteral("1")}};
    v1.configFile = QStringLiteral("{runnerDir}/data/victory.toml");
    v1.configPaths = victoryPaths;
    v1.precache = {{{QStringLiteral("shaders"), QStringLiteral("--jobs"), QStringLiteral("{jobs}"), QStringLiteral("{gameDir}")}, QStringLiteral("victory-shaders"), false,
                    RunnerSpec::PrecacheCancel::Kill, QStringLiteral("Translating shaders")},
                   {{QStringLiteral("warm"), QStringLiteral("--used"), QStringLiteral("--jobs"), QStringLiteral("{jobs}")}, QStringLiteral("victory-warm"), false,
                    RunnerSpec::PrecacheCancel::Kill, QStringLiteral("Building pipelines"),
                    {QStringLiteral("{cacheDir}/pipelines/known-pipelines.bin"), QStringLiteral("{cacheDir}/pipelines/early-pipelines.txt")},
                    QStringLiteral("Play once with VIctory 7900 XTX to record pipelines; the next warm-up builds them.")}};
    v1.precacheNote = QStringLiteral("Translates every shader in the game, then builds the pipelines earlier runs used. Its warm-up wants 64 GB of RAM.");
    v1.precacheMethod = QStringLiteral("Shaders + warm --used");
    v1.cacheDir = victoryCache;
    // its source reads the size the title renders at (victory-loader resolution.rs, the title's own
    // five modes) and the stand-in light of ambient.rs; neither has any interface but the environment
    v1.settings = {{QStringLiteral("output"), QStringLiteral("Output size"),
                    QStringLiteral("VICTORY_OUTPUT: the size the title renders at, from its own list of display modes. Sharper and slower as it grows."),
                    {QStringLiteral("Default (the title's)"), QStringLiteral("720p"), QStringLiteral("1080p"), QStringLiteral("1440p"), QStringLiteral("4K")},
                    {QString(), QStringLiteral("1280x720"), QStringLiteral("1920x1080"), QStringLiteral("2560x1440"), QStringLiteral("3840x2160")},
                    QStringLiteral("VICTORY_OUTPUT"), {}}};
    v1.options = {{QStringLiteral("ambient"), QStringLiteral("Author's light estimate"),
                   QStringLiteral("A stand-in for the indirect light the title traces rays for (VICTORY_AMBIENT=0.8, VICTORY_AMBIENT_AIR=1.5). "
                                  "Off, rooms with no lamp are black. Not the game's own lighting."),
                   false,
                   {{QStringLiteral("VICTORY_AMBIENT"), QStringLiteral("0.8")}, {QStringLiteral("VICTORY_AMBIENT_AIR"), QStringLiteral("1.5")}}}};
    v1.stop = RunnerSpec::Stop::SysCommandClose;
    v1.stopGraceMs = 5000;
    v1.embed = RunnerSpec::Embed::Docked;
    list << v1;

    RunnerSpec v2 = v1;
    v2.id = QStringLiteral("victory-dexnom");
    v2.name = QStringLiteral("VIctory (DexNom)");
    v2.repo = QStringLiteral("DexNom/VIctory");
    // the 7900 XTX sources above are not this fork's: its own repository first, then upstream, which
    // also carries 64bd58f (a deleted fork must not take the runner with it)
    v2.remotes = {QStringLiteral("https://github.com/DexNom/VIctory.git"), QStringLiteral("https://github.com/Marvisak/VIctory.git")};
    v2.badge = QStringLiteral("AMD (tested on RX 7900 XTX)");
    v2.recommendWhy = QStringLiteral("VIctory (DexNom) is tested on a Radeon RX 7900 XTX");
    v2.recommendMinRamBytes = 0;
    v2.summary = QStringLiteral("VIctory fork tested on a Radeon RX 7900 XTX.");
    // this fork has no Series S mode: its launch always asks the game for the Series X preset
    v2.consoleOnly = QStringLiteral("anaconda");
    v2.note = QStringLiteral("Runs as Series X only: this fork has no Series S mode, so games that use it always start as Series X.");
    v2.environment = victoryEnvironment;
    // the 7900 XTX's switches are not this fork's: 64bd58f has no VICTORY_OUTPUT and its light is
    // VICTORY_AMBIENT_FALLBACK, so it keeps none of them
    v2.options.clear();
    v2.settings.clear();
    v2.commit = QStringLiteral("64bd58f5fb794216894bc0e33e03a3a64d19c347");
    v2.tree = QStringLiteral("34844940e7b4325f8c7cc5a202b29460d29cfa74");
    // the BCPack format tables the build embeds, fetched from where its own setup script fetches them
    v2.fetches = {{QStringLiteral("https://raw.githubusercontent.com/Marvisak/VIctory/2849477415a46f5a079c85cf3e64a3dff32f713c/crates/victory-formats/src/bcpack-tables.bin"),
                   QStringLiteral("1f1d4760419202bb5672f0c428ce51e456b5d08fbaec8f371d043fd94e01c36b"),
                   QStringLiteral("crates/victory-formats/src/bcpack-tables.bin")}};
    v2.buildSteps = {{QStringLiteral("cargo"), QStringLiteral("build"), QStringLiteral("--locked"), QStringLiteral("--release"), QStringLiteral("-p"), QStringLiteral("victory"),
                      QStringLiteral("--features"), QStringLiteral("diagnostics"), QStringLiteral("--bins"), QStringLiteral("--target"), QStringLiteral("x86_64-pc-windows-msvc")}};
    v2.artifacts = {{QStringLiteral("x86_64-pc-windows-msvc/release/victory.exe"), QStringLiteral("victory.exe")}};
    v2.buildNote = QStringLiteral("VIctory (DexNom) is built from source on this PC. It needs Git, Rust and the Visual Studio C++ build tools (installed if missing) and can take a while; build times have not been measured yet.");
    v2.launchArgs = {QStringLiteral("run"), QStringLiteral("{gameExe}"), QStringLiteral("--execute"), QStringLiteral("--console"), QStringLiteral("{console}"), QStringLiteral("{rtFlag}")};
    v2.precache = {{{QStringLiteral("warm"), QStringLiteral("{rtFlag}"), QStringLiteral("--jobs"), QStringLiteral("{jobs}"), QStringLiteral("{gameDir}")}, QStringLiteral("victory-dexnom"), false,
                    RunnerSpec::PrecacheCancel::Kill, QStringLiteral("Translating shaders")}};
    v2.precacheNote = QStringLiteral("Translates the game's shaders and builds its compute pipelines.");
    v2.precacheMethod = QStringLiteral("victory.exe warm");
    list << v2;

    // stellarr-studio/kelvaroq v0.2.0 (0a3c30d): vendor-neutral and capability-probed, measured on an
    // RTX 5080. Its keyboard input needs its own top-level window in the foreground and its swap chain
    // binds to the first visible top-level window, so it is never reparented: it keeps its own window.
    RunnerSpec k;
    k.id = QStringLiteral("kelvaroq");
    k.name = QStringLiteral("Kelvaroq");
    k.repo = QStringLiteral("stellarr-studio/kelvaroq");
    k.badge = QStringLiteral("Vendor-neutral \u00B7 tuned on RTX 5080");
    k.recommendFor = RunnerSpec::Vendor::Nvidia;
    k.recommendWhy = QStringLiteral("Kelvaroq is vendor-neutral and was tuned on an RTX 5080");
    k.summary = QStringLiteral("Vendor-neutral; its authors measured it on a GeForce RTX 5080.");
    k.licence = QStringLiteral("GPL-3.0");
    k.note = QStringLiteral("Kelvaroq reports the game's licence as active and always runs offline; XSEmu Core's offline store error does not apply to it.");
    k.windowsOnly = true;
    k.install = RunnerSpec::Install::ReleaseAsset;
    k.releaseTag = QStringLiteral("v0.2.0");
    k.assetName = QStringLiteral("Kelvaroq-0.2.0-windows-x64.zip");
    k.assetSha256 = QStringLiteral("c2f99a3cdaab06bcf025d0f5a1b0c25143dd8ce7edfd4362edbfd84f9d1d5885");
    k.executable = QStringLiteral("native/kelvaroq-engine.exe");
    k.fileSha256 = {{QStringLiteral("native/kelvaroq-engine.exe"), QStringLiteral("1b3efe68185bd2dc8c7bf36fa8c087c6459dacb09dc61db4881970c9c84d6eae")}};
    k.copyFiles = {{QStringLiteral("vcruntime140.dll"), QStringLiteral("native/vcruntime140.dll")}};
    k.launchArgs = {QStringLiteral("run"), QStringLiteral("{gameExe}"), QStringLiteral("--console"), QStringLiteral("{console}"), QStringLiteral("--execute")};
    k.environment = {{QStringLiteral("VICTORY_GAME_DIR"), QStringLiteral("{gameExeDir}")},
                     {QStringLiteral("VICTORY_CACHE_DIR"), QStringLiteral("{runnerDir}/cache")},
                     {QStringLiteral("VICTORY_DATA_DIR"), QStringLiteral("{runnerDir}/data")},
                     {QStringLiteral("VICTORY_LOG"), QStringLiteral("info")}};
    k.precache = {{{QStringLiteral("precompile"), QStringLiteral("--check")}, QStringLiteral("kelvaroq"), true, RunnerSpec::PrecacheCancel::Kill, QStringLiteral("Checking what to build"),
                   {}, QStringLiteral("Play once with Kelvaroq, then warm up.")},
                  {{QStringLiteral("precompile")}, QStringLiteral("kelvaroq"), false, RunnerSpec::PrecacheCancel::CloseStdin, QStringLiteral("Building pipelines")}};
    k.precacheNote = QStringLiteral("Kelvaroq learns which pipelines a game needs while it plays, so its pre-cache has work only after the game ran once with it.");
    k.precacheMethod = QStringLiteral("Shader preload");
    k.cacheDir = QStringLiteral("{runnerDir}/cache");
    k.windowReadyLine = QStringLiteral("presenting to a window");
    k.stop = RunnerSpec::Stop::SysCommandClose;
    k.stopGraceMs = 10000;
    k.embed = RunnerSpec::Embed::Docked;

    // rpatty-dev/PercyScarlett v1.0.0: a VIctory-lineage runtime (credits fxceless's victory-fork,
    // ScarlettPort and XCL) for an 8 GB NVIDIA card, measured on an RTX 2060 SUPER. The release is a zip
    // with one top-level folder and Windows-style separators; its play.bat is the documented entry and
    // the command line below is that bat's, verbatim. It declares no pre-cache: its first visit to a
    // scene compiles that scene's pipelines, and the cache is reused after that (its `victory.exe warm`
    // needs a hash list from a prior run, so wiring it needs a run first).
    RunnerSpec pc;
    pc.id = QStringLiteral("percyscarlett");
    pc.name = QStringLiteral("PercyScarlett");
    pc.repo = QStringLiteral("rpatty-dev/PercyScarlett");
    pc.badge = QStringLiteral("NVIDIA \u00B7 8 GB card");
    pc.recommendFor = RunnerSpec::Vendor::Nvidia;
    pc.recommendWhy = QStringLiteral("PercyScarlett was tuned on an 8 GB RTX 2060 SUPER");
    pc.recommendMinRamBytes = 16ull * 1024 * 1024 * 1024;
    pc.summary = QStringLiteral("VIctory lineage for 8 GB NVIDIA cards: reaches the opening prison scene, a few frames a second.");
    pc.licence = QStringLiteral("GPL-3.0");
    pc.note = QStringLiteral("PercyScarlett always runs the game as a Series S, whatever the game's console setting (its play.bat passes --console series-s). "
                             "Its first visit to a scene compiles that scene's pipelines, so the picture can be dark or incomplete for the first minutes; the cache is kept for later runs. "
                             "It reports the game's licence as active.");
    pc.windowsOnly = true;
    pc.install = RunnerSpec::Install::ReleaseAsset;
    pc.releaseTag = QStringLiteral("v1.0.0");
    pc.assetName = QStringLiteral("PercyScarlett_v1.0.0_runtime_Win64.zip");
    pc.assetSha256 = QStringLiteral("776770c03bed58b58141b59f97dc6062b6e252804eca91454871996a97531fad");
    pc.executable = QStringLiteral("victory.exe");
    pc.fileSha256 = {{QStringLiteral("victory.exe"), QStringLiteral("45a8140d3bde7ce45c436d300406b1b8b4ea54f28ed115f340e007eea8702531")}};
    pc.launchArgs = {QStringLiteral("run"), QStringLiteral("{gameExe}"), QStringLiteral("--execute"), QStringLiteral("--console"), QStringLiteral("series-s")};
    // its runtime defaults its cache and its persistent title storage to %LOCALAPPDATA%\victory, which
    // would leave them behind when the runner is moved: these two put them in the runner's own folder,
    // the way every other runner here does, and its own build errors out asking for them by name if it
    // cannot find a user directory
    pc.environment = {{QStringLiteral("VICTORY_LEVELS_ON_DEMAND"), QStringLiteral("1")},
                      {QStringLiteral("VICTORY_GAME_DIR"), QStringLiteral("{gameExeDir}")},
                      {QStringLiteral("VICTORY_CACHE_DIR"), QStringLiteral("{runnerDir}/cache")},
                      {QStringLiteral("VICTORY_DATA_DIR"), QStringLiteral("{runnerDir}/data")}};
    pc.cacheDir = QStringLiteral("{runnerDir}/cache");
    pc.stop = RunnerSpec::Stop::CloseWindow;
    pc.stopGraceMs = 10000;
    pc.embed = RunnerSpec::Embed::Docked;

    RunnerSpec nv;
    nv.id = QStringLiteral("victory-nvidia");
    nv.name = QStringLiteral("VIctory-NVIDIA");
    nv.repo = QStringLiteral("trustno1-coder/VIctory-NVIDIA");
    nv.badge = QStringLiteral("NVIDIA RTX");
    nv.recommendFor = RunnerSpec::Vendor::Nvidia;
    nv.recommendWhy = QStringLiteral("VIctory-NVIDIA is tuned for NVIDIA RTX GPUs");
    nv.summary = QStringLiteral("VIctory fork for NVIDIA RTX, with DLSS and optional frame generation.");
    nv.licence = QStringLiteral("GPL-3.0");
    nv.note = QStringLiteral("Starts in Series S mode. DLSS needs NVIDIA's files, which this release does not include. "
                             "The runner can fetch optional graphics components itself, including the Direct3D 12 runtime on Windows 10.");
    nv.windowsOnly = true;
    nv.install = RunnerSpec::Install::ReleaseAsset;
    nv.releaseTag = QStringLiteral("v2026.11.28.03");
    nv.assetName = QStringLiteral("victory.exe");
    nv.assetSha256 = QStringLiteral("1039c044bbb67760323f3abff7d17b924997c82c09a3ed5834eedb2e11528d8f");
    nv.executable = nv.assetName;
    nv.launchArgs = {QStringLiteral("play"), QStringLiteral("{gameExe}"), QStringLiteral("--series-s")};
    nv.environment = {{QStringLiteral("VICTORY_HOME"), QStringLiteral("{runnerDir}")},
                      {QStringLiteral("VICTORY_GAME_DIR"), QStringLiteral("{gameExeDir}")},
                      {QStringLiteral("VICTORY_CACHE_DIR"), QStringLiteral("{runnerDir}/cache")},
                      {QStringLiteral("VICTORY_DATA_DIR"), QStringLiteral("{runnerDir}/data")},
                      {QStringLiteral("VICTORY_PIPELINE_BOOK"), QStringLiteral("1")},
                      {QStringLiteral("VICTORY_HOST_WAVE"), QStringLiteral("32")}};
    nv.clearEnvironment = {QStringLiteral("VICTORY_CONFIG"), QStringLiteral("VICTORY_KEYS")};
    // `victory play` clears every other VICTORY_* variable it was started with, so a switch has to be
    // an argument. Its F1 menu saves VICTORY_MENU_* choices to victory-settings.txt and reads them
    // over its own --fps/--dlss/--framegen flags, so only what wins over that file is offered here:
    // `--set` is applied after the saved choices (play.rs, settings()). DLSS and frame generation
    // stay in its F1 menu, which is where the file those two live in is written.
    nv.settings = {{QStringLiteral("fps"), QStringLiteral("Frame rate cap"),
                    QStringLiteral("VICTORY_FRAME_INTERVAL_US: the rate frames begin at, over whatever the F1 menu saved. 30 is the title's own rate."),
                    {QStringLiteral("Default (no cap)"), QStringLiteral("30"), QStringLiteral("60"), QStringLiteral("120")},
                    {QString(), QStringLiteral("33333"), QStringLiteral("16667"), QStringLiteral("8333")},
                    {}, {QStringLiteral("--set"), QStringLiteral("VICTORY_FRAME_INTERVAL_US={value}")}}};
    nv.cacheDir = QStringLiteral("{runnerDir}/cache");
    nv.precache = {{{QStringLiteral("warm")}, QStringLiteral("victory-warm"), false,
                    RunnerSpec::PrecacheCancel::Kill, QStringLiteral("Building pipelines"),
                    {QStringLiteral("{cacheDir}/pipelines/known-pipelines.bin")},
                    QStringLiteral("Play once with VIctory-NVIDIA to record pipelines, then warm up.")}};
    nv.precacheNote = QStringLiteral("Builds pipelines recorded while playing with VIctory-NVIDIA. Play once before starting a pre-cache.");
    nv.precacheMethod = QStringLiteral("victory.exe warm");
    list << nv << k << pc;

    RunnerSpec xv;
    xv.id = QStringLiteral("xvalkyrie");
    xv.name = QStringLiteral("XValkyrie");
    xv.repo = QStringLiteral("sammwyy/xvalkyrie");
    xv.badge = QStringLiteral("Experimental");
    xv.summary = QStringLiteral("Xbox One and Series compatibility layer. GTA VI playability has not been verified.");
    xv.licence = QStringLiteral("GPL-3.0");
    xv.windowsOnly = true;
    xv.install = RunnerSpec::Install::ReleaseAsset;
    xv.releaseTag = QStringLiteral("0.0.8");
    xv.assetName = QStringLiteral("XValkyrie-Win-x86_64-Portable.zip");
    xv.assetSha256 = QStringLiteral("0b2d50694c0300965847c2fff73ffea69c3f31cd8f0a7c155eb0888799949ecf");
    xv.executable = QStringLiteral("xvboot.exe");
    // `xvboot exec TITLE [--allow-missing] [--trace] [--mute] [--backend d3d11|vulkan]`: the backend
    // is the one switch a player picks; without it its window's Options > Graphics choice applies.
    xv.launchArgs = {QStringLiteral("exec"), QStringLiteral("{gameExe}")};
    xv.settings = {{QStringLiteral("backend"), QStringLiteral("Graphics backend"),
                    QStringLiteral("--backend: without it the choice in its own window's Options > Graphics applies. Vulkan needs the Vulkan DLLs its release ships beside xvboot.exe."),
                    {QStringLiteral("Default (Direct3D 11)"), QStringLiteral("Direct3D 11"), QStringLiteral("Vulkan")},
                    {QString(), QStringLiteral("d3d11"), QStringLiteral("vulkan")},
                    {}, {QStringLiteral("--backend"), QStringLiteral("{value}")}}};
    list << xv;

    RunnerSpec os;
    os.id = QStringLiteral("openscarlett");
    os.name = QStringLiteral("OpenScarlett");
    os.repo = QStringLiteral("californiaAlmonds/OpenScarlett");
    os.badge = QStringLiteral("Experimental");
    os.summary = QStringLiteral("Early alpha for Xbox Series titles. GTA VI playability has not been verified.");
    os.licence = QStringLiteral("MIT");
    os.windowsOnly = true;
    os.install = RunnerSpec::Install::ReleaseAsset;
    os.releaseTag = QStringLiteral("v0.6.0-alpha");
    os.assetName = QStringLiteral("OpenScarlett-v0.6.0-alpha-win64.zip");
    os.assetSha256 = QStringLiteral("9d846a59db9cd2d87d9f531ff2d45b2ddb4b7bf0a6a9a47b3c907769e9090c14");
    os.executable = QStringLiteral("openscarlett.exe");
    // `run <title> [--backend d3d12|vulkan]`: Direct3D 12 unless the backend is named. It reads the
    // console from OPENSCARLETT_CONSOLE_TYPE (lockhart/anaconda), so the game's own console reaches it.
    os.launchArgs = {QStringLiteral("run"), QStringLiteral("{gameExe}")};
    os.environment = {{QStringLiteral("OPENSCARLETT_CONSOLE_TYPE"), QStringLiteral("{consoleType}")}};
    os.settings = {{QStringLiteral("backend"), QStringLiteral("GPU backend"),
                    QStringLiteral("--backend: Direct3D 12 unless named. Vulkan is the alternative its own release ships."),
                    {QStringLiteral("Default (Direct3D 12)"), QStringLiteral("Direct3D 12"), QStringLiteral("Vulkan")},
                    {QString(), QStringLiteral("d3d12"), QStringLiteral("vulkan")},
                    {}, {QStringLiteral("--backend"), QStringLiteral("{value}")}}};
    list << os;

    // codec_d's cool_fox at f4b48ad (tree 832b1ea), audited 2026-11-26: avatarmanz's VIctory 7900 XTX
    // plus six commits for a 32 GB RTX 5090 box. The GitHub original is gone, so three copies of the
    // same commit are tried in turn and the commit and tree ids are checked. Built from source only:
    // never its README's prebuilt exe or its Play-VIctory.cmd, whose environment (lines 20-37, less the
    // ambient light, which is a switch here) is set below. It reads paths from the environment and
    // no config file, and VICTORY_KEYS (scripted key presses) is never passed on.
    RunnerSpec f;
    f.id = QStringLiteral("coolfox");
    f.name = QStringLiteral("cool_fox (codec_d)");
    f.repo = QStringLiteral("codec-d/cool_fox");
    f.badge = QStringLiteral("NVIDIA \u00B7 tuned on RTX 5090 (32 GB RAM)");
    f.summary = QStringLiteral("VIctory fork tuned on a GeForce RTX 5090 with 32 GB of RAM; 64 GB recommended.");
    f.licence = QStringLiteral("GPL-3.0");
    f.note = QStringLiteral("cool_fox reports the game's licence as active. It signs the DXIL it makes without validating it, and skips some of the "
                            "title's ray-tracing shaders by name. It always runs the game as a Series S, whatever the game's console setting. "
                            "Its GitHub repository was deleted; XSEmu Launcher builds the audited commit. Needs 32 GB of RAM.");
    f.windowsOnly = true;
    f.install = RunnerSpec::Install::BuildFromSource;
    f.commit = QStringLiteral("f4b48ad766ddbec1a1867022cd42f7645b0dd55e");
    f.tree = QStringLiteral("832b1ea59576e5e2688d49c2530b67f0efae43bc");
    f.remotes = {QStringLiteral("https://github.com/cputroll/cgbj-reupload.git"), QStringLiteral("https://git.gtahub.st/github/codec-d--cool_fox.git"),
                 QStringLiteral("https://github.com/DoubleGhosty/cool_fox.git")};
    f.toolchains = {QStringLiteral("git"), QStringLiteral("msvc"), QStringLiteral("rust")};
    f.buildSteps = {{QStringLiteral("cargo"), QStringLiteral("build"), QStringLiteral("--release"), QStringLiteral("--locked"), QStringLiteral("-p"), QStringLiteral("victory")}};
    f.artifacts = {{QStringLiteral("release/victory.exe"), QStringLiteral("victory.exe")}};
    f.executable = QStringLiteral("victory.exe");
    f.buildNote = QStringLiteral("cool_fox is built from source on this PC, from a commit that was checked for malware. It needs Git, Rust and the Visual Studio C++ build tools (installed if missing) and can take a while; build times have not been measured yet.");
    f.launchArgs = {QStringLiteral("run"), QStringLiteral("{gameExe}"), QStringLiteral("--console"), QStringLiteral("series-s"), QStringLiteral("--execute")};
    f.environment = {{QStringLiteral("VICTORY_GAME_DIR"), QStringLiteral("{gameDir}")},
                     {QStringLiteral("VICTORY_CACHE_DIR"), QStringLiteral("{runnerDir}/cache")},
                     {QStringLiteral("VICTORY_DATA_DIR"), QStringLiteral("{runnerDir}/data")},
                     {QStringLiteral("VICTORY_LOG"), QStringLiteral("warn")},
                     {QStringLiteral("VICTORY_PIPELINE_BOOK"), QStringLiteral("1")}};
    for (const auto& [name, value] : QList<QPair<const char*, const char*>>{
             {"TEXTURE_NO_WAIT", "1"}, {"RELAY", "2"}, {"WIDE_BACK", "1"}, {"CARD_REHASH_RUNS", "1"}, {"JOIN_COPIES", "1"}, {"INDIRECT_WINDOW", "1"},
             {"RELAY_COPY", "1"}, {"CARD_STEPS", "2"}, {"INDIRECT_BATCH", "2"}, {"MAP_THREADS", "1"}, {"CARD_AWAKE", "1"}, {"SHOW_AFTER", "1"},
             {"THIN", "1"}, {"JOIN_PARTS", "8"}, {"UPLOAD_AHEAD", "1"}, {"LEVELS_ON_DEMAND", "1"}, {"CARD_BUFFERS_MIN_KB", "64"}})
        f.environment << qMakePair(QStringLiteral("VICTORY_") + QLatin1String(name), QString::fromLatin1(value));
    f.clearEnvironment = {QStringLiteral("VICTORY_KEYS"), QStringLiteral("VICTORY_CONFIG"), QStringLiteral("VICTORY_AMBIENT"), QStringLiteral("VICTORY_AMBIENT_AIR")};
    f.options = {{QStringLiteral("ambient"), QStringLiteral("Author's ambient light"),
                  QStringLiteral("The stand-in light codec_d plays with (VICTORY_AMBIENT=0.8, VICTORY_AMBIENT_AIR=1.5). Not the game's own lighting."), false,
                  {{QStringLiteral("VICTORY_AMBIENT"), QStringLiteral("0.8")}, {QStringLiteral("VICTORY_AMBIENT_AIR"), QStringLiteral("1.5")}}}};
    f.precache = {{{QStringLiteral("shaders"), QStringLiteral("--jobs"), QStringLiteral("{jobs}"), QStringLiteral("{gameDir}")}, QStringLiteral("coolfox-shaders"), false,
                   RunnerSpec::PrecacheCancel::Kill, QStringLiteral("Translating shaders")},
                  {{QStringLiteral("warm"), QStringLiteral("--used"), QStringLiteral("--jobs"), QStringLiteral("{jobs}")}, QStringLiteral("victory-warm"), false,
                   RunnerSpec::PrecacheCancel::Kill, QStringLiteral("Building pipelines"), {QStringLiteral("{cacheDir}/pipelines/known-pipelines.bin")},
                   QStringLiteral("Play once with cool_fox to record pipelines; the next warm-up builds them.")}};
    f.precacheNote = QStringLiteral("Translates every shader in the game (about 26,000), then builds the pipelines earlier runs drew with.");
    f.precacheMethod = QStringLiteral("Shaders + warm --used");
    f.recommendMinRamBytes = 32ULL * 1024 * 1024 * 1024;
    f.cacheDir = QStringLiteral("{runnerDir}/cache");
    f.stop = RunnerSpec::Stop::SysCommandClose;
    f.stopGraceMs = 5000;
    f.embed = RunnerSpec::Embed::Docked;
    list << f;

    return list;
}

}

// %XSEMU_RUNNER_FEED% names a JSON file that re-pins runners, for tests and the screenshot lever:
// {"kelvaroq": {"tag": "...", "asset": "...", "sha256": "...", "url": "file:///...", "executable": "...",
//   "launchArgs": [...], "precache": [{"args": [...], "parser": "...", "check": true, "closeStdin": true}],
//   "cacheDir": "..."}, "victory-dexnom": {"commit": "...", "repo": "file:///...", "buildSteps": [[...]],
//   "artifacts": {"built": "in-bin"}}}
// {"keep": true} keeps the curated pin and only lifts the Windows-only limit.
static void applyFeed(QList<RunnerSpec>& list)
{
    const QString path = qEnvironmentVariable("XSEMU_RUNNER_FEED");
    if (path.isEmpty())
        return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonObject feed = QJsonDocument::fromJson(f.readAll()).object();
    auto strings = [](const QJsonValue& v) {
        QStringList out;
        for (const QJsonValue& s : v.toArray())
            out << s.toString();
        return out;
    };
    for (RunnerSpec& r : list) {
        const QJsonObject o = feed.value(r.id).toObject();
        if (o.isEmpty() || r.isBuiltIn())
            continue;
        r.windowsOnly = false;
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
        if (o.contains(QLatin1String("commit"))) {
            r.install = RunnerSpec::Install::BuildFromSource;
            r.commit = o.value(QLatin1String("commit")).toString();
            r.repo = o.value(QLatin1String("repo")).toString(r.repo);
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
        r.toolchains.clear();
        r.environment.clear();
        r.options.clear();
        r.settings.clear();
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
}

const QList<RunnerSpec>& curated()
{
    static const QList<RunnerSpec> list = [] {
        QList<RunnerSpec> l = build();
        applyFeed(l);
        return l;
    }();
    return list;
}

const RunnerSpec* find(const QString& id)
{
    for (const RunnerSpec& r : curated()) {
        if (r.id == id)
            return &r;
    }
    return nullptr;
}

const RunnerSpec& xsemu()
{
    return curated().first();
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
