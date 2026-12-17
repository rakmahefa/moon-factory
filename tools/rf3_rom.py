#!/usr/bin/env python3
"""Minimal, dependency-free Nintendo DS ROM reader for Rune Factory 3.

The tooling only needs three things from the cartridge: the two main CPU
images, the overlay table, and the FAT entries those overlays live in. Keeping
that logic in one place means ``rf3_extract.py`` (config generation) and
``heal.py`` (byte verification) always agree on offsets and hashes.
"""

from __future__ import annotations

import hashlib
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable

RF3_TITLE = "RUNEFACTORY3"
RF3_GAME_CODE = "BRFE"
RF3_SHA1 = "121b5dfdde869e828f9dfbb2f139e970bf25a8b8"
RF3_USA_SIZE = 128 * 1024 * 1024

# Overlay 3 and 15 are 0x20-byte zero-filled BSS placeholders in this build:
# they have a load address but no executable file content of their own.
NON_CODE_OVERLAYS = {3, 15}


def u16(data: bytes, offset: int) -> int:
    return struct.unpack_from("<H", data, offset)[0]


def u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def sha1_bytes(data: bytes) -> str:
    return hashlib.sha1(data).hexdigest()


def sha1_file(path: Path) -> str:
    digest = hashlib.sha1()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def guess_mode(data: bytes) -> str:
    """Best-effort ARM/Thumb entry mode for an overlay.

    RF3's overlays are compiler output. A Thumb function almost always opens
    with a push that includes LR (0xB4xx/0xB5xx) or a high-register move; ARM
    functions in this build open with one of the classic 0xE--- encodings.
    The guess is recorded in the manifest so a human (or a later heal record)
    can correct it without touching the healer.
    """
    if len(data) < 4:
        return "arm"
    half = u16(data, 0)
    word = u32(data, 0)
    if 0xB400 <= half <= 0xB5FF and (half & 0x0100):
        return "thumb"
    if (word >> 24) in {
        0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
        0xE8, 0xE9, 0xEA, 0xEB, 0xED, 0xEE, 0xEF,
    }:
        return "arm"
    if 0x4600 <= half <= 0x47FF:
        return "thumb"
    return "arm"


@dataclass(frozen=True)
class OverlayEntry:
    index: int
    ram_address: int
    ram_size: int
    bss_size: int
    sinit_start: int
    sinit_end: int
    file_id: int
    file_offset: int
    file_size: int

    @property
    def file_end(self) -> int:
        return self.file_offset + self.file_size


@dataclass
class Module:
    id: str
    kind: str            # "main" | "overlay"
    cpu: int             # 9 | 7
    load_address: int
    size: int
    entry: int | None
    mode: str
    rom_offset: int
    sha1: str
    code: bool = True
    index: int = -1
    file_id: int | None = None
    bss_size: int = 0
    sinit_start: int | None = None
    sinit_end: int | None = None
    config: str | None = None
    bank: str | None = None

    @property
    def end(self) -> int:
        return self.load_address + self.size


