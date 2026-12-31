#include "DevLever.h"

#include <QComboBox>

#ifdef XSEMU_DEV_TOOLS

#include "Services.h"
#include "core/AppSettings.h"
#include "core/CustomRunner.h"
#include "core/DevFixtures.h"
#include "core/DiskSpace.h"
#include "core/EmulatorController.h"
#include "core/ModLibrary.h"
#include "core/Paths.h"
#include "core/Runner.h"
#include "core/RunnerCatalog.h"
#include "core/RunnerManager.h"
#include "core/RunnerUpdate.h"
#include "core/Toolchains.h"
#include "core/SaveTransfer.h"
#include "pages/RunnerUi.h"
#include "core/TitleConfig.h"
#include "pages/ArtworkCard.h"
#include "pages/FirstLaunchPage.h"
#include "pages/FoundInstalls.h"
#include "pages/GameDetailsPage.h"
#include "pages/GameSettingsPage.h"
#include "pages/ModsPage.h"
#include "pages/ImportSettingsDialog.h"
#include "pages/ShareSettingsDialog.h"
#include "core/SettingsProfile.h"
#include "pages/RunsWithPicker.h"
#include "pages/RunnersPage.h"
#include "pages/SettingsPage.h"
#include "pages/SavesPage.h"
#include "widgets/Badge.h"
#include "shell/FloatingBar.h"
#include "shell/LaunchErrors.h"
#include "shell/MainWindow.h"
#include "widgets/SearchBox.h"
#include "pages/LibraryPage.h"

#include <QAbstractButton>
#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <cmath>
#include <QTemporaryDir>
#include <QTextStream>
#include <QEventLoop>
#include <QTimer>

#include <memory>
#include <tuple>

namespace {

std::unique_ptr<QTemporaryDir> g_root;

QString root(const QString& sub) { return QDir(g_root->path()).filePath(sub); }

// XSEMU_DEMO_GAMES names a folder outside the repository with real games for recordings: games/
// laid out like the fixtures, art/<title>/{grid,hero,logo}.{png,jpg} and order.txt naming the game
// played last, the one with a part-way warm-up and a third. Without it the invented fixtures are used.
QString demoDir() { return qEnvironmentVariable("XSEMU_DEMO_GAMES"); }

// The three games the states feature, in the roles above.
QStringList g_featured{QStringLiteral("Coastline Drive"), QStringLiteral("The Long Quiet Between Lighthouses"), QStringLiteral("Signal Garden")};

// The demo folder's file for one kind of a title's art; empty without one.
QString demoArt(const QString& title, const QString& kind)
{
    if (demoDir().isEmpty())
        return {};
    for (const QString& ext : {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("webp")}) {
        const QString file = QDir(demoDir()).filePath(QStringLiteral("art/%1/%2.%3").arg(title, kind, ext));
        if (QFileInfo::exists(file))
            return file;
    }
    return {};
}

bool hasDemoArt(const QString& title)
{
    return !demoArt(title, QStringLiteral("grid")).isEmpty() || !demoArt(title, QStringLiteral("hero")).isEmpty() || !demoArt(title, QStringLiteral("logo")).isEmpty();
}

// The demo folder's games in the three roles: order.txt's titles that the scan found, then the
// other games it found. A title the scan did not find is skipped with a warning.
void resolveFeatured(const Services& s)
{
    if (demoDir().isEmpty() || s.library.games().isEmpty())
        return;
    QStringList found;
    for (const Game& g : s.library.games())
        found << g.title();
    QStringList featured;
    QFile order(QDir(demoDir()).filePath(QStringLiteral("order.txt")));
    if (order.open(QIODevice::ReadOnly | QIODevice::Text)) {
        for (const QString& line : QString::fromUtf8(order.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const QString title = line.trimmed();
            if (found.contains(title) && !featured.contains(title))
                featured << title;
            else if (!title.isEmpty() && !found.contains(title))
                qWarning("XSEMU_DEMO_GAMES: order.txt names %s, which is not in games/", qPrintable(title));
        }
    }
    for (const QString& title : found) {
        if (!featured.contains(title))
            featured << title;
    }
    for (int i = 0; i < qMin(featured.size(), int(g_featured.size())); ++i)
        g_featured[i] = featured[i];
}

Game findGame(const Services& s, const QString& title)
{
    for (const Game& g : s.library.games()) {
        if (g.title() == title)
            return g;
    }
    return s.library.games().value(0);
}

void seedWarmups(Services& s)
{
    const QDateTime now = QDateTime::currentDateTime();
    auto run = [&](const QString& name, qint64 done, qint64 total, double took, WarmupRun::Result result, qint64 agoS) {
        WarmupRun r;
        const Game g = findGame(s, name);
        r.titleId = g.titleId();
        r.titleName = g.title();
        r.done = done;
        r.total = total;
        r.tookS = took;
        r.result = result;
        r.finishedAt = now.addSecs(-agoS);
        return r;
    };
    WarmupRun stopped = run(g_featured[2], 9874, 39552, 125, WarmupRun::Result::StoppedPartWay, 3 * 86400);
    stopped.stoppedForRam = true;
    WarmupRun failed = run(g_featured[2], 31044, 41906, 160, WarmupRun::Result::Failed, 2 * 86400);
    failed.exitCode = 3;
    s.settings.addRecentWarmup(stopped);
    s.settings.addRecentWarmup(failed);
    s.settings.addRecentWarmup(run(g_featured[0], 1240, 3120, 22, WarmupRun::Result::Cancelled, 30 * 3600));
    s.settings.addRecentWarmup(run(g_featured[2], 41906, 41906, 192, WarmupRun::Result::Finished, 2 * 3600));
}

WarmupController::Progress runningProgress()
{
    WarmupController::Progress p;
    p.targets = 41906;
    p.threads = 16;
    p.phase = QStringLiteral("bound");
    p.done = 27292;
    p.total = 41906;
    p.keysPerS = 243;
    p.etaS = 60;
    p.ramFreeMb = 12 * 1024;
    p.giantsCompiling = 2;
    p.inFlight = 14;
    p.elapsedS = 124;
    return p;
}

// A small shader cache and one crash dump in the temporary fixture folders, so Settings has numbers.
// Runner installs as RunnerInstall leaves them, with fake-xsemu copied in as each runner's program
// (it acts as the runner its file name names), so playing with a runner in a fixture state is real.
void seedRunner(const QString& id, const QString& version, qint64 agoS, const QString& previous = {})
{
    const RunnerSpec* spec = Runners::find(id);
    const QString fake = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("fake-xsemu"));
    const QString exe = QDir(spec->installDir()).filePath(spec->executable);
    QDir().mkpath(QFileInfo(exe).absolutePath());
    QFile::remove(exe);
    QFile::copy(fake, exe);
    QJsonObject record{{QStringLiteral("id"), id},
                       {QStringLiteral("version"), version},
                       {QStringLiteral("executable"), spec->executable},
                       {QStringLiteral("installedAt"), QDateTime::currentDateTimeUtc().addSecs(-agoS).toString(Qt::ISODate)}};
    if (!previous.isEmpty()) {
        // the copy a rollback would put back, as an install that replaced one leaves it
        const QString kept = QDir(spec->installDir() + QStringLiteral(".old")).filePath(spec->executable);
        QDir().mkpath(QFileInfo(kept).absolutePath());
        QFile::remove(kept);
        QFile::copy(fake, kept);
        record.insert(QStringLiteral("previousVersion"), previous);
        record.insert(QStringLiteral("previousExecutable"), spec->executable);
    } else {
        QDir(spec->installDir() + QStringLiteral(".old")).removeRecursively();
    }
    QFile f(QDir(spec->dataDir()).filePath(QStringLiteral("runner.json")));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(record).toJson());
}

void seedRunners()
{
    seedRunner(QStringLiteral("darner"), Runners::find(QStringLiteral("darner"))->pinnedVersion(), 26 * 3600);
    seedRunner(QStringLiteral("larp-amd"), Runners::find(QStringLiteral("larp-amd"))->pinnedVersion(), 2 * 3600);
    seedRunner(QStringLiteral("victory-lite"), Runners::find(QStringLiteral("victory-lite"))->pinnedVersion(), 5 * 3600);
}

// A user-added runner as the Runners page keeps it after the Add custom runner flow: its settings
// entry, and for an installed one the install record and program a finished build leaves behind.
// `installed` in the entry is what makes a folder that is gone "Not found" instead of "Not installed".
void seedCustomRunner(const QString& repo, bool installed)
{
    const QJsonObject source{{QStringLiteral("commit"), QString(40, QLatin1Char('c'))},
                             {QStringLiteral("tree"), QString(40, QLatin1Char('d'))},
                             {QStringLiteral("needsTables"), false},
                             {QStringLiteral("installed"), true}};
    const auto spec = CustomRunner::victory(repo, source);
    if (!spec)
        return;
    AppSettings settings(Paths::settingsFile());
    settings.setCustomRunner(repo, source.toVariantMap());
    if (!installed)
        return;
    const QString exe = QDir(spec->installDir()).filePath(spec->executable);
    QDir().mkpath(QFileInfo(exe).absolutePath());
    QFile::remove(exe);
    QFile::copy(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("fake-xsemu")), exe);
    QFile record(QDir(spec->dataDir()).filePath(QStringLiteral("runner.json")));
    if (record.open(QIODevice::WriteOnly | QIODevice::Truncate))
        record.write(QJsonDocument(QJsonObject{{QStringLiteral("id"), spec->id},
                                               {QStringLiteral("version"), spec->commit},
                                               {QStringLiteral("executable"), spec->executable},
                                               {QStringLiteral("installedAt"), QDateTime::currentDateTimeUtc().addSecs(-4 * 86400).toString(Qt::ISODate)}})
                         .toJson());
}

void seedShaderCache()
{
    QDir dxil(root(QStringLiteral("dxil")));
    dxil.mkpath(QStringLiteral("pipelines"));
    dxil.mkpath(QStringLiteral("driver/10de-2786-fixture"));
    QFile manifest(dxil.filePath(QStringLiteral("pipelines/pipelines.bin")));
    if (manifest.open(QIODevice::WriteOnly)) {
        for (int i = 0; i < 3120; ++i) {
            const QByteArray entry = QByteArray("fixture pipeline ") + QByteArray::number(i) + QByteArray(64, 'x');
            const quint32 n = quint32(entry.size());
            const char len[4] = {char(n & 0xff), char((n >> 8) & 0xff), char((n >> 16) & 0xff), char((n >> 24) & 0xff)};
            manifest.write(len, 4);
            manifest.write(entry);
        }
    }
    for (int i = 0; i < 40; ++i) {
        QFile blob(dxil.filePath(QStringLiteral("driver/10de-2786-fixture/%1.pso").arg(i)));
        if (blob.open(QIODevice::WriteOnly))
            blob.write(QByteArray(256 * 1024, '\0'));
    }
}

void seedCrashDump(const Game& game)
{
    const QString dir = QDir(root(QStringLiteral("xcl"))).filePath(game.titleId() + QStringLiteral("/logs/dumps"));
    QDir().mkpath(dir);
    QFile dump(QDir(dir).filePath(QStringLiteral("xcl-small-4242.dmp")));
    if (dump.open(QIODevice::WriteOnly))
        dump.write(QByteArray(3 * 1024 * 1024 + 123456, '\0'));
}

// The log a run of the game left: xcl.log with the boot lines and a few hundred KB of frames.
void seedLog(const Game& game, qint64 agoS)
{
    const QString file = QDir(root(QStringLiteral("xcl"))).filePath(game.titleId() + QStringLiteral("/logs/xcl.log"));
    QDir().mkpath(QFileInfo(file).absolutePath());
    QFile log(file);
    if (!log.open(QIODevice::WriteOnly | QIODevice::Text))
        return;
    QByteArray text = QStringLiteral("[boot] %1 on XSEmu Core, lockhart\n").arg(game.title()).toUtf8();
    for (int i = 0; text.size() < 420 * 1024; ++i)
        text += QByteArrayLiteral("[gpu] frame ") + QByteArray::number(i) + QByteArrayLiteral(" presented, 16.6 ms, 0 compiles waiting\n");
    log.write(text);
    log.close();
    log.open(QIODevice::ReadWrite);
    log.setFileTime(QDateTime::currentDateTime().addSecs(-agoS), QFileDevice::FileModificationTime);
}

EmulatorController::Stats pausedStats()
{
    EmulatorController::Stats st;
    st.heldBytes = qint64(8.6 * 1024 * 1024 * 1024);
    return st;
}


