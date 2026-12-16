#include "GameSettingsPage.h"

#include "RunsWithPicker.h"
#include "settings/SettingsKit.h"

#include "app/Services.h"
#include "core/AppSettings.h"
#include "core/EmulatorController.h"
#include "core/GraphicsPreset.h"
#include "core/LaunchConfig.h"
#include "core/Paths.h"
#include "core/Runner.h"
#include "core/RunnerManager.h"
#include "theme/Theme.h"
#include "widgets/Button.h"
#include "widgets/Card.h"
#include "widgets/Icon.h"
#include "widgets/InfoNote.h"
#include "widgets/Motion.h"
#include "widgets/NavItem.h"
#include "widgets/SearchBox.h"
#include "widgets/SegmentedControl.h"
#include "widgets/Text.h"
#include "widgets/Toggle.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QDir>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

using GameOverrides::DefaultFrom;
using GameOverrides::Kind;
using GameOverrides::Row;

namespace {

constexpr int kRowHeight = 72;
constexpr int kTableRowHeight = 80;
constexpr int kControlWidth = 160;
constexpr int kResetWidth = 84;

QString categoryTitle(SettingCategory category)
{
    switch (category) {
    case SettingCategory::Graphics: return GameSettingsPage::tr("Graphics");
    case SettingCategory::Performance: return GameSettingsPage::tr("Performance");
    case SettingCategory::Display: return GameSettingsPage::tr("Display");
    case SettingCategory::Controls: return GameSettingsPage::tr("Controls");
    case SettingCategory::Gameplay: return GameSettingsPage::tr("Gameplay");
    case SettingCategory::Console: return GameSettingsPage::tr("Console");
    case SettingCategory::Other: break;
    }
    return GameSettingsPage::tr("Other");
}

QString categoryIcon(SettingCategory category)
{
    switch (category) {
    case SettingCategory::Graphics: return QStringLiteral("monitor");
    case SettingCategory::Performance: return QStringLiteral("bolt");
    case SettingCategory::Display: return QStringLiteral("window");
    case SettingCategory::Controls: return QStringLiteral("keyboard");
    case SettingCategory::Gameplay: return QStringLiteral("gamepad");
    case SettingCategory::Console: return QStringLiteral("chip");
    case SettingCategory::Other: break;
    }
    return QStringLiteral("gear");
}

// The objectName a row's control goes by (what tests and the screenshot lever find it by)
QString controlName(const Row& row)
{
    switch (row.kind) {
    case Kind::RunnerSetting: return QStringLiteral("runnerSetting-") + row.key;
    case Kind::RunnerOption: return QStringLiteral("runnerOption-") + row.key.section(QLatin1Char('/'), 2);
    case Kind::Core: return QStringLiteral("coreSetting-") + row.key;
    case Kind::Console:
    case Kind::Launcher: break;
    }
    return QStringLiteral("override-") + row.key;
}

QString numberText(const QVariant& value, bool integer)
{
    if (!value.isValid())
        return {};
    return integer ? QString::number(value.toLongLong()) : QString::number(value.toDouble());
}

// A switch is a toggle; up to three short choices are segments; more, or longer, a drop-down
enum class ControlKind { Switch, Segments, Dropdown, Number };

ControlKind controlKind(const Row& row)
{
    if (row.isNumber)
        return ControlKind::Number;
    if (row.isSwitch())
        return ControlKind::Switch;
    const bool shortLabels = std::all_of(row.labels.begin(), row.labels.end(), [](const QString& l) { return l.size() <= 12; });
    return row.labels.size() <= 3 && shortLabels ? ControlKind::Segments : ControlKind::Dropdown;
}

// What a row's widgets are made for: a row with the same id keeps them across refreshes
QString rowId(const Row& row)
{
    return QStringLiteral("%1/%2/%3/%4").arg(int(row.kind)).arg(row.key).arg(int(controlKind(row))).arg(int(row.category));
}

// Where Default comes from, under the row's name
QString defaultLine(const Row& row)
{
    switch (row.defaultFrom) {
    case DefaultFrom::RunnersPage:
        return row.overridden() ? GameSettingsPage::tr("Runners page: %1").arg(row.defaultText) : GameSettingsPage::tr("Uses the Runners page setting");
    case DefaultFrom::Settings:
        return row.overridden() ? GameSettingsPage::tr("Settings: %1").arg(row.defaultText) : GameSettingsPage::tr("Uses the Settings page setting");
    case DefaultFrom::Core:
        return row.defaultText.isEmpty() ? GameSettingsPage::tr("Core default") : GameSettingsPage::tr("Default: %1").arg(row.defaultText);
    case DefaultFrom::Runner: break;
    }
    return row.defaultText.isEmpty() ? GameSettingsPage::tr("Runner default") : GameSettingsPage::tr("Default: %1").arg(row.defaultText);
}

QString defaultSource(const Row& row)
{
    switch (row.defaultFrom) {
    case DefaultFrom::RunnersPage: return GameSettingsPage::tr("Runners page");
    case DefaultFrom::Settings: return GameSettingsPage::tr("Settings page");
    case DefaultFrom::Core: return GameSettingsPage::tr("Core default");
    case DefaultFrom::Runner: break;
    }
    return GameSettingsPage::tr("Runner default");
}

// The accent dot beside a changed row's name
class Dot : public QWidget {
public:
    Dot()
    {
        setFixedSize(6, 6);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::color(Theme::Role::Accent));
        p.drawEllipse(rect());
    }
};

