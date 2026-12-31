#pragma once

#include <QHash>
#include <QWidget>

class Badge;
class Button;
class Card;
class FoundInstalls;
class ChoiceCard;
class InfoNote;
class Label;
class QButtonGroup;
class QComboBox;
class QRadioButton;
class QStackedWidget;
class QVBoxLayout;
struct RunnerSpec;
class Services;
class StepIndicator;
class Toggle;

// First launch: Console, Network, Game folders and Runner in a 640 px column
// with a footer bar. Game folders are written as they are picked, so the library scans them live;
// finishing writes the console default and the network choice and marks the first launch done.
class FirstLaunchPage : public QWidget {
    Q_OBJECT
public:
    enum Step { ConsoleStep, NetworkStep, FoldersStep, RunnerStep };

    explicit FirstLaunchPage(Services& services, QWidget* parent = nullptr);
    void setStep(int step);
    FoundInstalls* existingInstalls() const { return m_existing; }

signals:
    void addGamesRequested();
    void finished();

protected:
    void paintEvent(QPaintEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dropEvent(QDropEvent*) override;

private:
    QWidget* buildConsole();
    QWidget* buildNetwork();
    QWidget* buildFolders();
    QWidget* buildRunners();
    void refreshNetwork();
    void refreshFolders();
    void refreshRunnerGames();
    void refreshRunners();
    void refreshRunnerAction();
    void applyRunner();
    void finish();

    struct RunnerRow {
        Card* card;
        QRadioButton* pick;
        Badge* recommended;
        Badge* status;
        Badge* precache;
    };
    RunnerRow buildRunnerRow(const RunnerSpec& spec);

    Services& m_s;
    int m_step = 0;
    StepIndicator* m_steps;
    QStackedWidget* m_stack;
    QVBoxLayout* m_column;
    Label* m_version;
    Button* m_back;
    Button* m_skip;
    Button* m_next;
    ChoiceCard* m_seriesS = nullptr;
    Card* m_offlineCard = nullptr;
    Toggle* m_offline = nullptr;
    Label* m_signIn = nullptr;
    QWidget* m_dropZone = nullptr;
    Label* m_dropHint = nullptr;
    QWidget* m_found = nullptr;
    QVBoxLayout* m_folderRows = nullptr;
    Card* m_gamesCard = nullptr;
    InfoNote* m_warmNote = nullptr;
    QComboBox* m_runnerGame = nullptr;
    InfoNote* m_runnerContext = nullptr;
    QVBoxLayout* m_runnerRows = nullptr;
    QButtonGroup* m_runnerPicks = nullptr;
    Label* m_runnerNotice = nullptr;
    QHash<QString, RunnerRow> m_runnerCards;
    // runners set up before the launcher: looked for from the Game folders step on, shown on Runner
    FoundInstalls* m_existing = nullptr;
    Card* m_existingCard = nullptr;
    QString m_runnerChoice;
    bool m_runnerPicked = false;
    QString m_installRunner;
    QString m_installGame;
    QString m_runnerMessage;
};
