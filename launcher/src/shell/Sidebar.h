#pragma once

#include "Page.h"

#include <QWidget>

class Label;
class NavItem;
class NowPlayingCard;
class QVariantAnimation;
class Services;
class TaskCard;

// The 248 px sidebar: the mark and name with a search shortcut, the destinations in their groups
// (Library, Saves and Mods; Build: Warm-up and Runners; App: Settings) over a selection that glides between
// them, and at the bottom the background task (a warm-up or a runner install) with its progress,
// NOW PLAYING while a game runs, and the console line.
class Sidebar : public QWidget {
    Q_OBJECT
public:
    explicit Sidebar(Services& services, QWidget* parent = nullptr);
    void setCurrent(Page page);

signals:
    void navigate(Page page);
    void nowPlayingClicked();
    void searchRequested();

protected:
    void paintEvent(QPaintEvent*) override;

private:
    void refresh();

    Services& m_s;
    NavItem* m_library;
    NavItem* m_warmup;
    NavItem* m_runners;
    NavItem* m_saves;
    NavItem* m_mods;
    NavItem* m_settings;
    TaskCard* m_task;
    NowPlayingCard* m_now;
    Label* m_console;
    Label* m_network;
};
