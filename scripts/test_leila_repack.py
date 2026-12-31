"""Tests for leila_repack.py: a made-up PE file with a table laid out as Leila's build makes it."""

from __future__ import annotations

import hashlib
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import leila_repack  # noqa: E402

BASE = 0x140000000
TEXT_VA, RDATA_VA = 0x1000, 0x10000
TEXT_RAW, RDATA_RAW = 0x400, 0x2000
TEXT_SIZE = 0x1000


def pe(sections: list[tuple[bytes, int, bytes, int]]) -> bytes:
    """A 64-bit PE file of these (name, va, data, raw offset) sections."""
    out = bytearray(TEXT_RAW)
    out[:2] = b"MZ"
    struct.pack_into("<I", out, 0x3C, 0x40)
    out[0x40:0x44] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", out, 0x44, 0x8664, len(sections), 0, 0, 0, 0xF0, 0x22)
    struct.pack_into("<H", out, 0x58, 0x20B)
    struct.pack_into("<Q", out, 0x58 + 24, BASE)
    at = 0x58 + 0xF0
    for name, va, data, raw in sections:
        out[at : at + 8] = name.ljust(8, b"\0")
        struct.pack_into("<IIII", out, at + 8, len(data), va, len(data), raw)
        at += 40
    for _, _, data, raw in sections:
        if len(out) < raw:
            out.extend(b"\0" * (raw - len(out)))
        out[raw : raw + len(data)] = data
    return bytes(out)


def engine_exe() -> bytes:
    return pe([(b".text", 0x1000, b"\xc3" * 16, TEXT_RAW)])


def leila(files: dict[str, bytes], *, referenced: bool = True, shuffle: bool = False, dangling: bool = False) -> bytes:
    """A launcher whose .rdata holds these files, their names and the table, and whose .text loads it."""
    rdata = bytearray(b"\xff" * 64)
    places = {}
    for name, content in files.items():
        name_at = len(rdata)
        rdata += name.encode()
        rdata += b"\0" * (-len(rdata) % 16)
        bytes_at = len(rdata)
        rdata += content
        rdata += b"\0" * (-len(rdata) % 16)
        places[name] = (name_at, bytes_at)
    rdata += b"\xff" * (-len(rdata) % 8 + 32)
    table = len(rdata)
    names = sorted(files)
    if shuffle:
        names.reverse()
    for name in names:
        name_at, bytes_at = places[name]
        size = len(files[name]) + (1 << 30 if dangling and name == "engine.txt" else 0)
        rdata += struct.pack("<QQQQ", BASE + RDATA_VA + name_at, len(name), BASE + RDATA_VA + bytes_at, size)
    rdata += b"\xff" * 32
    text = bytearray(b"\x90" * TEXT_SIZE)
    if referenced:
        at = 0x100
        disp = (RDATA_VA + table) - (TEXT_VA + at + 7)
        text[at : at + 7] = b"\x48\x8d\x0d" + struct.pack("<i", disp)
    return pe([(b".text", TEXT_VA, bytes(text), TEXT_RAW), (b".rdata", RDATA_VA, bytes(rdata), RDATA_RAW)])


def release(tag: str = "v2.5.1") -> dict[str, bytes]:
    exe = engine_exe()
    version = tag.lstrip("v")
    return {
        "D3D12/D3D12Core.dll": b"agility",
        "LICENSE.txt": b"GPL",
        "engine.txt": f"leila\nleila-{version}-{hashlib.sha256(exe).hexdigest()[:8]}\nk6-b27-0\n".encode(),
        "leila.exe": exe,
        "shader-replace/0011.compute.dxil": b"DXBC",
    }


