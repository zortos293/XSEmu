#pragma once

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

struct Game;

// The launcher's mod library (docs/launcher-mods.md): mods added from a zip or a folder, kept in the
// launcher's data, each for one game, with each game's load order. A mod's files are kept by their path
// relative to the game's root (the folder holding MicrosoftGame.config), whatever layout it came in, so
// ModDeploy can hand the same mod to any runner the way that runner loads mods.
//
//   <mods>/library/<id>/mod.json   name, version, game, package, files, plugin
//   <mods>/library/<id>/files/...  the files, by their path in the game
//   <mods>/order/<game>.json       [{"id": ..., "enabled": ...}] in load order: a later mod wins a file
//
//   ModLibrary lib(Paths::modsDir());
//   auto mod = lib.add(QStringLiteral("D:/Downloads/sharper-signs.zip"), game, {}, {}, &error);
//   lib.move(game.titleId(), mod->id, 0);
struct Mod {
    QString id;      // its folder in the library
    QString name;
    QString version; // as its author numbers it; may be empty
    QString game;    // Game::titleId() of the game it is for
    QString package; // that game's package identity (Game::identityName); may be empty
    QStringList files; // relative to the game's root, '/'-separated, sorted
    // Its files are DLLs (.dll, .asi) none of which the game has: a plugin a runner loads into its own
    // process, placed by file name where that runner loads them, not in the game's folder.
    bool plugin = false;
    qint64 bytes = 0;
    QDateTime added;
};

struct ModSlot {
    QString id;
    bool enabled = true;
};

class ModLibrary {
public:
    explicit ModLibrary(QString root);
    QString root() const { return m_root; }

    QList<Mod> mods() const; // every mod, by game and name
    std::optional<Mod> mod(const QString& id) const;
    QString filesDir(const QString& id) const;

    // Adds the mod in a .zip or a folder for this game, under name (empty: the zip's or the folder's
    // name). Its files are mapped onto the game's paths (rootPrefix); a link, an empty mod or an
    // unreadable archive is refused with why. The source is only read.
    std::optional<Mod> add(const QString& source, const Game& game, const QString& name, const QString& version, QString* error) const;
    bool remove(const QString& id, QString* error = nullptr) const;

    // The game's mods in load order: the saved order, then any added since (enabled), less removed ones.
    QList<ModSlot> order(const QString& game) const;
    QList<Mod> modsFor(const QString& game) const; // in load order
    bool setEnabled(const QString& game, const QString& id, bool enabled) const;
    bool move(const QString& game, const QString& id, int to) const; // to: its new index in order()

    // How a mod's files (as they sit in its zip or folder) map onto the game's root: {strip, add} turns
    // a path into the game's by removing strip from its front and putting add there. Of the wrapper
    // folders every file shares, and of the game executable's folder, it takes the mapping that puts
    // the most files onto files the game has (case-insensitively); when none lands on one, it strips
    // the one folder they all sit in unless the game's root has a folder of that name. gameFiles: the
    // game's relative paths, lowercase, '/'-separated.
    struct Mapping {
        QString strip;
        QString add;
        int matches = 0; // files it puts onto one the game has
    };
    static Mapping mapping(const QStringList& files, const QStringList& gameFiles, const QString& exeDir);
    static QStringList relativeFiles(const QString& dir, QString* error); // '/'-separated, sorted; links refused

private:
    QString orderPath(const QString& game) const;
    bool saveOrder(const QString& game, const QList<ModSlot>& order) const;
    QString m_root;
};
