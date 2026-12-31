#pragma once

#include <QHash>
#include <QSet>
#include <QWidget>

class Button;
class FlowLayout;
class InfoNote;
class Label;
class QVBoxLayout;
class RunnerCard;
class Services;

// Runners page: the runners on this PC, then the ones that can be installed, every curated runner as a card with its badges, pin and licence, install state and
// the action that fits it. Each card starts shut to its one-line strip (name, chips, version, main action)
// and opens on a click; which are open is remembered, and Expand all / Collapse all opens or shuts them all (Install, Update to the curated pin, Uninstall, Cancel); an install shows
// its steps inside its card. A runner the user added carries Remove (forget the entry, never its
// files) and, when its folder is gone, Locate to point it at where the folder moved. The header names
// the detected GPU the recommendation is based on.
class RunnersPage : public QWidget {
    Q_OBJECT
public:
    explicit RunnersPage(Services& services, QWidget* parent = nullptr);

private:
    void reorder();
    // What a source build needs from this PC, from the probe: one notice at the top naming each missing
    // tool and the runners it blocks, and each blocked card's reason with its Install disabled.
    void refreshToolchains();
    QStringList toolsNeeded() const;
    QString installingId() const;
    QSet<QString> onPc() const; // the runners listed under "On this PC"
    bool anyExpanded() const;
    void refreshExpandAll();

    Services& m_s;
    QVBoxLayout* m_list;
    QHash<QString, RunnerCard*> m_cards;
    QWidget* m_installedHead;
    QWidget* m_availableHead;
    Label* m_installedCount;
    Label* m_availableCount;
    Button* m_expandAll;
    QString m_busy;
    QSet<QString> m_onPc;
    QWidget* m_toolRow = nullptr;
    InfoNote* m_toolNote = nullptr;
    Button* m_toolCheck = nullptr;
    QWidget* m_toolLinks = nullptr;
    FlowLayout* m_toolLinkRow = nullptr;
    QList<QWidget*> m_toolLinkButtons;
    QStringList m_toolLinkActions; // what the row shows, so a progress tick does not rebuild it
};