// A row's control, whichever kind its choices call for; onChoose gets the value to store (invalid:
// Default). set() shows the row as it is without calling onChoose.
class RowControl : public QWidget {
public:
    RowControl(const Row& row, const QString& name, std::function<void(const QVariant&)> onChoose)
        : m_kind(controlKind(row))
        , m_onChoose(std::move(onChoose))
    {
        auto* h = new QHBoxLayout(this);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(9);
        switch (m_kind) {
        case ControlKind::Switch: {
            m_state = new Label({}, Label::Style::SmallMedium, Theme::Role::Text2);
            m_toggle = new Toggle;
            m_toggle->setObjectName(name);
            h->addStretch(1);
            h->addWidget(m_state);
            h->addWidget(m_toggle);
            QObject::connect(m_toggle, &Toggle::toggled, this, [this](bool on) { m_onChoose(on); });
            break;
        }
        case ControlKind::Segments:
            m_segments = new SegmentedControl(row.labels);
            m_segments->setObjectName(name);
            h->addStretch(1);
            h->addWidget(m_segments);
            QObject::connect(m_segments, &SegmentedControl::currentChanged, this, [this](int i) {
                if (i >= 0 && i < m_row.values.size())
                    m_onChoose(m_row.values[i]);
            });
            break;
        case ControlKind::Dropdown:
            m_dropdown = new SettingsKit::Dropdown;
            m_dropdown->setObjectName(name);
            m_dropdown->setFixedSize(kControlWidth, 34);
            m_dropdown->setCursor(Qt::PointingHandCursor);
            h->addWidget(m_dropdown);
            QObject::connect(m_dropdown, &QComboBox::currentIndexChanged, this, [this](int i) {
                if (i >= 0 && i < m_row.values.size())
                    m_onChoose(m_row.values[i]);
            });
            break;
        case ControlKind::Number:
            m_field = new QLineEdit;
            m_field->setObjectName(name);
            m_field->setProperty("framed", true);
            m_field->setFixedWidth(kControlWidth);
            h->addWidget(m_field);
            QObject::connect(m_field, &QLineEdit::editingFinished, this, [this] {
                const QString text = m_field->text().trimmed();
                bool ok = true;
                const double n = QLocale::c().toDouble(text, &ok);
                if (text.isEmpty())
                    m_onChoose({});
                else if (ok)
                    m_onChoose(n);
                else
                    m_field->setText(numberText(m_row.number, m_row.integer));
            });
            break;
        }
    }

    // pinned: the only choice the runner allows (the console of a runner that has one), else -1
    void set(const Row& row, int pinned = -1)
    {
        m_row = row;
        setToolTip(row.help);
        switch (m_kind) {
        case ControlKind::Switch: {
            const QSignalBlocker quiet(m_toggle);
            m_toggle->setChecked(row.switchOn());
            m_state->setText(row.switchOn() ? GameSettingsPage::tr("On") : GameSettingsPage::tr("Off"));
            m_state->setRole(row.overridden() && row.switchOn() ? Theme::Role::AccentText : Theme::Role::Text2);
            break;
        }
        case ControlKind::Segments: {
            const QSignalBlocker quiet(m_segments);
            if (m_segments->items() != row.labels)
                m_segments->setItems(row.labels);
            m_segments->setCurrentIndex(pinned > 0 ? pinned : row.current);
            for (int v = 0; v < row.values.size(); ++v)
                m_segments->setItemEnabled(v, pinned < 0 || v == pinned);
            break;
        }
        case ControlKind::Dropdown: {
            const QSignalBlocker quiet(m_dropdown);
            QStringList shown;
            for (int i = 0; i < m_dropdown->count(); ++i)
                shown << m_dropdown->itemText(i);
            if (shown != row.labels) {
                m_dropdown->clear();
                m_dropdown->addItems(row.labels);
            }
            m_dropdown->setCurrentIndex(row.current);
            m_dropdown->update();
            break;
        }
        case ControlKind::Number:
            m_field->setPlaceholderText(row.numberDefault);
            if (!m_field->hasFocus())
                m_field->setText(numberText(row.number, row.integer));
            break;
        }
        setEnabled(row.enabled);
    }

private:
    ControlKind m_kind;
    std::function<void(const QVariant&)> m_onChoose;
    Row m_row;
    Label* m_state = nullptr;
    Toggle* m_toggle = nullptr;
    SegmentedControl* m_segments = nullptr;
    QComboBox* m_dropdown = nullptr;
    QLineEdit* m_field = nullptr;
};

// The Modified only table's columns: the setting and its default share what the value and Reset leave,
// so the table fits the narrowest window; the header and every row size them alike.
enum class TableColumn { Setting, Default, Value, Reset };
constexpr int kSettingStretch = 3;
constexpr int kDefaultStretch = 2;

QWidget* tableColumn(TableColumn column)
{
    auto* w = new QWidget;
    switch (column) {
    case TableColumn::Setting:
    case TableColumn::Default:
        w->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        w->setMinimumWidth(80);
        if (column == TableColumn::Default)
            w->setMaximumWidth(249);
        break;
    case TableColumn::Value: w->setFixedWidth(kControlWidth + 20); break;
    case TableColumn::Reset: w->setFixedWidth(80); break;
    }
    return w;
}

Button* resetButton()
{
    return new Button(GameSettingsPage::tr("Reset"), Button::Variant::Link, Button::Size::Tiny, QStringLiteral("refresh"));
}

