// The Runners page's cards shut to one strip each: the name, its chips, the version and the main action,
// with what needs the player still named while shut. A click on the strip or its chevron, or Space on the
// chevron, opens the full card; Expand all / Collapse all opens or shuts every card; which cards are
// open is kept in the settings and comes back after a restart.
#include "AppSettings.h"
#include "Paths.h"
#include "Runner.h"
#include "RunnerManager.h"
#include "app/Services.h"
#include "pages/RunnersPage.h"
#include "theme/Theme.h"
#include "widgets/Badge.h"
#include "widgets/Button.h"
#include "widgets/Shell.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QLabel>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

namespace {

const QString kAvailable = QStringLiteral("clancy");
const QString kInstalled = QStringLiteral("darner");

// A curated runner with a setup step on this OS (larp's NVIDIA driver profile on Windows; Linux skips it).
QString runnerWithSetup()
{
    for (const RunnerSpec& spec : Runners::curated())
        if (!spec.setup.isEmpty() && spec.id != kAvailable && spec.id != kInstalled)
            return spec.id;
    return {};
}

Shell* card(QWidget& page, const QString& id) { return page.findChild<Shell*>(QStringLiteral("runner-") + id); }
bool open(QWidget& page, const QString& id) { return !card(page, id)->panel()->isHidden(); }
template <typename T>
T* part(QWidget& page, const QString& name, const QString& id) { return card(page, id)->findChild<T*>(name + id); }
bool shownInStrip(QWidget& page, QWidget* w, const QString& id) { return w && w->isVisibleTo(card(page, id)->header()); }

RunnerManager::Status installed(const QString& id)
{
    RunnerManager::Status st;
    st.state = RunnerManager::State::Installed;
    st.pinnedVersion = st.installedVersion = Runners::find(id)->pinnedVersion();
    st.executable = QCoreApplication::applicationFilePath(); // a file that is there, so it counts as runnable
    return st;
}

}

class TestRunnersPage : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void init();
    void theExpandedListSurvivesTheSettingsFile();
    void cardsStartShutAsOneStripWithTheirMainAction();
    void aClickOnTheStripOrTheChevronOpensAndShutsIt();
    void theChevronOpensItFromTheKeyboard();
    void expandAllOpensEveryCardAndCollapseAllShutsThem();
    void openCardsComeBackAfterARestart();
    void whatNeedsThePlayerIsNamedOnAShutCard();

private:
    QTemporaryDir m_dir;
};

void TestRunnersPage::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    qputenv("XSEMU_LAUNCHER_DATA", m_dir.filePath(QStringLiteral("launcher")).toUtf8());
    qputenv("XSEMU_RUNNERS_DIR", m_dir.filePath(QStringLiteral("runners")).toUtf8());
    qputenv("XCL_DATA_ROOT", m_dir.filePath(QStringLiteral("xcl")).toUtf8());
    qputenv("XCL_DXIL_CACHE", m_dir.filePath(QStringLiteral("dxil")).toUtf8());
    qputenv("XSEMU_GPU", "10de:NVIDIA fixture");
    qputenv("XSEMU_REDUCED_MOTION", "1");
    Theme::instance().install(*qApp);
    QVERIFY(Runners::find(kAvailable) && Runners::find(kInstalled));
}

void TestRunnersPage::init()
{
    AppSettings(Paths::settingsFile()).setExpandedRunners({});
}

void TestRunnersPage::theExpandedListSurvivesTheSettingsFile()
{
    {
        AppSettings settings(Paths::settingsFile());
        settings.setRunnerExpanded(kInstalled, true);
        settings.setRunnerExpanded(kAvailable, true);
        settings.setRunnerExpanded(kInstalled, false);
    }
    QCOMPARE(AppSettings(Paths::settingsFile()).expandedRunners(), QStringList{kAvailable});
    AppSettings(Paths::settingsFile()).setExpandedRunners({});
    QCOMPARE(AppSettings(Paths::settingsFile()).expandedRunners(), QStringList{});
}

