#pragma once

#include "core/Game.h"
#include "core/GameOverrides.h"

#include <QWidget>

class Button;
class Card;
class InfoNote;
class Label;
class ModifiedChip;
class NavItem;
class QButtonGroup;
class QScrollArea;
class QVBoxLayout;
class RunsWithSelector;
class SearchBox;
class Services;
class SettingNotice;
class SettingRow;
class ModifiedRow;

// Game settings (design A, "Categories"): every per-game setting of the game's runner on a page of
// its own, opened from Game details' Game settings card. The header has the back link to the game,
// the title and Runs with; under it a search box (Ctrl+F; it matches a setting's name and its launch
// variable or switch) and the Modified only toggle with its count. The categories view has the rail
// (each category with a row, and its count) and the chosen category's rows: name, a dot when this
// game changed it, where Default comes from, the control (a toggle for a switch, segments for up to
// three short choices, a drop-down for more, a field for a number) and Reset. Modified only lists the
// changed rows as a table with Reset all, which asks first. After Runs with changes, a note says
// which changed settings carried over and which stay saved for the other runner. The rows and what a
// choice stores are GameOverrides'.
class GameSettingsPage : public QWidget {
    Q_OBJECT
public:
    explicit GameSettingsPage(Services& services, QWidget* parent = nullptr);
    void setGame(const Game& game);
    Game game() const { return m_game; }

    RunsWithSelector* runsWith() const { return m_runsWith; }
    SearchBox* searchBox() const { return m_search; }
    void setModifiedOnly(bool on);
    bool modifiedOnly() const;
    void showCategory(SettingCategory category);
    SettingCategory category() const { return m_category; }
    // The Runs with note shown, or empty when there is none (never one, or dismissed)
    QString notice() const;
    // Reset all's question, as the Modified only view's button asks it
    void askResetAll();

signals:
    void back();
    void manageRunners();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void refresh();
    void refreshSoon();
    void rebuildRows(const QList<GameOverrides::Row>& rows, const QStringList& ids);
    void applyFilter();
    void choose(const GameOverrides::Row& row, const QVariant& value);
    void resetShown();

    Services& m_s;
    Game m_game;
    QString m_runnerId; // the runner the rows are for, to tell a Runs with change from a refresh
    QList<GameOverrides::Row> m_rows;
    QStringList m_ids; // each row's kind, key, control and category, as its widgets were made for
    QList<SettingRow*> m_rowWidgets;
    QList<ModifiedRow*> m_tableRows;
    SettingCategory m_category = SettingCategory::Graphics;
    QString m_error; // the last choice that could not be stored
    QString m_when;  // when changes apply, for the footer
    bool m_refreshQueued = false;

    QScrollArea* m_scroll;
    Button* m_back;
    RunsWithSelector* m_runsWith;
    SearchBox* m_search;
    ModifiedChip* m_modifiedOnly;
    SettingNotice* m_notice;
    QWidget* m_categoriesView;
    QWidget* m_railColumn = nullptr;
    QButtonGroup* m_rail;
    QList<NavItem*> m_railItems; // one per SettingCategory, hidden while it has no row
    Card* m_card;
    Label* m_cardTitle;
    Label* m_cardModified;
    QVBoxLayout* m_cardRows;
    Label* m_empty;
    QWidget* m_modifiedView;
    Label* m_modifiedTitle;
    Button* m_resetAll;
    Card* m_table;
    QVBoxLayout* m_tableBody;
    QWidget* m_confirm;
    Label* m_confirmTitle;
    Button* m_confirmReset;
    Label* m_modifiedEmpty;
    InfoNote* m_footer;
    QWidget* m_saved;
};