// A row with a hairline under it unless it is the last one shown
class DividedRow : public QWidget {
public:
    void setLast(bool last)
    {
        m_last = last;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (m_last)
            return;
        QPainter p(this);
        p.fillRect(QRect(0, height() - 1, width(), 1), Theme::color(Theme::Role::Divider));
    }

private:
    bool m_last = false;
};

}

// One row of the categories view: its name and the dot while changed, where Default comes from, the
// control and Reset.
class SettingRow : public DividedRow {
public:
    SettingRow(const Row& row, std::function<void(const QVariant&)> onChoose)
        : m_category(row.category)
        , m_name(new Label(row.label, Label::Style::Title))
        , m_dot(new Dot)
        , m_default(new Label({}, Label::Style::Small, Theme::Role::Text3))
        , m_control(new RowControl(row, controlName(row), onChoose))
        , m_reset(resetButton())
    {
        setObjectName(QStringLiteral("settingRow-") + row.key);
        m_name->setObjectName(QStringLiteral("settingName"));
        setMinimumHeight(kRowHeight);
        auto* h = new QHBoxLayout(this);
        h->setContentsMargins(0, 10, 0, 10);
        h->setSpacing(16);
        auto* text = new QVBoxLayout;
        text->setSpacing(3);
        auto* title = new QHBoxLayout;
        title->setSpacing(8);
        title->addWidget(m_name);
        title->addWidget(m_dot);
        title->addStretch(1);
        text->addLayout(title);
        m_name->setWordWrap(true);
        m_default->setWordWrap(true);
        text->addWidget(m_default);
        h->addLayout(text, 1);
        h->addWidget(m_control, 0, Qt::AlignVCenter);
        auto* resetBox = new QWidget;
        resetBox->setFixedWidth(kResetWidth - 16);
        auto* rh = new QHBoxLayout(resetBox);
        rh->setContentsMargins(0, 0, 0, 0);
        rh->addStretch(1);
        rh->addWidget(m_reset);
        h->addWidget(resetBox);
        m_reset->setObjectName(QStringLiteral("reset-") + controlName(row));
        QObject::connect(m_reset, &Button::clicked, this, [onChoose] { onChoose({}); });
    }

    SettingCategory category() const { return m_category; }
    Label* nameLabel() const { return m_name; }

    void set(const Row& row, const QString& note, int pinned)
    {
        m_category = row.category;
        m_name->setText(row.label);
        m_name->setToolTip(row.help);
        m_dot->setVisible(row.overridden());
        m_default->setText(note.isEmpty() ? defaultLine(row) : note);
        m_control->set(row, pinned);
        m_reset->setVisible(row.overridden() && row.enabled);
    }

private:
    SettingCategory m_category;
    Label* m_name;
    Dot* m_dot;
    Label* m_default;
    RowControl* m_control;
    Button* m_reset;
};

// One row of the Modified only table: the setting and its launch variable, the default and where it
// comes from, this game's value and Reset.
class ModifiedRow : public DividedRow {
public:
    ModifiedRow(const Row& row, std::function<void(const QVariant&)> onChoose)
        : m_name(new Label(row.label, Label::Style::Title))
        , m_launch(new ElidedLabel({}, Label::Style::Mono, Theme::Role::Text3, Qt::ElideRight))
        , m_default(new Label({}, Label::Style::Small))
        , m_source(new Label({}, Label::Style::Caption, Theme::Role::Text3))
        , m_control(new RowControl(row, QStringLiteral("modified-") + controlName(row), onChoose))
        , m_reset(resetButton())
    {
        setMinimumHeight(kTableRowHeight);
        auto* h = new QHBoxLayout(this);
        h->setContentsMargins(0, 10, 0, 10);
        h->setSpacing(0);
        auto* setting = tableColumn(TableColumn::Setting);
        auto* sv = new QVBoxLayout(setting);
        sv->setContentsMargins(0, 0, 12, 0);
        sv->setSpacing(4);
        m_name->setWordWrap(true);
        sv->addWidget(m_name);
        sv->addWidget(m_launch);
        h->addWidget(setting, kSettingStretch);
        auto* def = tableColumn(TableColumn::Default);
        auto* dv = new QVBoxLayout(def);
        dv->setContentsMargins(0, 0, 12, 0);
        dv->setSpacing(4);
        m_default->setWordWrap(true);
        dv->addWidget(m_default);
        m_source->setWordWrap(true);
        dv->addWidget(m_source);
        h->addWidget(def, kDefaultStretch);
        auto* value = tableColumn(TableColumn::Value);
        auto* vh = new QHBoxLayout(value);
        vh->setContentsMargins(0, 0, 0, 0);
        vh->addWidget(m_control);
        vh->addStretch(1);
        h->addWidget(value);
        auto* resetBox = tableColumn(TableColumn::Reset);
        auto* rh = new QHBoxLayout(resetBox);
        rh->setContentsMargins(0, 0, 0, 0);
        rh->addStretch(1);
        rh->addWidget(m_reset);
        h->addWidget(resetBox);
        m_reset->setObjectName(QStringLiteral("reset-modified-") + controlName(row));
        QObject::connect(m_reset, &Button::clicked, this, [onChoose] { onChoose({}); });
    }