@dataclass
class Rom:
    path: Path
    data: bytes
    title: str
    game_code: str
    maker_code: str
    unit_code: int
    arm9_offset: int
    arm9_entry: int
    arm9_ram: int
    arm9_size: int
    arm7_offset: int
    arm7_entry: int
    arm7_ram: int
    arm7_size: int
    fnt_offset: int
    fnt_size: int
    fat_offset: int
    fat_size: int
    overlay_table_offset: int
    overlay_table_size: int
    overlays: list[OverlayEntry] = field(default_factory=list)
    modules: list[Module] = field(default_factory=list)

    @classmethod
    def open(cls, path: str | Path) -> "Rom":
        path = Path(path)
        data = path.read_bytes()
        if len(data) < 0x200:
            raise ValueError(f"{path}: too small to be a DS ROM")
        if data[0:12].rstrip(b"\0").decode("ascii", "replace") == "":
            raise ValueError(f"{path}: empty title field")
        rom = cls(
            path=path,
            data=data,
            title=data[0:12].decode("ascii", "replace").rstrip("\0 "),
            game_code=data[12:16].decode("ascii", "replace").rstrip("\0 "),
            maker_code=data[16:18].decode("ascii", "replace").rstrip("\0 "),
            unit_code=data[18],
            arm9_offset=u32(data, 0x20),
            arm9_entry=u32(data, 0x24),
            arm9_ram=u32(data, 0x28),
            arm9_size=u32(data, 0x2C),
            arm7_offset=u32(data, 0x30),
            arm7_entry=u32(data, 0x34),
            arm7_ram=u32(data, 0x38),
            arm7_size=u32(data, 0x3C),
            fnt_offset=u32(data, 0x40),
            fnt_size=u32(data, 0x44),
            fat_offset=u32(data, 0x48),
            fat_size=u32(data, 0x4C),
            overlay_table_offset=u32(data, 0x50),
            overlay_table_size=u32(data, 0x54),
        )
        rom._parse_overlays()
        rom._build_modules()
        return rom

    def fail_identity(self) -> str | None:
        if self.title != RF3_TITLE:
            return f"unexpected title {self.title!r} (want {RF3_TITLE!r})"
        if self.game_code != RF3_GAME_CODE:
            return f"unexpected game code {self.game_code!r} (want {RF3_GAME_CODE!r})"
        actual = sha1_bytes(self.data)
        if actual != RF3_SHA1:
            return f"unexpected SHA-1 {actual} (want {RF3_SHA1})"
        return None

    def _parse_overlays(self) -> None:
        count = self.overlay_table_size // 32
        fat_entries = self.fat_size // 8
        entries: list[OverlayEntry] = []
        for index in range(count):
            offset = self.overlay_table_offset + index * 32
            if offset + 32 > len(self.data):
                break
            (_overlay_id, ram_address, ram_size, bss_size, sinit_start,
             sinit_end, file_id, _reserved) = struct.unpack_from(
                "<8I", self.data, offset)
            if file_id >= fat_entries:
                raise ValueError(
                    f"overlay {index}: FAT id {file_id} outside {fat_entries} entries")
            fat_offset = self.fat_offset + file_id * 8
            # The NDS FAT stores [start, end) offsets, not [start, size).
            file_offset = u32(self.data, fat_offset)
            file_end = u32(self.data, fat_offset + 4)
            if file_end < file_offset:
                raise ValueError(
                    f"overlay {index}: FAT end 0x{file_end:X} precedes "
                    f"start 0x{file_offset:X}")
            file_size = file_end - file_offset
            if file_offset + file_size > len(self.data):
                raise ValueError(f"overlay {index}: file range outside the ROM")
            if file_size < ram_size:
                raise ValueError(
                    f"overlay {index}: FAT payload 0x{file_size:X} is smaller "
                    f"than the declared load size 0x{ram_size:X}")
            entries.append(OverlayEntry(
                index=index,
                ram_address=ram_address,
                ram_size=ram_size,
                bss_size=bss_size,
                sinit_start=sinit_start,
                sinit_end=sinit_end,
                file_id=file_id,
                file_offset=file_offset,
                file_size=file_size,
            ))
        self.overlays = entries

    def _build_modules(self) -> None:
        arm9_bytes = self.data[self.arm9_offset:self.arm9_offset + self.arm9_size]
        arm7_bytes = self.data[self.arm7_offset:self.arm7_offset + self.arm7_size]
        modules = [
            Module(
                id="arm9", kind="main", cpu=9,
                load_address=self.arm9_ram, size=self.arm9_size,
                entry=self.arm9_entry, mode="arm",
                rom_offset=self.arm9_offset, sha1=sha1_bytes(arm9_bytes),
                config="config/rf3/arm9.toml", bank="rf3_arm9_00",
            ),
            Module(
                id="arm7", kind="main", cpu=7,
                load_address=self.arm7_ram, size=self.arm7_size,
                entry=self.arm7_entry, mode="arm",
                rom_offset=self.arm7_offset, sha1=sha1_bytes(arm7_bytes),
                config="config/rf3/arm7.toml", bank="rf3_arm7_00",
            ),
        ]
        for overlay in self.overlays:
            blob = self.overlay_bytes(overlay.index)
            code = overlay.index not in NON_CODE_OVERLAYS and any(blob)
            module = Module(
                id=f"ov{overlay.index:02d}",
                kind="overlay",
                cpu=9,
                # The overlay table's RAM size is the authoritative loaded
                # image size; the FAT payload may carry trailing padding.
                load_address=overlay.ram_address,
                size=overlay.ram_size,
                entry=overlay.ram_address if code else None,
                mode=guess_mode(blob) if code else "arm",
                rom_offset=overlay.file_offset,
                sha1=sha1_bytes(blob),
                code=code,
                index=overlay.index,
                file_id=overlay.file_id,
                bss_size=overlay.bss_size,
                sinit_start=overlay.sinit_start,
                sinit_end=overlay.sinit_end,
                config=(f"config/rf3/overlays/ov{overlay.index:02d}.toml"
                        if code else None),
                bank=(f"rf3_arm9_ov_{overlay.index:02d}" if code else None),
            )
            modules.append(module)
        self.modules = modules

    def module_bytes(self, module_id: str) -> bytes:
        module = self.module(module_id)
        return self.data[module.rom_offset:module.rom_offset + module.size]

    def overlay_bytes(self, index: int) -> bytes:
        overlay = self.overlays[index]
        # Only the declared load size is code/data; the FAT record may be
        # padded, and both include/exclude choices must be deterministic.
        return self.data[overlay.file_offset:
                         overlay.file_offset + overlay.ram_size]

    def module(self, module_id: str) -> Module:
        for module in self.modules:
            if module.id == module_id:
                return module
        raise KeyError(module_id)

    def candidate_modules(self, address: int, cpu: int | None = None) -> list[Module]:
        """Modules whose loaded range contains ``address``.

        Main images and overlays cannot overlap in the RF3 layout, but overlays
        overlap each other heavily (0x021616e0, 0x021e26a0, ...), so callers
        must still verify bytes before choosing one.
        """
        result = []
        for module in self.modules:
            if not module.code:
                continue
            if cpu is not None and module.cpu != cpu:
                continue
            if module.load_address <= address < module.end:
                result.append(module)
        result.sort(key=lambda item: item.size)
        return result

    def extract(self, out_dir: str | Path) -> dict[str, Path]:
        out_dir = Path(out_dir)
        out_dir.mkdir(parents=True, exist_ok=True)
        written: dict[str, Path] = {}
        for module in self.modules:
            if not module.code:
                continue
            path = out_dir / f"{module.id}.bin"
            payload = self.module_bytes(module.id)
            stale = (not path.is_file() or path.stat().st_size != len(payload) or
                     sha1_file(path) != module.sha1)
            if stale:
                path.write_bytes(payload)
            written[module.id] = path
        return written

    def manifest(self) -> dict:
        modules = []
        for module in self.modules:
            entry: dict = {
                "id": module.id,
                "kind": module.kind,
                "cpu": module.cpu,
                "load_address": f"0x{module.load_address:08X}",
                "size": f"0x{module.size:08X}",
                "mode": module.mode,
                "rom_offset": f"0x{module.rom_offset:08X}",
                "sha1": module.sha1,
                "code": module.code,
                "config": module.config,
                "bank": module.bank,
            }
            if module.entry is not None:
                entry["entry"] = f"0x{module.entry:08X}"
            if module.kind == "overlay":
                entry["index"] = module.index
                entry["file_id"] = module.file_id
                entry["file_size"] = (
                    f"0x{self.overlays[module.index].file_size:08X}")
                entry["bss_size"] = f"0x{module.bss_size:08X}"
                entry["sinit_start"] = f"0x{module.sinit_start:08X}"
                entry["sinit_end"] = f"0x{module.sinit_end:08X}"
            modules.append(entry)
        return {
            "schema": 1,
            "game": "Rune Factory 3",
            "region": "USA",
            "rom": {
                "title": self.title,
                "game_code": self.game_code,
                "maker_code": self.maker_code,
                "sha1": sha1_bytes(self.data),
                "size": len(self.data),
                "path": "rom/rf3-usa.nds",
            },
            "header": {
                "arm9_offset": f"0x{self.arm9_offset:08X}",
                "arm9_ram": f"0x{self.arm9_ram:08X}",
                "arm9_entry": f"0x{self.arm9_entry:08X}",
                "arm7_offset": f"0x{self.arm7_offset:08X}",
                "arm7_ram": f"0x{self.arm7_ram:08X}",
                "arm7_entry": f"0x{self.arm7_entry:08X}",
                "overlay_table": f"0x{self.overlay_table_offset:08X}",
                "overlay_table_size": f"0x{self.overlay_table_size:08X}",
            },
            "modules": modules,
        }


