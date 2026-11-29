#pragma once

#include <QEasingCurve>
#include <QObject>
#include <QPointer>
#include <QVariantAnimation>

class QStackedWidget;
class QWidget;

// The launcher's motion: one set of durations and curves, and a small eased value that widgets paint
// from. Every transition starts from wherever the last one stopped, so a hover that leaves half way
// fades back from there instead of jumping.
//   m_hover = new Tween(this);            // 0..1, repaints this widget on every step
//   enterEvent: m_hover->to(1);  leaveEvent: m_hover->to(0);
//   paintEvent: fill = Motion::mix(c.surface, c.hover, m_hover->value());
namespace Motion {
constexpr int Fast = 120;  // hover, press
constexpr int Base = 200;  // toggles, selection, progress steps
constexpr int Slow = 280;  // pages, dialogs
inline QEasingCurve out() { return QEasingCurve::OutCubic; }
inline QEasingCurve inOut() { return QEasingCurve::InOutCubic; }

// The operating system asks for less motion (Windows: client area animations off), or XSEMU_REDUCED_MOTION=1.
bool reduced();

QColor mix(const QColor& a, const QColor& b, qreal t);

// Show or hide w by easing its height open or shut, so what sits below it slides instead of jumping.
// Hidden widgets and a hidden window switch at once.
void reveal(QWidget* w, bool show);

// Switch a stack to next: the new page rises 8 px into place out of a veil of the background
// colour. Falls back to a plain switch while the stack is hidden.
void switchTo(QStackedWidget* stack, QWidget* next);
}

class Tween : public QObject {
    Q_OBJECT
public:
    explicit Tween(QWidget* target, int ms = Motion::Fast, QEasingCurve curve = Motion::out(), qreal initial = 0);

    qreal value() const { return m_value; }
    qreal target() const { return m_goal; }
    void to(qreal target);        // eases there (jumps while the widget is hidden)
    void set(qreal value);        // jumps there
    void setDuration(int ms) { m_anim.setDuration(ms); }
    bool running() const { return m_anim.state() == QAbstractAnimation::Running; }

signals:
    void stepped(qreal value);

private:
    QPointer<QWidget> m_widget;
    QVariantAnimation m_anim;
    qreal m_value;
    qreal m_goal;
};