    void set(const Row& row, int pinned)
    {
        m_name->setText(row.label);
        m_name->setToolTip(row.help);
        m_launch->setFullText(row.launch);
        m_launch->setVisible(!row.launch.isEmpty());
        m_default->setText(row.defaultText.isEmpty() ? GameSettingsPage::tr("The runner's own") : row.defaultText);
        m_source->setText(defaultSource(row));
        m_control->set(row, pinned);
        m_reset->setVisible(row.enabled);
    }

private:
    Label* m_name;
    ElidedLabel* m_launch;
    Label* m_default;
    Label* m_source;
    RowControl* m_control;
    Button* m_reset;
};

// "Modified only" beside the search: a check box, the words and the count of changed settings
class ModifiedChip : public QAbstractButton {
public:
    ModifiedChip()
    {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setObjectName(QStringLiteral("modifiedOnly"));
        setText(GameSettingsPage::tr("Modified only"));
        setFixedSize(qMax(196, 39 + QFontMetrics(Theme::font(14, 500)).horizontalAdvance(text()) + 52), 40);
    }
    void setCount(int count)
    {
        m_count = count;
        setAccessibleName(QStringLiteral("%1, %2").arg(text()).arg(count));
        update();
    }
    int count() const { return m_count; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Palette& c = Theme::instance().palette();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool on = isChecked();
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(on ? Theme::withAlpha(c.accent, 0.55) : underMouse() ? Motion::mix(c.borderStrong, c.text3, 0.35) : c.borderStrong, 1));
        p.setBrush(on ? c.accentSoft : c.surface);
        p.drawRoundedRect(r, Metrics::RadiusLg, Metrics::RadiusLg);
        const QRectF box(14.5, (height() - 16) / 2.0 + 0.5, 15, 15);
        p.setPen(QPen(on ? c.accent : c.text3, 1));
        p.setBrush(on ? c.accent : c.bg);
        p.drawRoundedRect(box, Metrics::RadiusSm, Metrics::RadiusSm);
        if (on)
            Icon::paint(p, box, QStringLiteral("check"), c.onAccent, 12);
        p.setFont(Theme::font(14, 500));
        p.setPen(on ? c.accentText : c.text);
        p.drawText(QRect(39, 0, width() - 39, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
        const QString n = QString::number(m_count);
        p.setFont(Theme::font(12, 600));
        const int w = qMax(22, p.fontMetrics().horizontalAdvance(n) + 14);
        const QRectF pill(width() - 14 - w, (height() - 20) / 2.0, w, 20);
        p.setPen(Qt::NoPen);
        p.setBrush(on ? Theme::withAlpha(c.accent, 0.35) : c.raised);
        p.drawRoundedRect(pill, 5, 5);
        p.setPen(on ? c.text : c.text2);
        p.drawText(pill, Qt::AlignCenter, n);
    }
    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }

private:
    int m_count = 0;
};

// The tinted panel of the Runs with note and of Reset all's question
class TintedPanel : public QWidget {
protected:
    void paintEvent(QPaintEvent*) override
    {
        const Palette& c = Theme::instance().palette();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(Theme::withAlpha(c.accent, 0.35), 1));
        p.setBrush(c.accentSoft);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), Metrics::RadiusXl, Metrics::RadiusXl);
    }
};

// What a Runs with change did to the game's changed settings: a title, the note and a close button
class SettingNotice : public TintedPanel {
public:
    SettingNotice()
        : m_title(new Label({}, Label::Style::SmallStrong, Theme::Role::AccentText))
        , m_body(new Label({}, Label::Style::Small, Theme::Role::Text2))
    {
        setObjectName(QStringLiteral("runnerSwitchNotice"));
        auto* h = new QHBoxLayout(this);
        h->setContentsMargins(16, 14, 10, 14);
        h->setSpacing(10);
        h->addWidget(new IconView(QStringLiteral("info"), Theme::Role::AccentText, 16), 0, Qt::AlignTop);
        auto* v = new QVBoxLayout;
        v->setSpacing(3);
        v->addWidget(m_title);
        m_body->setWordWrap(true);
        v->addWidget(m_body);
        h->addLayout(v, 1);
        auto* close = new Button({}, Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("close"));
        close->setObjectName(QStringLiteral("dismissNotice"));
        close->setToolTip(GameSettingsPage::tr("Dismiss"));
        h->addWidget(close, 0, Qt::AlignTop);
        QObject::connect(close, &Button::clicked, this, [this] { hide(); });
        hide();
    }
    void present(const QString& title, const QString& body)
    {
        m_title->setText(title);
        m_body->setText(body);
        QWidget::show();
    }
    QString text() const { return isVisibleTo(parentWidget()) ? m_body->text() : QString(); }

private:
    Label* m_title;
    Label* m_body;
};

