#!/usr/bin/env python3
"""Extract Rune Factory 3 modules and generate the recompiler configuration.

This is the *only* step that reads the retail ROM. It writes:

  config/rf3/manifest.json      module map + identities (commit this)
  config/rf3/game.toml          curated game metadata (commit this)
  config/rf3/arm9.toml          recompiler configs (commit; heal appends)
  config/rf3/arm7.toml
  config/rf3/overlays/ovNN.toml
  generated/rf3/modules/*.bin   extracted images (never commit)

Existing configs are preserved unless --force-configs is passed, because the
entry-point list is the living output of the heal loop.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import rf3_rom
from moon_common import atomic_write, hex_addr, utc_now

GAME_TOML = """\
# Rune Factory 3 — curated game metadata, not generated data.
# tools/rf3_extract.py writes this file once; edit it freely afterwards.

[game]
name       = "Rune Factory 3"
region     = "USA"
title      = "RUNEFACTORY3"
game_code  = "BRFE"
maker_code = "E9"
rom_sha1   = "121b5dfdde869e828f9dfbb2f139e970bf25a8b8"
rom_size   = 134217728
rom_path   = "rom/rf3-usa.nds"

[recomp]
# Bank names must keep ndsrecomp's runner globs happy:
#   body files     <name>_[0-9][0-9].c
#   dispatch files <name>_dispatch.c
# and must contain _arm9_ or _arm7_ so the runner infers the CPU.
bank_prefix_arm9 = "rf3_arm9"
bank_prefix_arm7 = "rf3_arm7"
overlay_bank     = "rf3_arm9_ov"

[records]
heal          = "records/heal/functions.jsonl"
needs_review  = "records/heal/needs_review.jsonl"
hooks         = "records/hooks/catalog.jsonl"

[bios]
# Retail BIOS dumps are user-supplied and never committed.
arm9 = "bios/bios9.bin"
arm7 = "bios/bios7.bin"
firmware = "bios/firmware.bin"
"""


def write_if_missing(path: Path, text: str, force: bool,
                     written: list[Path]) -> None:
    if path.exists() and not force:
        return
    atomic_write(path, text)
    written.append(path)


def main(argv: list[str]) -> int:
    repo = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", default=str(repo),
                        help="project root (default: repository of this tool)")
    parser.add_argument("--rom", default=None,
                        help="ROM path (default: <repo>/rom/rf3-usa.nds)")
    parser.add_argument("--out", default=None,
                        help="module extraction directory "
                             "(default: <repo>/generated/rf3/modules)")
    parser.add_argument("--force-configs", action="store_true",
                        help="rewrite TOMLs, discarding healed entry points")
    parser.add_argument("--keep-modules", action="store_true",
                        help="keep stale module dumps instead of rewriting")
    parser.add_argument("--json", action="store_true",
                        help="print a machine-readable summary")
    args = parser.parse_args(argv)

    repo = Path(args.repo).resolve()
    rom_path = Path(args.rom) if args.rom else repo / "rom/rf3-usa.nds"
    out_dir = Path(args.out) if args.out else repo / "generated/rf3/modules"

    if not rom_path.is_file():
        print(f"rf3_extract: ROM not found: {rom_path}", file=sys.stderr)
        return 2
    rom = rf3_rom.Rom.open(rom_path)

    identity_error = rom.fail_identity()
    headers = {
        "title": rom.title,
        "game_code": rom.game_code,
        "maker_code": rom.maker_code,
        "sha1": rf3_rom.sha1_bytes(rom.data),
        "size": len(rom.data),
        "overlays": len(rom.overlays),
        "modules": len(rom.modules),
        "checked_at": utc_now(),
    }

    written: list[Path] = []
    config_dir = repo / "config/rf3"
    config_dir.mkdir(parents=True, exist_ok=True)
    (config_dir / "overlays").mkdir(parents=True, exist_ok=True)

    manifest_path = config_dir / "manifest.json"
    atomic_write(manifest_path, json.dumps(rom.manifest(), indent=2) + "\n")
    written.append(manifest_path)

    write_if_missing(config_dir / "game.toml", GAME_TOML, False, written)

    for module in rom.modules:
        if not module.code or not module.config:
            continue
        write_if_missing(config_dir.parent.parent / module.config,
                         rf3_rom.config_text(module),
                         args.force_configs, written)

    dumped = rom.extract(out_dir)
    modules = {module_id: str(path) for module_id, path in dumped.items()}

    summary = {
        "ok": identity_error is None,
        "identity_error": identity_error,
        "rom": headers,
        "manifest": str(manifest_path),
        "modules_dir": str(out_dir),
        "configs_written": [str(path) for path in written],
        "modules_dumped": modules,
    }
    if args.json:
        print(json.dumps(summary, indent=2, sort_keys=True))
    else:
        print(f"ROM      {rom_path}")
        print(f"title    {rom.title}  code {rom.game_code}  "
              f"maker {rom.maker_code}")
        print(f"sha1     {headers['sha1']}")
        if identity_error:
            print(f"identity WARNING: {identity_error}", file=sys.stderr)
        print(f"modules  {len(rom.modules)} "
              f"({sum(1 for m in rom.modules if m.code)} with code)")
        print(f"manifest {manifest_path}")
        print(f"images   {out_dir} ({len(dumped)} files)")
        for path in written:
            print(f"wrote    {path.relative_to(repo)}")
    return 0 if identity_error is None else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
