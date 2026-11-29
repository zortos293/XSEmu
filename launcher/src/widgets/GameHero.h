#pragma once

#include <QImage>
#include <QWidget>

class CoverThumb;
class Label;
class QHBoxLayout;
class Tween;

// A game as the head of a panel (Jump back in, Now playing, the warm-up): its cover, its name in
// 17 px semibold, a line under it, an optional row under that ("Runs with ..."), actions on the right,
// and behind the actions the game's banner fading in from the text. Nothing in it is about one game:
// with only a cover the backdrop is the cover's dither, and with no art the row is plain. A new
// banner cross-fades over the last one.
class GameHero : public QWidget {
    Q_OBJECT
public:
    explicit GameHero(QSize cover = {52, 65}, QWidget* parent = nullptr);

    // An empty name hides the cover and the name, and the line leads in body text.
    void setGame(const QString& name, const QPixmap& cover, const QPixmap& art = {});
    void setLine(const QString& text);
    QHBoxLayout* extra() const { return m_extra; }
    void addAction(QWidget* w);
    Label* line() const { return m_line; }

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;

private:
    CoverThumb* m_cover;
    Label* m_name;
    Label* m_line;
    QHBoxLayout* m_extra;
    QHBoxLayout* m_actions;
    QImage m_art;
    qint64 m_artKey = 0;
    QPixmap m_banner;
    QPixmap m_backdrop;
    QPixmap m_previous;
    Tween* m_fade;
};