GameSettingsPage::GameSettingsPage(Services& services, QWidget* parent)
    : QWidget(parent)
    , m_s(services)
    , m_back(new Button({}, Button::Variant::Ghost, Button::Size::Tiny, QStringLiteral("back")))
    , m_runsWith(new RunsWithSelector(services))
    , m_search(new SearchBox(tr("Search by setting or launch variable")))
    , m_modifiedOnly(new ModifiedChip)
    , m_notice(new SettingNotice)
    , m_rail(new QButtonGroup(this))
    , m_card(new Card(Card::Kind::Surface))
    , m_cardTitle(new Label({}, Label::Style::PageTitle))
    , m_cardModified(new Label({}, Label::Style::SmallMedium, Theme::Role::AccentText))
    , m_empty(new Label({}, Label::Style::Small, Theme::Role::Text3))
    , m_modifiedTitle(new Label({}, Label::Style::SectionTitle))
    , m_resetAll(resetButton())
    , m_table(new Card(Card::Kind::Surface))
    , m_confirm(new TintedPanel)
    , m_confirmTitle(new Label({}, Label::Style::Title))
    , m_confirmReset(new Button({}, Button::Variant::Primary, Button::Size::Small))
    , m_modifiedEmpty(new Label({}, Label::Style::Small, Theme::Role::Text3))
    , m_footer(new InfoNote)
    , m_saved(new QWidget)
{
    setObjectName(QStringLiteral("gameSettingsPage"));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    m_scroll = new QScrollArea;
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    v->addWidget(m_scroll, 1);
    auto* inner = new QWidget;
    inner->setObjectName(QStringLiteral("scrollContents"));
    auto* centre = new QHBoxLayout(inner);
    centre->setContentsMargins(40, 22, 40, 24);
    centre->setSpacing(0);
    auto* column = new QWidget;
    column->setMaximumWidth(Metrics::PageColumnWide);
    centre->addStretch(1);
    centre->addWidget(column, 1000);
    centre->addStretch(1);
    auto* col = new QVBoxLayout(column);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(0);

    // header: back to the game, the title, Runs with
    auto* header = new QHBoxLayout;
    header->setSpacing(16);
    auto* titles = new QVBoxLayout;
    titles->setSpacing(6);
    m_back->setObjectName(QStringLiteral("backToGame"));
    titles->addWidget(m_back, 0, Qt::AlignLeft);
    auto* title = new Label(tr("Game settings"), Label::Style::Display);
    title->setContentsMargins(2, 0, 0, 0);
    titles->addWidget(title);
    header->addLayout(titles);
    header->addStretch(1);
    m_runsWith->setFixedHeight(40);
    m_runsWith->setMinimumWidth(260);
    header->addWidget(m_runsWith, 0, Qt::AlignBottom);
    col->addLayout(header);
    col->addSpacing(30);

    // search and Modified only
    auto* tools = new QHBoxLayout;
    tools->setSpacing(12);
    m_search->setObjectName(QStringLiteral("settingsSearch"));
    m_search->setHint(QStringLiteral("Ctrl F"));
    m_search->setFixedHeight(40);
    m_search->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    tools->addWidget(m_search, 1);
    tools->addWidget(m_modifiedOnly);
    col->addLayout(tools);
    col->addSpacing(16);
    col->addWidget(m_notice);
    col->addSpacing(10);

    // categories view: the rail and the chosen category's card
    m_categoriesView = new QWidget;
    m_categoriesView->setObjectName(QStringLiteral("categoriesView"));
    auto* cv = new QHBoxLayout(m_categoriesView);
    cv->setContentsMargins(0, 0, 0, 0);
    cv->setSpacing(22);
    auto* rail = m_railColumn = new QWidget;
    rail->setObjectName(QStringLiteral("categoryRail"));
    rail->setFixedWidth(208);
    auto* rv = new QVBoxLayout(rail);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(6);
    auto* caps = new Label(tr("Categories"), Label::Style::Caps, Theme::Role::Text3);
    caps->setContentsMargins(12, 6, 0, 6);
    rv->addWidget(caps);
    for (int c = int(SettingCategory::Graphics); c <= int(SettingCategory::Other); ++c) {
        const auto category = SettingCategory(c);
        auto* item = new NavItem(categoryTitle(category), categoryIcon(category));
        item->setObjectName(QStringLiteral("category-") + SettingCategories::label(category));
        item->setFixedHeight(40);
        m_rail->addButton(item, c);
        m_railItems << item;
        rv->addWidget(item);
        connect(item, &QAbstractButton::clicked, this, [this, category] { showCategory(category); });
    }
    new NavHighlight(m_rail, rail);
    rv->addStretch(1);
    cv->addWidget(rail, 0, Qt::AlignTop);

    m_card->setObjectName(QStringLiteral("categoryCard"));
    auto* card = new QVBoxLayout(m_card);
    card->setContentsMargins(20, 0, 20, 4);
    card->setSpacing(0);
    auto* cardHead = new DividedRow;
    cardHead->setFixedHeight(58);
    auto* ch = new QHBoxLayout(cardHead);
    ch->setContentsMargins(0, 0, 0, 0);
    ch->addWidget(m_cardTitle);
    ch->addStretch(1);
    ch->addWidget(m_cardModified);
    card->addWidget(cardHead);
    m_cardRows = new QVBoxLayout;
    m_cardRows->setSpacing(0);
    card->addLayout(m_cardRows);
    m_empty->setObjectName(QStringLiteral("noMatch"));
    m_empty->setWordWrap(true);
    m_empty->setContentsMargins(0, 18, 0, 18);
    card->addWidget(m_empty);
    cv->addWidget(m_card, 1, Qt::AlignTop);
    col->addWidget(m_categoriesView);

    // Modified only: the heading with Reset all, the table and Reset all's question
    m_modifiedView = new QWidget;
    m_modifiedView->setObjectName(QStringLiteral("modifiedView"));
    auto* mv = new QVBoxLayout(m_modifiedView);
    mv->setContentsMargins(0, 0, 0, 0);
    mv->setSpacing(16);
    auto* mh = new QHBoxLayout;
    mh->addWidget(m_modifiedTitle);
    mh->addStretch(1);
    m_resetAll->setObjectName(QStringLiteral("resetAll"));
    mh->addWidget(m_resetAll);
    mv->addLayout(mh);
    m_table->setObjectName(QStringLiteral("modifiedTable"));
    auto* table = new QVBoxLayout(m_table);
    table->setContentsMargins(21, 0, 21, 4);
    table->setSpacing(0);
    auto* tableHead = new DividedRow;
    tableHead->setFixedHeight(50);
    auto* th = new QHBoxLayout(tableHead);
    th->setContentsMargins(0, 0, 0, 0);
    th->setSpacing(0);
    const auto head = [](TableColumn which, const QString& text) {
        QWidget* w = tableColumn(which);
        auto* l = new QHBoxLayout(w);
        l->setContentsMargins(0, 0, 0, 0);
        if (!text.isEmpty())
            l->addWidget(new Label(text, Label::Style::Caps, Theme::Role::Text3));
        return w;
    };
    th->addWidget(head(TableColumn::Setting, tr("Setting")), kSettingStretch);
    th->addWidget(head(TableColumn::Default, tr("Default")), kDefaultStretch);
    th->addWidget(head(TableColumn::Value, tr("This game")));
    th->addWidget(head(TableColumn::Reset, {}));
    table->addWidget(tableHead);
    m_tableBody = new QVBoxLayout;
    m_tableBody->setSpacing(0);
    table->addLayout(m_tableBody);
    mv->addWidget(m_table);
    m_confirm->setObjectName(QStringLiteral("resetAllConfirm"));
    auto* cfh = new QHBoxLayout(m_confirm);
    cfh->setContentsMargins(20, 18, 20, 18);
    cfh->setSpacing(10);
    auto* cft = new QVBoxLayout;
    cft->setSpacing(4);
    cft->addWidget(m_confirmTitle);
    cft->addWidget(new Label(tr("Other games and global runner settings will stay the same."), Label::Style::Small, Theme::Role::Text2));
    cfh->addLayout(cft, 1);
    auto* cancel = new Button(tr("Cancel"), Button::Variant::Secondary, Button::Size::Small);
    cancel->setObjectName(QStringLiteral("resetAllCancel"));
    cfh->addWidget(cancel);
    m_confirmReset->setObjectName(QStringLiteral("resetAllConfirmButton"));
    cfh->addWidget(m_confirmReset);
    m_confirm->hide();
    mv->addWidget(m_confirm);
    m_modifiedEmpty->setWordWrap(true);
    mv->addWidget(m_modifiedEmpty);
    m_modifiedView->hide();
    col->addWidget(m_modifiedView);
    col->addStretch(1);
    m_scroll->setWidget(inner);

    // footer: when changes apply, and that they are saved
    auto* foot = new QWidget;
    foot->setObjectName(QStringLiteral("settingsFooter"));
    auto* fh = new QHBoxLayout(foot);
    fh->setContentsMargins(40, 10, 40, 14);
    fh->setSpacing(12);
    m_footer->setPlain(true);
    fh->addWidget(m_footer, 1);
    auto* sh = new QHBoxLayout(m_saved);
    sh->setContentsMargins(0, 0, 0, 0);
    sh->setSpacing(6);
    sh->addWidget(new IconView(QStringLiteral("tick-circle"), Theme::Role::Success, 16));
    sh->addWidget(new Label(tr("Saved"), Label::Style::Small, Theme::Role::Text2));
    fh->addWidget(m_saved);
    v->addWidget(foot);

    connect(m_back, &Button::clicked, this, &GameSettingsPage::back);
    connect(m_runsWith, &RunsWithSelector::manageRunners, this, &GameSettingsPage::manageRunners);
    connect(m_search, &SearchBox::textChanged, this, &GameSettingsPage::applyFilter);
    connect(m_modifiedOnly, &QAbstractButton::toggled, this, [this] {
        m_confirm->hide();
        applyFilter();
    });
    auto* find = new QShortcut(QKeySequence::Find, this);
    find->setContext(Qt::WidgetWithChildrenShortcut);
    connect(find, &QShortcut::activated, this, [this] {
        m_search->lineEdit()->setFocus(Qt::ShortcutFocusReason);
        m_search->lineEdit()->selectAll();
    });
    connect(m_resetAll, &Button::clicked, this, &GameSettingsPage::askResetAll);
    connect(cancel, &Button::clicked, m_confirm, &QWidget::hide);
    connect(m_confirmReset, &Button::clicked, this, &GameSettingsPage::resetShown);

    connect(&m_s.settings, &AppSettings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(AppSettings::Key::GameOverrides) || key == QLatin1String(AppSettings::Key::DefaultDeviceType)
            || key == QLatin1String(AppSettings::Key::OverlayDefault) || key == QLatin1String(AppSettings::Key::RunnerOptions)
            || key == QLatin1String(AppSettings::Key::CoreSettingsSchema) || key == QLatin1String(AppSettings::Key::DefaultRunner))
            refreshSoon();
    });
    connect(&m_s.runners, &RunnerManager::stateChanged, this, &GameSettingsPage::refreshSoon);
    connect(&m_s.emulator, &EmulatorController::stateChanged, this, &GameSettingsPage::refreshSoon);
    connect(&m_s.emulator, &EmulatorController::coreSettingsChanged, this, &GameSettingsPage::refreshSoon);
}

