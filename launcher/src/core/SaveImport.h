#pragma once

#include "SaveData.h"

#include <QList>
#include <QTemporaryDir>
#include <memory>
#include <optional>

namespace SaveImport {

struct Source {
    QList<Saves::Snapshot> snapshots;
    // The source's persistent-local-storage part (a VIctory runner's <title id>/storage folder),
    // held in a private directory that is deleted with it; null when the source has none. Only
    // the storage folder inside it is the part; its other content is scratch.
    std::unique_ptr<QTemporaryDir> storage;
};

std::optional<Source> read(const QString& path, const Saves::Progress& progress, QString* error);

}
