#pragma once

class QApplication;

// A finger on a touch screen scrolls every scroll area by swiping its content, and a flick carries on
// and slows down (QScroller's touch gesture on each area's viewport, taken when the area first shows).
// The mouse is left alone: the wheel, a drag that selects text and a press on a scroll bar work as
// before. A tap still reaches what it lands on; a swipe that starts on a button lets go of it without
// a click, and a tap that stops a flick only stops it.
namespace TouchScroll {
void install(QApplication& app);
}