void GameSettingsPage::resizeEvent(QResizeEvent* event)
{
    // the narrowest window keeps room for the rows beside the rail
    m_railColumn->setFixedWidth(width() < 900 ? 170 : 208);
    QWidget::resizeEvent(event);
}

void GameSettingsPage::setGame(const Game& game)
{
    if (game.titleId() != m_game.titleId()) {
        m_runnerId.clear();
        m_error.clear();
        m_notice->hide();
        m_confirm->hide();
        m_search->setText({});
        m_category = SettingCategory::Graphics;
    }
    m_game = game;
    m_runsWith->setGame(game);
    m_back->setText(game.title());
    refresh();
}

void GameSettingsPage::setModifiedOnly(bool on)
{
    m_modifiedOnly->setChecked(on);
}

bool GameSettingsPage::modifiedOnly() const
{
    return m_modifiedOnly->isChecked();
}

void GameSettingsPage::showCategory(SettingCategory category)
{
    m_category = category;
    applyFilter();
}

QString GameSettingsPage::notice() const
{
    return m_notice->text();
}

void GameSettingsPage::refreshSoon()
{
    if (m_refreshQueued)
        return;
    m_refreshQueued = true;
    QTimer::singleShot(0, this, [this] {
        m_refreshQueued = false;
        refresh();
    });
}

