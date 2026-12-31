#!/usr/bin/env python3
"""Check runners/catalog.json before it reaches the launcher.

The launcher reads the catalog from main at every start, so a broken entry reaches players at their
next launch. This script checks the file against runners/catalog.schema.json and then the rules a
schema cannot say:

  * every id is used once (settings, install folders and Runs with choices name runners by id),
  * replacedBy names a runner in the list (carrySettings' fromRunner may name one that left it: its
    install folder outlives its entry on the PCs that have it),
  * a withdrawn runner is not also replaced and is recommended for nothing (launchers older than the
    field would still recommend it, and its download is gone),
  * a release runner that is not replaced names a repo, or an assetUrl holding {tag} (an index.json
    beside the {tag} folders lists its versions): otherwise nothing (the launcher's update check,
    scripts/pin_runners.py) can look for a newer release of it,
  * a mirror is not the runner's own repository, and no mirror is listed twice,
  * its source says where people get it: "github" exactly when its repo is on GitHub (no forge), with
    the label GitHub and a url on that repository; "fluxer" with the label Fluxer, "discord" with the label Discord; and no source label
    or url names XSEmu's download mirror (the R2 bucket, or any host the runner's files are downloaded
    from other than its forge): a file XSEmu hosts is named by where it was shared,
  * brokenVersions never names the pin (the launcher would refuse to run the version it installs), and
    is not set on a replaced runner (it has no update to offer); supersededVersions never names the pin
    (the launcher would offer the version it installs as its own update),
  * a "linux" block pins releaseTag, assetName and assetSha256 together or not at all, only for a
    release runner, with a repo, a mirror's repo or an assetUrl to download it from; says why in a note unless the
    runner is supported there; is recommended only when supported; keeps its executable, fileSha256
    paths and prefix files inside their folders; leaves the variables the launcher sets for the
    prefix (WINEPREFIX, STEAM_COMPAT_DATA_PATH, ...) alone; and skips only setup steps the runner has,
  * fetchLists names only fileSha256 paths, of a runner that has fetches (scripts/pin_runners.py
    holds the pin while one of those files changes, so it must be pinned to be compared),
  * a choice set in the runner's own file (file and fileKey) sets no variable and passes no arguments as
    well, and each of its values is one TOML value the launcher writes as it is (true or false, a number,
    or a quoted string on one line),
  * a choice's label and its longest choice label come to at most 44 characters, and a switch's label to at
    most 31, and no word of a choice's label or of its Default is over 10 characters, or Game settings does
    not fit the launcher's smallest window with Windows' fonts,
  * a switch that passes "--" (what follows is the game's) is the last to pass arguments: the launcher
    passes each switch's arguments in order and then each setting's, so any that came later would
    reach the game,
  * its terms name the runner's own licence first and only there (starting with its "licence"), name
    each part once, list a fetched part ("fetch") exactly when the launcher fetches something for it
    (fetches, a Linux prefix file), and what a build downloads ("build") only for a source build,
  * the file is exactly what runner_catalog.dumps writes for it, so every change is the lines it
    changes and nothing else.

It prints "ok: N runners", or one "<runner id or path>: <message>" line per problem and exits 1. The
schema check needs the jsonschema package; without it the script says so and exits 2 rather than
pass a file it could not check.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from urllib.parse import urlsplit

import runner_catalog
from wording_sweep import DOWNLOAD_MIRROR_HOST

# What WineLauncher sets for the runner's own prefix and run; the catalog never overrides them.
WINE_OWN_VARIABLES = {"WINEPREFIX", "STEAM_COMPAT_DATA_PATH", "STEAM_COMPAT_CLIENT_INSTALL_PATH", "PROTONPATH", "GAMEID",
                      "XSEMU_TREE"}
# the label a source of each kind is shown with; a website's is its own name
SOURCE_LABELS = {"github": "GitHub", "fluxer": "Fluxer", "discord": "Discord"}
# the longest a Game settings row may be and still fit the smallest window (tst_ingame::gameSettingsFitsTheSmallestWindow)
SETTING_ROW_CHARACTERS = 44
SWITCH_LABEL_CHARACTERS = 31
# a choice's label and its Default wrap at words, so the longest word sets the row's narrowest width; an
# 11-letter word ("reflections") made Game settings 4 px too wide with Windows' fonts
SETTING_WORD_CHARACTERS = 10
WORD_BREAKS = re.compile(r"[\s/-]+")
DEFAULT_LABEL = re.compile(r"^Default \((.+)\)$")
# a value a settings file key takes as the launcher writes it: a boolean, a number, or a string on one line
TOML_VALUE = re.compile(r'true|false|[+-]?\d+(\.\d+)?|"([^"\\\n\r]|\\.)*"|\'[^\'\n\r]*\'')


def as_list(value) -> list:
    return value if isinstance(value, list) else []


def is_inside(path: str) -> bool:
    """A relative path that stays inside its folder, as the launcher's isInside() takes it."""
    if not path or path[0] in "/\\" or (len(path) > 1 and path[1] == ":"):
        return False
    return ".." not in path.replace("\\", "/").split("/")


