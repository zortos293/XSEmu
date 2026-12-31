#include "theme/Theme.h"
#include "widgets/SmoothScroll.h"
#include "widgets/TouchScroll.h"

#include <QApplication>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointingDevice>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScroller>
#include <QStyleOptionSlider>
#include <QTest>
#include <QVBoxLayout>

// counts the double clicks a widget gets
class CountDoubleClicks : public QObject {
public:
    CountDoubleClicks(QWidget* w, int* count)
        : m_count(count)
    {
        w->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject*, QEvent* e) override
    {
        if (e->type() == QEvent::MouseButtonDblClick)
            ++*m_count;
        return false;
    }

private:
    int* m_count;
};

// Scroll bars from the theme's style sheet, and touch scrolling (TouchScroll) on a scroll area the way
// the pages build theirs: a tall column of rows with a button in it.
class TstScrolling : public QObject {
    Q_OBJECT

private:
    QPointingDevice* m_touch = nullptr;

    struct Page {
        QScrollArea* area = nullptr;
        QPushButton* button = nullptr;
        QLabel* text = nullptr;
        QPushButton* wall = nullptr; // a button under most of the content, where swipes and taps land
        int clicks = 0;
        int wallClicks = 0;
    };

    static QScrollBar* bar(const Page& p) { return p.area->verticalScrollBar(); }

    // a 400 px tall view onto 3000 px of rows: a button 100 px down, inside the first view, some text,
    // then the wall from 280 px down
    void build(Page& p)
    {
        p.area = new QScrollArea;
        p.area->setAttribute(Qt::WA_DeleteOnClose);
        p.area->setWidgetResizable(true);
        p.area->setFrameShape(QFrame::NoFrame);
        auto* inner = new QWidget;
        auto* v = new QVBoxLayout(inner);
        v->setContentsMargins(20, 100, 20, 0);
        p.button = new QPushButton(QStringLiteral("Install"));
        p.button->setFixedSize(200, 60);
        v->addWidget(p.button);
        v->addSpacing(40);
        p.text = new QLabel(QStringLiteral("Selectable text that a mouse drag selects, line after line of it"));
        p.text->setTextInteractionFlags(Qt::TextSelectableByMouse);
        p.text->setWordWrap(true);
        p.text->setFixedSize(300, 60);
        v->addWidget(p.text);
        p.wall = new QPushButton(QStringLiteral("Wall"));
        p.wall->setFixedHeight(2400);
        v->addWidget(p.wall);
        v->addSpacing(400);
        p.area->setWidget(inner);
        p.area->resize(500, 400);
        p.area->show();
        QVERIFY(QTest::qWaitForWindowExposed(p.area));
        connect(p.button, &QPushButton::clicked, p.area, [&p] { ++p.clicks; });
        connect(p.wall, &QPushButton::clicked, p.area, [&p] { ++p.wallClicks; });
        QCOMPARE(bar(p)->value(), 0);
    }

    // one finger from `from` to `to` in small steps, about a frame apart, then lifted
    void swipe(QWidget* window, QPoint from, QPoint to, int steps = 12)
    {
        QTest::touchEvent(window, m_touch).press(0, from, window);
        QTest::qWait(16);
        for (int i = 1; i <= steps; ++i) {
            QTest::touchEvent(window, m_touch).move(0, from + (to - from) * i / steps, window);
            QTest::qWait(16);
        }
        QTest::touchEvent(window, m_touch).release(0, to, window);
    }

    void tap(QWidget* window, QPoint at)
    {
        QTest::touchEvent(window, m_touch).press(0, at, window);
        QTest::qWait(40);
        QTest::touchEvent(window, m_touch).release(0, at, window);
    }

    QPoint buttonCentre(const Page& p) { return p.button->mapTo(p.area, p.button->rect().center()); }

private slots:
    void initTestCase()
    {
        m_touch = QTest::createTouchDevice(QInputDevice::DeviceType::TouchScreen);
        Theme::instance().install(*qApp);
        SmoothScroll::install(*qApp);
        TouchScroll::install(*qApp);
    }

    void cleanup()
    {
        for (QWidget* w : QApplication::topLevelWidgets())
            w->close();
        // the next test's first tap is not a double tap on the last test's last one
        QTest::qWait(QApplication::doubleClickInterval() + 50);
    }