void TestRunnersPage::cardsStartShutAsOneStripWithTheirMainAction()
{
    Services s;
    s.runners.simulateForScreenshot(kInstalled, installed(kInstalled));
    RunnersPage page(s);
    page.resize(1000, 800);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));

    for (const RunnerSpec* spec : s.runners.specs())
        QVERIFY2(!open(page, spec->id), qPrintable(spec->id + QStringLiteral(" starts open")));
    // not installed: its pinned version and Install, in the strip
    auto* install = part<QAbstractButton>(page, QStringLiteral("rowAction-"), kAvailable);
    QVERIFY(shownInStrip(page, install, kAvailable));
    QCOMPARE(install->text(), QStringLiteral("Install"));
    auto* version = part<QLabel>(page, QStringLiteral("runnerVersion-"), kAvailable);
    QVERIFY(shownInStrip(page, version, kAvailable));
    QVERIFY(version->text().contains(Runners::find(kAvailable)->pinnedVersion()));
    // installed: its version and the Installed chip, and no button to press
    QVERIFY(!shownInStrip(page, part<QAbstractButton>(page, QStringLiteral("rowAction-"), kInstalled), kInstalled));
    QVERIFY(part<QLabel>(page, QStringLiteral("runnerVersion-"), kInstalled)->text().contains(Runners::find(kInstalled)->pinnedVersion()));
    bool chip = false;
    for (const Badge* b : card(page, kInstalled)->header()->findChildren<Badge*>())
        chip = chip || (b->isVisibleTo(card(page, kInstalled)->header()) && b->text() == QStringLiteral("Installed"));
    QVERIFY(chip);
    // the strip is one line: far shorter than an open card
    QVERIFY(card(page, kAvailable)->height() < 60);
}

void TestRunnersPage::aClickOnTheStripOrTheChevronOpensAndShutsIt()
{
    Services s;
    RunnersPage page(s);
    page.resize(1000, 800);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));

    auto* chevron = part<QAbstractButton>(page, QStringLiteral("runnerToggle-"), kAvailable);
    QVERIFY(chevron);
    QCOMPARE(chevron->accessibleName(), QStringLiteral("Show %1's details").arg(Runners::find(kAvailable)->name));
    chevron->click();
    QVERIFY(open(page, kAvailable));
    QCOMPARE(s.settings.expandedRunners(), QStringList{kAvailable});
    QCOMPARE(chevron->accessibleName(), QStringLiteral("Hide %1's details").arg(Runners::find(kAvailable)->name));
    // open, the card's own actions take over from the strip's
    QVERIFY(!shownInStrip(page, part<QAbstractButton>(page, QStringLiteral("rowAction-"), kAvailable), kAvailable));
    QVERIFY(!shownInStrip(page, part<QLabel>(page, QStringLiteral("runnerVersion-"), kAvailable), kAvailable));
    QVERIFY(part<QAbstractButton>(page, QStringLiteral("install-"), kAvailable)->isVisibleTo(&page));
    QTRY_VERIFY(card(page, kAvailable)->height() > 120);
    for (const RunnerSpec* spec : s.runners.specs())
        QCOMPARE(open(page, spec->id), spec->id == kAvailable);

    // a click on the strip itself, away from its buttons
    QWidget* strip = card(page, kAvailable)->header();
    QTest::mouseClick(strip, Qt::LeftButton, {}, QPoint(strip->width() / 2, strip->height() / 2));
    QVERIFY(!open(page, kAvailable));
    QVERIFY(s.settings.expandedRunners().isEmpty());
    QTest::mouseClick(strip, Qt::LeftButton, {}, QPoint(strip->width() / 2, strip->height() / 2));
    QVERIFY(open(page, kAvailable));
}

void TestRunnersPage::theChevronOpensItFromTheKeyboard()
{
    Services s;
    RunnersPage page(s);
    page.resize(1000, 800);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));

    auto* chevron = part<QAbstractButton>(page, QStringLiteral("runnerToggle-"), kInstalled);
    QVERIFY(chevron->focusPolicy() & Qt::TabFocus);
    chevron->setFocus(Qt::TabFocusReason);
    QTest::keyClick(chevron, Qt::Key_Space);
    QVERIFY(open(page, kInstalled));
    QTest::keyClick(chevron, Qt::Key_Space);
    QVERIFY(!open(page, kInstalled));
}

