#pragma once

#include "theme/Theme.h"

#include <QPair>
#include <QWidget>

class Badge;
class Button;
class GameHero;
class IconView;
class Label;
class PixelBar;
class Shell;
class Spinner;
class QHBoxLayout;

// The warm-up block (Shader warm-up): a shell whose strip carries the state's glyph, the title and a
// state chip; inside, the game (cover, name, a line and an optional widget such as the runner
// picker) with the actions on the right over a dither of its art, then the label, count and percent
// over the pixel bar, then the stats; the note sits in the shell's footer. Running, paused, failed
// and finished all use it; the state picks the glyph, the chip and the bar colour.
//   block->setState(ProgressBlock::State::Running);
//   block->setGame(QStringLiteral("Signal Garden"), cover);
//   block->setColumns({{"Speed", "243 keys/s"}, ...});
class ProgressBlock : public QWidget {
    Q_OBJECT
public:
    enum class State { Idle, Running, Paused, Failed, Finished, Cancelled, Warning };
    using Column = QPair<QString, QString>;

    explicit ProgressBlock(QWidget* parent = nullptr);

    void setState(State state);
    void setTitle(const QString& title);
    void setSubtitle(const QString& subtitle);
    void setGame(const QString& name, const QPixmap& cover = {}, const QPixmap& art = {}); // empty name: the subtitle leads
    void setHeroWidget(QWidget* w);                              // under the name ("Runs with ...")
    void setProgressLabel(const QString& text);                  // over the bar, left
    void setCount(const QString& text);                          // over the bar, before the percent
    void setFraction(double fraction); // 0..1, or < 0 to hide the bar and percent
    void setPercentText(const QString& text); // overrides the computed percent
    void setColumns(const QList<Column>& columns, const QList<double>& stretch = {});
    void setActionText(const QString& text); // empty hides the action
    void setNote(const QString& text);       // the footer; empty hides it
    void setColumnTone(int index, Theme::Role role); // after setColumns: the value's colour
    Button* actionButton() const { return m_action; }
    void addHeaderWidget(QWidget* w); // the hero's actions, right-aligned
    void addNoteWidget(QWidget* w);   // at the right end of the footer ("Show log"); shown with the note
    State state() const { return m_state; }

signals:
    void actionClicked();

private:
    void syncSections();

    State m_state = State::Running;
    double m_fraction = 0;
    Shell* m_shell;
    Spinner* m_spinner;
    Badge* m_chip;
    GameHero* m_hero;
    Button* m_action;
    QWidget* m_progress;
    Label* m_progressLabel;
    Label* m_count;
    Label* m_percent;
    PixelBar* m_bar;
    QWidget* m_stats;
    QHBoxLayout* m_columns;
    QList<Label*> m_columnValues;
};