def parse_hex(value: str | int | None) -> int:
    if value is None:
        return 0
    if isinstance(value, int):
        return value
    text = value.strip().lower()
    if text.startswith("0x"):
        text = text[2:]
    return int(text, 16)


def load_manifest(path: str | Path) -> dict:
    import json
    return json.loads(Path(path).read_text(encoding="utf-8"))


def module_from_manifest(entry: dict) -> Module:
    return Module(
        id=entry["id"],
        kind=entry.get("kind", "main"),
        cpu=int(entry.get("cpu", 9)),
        load_address=parse_hex(entry.get("load_address", "0")),
        size=parse_hex(entry.get("size", "0")),
        entry=parse_hex(entry["entry"]) if entry.get("entry") else None,
        mode=entry.get("mode", "arm"),
        rom_offset=parse_hex(entry.get("rom_offset", "0")),
        sha1=entry.get("sha1", ""),
        code=bool(entry.get("code", True)),
        index=int(entry.get("index", -1)),
        file_id=entry.get("file_id"),
        bss_size=parse_hex(entry.get("bss_size", "0")),
        sinit_start=parse_hex(entry["sinit_start"]) if entry.get("sinit_start") else None,
        sinit_end=parse_hex(entry["sinit_end"]) if entry.get("sinit_end") else None,
        config=entry.get("config"),
        bank=entry.get("bank"),
    )


