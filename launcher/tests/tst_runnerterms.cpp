// A runner's terms (RunnerSpec::terms): nothing installs until the player accepts them, Cancel installs
// nothing, the acceptance is remembered for that set of terms, a changed set is asked again and an
// unchanged one is not, and an installed copy keeps running whatever its terms became.
#include "app/Services.h"
#include "core/Paths.h"
#include "core/RunnerCatalog.h"
#include "pages/RunnerUi.h"
#include "theme/Theme.h"
#include "widgets/Button.h"
#include "widgets/Dialog.h"
#include "widgets/Text.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <algorithm>

namespace {

const QString kId = QStringLiteral("clancy");

QJsonObject term(const QString& name, const QString& licence, const QString& from, const QString& url = {})
{
    QJsonObject o{{QStringLiteral("name"), name}, {QStringLiteral("licence"), licence}, {QStringLiteral("from"), from}};
    if (!url.isEmpty())
        o.insert(QStringLiteral("url"), url);
    return o;
}

Dialog* openDialog(QWidget& window, const QString& name)
{
    for (Dialog* d : window.findChildren<Dialog*>(name)) {
        if (d->isVisible())
            return d;
    }
    return nullptr;
}

bool click(Dialog* d, const QString& button)
{
    auto* b = d ? d->findChild<Button*>(button) : nullptr;
    if (!b || !b->isVisible() || !b->isEnabled())
        return false;
    b->click();
    return true;
}

bool shows(Dialog* d, const QString& text)
{
    const auto labels = d->findChildren<QLabel*>();
    const auto buttons = d->findChildren<Button*>();
    return std::any_of(labels.begin(), labels.end(), [&](QLabel* l) { return l->isVisible() && l->text().contains(text); })
           || std::any_of(buttons.begin(), buttons.end(), [&](Button* b) { return b->isVisible() && b->text().contains(text); });
}

}

class TestRunnerTerms : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void aFeedNamesItsOwnTermsOrNone();
    void theKeyFollowsThePartsAndTheirTermsOnly();
    void cancelInstallsNothing();
    void acceptingInstallsAndIsRemembered();
    void anUnchangedSetIsNotAskedAgain();
    void aChangedSetIsAskedAgainAndTheInstalledCopyStillRuns();
    void termsThatChangeWhileTheDialogIsOpenAreShownAgain();
    void theCardsTermsRowIsOneLineUntilOpened();

private:
    // re-pin the runner at the local payload with these terms, and read the list again
    void feed(const QJsonArray& terms);

    QTemporaryDir m_dir;
    QString m_payload;
    QString m_sha256;
};

void TestRunnerTerms::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    qputenv("XSEMU_LAUNCHER_DATA", m_dir.filePath(QStringLiteral("launcher")).toUtf8());
    qputenv("XSEMU_RUNNERS_DIR", m_dir.filePath(QStringLiteral("runners")).toUtf8());
    qputenv("XCL_DATA_ROOT", m_dir.filePath(QStringLiteral("xcl")).toUtf8());
    qputenv("XCL_DXIL_CACHE", m_dir.filePath(QStringLiteral("dxil")).toUtf8());
    qputenv("XSEMU_GPU", "10de:NVIDIA fixture");
    Theme::instance().install(*qApp);
    const QByteArray payload("Not a program; this fixture must never run.");
    QFile asset(m_dir.filePath(QStringLiteral("fixture.exe")));
    QVERIFY(asset.open(QIODevice::WriteOnly));
    QCOMPARE(asset.write(payload), payload.size());
    asset.close();
    m_payload = asset.fileName();
    m_sha256 = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
    feed({term(QStringLiteral("Clancy"), QStringLiteral("GPL-3.0-or-later"), QStringLiteral("runner"), QStringLiteral("https://example.org/LICENSE")),
          term(QStringLiteral("Upscaler"), QStringLiteral("Vendor licence"), QStringLiteral("fetch"), QStringLiteral("https://example.org/upscaler")),
          term(QStringLiteral("Shaders"), QStringLiteral("unknown"), QStringLiteral("package"))});
}

