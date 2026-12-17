"""Tests for the ROM/manifest/config tooling (no retail ROM required)."""

from __future__ import annotations

import struct
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

import rf3_rom  # noqa: E402


def build_fake_rom() -> bytes:
    data = bytearray(0x800)
    data[0:12] = b"RUNEFACTORY3"
    data[12:16] = b"BRFE"
    data[16:18] = b"E9"
    struct.pack_into("<I", data, 0x20, 0x200)      # arm9 offset
    struct.pack_into("<I", data, 0x24, 0x02000800)  # arm9 entry
    struct.pack_into("<I", data, 0x28, 0x02000000)  # arm9 ram
    struct.pack_into("<I", data, 0x2C, 0x100)       # arm9 size
    struct.pack_into("<I", data, 0x30, 0x300)       # arm7 offset
    struct.pack_into("<I", data, 0x34, 0x02380000)  # arm7 entry
    struct.pack_into("<I", data, 0x38, 0x02380000)  # arm7 ram
    struct.pack_into("<I", data, 0x3C, 0x80)        # arm7 size
    struct.pack_into("<I", data, 0x40, 0x0)         # fnt
    struct.pack_into("<I", data, 0x44, 0x0)
    struct.pack_into("<I", data, 0x48, 0x500)       # fat offset
    struct.pack_into("<I", data, 0x4C, 0x10)        # 2 entries
    struct.pack_into("<I", data, 0x50, 0x400)       # overlay table
    struct.pack_into("<I", data, 0x54, 0x40)        # 2 entries

    # arm9/arm7 payloads: recognisable ARM/Thumb words.
    data[0x200:0x204] = struct.pack("<I", 0xE92D4000)
    data[0x300:0x304] = struct.pack("<I", 0xE92D4000)

    # FAT stores [start, end): overlay 1 is 0x10 bytes on disk but only 8
    # bytes are loaded, proving the parser uses the RAM size.
    struct.pack_into("<II", data, 0x500, 0x600, 0x610)
    struct.pack_into("<II", data, 0x508, 0x620, 0x630)

    # Overlay 0: ARM payload, 0x10 bytes. Overlay 1: Thumb, 8 bytes.
    for index, (ram, ram_size, fat_id, start, mode) in enumerate([
        (0x02100000, 0x10, 0, 0x600, "arm"),
        (0x02100000, 0x8, 1, 0x620, "thumb"),
    ]):
        base = 0x400 + index * 32
        struct.pack_into("<8I", data, base, index, ram, ram_size, 0,
                         0, 0, fat_id, 0)
        if mode == "arm":
            payload = struct.pack("<I", 0xE92D4000) + b"\x11" * 12
        else:
            payload = struct.pack("<H", 0xB508) + b"\x22" * 6
        data[start:start + len(payload)] = payload
    return bytes(data)


class RomTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="moon-rf3-")
        self.root = Path(self.temp.name)
        self.rom_path = self.root / "fake.nds"
        self.rom_path.write_bytes(build_fake_rom())
        self.rom = rf3_rom.Rom.open(self.rom_path)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def test_header_and_overlay_table(self) -> None:
        self.assertEqual(self.rom.title, "RUNEFACTORY3")
        self.assertEqual(self.rom.game_code, "BRFE")
        self.assertEqual(len(self.rom.overlays), 2)
        first = self.rom.overlays[0]
        self.assertEqual(first.file_size, 0x10)  # end - start, not the end
        self.assertEqual(first.ram_size, 0x10)

    def test_module_size_is_ram_size(self) -> None:
        overlay = self.rom.module("ov01")
        self.assertEqual(overlay.size, 8)
        self.assertEqual(len(self.rom.overlay_bytes(1)), 8)
        self.assertEqual(self.rom.module("arm9").load_address, 0x02000000)
        self.assertEqual(self.rom.module("arm7").size, 0x80)

    def test_candidate_modules_include_overlap(self) -> None:
        candidates = self.rom.candidate_modules(0x02100000)
        self.assertEqual({m.id for m in candidates}, {"ov00", "ov01"})

    def test_extract_writes_loaded_size(self) -> None:
        out = self.root / "modules"
        written = self.rom.extract(out)
        self.assertEqual(len(written["ov01"].read_bytes()), 8)
        self.assertEqual(len(written["ov00"].read_bytes()), 16)
        self.assertEqual(len(written["arm9"].read_bytes()), 0x100)
        self.assertNotIn("ov03", written)

    def test_guess_mode(self) -> None:
        self.assertEqual(rf3_rom.guess_mode(b"\x00\xb5\x10\x47"), "thumb")
        self.assertEqual(rf3_rom.guess_mode(b"\x00\x40\x2d\xe9"), "arm")
        self.assertEqual(rf3_rom.guess_mode(b""), "arm")

    def test_manifest_round_trip(self) -> None:
        manifest = self.rom.manifest()
        modules = {entry["id"]: entry for entry in manifest["modules"]}
        self.assertEqual(modules["ov01"]["size"], "0x00000008")
        self.assertEqual(modules["ov01"]["file_size"], "0x00000010")
        parsed = {m.id: m for m in rf3_rom.modules_from_manifest(manifest)}
        self.assertEqual(parsed["ov01"].size, 8)
        self.assertEqual(parsed["ov01"].bank, "rf3_arm9_ov_01")

    def test_config_text_seeds(self) -> None:
        config = rf3_rom.config_text(self.rom.module("arm9"))
        self.assertEqual(config.count("\n[[entry_point]]"), 3)
        self.assertIn("addr = 0x02000800", config)
        self.assertIn("addr = 0x02000C94", config)
        self.assertIn("KEY1 secure area", config)

    def test_append_entry_points_is_idempotent(self) -> None:
        text = "[program]\n"
        once = rf3_rom.append_entry_points(
            text, [(0x02000100, "arm", "hit", "tier3 first hit")])
        twice = rf3_rom.append_entry_points(
            once, [(0x02000100, "arm", "hit", "tier3 first hit"),
                   (0x02000200, "thumb", "hit2", "")])
        self.assertEqual(once.count("[[entry_point]]"), 1)
        self.assertEqual(twice.count("[[entry_point]]"), 2)
        self.assertIn('kind = "runtime_confirmed"', twice)
        self.assertIn('note = "tier3 first hit"', twice)
        self.assertEqual(rf3_rom.existing_entry_points(twice),
                         {(0x02000100, "arm"), (0x02000200, "thumb")})


if __name__ == "__main__":
    unittest.main()