def modules_from_manifest(manifest: dict) -> list[Module]:
    return [module_from_manifest(entry) for entry in manifest.get("modules", [])]


# Entry points confirmed by the initial bring-up walk. These are only seeds:
# the recompiler's finder expands them, and tools/heal.py appends runtime hits.
SEED_ENTRY_POINTS: dict[str, list[tuple[int, str, str]]] = {
    "arm9": [
        (0x02000800, "arm", "arm9_entry"),
        (0x02000C94, "arm", "sdk_main_entry"),
        (0x02000EE0, "arm", "runtime_init"),
    ],
    "arm7": [
        (0x02380000, "arm", "arm7_entry"),
        (0x02380204, "arm", "arm7_irq"),
        (0x0238021C, "arm", "arm7_vector"),
    ],
}


def config_text(module: Module) -> str:
    """Render a fresh TOML config for ``module``.

    Existing files are never regenerated implicitly: the entry-point list is
    the living part of the project and may have been extended by the healer.
    """
    cpu = "arm9" if module.cpu == 9 else "arm7"
    isa = "armv5te" if module.cpu == 9 else "armv4t"
    if module.kind == "overlay":
        name = f"Rune Factory 3 overlay {module.index:02d}"
        ident = f"rf3_ov{module.index:02d}_arm9"
    else:
        name = f"Rune Factory 3 {cpu.upper()}"
        ident = f"rf3_{cpu}"
    lines = [
        "# Generated by tools/rf3_extract.py. Heal appends [[entry_point]]",
        "# blocks at the end; do not hand-edit the identity fields.",
        "",
        "[program]",
        f'name         = "{name}"',
        f'id           = "{ident}"',
        f'cpu          = "{cpu}"',
        f'isa          = "{isa}"',
        f"load_address = 0x{module.load_address:08X}",
        f"size         = 0x{module.size:08X}",
        f"entry_pc     = 0x{module.entry:08X}",
        "",
        "[identity]",
        f'sha1 = "{module.sha1}"',
        "",
    ]
    if module.kind == "main":
        if module.cpu == 9:
            lines += [
                "# The first 0x800 bytes of the ARM9 image are the KEY1 secure",
                "# area. It is copied to RAM by the boot ROM and is not part of",
                "# the recompiled image.",
                "[[data_range]]",
                "start = 0x02000000",
                "end   = 0x02000800",
                'note  = "KEY1 secure area; not recompiled from the raw image"',
                "",
            ]
        suffix = "arm9" if module.cpu == 9 else "arm7"
    else:
        suffix = f"ov{module.index:02d}"
    seeds = SEED_ENTRY_POINTS.get(module.id, []) if module.kind == "main" else []
    if module.entry is not None and not seeds:
        seeds = [(module.entry, module.mode, f"{suffix}_entry")]
    for address, mode, name in seeds:
        lines += [
            "[[entry_point]]",
            f"addr = 0x{address:08X}",
            f'mode = "{mode}"',
            f'name = "{name}"',
            "",
        ]
    return "\n".join(lines)


def existing_entry_points(text: str) -> set[tuple[int, str]]:
    import re
    entries: set[tuple[int, str]] = set()
    for match in re.finditer(
            r"\[\[entry_point\]\]([^\[]*)", text):
        block = match.group(1)
        addr = re.search(r"^\s*addr\s*=\s*(0x[0-9A-Fa-f]+)", block, re.M)
        mode = re.search(r'^\s*mode\s*=\s*"([^"]+)"', block, re.M)
        if addr and mode:
            entries.add((int(addr.group(1), 16), mode.group(1).lower()))
    return entries


def append_entry_points(text: str,
                        entries: Iterable[tuple[int, str, str, str]]) -> str:
    """Append (address, mode, name, note) entries, preserving the rest.

    ``kind`` is documentation for the recompiler but ``note`` records the
    provenance of a healed entry point, which is what makes the config
    readable months later.
    """
    present = existing_entry_points(text)
    additions: list[str] = []
    for address, mode, name, note in entries:
        key = (address, mode.lower())
        if key in present:
            continue
        present.add(key)
        block = [
            "[[entry_point]]",
            f"addr = 0x{address:08X}",
            f'mode = "{mode.lower()}"',
            'kind = "runtime_confirmed"',
        ]
        if name:
            block.append(f'name = "{name}"')
        if note:
            escaped = note.replace("\\", "\\\\").replace('"', '\\"')
            block.append(f'note = "{escaped}"')
        additions.append("\n".join(block))
    if not additions:
        return text
    return text.rstrip() + "\n\n" + "\n\n".join(additions) + "\n"