void TestRunnerTerms::feed(const QJsonArray& terms)
{
    QFile f(m_dir.filePath(QStringLiteral("feed.json")));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(QJsonObject{
                              {kId, QJsonObject{{QStringLiteral("tag"), QStringLiteral("v-fixture")},
                                                {QStringLiteral("asset"), QStringLiteral("fixture.exe")},
                                                {QStringLiteral("sha256"), m_sha256},
                                                {QStringLiteral("url"), QUrl::fromLocalFile(m_payload).toString()},
                                                {QStringLiteral("executable"), QStringLiteral("fixture.exe")},
                                                {QStringLiteral("terms"), terms}}},
                              {QStringLiteral("darner"), QJsonObject{{QStringLiteral("tag"), QStringLiteral("v-fixture")},
                                                                     {QStringLiteral("asset"), QStringLiteral("fixture.exe")},
                                                                     {QStringLiteral("sha256"), m_sha256},
                                                                     {QStringLiteral("url"), QUrl::fromLocalFile(m_payload).toString()},
                                                                     {QStringLiteral("executable"), QStringLiteral("fixture.exe")}}},
                              {QStringLiteral("sandbar"), QJsonObject{{QStringLiteral("keep"), true}}}})
                .toJson());
    f.close();
    qputenv("XSEMU_RUNNER_FEED", f.fileName().toUtf8());
    Runners::useCatalog(RunnerCatalog::parse(RunnerCatalog::builtIn()), RunnerCatalog::Source::Fetched, QDateTime::currentDateTimeUtc());
}

void TestRunnerTerms::aFeedNamesItsOwnTermsOrNone()
{
    // re-pinned with terms: the feed's; re-pinned without: none, as a stand-in is not the real package;
    // kept: the catalog's own
    QCOMPARE(Runners::find(kId)->terms.size(), 3);
    QCOMPARE(Runners::find(kId)->terms.at(2).unknown(), true);
    QVERIFY(Runners::find(QStringLiteral("darner"))->terms.isEmpty());
    const RunnerSpec* sandbar = Runners::find(QStringLiteral("sandbar"));
    QVERIFY(!sandbar->terms.isEmpty());
    QCOMPARE(sandbar->terms.first().from, RunnerSpec::Term::From::Runner);

    // a runner with none asks nothing
    Services s;
    QVERIFY(s.runners.termsAccepted(QStringLiteral("darner")));
    QVERIFY(!s.runners.termsAccepted(QStringLiteral("sandbar")));
}

void TestRunnerTerms::theKeyFollowsThePartsAndTheirTermsOnly()
{
    RunnerSpec a;
    QVERIFY(a.termsKey().isEmpty());
    a.terms = {{QStringLiteral("Runner"), QStringLiteral("MIT"), QStringLiteral("https://a/1"), RunnerSpec::Term::From::Runner, {}},
               {QStringLiteral("Part"), QStringLiteral("Vendor"), QStringLiteral("https://a/2"), RunnerSpec::Term::From::Package, QStringLiteral("note")}};
    const QString key = a.termsKey();
    QCOMPARE(key.size(), 64);
    RunnerSpec b = a;
    std::reverse(b.terms.begin(), b.terms.end());
    b.terms[0].url = QStringLiteral("https://b/moved");
    b.terms[0].note = QStringLiteral("another note");
    b.terms[0].from = RunnerSpec::Term::From::Fetch;
    QCOMPARE(b.termsKey(), key); // order, links, notes and where it comes from are not the terms
    b.terms[0].licence = QStringLiteral("Vendor 2");
    QVERIFY(b.termsKey() != key); // new terms
    RunnerSpec c = a;
    c.terms << RunnerSpec::Term{QStringLiteral("New part"), QStringLiteral("MIT"), QStringLiteral("https://a/3"), RunnerSpec::Term::From::Package, {}};
    QVERIFY(c.termsKey() != key); // a new part
    // a name and a licence never run into each other
    RunnerSpec d, e;
    d.terms = {{QStringLiteral("A\tB"), QStringLiteral("MIT"), QStringLiteral("https://a/1"), RunnerSpec::Term::From::Runner, {}}};
    e.terms = {{QStringLiteral("A"), QStringLiteral("B\tMIT"), QStringLiteral("https://a/1"), RunnerSpec::Term::From::Runner, {}}};
    QVERIFY(d.termsKey() != e.termsKey());
}

