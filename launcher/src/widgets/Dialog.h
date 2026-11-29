#pragma once

#include <QWidget>

class Button;
class Card;
class QHBoxLayout;
class QScrollArea;
class QVBoxLayout;
class Tween;

// A modal card over a scrim that covers the whole window (Error states: "Minecraft can't start").
// The dialog deletes itself when it closes. It opens with the scrim fading in and the card rising
// into place; it closes at once and a snapshot of it fades out above the window.
//   auto* d = new Dialog(window());
//   d->setIcon(QStringLiteral("folder"), Theme::Tone::Danger);
//   d->body()->addWidget(...);
//   d->addButton(retry);  // right-aligned; addButton(b, true) puts it on the left
//   d->open();
class Dialog : public QWidget {
    Q_OBJECT
public:
    explicit Dialog(QWidget* window, int width = 500);
    void setIcon(const QString& icon, int tone); // Theme::Tone as int keeps Theme.h out of here
    void setTitle(const QString& title);
    void setHeaderSpacing(int iconToTitle, int titleToBody);
    QVBoxLayout* body() const { return m_body; }
    void addButton(Button* button, bool left = false);
    void open();

signals:
    void closed();

public slots:
    void dismiss();

protected:
    void paintEvent(QPaintEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    void place();

    int m_width;
    Card* m_card;
    QVBoxLayout* m_header;
    QScrollArea* m_scroll;
    QVBoxLayout* m_body;
    QHBoxLayout* m_buttons;
    QWidget* m_iconTile = nullptr;
    QWidget* m_titleLabel = nullptr;
    int m_leftButtons = 0;
    Tween* m_enter;
};