void TestRunnersPage::expandAllOpensEveryCardAndCollapseAllShutsThem()
{
    Services s;
    RunnersPage page(s);
    page.resize(1000, 800);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));

    auto* all = page.findChild<QAbstractButton*>(QStringLiteral("expandAllRunners"));
    QVERIFY(all && all->isVisibleTo(&page));
    QCOMPARE(all->text(), QStringLiteral("Expand all"));
    all->click();
    for (const RunnerSpec* spec : s.runners.specs())
        QVERIFY2(open(page, spec->id), qPrintable(spec->id + QStringLiteral(" stayed shut")));
    QCOMPARE(all->text(), QStringLiteral("Collapse all"));
    all->click();
    for (const RunnerSpec* spec : s.runners.specs())
        QVERIFY(!open(page, spec->id));
    QCOMPARE(all->text(), QStringLiteral("Expand all"));

    // one card open is enough to make it shut them all
    part<QAbstractButton>(page, QStringLiteral("runnerToggle-"), kAvailable)->click();
    QCOMPARE(all->text(), QStringLiteral("Collapse all"));
    all->click();
    QVERIFY(!open(page, kAvailable));
    QVERIFY(s.settings.expandedRunners().isEmpty());
}

void TestRunnersPage::openCardsComeBackAfterARestart()
{
    {
        Services s;
        RunnersPage page(s);
        part<QAbstractButton>(page, QStringLiteral("runnerToggle-"), kInstalled)->click();
        QVERIFY(open(page, kInstalled));
    }
    Services s;
    RunnersPage page(s);
    page.resize(1000, 800);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));
    for (const RunnerSpec* spec : s.runners.specs())
        QCOMPARE(open(page, spec->id), spec->id == kInstalled);
}

void TestRunnersPage::whatNeedsThePlayerIsNamedOnAShutCard()
{
    Services s;
    // an update to the installed runner
    RunnerManager::Status update = installed(kInstalled);
    update.state = RunnerManager::State::UpdateAvailable;
    update.updateVersion = QStringLiteral("v2099.01.01.01");
    update.updateVerified = true;
    s.runners.simulateForScreenshot(kInstalled, update);
    // a setup step that failed on an installed runner, where this OS has one
    const QString setup = runnerWithSetup();
    const QString step = setup.isEmpty() ? QString() : Runners::find(setup)->setup.first().key;
    if (!setup.isEmpty()) {
        s.runners.simulateForScreenshot(setup, installed(setup));
        s.settings.setRunnerSetup(setup, step, {{QStringLiteral("outcome"), QStringLiteral("failed")}, {QStringLiteral("line"), QStringLiteral("refused")}});
    }
    // an install that failed
    RunnerManager::Status failed;
    failed.state = RunnerManager::State::Failed;
    failed.pinnedVersion = Runners::find(kAvailable)->pinnedVersion();
    failed.error = QStringLiteral("The download stopped.");
    s.runners.simulateForScreenshot(kAvailable, failed);

    RunnersPage page(s);
    page.resize(1000, 800);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));
    QVERIFY(!open(page, kInstalled) && !open(page, kAvailable));

    const auto chips = [&page](const QString& id) {
        QStringList out;
        for (const Badge* b : card(page, id)->header()->findChildren<Badge*>())
            if (b->isVisibleTo(card(page, id)->header()))
                out << b->text();
        return out;
    };
    QVERIFY2(chips(kInstalled).contains(QStringLiteral("Update available: v2099.01.01.01")), qPrintable(chips(kInstalled).join(QLatin1Char('|'))));
    auto* updateButton = part<QAbstractButton>(page, QStringLiteral("rowAction-"), kInstalled);
    QVERIFY(shownInStrip(page, updateButton, kInstalled));
    QCOMPARE(updateButton->text(), QStringLiteral("Update"));

    QVERIFY(chips(kAvailable).contains(QStringLiteral("Install failed")));
    QCOMPARE(part<QAbstractButton>(page, QStringLiteral("rowAction-"), kAvailable)->text(), QStringLiteral("Try again"));
    QCOMPARE(part<Badge>(page, QStringLiteral("runnerStatus-"), kAvailable)->toolTip(), failed.error);

    if (setup.isEmpty())
        QSKIP("No curated runner has a setup step on this OS.");
    QVERIFY(!open(page, setup));
    QVERIFY2(chips(setup).contains(QStringLiteral("Setup failed")), qPrintable(chips(setup).join(QLatin1Char('|'))));
    QVERIFY(part<Badge>(page, QStringLiteral("runnerAttention-"), setup)->toolTip().startsWith(Runners::find(setup)->setup.first().label));
    // the step set now: the chip goes
    s.settings.setRunnerSetup(setup, step, {{QStringLiteral("outcome"), QStringLiteral("done")}});
    QVERIFY(!chips(setup).contains(QStringLiteral("Setup failed")));
}

QTEST_MAIN(TestRunnersPage)
#include "tst_runnerspage.moc"