void TestRunnerTerms::cancelInstallsNothing()
{
    Services s;
    QWidget window;
    window.resize(1000, 720);
    window.show();
    QCOMPARE(s.runners.status(kId).state, RunnerManager::State::NotInstalled);
    QVERIFY(!s.runners.termsAccepted(kId));

    // the manager itself refuses until they are accepted, whatever asks it
    QString error;
    QVERIFY(!s.runners.install(kId, &error));
    QVERIFY2(error.contains(QStringLiteral("Accept the terms")), qPrintable(error));
    QCOMPARE(s.runners.status(kId).state, RunnerManager::State::NotInstalled);

    RunnerUi::confirmInstall(&window, s, kId);
    Dialog* terms = openDialog(window, QStringLiteral("termsDialog"));
    QVERIFY(terms);
    for (const QString& text : {QStringLiteral("Clancy"), QStringLiteral("GPL-3.0-or-later"), QStringLiteral("Upscaler"), QStringLiteral("Vendor licence"),
                                QStringLiteral("Licence unknown"), QStringLiteral("not from XSEmu")})
        QVERIFY2(shows(terms, text), qPrintable(text));
    QVERIFY(!terms->findChild<QWidget*>(QStringLiteral("termsChanged")));
    // the install's own confirmation waits for them
    const auto open = window.findChildren<Dialog*>();
    QVERIFY(std::none_of(open.begin(), open.end(), [](Dialog* d) { return d->isVisible() && d->findChild<Button*>(QStringLiteral("confirmInstall")); }));
    QVERIFY(click(terms, QStringLiteral("cancelTerms")));
    QTRY_VERIFY(!openDialog(window, QStringLiteral("termsDialog")));
    QTest::qWait(50);
    const auto dialogs = window.findChildren<Dialog*>();
    QVERIFY(std::none_of(dialogs.begin(), dialogs.end(), [](Dialog* d) { return d->isVisible(); }));
    QCOMPARE(s.runners.status(kId).state, RunnerManager::State::NotInstalled);
    QVERIFY(!s.runners.hasInstall(kId));
    QVERIFY(!s.runners.termsAccepted(kId));
    QVERIFY(s.settings.acceptedRunnerTerms(kId).isEmpty());
}

void TestRunnerTerms::acceptingInstallsAndIsRemembered()
{
    Services s;
    QWidget window;
    window.resize(1000, 720);
    window.show();
    RunnerUi::confirmInstall(&window, s, kId);
    QVERIFY(click(openDialog(window, QStringLiteral("termsDialog")), QStringLiteral("acceptTerms")));
    QVERIFY(s.runners.termsAccepted(kId));
    QCOMPARE(s.settings.acceptedRunnerTerms(kId), Runners::find(kId)->termsKey());
    // the install's own confirmation follows, and only it starts the download
    QCOMPARE(s.runners.status(kId).state, RunnerManager::State::NotInstalled);
    Dialog* confirm = nullptr;
    for (Dialog* d : window.findChildren<Dialog*>()) {
        if (d->isVisible() && d->findChild<Button*>(QStringLiteral("confirmInstall")))
            confirm = d;
    }
    QVERIFY(confirm);
    QVERIFY(click(confirm, QStringLiteral("confirmInstall")));
    QTRY_COMPARE_WITH_TIMEOUT(s.runners.status(kId).state, RunnerManager::State::Installed, 30000);

    // remembered across a restart of the launcher
    Services again;
    QVERIFY(again.runners.termsAccepted(kId));
}

void TestRunnerTerms::anUnchangedSetIsNotAskedAgain()
{
    // the same parts and terms, with moved links and other notes
    feed({term(QStringLiteral("Shaders"), QStringLiteral("unknown"), QStringLiteral("package")),
          term(QStringLiteral("Clancy"), QStringLiteral("GPL-3.0-or-later"), QStringLiteral("runner"), QStringLiteral("https://example.org/v2/LICENSE")),
          term(QStringLiteral("Upscaler"), QStringLiteral("Vendor licence"), QStringLiteral("package"), QStringLiteral("https://example.org/v2/upscaler"))});
    Services s;
    QWidget window;
    window.resize(1000, 720);
    window.show();
    QVERIFY(s.runners.termsAccepted(kId));
    int ran = 0;
    RunnerUi::withTerms(&window, s, kId, QStringLiteral("install"), [&ran] { ++ran; });
    QCOMPARE(ran, 1);
    QVERIFY(!openDialog(window, QStringLiteral("termsDialog")));
    RunnerUi::confirmInstall(&window, s, kId);
    QVERIFY(!openDialog(window, QStringLiteral("termsDialog")));
    const auto dialogs = window.findChildren<Dialog*>();
    QVERIFY(std::any_of(dialogs.begin(), dialogs.end(), [](Dialog* d) { return d->isVisible() && d->findChild<Button*>(QStringLiteral("confirmInstall")); }));
}

