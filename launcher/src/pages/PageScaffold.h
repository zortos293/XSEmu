#pragma once

#include "theme/Theme.h"

#include <QString>

class PageHeader;
class QScrollArea;
class QVBoxLayout;
class QWidget;

// Every main page: one scroll area and in it a centred column (840 px at most, 48 px from the top)
// that starts with the page's title and lede. Callers add their sections to content and a stretch
// at the end; sections sit 24 px apart.
struct PageScaffold {
    PageHeader* header;
    QVBoxLayout* content;
    QScrollArea* scroll;
};

PageScaffold makePageScaffold(QWidget* page, const QString& title, int maxWidth = Metrics::PageColumn);

// "Recent runs"-style section label with an optional trailing widget on the right.
QWidget* makeSectionLabel(const QString& text, QWidget* trailing = nullptr);
