#include "SmoothScroll.h"

#include "Motion.h"

#include <QAbstractScrollArea>
#include <QApplication>
#include <QPropertyAnimation>
#include <QScrollArea>
#include <QScrollBar>
#include <QWheelEvent>

namespace {

constexpr int StepPx = 110; // per notch

class Filter : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (e->type() != QEvent::Wheel || Motion::reduced())
            return false;
        auto* we = static_cast<QWheelEvent*>(e);
        if (!we->pixelDelta().isNull() || we->modifiers() != Qt::NoModifier || we->angleDelta().y() == 0)
            return false;
        auto* viewport = qobject_cast<QWidget*>(o);
        auto* area = viewport ? qobject_cast<QScrollArea*>(viewport->parentWidget()) : nullptr;
        if (!area || area->viewport() != viewport)
            return false;
        QScrollBar* bar = area->verticalScrollBar();
        if (bar->maximum() <= bar->minimum())
            return false;
        auto* anim = bar->findChild<QPropertyAnimation*>(QStringLiteral("smoothScroll"), Qt::FindDirectChildrenOnly);
        if (!anim) {
            anim = new QPropertyAnimation(bar, "value", bar);
            anim->setObjectName(QStringLiteral("smoothScroll"));
            anim->setEasingCurve(QEasingCurve::OutCubic);
            anim->setDuration(260);
        }
        const bool running = anim->state() == QAbstractAnimation::Running;
        const int from = running ? anim->endValue().toInt() : bar->value();
        const int to = qBound(bar->minimum(), from - we->angleDelta().y() * StepPx / 120, bar->maximum());
        if (to == bar->value() && !running)
            return true;
        anim->stop();
        anim->setStartValue(bar->value());
        anim->setEndValue(to);
        anim->start();
        return true;
    }
};

}

namespace SmoothScroll {

void install(QApplication& app)
{
    app.installEventFilter(new Filter(&app));
}

}