// On X11 the window is grabbed from the screen, so the game's child window (another process) is in
// the picture; QWidget::grab() only sees the launcher's own widgets.
// The capability states are proved by what they rendered, not only by the PNG: the action's text, its
// enabled state and its tooltip, or the details badge's text, go to stderr beside "saved".
void logCapabilityState(MainWindow& w, const QString& st)
{
    for (QWidget* child : w.findChildren<QWidget*>()) {
        if (QByteArray(child->metaObject()->className()) != "WarmupPage")
            continue;
        for (const QAbstractButton* b : child->findChildren<QAbstractButton*>()) {
            if (b->text().contains(QLatin1String("Precaching")) || b->text().contains(QLatin1String("pre-cache"))
                || b->text().contains(QLatin1String("Warm-up")))
                QTextStream(stderr) << "capability " << st << ": action \"" << b->text() << "\" enabled=" << b->isEnabled()
                                    << " tooltip=\"" << b->toolTip() << "\"" << Qt::endl;
        }
        break;
    }
    if (Badge* badge = w.findChild<Badge*>(QStringLiteral("stateBadge")))
        QTextStream(stderr) << "capability " << st << ": badge \"" << badge->text() << "\" tooltip=\"" << badge->toolTip() << "\"" << Qt::endl;
}

void grabAndQuit(QWidget& w, const QString& path)
{
    QPixmap shot;
    if (QGuiApplication::platformName() == QLatin1String("xcb") && w.screen()) {
        const QRect g = w.frameGeometry();
        shot = w.screen()->grabWindow(0, g.x(), g.y(), g.width(), g.height());
    } else {
        shot = w.grab();
    }
    const bool ok = shot.save(path);
    QTextStream(ok ? stdout : stderr) << (ok ? "saved " : "cannot save ") << path << Qt::endl;
    QApplication::exit(ok ? 0 : 1);
}

// The in-game states run the real thing: XSEmu (fake-xsemu on Linux) launched through
// EmulatorController with --host-hwnd and --control-pipe, driven to the state, then grabbed.
void playForReal(const DevLever::Options& o, Services& s, MainWindow& w, const Game& game)
{
    const QString& st = o.state;
    const QString scenario = st == QLatin1String("in-game-booting")          ? QStringLiteral("slow_boot")
                           : st == QLatin1String("in-game-crashed")          ? QStringLiteral("crash")
                           : st == QLatin1String("in-game-device-removed")   ? QStringLiteral("device_removed")
                           : st == QLatin1String("in-game-boot-error")       ? QStringLiteral("files_missing")
                                                                             : QStringLiteral("ok");
    qputenv("FAKE_XSEMU_SCENARIO", scenario.toUtf8());
    const QString path = o.grab;
    auto done = std::make_shared<bool>(false);
    auto grabIn = [&w, path, done](int ms) {
        if (*done)
            return;
        *done = true;
        if (!path.isEmpty())
            QTimer::singleShot(ms, &w, [&w, path] { grabAndQuit(w, path); });
    };
    auto* ctx = new QObject(&w);
    if (st == QLatin1String("in-game-booting")) {
        QObject::connect(&s.emulator, &EmulatorController::helloReceived, ctx, [grabIn] { grabIn(900); });
    } else if (st == QLatin1String("in-game-crashed") || st == QLatin1String("in-game-device-removed") || st == QLatin1String("in-game-boot-error")) {
        QObject::connect(&s.emulator, &EmulatorController::exited, ctx, [grabIn] { grabIn(600); });
    } else {
        auto once = std::make_shared<bool>(false);
        QObject::connect(&s.emulator, &EmulatorController::stateChanged, ctx, [&s, &w, st, grabIn, once](EmulatorController::State state) {
            if (state == EmulatorController::State::Paused && st == QLatin1String("in-game-paused"))
                grabIn(600);
            if (state == EmulatorController::State::Paused && st == QLatin1String("in-game-back-to-library"))
                grabIn(600);
            if (state != EmulatorController::State::Running || *once)
                return;
            *once = true;
            if (st == QLatin1String("in-game-overlay"))
                s.emulator.setOverlay(true);
            if (st == QLatin1String("in-game-paused"))
                QTimer::singleShot(1500, &w, [&s] { s.emulator.pause(); });
            else if (st == QLatin1String("in-game-back-to-library"))
                QTimer::singleShot(1500, &w, [&w] { w.leaveInGame(); });
            else if (st == QLatin1String("in-game-fullscreen-hint")) {
                QTimer::singleShot(1200, &w, [&w] { w.toggleFullScreen(); });
                grabIn(2000);
            } else if (st == QLatin1String("in-game-fullscreen")) {
                QTimer::singleShot(800, &w, [&w] { w.toggleFullScreen(); });
                grabIn(5200);
            } else {
                grabIn(2500);
            }
        });
    }
    if (!path.isEmpty()) {
        QTimer::singleShot(30000, &w, [path] {
            QTextStream(stderr) << "timed out waiting for the state; nothing saved to " << path << Qt::endl;
            QApplication::exit(1);
        });
    }
    w.play(game);
}

// ---- Library, First launch, Game details and launch errors (fixture art and records) ----

bool isLibraryState(const QString& st)
{
    return st == QLatin1String("library") || st.startsWith(QLatin1String("library-")) || st.startsWith(QLatin1String("details"))
        || st == QLatin1String("cold-cache") || st == QLatin1String("error-files-missing") || st == QLatin1String("error-not-enough-ram");
}

// Invented, abstract art for the fixture titles (no real game art): a dusk sky over the sea for
// Coastline Drive, a night beam for The Long Quiet. Painted at runtime into the temporary cover cache.
QImage paintArt(const QString& kind, QSize size)
{
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    const qreal w = size.width();
    const qreal h = size.height();
    if (kind == QLatin1String("coast")) {
        QLinearGradient sky(0, 0, 0, h);
        sky.setColorAt(0, QColor(0x2B, 0x2D, 0x6E));
        sky.setColorAt(0.45, QColor(0xE0, 0x6C, 0x7A));
        sky.setColorAt(0.62, QColor(0xF6, 0xB3, 0x6B));
        sky.setColorAt(0.63, QColor(0x1F, 0x4E, 0x79));
        sky.setColorAt(1, QColor(0x0E, 0x22, 0x3D));
        p.fillRect(img.rect(), sky);
        const qreal horizon = h * 0.625;
        const qreal r = qMin(w, h) * 0.16;
        QRadialGradient sun(w * 0.68, horizon - r * 0.35, r * 1.8);
        sun.setColorAt(0, QColor(0xFF, 0xE7, 0xA8));
        sun.setColorAt(0.5, QColor(0xFF, 0xC2, 0x7A, 160));
        sun.setColorAt(1, QColor(0xFF, 0xC2, 0x7A, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(sun);
        p.drawEllipse(QPointF(w * 0.68, horizon - r * 0.35), r * 1.8, r * 1.8);
        p.setBrush(QColor(0xFF, 0xE9, 0xB5));
        p.drawEllipse(QPointF(w * 0.68, horizon - r * 0.35), r, r);
        p.fillRect(QRectF(0, horizon, w, h - horizon), QColor(0x1F, 0x4E, 0x79));
        for (int i = 0; i < 14; ++i) {
            const qreal y = horizon + 6 + i * (h - horizon) / 14.0;
            p.fillRect(QRectF(w * 0.68 - r * (1.2 - i * 0.05), y, r * (2.4 - i * 0.1), 3), QColor(0xFF, 0xD3, 0x92, 150 - i * 9));
        }
        QPainterPath hills;
        hills.moveTo(0, horizon);
        hills.cubicTo(w * 0.15, horizon - h * 0.09, w * 0.3, horizon - h * 0.05, w * 0.42, horizon);
        hills.closeSubpath();
        p.setBrush(QColor(0x2A, 0x1F, 0x45));
        p.drawPath(hills);
        QPainterPath road;
        road.moveTo(w * 0.05, h);
        road.cubicTo(w * 0.25, horizon + (h - horizon) * 0.4, w * 0.35, horizon + 8, w * 0.42, horizon + 2);
        road.lineTo(w * 0.44, horizon + 2);
        road.cubicTo(w * 0.4, horizon + 12, w * 0.4, horizon + (h - horizon) * 0.5, w * 0.32, h);
        road.closeSubpath();
        p.setBrush(QColor(0x14, 0x14, 0x24));
        p.drawPath(road);
    } else {
        QLinearGradient sky(0, 0, 0, h);
        sky.setColorAt(0, QColor(0x07, 0x1B, 0x26));
        sky.setColorAt(1, QColor(0x12, 0x4A, 0x55));
        p.fillRect(img.rect(), sky);
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 60; ++i)
            p.fillRect(QRectF(std::fmod(i * 97.3, w), std::fmod(i * 53.7, h * 0.55), 2, 2), QColor(255, 255, 255, 60 + (i * 37) % 120));
        const QPointF lamp(w * 0.62, h * 0.48);
        QPainterPath beam;
        beam.moveTo(lamp);
        beam.lineTo(0, h * 0.3);
        beam.lineTo(0, h * 0.42);
        beam.closeSubpath();
        p.setBrush(QColor(0xFF, 0xF1, 0xC4, 70));
        p.drawPath(beam);
        p.setBrush(QColor(0xE9, 0xEE, 0xF0));
        p.drawRect(QRectF(lamp.x() - w * 0.035, lamp.y(), w * 0.07, h * 0.3));
        p.setBrush(QColor(0xC2, 0x3B, 0x3B));
        p.drawRect(QRectF(lamp.x() - w * 0.035, lamp.y() + h * 0.1, w * 0.07, h * 0.05));
        p.setBrush(QColor(0xFF, 0xF1, 0xC4));
        p.drawEllipse(lamp, w * 0.03, w * 0.03);
        p.fillRect(QRectF(0, h * 0.78, w, h * 0.22), QColor(0x05, 0x12, 0x1A));
    }
    return img;
}

// A stand-in logo: the title in heavy white capitals on a transparent background.
QImage paintLogo(const QString& title, QSize size)
{
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    QFont f = p.font();
    f.setPixelSize(size.height() / 3);
    f.setWeight(QFont::Black);
    f.setLetterSpacing(QFont::PercentageSpacing, 104);
    p.setFont(f);
    p.setPen(QColor(0xFF, 0xF4, 0xE0));
    p.drawText(QRect(QPoint(0, 0), size), Qt::AlignCenter | Qt::TextWordWrap, title.toUpper());
    return img;
}

void seedArt(Services& s, const Game& g, const QString& kind, bool hero)
{
    if (!g.isValid())
        return;
    const QString dir = s.covers.cache().dir();
    QDir().mkpath(dir);
    CoverCache::Entry e;
    e.name = g.title();
    e.fetchedAt = QDateTime::currentDateTime();
    e.gameId = kind == QLatin1String("coast") ? 1001 : 1002;
    if (hasDemoArt(g.title())) {
        for (const auto& [k, name] : {std::pair{CoverCache::Kind::Grid, QStringLiteral("grid")}, std::pair{CoverCache::Kind::Hero, QStringLiteral("hero")},
                                      std::pair{CoverCache::Kind::Logo, QStringLiteral("logo")}}) {
            const QString file = demoArt(g.title(), name);
            if (file.isEmpty())
                continue;
            QString& stored = e.file(k);
            stored = CoverCache::fileName(g.titleId(), k, QFileInfo(file).suffix());
            QFile::remove(QDir(dir).filePath(stored));
            QFile::copy(file, QDir(dir).filePath(stored));
        }
        s.covers.cache().put(g.titleId(), e);
        emit s.covers.artChanged(g.titleId());
        return;
    }
    QString& grid = e.file(CoverCache::Kind::Grid);
    grid = CoverCache::fileName(g.titleId(), CoverCache::Kind::Grid, QStringLiteral("png"));
    paintArt(kind, QSize(600, 900)).save(QDir(dir).filePath(grid));
    if (hero) {
        QString& heroFile = e.file(CoverCache::Kind::Hero);
        heroFile = CoverCache::fileName(g.titleId(), CoverCache::Kind::Hero, QStringLiteral("png"));
        paintArt(kind, QSize(1920, 620)).save(QDir(dir).filePath(heroFile));
        QString& logo = e.file(CoverCache::Kind::Logo);
        logo = CoverCache::fileName(g.titleId(), CoverCache::Kind::Logo, QStringLiteral("png"));
        paintLogo(g.title(), QSize(800, 240)).save(QDir(dir).filePath(logo));
    }
    s.covers.cache().put(g.titleId(), e);
    emit s.covers.artChanged(g.titleId()); // drops the decoded art Services kept from before
}

// Three games as in the design: one played last with art and ready shaders, one with art and a
// warm-up that stopped part way, one without art that was never warmed up.
void seedLibrary(Services& s)
{
    const QDateTime now = QDateTime::currentDateTime();
    const Game coast = findGame(s, g_featured[0]);
    const Game quiet = findGame(s, g_featured[1]);
    const Game third = findGame(s, g_featured[2]);
    seedArt(s, coast, QStringLiteral("coast"), true);
    seedArt(s, quiet, QStringLiteral("quiet"), false);
    if (hasDemoArt(third.title())) {
        seedArt(s, third, QStringLiteral("quiet"), false);
    } else {
        CoverCache::Entry notFound;
        notFound.notFound = true;
        notFound.fetchedAt = QDateTime::currentDateTimeUtc();
        s.covers.cache().put(third.titleId(), notFound);
    }
    s.settings.addPlayTime(coast.titleId(), 41 * 3600 + 20 * 60, now.addSecs(-3 * 3600));
    s.settings.addPlayTime(quiet.titleId(), 6 * 3600, now.addDays(-2));
    WarmupRun cancelled;
    cancelled.titleId = quiet.titleId();
    cancelled.titleName = quiet.title();
    cancelled.done = 1240;
    cancelled.total = 3120;
    cancelled.tookS = 10;
    cancelled.result = WarmupRun::Result::Cancelled;
    cancelled.finishedAt = now.addDays(-2);
    s.settings.addRecentWarmup(cancelled);
    WarmupRun ready;
    ready.titleId = coast.titleId();
    ready.titleName = coast.title();
    ready.done = 41906;
    ready.total = 41906;
    ready.tookS = 14 * 60;
    ready.result = WarmupRun::Result::Finished;
    ready.finishedAt = now.addSecs(-4 * 3600);
    s.settings.addRecentWarmup(ready);
    s.settings.setLastRun(coast.titleId(), {
        {QStringLiteral("result"), QStringLiteral("Stopped by you")},
        {QStringLiteral("at"), now.addSecs(-3 * 3600).toUTC().toString(Qt::ISODate)},
        {QStringLiteral("seconds"), 2 * 3600 + 14 * 60},
        {QStringLiteral("fpsAverage"), 58.2},
        {QStringLiteral("stalls"), 1},
        {QStringLiteral("heldPeakBytes"), qint64(8.6 * 1024 * 1024 * 1024)},
        {QStringLiteral("freeMinMb"), 9830},
    });
    TitleConfig(Paths::xclToml(coast.titleId())).set(QStringLiteral("device_type"), QStringLiteral("lockhart"));
    s.settings.setGameOverride(coast.titleId(), QStringLiteral("overlay"), true);
}

}

