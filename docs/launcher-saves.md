# Saves in XSEmu Launcher

Open **Saves** to find slots by runner. The page shows the saves of one game from the library; when the library holds more than one, pick it at the top. The launcher finds a game's save folders from its `MicrosoftGame.config`: the identity name, and the `<TitleId>`, which also gives the service config id (`00000000-0000-0000-0000-0000<title id>`). A game whose config has no `<TitleId>` isn't listed. The launcher shows the container name, the display name supplied by the game, the last modification time and the size of its stored blobs. The save adapters don't decode the game's mission, completion percentage, playtime or saved game version. The time is the last write, not playtime. If your game library has one installed version, the ZIP lists it separately as the installation version.

Use **Transfer** to copy a slot to another supported runner, or **Share ZIP** to save an archive you can send. Share ZIPs contain the selected slot's original payload and can include private game state. The launcher never uploads them.

Use **Import saves** and choose a ZIP or a folder. Select the destination runner. The launcher detects the format, imports the slots from a single save provider, and leaves the source untouched. If a folder contains more than one provider, choose the specific profile or save folder instead.

Keep the game and runner closed during a transfer, import or restore. When a slot already exists at the destination, the launcher writes and verifies a backup before publishing the new slot. **Restore** copies that backup back and makes a new backup of the slot it replaces. Backups are grouped under the runner and save folder that they came from. A slot transfer doesn't copy other slots, including settings or player containers.

## Automatic sync

With **Settings → Saves → Bring saves over at Play** on (the default), the launcher brings a game's saves up to date in the runner it is about to play with: at every Play, and when you change the game's **Runs with**. Every save folder this page reads for the title takes part (runners that are not installed have none, and the removed Cores are sources only). Only the runner about to play is written, one container at a time, and nothing is ever deleted.

- The title's sync record, `save-sync/<package>.json` in the launcher's data folder, keeps for each container what every runner's copy was (a SHA-256 of its name, display name and blobs) when a runner was last brought up to date. Every sync reads and hashes the saves themselves, never a folder's time or size. A copy that differs from what the record saw has changed since the last sync; a runner the record never saw counts as changed.
- When the playing runner's copy is unchanged and other runners' copies changed, the newest of those by save time is converted into the runner's format and put in place. When the runner has no copy and never had one, the newest copy anywhere comes over. A slot deleted in the runner after a sync isn't brought back unless another runner's copy changes later.
- When the runner's own copy changed too, both sides moved since they were last together and the launcher asks: **Use the newest**, **Keep** the runner's copy, or **Cancel**, which leaves everything as it is and asks again next time. A first sync with different copies on both sides, or a damaged record, asks the same way.
- A sync writes nothing while a game, a warm-up, a transfer on this page or a runner started outside the launcher is running. When something can't be brought over (a backup that can't be written, a source that changed meanwhile, a runner still open), Play says what and asks whether to play with the runner's own saves or cancel.
- Every slot a sync replaces is written to a backup and verified before the new copy goes in, and the copy is read back and compared with its source. Backups show under the runner on this page with **Restore**, as after a transfer.
- The page opens with a note on the last automatic sync for the game: what came over from where, what was kept, what waits for a choice and anything that couldn't be synced.

Turned off, saves stay where each runner wrote them; transfer, import and export on this page work the same either way.

## Import formats

- **XSEmu:** Share ZIPs and native folders, including both current and legacy Core containers. If a legacy copy has no display file, keep its `gamesave/<SCID>` path or include both of the title's named blobs, `Save Game Header` and `Save Game Data`. A loose `b/` folder on its own does not identify a save.
- **VIctory family:** Native folders and ordinary Store or Deflate ZIP exports, including the `saves/` folder layout used by VIctory-NVIDIA with unrelated `storage/` settings beside it. Imports copy the save blobs, not the runner settings. Encrypted, split and ZIP64 archives are not supported.
- **Xbox connected storage:** Copied Windows WGS profiles and decrypted exports with the same [version 14 index and local blob layout](launcher-wgs-format.md). The launcher does not open encrypted console volumes, fetch cloud-only data or invent missing blobs. If a listed slot is incomplete, import stops without writing any slots from that source.