void GameSettingsPage::refresh()
{
    if (!m_game.isValid())
        return;
    const QString id = m_game.titleId();
    const RunnerSpec* runner = m_s.emulator.runnerFor(m_game);
    const QString runnerId = runner ? runner->id : QString();
    if (!m_runnerId.isEmpty() && runner && runnerId != m_runnerId) {
        const RunnerSpec* before = m_s.runners.spec(m_runnerId);
        const GameOverrides::RunnerSwitch change = GameOverrides::runnerSwitch(m_s.settings, id, before, runner);
        const QString body = before ? GameOverrides::switchNotice(change, before->name, runner->name) : QString();
        if (body.isEmpty())
            m_notice->hide();
        else
            m_notice->present(tr("Switched to %1").arg(runner->name), body);
    }
    m_runnerId = runnerId;
    m_runsWith->update();
    m_runsWith->updateGeometry();

    const QList<Row> rows = GameOverrides::rows(m_s.settings, id, runner);
    QStringList ids;
    for (const Row& row : rows)
        ids << rowId(row);
    if (ids != m_ids)
        rebuildRows(rows, ids);
    m_rows = rows;

    const QVariantMap chosen = m_s.settings.gameOverrides(id);
    for (int i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        int pinned = -1;
        QString note;
        if (row.kind == Kind::Console && runner && runner->pinsConsole()) {
            pinned = int(row.values.indexOf(QVariant(runner->consoleOnly)));
            note = tr("%1 supports %2 only, so this game always starts as %2.").arg(runner->name, LaunchConfig::consoleLabel(runner->consoleOnly));
        }
        if (row.key == QLatin1String("qualityPreset") && row.kind == Kind::Launcher) {
            if (!GraphicsPreset::supported())
                note = tr("Not in this XSEmu Core build yet");
            else if (const GraphicsPreset::Preset* preset = GraphicsPreset::find(chosen.value(row.key).toString()))
                note = tr("XCL_UPSCALER=dlss · XCL_DLSS_MODE=%1 · title memory %2 MB").arg(preset->dlssMode).arg(preset->titleMemoryMb);
            else
                note = tr("XCL_UPSCALER and XCL_DLSS_MODE unset");
        }
        m_rowWidgets[i]->set(row, note, pinned);
        m_tableRows[i]->set(row, pinned);
    }

    const bool playingThis = m_s.emulator.isActive() && m_s.emulator.game().titleId() == id;
    QString when = playingThis ? tr("Changes apply the next time %1 starts.").arg(m_game.title())
                               : tr("Changes apply to %1 at next launch.").arg(m_game.title());
    if (!runner)
        when += tr(" Pick a runner for this game to start it.");
    else if (runner->speaksCoreProtocol())
        when += tr(" The XSEmu Core reads them from %1, where changes made in F3 land too.").arg(QDir::toNativeSeparators(Paths::coreSettingsToml(id)));
    m_when = when;
    applyFilter();
}

// Rows whose kind, key, control and category stay keep their widgets (a control a test or the player
// holds stays the same one); the others are made, or go.
void GameSettingsPage::rebuildRows(const QList<Row>& rows, const QStringList& ids)
{
    QHash<QString, QPair<SettingRow*, ModifiedRow*>> kept;
    for (int i = 0; i < m_ids.size(); ++i) {
        kept.insert(m_ids[i], {m_rowWidgets[i], m_tableRows[i]});
        m_cardRows->removeWidget(m_rowWidgets[i]);
        m_tableBody->removeWidget(m_tableRows[i]);
    }
    m_rowWidgets.clear();
    m_tableRows.clear();
    for (int i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        QPair<SettingRow*, ModifiedRow*> widgets = kept.take(ids[i]);
        if (!widgets.first) {
            const Kind kind = row.kind;
            const QString key = row.key;
            auto onChoose = [this, kind, key](const QVariant& value) {
                for (const Row& r : std::as_const(m_rows)) {
                    if (r.kind == kind && r.key == key) {
                        choose(r, value);
                        return;
                    }
                }
            };
            widgets = {new SettingRow(row, onChoose), new ModifiedRow(row, onChoose)};
        }
        m_cardRows->addWidget(widgets.first);
        m_tableBody->addWidget(widgets.second);
        m_rowWidgets << widgets.first;
        m_tableRows << widgets.second;
    }
    // a control may be the sender of the change that brought us here: hide the rest and delete them later
    for (const auto& [row, tableRow] : std::as_const(kept)) {
        row->hide();
        row->deleteLater();
        tableRow->hide();
        tableRow->deleteLater();
    }
    m_ids = ids;
}

