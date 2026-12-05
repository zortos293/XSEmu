#pragma once

#include <QString>

namespace TreeCopy {

// Copies the tree below source into destination, which must be an existing, empty folder. Only
// regular files are copied: links, junctions and other entries are refused, not followed. The
// copy is bounded (4096 entries, 256 MiB together), so a broad or self-nested tree cannot fill
// the disk. On false the destination may hold partial output; the caller deletes it.
bool copy(const QString& source, const QString& destination, QString* error);

}
