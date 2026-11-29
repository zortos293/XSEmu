#pragma once

#include <QWidget>

class Label;
class QHBoxLayout;
class QVBoxLayout;

// The top of a page's column: the 20 px title with the lede under it, actions on the right of the
// title, and 32 px of air before the page's first section.
//   auto* h = new PageHeader(QStringLiteral("Library"));
//   h->setSubtitle(QStringLiteral("3 games"));
//   h->addAction(searchBox);
class PageHeader : public QWidget {
    Q_OBJECT
public:
    explicit PageHeader(const QString& title, QWidget* parent = nullptr);
    void setTitle(const QString& title);
    void setSubtitle(const QString& subtitle);
    void addAction(QWidget* w);
    void addLeading(QWidget* w); // above the title (a back link)
    void setBottomSpacing(int px);

private:
    QVBoxLayout* m_outer;
    QVBoxLayout* m_leading;
    QHBoxLayout* m_row;
    Label* m_title;
    Label* m_subtitle;
};
