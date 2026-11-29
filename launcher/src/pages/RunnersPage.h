#pragma once

#include <QHash>
#include <QSet>
#include <QWidget>

class Label;
class QVBoxLayout;
class RunnerCard;
class Services;

// Runners page: the runners on this PC, then the ones that can be installed, every curated runner as a card with its badges, pin and licence, install state and
// the action that fits it (Install, Update to the curated pin, Uninstall, Cancel); an install shows
// its steps inside its card. A runner the user added carries Remove (forget the entry, never its
// files) and, when its folder is gone, Locate to point it at where the folder moved. The header names
// the detected GPU the recommendation is based on.
class RunnersPage : public QWidget {
    Q_OBJECT
public:
    explicit RunnersPage(Services& services, QWidget* parent = nullptr);

private:
    void reorder();
    QString installingId() const;
    QSet<QString> onPc() const; // the runners listed under "On this PC"

    Services& m_s;
    QVBoxLayout* m_list;
    QHash<QString, RunnerCard*> m_cards;
    QWidget* m_installedHead;
    QWidget* m_availableHead;
    Label* m_installedCount;
    Label* m_availableCount;
    QString m_busy;
    QSet<QString> m_onPc;
};
