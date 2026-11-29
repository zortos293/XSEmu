#pragma once

#include "SaveStore.h"

class AppSettings;
struct RunnerSpec;

namespace SaveTransfer {

struct Target {
    QString runner;
    QString root;
    std::optional<SaveStore::Format> format;
};

struct Backup {
    QString path;
    QDateTime modified;
    QString slot;
};

const QString& titleId();
// One target per runner the launcher knows, custom runners included: the list comes from the
// runner catalog, so a user-added fork is a transfer destination and source like any other.
QList<Target> targets(const AppSettings& settings, const QList<const RunnerSpec*>& runners);
QList<Backup> backups(const Target& target, const QString& launcherData);
bool install(const Target& target, const Saves::Snapshot& snapshot, const QString& launcherData,
             const Saves::Progress& progress, QString* error);
bool restore(const Target& target, const Backup& backup, const QString& launcherData,
             const Saves::Progress& progress, QString* error);

}