namespace {

// Four mods for one game, added the way a person adds them: two that replace the same file (the later
// one wins it), a plugin DLL, and one switched off.
void seedMods(const Game& game)
{
    const ModLibrary lib(Paths::modsDir());
    const QString src = root(QStringLiteral("mod-sources"));
    const auto mod = [&](const QString& name, const QString& version, const QList<QPair<QString, int>>& files) {
        const QString dir = QDir(src).filePath(name);
        for (const auto& [path, bytes] : files) {
            QDir().mkpath(QFileInfo(QDir(dir).filePath(path)).absolutePath());
            QFile f(QDir(dir).filePath(path));
            if (f.open(QIODevice::WriteOnly))
                f.write(QByteArray(bytes, 'm'));
        }
        QString error;
        const auto added = lib.add(dir, game, name, version, &error);
        return added ? added->id : QString();
    };
    mod(QStringLiteral("Sharper Signs"), QStringLiteral("1.4"),
        {{QStringLiteral("Sharper Signs/Content/Textures/signs.pak"), 6 << 20}, {QStringLiteral("Sharper Signs/Content/Textures/roads.pak"), 3 << 20}});
    mod(QStringLiteral("Night Lighting"), QStringLiteral("2.0"),
        {{QStringLiteral("Night Lighting/Content/Textures/signs.pak"), 5 << 20}, {QStringLiteral("Night Lighting/Content/Lighting/night.pak"), 2 << 20}});
    mod(QStringLiteral("Ultrawide Fix"), QStringLiteral("0.9"), {{QStringLiteral("dxgi.dll"), 380 << 10}});
    const QString off = mod(QStringLiteral("Classic HUD"), {}, {{QStringLiteral("Classic HUD/Content/UI/hud.pak"), 900 << 10}});
    lib.setEnabled(game.titleId(), off, false);
}

}

QStringList DevLever::states()
{
    QStringList all = {
        QStringLiteral("library"), QStringLiteral("library-empty"), QStringLiteral("library-search"),
        QStringLiteral("library-search-none"), QStringLiteral("library-paused"), QStringLiteral("library-stop-first"),
        QStringLiteral("saves"), QStringLiteral("saves-exporting"), QStringLiteral("saves-custom-runner"),
        QStringLiteral("saves-synced"), QStringLiteral("saves-sync-conflict"),
        QStringLiteral("mods"), QStringLiteral("mods-empty"), QStringLiteral("details-mods"), QStringLiteral("details-mods-no-loader"),
        QStringLiteral("cold-cache"), QStringLiteral("details"), QStringLiteral("details-no-art"),
        QStringLiteral("warmup-idle"), QStringLiteral("warmup-running"), QStringLiteral("warmup-paused-ram"),
        QStringLiteral("warmup-failed"), QStringLiteral("warmup-finished"), QStringLiteral("warmup-blocked"),
        QStringLiteral("warmup-cancelled"), QStringLiteral("warmup-stopped"), QStringLiteral("warmup-off"), QStringLiteral("details-warmup-off"),
        QStringLiteral("settings"), QStringLiteral("settings-network"), QStringLiteral("settings-shaders"), QStringLiteral("settings-run-profile"),
        QStringLiteral("settings-shaders-clear"), QStringLiteral("settings-shaders-warmup-off"), QStringLiteral("settings-overlay"), QStringLiteral("settings-folders"),
        QStringLiteral("settings-input"), QStringLiteral("settings-graphics"), QStringLiteral("settings-logs"),
        QStringLiteral("settings-runners-folder"), QStringLiteral("settings-saves"),
        QStringLiteral("settings-about"), QStringLiteral("settings-updates"),
        QStringLiteral("first-launch"), QStringLiteral("first-launch-network"), QStringLiteral("first-launch-folders"),
        QStringLiteral("first-launch-folders-found"), QStringLiteral("first-launch-runner"), QStringLiteral("first-launch-runner-found"),
        QStringLiteral("runners-found"),
        QStringLiteral("error-files-missing"), QStringLiteral("error-not-enough-ram"), QStringLiteral("error-crash"),
        QStringLiteral("error-device-removed"), QStringLiteral("error-emulator-missing"),
        QStringLiteral("in-game-booting"), QStringLiteral("in-game-playing"), QStringLiteral("in-game-overlay"),
        QStringLiteral("in-game-paused"), QStringLiteral("in-game-fitted"), QStringLiteral("in-game-fullscreen-hint"),
        QStringLiteral("in-game-fullscreen"), QStringLiteral("in-game-crashed"), QStringLiteral("in-game-device-removed"),
        QStringLiteral("in-game-boot-error"), QStringLiteral("in-game-back-to-library"),
        QStringLiteral("runners"), QStringLiteral("runners-expanded"), QStringLiteral("runners-expanded-all"), QStringLiteral("runners-attention"),
        QStringLiteral("runners-install-confirm"), QStringLiteral("runners-building"),
        QStringLiteral("runners-options"), QStringLiteral("runners-sandbar"), QStringLiteral("runners-larp"), QStringLiteral("runners-larp-gimzzy"),
        QStringLiteral("runners-larp-gimzzy-terms"), QStringLiteral("runners-larp-setup"), QStringLiteral("runners-larp-gimzzy-setup"),
        QStringLiteral("runners-install-confirm-sandbar"), QStringLiteral("runners-mirror"),
        QStringLiteral("runners-terms"), QStringLiteral("runners-terms-clancy"), QStringLiteral("runners-terms-changed"),
        QStringLiteral("runners-victory-lite"), QStringLiteral("details-runs-with-victory-lite"),
        QStringLiteral("runners-install-error"), QStringLiteral("runners-change-location"), QStringLiteral("runners-update-available"),
        QStringLiteral("runners-versions"), QStringLiteral("runners-rollback"), QStringLiteral("runners-catalog-skipped"),
        QStringLiteral("runners-custom-not-found"), QStringLiteral("runners-custom-remove-confirm"),
        QStringLiteral("runners-toolchains-ready"), QStringLiteral("runners-toolchains-rust-missing"),
        QStringLiteral("runners-toolchains-rust-no-default"), QStringLiteral("runners-toolchains-msvc-missing"),
        QStringLiteral("runners-toolchains-msvc-missing-card"), QStringLiteral("runners-toolchains-msvc-no-sdk"),
        QStringLiteral("details-runs-with-picker"), QStringLiteral("details-run-profile"), QStringLiteral("details-artwork"), QStringLiteral("details-artwork-match"),
        QStringLiteral("details-runs-with-victory-lite-pin"),
        QStringLiteral("warmup-runner"), QStringLiteral("warmup-runner-behind-pin"), QStringLiteral("warmup-custom-runner"), QStringLiteral("warmup-unsupported"), QStringLiteral("details-precache-unsupported"), QStringLiteral("library-runner-own-window"), QStringLiteral("library-runner-floating-bar"),
        QStringLiteral("warmup-runner-picker"),
        QStringLiteral("details-overrides-runner"), QStringLiteral("details-overrides-core"), QStringLiteral("details-overrides-core-first"),
        QStringLiteral("details-settings-summary"), QStringLiteral("game-settings"), QStringLiteral("game-settings-modified"),
        QStringLiteral("game-settings-switched"),
        QStringLiteral("share-settings"), QStringLiteral("share-defaults"), QStringLiteral("import-preview"), QStringLiteral("import-error"),
    };
#ifdef Q_OS_LINUX
    all << QStringLiteral("settings-linux");
#endif
    return all;
}

bool DevLever::parse(const QStringList& args, Options* out, QString* error)
{
    bool any = false;
    for (int i = 1; i < args.size(); ++i) {
        const QString& a = args[i];
        auto value = [&]() -> QString {
            if (i + 1 >= args.size()) {
                *error = QStringLiteral("%1 needs a value").arg(a);
                return {};
            }
            return args[++i];
        };
        if (a == QLatin1String("--list-states")) {
            out->listStates = true;
            any = true;
        } else if (a == QLatin1String("--theme")) {
            out->theme = value();
            if (out->theme != QLatin1String("light") && out->theme != QLatin1String("dark"))
                *error = QStringLiteral("--theme takes light or dark");
            any = true;
        } else if (a == QLatin1String("--size")) {
            const QStringList wh = value().split(QLatin1Char('x'));
            out->size = wh.size() == 2 ? QSize(wh[0].toInt(), wh[1].toInt()) : QSize();
            if (out->size.width() < 640 || out->size.height() < 400)
                *error = QStringLiteral("--size takes WIDTHxHEIGHT, at least 640x400");
            any = true;
        } else if (a == QLatin1String("--state")) {
            out->state = value();
            if (!states().contains(out->state))
                *error = QStringLiteral("unknown state %1 (see --list-states)").arg(out->state);
            any = true;
        } else if (a == QLatin1String("--grab")) {
            out->grab = value();
            any = true;
        }
        if (!error->isEmpty())
            return false;
    }
    if (any && out->state.isEmpty() && !out->listStates)
        out->state = QStringLiteral("library");
    return any;
}

