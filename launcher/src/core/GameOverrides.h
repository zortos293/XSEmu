#pragma once

#include "Runner.h"

#include <QJsonArray>
#include <QList>
#include <QStringList>
#include <QVariant>

class AppSettings;

// The rows of Game settings (GameSettingsPage), by what the game's runner takes. Every runner
// gets the console. A third-party runner adds its switches (RunnerSpec::options; Default is its
// choice on the Runners page) and its per-game choices (RunnerSpec::settings; Default is its own).
// The protocol Core adds the overlay, the quality preset (off until a Core reads it), and the settings it
// declares (protocol v2), which go into the game's Paths::coreSettingsToml, where F3 changes land too.
// No runner: the console only. Default never stores a value: it takes the choice away. Each row has
// a category (the catalog's for a runner's rows), what the runner is told for it, and where its
// default comes from.
namespace GameOverrides {

// Where a row's Default comes from: the runner's own value, the switch on the Runners page, the
// launcher's Settings page (the console, the overlay at start), or the XSEmu Core's own value.
enum class DefaultFrom { Runner, RunnersPage, Settings, Core };

enum class Kind {
    Console,       // AppSettings::gameOverrides "device_type"
    Launcher,      // a gameOverrides key the launcher reads itself ("overlay", "qualityPreset")
    RunnerOption,  // gameOverrides under AppSettings::gameOptionKey
    RunnerSetting, // gameOverrides under the setting's key
    Core,          // a Core setting id in the game's core-settings.toml
};

struct Row {
    Kind kind = Kind::Launcher;
    QString key;   // where the choice is kept (see Kind)
    QString group; // a heading above the first row of each group; empty for none
    QString label;
    QString help;  // the row's tooltip
    // A choice: labels[0] is "Default…" and values[0] is invalid; a stored value none of the values
    // matches is added at the end so it shows. Empty for a number.
    QStringList labels;
    QVariantList values;
    int current = 0;
    // A number (the Core's int and float settings), shown as a field: the stored value, invalid at
    // Default, its range and the field's placeholder ("Default (4 Hz)").
    bool isNumber = false;
    QVariant number;
    QString numberDefault;
    double min = 0;
    double max = 0;
    bool integer = true;
    // False for the quality preset while no Core reads its switches (GraphicsPreset::supported):
    // shown, but off, and a stored preset counts for nothing.
    bool enabled = true;
    SettingCategory category = SettingCategory::Other;
    // What the runner is told for the row: its environment variables or its arguments
    // ("LARP_HDR", "--card-budget {value}"); the Core setting's id; empty for the console.
    QString launch;
    DefaultFrom defaultFrom = DefaultFrom::Runner;
    // Default's value when it is known ("1920x1080", "Off"); empty for the runner's own unnamed one.
    QString defaultText;
    // A switch: values are {Default, true, false}, and switchDefault is what Default comes to.
    bool switchDefault = false;

    bool overridden() const { return isNumber ? number.isValid() : current > 0; }
    bool isSwitch() const;
    // What the game runs with: a switch's own value or its default's
    bool switchOn() const { return current > 0 ? values.value(current).toBool() : switchDefault; }
};

// What the row is set to for this game ("2560x1440", "On", "40"), or Default's text when it is not.
QString valueText(const Row& row);
// True when every word of query is in the row's label, its launch variable or switch, or its key.
bool matches(const Row& row, const QString& query);

// A category of Game settings' rail: the rows in it that match the search, and how many of those
// are changed for this game.
struct Category {
    SettingCategory category;
    int rows = 0;
    int modified = 0;
};
// The categories with a row that matches query (and is changed, with modifiedOnly), in rail order.
QList<Category> categories(const QList<Row>& rows, const QString& query = {}, bool modifiedOnly = false);

// After the game's runner changed from one to another: the changed rows the new runner takes over
// (a choice under the same key, with a value it offers), and those that stay saved for the old one
// and do not apply now (its switches, and choices the new runner lacks or does not offer the value of).
// The console applies to both and is in neither.
struct RunnerSwitch {
    QList<Row> kept; // the new runner's rows
    QList<Row> left; // the old runner's rows
};
RunnerSwitch runnerSwitch(const AppSettings& settings, const QString& titleId, const RunnerSpec* from, const RunnerSpec* to);
// "Clancy kept Frame rate cap (40). HDR10 is saved for larp (GIMZZY) and won't apply here.", or
// empty when nothing changed carries over or stays behind.
QString switchNotice(const RunnerSwitch& change, const QString& fromName, const QString& toName);

QList<Row> rows(const AppSettings& settings, const QString& titleId, const RunnerSpec* runner);

// Stores value for the row (an invalid value is Default: the choice is taken away). A number is
// clamped into the row's range. False when the Core's settings file cannot be written.
bool choose(AppSettings& settings, const QString& titleId, const Row& row, const QVariant& value);

// The Core settings the card offers before a Core has sent its schema: ray tracing, which the Core
// declares as gpu.raytracing (off by default; read when the title starts).
QJsonArray fallbackCoreSchema();

}