def host(url: str) -> str:
    return (urlsplit(url.replace("{tag}", "t")).hostname or "").lower() if url.startswith("https://") else ""


def source_problems(runner: dict) -> list[str]:
    """What is wrong with where a runner says it comes from (its "source"); a wrong type is the schema's."""
    source = runner.get("source")
    if not isinstance(source, dict):
        return []
    text = lambda value: value if isinstance(value, str) else ""  # noqa: E731
    runner_id, repo, forge = runner.get("id"), text(runner.get("repo")), text(runner.get("forge"))
    kind, label, url = text(source.get("kind")), text(source.get("label")), text(source.get("url"))
    out = []
    on_github = bool(repo) and not forge
    if kind and (kind == "github") != on_github:
        out.append(f"{runner_id}: source.kind is {kind!r}, but " + ("its repo is on GitHub, so it comes from GitHub" if on_github
                                                                     else "only a runner whose repo is on GitHub (no forge) comes from GitHub"))
    if kind in SOURCE_LABELS and label != SOURCE_LABELS[kind]:
        out.append(f"{runner_id}: source.label of a {kind} source is {SOURCE_LABELS[kind]!r}")
    page = f"https://github.com/{repo}".lower()
    if kind == "github" and on_github and url and url.lower().rstrip("/") != page and not url.lower().startswith(page + "/"):
        out.append(f"{runner_id}: source.url {url!r} is not a page of its repository {page}")
    # where its files are downloaded from other than its forge: XSEmu's own copies, never what people are shown
    linux = runner.get("linux") if isinstance(runner.get("linux"), dict) else {}
    mirrors = [m for m in as_list(runner.get("mirrors")) if isinstance(m, dict)]
    downloads = {host(text(u)) for u in [runner.get("assetUrl"), linux.get("assetUrl")] + [m.get("assetUrl") for m in mirrors]}
    downloads -= {"", "github.com", host(forge)}
    for field, value in (("label", label), ("url", url)):
        if DOWNLOAD_MIRROR_HOST.search(value) or any(h in value.lower() for h in downloads):
            out.append(f"{runner_id}: source.{field} names the download mirror its file is kept on; name where it was shared")
    return out


def terms_problems(runner: dict) -> list[str]:
    """What is wrong with a runner's "terms" beyond the schema: the list the launcher asks players to accept."""
    terms = [t for t in as_list(runner.get("terms")) if isinstance(t, dict)]
    if not terms:
        return []
    runner_id = runner.get("id")
    out = []
    own = [i for i, t in enumerate(terms) if t.get("from") == "runner"]
    if own != [0]:
        out.append(f"{runner_id}: terms name the runner's own licence (from \"runner\") first and only once")
    licence = runner.get("licence")
    if own and isinstance(licence, str) and not str(terms[own[0]].get("licence", "")).startswith(licence):
        out.append(f"{runner_id}: terms' runner entry does not start with its licence {licence!r}")
    names = [t.get("name") for t in terms]
    for name in sorted({n for n in names if isinstance(n, str) and names.count(n) > 1}):
        out.append(f"{runner_id}: terms name {name!r} more than once")
    linux = runner.get("linux") if isinstance(runner.get("linux"), dict) else {}
    wine = linux.get("wine") if isinstance(linux.get("wine"), dict) else {}
    fetches = bool(as_list(runner.get("fetches")) or as_list(wine.get("prefixFiles")))
    fetched = any(t.get("from") == "fetch" for t in terms)
    if fetches and not fetched:
        out.append(f"{runner_id}: the launcher fetches files for it, but its terms list none from \"fetch\"")
    if fetched and not fetches:
        out.append(f"{runner_id}: terms list a part from \"fetch\", but the launcher fetches nothing for it")
    if runner.get("install") != "source" and any(t.get("from") == "build" for t in terms):
        out.append(f"{runner_id}: terms list a part from \"build\", but it is not built from source")
    return out