class Repack(unittest.TestCase):
    def setUp(self) -> None:
        self.dir = Path(tempfile.mkdtemp())

    def write(self, data: bytes) -> Path:
        path = self.dir / "leila.exe"
        path.write_bytes(data)
        return path

    def test_every_embedded_file_goes_into_the_zip_unchanged(self) -> None:
        files = release()
        target, found = leila_repack.repack(self.write(leila(files)), "v2.5.1", self.dir / "out")
        self.assertEqual(target.name, "Leila-v2.5.1-xsemu.zip")
        self.assertEqual([f.name for f in found], sorted(files))
        with zipfile.ZipFile(target) as z:
            self.assertEqual(sorted(z.namelist()), sorted([*files, "RTX40MFG-UI.ini", "XSEMU-PACKAGE.txt"]))
            for name, content in files.items():
                self.assertEqual(z.read(name), content)
            self.assertEqual(z.read("RTX40MFG-UI.ini"), b"[Overlay]\r\nFirstLaunchMenuShown=1\r\n")
            self.assertIn(b"Leila v2.5.1", z.read("XSEMU-PACKAGE.txt"))

    def test_the_zip_is_the_same_every_time(self) -> None:
        exe = self.write(leila(release()))
        one, _ = leila_repack.repack(exe, "v2.5.1", self.dir / "one")
        two, _ = leila_repack.repack(exe, "v2.5.1", self.dir / "two")
        self.assertEqual(leila_repack.sha256(one), leila_repack.sha256(two))

    def test_another_releases_exe_is_refused(self) -> None:
        with self.assertRaisesRegex(leila_repack.RepackError, "not leila-2.5.2"):
            leila_repack.repack(self.write(leila(release("v2.5.1"))), "v2.5.2", self.dir / "out")

    def test_an_engine_txt_naming_another_engine_is_refused(self) -> None:
        files = release()
        files["engine.txt"] = b"leila\nleila-2.5.1-00000000\n"
        with self.assertRaisesRegex(leila_repack.RepackError, "names an engine build"):
            leila_repack.repack(self.write(leila(files)), "v2.5.1", self.dir / "out")

    def test_a_table_no_code_loads_is_not_taken(self) -> None:
        with self.assertRaisesRegex(leila_repack.RepackError, "used by the program's code"):
            leila_repack.read_table(leila(release(), referenced=False))

    def test_a_table_out_of_order_is_refused(self) -> None:
        with self.assertRaisesRegex(leila_repack.RepackError, "sorted order"):
            leila_repack.read_table(leila(release(), shuffle=True))

    def test_a_file_past_the_end_of_its_section_is_refused(self) -> None:
        with self.assertRaisesRegex(leila_repack.RepackError, "used by the program's code"):
            leila_repack.read_table(leila(release(), dangling=True))

    def test_a_truncated_launcher_is_refused(self) -> None:
        data = leila(release())
        with self.assertRaisesRegex(leila_repack.RepackError, "truncated"):
            leila_repack.read_table(data[: len(data) - 40])

    def test_a_launcher_without_the_engine_is_refused(self) -> None:
        files = release()
        del files["leila.exe"]
        with self.assertRaisesRegex(leila_repack.RepackError, "names leila.exe"):
            leila_repack.read_table(leila(files))

    def test_an_engine_that_is_not_a_program_is_refused(self) -> None:
        files = release()
        files["leila.exe"] = b"not a program"
        files["engine.txt"] = b"leila\nleila-2.5.1\n"
        with self.assertRaisesRegex(leila_repack.RepackError, "embedded leila.exe is not a PE file"):
            leila_repack.repack(self.write(leila(files)), "v2.5.1", self.dir / "out")

    def test_the_command_line_prints_the_pins(self) -> None:
        exe = self.write(leila(release()))
        from contextlib import redirect_stdout
        from io import StringIO

        out = StringIO()
        with redirect_stdout(out):
            self.assertEqual(leila_repack.main([str(exe), "v2.5.1", str(self.dir / "out")]), 0)
        self.assertIn("Leila-v2.5.1-xsemu.zip", out.getvalue())
        self.assertIn(hashlib.sha256(engine_exe()).hexdigest(), out.getvalue())


if __name__ == "__main__":
    unittest.main()