void GameSettingsPage::applyFilter()
{
    const QString query = m_search->text().trimmed();
    const bool modified = m_modifiedOnly->isChecked();
    int changed = 0;
    for (const Row& row : std::as_const(m_rows))
        changed += row.overridden() ? 1 : 0;
    m_modifiedOnly->setCount(changed);

    const QList<GameOverrides::Category> categories = GameOverrides::categories(m_rows, query);
    const auto has = [&](SettingCategory c) {
        return std::any_of(categories.begin(), categories.end(), [c](const GameOverrides::Category& x) { return x.category == c; });
    };
    if (!categories.isEmpty() && !has(m_category))
        m_category = categories.first().category;
    for (int c = 0; c < m_railItems.size(); ++c) {
        NavItem* item = m_railItems[c];
        const auto it = std::find_if(categories.begin(), categories.end(), [c](const GameOverrides::Category& x) { return int(x.category) == c; });
        item->setVisible(it != categories.end());
        if (it != categories.end())
            item->setTrailingText(QString::number(it->rows));
        if (SettingCategory(c) == m_category && !categories.isEmpty())
            item->setChecked(true);
    }

    m_categoriesView->setVisible(!modified);
    m_modifiedView->setVisible(modified);

    // the categories view: the chosen category's rows that match
    int shown = 0;
    int shownModified = 0;
    SettingRow* last = nullptr;
    for (int i = 0; i < m_rowWidgets.size() && i < m_rows.size(); ++i) {
        const bool visible = !categories.isEmpty() && m_rows[i].category == m_category && GameOverrides::matches(m_rows[i], query);
        m_rowWidgets[i]->setVisible(visible);
        m_rowWidgets[i]->setLast(false);
        if (visible) {
            ++shown;
            shownModified += m_rows[i].overridden() ? 1 : 0;
            last = m_rowWidgets[i];
        }
    }
    if (last)
        last->setLast(true);
    m_cardTitle->setText(categories.isEmpty() ? tr("No match") : categoryTitle(m_category));
    m_cardModified->setText(tr("%1 modified").arg(shownModified));
    m_cardModified->setVisible(shownModified > 0);
    m_empty->setText(tr("No setting matches \u201C%1\u201D.").arg(query));
    m_empty->setVisible(shown == 0);

    // Modified only: the changed rows that match
    int listed = 0;
    ModifiedRow* lastListed = nullptr;
    for (int i = 0; i < m_tableRows.size() && i < m_rows.size(); ++i) {
        const bool visible = m_rows[i].overridden() && GameOverrides::matches(m_rows[i], query);
        m_tableRows[i]->setVisible(visible);
        m_tableRows[i]->setLast(false);
        if (visible) {
            ++listed;
            lastListed = m_tableRows[i];
        }
    }
    if (lastListed)
        lastListed->setLast(true);
    m_modifiedTitle->setText(listed == 1 ? tr("1 modified setting") : tr("%1 modified settings").arg(listed));
    m_resetAll->setText(tr("Reset all %1").arg(listed));
    m_resetAll->setVisible(listed > 0);
    m_table->setVisible(listed > 0);
    if (listed == 0)
        m_confirm->hide();
    m_confirmTitle->setText(tr("Reset %1 for %2?").arg(listed == 1 ? tr("this setting") : tr("these %1 settings").arg(listed), m_game.title()));
    m_confirmReset->setText(listed == 1 ? tr("Reset 1 setting") : tr("Reset %1 settings").arg(listed));
    m_modifiedEmpty->setText(query.isEmpty() ? tr("Nothing is changed for %1: every setting is at its default.").arg(m_game.title())
                                             : tr("No changed setting matches \u201C%1\u201D.").arg(query));
    m_modifiedEmpty->setVisible(listed == 0);

    const QString tail = modified ? QString() : tr(" Reset restores the default.");
    m_footer->setText(m_error.isEmpty() ? m_when + tail : m_error);
    m_footer->setTone(m_error.isEmpty() ? Theme::Tone::Neutral : Theme::Tone::Danger);
    m_saved->setVisible(m_error.isEmpty());
}

void GameSettingsPage::choose(const Row& row, const QVariant& value)
{
    if (!m_game.isValid())
        return;
    if (GameOverrides::choose(m_s.settings, m_game.titleId(), row, value))
        m_error.clear();
    else
        m_error = tr("Could not save %1 to %2.").arg(row.label, QDir::toNativeSeparators(Paths::coreSettingsToml(m_game.titleId())));
    refreshSoon(); // a Core setting's file is not a launcher setting: nothing else says it changed
}

void GameSettingsPage::askResetAll()
{
    m_confirm->show();
}

void GameSettingsPage::resetShown()
{
    m_confirm->hide();
    const QString query = m_search->text().trimmed();
    const QList<Row> shown = m_rows; // each choice stored refreshes the rows: walk a copy
    QStringList failed;
    for (const Row& row : shown) {
        if (row.overridden() && row.enabled && GameOverrides::matches(row, query) && !GameOverrides::choose(m_s.settings, m_game.titleId(), row, {}))
            failed << row.label;
    }
    m_error = failed.isEmpty() ? QString()
                               : tr("Could not reset %1 in %2.").arg(failed.join(QStringLiteral(", ")), QDir::toNativeSeparators(Paths::coreSettingsToml(m_game.titleId())));
    refreshSoon();
}
