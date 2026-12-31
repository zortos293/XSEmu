r"""Re-pack a Leila release for the launcher: leila.exe in, Leila-<tag>-xsemu.zip out.

Leila's only release asset is its own launcher, leila.exe, which carries the engine inside it: its
build (Launcher/src-tauri/build.rs) compiles every file of the engine folder into the program with
include_bytes!, listed in one table of (name, bytes) pairs, and the launcher writes them out into
<its install>\engines\<build>\ when it runs (Launcher/src-tauri/src/engine.rs). The runner catalog
cannot install from that, so XSEmu hosts a zip of those files on the community mirror (its R2 bucket,
leila/<tag>/), byte for byte as the launcher writes them.

This reads the table out of the PE file as data, without running anything, and checks it:

  * the table is found once: a run of (name pointer, name length, bytes pointer, bytes length)
    entries whose names are plain relative paths, one of them leila.exe, with no such entry on
    either side, whose start the program's code loads (a RIP-relative lea or mov in .text);
  * the names are unique and in the order build.rs sorts them, and every byte range lies inside one
    section's file data;
  * engine.txt says "leila" and the version of the tag, with the start of the SHA-256 of the
    embedded leila.exe, and that leila.exe is a 64-bit PE program.

The zip holds those files at its root, plus RTX40MFG-UI.ini as engine.rs writes it beside them, plus
XSEMU-PACKAGE.txt saying what the zip is. After writing it, every member is read back and compared
with its bytes in leila.exe.

usage: python3 scripts/leila_repack.py <leila.exe> <tag> <out folder>
       (prints the zip's name, size and SHA-256, and the SHA-256 of the engine's leila.exe)
"""

from __future__ import annotations

import argparse
import hashlib
import re
import struct
import sys
import zipfile
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

ENTRY = 32
NAME = re.compile(r"[A-Za-z0-9_.+\-]+(/[A-Za-z0-9_.+\-]+)*")
MARK = "engine.txt"
ENGINE = "leila.exe"
MFG_SETTINGS = ("RTX40MFG-UI.ini", b"[Overlay]\r\nFirstLaunchMenuShown=1\r\n")
STAMP = (2026, 1, 1, 0, 0, 0)
LOAD = re.compile(rb"[\x48\x4c][\x8b\x8d][\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", re.DOTALL)


class RepackError(Exception):
    pass


@dataclass(frozen=True)
class Section:
    name: str
    va: int
    size: int
    raw: int
    raw_size: int


@dataclass(frozen=True)
class Embedded:
    name: str
    offset: int
    size: int


class Image:
    def __init__(self, data: bytes) -> None:
        self.data = data
        if data[:2] != b"MZ":
            raise RepackError("not a PE file (no MZ)")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe : pe + 4] != b"PE\0\0":
            raise RepackError("not a PE file (no PE signature)")
        count = struct.unpack_from("<H", data, pe + 6)[0]
        optional = struct.unpack_from("<H", data, pe + 20)[0]
        if struct.unpack_from("<H", data, pe + 24)[0] != 0x20B:
            raise RepackError("not a 64-bit PE file")
        self.base = struct.unpack_from("<Q", data, pe + 24 + 24)[0]
        at = pe + 24 + optional
        self.sections = []
        for _ in range(count):
            name = data[at : at + 8].rstrip(b"\0").decode("ascii", "replace")
            size, va, raw_size, raw = struct.unpack_from("<IIII", data, at + 8)
            if raw + raw_size > len(data):
                raise RepackError(f"the file is truncated: its section {name} runs past its end")
            self.sections.append(Section(name, va, size, raw, raw_size))
            at += 40

    def offset(self, address: int, length: int) -> int | None:
        """The file offset of [address, address + length) when it lies in one section's file data."""
        rva = address - self.base
        for s in self.sections:
            if s.va <= rva and rva + length <= s.va + min(s.size, s.raw_size):
                return s.raw + rva - s.va
        return None

    def address(self, offset: int) -> int | None:
        for s in self.sections:
            if s.raw <= offset < s.raw + s.raw_size:
                return self.base + s.va + offset - s.raw
        return None


def _entry(image: Image, at: int) -> Embedded | None:
    if at < 0 or at + ENTRY > len(image.data):
        return None
    name_at, name_len, bytes_at, bytes_len = struct.unpack_from("<QQQQ", image.data, at)
    if not 0 < name_len <= 260:
        return None
    name_off = image.offset(name_at, name_len)
    bytes_off = image.offset(bytes_at, bytes_len) if bytes_len else 0
    if name_off is None or bytes_off is None:
        return None
    try:
        name = image.data[name_off : name_off + name_len].decode("ascii")
    except UnicodeDecodeError:
        return None
    if not NAME.fullmatch(name) or ".." in PurePosixPath(name).parts:
        return None
    return Embedded(name, bytes_off, bytes_len)


def _referenced(image: Image, offset: int) -> bool:
    """Whether code takes the address at this file offset, by a RIP-relative lea or mov."""
    target = image.address(offset)
    for s in image.sections:
        if s.name != ".text":
            continue
        text = image.data[s.raw : s.raw + min(s.size, s.raw_size)]
        for m in LOAD.finditer(text):
            at = m.start()
            if image.base + s.va + at + 7 + struct.unpack_from("<i", text, at + 3)[0] == target:
                return True
    return False


