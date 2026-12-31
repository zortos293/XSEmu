#pragma once

#include "core/Game.h"
#include "widgets/Shell.h"

class Badge;
class Services;

// One game's mods in load order, for Game details and the Mods page: how the runner it plays with
// loads them, then a row per mod with its switch, its place in the load order, and the files it wins
// or loses to another enabled mod (ModLibrary, ModDeploy). With manage on, each row can also be
// removed from the library.
class ModsCard : public Shell {
    Q_OBJECT
public:
    explicit ModsCard(Services& services, bool manage, QWidget* parent = nullptr);
    void setGame(const Game& game);
    Game game() const { return m_game; }
    void refresh();

signals:
    void changed(const QString& titleId); // a mod was switched, moved or removed

private:
    void refreshLater();
    Services& m_s;
    bool m_manage;
    Game m_game;
    Badge* m_count;
};
