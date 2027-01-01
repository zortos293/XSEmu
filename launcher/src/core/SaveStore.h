#pragma once

#include "SaveData.h"

#include <QList>
#include <optional>

namespace SaveStore {

// Cnf: CNF's GameSave layout, <provider>/<fnv-1a-64 hex of the name>/v<N>/{manifest, 0, 1, ...} with the
// blob count in its manifest (docs/launcher-saves.md).
enum class Format { Core, Victory, Cnf };

struct Entry {
    QString name;
    QString display;
    QDateTime modified;
    qint64 bytes = 0;
};

// Inventory is read-only. A warning can accompany valid entries when other data needs attention.
QList<Entry> list(const QString& providerRoot, Format format, QString* warning);
std::optional<Saves::Snapshot> read(const QString& providerRoot, Format format, const QString& name, QString* error);
std::optional<Saves::Snapshot> readContainer(const QString& directory, Format format, QString* error);
// True for an occupied destination even if its native data cannot be read or replaced safely.
bool exists(const QString& providerRoot, Format format, const QString& name);
// The caller must keep the runner stopped and back up any existing destination before writing.
bool write(const QString& providerRoot, Format format, const Saves::Snapshot& snapshot, QString* error);

}