def problems(path: Path, validator) -> list[str]:
    """Every problem with the catalog at `path`, each as "<runner id or path>: <message>"."""
    text = path.read_text(encoding="utf-8")
    try:
        catalog = json.loads(text)
    except ValueError as error:
        return [f"{path}: not JSON ({error})"]
    runners = catalog.get("runners") if isinstance(catalog, dict) else None
    runners = [r for r in runners if isinstance(r, dict)] if isinstance(runners, list) else []

    def name(index) -> str:
        entry = catalog["runners"][index]
        runner_id = entry.get("id") if isinstance(entry, dict) else None
        return runner_id if isinstance(runner_id, str) and runner_id else f"runners[{index}]"

    out = []
    for error in validator.iter_errors(catalog):
        where = list(error.absolute_path)
        if len(where) >= 2 and where[0] == "runners" and isinstance(where[1], int):
            field = "/".join(map(str, where[2:]))
            out.append(f"{name(where[1])}: {field + ': ' if field else ''}{error.message}")
        else:
            out.append(f"{path}: {'/'.join(map(str, where)) + ': ' if where else ''}{error.message}")

    ids = [r.get("id") for r in runners if isinstance(r.get("id"), str)]
    seen = set()
    for runner_id in ids:
        if runner_id in seen:
            out.append(f"{runner_id}: the id is used by more than one runner")
        seen.add(runner_id)
    for runner in runners:
        runner_id = runner.get("id")
        replaced_by = runner.get("replacedBy")
        if replaced_by is not None and replaced_by not in ids:
            out.append(f"{runner_id}: replacedBy names {replaced_by!r}, which is not in the list")
        if runner.get("withdrawn") is not None:
            if replaced_by is not None:
                out.append(f"{runner_id}: withdrawn is set on a replaced runner, whose replacement says where it went")
            linux_block = runner.get("linux")
            if runner.get("recommendFor") is not None or (isinstance(linux_block, dict) and linux_block.get("recommendFor")):
                out.append(f"{runner_id}: a withdrawn runner is recommended for a GPU, but it can no longer be installed")
        # a wrong type is the schema's finding; here it only must not stop the other checks
        as_text = lambda value: value if isinstance(value, str) else ""  # noqa: E731
        homes = [(as_text(runner.get("forge")).rstrip("/").lower(), as_text(runner.get("repo")).lower())]
        mirrors = runner.get("mirrors")
        for mirror in mirrors if isinstance(mirrors, list) else []:
            if not isinstance(mirror, dict) or not as_text(mirror.get("repo")):
                continue
            home = (as_text(mirror.get("forge")).rstrip("/").lower(), mirror["repo"].lower())
            if home in homes:
                where = f"{mirror.get('forge') or 'GitHub'} {mirror['repo']}"
                out.append(f"{runner_id}: the mirror {where} is " + ("the runner's own repository" if home == homes[0] else "listed twice"))
            homes.append(home)
        if runner.get("install") == "release" and not runner.get("repo") and not replaced_by and "{tag}" not in as_text(runner.get("assetUrl")):
            out.append(f"{runner_id}: a release runner that is not replaced must name a repo or an assetUrl holding {{tag}}, "
                       "or nothing can look for a newer release")
        out += source_problems(runner)
        if "fetchLists" in runner:
            pinned_files = runner.get("fileSha256") if isinstance(runner.get("fileSha256"), dict) else {}
            if not as_list(runner.get("fetches")):
                out.append(f"{runner_id}: fetchLists is set, but the launcher fetches nothing for it")
            for path in as_list(runner.get("fetchLists")):
                if isinstance(path, str) and path not in pinned_files:
                    out.append(f"{runner_id}: fetchLists names {path!r}, which fileSha256 does not pin")
        listed = lambda value: [item for item in as_list(value) if isinstance(item, dict)]  # noqa: E731
        for option in listed(runner.get("options")):
            label = option.get("label")
            if isinstance(label, str) and len(label) > SWITCH_LABEL_CHARACTERS:
                out.append(f"{runner_id}: the switch {option.get('key')!r} is labelled {label!r}, {len(label)} characters, "
                           f"over the {SWITCH_LABEL_CHARACTERS} that fit Game settings")
        for setting in listed(runner.get("settings")):
            label = setting.get("label") if isinstance(setting.get("label"), str) else ""
            choices = [c.get("label") for c in listed(setting.get("choices")) if isinstance(c.get("label"), str)]
            longest = max(choices, key=len, default="")
            if len(label) + len(longest) > SETTING_ROW_CHARACTERS:
                out.append(f"{runner_id}: the choice {setting.get('key')!r} ({label!r} with {longest!r}) is {len(label) + len(longest)} "
                           f"characters, over the {SETTING_ROW_CHARACTERS} that fit Game settings")
            named_default = DEFAULT_LABEL.match(choices[0]) if choices else None
            for wrapped in (label, named_default.group(1) if named_default else (choices[0] if choices else "")):
                word = max(WORD_BREAKS.split(wrapped), key=len, default="")
                if len(word) > SETTING_WORD_CHARACTERS:
                    out.append(f"{runner_id}: the choice {setting.get('key')!r} has the word {word!r} in {wrapped!r}, {len(word)} characters, "
                               f"over the {SETTING_WORD_CHARACTERS} that fit Game settings")
        for setting in listed(runner.get("settings")):
            if "file" not in setting:
                continue
            if any(setting.get(field) for field in ("variable", "arguments", "runnerArguments")):
                out.append(f"{runner_id}: the choice {setting.get('key')!r} sets a file key and also a variable or arguments")
            for choice in listed(setting.get("choices")):
                value = choice.get("value")
                if isinstance(value, str) and value and not TOML_VALUE.fullmatch(value):
                    out.append(f"{runner_id}: the choice {setting.get('key')!r} writes {value!r}, which is not one TOML value "
                               "(true, false, a number or a quoted string)")
        passing = [(o.get("key"), as_list(o.get("arguments")) + as_list(o.get("offArguments"))) for o in listed(runner.get("options"))]
        passing += [(s.get("key"), as_list(s.get("arguments"))) for s in listed(runner.get("settings"))]
        passing = [(key, args) for key, args in passing if args]
        for n, (key, args) in enumerate(passing[:-1]):
            if "--" in args:
                out.append(f"{runner_id}: the switch {key!r} passes \"--\" but {passing[n + 1][0]!r} passes arguments after it, "
                           "which would reach the game")

    for runner in runners:
        linux = runner.get("linux")
        if not isinstance(linux, dict):
            continue
        runner_id = runner.get("id")
        pinned = [key for key in ("releaseTag", "assetName", "assetSha256") if linux.get(key)]
        if pinned and len(pinned) != 3:
            out.append(f"{runner_id}: linux names releaseTag, assetName and assetSha256 together, or none of them")
        if pinned and runner.get("install") != "release":
            out.append(f"{runner_id}: linux pins a release asset for a runner that is not installed from one")
        if linux.get("assetUrl") and not pinned:
            out.append(f"{runner_id}: linux names an assetUrl without a Linux pin")
        support = linux.get("support")
        if support != "supported" and not linux.get("note"):
            out.append(f"{runner_id}: linux needs a note saying why it is {support}")
        if support != "supported" and linux.get("recommendFor"):
            out.append(f"{runner_id}: linux recommends a runner that is not supported there")
        mirrored = any(isinstance(m, dict) and m.get("repo") for m in as_list(runner.get("mirrors")))
        if pinned and not linux.get("assetUrl") and not runner.get("repo") and not mirrored:
            out.append(f"{runner_id}: linux pins an asset with no repo or assetUrl to download it from")
        executable = linux.get("executable")
        if isinstance(executable, str) and not is_inside(executable):
            out.append(f"{runner_id}: linux.executable {executable!r} is outside the install")
        file_sha = linux.get("fileSha256") if isinstance(linux.get("fileSha256"), dict) else {}
        for path in file_sha:
            if not is_inside(path):
                out.append(f"{runner_id}: linux.fileSha256 names {path!r}, which is outside the asset")
        wine = linux.get("wine") if isinstance(linux.get("wine"), dict) else {}
        for item in as_list(wine.get("prefixFiles")):
            to = item.get("to") if isinstance(item, dict) else None
            if isinstance(to, str) and not (is_inside(to) and "{" not in to and ":" not in to):
                out.append(f"{runner_id}: linux.wine.prefixFiles names {to!r}, which is not under the prefix's drive_c")
        for field in ("environment", "nvidiaEnvironment", "amdEnvironment"):
            for entry in as_list(wine.get(field)):
                name = entry.split("=", 1)[0] if isinstance(entry, str) else None
                if name in WINE_OWN_VARIABLES:
                    out.append(f"{runner_id}: linux.wine.{field} sets {name}, which the launcher sets for the runner's prefix")
        steps = {s.get("key") for s in as_list(runner.get("setup")) if isinstance(s, dict) and isinstance(s.get("key"), str)}
        for key in as_list(wine.get("skipSetup")):
            if isinstance(key, str) and key not in steps:
                out.append(f"{runner_id}: linux skips the setup step {key!r}, which it does not have")

    for runner in runners:
        broken = runner.get("brokenVersions")
        if not isinstance(broken, list) or not broken:
            continue
        # the pin as the launcher takes it (RunnerSpec::pinnedVersion): a source build's commit, else the tag
        tag, commit = runner.get("releaseTag"), runner.get("commit")
        pin = commit[:7] if runner.get("install") == "source" and isinstance(commit, str) and commit else tag if isinstance(tag, str) else ""
        if pin and any(isinstance(v, str) and v.lower() == pin.lower() for v in broken):
            out.append(f"{runner.get('id')}: brokenVersions names the pinned version {pin!r}")
        if runner.get("replacedBy") is not None:
            out.append(f"{runner.get('id')}: brokenVersions is set on a replaced runner, which has no update to offer")

    for runner in runners:
        superseded = runner.get("supersededVersions")
        if not isinstance(superseded, list) or not superseded:
            continue
        tag, commit = runner.get("releaseTag"), runner.get("commit")
        pin = commit[:7] if runner.get("install") == "source" and isinstance(commit, str) and commit else tag if isinstance(tag, str) else ""
        if pin and any(isinstance(v, str) and v.lower() == pin.lower() for v in superseded):
            out.append(f"{runner.get('id')}: supersededVersions names the pinned version {pin!r}")

    for runner in runners:
        out += terms_problems(runner)

    canonical = runner_catalog.dumps(catalog)
    if text != canonical:
        line = next((n for n, (a, b) in enumerate(zip(text.splitlines(), canonical.splitlines()), 1) if a != b),
                    min(len(text.splitlines()), len(canonical.splitlines())) + 1)
        out.append(f"{path}: not in the canonical form runner_catalog.dumps writes (first difference at line {line}); "
                   "write it with runner_catalog.dumps")
    return out


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Check the runner catalog against its schema and rules.")
    parser.add_argument("file", nargs="?", type=Path, default=runner_catalog.CATALOG, help="the catalog to check")
    args = parser.parse_args(argv)
    try:
        from jsonschema import Draft202012Validator
    except ImportError:
        print("jsonschema is not installed, so the catalog cannot be checked: pip install jsonschema", file=sys.stderr)
        return 2
    schema = json.loads(runner_catalog.SCHEMA.read_text(encoding="utf-8"))
    found = problems(args.file, Draft202012Validator(schema))
    for problem in found:
        print(problem)
    if found:
        return 1
    print(f"ok: {len(runner_catalog.load(args.file)['runners'])} runners")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