void TestRunnerTerms::aChangedSetIsAskedAgainAndTheInstalledCopyStillRuns()
{
    feed({term(QStringLiteral("Clancy"), QStringLiteral("GPL-3.0-or-later"), QStringLiteral("runner"), QStringLiteral("https://example.org/LICENSE")),
          term(QStringLiteral("Upscaler"), QStringLiteral("Vendor licence"), QStringLiteral("fetch"), QStringLiteral("https://example.org/upscaler")),
          term(QStringLiteral("Shaders"), QStringLiteral("unknown"), QStringLiteral("package")),
          term(QStringLiteral("Frame generation"), QStringLiteral("Other vendor licence"), QStringLiteral("fetch"), QStringLiteral("https://example.org/fg"))});
    Services s;
    QWidget window;
    window.resize(1000, 720);
    window.show();
    QVERIFY(!s.runners.termsAccepted(kId));
    // the copy installed under the earlier terms keeps playing: nothing at Play asks
    QCOMPARE(s.runners.status(kId).state, RunnerManager::State::Installed);
    QVERIFY(s.runners.isRunnable(kId));
    QVERIFY(RunnerUi::termsStatus(s, *Runners::find(kId)).startsWith(QStringLiteral("Changed since you accepted them")));
    // a reinstall or update asks again, saying they changed
    QString error;
    QVERIFY(!s.runners.install(kId, &error));
    int ran = 0;
    RunnerUi::withTerms(&window, s, kId, QStringLiteral("update"), [&ran] { ++ran; });
    QCOMPARE(ran, 0);
    Dialog* terms = openDialog(window, QStringLiteral("termsDialog"));
    QVERIFY(terms);
    QVERIFY(terms->findChild<QWidget*>(QStringLiteral("termsChanged")));
    QVERIFY(shows(terms, QStringLiteral("Frame generation")));
    QVERIFY(shows(terms, QStringLiteral("Accept and update")));
    QVERIFY(click(terms, QStringLiteral("acceptTerms")));
    QCOMPARE(ran, 1);
    QVERIFY(s.runners.termsAccepted(kId));
    QVERIFY(RunnerUi::termsStatus(s, *Runners::find(kId)).startsWith(QStringLiteral("Accepted on this PC")));
}

void TestRunnerTerms::termsThatChangeWhileTheDialogIsOpenAreShownAgain()
{
    const QJsonArray before{term(QStringLiteral("Clancy"), QStringLiteral("GPL-3.0-or-later"), QStringLiteral("runner"), QStringLiteral("https://example.org/LICENSE")),
                            term(QStringLiteral("Upscaler"), QStringLiteral("Vendor licence"), QStringLiteral("fetch"), QStringLiteral("https://example.org/upscaler"))};
    feed(before);
    Services s;
    QWidget window;
    window.resize(1000, 720);
    window.show();
    QVERIFY(!s.runners.termsAccepted(kId));
    int ran = 0;
    RunnerUi::withTerms(&window, s, kId, QStringLiteral("install"), [&ran] { ++ran; });
    Dialog* shown = openDialog(window, QStringLiteral("termsDialog"));
    QVERIFY(shown);
    QVERIFY(!shows(shown, QStringLiteral("Late part")));
    const QString seen = Runners::find(kId)->termsKey();

    // a catalog refresh adds a part while the dialog is open: Accept records nothing it did not show
    QJsonArray after = before;
    after.append(term(QStringLiteral("Late part"), QStringLiteral("Late licence"), QStringLiteral("fetch"), QStringLiteral("https://example.org/late")));
    feed(after);
    QVERIFY(!s.runners.acceptTerms(kId, seen));
    QVERIFY(click(shown, QStringLiteral("acceptTerms")));
    QCOMPARE(ran, 0);
    QVERIFY(!s.runners.termsAccepted(kId));
    QTRY_VERIFY(openDialog(window, QStringLiteral("termsDialog")) && openDialog(window, QStringLiteral("termsDialog")) != shown);
    Dialog* again = openDialog(window, QStringLiteral("termsDialog"));
    QVERIFY(shows(again, QStringLiteral("Late part")));
    QVERIFY(click(again, QStringLiteral("acceptTerms")));
    QCOMPARE(ran, 1);
    QVERIFY(s.runners.termsAccepted(kId));
}