## Runner save locations

| Runner | Save location used by launcher installs | On-disk format |
| --- | --- | --- |
| XSEmu Core | `%LOCALAPPDATA%/XCL/<package>/gamesave/<SCID>` by default. Honors `XCL_DATA_ROOT`, including the game's launch profile. | The container's `b/~xclsave.current` names its committed snapshot. It contains the game's display name and named blobs. |
| VIctory-SandBar, Darner, VIctory-LITE, and custom VIctory-fork runners | `<runner folder>/data/<title id>/saves/<XUID>/<SCID>` | The container has numbered generations. Each has a manifest naming the blobs and a numbered file for each blob. Transfers preserve the names and bytes, not the source runner's file names. |
| larp and every build of it (larp (AMD), larp (GIMZZY), larp (Community), VODKA, vodka-rdna, larp-more-better and any runner whose catalog entry sets `LARP_DATA_DIR`) | `<LARP_DATA_DIR>/<title id>/saves/<XUID>/<SCID>`; the launcher sets `LARP_DATA_DIR` to `<runner folder>/data` | The same layout as the VIctory family: a folder per container (its name made safe, then `~` and a hash of the exact name), committed versions `v<N>` each holding a `manifest` (length-prefixed name, display name and blob names) and a numbered file per blob. larp's own save module defines it; the GIMZZY build keeps it unchanged. |
| Clancy (a larp descendant) | `<CLANCY_DATA_DIR>/<title id>/saves/<XUID>/<SCID>`; the launcher sets `CLANCY_DATA_DIR` to `<runner folder>/data` | larp's layout, unchanged in Clancy's save module. |
| jaxe (a larp descendant) | `<JAXE_DATA_DIR>/<title id>/saves/<XUID>/<SCID>`; the launcher sets `JAXE_DATA_DIR` to `<runner folder>/data` | larp's layout, unchanged in jaxe's save module. |

A runner's save layout comes from its catalog entry: a declared `VICTORY_DATA_DIR`, `DARNER_DATA_DIR`, `LEONIDA_DATA_DIR`, `LARP_DATA_DIR`, `CLANCY_DATA_DIR` or `JAXE_DATA_DIR` names its save root, so a new build of any of them has saves on this page without a launcher change. GIMZZY's own `play.cmd` points `LARP_DATA_DIR` at `%APPDATA%\GimzzyLarp\data` instead; the launcher finds that folder (see below), and **Import saves** still takes it too: choose `%APPDATA%\GimzzyLarp\data\<title id>`.

### Installs set up before the launcher

**Find existing installs** on the Runners page, and Quick Start's Runner step, look for runners the player set up by hand (`RunnerDetect`): unpacked larp, larp (AMD) and larp (Community) packages, Clancy, VODKA, vodka-rdna, jaxe and larp-more-better packages, GIMZZY's own install, the VIctory lineage's folders and the runner folders of an earlier XSEmu copy. Each data folder they keep saves in becomes a save folder of its own on this page and in the automatic sync, listed under its folder ("larp (GIMZZY) in …\GimzzyLarp"): a source only, read at Play like the removed Cores' folders, and never written. The folders it looks at:

| Install | Where its saves are |
| --- | --- |
| larp, larp (AMD), larp (Community) packages | `data\` in the package folder (`bin\launch.ps1` sets `LARP_DATA_DIR` to it) |
| Clancy packages (the folder with `Clancy Launcher.exe`) | `data\` in the package folder, where its launcher points `CLANCY_DATA_DIR`; `clancy.exe` started without its launcher uses `%LOCALAPPDATA%\clancy\data`, which is listed too |
| VODKA packages (the folder with `vodka-launcher.exe` beside `vodka.exe`, and no `play.ps1`) | where its launcher points `LARP_DATA_DIR`: `%APPDATA%\app.skuza.vodka\data` (its `launcher-config.json` there names the game folder as `paths.gameDir`), or `data\` in the package folder when that file is beside the launcher (a portable install). `vodka.exe` started without its launcher uses larp's own default, `%LOCALAPPDATA%\larp\data`; both folders are listed too |
| vodka-rdna packages (VODKA's layout with `play.ps1` beside `vodka.exe`) | where its launcher and `play.ps1` point `LARP_DATA_DIR`: `%APPDATA%\app.vglalala.vodka-rdna\data` (its `launcher-config.json` there names the game folder as `paths.gameDir`), or `data\` in the package folder when that file is beside the launcher (a portable install); `play.txt` beside `vodka.exe` names the game program `play.ps1` started. `%APPDATA%\app.vglalala.vodka-rdna\data` is listed even when the package is elsewhere |
| jaxe packages (the folder with `jaxe Launcher.cmd` or `jaxe.ps1` beside `bin\`) | `data\` in the package folder, where its launcher points `JAXE_DATA_DIR` (its `jaxe.ini` names the game folder as `GameDir=`, and a moved shader cache as `CacheDir=`, else `%LOCALAPPDATA%\jaxe\cache`); `jaxe.exe` started without its launcher uses `%LOCALAPPDATA%\jaxe\data`, which is listed too |
| larp-more-better packages (larp's layout with a `BUILD.txt` naming larp-more-better; from v0.8.0 a `bin\BUILD.txt` naming LarpMoreBetter) | `data\` in the package folder, where its launchers point `LARP_DATA_DIR`. From v0.8.0 the `lmb.toml` beside it names the game folder (`game_dir`), and its shader cache is the folder `lmb.toml`'s `cache_dir` names, else `%LOCALAPPDATA%\larp-more-better\cache-<cache_slot>`, one per shader epoch. Before v0.8.0, `game-dir.txt` names the game folder, and the shader cache is `%LOCALAPPDATA%\larp-epoch3-frontier\cache-v06`, shared by every install, else `cache-v06\` in the package |
| GIMZZY's install (`play.cmd`) | `%APPDATA%\GimzzyLarp\data`; its shader cache is the folder `%APPDATA%\GimzzyLarp\cache-dir.txt` names, else `cache\` in the package |
| The VIctory lineage started by its own scripts | `%LOCALAPPDATA%\victory\data` (Darner: `%LOCALAPPDATA%\darner\data`) |
| A runner folder of an earlier XSEmu copy | `data\` in that folder |
| A runner the catalog no longer lists, left in the Runners folder | `data\` in its folder, listed as "<id> (removed)" |

An install used in place (**Use in place**) keeps its saves where they are: they are that runner's own save folder from then on, written by transfers and the sync like any runner's, with the usual backups. **Copy into XSEmu** copies its `data\` into the runner's folder in the launcher's Runners folder, and the original stays a source.

A custom runner is a VIctory-compatible source build, so its profile is a save location like the curated ones: it appears in Saves as a transfer source and destination, and the format conversion is the same. A runner whose environment names no profile folder still has no verified layout and is not offered.

The Core adapter follows [the legacy Core's save implementation](https://github.com/zortos293/XSEmu/blob/987651c15558d1f2d3fc28c9f26344fd9a58a5ac/crates/xcl/src/hle/xgameruntime/gamesave.rs) (removed; the launcher still reads this layout from the legacy Core's save folder). The six VIctory runners use the same manifest and blob layout at the pins in [the runner catalog](../runners/catalog.json). The earlier VIctory-to-Core conversion was proven in a game run. The larp layout is read and written by `tst_savesync` against a writer and reader built from larp's own save module, and round-trips larp to the VIctory and Core layouts, Share ZIPs, native folders and ZIPs, and from WGS, with synthetic payloads. The automatic importer and WGS conversion are verified with synthetic payloads, not with an in-game WGS sample.