bool DevLever::prepare(const Options& o, QString* error)
{
    g_root = std::make_unique<QTemporaryDir>();
    if (!g_root->isValid()) {
        *error = QStringLiteral("cannot create a temporary folder");
        return false;
    }
    const QString fixtures = QStringLiteral(XSEMU_FIXTURES_DIR);
    const QString games = demoDir().isEmpty() ? QDir(fixtures).filePath(QStringLiteral("games")) : QDir(demoDir()).filePath(QStringLiteral("games"));
    if (!DevFixtures::materialize(games, root(QStringLiteral("games")))
        || !DevFixtures::materialize(QDir(fixtures).filePath(QStringLiteral("xcl-data")), root(QStringLiteral("xcl")))) {
        *error = QStringLiteral("cannot copy the fixtures from %1").arg(fixtures);
        return false;
    }
    seedShaderCache(); // the driver blobs the fixtures' finished warm-ups left
    qputenv("XSEMU_LAUNCHER_DATA", root(QStringLiteral("launcher")).toUtf8());
    qunsetenv("APPIMAGE"); // the updater would otherwise tidy the folder beside a real AppImage
    qputenv("XCL_DATA_ROOT", root(QStringLiteral("xcl")).toUtf8());
    qputenv("XCL_DXIL_CACHE", root(QStringLiteral("dxil")).toUtf8());
    qputenv("XSEMU_RUNNERS_DIR", root(QStringLiteral("runners")).toUtf8());
    if (qEnvironmentVariableIsEmpty("XSEMU_SGDB_PROXY"))
        qputenv("XSEMU_SGDB_PROXY", "http://127.0.0.1:9/api/v2"); // fixtures never reach SteamGridDB unless told to
    if (qEnvironmentVariableIsEmpty("XSEMU_GPU"))
        qputenv("XSEMU_GPU", "10de:NVIDIA GPU (sample)");
    QFile feed(root(QStringLiteral("runner-feed.json")));
    if (feed.open(QIODevice::WriteOnly))
        feed.write(R"({"larp-amd": {"keep": true}, "sandbar": {"keep": true}, "darner": {"keep": true}, "victory-lite": {"keep": true}})");
    feed.close();
    qputenv("XSEMU_RUNNER_FEED", feed.fileName().toUtf8());
    // the in-game states embed a protocol Core, which is a runner only while XSEMU_EMULATOR names it:
    // fake-xsemu plays it (set before the runner list is first read)
    if ((o.state.startsWith(QLatin1String("in-game")) || o.state.startsWith(QLatin1String("details-overrides-core"))
         || o.state == QLatin1String("details-mods-no-loader"))
        && qEnvironmentVariableIsEmpty("XSEMU_EMULATOR")) {
#ifdef Q_OS_WIN
        const QString fake = QStringLiteral("fake-xsemu.exe");
#else
        const QString fake = QStringLiteral("fake-xsemu");
#endif
        qputenv("XSEMU_EMULATOR", QDir(QCoreApplication::applicationDirPath()).filePath(fake).toUtf8());
    }
    // the state stands in for a Windows 10 PC without Microsoft's D3D12 runtime, so its cards show the
    // gate line they show there (the host here is Linux, where the line is never needed)
    if (o.state == QLatin1String("runners-victory-lite"))
        qputenv("XSEMU_WINDOWS_BUILD", "19045");
#ifdef Q_OS_LINUX
    // the Linux section reads this PC's Steam folders and PATH: a fixture home with two Proton builds,
    // umu-run and winetricks stands in for them
    if (o.state == QLatin1String("settings-linux")) {
        const QString home = root(QStringLiteral("home"));
        for (const QString& tool : {QStringLiteral("/.local/share/Steam/compatibilitytools.d/GE-Proton11-17/proton"),
                                    QStringLiteral("/.local/share/Steam/steamapps/common/Proton - Experimental/proton"), QStringLiteral("/bin/umu-run"),
                                    QStringLiteral("/bin/winetricks")}) {
            QDir().mkpath(QFileInfo(home + tool).absolutePath());
            QFile f(home + tool);
            if (f.open(QIODevice::WriteOnly))
                f.write("#!/bin/sh\n");
            f.close();
            f.setPermissions(f.permissions() | QFile::ExeOwner | QFile::ExeUser);
        }
        qputenv("HOME", home.toUtf8());
        qputenv("XDG_DATA_HOME", (home + QStringLiteral("/.local/share")).toUtf8());
        qputenv("PATH", (home + QStringLiteral("/bin")).toUtf8());
    }
#endif
    // a saved runner list with one entry the launcher leaves out (a download over plain http): the
    // Runners page names it under the list's line
    if (o.state == QLatin1String("runners-catalog-skipped")) {
        QJsonObject catalog = QJsonDocument::fromJson(RunnerCatalog::builtIn()).object();
        QJsonArray runners = catalog.value(QStringLiteral("runners")).toArray();
        QJsonObject odd = runners.first().toObject();
        odd.insert(QStringLiteral("id"), QStringLiteral("example-runner"));
        odd.insert(QStringLiteral("install"), QStringLiteral("release"));
        odd.insert(QStringLiteral("releaseTag"), QStringLiteral("v1.0.0"));
        odd.insert(QStringLiteral("assetName"), QStringLiteral("example.zip"));
        odd.insert(QStringLiteral("assetSha256"), QString(64, QLatin1Char('a')));
        odd.insert(QStringLiteral("assetUrl"), QStringLiteral("http://example.com/{tag}/example.zip"));
        runners.append(odd);
        catalog.insert(QStringLiteral("runners"), runners);
        QDir().mkpath(Paths::launcherDataDir());
        QFile saved(RunnerCatalog::cachePath());
        if (saved.open(QIODevice::WriteOnly))
            saved.write(QJsonDocument(catalog).toJson());
    }
    seedRunners();
    // larp's NVIDIA driver profile as its own check left it: not set, and writing it needs administrator
    // rights; GIMZZY's set by its script
    if (o.state == QLatin1String("runners-larp-setup"))
        AppSettings(Paths::settingsFile()).setRunnerSetup(QStringLiteral("larp"), QStringLiteral("nvidiaProfile"),
                                                          {{QStringLiteral("outcome"), QStringLiteral("needsAdmin")},
                                                           {QStringLiteral("at"), QStringLiteral("2026-12-06T18:20:00Z")},
                                                           {QStringLiteral("line"), QStringLiteral("NVIDIA driver profile: writing the shader heap setting needs administrator rights (NvAPI_DRS_SetSetting: status -137)")}});
    if (o.state == QLatin1String("runners-larp-gimzzy-setup"))
        AppSettings(Paths::settingsFile()).setRunnerSetup(QStringLiteral("larp-gimzzy"), QStringLiteral("nvidiaProfile"),
                                                          {{QStringLiteral("outcome"), QStringLiteral("done")}, {QStringLiteral("at"), QStringLiteral("2026-12-06T18:20:00Z")}});
    // a user-added runner stranded by a deleted or moved folder, and one still installed whose Remove
    // asks first; they share the custom runner's id shape and take part in every runner surface
    if (o.state == QLatin1String("runners-custom-not-found"))
        seedCustomRunner(QStringLiteral("fixture/victory"), false);
    else if (o.state == QLatin1String("runners-custom-remove-confirm"))
        seedCustomRunner(QStringLiteral("fixture/victory"), true);
    return true;
}

namespace {

// What a scan finds on a player's PC: a pinned larp in Downloads, GIMZZY's own install with its home in
// %APPDATA% and its cache on another drive, and a larp (Community) folder renamed from its zip's layout.
RunnerDetect::Result foundOnThisPc()
{
    RunnerDetect::Result r;
    RunnerDetect::Install larp;
    larp.runnerId = QStringLiteral("larp");
    larp.folder = larp.program = larp.home = QStringLiteral("C:\\Users\\player\\Downloads\\larp-win64-xsemu");
    larp.executable = larp.folder + QStringLiteral("\\bin\\larp.exe");
    larp.version = Runners::find(larp.runnerId) ? Runners::find(larp.runnerId)->pinnedVersion() : QString();
    larp.pinned = true;
    larp.saves = 3;
    larp.how = QStringLiteral("Its program is the catalog's larp %1 (SHA-256)").arg(larp.version);
    RunnerDetect::Install gimzzy;
    gimzzy.runnerId = QStringLiteral("larp-gimzzy");
    gimzzy.folder = QStringLiteral("D:\\Games\\Gimzzy-Larp_3\\Gimzzy-Larp1");
    gimzzy.program = QStringLiteral("D:\\Games\\Gimzzy-Larp_3");
    gimzzy.executable = gimzzy.folder + QStringLiteral("\\bin\\larp.exe");
    gimzzy.home = QStringLiteral("C:\\Users\\player\\AppData\\Roaming\\GimzzyLarp");
    gimzzy.cache = QStringLiteral("E:\\LarpCache\\GimzzyLarpCache");
    gimzzy.version = QString::fromLatin1(Runners::kCustomVersion);
    gimzzy.saves = 2;
    gimzzy.how = QStringLiteral("Its files are larp (GIMZZY)'s; its program is not the pinned one");
    RunnerDetect::Install community;
    community.runnerId = QStringLiteral("larp-community");
    community.folder = community.home = QStringLiteral("D:\\larp-community-old");
    community.executable = community.folder + QStringLiteral("\\bin\\larp.exe");
    community.version = QString::fromLatin1(Runners::kCustomVersion);
    community.how = QStringLiteral("Its files are larp (Community)'s; its program is not the pinned one");
    r.installs = {larp, gimzzy, community};
    r.saves = {{QStringLiteral("larp in C:\\Users\\player\\Downloads\\larp-win64-xsemu"), larp.home + QStringLiteral("\\data"), 3},
               {QStringLiteral("larp (GIMZZY) in C:\\Users\\player\\AppData\\Roaming\\GimzzyLarp"), gimzzy.home + QStringLiteral("\\data"), 2}};
    return r;
}

}