void TestRunnerTerms::theCardsTermsRowIsOneLineUntilOpened()
{
    const QJsonArray parts{term(QStringLiteral("Clancy"), QStringLiteral("GPL-3.0-or-later"), QStringLiteral("runner"), QStringLiteral("https://example.org/LICENSE")),
                           term(QStringLiteral("Upscaler"), QStringLiteral("Vendor licence"), QStringLiteral("fetch"), QStringLiteral("https://example.org/upscaler")),
                           term(QStringLiteral("Shaders"), QStringLiteral("unknown"), QStringLiteral("package")),
                           term(QStringLiteral("Overlay"), QStringLiteral("unknown"), QStringLiteral("package"))};
    feed(parts);
    Services s;
    s.settings.setAcceptedRunnerTerms(kId, {});
    const auto text = [](QWidget& w, const QString& name) {
        auto* l = w.findChild<QLabel*>(name + kId);
        return l && !l->isHidden() ? l->text() : QString();
    };
    const auto listed = [](QWidget& w, const QString& part) {
        const auto links = w.findChildren<Button*>();
        const auto labels = w.findChildren<QLabel*>();
        return std::any_of(links.begin(), links.end(), [&](Button* b) { return b->isVisible() && b->text().startsWith(part + QStringLiteral(" \u00B7")); })
               || std::any_of(labels.begin(), labels.end(), [&](QLabel* l) { return l->isVisible() && l->text().startsWith(part + QStringLiteral(" \u00B7")); });
    };

    {
        // collapsed: the count, the unknown licences, where the player stands and Show terms; no part
        RunnerUi::TermsRow row(s, *Runners::find(kId));
        row.resize(700, 200);
        row.show();
        QVERIFY(!row.expanded());
        QCOMPARE(text(row, QStringLiteral("runnerTermsParts-")), QStringLiteral("4 parts"));
        QCOMPARE(text(row, QStringLiteral("runnerTermsUnknown-")), QStringLiteral("2 licences unknown"));
        QCOMPARE(text(row, QStringLiteral("runnerTermsState-")), QStringLiteral("Not accepted yet"));
        auto* toggle = row.findChild<Button*>(QStringLiteral("runnerTermsToggle-") + kId);
        QVERIFY(toggle && toggle->isVisible());
        QCOMPARE(toggle->text(), QStringLiteral("Show terms"));
        QVERIFY(!row.findChild<QWidget*>(QStringLiteral("runnerTerms-") + kId)->isVisible());
        QVERIFY(!row.findChild<QWidget*>(QStringLiteral("runnerTermsStatus-") + kId)->isVisible());
        for (const char* part : {"Clancy", "Upscaler", "Shaders", "Overlay"})
            QVERIFY(!listed(row, QString::fromLatin1(part)));

        // opened: every part as the list showed it, and the full status
        toggle->click();
        QVERIFY(row.expanded());
        QCOMPARE(toggle->text(), QStringLiteral("Hide terms"));
        QTRY_VERIFY(row.findChild<QWidget*>(QStringLiteral("runnerTerms-") + kId)->isVisible());
        for (const char* part : {"Clancy", "Upscaler", "Shaders", "Overlay"})
            QVERIFY2(listed(row, QString::fromLatin1(part)), part);
        QVERIFY(text(row, QStringLiteral("runnerTermsStatus-")).startsWith(QStringLiteral("Not accepted yet")));
        toggle->click();
        QVERIFY(!row.expanded());
        QCOMPARE(toggle->text(), QStringLiteral("Show terms"));
        QTRY_VERIFY(!row.findChild<QWidget*>(QStringLiteral("runnerTerms-") + kId)->isVisible());

        // accepted, then the summary follows
        QVERIFY(s.runners.acceptTerms(kId, Runners::find(kId)->termsKey()));
        row.refresh();
        QCOMPARE(text(row, QStringLiteral("runnerTermsState-")), QStringLiteral("Accepted on this PC"));
    }

    // one part, every licence known, changed since the acceptance: said on the line, still collapsed
    feed({term(QStringLiteral("Clancy"), QStringLiteral("MIT"), QStringLiteral("runner"), QStringLiteral("https://example.org/LICENSE"))});
    RunnerUi::TermsRow row(s, *Runners::find(kId));
    row.show();
    QVERIFY(!row.expanded());
    QCOMPARE(text(row, QStringLiteral("runnerTermsParts-")), QStringLiteral("1 part"));
    QVERIFY(!row.findChild<QLabel*>(QStringLiteral("runnerTermsUnknown-") + kId));
    QCOMPARE(text(row, QStringLiteral("runnerTermsState-")), QStringLiteral("Changed since you accepted them"));
    QVERIFY(!row.findChild<QWidget*>(QStringLiteral("runnerTerms-") + kId)->isVisible());
}

QTEST_MAIN(TestRunnerTerms)
#include "tst_runnerterms.moc"
