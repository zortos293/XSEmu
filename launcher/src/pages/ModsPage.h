#pragma once

#include "core/Game.h"

#include <QWidget>

class Button;
class Label;
class ModsCard;
class PageHeader;
class QComboBox;
class Services;

// The Mods page: the mod library, one game at a time. Adds a mod from a .zip or a folder (with its
// name and version) for the game picked, and shows that game's mods in load order (ModsCard), where
// each is switched on or off, moved, or removed. How a runner plays them: docs/launcher-mods.md.
class ModsPage : public QWidget {
    Q_OBJECT
public:
    explicit ModsPage(Services& services, QWidget* parent = nullptr);
    void showGame(const QString& titleId);
    // Ask for the name and version of the mod at source, then add it for the game shown.
    void addFrom(const QString& source);

signals:
    void modsChanged(const QString& titleId);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void syncGames();
    void choose(bool folder);
    void add(const QString& source, const QString& name, const QString& version);
    Game current() const;
    Services& m_s;
    PageHeader* m_header;
    QComboBox* m_game;
    GameList m_games;
    Button* m_addZip;
    Button* m_addFolder;
    Label* m_status;
    ModsCard* m_card;
    bool m_busy = false;
};
