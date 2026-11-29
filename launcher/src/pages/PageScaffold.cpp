#include "PageScaffold.h"

#include "widgets/PageHeader.h"
#include "widgets/Text.h"

#include <QHBoxLayout>
#include <QScrollArea>
#include <QVBoxLayout>

PageScaffold makePageScaffold(QWidget* page, const QString& title, int maxWidth)
{
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* inner = new QWidget;
    inner->setObjectName(QStringLiteral("scrollContents"));
    auto* centre = new QHBoxLayout(inner);
    centre->setContentsMargins(Metrics::PagePadding, Metrics::S12, Metrics::PagePadding, 64);
    centre->setSpacing(0);
    auto* column = new QWidget;
    column->setObjectName(QStringLiteral("pageColumn"));
    column->setMaximumWidth(maxWidth);
    column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    // the column takes the width up to its maximum; past that the two stretches centre it
    centre->addStretch(1);
    centre->addWidget(column, 1000);
    centre->addStretch(1);
    auto* col = new QVBoxLayout(column);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(0);
    auto* header = new PageHeader(title);
    col->addWidget(header);
    auto* content = new QVBoxLayout;
    content->setContentsMargins(0, 0, 0, 0);
    content->setSpacing(Metrics::S6);
    col->addLayout(content, 1);
    scroll->setWidget(inner);
    v->addWidget(scroll, 1);
    return {header, content, scroll};
}

QWidget* makeSectionLabel(const QString& text, QWidget* trailing)
{
    auto* w = new QWidget;
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 8, 0, 0);
    h->addWidget(new Label(text, Label::Style::SmallMedium, Theme::Role::Text2));
    h->addStretch(1);
    if (trailing)
        h->addWidget(trailing);
    return w;
}
