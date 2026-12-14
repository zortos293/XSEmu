#include "GameOverrides.h"

#include "AppSettings.h"
#include "GraphicsPreset.h"
#include "Paths.h"
#include "Protocol.h"
#include "Runner.h"
#include "TitleConfig.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <optional>

namespace GameOverrides {

namespace {

inline QString tr(const char* s)
{
    return QCoreApplication::translate("GameOverrides", s);
}

inline QString trCatalog(const QString& s)
{
    return s.isEmpty() ? s : QCoreApplication::translate("RunnerCatalog", s.toUtf8().constData());
}

bool sameValue(const QVariant& a, const QVariant& b)
{
    if (a.typeId() == QMetaType::QString || b.typeId() == QMetaType::QString)
        return a.toString().compare(b.toString(), Qt::CaseInsensitive) == 0;
    if (a.typeId() == QMetaType::Bool || b.typeId() == QMetaType::Bool)
        return a.toBool() == b.toBool();
    return std::abs(a.toDouble() - b.toDouble()) < 1e-6;
}

QString onOff(bool on) { return on ? tr("On") : tr("Off"); }

QString numberText(double value, bool integer)
{
    return integer ? QString::number(static_cast<qint64>(std::llround(value))) : QString::number(value);
}

// Points current at stored, adding it as a choice of its own when none of the values matches.
void pick(Row& row, const QVariant& stored)
{
    row.current = 0;
    if (!stored.isValid())
        return;
    for (int i = 1; i < row.values.size(); ++i) {
        if (sameValue(stored, row.values[i])) {
            row.current = i;
            return;
        }
    }
    row.labels << (stored.typeId() == QMetaType::Double ? QStringLiteral("%1×").arg(stored.toDouble()) : stored.toString());
    row.values << stored;
    row.current = int(row.values.size()) - 1;
}

Row onOffRow(Kind kind, const QString& key, const QString& label, const QString& help, bool byDefault)
{
    Row row{kind, key, {}, label, help};
    row.labels = {tr("Default (%1)").arg(onOff(byDefault)), tr("On"), tr("Off")};
    row.values = {QVariant(), true, false};
    row.switchDefault = byDefault;
    row.defaultText = onOff(byDefault);
    return row;
}

QString upperFirst(const QString& s)
{
    return s.isEmpty() ? s : s.at(0).toUpper() + s.mid(1);
}

// Default's value from the label a runner gives it: "Default (1920x1080)" -> "1920x1080", "Off" ->
// "Off", and a bare "Default" -> nothing (the runner's own, unnamed)
QString defaultFromLabel(const QString& label)
{
    static const QRegularExpression named(QStringLiteral("^Default \\((.+)\\)$"));
    if (const QRegularExpressionMatch m = named.match(label); m.hasMatch())
        return upperFirst(m.captured(1));
    return label == QLatin1String("Default") ? QString() : label;
}

// The variables an option sets, else the arguments it passes ("--" only splits the runner's from the game's)
QString optionLaunch(const RunnerSpec::Option& option)
{
    QStringList names;
    for (const auto& [name, value] : option.environment)
        names << name;
    if (!names.isEmpty())
        return names.join(QStringLiteral(", "));
    QStringList args = option.arguments.isEmpty() ? option.offArguments : option.arguments;
    args.removeAll(QStringLiteral("--"));
    return args.join(QLatin1Char(' '));
}

QString settingLaunch(const RunnerSpec::Setting& setting)
{
    if (!setting.variable.isEmpty())
        return setting.variable;
    return (setting.runnerArguments + setting.arguments).join(QLatin1Char(' '));
}

// The Core groups its settings by subsystem; the rail groups them by what a player looks for
SettingCategory coreCategory(const QString& group)
{
    if (group == QLatin1String("GPU"))
        return SettingCategory::Graphics;
    if (group == QLatin1String("Present") || group == QLatin1String("Window") || group == QLatin1String("Overlay"))
        return SettingCategory::Display;
    if (group == QLatin1String("Input"))
        return SettingCategory::Controls;
    if (group == QLatin1String("System"))
        return SettingCategory::Console;
    return SettingCategory::Other;
}

bool sameRow(const Row& a, const Row& b)
{
    return a.kind == b.kind && a.key == b.key;
}

// "A", "A and B", "A, B and C", "A, B and 3 more"
QString listed(const QStringList& items)
{
    if (items.size() <= 1)
        return items.value(0);
    if (items.size() <= 3)
        return tr("%1 and %2").arg(items.mid(0, items.size() - 1).join(QStringLiteral(", ")), items.last());
    return tr("%1 and %2 more").arg(items.mid(0, 2).join(QStringLiteral(", "))).arg(items.size() - 2);
}

// A Core setting as a row, or nothing for a type the card has no control for.
std::optional<Row> coreRow(const Protocol::SettingDef& def, const QVariant& stored)
{
    using T = Protocol::SettingType;
    const QString label = def.label.isEmpty() ? def.id : QCoreApplication::translate("CoreSettings", def.label.toUtf8().constData());
    const QString helpText = def.help.isEmpty() ? QString() : QCoreApplication::translate("CoreSettings", def.help.toUtf8().constData());
    Row row{Kind::Core, def.id, def.group, label, {}};
    row.help = helpText.isEmpty() ? def.id : QStringLiteral("%1 (%2)").arg(helpText, def.id);
    row.category = coreCategory(def.group);
    row.launch = def.id;
    row.defaultFrom = DefaultFrom::Core;
    switch (def.type) {
    case T::Bool:
        row.labels = {tr("Default (%1)").arg(onOff(def.defaultValue.toBool())), tr("On"), tr("Off")};
        row.values = {QVariant(), true, false};
        row.switchDefault = def.defaultValue.toBool();
        row.defaultText = onOff(row.switchDefault);
        pick(row, stored);
        return row;
    case T::Choice:
        row.defaultText = def.defaultValue.toString();
        row.labels = {tr("Default (%1)").arg(def.defaultValue.toString())};
        row.values = {QVariant()};
        for (const QString& option : def.options) {
            row.labels << option;
            row.values << option;
        }
        pick(row, stored);
        return row;
    case T::Int:
    case T::Float: {
        row.isNumber = true;
        row.integer = def.type == T::Int;
        row.min = def.min.value_or(0);
        row.max = def.max.value_or(row.integer ? 2147483647.0 : 1e9);
        const QString unit = def.unit.isEmpty() ? QString() : QLatin1Char(' ') + def.unit;
        row.defaultText = numberText(def.defaultValue.toDouble(), row.integer) + unit;
        row.numberDefault = tr("Default (%1)").arg(row.defaultText);
        if (stored.isValid() && stored.canConvert<double>() && stored.typeId() != QMetaType::QString && stored.typeId() != QMetaType::Bool)
            row.number = stored;
        return row;
    }
    case T::Unknown:
        break;
    }
    return std::nullopt;
}

}

QList<Row> rows(const AppSettings& settings, const QString& titleId, const RunnerSpec* runner)
{
    const QVariantMap chosen = settings.gameOverrides(titleId);
    QList<Row> out;

    const QString deviceDefault = settings.defaultDeviceType();
    Row console{Kind::Console, QStringLiteral("device_type"), {}, tr("Console"), tr("The console the game is told it runs on")};
    console.labels = {deviceDefault == QLatin1String("anaconda") ? tr("Default (X)") : tr("Default (S)"), QStringLiteral("Series S"),
                      QStringLiteral("Series X")};
    console.values = {QVariant(), QStringLiteral("lockhart"), QStringLiteral("anaconda")};
    console.category = SettingCategory::Console;
    console.defaultFrom = DefaultFrom::Settings;
    console.defaultText = deviceDefault == QLatin1String("anaconda") ? QStringLiteral("Series X") : QStringLiteral("Series S");
    const QVariant device = chosen.value(console.key);
    pick(console, device.isValid() && !sameValue(device, deviceDefault) ? device : QVariant());
    out << console;
    if (!runner)
        return out;

    if (!runner->speaksCoreProtocol()) {
        const QHash<QString, bool> runnerWide = settings.runnerOptions(runner->id);
        for (const RunnerSpec::Option& option : runner->options) {
            Row row = onOffRow(Kind::RunnerOption, AppSettings::gameOptionKey(runner->id, option.key),
                               trCatalog(option.label), trCatalog(option.description),
                               RunnerSpec::optionOn(option, runnerWide));
            row.group = runner->name;
            row.category = option.category;
            row.launch = optionLaunch(option);
            row.defaultFrom = DefaultFrom::RunnersPage;
            pick(row, chosen.value(row.key));
            out << row;
        }
        for (const RunnerSpec::Setting& setting : runner->settings) {
            QStringList translatedLabels;
            translatedLabels.reserve(setting.labels.size());
            for (const QString& lbl : setting.labels)
                translatedLabels << trCatalog(lbl);
            Row row{Kind::RunnerSetting, setting.key, runner->name, trCatalog(setting.label), trCatalog(setting.description), translatedLabels};
            row.category = setting.category;
            row.launch = settingLaunch(setting);
            row.defaultText = trCatalog(defaultFromLabel(setting.labels.value(0)));
            for (const QString& value : setting.values)
                row.values << (value.isEmpty() ? QVariant() : QVariant(value));
            const QString value = RunnerSpec::settingValue(setting, chosen);
            row.current = value.isEmpty() ? 0 : int(setting.values.indexOf(value));
            out << row;
        }
        return out;
    }

    if (runner->canOverlay) {
        Row overlay = onOffRow(Kind::Launcher, QStringLiteral("overlay"), tr("Overlay at start"),
                               tr("Opens the F3 overlay when the game starts"), settings.overlayDefault());
        overlay.category = SettingCategory::Display;
        overlay.launch = overlay.key;
        overlay.defaultFrom = DefaultFrom::Settings;
        pick(overlay, chosen.value(overlay.key));
        out << overlay;
    }
    Row preset{Kind::Launcher, QStringLiteral("qualityPreset"), {}, tr("Quality preset"), {}, {tr("Default (blit)")}, {QVariant()}};
    for (const GraphicsPreset::Preset& p : GraphicsPreset::all()) {
        preset.labels << QCoreApplication::translate("GraphicsPreset", p.label.toUtf8().constData());
        preset.values << p.key;
    }
    preset.category = SettingCategory::Graphics;
    preset.launch = QStringLiteral("XCL_UPSCALER, XCL_DLSS_MODE");
    preset.defaultFrom = DefaultFrom::Core;
    preset.defaultText = QStringLiteral("Blit");
    preset.enabled = GraphicsPreset::supported();
    if (preset.enabled)
        pick(preset, chosen.value(preset.key));
    out << preset;

    QJsonArray schema = settings.coreSettingsSchema();
    if (schema.isEmpty())
        schema = fallbackCoreSchema();
    const QVariantMap stored = TitleConfig(Paths::coreSettingsToml(titleId)).values();
    for (const QJsonValue& entry : schema) {
        const Protocol::SettingDef def = Protocol::settingDef(entry.toObject());
        // the console is the row above, and so is the overlay at start where the launcher opens it
        // (it sends the overlay command at connect and keeps the toolbar's state, so the Core's own
        // overlay.open beside it would contradict it); the harness's settings drive its synthetic
        // title, never a game
        if (def.id.isEmpty() || def.id == QLatin1String("console.profile") || def.id.startsWith(QLatin1String("harness."))
            || (runner->canOverlay && def.id == QLatin1String("overlay.open")))
            continue;
        if (std::optional<Row> row = coreRow(def, stored.value(def.id)))
            out << *row;
    }
    return out;
}

bool choose(AppSettings& settings, const QString& titleId, const Row& row, const QVariant& value)
{
    if (row.kind == Kind::Core) {
        TitleConfig file(Paths::coreSettingsToml(titleId));
        if (!value.isValid())
            return file.remove({row.key});
        if (row.isNumber) {
            const double n = std::clamp(value.toDouble(), row.min, row.max);
            return file.set(row.key, row.integer ? QVariant(static_cast<qlonglong>(std::llround(n))) : QVariant(n));
        }
        return file.set(row.key, value);
    }
    if (row.key == QLatin1String("qualityPreset")) {
        // Default puts the standard title budget back when a preset wrote one; a preset drops that
        // reset so its own number applies
        const bool hadPreset = settings.gameOverrides(titleId).contains(row.key);
        if (!value.isValid()) {
            settings.clearGameOverride(titleId, row.key);
            if (hadPreset)
                settings.setGameOverride(titleId, QStringLiteral("title_memory_mb"), 0);
        } else {
            settings.clearGameOverride(titleId, QStringLiteral("title_memory_mb"));
            settings.setGameOverride(titleId, row.key, value);
        }
        return true;
    }
    if (value.isValid())
        settings.setGameOverride(titleId, row.key, value);
    else
        settings.clearGameOverride(titleId, row.key);
    return true;
}

bool Row::isSwitch() const
{
    return !isNumber && values.size() == 3 && !values[0].isValid() && values[1].typeId() == QMetaType::Bool && values[1].toBool()
           && values[2].typeId() == QMetaType::Bool && !values[2].toBool();
}

QString valueText(const Row& row)
{
    if (row.isNumber)
        return row.number.isValid() ? numberText(row.number.toDouble(), row.integer) : row.defaultText;
    if (row.isSwitch())
        return onOff(row.switchOn());
    if (row.current > 0)
        return row.labels.value(row.current);
    return row.defaultText.isEmpty() ? row.labels.value(0) : row.defaultText;
}

bool matches(const Row& row, const QString& query)
{
    const QString haystack = row.label + QLatin1Char(' ') + row.launch + QLatin1Char(' ') + row.key;
    const QStringList words = query.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    return std::all_of(words.begin(), words.end(), [&](const QString& word) { return haystack.contains(word, Qt::CaseInsensitive); });
}

QList<Category> categories(const QList<Row>& rows, const QString& query, bool modifiedOnly)
{
    QList<Category> out;
    for (int c = int(SettingCategory::Graphics); c <= int(SettingCategory::Other); ++c) {
        Category category{SettingCategory(c)};
        for (const Row& row : rows) {
            if (row.category != category.category || !matches(row, query) || (modifiedOnly && !row.overridden()))
                continue;
            ++category.rows;
            category.modified += row.overridden() ? 1 : 0;
        }
        if (category.rows > 0)
            out << category;
    }
    return out;
}

RunnerSwitch runnerSwitch(const AppSettings& settings, const QString& titleId, const RunnerSpec* from, const RunnerSpec* to)
{
    RunnerSwitch out;
    if (!from || !to || from->id == to->id)
        return out;
    QList<Row> before = rows(settings, titleId, from);
    const QList<Row> after = rows(settings, titleId, to);
    const auto changed = [](const Row& row) { return row.overridden() && row.kind != Kind::Console; };
    before.removeIf([&](const Row& row) { return !changed(row); });
    for (const Row& row : after) {
        if (changed(row) && std::any_of(before.begin(), before.end(), [&](const Row& b) { return sameRow(b, row); }))
            out.kept << row;
    }
    for (const Row& row : before) {
        if (std::none_of(out.kept.begin(), out.kept.end(), [&](const Row& k) { return sameRow(k, row); }))
            out.left << row;
    }
    return out;
}

QString switchNotice(const RunnerSwitch& change, const QString& fromName, const QString& toName)
{
    QStringList kept;
    for (const Row& row : change.kept)
        kept << QStringLiteral("%1 (%2)").arg(row.label, valueText(row));
    QStringList left;
    for (const Row& row : change.left)
        left << row.label;
    QStringList out;
    if (!kept.isEmpty())
        out << tr("%1 kept %2.").arg(toName, listed(kept));
    if (!left.isEmpty())
        out << (left.size() == 1 ? tr("%1 is saved for %2 and won't apply here.")
                                 : tr("%1 are saved for %2 and won't apply here.")).arg(listed(left), fromName);
    return out.join(QLatin1Char(' '));
}

QJsonArray fallbackCoreSchema()
{
    return {QJsonObject{{QStringLiteral("id"), QStringLiteral("gpu.raytracing")},
                        {QStringLiteral("group"), QStringLiteral("GPU")},
                        {QStringLiteral("label"), QStringLiteral("Ray tracing")},
                        {QStringLiteral("help"), QStringLiteral("Off: the title is told there's no ray tracing, builds and ray dispatches are dropped, and traversal finds an empty structure.")},
                        {QStringLiteral("apply"), QStringLiteral("restart")},
                        {QStringLiteral("default"), false},
                        {QStringLiteral("type"), QStringLiteral("bool")}}};
}

}
