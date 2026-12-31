"""Tests for scripts/check_runner_catalog.py: the real catalog passes, and each kind of broken entry is
refused with the runner it is in named."""

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import check_runner_catalog  # noqa: E402
import runner_catalog  # noqa: E402

try:
    import jsonschema  # noqa: F401
    HAVE_JSONSCHEMA = True
except ImportError:
    HAVE_JSONSCHEMA = False

NEEDS_JSONSCHEMA = "jsonschema is not installed (CI installs it; locally: pip install jsonschema==4.23.0)"


def run(text: str) -> tuple[int, str]:
    """check_runner_catalog's exit code and output for a catalog file holding `text`."""
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / "catalog.json"
        path.write_text(text, encoding="utf-8")
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = check_runner_catalog.main([str(path)])
        return code, out.getvalue()


def edited(change) -> str:
    """The real catalog with `change` applied to it, in canonical form."""
    catalog = runner_catalog.load()
    change(catalog)
    return runner_catalog.dumps(catalog)


def runner(catalog: dict, runner_id: str) -> dict:
    return next(r for r in catalog["runners"] if r["id"] == runner_id)


@unittest.skipUnless(HAVE_JSONSCHEMA, NEEDS_JSONSCHEMA)
class Check(unittest.TestCase):
    def assertRefused(self, text: str, runner_id: str, words: str):
        code, out = run(text)
        self.assertEqual(code, 1, out)
        self.assertTrue(any(line.startswith(runner_id + ": ") and words in line for line in out.splitlines()), out)

    def test_the_real_catalog_passes(self):
        code, out = run(runner_catalog.CATALOG.read_text(encoding="utf-8"))
        self.assertEqual(code, 0, out)
        self.assertEqual(out, f"ok: {len(runner_catalog.load()['runners'])} runners\n")

    def test_a_duplicate_id_is_refused(self):
        def twice(catalog):
            catalog["runners"].append(dict(runner(catalog, "sandbar")))
        self.assertRefused(edited(twice), "sandbar", "more than one runner")

    def test_a_sha256_that_is_not_hex_is_refused(self):
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(assetSha256="zz" * 32)), "sandbar", "assetSha256")

    def test_a_sha256_inside_the_asset_that_is_too_short_is_refused(self):
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(fileSha256={"victory.exe": "ab"})),
                           "sandbar", "fileSha256")

    def test_a_plain_http_url_is_refused(self):
        self.assertRefused(edited(lambda c: runner(c, "larp").update(
            assetUrl="http://files.example.org/larp/{tag}/larp-win64-xsemu.zip")), "larp", "assetUrl")

    def test_an_asset_url_without_a_tag_is_fine(self):
        code, out = run(edited(lambda c: runner(c, "larp-amd").update(
            assetUrl="https://files.example.org/larp-amd/4.2/larp-amd-fix-4.2.zip")))
        self.assertEqual(code, 0, out)

    def test_an_unknown_install_is_refused(self):
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(install="custom")), "sandbar", "install")

    def test_a_file_not_in_canonical_form_is_refused(self):
        code, out = run(json.dumps(runner_catalog.load(), indent=4) + "\n")
        self.assertEqual(code, 1, out)
        self.assertIn("canonical form", out)

    def test_replaced_by_a_runner_not_in_the_list_is_refused(self):
        self.assertRefused(edited(lambda c: runner(c, "larp-amd").update(replacedBy="nobody")), "larp-amd", "nobody")

    def test_a_withdrawn_runner_is_neither_replaced_nor_recommended(self):
        withdrawn = "Removed from its home; it can no longer be installed."
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(withdrawn=withdrawn, replacedBy="darner")), "sandbar", "replaced runner")
        self.assertRefused(edited(lambda c: runner(c, "darner").update(withdrawn=withdrawn)), "darner", "recommended for a GPU")
        def linux_recommended(catalog):
            runner(catalog, "larp-community")["linux"]["recommendFor"] = ["nvidia"]
        self.assertRefused(edited(linux_recommended), "larp-community", "recommended for a GPU")
        def withdrawn_sandbar(catalog):
            runner(catalog, "sandbar")["withdrawn"] = withdrawn
            for key in ("recommendFor", "recommendWhy"):
                runner(catalog, "sandbar").pop(key, None)
        code, out = run(edited(withdrawn_sandbar))
        self.assertEqual(code, 0, out)

    def test_carry_settings_may_name_a_runner_that_left_the_list(self):
        def carry(from_runner):
            return edited(lambda c: runner(c, "sandbar").update(carrySettings=[
                {"fromRunner": from_runner, "fromFile": "victory-settings.txt", "toFile": "sandbar-settings.txt",
                 "oldPrefix": "VICTORY_", "newPrefix": "VICTORY_"}]))

        code, out = run(carry("gone-runner"))
        self.assertEqual(code, 0, out)
        self.assertRefused(carry("Not An Id"), "sandbar", "fromRunner")

    def test_a_path_the_launcher_writes_outside_the_runners_folders_is_refused(self):
        self.assertRefused(edited(lambda c: runner(c, "victory-lite").update(configFile="{runnerDir}/../../Startup/x.cmd")), "victory-lite", "configFile")
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(cacheDir="{gameDir}/cache")), "sandbar", "cacheDir")
        self.assertRefused(edited(lambda c: runner(c, "victory-lite")["configPaths"][0].update(value="C:/Windows", create=True)),
                           "victory-lite", "configPaths")
        self.assertRefused(edited(lambda c: runner(c, "victory-lite")["configPaths"][0].update(create=True)), "victory-lite", "configPaths")
        self.assertRefused(edited(lambda c: runner(c, "victory-lite")["configPaths"][0].update(key="x\n[run]")), "victory-lite", "configPaths")

    def test_a_choice_in_the_runners_own_file_stays_in_its_folders_and_writes_one_toml_value(self):
        def file_setting(**fields):
            setting = {"key": "motionBlur", "label": "Motion blur", "category": "graphics", "file": "{runnerDir}/lmb.toml",
                       "fileKey": "graphics.motion_blur",
                       "choices": [{"label": "Default (on)", "value": ""}, {"label": "Off", "value": "false"},
                                   {"label": "High", "value": '"high"'}, {"label": "Half", "value": "0.5"}]}
            setting.update(fields)
            setting = {key: value for key, value in setting.items() if value is not None}
            return edited(lambda c: runner(c, "sandbar").setdefault("settings", []).append(setting))

        code, out = run(file_setting())
        self.assertEqual(code, 0, out)
        self.assertRefused(file_setting(file="{runnerDir}/../other/lmb.toml"), "sandbar", "file")
        self.assertRefused(file_setting(file="{gameDir}/lmb.toml"), "sandbar", "file")
        self.assertRefused(file_setting(fileKey="motion_blur"), "sandbar", "fileKey")
        self.assertRefused(file_setting(fileKey=None), "sandbar", "fileKey")
        self.assertRefused(file_setting(variable="LARP_MOTION_BLUR"), "sandbar", "also a variable")
        self.assertRefused(file_setting(choices=[{"label": "Default", "value": ""}, {"label": "High", "value": "high"}]),
                           "sandbar", "not one TOML value")
        self.assertRefused(file_setting(choices=[{"label": "Default", "value": ""}, {"label": "Two", "value": "1\n[meta]"}]),
                           "sandbar", "not one TOML value")

    def test_a_row_too_long_for_the_smallest_window_is_refused(self):
        def labelled(label, longest):
            return {"key": "fits", "label": label, "category": "graphics", "variable": "SANDBAR_FITS",
                    "choices": [{"label": "Default", "value": ""}, {"label": longest, "value": "1"}]}

        def with_setting(setting):
            return edited(lambda c: runner(c, "sandbar").setdefault("settings", []).append(setting))

        def with_switch(label):
            return edited(lambda c: runner(c, "sandbar").setdefault("options", []).append(
                {"key": "fits", "label": label, "category": "graphics", "on": False, "environment": ["SANDBAR_FITS=1"]}))

        words = lambda n: ("xxxxxxxxx " * 4)[:n]  # noqa: E731
        self.assertNotIn("sandbar: the choice 'fits'", run(with_setting(labelled(words(30), "y" * 10 + " " + "y" * 3)))[1])
        self.assertRefused(with_setting(labelled(words(30), "y" * 10 + " " + "y" * 4)), "sandbar", "44 that fit")
        self.assertNotIn("sandbar: the switch 'fits'", run(with_switch("x" * 31))[1])
        self.assertRefused(with_switch("x" * 32), "sandbar", "the switch 'fits'")

    def test_a_word_too_wide_for_the_smallest_window_is_refused(self):
        def labelled(label, default="Default"):
            return edited(lambda c: runner(c, "sandbar").setdefault("settings", []).append(
                {"key": "fits", "label": label, "category": "graphics", "variable": "SANDBAR_FITS",
                 "choices": [{"label": default, "value": ""}, {"label": "On", "value": "1"}]}))

        self.assertNotIn("sandbar: the choice 'fits'", run(labelled("Full-detail reflection", "Default (F10's)"))[1])
        self.assertRefused(labelled("Raw reflections"), "sandbar", "the word 'reflections'")
        self.assertRefused(labelled("Raw RT", "Default (bindings.ini's)"), "sandbar", "the word \"bindings.ini's\"")

    def test_mods_name_a_way_to_load_them_and_plugins_stay_in_the_runners_folders(self):
        def plugins_into(into):
            return edited(lambda c: runner(c, "darner").update(mods={"plugins": {"into": into, "extensions": ["dll"]}}))

        self.assertRefused(plugins_into("{gameDir}/mods"), "darner", "mods/plugins/into")
        self.assertRefused(plugins_into("{runnerDir}/../elsewhere"), "darner", "mods/plugins/into")
        self.assertRefused(edited(lambda c: runner(c, "darner").update(mods={"note": "nothing"})), "darner", "mods")
        self.assertRefused(edited(lambda c: runner(c, "darner").update(mods={"gameFiles": "overlay"})), "darner", "mods/gameFiles")
        self.assertRefused(
            edited(lambda c: runner(c, "darner").update(mods={"plugins": {"into": "{runnerDir}/mods", "extensions": [".dll"]}})),
            "darner", "mods/plugins/extensions")

    def test_a_fetch_names_its_archive_with_its_member_and_stays_in_the_package(self):
        def first_fetch(**change):
            def edit(c):
                fetch = runner(c, "clancy")["fetches"][0]
                fetch.update(change)
                for key in [k for k, v in change.items() if v is None]:
                    del fetch[key]
            return edited(edit)

        self.assertRefused(first_fetch(archiveSha256=None), "clancy", "fetches/0")
        self.assertRefused(first_fetch(member=None), "clancy", "fetches/0")
        self.assertRefused(first_fetch(member="../D3D12Core.dll"), "clancy", "fetches/0/member")
        self.assertRefused(first_fetch(to="../../Startup/x.dll"), "clancy", "fetches/0/to")
        self.assertRefused(first_fetch(url="http://example.org/x.nupkg"), "clancy", "fetches/0/url")

    def test_fetch_lists_name_pinned_files_of_a_runner_with_fetches(self):
        def lists(*paths):
            return edited(lambda c: runner(c, "vodka-rdna").update(fetchLists=list(paths)))

        code, out = run(lists("scripts/get-runtimes.ps1"))
        self.assertEqual(code, 0, out)
        self.assertRefused(lists("scripts/other.txt"), "vodka-rdna", "fileSha256 does not pin")
        self.assertRefused(lists(), "vodka-rdna", "fetchLists")

        def no_fetches(c):
            r = runner(c, "vodka-rdna")
            del r["fetches"]
            r["terms"] = [t for t in r["terms"] if t["from"] != "fetch"]
            del r["linux"]["wine"]["prefixFiles"]
        self.assertRefused(edited(no_fetches), "vodka-rdna", "fetches nothing")

    def test_every_runner_lists_the_terms_it_comes_under(self):
        def terms(runner_id, change):
            return edited(lambda c: change(runner(c, runner_id)["terms"]))

        self.assertRefused(edited(lambda c: runner(c, "sandbar").pop("terms")), "sandbar", "'terms' is a required property")
        self.assertRefused(terms("sandbar", lambda t: t.clear()), "sandbar", "terms")
        self.assertRefused(terms("sandbar", lambda t: t[1].pop("url")), "sandbar", "terms/1")
        self.assertRefused(terms("sandbar", lambda t: t[1].update(url="http://example.org/LICENSE")), "sandbar", "terms/1/url")
        self.assertRefused(terms("sandbar", lambda t: t[1].update(**{"from": "somewhere"})), "sandbar", "terms/1/from")
        # an unknown licence has no text to link to
        self.assertRefused(terms("larp", lambda t: next(x for x in t if x["licence"] == "unknown").update(url="https://example.org/")),
                           "larp", "terms/")
        self.assertRefused(terms("sandbar", lambda t: t.reverse()), "sandbar", "own licence")
        self.assertRefused(terms("sandbar", lambda t: t.append(dict(t[0]))), "sandbar", "own licence")
        self.assertRefused(terms("sandbar", lambda t: t[0].update(licence="MIT")), "sandbar", "does not start with its licence 'GPL-3.0-or-later'")
        self.assertRefused(terms("sandbar", lambda t: t.append(dict(t[1]))), "sandbar", "more than once")
        self.assertRefused(terms("clancy", lambda t: [x.update(**{"from": "package"}) for x in t if x["from"] == "fetch"]),
                           "clancy", "fetches files for it")
        self.assertRefused(terms("sandbar", lambda t: t[1].update(**{"from": "fetch"})), "sandbar", "fetches nothing for it")
        self.assertRefused(terms("sandbar", lambda t: t[1].update(**{"from": "build"})), "sandbar", "not built from source")
        # a Linux prefix file is fetched too
        self.assertRefused(terms("larp", lambda t: [x.update(**{"from": "package"}) for x in t if x["from"] == "fetch"]),
                           "larp", "fetches files for it")

    def test_broken_versions_never_name_the_pin_and_caches_to_clear_stay_in_the_runners_folders(self):
        self.assertRefused(edited(lambda c: runner(c, "larp")["brokenVersions"].append(runner(c, "larp")["releaseTag"])), "larp", "pinned version")
        self.assertRefused(edited(lambda c: runner(c, "larp-amd")["supersededVersions"].append(runner(c, "larp-amd")["releaseTag"].upper())),
                           "larp-amd", "supersededVersions names the pinned version")
        self.assertRefused(edited(lambda c: runner(c, "larp").update(brokenVersions=[""])), "larp", "brokenVersions")
        self.assertRefused(edited(lambda c: runner(c, "larp")["clearOnVersionChange"].append("{runnerDir}/../NVIDIA/DXCache")),
                           "larp", "clearOnVersionChange")
        self.assertRefused(edited(lambda c: runner(c, "larp")["clearOnVersionChange"].append("C:/Users")), "larp", "clearOnVersionChange")
        self.assertRefused(edited(lambda c: runner(c, "larp")["clearOnVersionChange"].append("{runnerDir}/.")), "larp", "clearOnVersionChange")
        self.assertRefused(edited(lambda c: runner(c, "larp")["clearOnVersionChange"].append("{installDir}/")), "larp", "clearOnVersionChange")
        for spelling in ("{runnerDir}/CACHES~1", "{runnerDir}/app::$INDEX_ALLOCATION", "{runnerDir}/app.", "{runnerDir}/cache/ x"):
            self.assertRefused(edited(lambda c: runner(c, "larp")["clearOnVersionChange"].append(spelling)), "larp", "clearOnVersionChange")
        self.assertRefused(edited(lambda c: runner(c, "larp-amd").update(replacedBy="larp", brokenVersions=["v0.0.1"])), "larp-amd", "replaced runner")

    def test_a_source_builds_pin_is_its_commit_not_a_tag_it_also_names(self):
        def both(catalog, broken):
            lite = runner(catalog, "victory-lite")
            lite.update(releaseTag="v9.9.9", brokenVersions=[broken(lite)])
        code, out = run(edited(lambda c: both(c, lambda r: "v9.9.9")))
        self.assertEqual(code, 0, out)
        self.assertRefused(edited(lambda c: both(c, lambda r: r["commit"][:7])), "victory-lite", "pinned version")

    def test_the_launchers_own_ids_are_refused(self):
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(id="xsemu")), "xsemu", "id")
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(id="custom-0123456789abcdef0123")), "custom-0123456789abcdef0123", "id")

    def test_a_release_runner_without_a_repo_is_refused_unless_it_is_replaced(self):
        def unhosted(catalog):
            del runner(catalog, "darner")["forge"], runner(catalog, "darner")["repo"]
        self.assertRefused(edited(unhosted), "darner", "must name a repo")
        def replaced(catalog):
            runner(catalog, "larp-amd")["replacedBy"] = "larp"
            runner(catalog, "larp-amd")["source"] = {"kind": "fluxer", "label": "Fluxer"}
            runner(catalog, "larp-amd").pop("withdrawn", None)
            del runner(catalog, "larp-amd")["repo"], runner(catalog, "larp-amd")["brokenVersions"]
        code, out = run(edited(replaced))
        self.assertEqual(code, 0, out)

    def test_a_release_runner_without_a_repo_passes_when_a_mirror_index_lists_its_versions(self):
        def indexed(catalog):
            darner = runner(catalog, "darner")
            del darner["forge"], darner["repo"]
            darner.pop("mirrors", None)
            darner["assetUrl"] = "https://files.example.org/darner/{tag}/darner.exe"
        code, out = run(edited(indexed))
        self.assertEqual(code, 0, out)
        def fixed(catalog):
            indexed(catalog)
            runner(catalog, "darner")["assetUrl"] = "https://files.example.org/darner/v1/darner.exe"
        self.assertRefused(edited(fixed), "darner", "must name a repo")

    def test_every_runner_says_where_it_comes_from(self):
        self.assertRefused(edited(lambda c: runner(c, "sandbar").pop("source")), "sandbar", "'source' is a required property")
        self.assertRefused(edited(lambda c: runner(c, "sandbar")["source"].update(kind="forum")), "sandbar", "source/kind")
        self.assertRefused(edited(lambda c: runner(c, "sandbar")["source"].update(url="http://github.com/SandBar-developer/VIctory-SandBar")),
                           "sandbar", "source/url")
        self.assertRefused(edited(lambda c: runner(c, "sandbar")["source"].pop("label")), "sandbar", "'label' is a required property")

    def test_a_github_source_is_exactly_a_runner_whose_repo_is_on_github(self):
        self.assertRefused(edited(lambda c: runner(c, "sandbar").update(source={"kind": "fluxer", "label": "Fluxer"})),
                           "sandbar", "its repo is on GitHub")
        self.assertRefused(edited(lambda c: runner(c, "larp").update(source={"kind": "github", "label": "GitHub"})),
                           "larp", "only a runner whose repo is on GitHub")
        # a repo on another forge is not GitHub's
        self.assertRefused(edited(lambda c: runner(c, "darner").update(source={"kind": "github", "label": "GitHub"})),
                           "darner", "only a runner whose repo is on GitHub")
        self.assertRefused(edited(lambda c: runner(c, "sandbar")["source"].update(label="Github")), "sandbar", "'GitHub'")
        self.assertRefused(edited(lambda c: runner(c, "larp")["source"].update(label="the larp server")), "larp", "'Fluxer'")
        self.assertRefused(edited(lambda c: runner(c, "larp-gimzzy").update(source={"kind": "fluxer", "label": "GIMZZY's server"})),
                           "larp-gimzzy", "'Fluxer'")
        self.assertRefused(edited(lambda c: runner(c, "larp-gimzzy").update(source={"kind": "discord", "label": "GIMZZY's server"})),
                           "larp-gimzzy", "'Discord'")
        self.assertRefused(edited(lambda c: runner(c, "larp-gimzzy").update(source={"kind": "github", "label": "GitHub"})),
                           "larp-gimzzy", "only a runner whose repo is on GitHub")
        self.assertRefused(edited(lambda c: runner(c, "sandbar")["source"].update(url="https://github.com/someone/else")),
                           "sandbar", "not a page of its repository")
        self.assertRefused(edited(lambda c: runner(c, "sandbar")["source"].update(url="https://github.com/SandBar-developer/VIctory-SandBarX")),
                           "sandbar", "not a page of its repository")
        for page in ("https://github.com/SandBar-developer/VIctory-SandBar/releases", "https://github.com/sandbar-developer/victory-sandbar"):
            code, out = run(edited(lambda c: runner(c, "sandbar")["source"].update(url=page)))
            self.assertEqual(code, 0, out)

    def test_a_source_never_names_the_download_mirror(self):
        hosted = runner(runner_catalog.load(), "larp")["assetUrl"]
        bucket = hosted.split("/")[2]
        self.assertRefused(edited(lambda c: runner(c, "larp")["source"].update(url=hosted.replace("{tag}", "2026.12.06"))),
                           "larp", "source.url names the download mirror")
        self.assertRefused(edited(lambda c: runner(c, "larp").update(source={"kind": "website", "label": bucket})),
                           "larp", "source.label names the download mirror")
        # any host its files come from other than its forge, and XSEmu's own bucket hosts wherever they appear
        def elsewhere(catalog):
            larp = runner(catalog, "larp")
            larp["assetUrl"] = "https://files.example.org/larp/{tag}/larp-win64-xsemu.zip"
            larp["source"] = {"kind": "website", "label": "Files", "url": "https://files.example.org/larp/"}
        self.assertRefused(edited(elsewhere), "larp", "source.url names the download mirror")
        self.assertRefused(edited(lambda c: runner(c, "larp")["source"].update(url="https://files.zortos.me/larp/")),
                           "larp", "source.url names the download mirror")
        code, out = run(edited(lambda c: runner(c, "larp")["source"].update(url="https://fluxer.gg/larp")))
        self.assertEqual(code, 0, out)
        code, out = run(edited(lambda c: runner(c, "darner")["source"].update(url="https://git.gtahub.st/TrustNo1/Darner/releases")))
        self.assertEqual(code, 0, out)

    def test_arguments_after_a_switch_that_passes_the_separator_are_refused(self):
        def after(catalog):
            runner(catalog, "larp")["options"].append({"key": "late", "label": "Late", "category": "other", "on": False, "arguments": ["--late"]})
        self.assertRefused(edited(after), "larp", "passes \"--\"")
        def setting(catalog):
            runner(catalog, "larp")["settings"][0]["arguments"] = ["--fps", "{value}"]
        self.assertRefused(edited(setting), "larp", "passes \"--\"")
        def malformed(catalog):
            runner(catalog, "larp")["options"][0]["arguments"] = "--stream-budget"
            runner(catalog, "larp")["settings"] = "none"
        code, out = run(edited(malformed))
        self.assertEqual(code, 1, out)
        self.assertNotIn("Traceback", out)

    def test_every_switch_and_choice_names_a_category_from_the_list(self):
        for field in ("options", "settings"):
            def missing(catalog, field=field):
                del runner(catalog, "larp-gimzzy")[field][0]["category"]
            self.assertRefused(edited(missing), "larp-gimzzy", "'category' is a required property")

            def unknown(catalog, field=field):
                runner(catalog, "larp-gimzzy")[field][0]["category"] = "audio"
            self.assertRefused(edited(unknown), "larp-gimzzy", "'audio' is not one of")

    def test_a_mirror_is_checked_like_the_runners_own_home(self):
        def mirror(value):
            return lambda c: runner(c, "sandbar").__setitem__("mirrors", value)
        self.assertRefused(edited(mirror([{"forge": "http://git.example.org", "repo": "a/b"}])), "sandbar", "does not match")
        self.assertRefused(edited(mirror([{"repo": "not a repo"}])), "sandbar", "does not match")
        self.assertRefused(edited(mirror([{"forge": "https://git.example.org"}])), "sandbar", "mirrors/0")
        self.assertRefused(edited(mirror([{"repo": "a/b", "token": "x"}])), "sandbar", "Additional properties")
        self.assertRefused(edited(mirror([{"repo": "SandBar-developer/VIctory-SandBar"}])), "sandbar", "the runner's own repository")
        twice = {"forge": "https://git.gtahub.st/", "repo": "github/someone--VIctory-SandBar"}
        self.assertRefused(edited(mirror([twice, dict(twice, forge="https://git.gtahub.st")])), "sandbar", "listed twice")
        code, out = run(edited(mirror([{"assetUrl": "https://files.example.org/{tag}/k.zip"}, {"repo": "someone/VIctory-SandBar"}])))
        self.assertEqual(code, 0, out)
        # a wrong type is named by the schema, not a crash
        self.assertRefused(edited(mirror([{"repo": "a/b", "forge": 123}])), "sandbar", "is not of type")
        self.assertRefused(edited(mirror({"repo": "a/b"})), "sandbar", "is not of type")

    def test_a_linux_block_is_checked(self):
        def half_pin(c):
            del runner(c, "larp-community")["linux"]["assetSha256"]
        self.assertRefused(edited(half_pin), "larp-community", "together, or none of them")

        def no_note(c):
            del runner(c, "larp")["linux"]["note"]
        self.assertRefused(edited(no_note), "larp", "needs a note")

        def recommends_experimental(c):
            runner(c, "larp")["linux"]["recommendFor"] = ["nvidia"]
        self.assertRefused(edited(recommends_experimental), "larp", "not supported there")

        def skips_unknown(c):
            runner(c, "larp-community")["linux"]["wine"]["skipSetup"] = ["noSuchStep"]
        self.assertRefused(edited(skips_unknown), "larp-community", "'noSuchStep'")

        def bad_support(c):
            runner(c, "darner")["linux"]["support"] = "maybe"
        self.assertRefused(edited(bad_support), "darner", "linux/support")

        def bad_verb(c):
            runner(c, "larp")["linux"]["wine"]["winetricks"] = ["d3dcompiler_47; rm"]
        self.assertRefused(edited(bad_verb), "larp", "linux/wine/winetricks")

        def no_source(c):
            del runner(c, "larp-community")["repo"]
        self.assertRefused(edited(no_source), "larp-community", "no repo or assetUrl")

        def escaping_executable(c):
            runner(c, "larp-community")["linux"]["executable"] = "../larp.exe"
        self.assertRefused(edited(escaping_executable), "larp-community", "outside the install")

        def escaping_prefix_file(c):
            runner(c, "larp-community")["linux"]["wine"]["prefixFiles"][0]["to"] = "../outside.dll"
        self.assertRefused(edited(escaping_prefix_file), "larp-community", "not under the prefix's drive_c")

        def own_variable(c):
            runner(c, "larp-community")["linux"]["wine"]["environment"] = ["WINEPREFIX=/tmp/elsewhere"]
        self.assertRefused(edited(own_variable), "larp-community", "sets WINEPREFIX")

        def setup_not_a_list(c):
            runner(c, "larp-community")["setup"] = None
        self.assertRefused(edited(setup_not_a_list), "larp-community", "setup")

    def test_a_file_that_is_not_json_is_named(self):
        code, out = run("{")
        self.assertEqual(code, 1)
        self.assertIn("not JSON", out)


class WithoutJsonschema(unittest.TestCase):
    def test_a_missing_jsonschema_is_said_and_never_passes(self):
        with mock.patch.dict(sys.modules, {"jsonschema": None}):
            code, out = run(runner_catalog.CATALOG.read_text(encoding="utf-8"))
        self.assertEqual(code, 2)
        self.assertIn("jsonschema is not installed", out)


if __name__ == "__main__":
    unittest.main()
