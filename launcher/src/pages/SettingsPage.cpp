#include "SettingsPage.h"

#include "app/Services.h"
#include "settings/Sections.h"
#include "settings/SettingsKit.h"
#include "widgets/Icon.h"
#include "widgets/Motion.h"
#include "widgets/NavItem.h"
#include "widgets/Text.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QHBoxLayout>
#include <QPainter>
#include <QScrollArea>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace {

// The sub-navigation column with its hairline on the right.
class SubNav : public QWidget {
public:
    SubNav()
    {
        setFixedWidth(220);
        connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(QRect(width() - 1, 0, 1, height()), Theme::color(Theme::Role::Divider));
    }
};

}

SettingsPage::SettingsPage(Services& services, QWidget* parent)
    : QWidget(parent)
    , m_stack(new QStackedWidget)
{
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);
    auto* nav = new SubNav;
    auto* nv = new QVBoxLayout(nav);
    nv->setContentsMargins(12, Metrics::S12 - 4, 13, 16);
    nv->setSpacing(2);
    auto* navTitle = new Label(QStringLiteral("Settings"), Label::Style::Title);
    navTitle->setContentsMargins(8, 0, 0, 10);
    nv->addWidget(navTitle);
    auto* group = new QButtonGroup(this);
    // the sections in Section order, then how the column groups them
    QStringList names = {QStringLiteral("Console"), QStringLiteral("Network"), QStringLiteral("Shaders"), QStringLiteral("Run profile"),
                         QStringLiteral("Overlay"), QStringLiteral("Game folders"), QStringLiteral("Input"), QStringLiteral("Graphics"),
                         QStringLiteral("Logs & crash reports"), QStringLiteral("Updates"), QStringLiteral("About"),
                         QStringLiteral("Saves")};
#ifdef Q_OS_LINUX
    names << QStringLiteral("Linux");
#endif
    for (int i = 0; i < names.size(); ++i) {
        auto* item = new NavItem(names[i], SettingsKit::sectionIcon(names[i]));
        item->setTextSize(13);
        group->addButton(item, i);
        m_nav << item;
        m_names << names[i];
        connect(item, &QAbstractButton::clicked, this, [this, i] { showSection(Section(i)); });
    }
    const QList<QPair<QString, QList<Section>>> groups = {
        {QStringLiteral("Play"), {Section::Console, Section::Graphics, Section::Input, Section::Overlay}},
#ifdef Q_OS_LINUX
        {QStringLiteral("Emulation"), {Section::Shaders, Section::RunProfile, Section::Network, Section::Linux}},
#else
        {QStringLiteral("Emulation"), {Section::Shaders, Section::RunProfile, Section::Network}},
#endif
        {QStringLiteral("Launcher"), {Section::GameFolders, Section::Saves, Section::Logs, Section::Updates, Section::About}},
    };
    for (const auto& [caption, sections] : groups) {
        auto* label = new Label(caption, Label::Style::Caption, Theme::Role::Text3);
        label->setContentsMargins(8, nv->count() > 1 ? 14 : 0, 0, 4);
        nv->addWidget(label);
        for (Section sec : sections)
            nv->addWidget(m_nav[int(sec)]);
    }
    new NavHighlight(group, nav);
    nv->addStretch(1);
    auto* footer = new Label(QStringLiteral("Changes save as you make them. Console and graphics changes apply on the next launch."),
                             Label::Style::Caption, Theme::Role::Text3);
    footer->setWordWrap(true);
    footer->setContentsMargins(10, 0, 10, 4);
    nv->addWidget(footer);
    row->addWidget(nav);

    QList<QWidget*> pages = {
        SettingsSections::console(services), SettingsSections::network(services), SettingsSections::shaders(services),
        SettingsSections::runProfile(services), SettingsSections::overlay(services), SettingsSections::gameFolders(services, [this] { emit addGamesRequested(); }),
        SettingsSections::input(services), SettingsSections::graphics(services), SettingsSections::logs(services),
        SettingsSections::updates(services), SettingsSections::about(services), SettingsSections::saves(services),
    };
#ifdef Q_OS_LINUX
    pages << SettingsSections::linuxCompat(services);
#endif
    for (QWidget* page : pages) {
        auto* scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        page->setObjectName(QStringLiteral("scrollContents"));
        scroll->setWidget(page);
        m_stack->addWidget(scroll);
    }
    row->addWidget(m_stack, 1);
    showSection(Section::Console);
}

void SettingsPage::showSection(Section section)
{
    m_nav[int(section)]->setChecked(true);
    Motion::switchTo(m_stack, m_stack->widget(int(section)));
}

QWidget* SettingsPage::sectionPage(Section section) const
{
    return static_cast<QScrollArea*>(m_stack->widget(int(section)))->widget();
}