def read_table(data: bytes) -> list[Embedded]:
    """The engine's files as leila.exe lists them, checked as the module docstring says."""
    image = Image(data)
    tables: dict[int, list[Embedded]] = {}
    name = ENGINE.encode()
    for hit in re.finditer(re.escape(name), data):
        address = image.address(hit.start())
        if address is None:
            continue
        for ref in re.finditer(re.escape(struct.pack("<QQ", address, len(name))), data):
            if ref.start() % 8:
                continue
            start = ref.start()
            while _entry(image, start - ENTRY):
                start -= ENTRY
            if start in tables:
                continue
            files = []
            at = start
            while (found := _entry(image, at)) is not None:
                files.append(found)
                at += ENTRY
            tables[start] = files
    named = [(start, files) for start, files in tables.items() if _referenced(image, start)]
    if not named:
        raise RepackError(f"no table of embedded files that names {ENGINE} is used by the program's code")
    if len(named) > 1:
        raise RepackError("more than one table of embedded files was found")
    files = named[0][1]
    names = [f.name for f in files]
    if len(set(names)) != len(names):
        raise RepackError("the table names a file twice")
    if names != sorted(names):
        raise RepackError("the table is not in build.rs's sorted order")
    return files


def version_of(tag: str) -> str:
    return tag[1:] if tag[:1] in "vV" else tag


def check(data: bytes, files: list[Embedded], tag: str) -> None:
    by_name = {f.name: f for f in files}
    for needed in (MARK, ENGINE):
        if needed not in by_name:
            raise RepackError(f"the table has no {needed}")
    mark = by_name[MARK]
    lines = data[mark.offset : mark.offset + mark.size].decode("ascii", "replace").splitlines()
    if len(lines) < 2 or lines[0].strip() != "leila":
        raise RepackError(f"{MARK} does not name leila")
    version = version_of(tag)
    if not re.fullmatch(rf"leila-{re.escape(version)}(-[0-9a-f]+)?", lines[1].strip()):
        raise RepackError(f"{MARK} names {lines[1].strip()!r}, not leila-{version}")
    engine = by_name[ENGINE]
    named = lines[1].strip()[len(f"leila-{version}-"):]
    if named and not hashlib.sha256(data[engine.offset : engine.offset + engine.size]).hexdigest().startswith(named):
        raise RepackError(f"{MARK} names an engine build {named}, not the embedded {ENGINE}")
    try:
        Image(data[engine.offset : engine.offset + engine.size])
    except RepackError as e:
        raise RepackError(f"the embedded {ENGINE} is {e}") from None
    if MFG_SETTINGS[0] in by_name:
        raise RepackError(f"the table already has {MFG_SETTINGS[0]}")


def package_text(tag: str, exe_sha256: str, exe_size: int, files: list[Embedded]) -> str:
    total = sum(f.size for f in files)
    return (
        f"XSEmu's package of Leila {tag} (https://github.com/tshadofr/Leila/releases/tag/{tag}).\n"
        "\n"
        f"Leila's release asset is leila.exe ({exe_size} bytes, SHA-256 {exe_sha256}), its own launcher,\n"
        f"which carries its engine inside it. These are the {len(files)} files of that engine ({total} bytes),\n"
        "read out of leila.exe as data and unchanged, laid out as its launcher writes them into its\n"
        "engines folder, with the RTX40MFG-UI.ini it writes beside them. Leila's launcher itself is not\n"
        "here: XSEmu starts the engine, leila.exe, on its own.\n"
        "\n"
        "Made with scripts/leila_repack.py in the XSEmu repository. Leila is GPL-3.0-or-later\n"
        "(LICENSE.txt); its source for this release is Leila-" + tag + "-source.zip beside this zip.\n"
    )


def repack(exe: Path, tag: str, out: Path) -> tuple[Path, list[Embedded]]:
    data = exe.read_bytes()
    files = read_table(data)
    check(data, files, tag)
    out.mkdir(parents=True, exist_ok=True)
    target = out / f"Leila-{tag}-xsemu.zip"
    members = [(f.name, data[f.offset : f.offset + f.size]) for f in files]
    members.append(MFG_SETTINGS)
    exe_sha = hashlib.sha256(data).hexdigest()
    members.append(("XSEMU-PACKAGE.txt", package_text(tag, exe_sha, len(data), files).encode()))
    members.sort()
    partial = target.with_name(target.name + ".part")
    with zipfile.ZipFile(partial, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, content in members:
            info = zipfile.ZipInfo(name, STAMP)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            z.writestr(info, content, compresslevel=9)
    with zipfile.ZipFile(partial) as z:
        if sorted(z.namelist()) != [name for name, _ in members]:
            raise RepackError("the zip's members are not the files written")
        for f in files:
            if z.read(f.name) != data[f.offset : f.offset + f.size]:
                raise RepackError(f"{f.name} in the zip is not its bytes in leila.exe")
    partial.replace(target)
    return target, files


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("exe", type=Path, help="Leila's release asset, leila.exe")
    parser.add_argument("tag", help="its release tag, such as v2.5.1")
    parser.add_argument("out", type=Path, help="the folder the zip goes into")
    args = parser.parse_args(argv)
    try:
        target, files = repack(args.exe, args.tag, args.out)
    except RepackError as e:
        print(f"leila_repack: {e}", file=sys.stderr)
        return 1
    data = args.exe.read_bytes()
    engine = next(f for f in files if f.name == ENGINE)
    print(f"files      {len(files)} from {args.exe.name} ({len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()})")
    print(f"zip        {target.name}")
    print(f"size       {target.stat().st_size}")
    print(f"sha256     {sha256(target)}")
    print(f"{ENGINE}  {hashlib.sha256(data[engine.offset : engine.offset + engine.size]).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