void DevLever::apply(const Options& o, Services& s, MainWindow& w)
{
    s.settings.setTheme(o.theme == QLatin1String("dark") ? AppSettings::ThemeMode::Dark : AppSettings::ThemeMode::Light);
    s.settings.setDefaultDeviceType(QStringLiteral("lockhart"));
    s.settings.setOffline(true);
    // the design states show XSEmu's warm-up; the -warmup-off states show it turned off in Settings
    s.settings.setXsemuWarmup(!o.state.endsWith(QLatin1String("warmup-off")));
    const bool firstLaunch = o.state.startsWith(QLatin1String("first-launch"));
    s.settings.setArtLookups(false); // until the fixtures' art is seeded, so no lookup races it
    const bool libraryState = isLibraryState(o.state) && o.state != QLatin1String("library-empty");
    const QString games = root(QStringLiteral("games"));
    if (libraryState) {
        s.settings.setGameFolders(!demoDir().isEmpty() ? QStringList{games}
                                                       : QStringList{QDir(games).filePath(QStringLiteral("Coastline Drive")), QDir(games).filePath(QStringLiteral("Archive")),
                                                                     QDir(games).filePath(QStringLiteral("SignalGarden"))});
        s.library.rescanNow();
        resolveFeatured(s);
        seedLibrary(s);
    } else {
        s.settings.setGameFolders(o.state == QLatin1String("library-empty") || o.state == QLatin1String("first-launch")
                                      || o.state == QLatin1String("first-launch-network") || o.state == QLatin1String("first-launch-folders")
                                      ? QStringList()
                                      : QStringList{games});
        s.library.rescanNow();
        resolveFeatured(s);
    }
    if (o.state == QLatin1String("first-launch-folders-found")) {
        seedArt(s, findGame(s, g_featured[0]), QStringLiteral("coast"), true);
        seedArt(s, findGame(s, g_featured[1]), QStringLiteral("quiet"), false);
    }
    seedLog(findGame(s, g_featured[0]), 3 * 3600);
    seedLog(findGame(s, g_featured[1]), 2 * 86400);
    if (!demoDir().isEmpty() && !libraryState) {
        for (const Game& g : s.library.games())
            seedArt(s, g, QStringLiteral("quiet"), false);
    }
    s.settings.setArtLookups(true);
    s.settings.setFirstLaunchDone(!firstLaunch);
    if (!firstLaunch && !isLibraryState(o.state))
        seedWarmups(s);

    const Game signal = findGame(s, g_featured[2]);
    const Game coast = findGame(s, g_featured[0]);
    const QString& st = o.state;

    const Game quiet = findGame(s, g_featured[1]);
    if (st == QLatin1String("library-search"))
        w.libraryPage()->searchBox()->setText(coast.title());
    else if (st == QLatin1String("library-search-none"))
        w.libraryPage()->searchBox()->setText(QStringLiteral("racing"));
    else if (st == QLatin1String("library-runner-own-window") || st == QLatin1String("library-runner-floating-bar")) {
        // a third-party runner in its own window (it is never embedded): the library banner and the floating bar
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("victory-lite"));
        s.emulator.simulateForScreenshot(EmulatorController::State::Running, coast, {});
    } else if (st == QLatin1String("library-paused") || st == QLatin1String("library-stop-first"))
        s.emulator.simulateForScreenshot(EmulatorController::State::Paused, coast, pausedStats());
    else if (st == QLatin1String("details") || st == QLatin1String("details-warmup-off"))
        w.showGameDetails(coast);
    else if (st == QLatin1String("details-no-art"))
        w.showGameDetails(signal);
    else if (st == QLatin1String("details-precache-unsupported")) {
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("larp-amd"));
        w.showGameDetails(coast);
    } else if (st == QLatin1String("details-mods") || st == QLatin1String("details-mods-no-loader")) {
        // the game's mods under a runner that loads game files and plugins, and under one that loads none
        seedMods(coast);
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"),
                                   st == QLatin1String("details-mods") ? QStringLiteral("darner") : QString::fromLatin1(Runners::kProtocolCore));
        w.showGameDetails(coast);
    } else if (st == QLatin1String("details-runs-with-victory-lite")) {
        // the fork's four switches for this game: render scale, display size, texture cap, VRAM pressure
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("victory-lite"));
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("renderScale"), QStringLiteral("0.75"));
        w.showGameDetails(coast);
    } else if (st == QLatin1String("details-overrides-runner")) {
        // SandBar's switches and choices for one game: its stats panel switch on, the Runners page's
        // reflections switch off for every game, and a 60 fps cap
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("sandbar"));
        s.settings.setRunnerOption(QStringLiteral("sandbar"), QStringLiteral("reflections"), false);
        s.settings.setGameOverride(coast.titleId(), AppSettings::gameOptionKey(QStringLiteral("sandbar"), QStringLiteral("statsPanel")), true);
        if (const RunnerSpec* sandbar = Runners::find(QStringLiteral("sandbar"))) {
            for (const RunnerSpec::Setting& setting : sandbar->settings) {
                if (setting.key == QLatin1String("fps") && setting.values.contains(QStringLiteral("16667")))
                    s.settings.setGameOverride(coast.titleId(), setting.key, QStringLiteral("16667"));
            }
        }
        w.showGameDetails(coast);
    } else if (st == QLatin1String("details-settings-summary") || st == QLatin1String("game-settings") || st == QLatin1String("game-settings-modified")) {
        // larp (GIMZZY) with three settings changed for the game: a resolution, reduced ray tracing and
        // HDR10 on over the Runners page's off; the summary card on Game details, the Graphics category,
        // and Modified only with Reset all's question
        const QString gimzzy = QStringLiteral("larp-gimzzy");
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), gimzzy);
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("resolution"), QStringLiteral("2560x1440"));
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("rayTracing"), QStringLiteral("reduced"));
        s.settings.setGameOverride(coast.titleId(), AppSettings::gameOptionKey(gimzzy, QStringLiteral("hdr10")), true);
        if (st == QLatin1String("details-settings-summary")) {
            w.showGameDetails(coast);
        } else {
            w.showGameSettings(coast);
            if (st == QLatin1String("game-settings-modified")) {
                w.gameSettingsPage()->setModifiedOnly(true);
                w.gameSettingsPage()->askResetAll();
            }
        }
    } else if (st == QLatin1String("game-settings-switched")) {
        // the game ran with larp (GIMZZY) at 40 fps with HDR10 on, and Runs with moves it to Clancy: the
        // frame rate carries over, HDR10 stays saved for larp (GIMZZY)
        const QString gimzzy = QStringLiteral("larp-gimzzy");
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), gimzzy);
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("frameRate"), QStringLiteral("40"));
        s.settings.setGameOverride(coast.titleId(), AppSettings::gameOptionKey(gimzzy, QStringLiteral("hdr10")), true);
        w.showGameSettings(coast);
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("clancy"));
        QApplication::processEvents();
        w.gameSettingsPage()->showCategory(SettingCategory::Performance);
    } else if (st.startsWith(QLatin1String("details-overrides-core"))) {
        // the XSEmu Core's settings for one game: ray tracing on and a 60 fps cap in its settings file;
        // the first state is before the Core has sent its schema, so only ray tracing is offered
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QString::fromLatin1(Runners::kProtocolCore));
        if (st == QLatin1String("details-overrides-core"))
            s.settings.setCoreSettingsSchema(QJsonDocument::fromJson(R"j([
                {"id":"console.profile","group":"System","label":"Console","help":"","apply":"restart","default":"series_s","type":"choice","options":["series_s","series_x"]},
                {"id":"window.maximized","group":"Window","label":"Start maximized","help":"","apply":"restart","default":false,"type":"bool"},
                {"id":"gpu.raytracing","group":"GPU","label":"Ray tracing","help":"","apply":"restart","default":false,"type":"bool"},
                {"id":"gpu.shader_cache","group":"GPU","label":"Translation cache","help":"","apply":"restart","default":true,"type":"bool"},
                {"id":"gpu.compile_threads","group":"GPU","label":"Pipeline compile threads","help":"","apply":"live","default":0,"type":"int","min":0,"max":64,"unit":"threads"},
                {"id":"present.vsync","group":"Present","label":"Vsync","help":"","apply":"live","default":true,"type":"bool"},
                {"id":"present.frame_cap","group":"Present","label":"Frame cap","help":"","apply":"live","default":0,"type":"int","min":0,"max":360,"unit":"fps"},
                {"id":"audio.output","group":"Audio","label":"Output","help":"","apply":"restart","default":"wasapi","type":"choice","options":["wasapi","null"]},
                {"id":"harness.title","group":"Harness","label":"Synthetic title","help":"","apply":"restart","default":false,"type":"bool"}
            ])j").array());
        TitleConfig(Paths::coreSettingsToml(coast.titleId())).set({{QStringLiteral("gpu.raytracing"), true}, {QStringLiteral("present.frame_cap"), 60}});
        w.showGameDetails(coast);
    } else if (st == QLatin1String("details-runs-with-picker"))
        w.showGameDetails(coast);
    else if (st == QLatin1String("details-runs-with-victory-lite-pin")) {
        // a saved Series X that the runner's Series S pin overrides
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("device_type"), QStringLiteral("anaconda"));
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("victory-lite"));
        w.showGameDetails(coast);
    }
    else if (st.startsWith(QLatin1String("details-artwork"))) {
        CoverCache::Entry e = s.covers.cache().entry(coast.titleId());
        e.pinned = true;
        e.authors = {QStringLiteral("Mira Okafor"), QStringLiteral("Mira Okafor"), QStringLiteral("tidewright"), {}};
        s.covers.cache().put(coast.titleId(), e);
        const QString icon = root(QStringLiteral("coast-icon.png"));
        paintArt(QStringLiteral("coast"), QSize(256, 256)).save(icon);
        s.covers.setCustomImage(coast.titleId(), CoverCache::Kind::Icon, icon);
        w.showGameDetails(coast);
    } else if (st == QLatin1String("details-run-profile")) {
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runProfile"),
                                   QStringList{QStringLiteral("XCL_SHADER_BACKEND=dxil"), QStringLiteral("XCL_LOOP_GUARD=4096"),
                                               QStringLiteral("XCL_DISPLAY_MODE=2560x1440"), QStringLiteral("XCL_NETWORK=1")});
        w.showGameDetails(coast);
    } else if (st == QLatin1String("share-settings") || st.startsWith(QLatin1String("import-"))) {
        if (st == QLatin1String("share-settings")) {
            s.settings.setGameOverride(coast.titleId(), QStringLiteral("device_type"), QStringLiteral("anaconda"));
            s.settings.setGameOverride(coast.titleId(), QStringLiteral("display_mode"), QStringLiteral("1920x1080"));
            s.settings.setGameOverride(coast.titleId(), QStringLiteral("raytracing"), QStringLiteral("tier1_1"));
            s.settings.setGameOverride(coast.titleId(), QStringLiteral("overlay"), true);
            s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("darner"));
        }
        w.showGameDetails(coast);
    }
    else if (st.startsWith(QLatin1String("warmup"))) {
        w.showPage(Page::Warmup);
        // the page renders the game its own list is on: select the same one, and move off it first
        // because selecting the row it is already on emits nothing
        const auto pickSignal = [&w, &signal] {
            for (QWidget* child : w.findChildren<QWidget*>()) {
                if (QByteArray(child->metaObject()->className()) != "WarmupPage")
                    continue;
                if (auto* gamePicker = child->findChild<QComboBox*>()) {
                    const int row = gamePicker->findData(signal.titleId());
                    if (row >= 0) {
                        if (gamePicker->currentIndex() == row && gamePicker->count() > 1)
                            gamePicker->setCurrentIndex(row == 0 ? 1 : 0);
                        gamePicker->setCurrentIndex(row);
                    }
                }
                break;
            }
        };
        if (st == QLatin1String("warmup-runner"))
            s.settings.setGameOverride(signal.titleId(), QStringLiteral("runner"), QStringLiteral("victory-lite"));
        if (st == QLatin1String("warmup-runner-behind-pin")) {
            // a copy installed before the catalog's pin moved on: the page names the copy that runs
            seedRunner(QStringLiteral("victory-lite"), QStringLiteral("2e01ab4"), 6 * 24 * 3600);
            s.settings.setGameOverride(signal.titleId(), QStringLiteral("runner"), QStringLiteral("victory-lite"));
            pickSignal();
        }
        if (st == QLatin1String("warmup-custom-runner")) {
            // a user-added VIctory fork, installed: its pre-cache steps come from the source-build spec
            const QJsonObject source{{QStringLiteral("commit"), QStringLiteral("64bd58f5fb794216894bc0e33e03a3a64d19c347")},
                                     {QStringLiteral("tree"), QStringLiteral("34844940e7b4325f8c7cc5a202b29460d29cfa74")},
                                     {QStringLiteral("needsTables"), false},
                                     {QStringLiteral("precache"), QStringLiteral("warm")}};
            s.settings.setCustomRunner(QStringLiteral("fixture/runtime"), source.toVariantMap());
            s.runners.setSettings(&s.settings);
            // the id is derived from the repository: take the one custom spec the list gained
            for (const RunnerSpec* spec : s.runners.specs()) {
                if (!spec->custom)
                    continue;
                RunnerManager::Status installed;
                installed.state = RunnerManager::State::Installed;
                installed.installedVersion = spec->commit;
                installed.pinnedVersion = spec->commit;
                // the install check wants the program to exist: a placeholder stands in for the build
                const QString exe = QDir(spec->installDir()).filePath(spec->executable);
                QDir().mkpath(QFileInfo(exe).absolutePath());
                QFile placeholder(exe);
                if (placeholder.open(QIODevice::WriteOnly | QIODevice::Truncate))
                    placeholder.write("MZ");
                installed.executable = exe;
                s.runners.simulateForScreenshot(spec->id, installed);
                s.settings.setGameOverride(signal.titleId(), QStringLiteral("runner"), spec->id);
            }
            pickSignal();
        }
        if (st == QLatin1String("warmup-unsupported")) {
            s.settings.setGameOverride(signal.titleId(), QStringLiteral("runner"), QStringLiteral("larp-amd"));
            pickSignal();
        }
        if (st == QLatin1String("warmup-running"))
            s.warmup.simulateForScreenshot(WarmupController::State::Running, signal, runningProgress());
        else if (st == QLatin1String("warmup-paused-ram")) {
            WarmupController::Progress p = runningProgress();
            p.pausedForRam = true;
            p.ramFreeMb = 980;
            p.etaS.reset();
            s.warmup.simulateForScreenshot(WarmupController::State::PausedForRam, signal, p);
        } else if (st == QLatin1String("warmup-failed")) {
            WarmupController::Progress p = runningProgress();
            p.done = 31044;
            WarmupRun run;
            run.titleId = signal.titleId();
            run.titleName = signal.title();
            run.done = 31044;
            run.total = 41906;
            run.tookS = 160;
            run.result = WarmupRun::Result::Failed;
            run.exitCode = 3;
            run.left = -1; // a crash reports no count of what it left
            run.finishedAt = QDateTime::currentDateTime();
            s.settings.clearRecentWarmups();
            s.settings.addRecentWarmup(run); // the record Continue is offered from
            QDir().mkpath(QFileInfo(WarmupController::logPath()).absolutePath());
            QFile log(WarmupController::logPath());
            if (log.open(QIODevice::WriteOnly | QIODevice::Truncate))
                log.write("warm-up: the driver compile of DXIL 3f2a91c07d1e4b55 crashed (0xC0000005)\n");
            s.warmup.simulateForScreenshot(WarmupController::State::Failed, signal, p,
                                           QStringLiteral("warm-up: the driver compile of DXIL 3f2a91c07d1e4b55 crashed (0xC0000005)"), run);
        } else if (st == QLatin1String("warmup-finished")) {
            WarmupController::Progress p = runningProgress();
            p.phase = QStringLiteral("rest");
            p.done = p.total;
            p.ramFreeMb = 11674;
            WarmupRun run;
            run.titleId = signal.titleId();
            run.titleName = signal.title();
            run.done = 41906;
            run.total = 41906;
            run.tookS = 192;
            run.finishedAt = QDateTime::currentDateTime();
            s.warmup.simulateForScreenshot(WarmupController::State::Finished, signal, p, {}, run);
        } else if (st == QLatin1String("warmup-cancelled") || st == QLatin1String("warmup-stopped")) {
            const bool stopped = st == QLatin1String("warmup-stopped");
            WarmupController::Progress p = runningProgress();
            WarmupRun run;
            run.titleId = signal.titleId();
            run.titleName = signal.title();
            run.done = 27292;
            run.total = 41906;
            run.left = 41906 - 27292;
            run.tookS = 124;
            run.result = stopped ? WarmupRun::Result::StoppedPartWay : WarmupRun::Result::Cancelled;
            run.exitCode = stopped ? 0 : 4;
            run.finishedAt = QDateTime::currentDateTime();
            s.settings.clearRecentWarmups();
            s.settings.addRecentWarmup(run); // the record Continue is offered from
            s.warmup.simulateForScreenshot(stopped ? WarmupController::State::StoppedPartWay : WarmupController::State::Cancelled, signal, p, {}, run);
        } else if (st == QLatin1String("warmup-blocked"))
            s.emulator.simulateForScreenshot(EmulatorController::State::Paused, signal, pausedStats());
    } else if (st.startsWith(QLatin1String("settings"))) {
        w.showPage(Page::Settings);
        if (st.startsWith(QLatin1String("settings-shaders"))) {
            w.settingsPage()->showSection(SettingsPage::Section::Shaders);
        } else if (st == QLatin1String("settings-network"))
            w.settingsPage()->showSection(SettingsPage::Section::Network);
        else if (st == QLatin1String("settings-run-profile"))
            w.settingsPage()->showSection(SettingsPage::Section::RunProfile);
        else if (st == QLatin1String("settings-overlay"))
            w.settingsPage()->showSection(SettingsPage::Section::Overlay);
        else if (st == QLatin1String("settings-folders"))
            w.settingsPage()->showSection(SettingsPage::Section::GameFolders);
        else if (st == QLatin1String("settings-runners-folder")) {
            // the Runners folder as a user sets it: from settings, not from the lever's XSEMU_RUNNERS_DIR
            qunsetenv("XSEMU_RUNNERS_DIR");
            s.settings.setRunnersFolder(root(QStringLiteral("runners")));
            w.settingsPage()->showSection(SettingsPage::Section::GameFolders);
        }
        else if (st == QLatin1String("settings-saves"))
            w.settingsPage()->showSection(SettingsPage::Section::Saves);
#ifdef Q_OS_LINUX
        else if (st == QLatin1String("settings-linux"))
            w.settingsPage()->showSection(SettingsPage::Section::Linux);
#endif
        else if (st == QLatin1String("settings-input"))
            w.settingsPage()->showSection(SettingsPage::Section::Input);
        else if (st == QLatin1String("settings-graphics"))
            w.settingsPage()->showSection(SettingsPage::Section::Graphics);
        else if (st == QLatin1String("settings-logs")) {
            seedCrashDump(signal);
            w.settingsPage()->showSection(SettingsPage::Section::Logs);
        } else if (st == QLatin1String("settings-about")) {
            w.settingsPage()->showSection(SettingsPage::Section::About);
        } else if (st == QLatin1String("settings-updates")) {
            UpdateService::Status shown;
            shown.state = UpdateService::State::Available;
            shown.launcherVersion = QStringLiteral(XSEMU_VERSION);
            shown.launcherUpdate = true;
            shown.checkedAt = QDateTime::currentDateTimeUtc();
            ReleaseInfo release;
            release.tag = QStringLiteral("v0.1.0-pre.2");
            release.version = QStringLiteral("0.1.0-pre.2");
            release.prerelease = true;
            release.launcher.version = QStringLiteral("0.1.0-pre.2");
            shown.release = release;
            shown.message = QStringLiteral("XSEmu Launcher 0.1.0-pre.2 is available.");
            s.updates.simulateForScreenshot(shown);
            w.settingsPage()->showSection(SettingsPage::Section::Updates);
        }
    } else if (st == QLatin1String("mods") || st == QLatin1String("mods-empty")) {
        if (st == QLatin1String("mods"))
            seedMods(coast);
        s.settings.setGameOverride(coast.titleId(), QStringLiteral("runner"), QStringLiteral("larp-amd"));
        w.modsPage()->showGame(coast.titleId());
        w.showPage(Page::Mods);
    } else if (st.startsWith(QLatin1String("saves"))) {
        // a user-added fork is a save location like the curated runners: show it in the list
        QString customId;
        if (st == QLatin1String("saves-custom-runner")) {
            const QJsonObject source{{QStringLiteral("commit"), QStringLiteral("64bd58f5fb794216894bc0e33e03a3a64d19c347")},
                                     {QStringLiteral("tree"), QStringLiteral("34844940e7b4325f8c7cc5a202b29460d29cfa74")},
                                     {QStringLiteral("needsTables"), false},
                                     {QStringLiteral("precache"), QStringLiteral("warm")}};
            s.settings.setCustomRunner(QStringLiteral("fixture/victory"), source.toVariantMap());
            s.runners.setSettings(&s.settings);
            for (const RunnerSpec* spec : s.runners.specs()) {
                if (!spec->custom)
                    continue;
                customId = spec->id;
                RunnerManager::Status installed;
                installed.state = RunnerManager::State::Installed;
                installed.installedVersion = spec->commit;
                installed.pinnedVersion = spec->commit;
                const QString exe = QDir(spec->installDir()).filePath(spec->executable);
                QDir().mkpath(QFileInfo(exe).absolutePath());
                QFile placeholder(exe);
                if (placeholder.open(QIODevice::WriteOnly | QIODevice::Truncate))
                    placeholder.write("MZ");
                installed.executable = exe;
                s.runners.simulateForScreenshot(spec->id, installed);
            }
        }
        const auto seed = [](const QString& name, const QString& display, int bytes) {
            return Saves::Snapshot{name, display, QDateTime::currentDateTimeUtc(),
                                   {{QStringLiteral("Save Game Data"), QByteArray(bytes, 'f')},
                                    {QStringLiteral("Save Game Header"), QByteArray(296, 'h')}}};
        };
        QList<SaveTransfer::Target> targets;
        for (const SaveTransfer::Title& title : SaveTransfer::titles(s.library.games()))
            targets += SaveTransfer::targets(title, s.settings, s.runners.specs());
        for (const auto& target : targets) {
            QString error;
            if (target.runner == QLatin1String("xsemu")) {
                SaveStore::write(target.root, *target.format, seed(QStringLiteral("SARC0000"), QStringLiteral("Autosave"), 640 * 1024), &error);
                SaveStore::write(target.root, *target.format, seed(QStringLiteral("SARC0015"), QStringLiteral("Manual save"), 448 * 1024), &error);
                SaveTransfer::install(target, seed(QStringLiteral("SARC0015"), QStringLiteral("Manual save"), 512 * 1024), Paths::launcherDataDir(), {}, &error);
            } else if (!customId.isEmpty() && target.runner == customId) {
                SaveStore::write(target.root, *target.format, seed(QStringLiteral("SARC0042"), QStringLiteral("Custom runner save"), 300 * 1024), &error);
            } else if (target.runner == QLatin1String("darner")) {
                SaveStore::write(target.root, *target.format, seed(QStringLiteral("SARC0000"), QStringLiteral("Autosave"), 384 * 1024), &error);
            } else if (target.runner == QLatin1String("sandbar")) {
                SaveStore::write(target.root, *target.format, seed(QStringLiteral("SARC0001"), QStringLiteral("Manual save"), 256 * 1024), &error);
            } else if (target.runner == QLatin1String("larp") && (st == QLatin1String("saves-synced") || st == QLatin1String("saves-sync-conflict"))) {
                if (st == QLatin1String("saves-sync-conflict"))
                    SaveStore::write(target.root, *target.format, seed(QStringLiteral("SARC0000"), QStringLiteral("Autosave"), 400 * 1024), &error);
                SaveStore::write(target.root, *target.format, seed(QStringLiteral("SARC0003"), QStringLiteral("Manual save"), 320 * 1024), &error);
            }
        }
        // the automatic sync as Play runs it: larp's saves brought into Darner, or a conflict
        // where both changed (the first sync of two different copies)
        const auto library = s.library.games();
        const auto first = std::find_if(library.cbegin(), library.cend(), [](const Game& g) { return SaveTransfer::titleOf(g).has_value(); });
        if (first != library.cend() && (st == QLatin1String("saves-synced") || st == QLatin1String("saves-sync-conflict"))) {
            s.settings.setGameOverride(first->titleId(), QStringLiteral("runner"), QStringLiteral("darner"));
            LaunchErrors::syncSaves(&w, s, *first, {});
        }
        w.showPage(Page::Saves);
        if (st == QLatin1String("saves-exporting")) {
            if (auto* saves = w.findChild<SavesPage*>())
                saves->showArchiveProgressForScreenshot();
        }
    } else if (st.startsWith(QLatin1String("runners"))) {
        w.showPage(Page::Runners);
        // the cards a state is about, open; every other card shut to its strip, as a player first sees them
        QStringList open;
        const QString lite = QStringLiteral("victory-lite");
        if (st == QLatin1String("runners-expanded"))
            open << QStringLiteral("larp-amd");
        else if (st == QLatin1String("runners-expanded-all")) {
            for (const RunnerSpec* spec : s.runners.specs())
                open << spec->id;
        } else if (st == QLatin1String("runners-sandbar") || st == QLatin1String("runners-larp") || st == QLatin1String("runners-larp-gimzzy"))
            open << st.mid(QStringLiteral("runners-").size());
        else if (st.endsWith(QLatin1String("-terms")) && st.startsWith(QLatin1String("runners-larp")))
            open << st.mid(QStringLiteral("runners-").size()).chopped(QStringLiteral("-terms").size());
        else if (st.endsWith(QLatin1String("-setup")))
            open << st.mid(QStringLiteral("runners-").size()).chopped(QStringLiteral("-setup").size());
        else if (st == QLatin1String("runners-mirror") || st == QLatin1String("runners-rollback"))
            open << QStringLiteral("darner");
        else if (st == QLatin1String("runners-options") || st == QLatin1String("runners-victory-lite") || st == QLatin1String("runners-building")
                 || st == QLatin1String("runners-install-error") || st == QLatin1String("runners-toolchains-msvc-missing-card"))
            open << lite;
        else if (st == QLatin1String("runners-custom-not-found")) {
            for (const RunnerSpec* spec : s.runners.specs())
                if (spec->custom)
                    open << spec->id;
        }
        s.settings.setExpandedRunners(open);
        if (st == QLatin1String("runners-attention")) {
            // what needs the player, on shut cards: an update, a setup step that failed, an install that failed
            RunnerManager::Status larp;
            larp.state = RunnerManager::State::Installed;
            larp.pinnedVersion = larp.installedVersion = Runners::find(QStringLiteral("larp"))->pinnedVersion();
            larp.executable = QCoreApplication::applicationFilePath();
            s.runners.simulateForScreenshot(QStringLiteral("larp"), larp);
            s.settings.setRunnerSetup(QStringLiteral("larp"), QStringLiteral("nvidiaProfile"),
                                      {{QStringLiteral("outcome"), QStringLiteral("failed")},
                                       {QStringLiteral("at"), QStringLiteral("2026-12-06T18:20:00Z")},
                                       {QStringLiteral("line"), QStringLiteral("NVIDIA driver profile: the driver refused the setting (NvAPI_DRS_SaveSettings: status -1)")}});
            RunnerManager::Status f;
            f.state = RunnerManager::State::Failed;
            f.pinnedVersion = Runners::find(lite)->pinnedVersion();
            f.error = QStringLiteral("The build stopped: cargo exited with code 101 (linker link.exe not found). Nothing was installed.");
            s.runners.simulateForScreenshot(lite, f);
            // and the build it would try again waits for the C++ build tools
            ToolchainReport r;
            r.checked = true;
            r.at = QDateTime::currentDateTimeUtc();
            for (const auto& [tool, name, state] : {std::tuple{"git", "Git", ToolCheck::State::Ready}, std::tuple{"msvc", "the Visual Studio C++ build tools", ToolCheck::State::Missing},
                                                    std::tuple{"rust", "Rust", ToolCheck::State::Ready}}) {
                ToolCheck c;
                c.tool = QLatin1String(tool);
                c.name = QString::fromUtf8(name);
                c.state = state;
                r.tools << c;
            }
            s.toolchains.simulateForScreenshot(r);
        }
        if (st.startsWith(QLatin1String("runners-toolchains-"))) {
            // what the probe would find on four kinds of PC: the notice and the cards follow the result
            ToolchainReport r;
            r.checked = true;
            r.at = QDateTime::currentDateTimeUtc();
            r.winget = false;
            const auto add = [&r](const char* tool, const char* name, ToolCheck::State state, const QString& detail = {}) {
                ToolCheck c;
                c.tool = QLatin1String(tool);
                c.name = QString::fromUtf8(name);
                c.state = state;
                c.detail = detail;
                r.tools << c;
            };
            add("git", "Git", ToolCheck::State::Ready);
            const bool msvcMissing = st.startsWith(QLatin1String("runners-toolchains-msvc-missing"));
            const bool msvcNoSdk = st == QLatin1String("runners-toolchains-msvc-no-sdk");
            add("msvc", "the Visual Studio C++ build tools",
                msvcNoSdk ? ToolCheck::State::MissingWindowsSdk : msvcMissing ? ToolCheck::State::Missing : ToolCheck::State::Ready,
                msvcNoSdk ? QStringLiteral("the build tools are installed, but the Windows SDK is not")
                          : msvcMissing ? QStringLiteral("the C++ build tools are not installed") : QString());
            add("rust", "Rust",
                st == QLatin1String("runners-toolchains-rust-missing")       ? ToolCheck::State::Missing
                : st == QLatin1String("runners-toolchains-rust-no-default")  ? ToolCheck::State::NoDefaultToolchain
                                                                             : ToolCheck::State::Ready,
                st == QLatin1String("runners-toolchains-rust-no-default") ? QStringLiteral("rustup is installed but no Rust toolchain is set as the default") : QString());
            s.toolchains.simulateForScreenshot(r);
            // what the picture shows, in words: the notice, and whether each Install can be pressed
            QTimer::singleShot(0, &w, [&w, st] {
                if (auto* note = w.findChild<QWidget*>(QStringLiteral("toolchainNotice")))
                    QTextStream(stderr) << "capability " << st << ": notice shown=" << note->isVisibleTo(&w) << Qt::endl;
                for (const QAbstractButton* b : w.findChildren<QAbstractButton*>()) {
                    const QString name = b->objectName();
                    if (name.startsWith(QLatin1String("install-")))
                        QTextStream(stderr) << "capability " << st << ": " << name << " visible=" << b->isVisibleTo(&w) << " enabled=" << b->isEnabled()
                                            << " tooltip=\"" << b->toolTip() << "\"" << Qt::endl;
                }
            });
            if (st == QLatin1String("runners-toolchains-msvc-missing-card")) {
                // the first card the notice blocks, so the picture shows its reason and its disabled Install
                QTimer::singleShot(0, &w, [&w] {
                    QWidget* card = w.findChild<QWidget*>(QStringLiteral("runner-victory-lite"));
                    if (!card)
                        return;
                    for (QScrollArea* area : w.findChildren<QScrollArea*>()) {
                        if (!area->isAncestorOf(card))
                            continue;
                        if (QScrollBar* bar = area->verticalScrollBar())
                            bar->setValue(card->mapTo(area->widget(), QPoint(0, 0)).y() - 88);
                        break;
                    }
                });
            }
        }
        if (st == QLatin1String("runners-victory-lite")) {
            // the source build's card sits at the end of the list: scroll so that it is in the picture
            QTimer::singleShot(0, &w, [&w] {
                QWidget* card = w.findChild<QWidget*>(QStringLiteral("runner-victory-lite"));
                if (!card)
                    return;
                for (QScrollArea* area : w.findChildren<QScrollArea*>()) {
                    if (!area->isAncestorOf(card))
                        continue;
                    if (QScrollBar* bar = area->verticalScrollBar())
                        bar->setValue(card->mapTo(area->widget(), QPoint(0, 0)).y() - 88);
                    break;
                }
            });
        }
        if (st == QLatin1String("runners-sandbar") || st == QLatin1String("runners-larp") || st == QLatin1String("runners-larp-gimzzy")
            || st == QLatin1String("runners-larp-gimzzy-terms")) {
            // the card's own switches, scrolled to the top: a runner from GitHub, one shared on Fluxer, one on Discord;
            // -terms with its Terms row opened
            const bool terms = st.endsWith(QLatin1String("-terms"));
            const QString id = st.mid(QStringLiteral("runners-").size()).chopped(terms ? QStringLiteral("-terms").size() : 0);
            QTimer::singleShot(350, &w, [&w, id, terms] {
                QWidget* card = w.findChild<QWidget*>(QStringLiteral("runner-") + id);
                if (auto* row = terms ? w.findChild<RunnerUi::TermsRow*>(QStringLiteral("runnerTermsRow-") + id) : nullptr)
                    row->setExpanded(true);
                for (QScrollArea* area : card ? w.findChildren<QScrollArea*>() : QList<QScrollArea*>()) {
                    if (!area->isAncestorOf(card))
                        continue;
                    if (QScrollBar* bar = area->verticalScrollBar())
                        bar->setValue(card->mapTo(area->widget(), QPoint(0, 0)).y() - 24);
                    break;
                }
            });
        }
        if (st == QLatin1String("runners-larp-setup") || st == QLatin1String("runners-larp-gimzzy-setup")) {
            // the card installed, scrolled to its setup step and the keys under it
            const QString id = st.mid(QStringLiteral("runners-").size()).chopped(QStringLiteral("-setup").size());
            RunnerManager::Status m;
            m.state = RunnerManager::State::Installed;
            m.pinnedVersion = m.installedVersion = Runners::find(id)->pinnedVersion();
            m.executable = QCoreApplication::applicationFilePath(); // a file that is there, so its buttons are live
            s.runners.simulateForScreenshot(id, m);
            QTimer::singleShot(350, &w, [&w, id] {
                QWidget* row = w.findChild<QWidget*>(QStringLiteral("setupRow-%1-nvidiaProfile").arg(id));
                for (QScrollArea* area : row ? w.findChildren<QScrollArea*>() : QList<QScrollArea*>()) {
                    if (!area->isAncestorOf(row))
                        continue;
                    if (QScrollBar* bar = area->verticalScrollBar())
                        bar->setValue(row->mapTo(area->widget(), QPoint(0, 0)).y() - 120);
                    break;
                }
            });
        }
        if (st == QLatin1String("runners-mirror")) {
            // its own forge refused the download, so the copy came from its copy on the community mirror: the card names it
            const QString id = QStringLiteral("darner");
            const RunnerSpec* spec = Runners::find(id);
            RunnerManager::Status m;
            m.state = RunnerManager::State::Installed;
            m.pinnedVersion = m.installedVersion = spec->pinnedVersion();
            m.installedFrom = spec->homes().value(1, *spec).sourceLabel();
            s.runners.simulateForScreenshot(id, m);
            QTimer::singleShot(350, &w, [&w, id] {
                QWidget* card = w.findChild<QWidget*>(QStringLiteral("runner-") + id);
                for (QScrollArea* area : card ? w.findChildren<QScrollArea*>() : QList<QScrollArea*>()) {
                    if (!area->isAncestorOf(card))
                        continue;
                    if (QScrollBar* bar = area->verticalScrollBar())
                        bar->setValue(card->mapTo(area->widget(), QPoint(0, 0)).y() - 24);
                    break;
                }
            });
        }
        if (st == QLatin1String("runners-options")) {
            // its card's own switch, scrolled into view: the fork's 8 GB RAM profile, off as the fork has it
            QTimer::singleShot(350, &w, [&w] {
                QWidget* toggle = w.findChild<QWidget*>(QStringLiteral("option-victory-lite-ram8gb"));
                for (QScrollArea* area : toggle ? w.findChildren<QScrollArea*>() : QList<QScrollArea*>()) {
                    if (area->isAncestorOf(toggle)) {
                        area->ensureWidgetVisible(toggle, 0, 180);
                        break;
                    }
                }
            });
        }
        if (st == QLatin1String("runners-building")) {
            RunnerManager::Status b;
            b.state = RunnerManager::State::Installing;
            b.pinnedVersion = Runners::find(lite)->pinnedVersion();
            b.progress.step = QStringLiteral("Building");
            b.progress.stepIndex = 3;
            b.progress.stepCount = 4;
            b.progress.phase = 1;
            b.progress.done = 212;
            b.progress.total = 389;
            b.progress.detail = QStringLiteral("Compiling naga v24.0.0");
            b.progress.startedAt = QDateTime::currentDateTime().addSecs(-252);
            s.runners.simulateForScreenshot(lite, b);
        } else if (st == QLatin1String("runners-install-error")) {
            RunnerManager::Status f;
            f.state = RunnerManager::State::Failed;
            f.pinnedVersion = Runners::find(lite)->pinnedVersion();
            f.error = QStringLiteral("The build stopped: cargo exited with code 101 (linker link.exe not found). Nothing was installed.");
            s.runners.simulateForScreenshot(lite, f);
        } else if (st == QLatin1String("runners-update-available") || st == QLatin1String("runners-attention")) {
            // a newer release whose digest is published, and one that publishes none (unverified)
            RunnerUpdate::Entry verified;
            verified.kind = RunnerUpdate::Kind::Release;
            verified.tag = QStringLiteral("v2026.12.03.01");
            verified.assetName = QStringLiteral("darner.exe");
            verified.assetUrl = QStringLiteral("https://git.gtahub.st/TrustNo1/Darner/releases/download/v2026.12.03.01/darner.exe");
            verified.sha256 = QStringLiteral("b7d1f0a4c9e2775d3f6b8a0c1d2e3f405162738495a6b7c8d9e0f1a2b3c4d5e6");
            verified.publishedAt = QDateTime::currentDateTime().addDays(-3);
            RunnerUpdate::Entry unverified;
            unverified.kind = RunnerUpdate::Kind::Release;
            unverified.tag = QStringLiteral("v2026.12.06-amd-4.3");
            unverified.assetName = QStringLiteral("larp-amd-fix-4.3.zip");
            unverified.assetUrl = QStringLiteral("https://github.com/iceboerg00/larp-amd/releases/download/v2026.12.06-amd-4.3/larp-amd-fix-4.3.zip");
            unverified.publishedAt = QDateTime::currentDateTime().addDays(-1);
            QHash<QString, RunnerUpdate::Entry> found;
            found.insert(QStringLiteral("darner"), verified);
            found.insert(QStringLiteral("larp-amd"), unverified);
            s.runners.updates().simulateForScreenshot(found, QDateTime::currentDateTime().addSecs(-7 * 60));
        } else if (st == QLatin1String("runners-versions")) {
            // an installed copy with a kept one, and the repository's recent releases: the version picker
            seedRunner(QStringLiteral("darner"), Runners::find(QStringLiteral("darner"))->pinnedVersion(), 26 * 3600, QStringLiteral("v2026.12.03.01"));
            const auto release = [](const QString& tag, int daysAgo, const QString& digest, bool prerelease = false) {
                RunnerUpdate::Entry e;
                e.kind = RunnerUpdate::Kind::Release;
                e.tag = tag;
                e.assetName = QStringLiteral("darner.exe");
                e.assetUrl = QStringLiteral("https://git.gtahub.st/TrustNo1/Darner/releases/download/%1/%2").arg(tag, e.assetName);
                e.sha256 = digest;
                e.prerelease = prerelease;
                e.publishedAt = QDateTime::currentDateTime().addDays(-daysAgo);
                return e;
            };
            QHash<QString, QList<RunnerUpdate::Entry>> lists;
            lists.insert(QStringLiteral("darner"),
                         {release(QStringLiteral("v2026.12.05.01"), 1, QString(64, QLatin1Char('4'))),
                          release(QStringLiteral("v2026.12.03.01"), 3, QString(64, QLatin1Char('2'))),
                          release(QStringLiteral("v2026.12.01.02"), 5, QString(64, QLatin1Char('2'))),
                          release(QStringLiteral("v2026.12.01.01-beta"), 6, QString(64, QLatin1Char('7')), true),
                          release(QStringLiteral("v2026.11.28.01"), 8, {})});
            s.runners.updates().simulateForScreenshot({}, QDateTime::currentDateTime().addSecs(-7 * 60), {}, lists);
        } else if (st == QLatin1String("runners-rollback")) {
            // a copy that went back to the pinned release: the one it kept is one click away
            seedRunner(QStringLiteral("darner"), Runners::find(QStringLiteral("darner"))->pinnedVersion(), 3 * 3600,
                       QStringLiteral("v2026.12.03.01"));
        }
    } else if (st == QLatin1String("first-launch-network"))
        w.firstLaunchPage()->setStep(1);
    else if (st == QLatin1String("first-launch-folders") || st == QLatin1String("first-launch-folders-found"))
        w.firstLaunchPage()->setStep(2);
    else if (st == QLatin1String("first-launch-runner"))
        w.firstLaunchPage()->setStep(FirstLaunchPage::RunnerStep);
    else if (st == QLatin1String("first-launch-runner-found")) {
        w.firstLaunchPage()->setStep(FirstLaunchPage::RunnerStep);
        w.firstLaunchPage()->existingInstalls()->scanner().setResult(foundOnThisPc());
    }
    if (st == QLatin1String("runners-found"))
        QTimer::singleShot(0, &w, [&w, &s] { openFoundInstalls(&w, s, false)->scanner().setResult(foundOnThisPc()); });

    w.resize(st == QLatin1String("in-game-fitted") && o.size == QSize(1280, 800) ? QSize(1280, 760) : o.size);
    w.show();
    // a state is shown as a warm launcher shows it: after the first background scans
    QEventLoop loop;
    const auto settled = [&s, &loop] {
        if (s.shaderCache.hasSnapshot() && s.hardware.ready())
            loop.quit();
    };
    QObject::connect(&s.shaderCache, &ShaderCacheMonitor::changed, &loop, settled);
    QObject::connect(&s.hardware, &HardwareMonitor::changed, &loop, settled);
    if (!s.shaderCache.hasSnapshot() || !s.hardware.ready())
        loop.exec();
    if (st.startsWith(QLatin1String("in-game"))) {
        s.settings.setGameOverride(signal.titleId(), QStringLiteral("runner"), QString::fromLatin1(Runners::kProtocolCore));
        playForReal(o, s, w, signal);
        return;
    }

    if (st == QLatin1String("details-runs-with-picker"))
        QTimer::singleShot(0, &w, [&w] { w.gameDetailsPage()->runsWith()->openPicker(); });
    if (st == QLatin1String("warmup-runner-picker"))
        QTimer::singleShot(0, &w, [&w, &s] {
            const RunnerManager::Status missing{RunnerManager::State::NotInstalled};
            for (const char* id : {"sandbar", "larp", "larp-gimzzy"})
                s.runners.simulateForScreenshot(QString::fromLatin1(id), missing);
            if (auto* picker = w.findChild<RunsWithSelector*>(QStringLiteral("warmupRunner")))
                picker->openPicker();
        });
    if (st == QLatin1String("saves-custom-runner")) {
        // the custom runner's card sorts after the curated ones: bring it, and its slot, into view
        QTimer::singleShot(350, &w, [&w] {
            auto* page = w.findChild<SavesPage*>();
            auto* scroll = page ? page->findChild<QScrollArea*>() : nullptr;
            if (!scroll)
                return;
            for (QWidget* card : page->findChildren<QWidget*>()) {
                if (card->objectName().startsWith(QLatin1String("saveRunner-custom-")))
                    scroll->ensureWidgetVisible(card, 0, 32);
            }
        });
    }
    if (st.startsWith(QLatin1String("details-mods")))
        QTimer::singleShot(0, &w, [&w] {
            if (QWidget* card = w.gameDetailsPage()->findChild<QWidget*>(QStringLiteral("modsCard"))) {
                QScrollArea* scroll = w.gameDetailsPage()->findChild<QScrollArea*>();
                scroll->verticalScrollBar()->setValue(card->mapTo(scroll->widget(), QPoint()).y() - 24);
            }
        });
    if (st == QLatin1String("details-runs-with-victory-lite") || st.startsWith(QLatin1String("details-overrides")))
        QTimer::singleShot(0, &w, [&w] {
            // the grab shows the overrides card, not the top of the page
            if (QWidget* card = w.gameDetailsPage()->findChild<QWidget*>(QStringLiteral("overridesCard"))) {
                QScrollArea* scroll = w.gameDetailsPage()->findChild<QScrollArea*>();
                scroll->verticalScrollBar()->setValue(card->mapTo(scroll->widget(), QPoint()).y() - 24);
            }
        });
    if (st == QLatin1String("details-run-profile"))
        QTimer::singleShot(0, &w, [&w] {
            QScrollBar* bar = w.gameDetailsPage()->findChild<QScrollArea*>()->verticalScrollBar();
            bar->setValue(bar->maximum());
        });
    if (st == QLatin1String("details-artwork"))
        QTimer::singleShot(0, &w, [&w] {
            w.gameDetailsPage()->findChild<QScrollArea*>()->ensureWidgetVisible(w.gameDetailsPage()->findChild<ArtworkCard*>(), 0, 24);
        });
    if (st == QLatin1String("details-artwork-match"))
        QTimer::singleShot(0, &w, [&w] { w.gameDetailsPage()->findChild<ArtworkCard*>()->chooseMatch(); });
    if (st == QLatin1String("runners-versions"))
        QTimer::singleShot(0, &w, [&w, &s] { RunnerUi::openVersionPicker(&w, s, QStringLiteral("darner")); });
    // the install confirmation itself: its runner's terms were accepted before
    if (st == QLatin1String("runners-install-confirm"))
        QTimer::singleShot(0, &w, [&w, &s] {
            s.runners.acceptTerms(QStringLiteral("victory-lite"), s.runners.spec(QStringLiteral("victory-lite"))->termsKey());
            RunnerUi::confirmInstall(&w, s, QStringLiteral("victory-lite"));
        });
    if (st == QLatin1String("runners-install-confirm-sandbar"))
        QTimer::singleShot(0, &w, [&w, &s] {
            s.runners.acceptTerms(QStringLiteral("sandbar"), s.runners.spec(QStringLiteral("sandbar"))->termsKey());
            RunnerUi::confirmInstall(&w, s, QStringLiteral("sandbar"));
        });
    // the terms asked before an install: a package with parts whose licence nobody knows, one whose
    // parts the launcher fetches, and terms that changed since the player accepted them
    if (st == QLatin1String("runners-terms"))
        QTimer::singleShot(0, &w, [&w, &s] { RunnerUi::confirmInstall(&w, s, QStringLiteral("larp-gimzzy")); });
    if (st == QLatin1String("runners-terms-clancy"))
        QTimer::singleShot(0, &w, [&w, &s] { RunnerUi::confirmInstall(&w, s, QStringLiteral("clancy")); });
    if (st == QLatin1String("runners-terms-changed"))
        QTimer::singleShot(0, &w, [&w, &s] {
            s.settings.setAcceptedRunnerTerms(QStringLiteral("larp"), QString(64, QLatin1Char('0')));
            RunnerUi::confirmInstall(&w, s, QStringLiteral("larp"));
        });
    if (st == QLatin1String("runners-custom-remove-confirm"))
        QTimer::singleShot(0, &w, [&w, &s] {
            for (const RunnerSpec* r : s.runners.specs()) {
                if (r->custom) {
                    RunnerUi::confirmRemoveCustomRunner(&w, s, r->id);
                    break;
                }
            }
        });
    if (st.startsWith(QLatin1String("runners-custom"))) {
        // the custom card sorts after every curated one: bring it into view for the grab
        QTimer::singleShot(0, &w, [&w] {
            auto* page = w.findChild<RunnersPage*>();
            auto* scroll = page ? page->findChild<QScrollArea*>() : nullptr;
            if (!scroll)
                return;
            for (QWidget* card : page->findChildren<QWidget*>()) {
                if (card->objectName().startsWith(QLatin1String("runner-custom-")))
                    QTimer::singleShot(0, scroll, [scroll, card] {
                        scroll->ensureWidgetVisible(card, 0, 32);
                        // a narrow window can scroll sideways to reach it; the grab shows the page from
                        // its left edge, as a person sees it
                        scroll->horizontalScrollBar()->setValue(0);
                    });
            }
        });
    }
    if (st == QLatin1String("runners-change-location")) {
        // an installed runner moving to another drive with little room left on it (the free space is invented)
        DiskSpace::setFreeBytesFunction([](const QString&) { return 14LL * 1024 * 1024 * 1024; });
        QTimer::singleShot(0, &w, [&w, &s] { RunnerUi::changeLocation(&w, s, QStringLiteral("victory-lite"), root(QStringLiteral("Games/Runners"))); });
    }
    if (st == QLatin1String("runners-rollback")) {
        // the kept copy's card in the middle of the page, with the cards around it
        QTimer::singleShot(0, &w, [&w] {
            QWidget* card = w.findChild<QWidget*>(QStringLiteral("runner-darner"));
            for (QWidget* parent = card ? card->parentWidget() : nullptr; parent; parent = parent->parentWidget()) {
                if (auto* scroll = qobject_cast<QScrollArea*>(parent)) {
                    QScrollBar* bar = scroll->verticalScrollBar();
                    bar->setValue(bar->value() + card->mapTo(scroll->viewport(), QPoint()).y()
                                  - (scroll->viewport()->height() - card->height()) / 2);
                    break;
                }
            }
        });
    }
    if (st == QLatin1String("runners-update-available")) {
        // bring the unverified second update into the same view as the verified one
        QTimer::singleShot(0, &w, [&w] {
            QWidget* card = w.findChild<QWidget*>(QStringLiteral("runner-larp-amd"));
            for (QWidget* parent = card ? card->parentWidget() : nullptr; parent; parent = parent->parentWidget()) {
                if (auto* scroll = qobject_cast<QScrollArea*>(parent)) {
                    scroll->ensureWidgetVisible(card, 0, 24);
                    break;
                }
            }
        });
    }
    if (st == QLatin1String("settings-runners-folder")) {
        QWidget* page = w.settingsPage()->sectionPage(SettingsPage::Section::GameFolders);
        if (auto* scroll = qobject_cast<QScrollArea*>(page->parentWidget() ? page->parentWidget()->parentWidget() : nullptr)) {
            if (QWidget* row = page->findChild<QWidget*>(QStringLiteral("runnersFolder")))
                QTimer::singleShot(0, scroll, [scroll, row] { scroll->ensureWidgetVisible(row, 0, 160); });
        }
    }
    if (st == QLatin1String("settings-shaders-clear")) {
        if (auto* clear = w.settingsPage()->sectionPage(SettingsPage::Section::Shaders)->findChild<QAbstractButton*>(QStringLiteral("clearShaderCache")))
            QTimer::singleShot(300, clear, &QAbstractButton::click);
    }
    if (st == QLatin1String("share-settings")) {
        QTimer::singleShot(0, &w, [&w, &s, id = coast.titleId()] {
            SettingsShare::openForGame(&w, s, id);
            if (auto* note = w.findChild<QLineEdit*>(QStringLiteral("shareNote"))) {
                note->setText(QStringLiteral("Locked 60 in the city on an RTX 5080. Series X needs 32 GB of RAM."));
                note->setCursorPosition(0);
            }
        });
    } else if (st == QLatin1String("share-defaults")) {
        w.showPage(Page::Settings);
        QTimer::singleShot(0, &w, [&w, &s] { SettingsShare::openForDefaults(&w, s); });
    } else if (st.startsWith(QLatin1String("import-"))) {
        // a profile made on another PC: three changes, a runner this PC lacks, a feature this build
        // doesn't have, a value out of range and a key this launcher doesn't know
        const QByteArray shared = QJsonDocument(QJsonObject{
            {QStringLiteral("schema"), QStringLiteral("xsemu-settings")},
            {QStringLiteral("version"), 1},
            {QStringLiteral("name"), g_featured[0] + QStringLiteral(" · 1440p 120 Hz")},
            {QStringLiteral("note"), QStringLiteral("Smooth in the city at 120 Hz. Series X needs 32 GB of RAM.")},
            {QStringLiteral("madeWith"), QJsonObject{{QStringLiteral("launcher"), QStringLiteral("0.1.0")}, {QStringLiteral("gpuVendor"), QStringLiteral("AMD")},
                                                     {QStringLiteral("gpu"), QStringLiteral("AMD Radeon RX 7900 XTX")}}},
            {QStringLiteral("game"), QJsonObject{{QStringLiteral("titleId"), coast.titleId()}, {QStringLiteral("title"), coast.title()}}},
            {QStringLiteral("settings"), QJsonObject{{QStringLiteral("device_type"), QStringLiteral("anaconda")},
                                                     {QStringLiteral("display_mode"), QStringLiteral("2560x1440@120")},
                                                     {QStringLiteral("raytracing"), QStringLiteral("tier1_1")},
                                                     {QStringLiteral("mouse_sensitivity"), 9},
                                                     {QStringLiteral("startIn"), QStringLiteral("fullscreen")},
                                                     {QStringLiteral("fsr_sharpness"), 0.4}}},
            {QStringLiteral("runner"), QJsonObject{{QStringLiteral("id"), QStringLiteral("victory-lite")},
                                                   {QStringLiteral("version"), Runners::find(QStringLiteral("victory-lite"))->pinnedVersion()}}},
        }).toJson(QJsonDocument::Compact);
        const QString code = QLatin1String(SettingsProfile::kCodePrefix)
                             + QString::fromLatin1(qCompress(shared).toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
        const QByteArray input = st == QLatin1String("import-error") ? code.left(code.size() - 24).toUtf8() : code.toUtf8();
        QTimer::singleShot(0, &w, [&w, &s, input, id = coast.titleId()] { SettingsImport::fromText(&w, s, input, id); });
    }
    if (st == QLatin1String("library-stop-first"))
        w.play(quiet); // the real launch check: Busy while Coastline Drive is paused
    else if (st == QLatin1String("cold-cache"))
        w.libraryPage()->requestPlay(quiet); // the real prompt: its last warm-up stopped part way

    if (st.startsWith(QLatin1String("error"))) {
        if (st == QLatin1String("error-files-missing")) {
            // the game as the library knew it, on a drive that is no longer there; the check is real
            Game gone = quiet;
            gone.folder = root(QStringLiteral("unplugged/Archive/Quiet"));
            gone.configPath = QDir(gone.folder).filePath(QStringLiteral("MicrosoftGame.config"));
            LaunchErrors::showLaunchProblem(&w, s, gone, s.emulator.checkLaunch(gone), [] {});
        } else if (st == QLatin1String("error-emulator-missing")) {
            // the emulator as a user sets it, at a path that no longer holds it; the check is real
            qunsetenv("XSEMU_EMULATOR");
            s.settings.setEmulatorPathOverride(root(QStringLiteral("XSEmu/XSEmu.exe")));
            LaunchErrors::showLaunchProblem(&w, s, coast, s.emulator.checkLaunch(coast), [] {});
        } else if (st == QLatin1String("error-not-enough-ram")) {
            // fixture numbers: the need is the real one (1 GB floor + the launch need setting), free RAM is invented
            EmulatorController::LaunchCheck check;
            check.problem = EmulatorController::LaunchCheck::Problem::NotEnoughRam;
            check.needMb = s.emulator.launchNeedMb();
            check.freeMb = 812;
            LaunchErrors::showLaunchProblem(&w, s, coast, check, [] {});
        } else {
            EmulatorController::ExitInfo info;
            info.game = signal;
            if (st == QLatin1String("error-crash")) {
                info.kind = EmulatorController::ExitInfo::Kind::Crash;
                info.exitCode = int(0xC0000005u);
                info.message = QStringLiteral("XSEmu Core stopped with an access violation while the game was loading.");
            } else {
                info.kind = EmulatorController::ExitInfo::Kind::DeviceRemoved;
                info.exitCode = int(0x887A0006u);
                info.message = QStringLiteral("DXGI_ERROR_DEVICE_HUNG (0x887A0006)");
            }
            LaunchErrors::showExit(&w, info, [] {});
        }
    }

    if (st == QLatin1String("library-runner-floating-bar")) {
        FloatingBar* bar = w.floatingBar();
        bar->showForScreenshot();
        if (!o.grab.isEmpty())
            QTimer::singleShot(500, bar, [bar, path = o.grab] { grabAndQuit(*bar, path); });
        return;
    }
    if (st == QLatin1String("warmup-runner") || st == QLatin1String("warmup-runner-behind-pin")) {
        // the real pre-cache: fake-xsemu stands in for the fork's shader translation
        QString error;
        if (!s.warmup.start(false, signal, &error))
            QTextStream(stderr) << "cannot start the pre-cache: " << error << Qt::endl;
        if (!o.grab.isEmpty())
            QTimer::singleShot(3000, &w, [&w, path = o.grab] { grabAndQuit(w, path); });
        return;
    }
    if (st == QLatin1String("warmup-unsupported") || st == QLatin1String("details-precache-unsupported"))
        QTimer::singleShot(450, &w, [&w, st] { logCapabilityState(w, st); });
    if (!o.grab.isEmpty())
        QTimer::singleShot(600, &w, [&w, path = o.grab] { grabAndQuit(w, path); });
}

#endif
