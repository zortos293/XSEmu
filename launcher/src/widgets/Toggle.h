#pragma once

#include <QAbstractButton>

class Tween;

// 36×20 switch (Components: Controls). Checkable; toggled(bool) is the change signal. The knob
// glides across and the track blends to the accent; pressing stretches the knob toward where it goes.
class Toggle : public QAbstractButton {
    Q_OBJECT
public:
    explicit Toggle(QWidget* parent = nullptr);
    QSize sizeHint() const override { return {36, 20}; }

protected:
    void paintEvent(QPaintEvent*) override;
    void checkStateSet() override;
    void nextCheckState() override;
    void enterEvent(QEnterEvent*) override;
    void leaveEvent(QEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;

private:
    Tween* m_pos;   // 0 off .. 1 on
    Tween* m_press; // 0 .. 1 while held
    Tween* m_hover;
    bool m_keyboardFocus = false;
};
