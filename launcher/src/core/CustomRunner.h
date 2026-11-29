#pragma once

#include "Runner.h"

#include <QJsonObject>
#include <optional>

namespace CustomRunner {

QString githubRepo(const QString& url);
bool matchesVictory(const QJsonObject& tree, bool* needsTables);
// The pre-cache command the fork defines in apps/victory/src/main.rs at the pinned commit: "warm"
// (warm <paths>), "translate" (translate --cache --pipelines <paths>), or empty when the source shows
// neither, so a fork that cannot pre-cache is never offered one it does not implement.
QString precacheContract(const QByteArray& mainRs);
std::optional<RunnerSpec> victory(const QString& repo, const QJsonObject& source);
bool isWindowsExecutable(const QString& path);

}
