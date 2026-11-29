#pragma once

#include "theme/Theme.h"

#include <QAbstractButton>
#include <QPointer>

class QButtonGroup;
class QPropertyAnimation;
class Tween;

// A 32 px navigation row (the sidebar, Settings): icon, label, and on the right a count, a percent or
// a lock. Checkable; the checked row's fill is a NavHighlight that slides between rows, and the
// checked icon switches to its filled ("-bold") form when there is one.
class NavItem : public QAbstractButton {
    Q_OBJECT
public:
    explicit NavItem(const QString& text, const QString& icon = {}, QWidget* parent = nullptr);
    void setTrailingText(const QString& text, Theme::Role role = Theme::Role::Text3);
    void setTrailingIcon(const QString& icon); // replaces the text; empty clears
    void setTextSize(int px) { m_textPx = px; update(); }
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
    void enterEvent(QEnterEvent*) override;
    void leaveEvent(QEvent*) override;
    void checkStateSet() override;
    void nextCheckState() override;

private:
    QString m_icon;
    QString m_trailing;
    QString m_trailingIcon;
    Theme::Role m_trailingRole = Theme::Role::Text3;
    int m_textPx = 14;
    Tween* m_hover;
    Tween* m_on;
};

// The raised fill under the checked button of a group. It lives behind the buttons in their parent
// and glides to the newly checked one, so the eye follows the selection.
class NavHighlight : public QWidget {
    Q_OBJECT
public:
    NavHighlight(QButtonGroup* group, QWidget* host);

protected:
    void paintEvent(QPaintEvent*) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    QRect targetFor(QAbstractButton* b) const;
    void follow(bool animate);

    QButtonGroup* m_group;
    QPointer<QAbstractButton> m_current;
    QPropertyAnimation* m_anim;
};
