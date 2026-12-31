#include "TouchScroll.h"

#include <QAbstractScrollArea>
#include <QApplication>
#include <QHash>
#include <QMouseEvent>
#include <QPointer>
#include <QScroller>
#include <QWindow>

namespace {

bool fromTouch(const QMouseEvent* me)
{
    return me->source() != Qt::MouseEventNotSynthesized;
}

class Filter : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (m_sending)
            return false;
        if (!o->isWidgetType())
            return windowEvent(o, e);
        switch (e->type()) {
        case QEvent::Show:
            if (auto* area = qobject_cast<QAbstractScrollArea*>(o))
                take(area->viewport());
            return false;
        case QEvent::MouseButtonPress:
            if (!fromTouch(static_cast<QMouseEvent*>(e)))
                return false;
            // the press a touch makes reaches the widget under the finger first, then its parents
            if (!m_pressed && !m_swallow)
                m_pressed = qobject_cast<QWidget*>(o);
            if (m_stopFlick) {
                m_stopFlick = false;
                m_swallow = true;
                m_pressed = nullptr;
            }
            return m_swallow;
        case QEvent::MouseMove:
            return m_swallow && fromTouch(static_cast<QMouseEvent*>(e));
        case QEvent::MouseButtonRelease: {
            if (!fromTouch(static_cast<QMouseEvent*>(e)))
                return false;
            const bool swallow = m_swallow;
            m_pressed = nullptr;
            m_swallow = false;
            return swallow;
        }
        default:
            return false;
        }
    }

private:
    // A quick second tap is a double click to Qt: the window gives its widget no press, only the
    // double click after it, and inside a scroll area the touch gesture swallows that while the finger
    // is down. So there the second tap is held back at the window, and once the finger lifts without
    // swiping the widget gets the double click and release a mouse would have given it. Mouse events
    // are otherwise held back from widgets only, so the window keeps Qt's double-click tracking whole.
    bool windowEvent(QObject* window, QEvent* e)
    {
        switch (e->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease:
            break;
        default:
            return false;
        }
        auto* me = static_cast<QMouseEvent*>(e);
        if (!fromTouch(me))
            return false;
        if (e->type() == QEvent::MouseButtonPress) {
            m_held = nullptr;
            if (me->flags().testFlag(Qt::MouseEventCreatedDoubleClick) && !m_stopFlick)
                m_held = inScrollArea(widgetAt(window, me->position().toPoint()));
            return m_held != nullptr;
        }
        if (!m_held)
            return false;
        if (e->type() != QEvent::MouseButtonRelease)
            return true;
        QPointer<QWidget> target = m_held;
        m_held = nullptr;
        // a swipe: no widget saw this touch, so none needs its release
        if (m_swallow || !target) {
            m_swallow = false;
            return true;
        }
        const QPointF at = target->mapFromGlobal(me->globalPosition());
        QMouseEvent twice(QEvent::MouseButtonDblClick, at, me->scenePosition(), me->globalPosition(), me->button(), me->button(),
                          me->modifiers(), me->source(), me->pointingDevice());
        QMouseEvent release(QEvent::MouseButtonRelease, at, me->scenePosition(), me->globalPosition(), me->button(), me->buttons(),
                            me->modifiers(), me->source(), me->pointingDevice());
        m_sending = true;
        QCoreApplication::sendEvent(target, &twice);
        if (target)
            QCoreApplication::sendEvent(target, &release);
        m_sending = false;
        return true;
    }

    static QWidget* widgetAt(QObject* window, QPoint at)
    {
        for (QWidget* top : QApplication::topLevelWidgets()) {
            if (top->windowHandle() == window) {
                QWidget* w = top->childAt(at);
                return w ? w : top;
            }
        }
        return nullptr;
    }

    // the widget when it sits in a scroll area's viewport, else null
    static QWidget* inScrollArea(QWidget* widget)
    {
        for (QWidget* w = widget; w; w = w->parentWidget()) {
            if (QScroller::hasScroller(w))
                return widget;
        }
        return nullptr;
    }

    void take(QWidget* viewport)
    {
        if (!viewport || QScroller::hasScroller(viewport))
            return;
        QScroller::grabGesture(viewport, QScroller::TouchGesture);
        QScroller* scroller = QScroller::scroller(viewport);
        connect(scroller, &QScroller::stateChanged, this, [this, scroller, viewport](QScroller::State state) {
            const QScroller::State was = m_last.value(scroller, QScroller::Inactive);
            m_last.insert(scroller, state);
            if (state == QScroller::Pressed && was == QScroller::Scrolling)
                m_stopFlick = true;
            else if (state == QScroller::Dragging && was == QScroller::Pressed)
                letGo(viewport);
            else if (state == QScroller::Inactive)
                m_stopFlick = false;
        });
        connect(scroller, &QObject::destroyed, this, [this, scroller] { m_last.remove(scroller); });
    }

    // The finger's press already went to the widget under it; once the content follows the finger,
    // that widget gets a release far outside itself (no click, no selection left running) and the
    // rest of the touch's mouse events stop here.
    void letGo(QWidget* viewport)
    {
        QWidget* pressed = m_pressed;
        m_pressed = nullptr;
        m_swallow = true;
        if (!pressed || !viewport->isAncestorOf(pressed))
            return;
        const QPointF away(-QWIDGETSIZE_MAX, -QWIDGETSIZE_MAX);
        QMouseEvent release(QEvent::MouseButtonRelease, away, away, away, Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier, Qt::MouseEventSynthesizedByQt);
        m_sending = true;
        QCoreApplication::sendEvent(pressed, &release);
        m_sending = false;
    }

    QHash<QScroller*, QScroller::State> m_last;
    QPointer<QWidget> m_pressed;
    bool m_swallow = false;
    bool m_stopFlick = false;
    bool m_sending = false;
    QPointer<QWidget> m_held; // a double click's press, held back until the finger lifts
};

}

namespace TouchScroll {

void install(QApplication& app)
{
    app.installEventFilter(new Filter(&app));
}

}