    // The bars are wide enough for a finger in both palettes, the handle takes a press across the bar's
    // whole width, and on a very long page it stays long enough to find.
    void barIsWideWithALongHandle_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("light") << int(Theme::Mode::Light);
        QTest::newRow("dark") << int(Theme::Mode::Dark);
    }
    void barIsWideWithALongHandle()
    {
        QFETCH(int, mode);
        Theme::instance().setMode(Theme::Mode(mode));
        Page p;
        build(p);
        QScrollBar* b = bar(p);
        QVERIFY(b->isVisible());
        QCOMPARE(b->width(), Metrics::ScrollBar);
        QVERIFY(b->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, b) >= Metrics::ScrollBar);

        p.area->widget()->setMinimumHeight(400 * 200);
        QTRY_VERIFY(b->maximum() > 400 * 150);
        QStyleOptionSlider opt;
        opt.initFrom(b);
        opt.orientation = Qt::Vertical;
        opt.minimum = b->minimum();
        opt.maximum = b->maximum();
        opt.sliderPosition = b->value();
        opt.sliderValue = b->value();
        opt.singleStep = b->singleStep();
        opt.pageStep = b->pageStep();
        opt.subControls = QStyle::SC_All;
        const QRect handle = b->style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, b);
        // the handle's length is its shortest, plus the inset it is drawn with
        QVERIFY2(handle.height() >= Metrics::ScrollBarHandleMin && handle.height() <= Metrics::ScrollBarHandleMin + Metrics::ScrollBar / 2,
                 qPrintable(QString::number(handle.height())));
        QCOMPARE(handle.width(), Metrics::ScrollBar);
        // a press on the handle's outer edge, outside where it is drawn, still takes the handle
        QCOMPARE(b->style()->hitTestComplexControl(QStyle::CC_ScrollBar, &opt, QPoint(1, handle.center().y()), b),
                 QStyle::SC_ScrollBarSlider);
        Theme::instance().setMode(Theme::Mode::Dark);
    }

    // Every scroll area takes the touch gesture when it first shows, a text box included.
    void everyScrollAreaTakesTouch()
    {
        Page p;
        build(p);
        QVERIFY(QScroller::hasScroller(p.area->viewport()));
        QVERIFY(QScroller::grabbedGesture(p.area->viewport()) != Qt::GestureType(0));
        QVERIFY(p.area->viewport()->testAttribute(Qt::WA_AcceptTouchEvents));

        auto* text = new QPlainTextEdit;
        text->setAttribute(Qt::WA_DeleteOnClose);
        text->show();
        QVERIFY(QTest::qWaitForWindowExposed(text));
        QVERIFY(QScroller::grabbedGesture(text->viewport()) != Qt::GestureType(0));
    }

    void swipeScrollsTheContent()
    {
        Page p;
        build(p);
        swipe(p.area, QPoint(400, 350), QPoint(400, 50));
        QTRY_VERIFY(bar(p)->value() >= 200);
        QCOMPARE(p.wallClicks, 0);
        // the finger pulled down again brings it back
        QTRY_COMPARE(QScroller::scroller(p.area->viewport())->state(), QScroller::Inactive);
        const int was = bar(p)->value();
        swipe(p.area, QPoint(400, 50), QPoint(400, 350));
        QTRY_VERIFY(bar(p)->value() < was);
        QCOMPARE(p.wallClicks, 0);
    }

    void tapClicksAButton()
    {
        Page p;
        build(p);
        tap(p.area, buttonCentre(p));
        QTRY_COMPARE(p.clicks, 1);
        QCOMPARE(bar(p)->value(), 0);
        QVERIFY(!p.button->isDown());
    }

    // A swipe that starts on a button scrolls; the button lets go without a click.
    void swipeFromAButtonDoesNotClick()
    {
        Page p;
        build(p);
        // off the centre, where the last test tapped: a press there would be read as a double click
        const QPoint at = buttonCentre(p) - QPoint(60, 0);
        swipe(p.area, at, at - QPoint(0, 90), 9);
        QTRY_VERIFY(bar(p)->value() >= 60);
        QTest::qWait(300);
        QCOMPARE(p.clicks, 0);
        QVERIFY(!p.button->isDown());
        // and the next tap on it is a click again
        QTRY_COMPARE(QScroller::scroller(p.area->viewport())->state(), QScroller::Inactive);
        bar(p)->setValue(0);
        tap(p.area, buttonCentre(p));
        QTRY_COMPARE(p.clicks, 1);
    }

    // A swipe right after a tap on the same spot starts as a double click; the button it lands on still
    // lets go without a click, and is not left pressed.
    void tapThenSwipeFromTheSameSpot()
    {
        Page p;
        build(p);
        const QPoint at = buttonCentre(p) + QPoint(40, 0);
        tap(p.area, at);
        QTRY_COMPARE(p.clicks, 1);
        swipe(p.area, at, at - QPoint(0, 90), 9);
        QTRY_VERIFY(bar(p)->value() >= 60);
        QTest::qWait(300);
        QCOMPARE(p.clicks, 1);
        QVERIFY(!p.button->isDown());
        // and nothing of that touch is left over: the next tap is a click
        QTRY_COMPARE(QScroller::scroller(p.area->viewport())->state(), QScroller::Inactive);
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        tap(p.area, QPoint(400, 300));
        QTRY_COMPARE(p.wallClicks, 1);
    }

    // Two quick taps are what a mouse's double click is: two clicks with the double click between
    // them, inside a scroll area as outside one.
    void doubleTapIsADoubleClick()
    {
        Page p;
        build(p);
        int twice = 0;
        CountDoubleClicks counter(p.wall, &twice);
        tap(p.area, QPoint(400, 300));
        tap(p.area, QPoint(400, 300));
        QTRY_COMPARE(p.wallClicks, 2);
        QCOMPARE(twice, 1);
        QVERIFY(!p.wall->isDown());
        QCOMPARE(bar(p)->value(), 0);

        auto* plain = new QPushButton(QStringLiteral("Outside"));
        plain->setAttribute(Qt::WA_DeleteOnClose);
        plain->resize(200, 60);
        plain->move(600, 0);
        plain->show();
        QVERIFY(QTest::qWaitForWindowExposed(plain));
        int plainClicks = 0;
        int plainTwice = 0;
        connect(plain, &QPushButton::clicked, plain, [&plainClicks] { ++plainClicks; });
        CountDoubleClicks plainCounter(plain, &plainTwice);
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        tap(plain, QPoint(100, 30));
        tap(plain, QPoint(100, 30));
        QTRY_COMPARE(plainClicks, 2);
        QCOMPARE(plainTwice, 1);
    }

    // A fast flick carries on after the finger lifts; a tap then stops it and clicks nothing.
    void tapStopsAFlick()
    {
        Page p;
        build(p);
        swipe(p.area, QPoint(400, 380), QPoint(400, 80), 5);
        QTRY_COMPARE(QScroller::scroller(p.area->viewport())->state(), QScroller::Scrolling);
        tap(p.area, QPoint(400, 200));
        QTRY_COMPARE(QScroller::scroller(p.area->viewport())->state(), QScroller::Inactive);
        const int stopped = bar(p)->value();
        QVERIFY(p.wall->geometry().contains(p.area->widget()->mapFrom(p.area, QPoint(400, 200))));
        QTest::qWait(200);
        QCOMPARE(bar(p)->value(), stopped);
        QCOMPARE(p.wallClicks, 0);
        // once it is still, a tap is a click again
        tap(p.area, QPoint(300, 200));
        QTRY_COMPARE(p.wallClicks, 1);
    }

    // The mouse is untouched: a drag over text selects it and does not scroll, a click clicks, and the
    // wheel scrolls.
    void mouseWorksAsBefore()
    {
        Page p;
        build(p);
        QLabel* text = p.text;
        QTest::mousePress(text, Qt::LeftButton, {}, QPoint(2, 10));
        for (int x = 20; x <= 280; x += 20)
            QTest::mouseMove(text, QPoint(x, 10 + x / 6), 10);
        QTest::mouseRelease(text, Qt::LeftButton, {}, QPoint(280, 50));
        QTest::qWait(200);
        QVERIFY(text->hasSelectedText());
        QCOMPARE(bar(p)->value(), 0);

        QTest::mouseClick(p.button, Qt::LeftButton);
        QCOMPARE(p.clicks, 1);

        const QPoint at(400, 200);
        QWheelEvent wheel(at, p.area->viewport()->mapToGlobal(at), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(p.area->viewport(), &wheel);
        QTRY_VERIFY(bar(p)->value() > 0);
    }
};

QTEST_MAIN(TstScrolling)
#include "tst_scrolling.moc"
