#!/usr/bin/env python3
"""Build every RF3 module bank from the checked-in TOML configs.

This is the non-healing path: it does not read layer-3 records, it just
compiles the current configuration. Heal calls the same recompiler with the
same bank layout, so a bank directory produced here can be handed straight to
the ndsrecomp runner through NDS_TITLE_BANK_DIR.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import heal
import rf3_rom
from moon_common import (
    BANK_DIR,
    find_recompiler,
    load_manifest,
    run_recompiler,
    utc_now,
)


def main(argv: list[str]) -> int:
    repo = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", default=str(repo))
    parser.add_argument("--rom", default=None,
                        help="ROM path (default: <repo>/rom/rf3-usa.nds)")
    parser.add_argument("--recompiler", default=None)
    parser.add_argument("--module", action="append", default=None,
                        help="build only this module id (repeatable)")
    parser.add_argument("--only-missing", action="store_true",
                        help="skip modules whose dispatch source already exists")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)

    repo = Path(args.repo).resolve()
    rom_path = Path(args.rom) if args.rom else repo / "rom/rf3-usa.nds"
    manifest_path = repo / "config/rf3/manifest.json"
    if not manifest_path.is_file():
        print(f"build_banks: missing {manifest_path}; run rf3_extract.py first",
              file=sys.stderr)
        return 2
    manifest = load_manifest(manifest_path)
    modules = rf3_rom.modules_from_manifest(manifest)
    wanted = set(args.module or [])

    recompiler = find_recompiler(args.recompiler)
    if not recompiler:
        print("build_banks: nds_recompile not found; pass --recompiler or set "
              "NDS_RECOMPILE", file=sys.stderr)
        return 2

    reader = heal.ModuleReader(repo, rom_path)
    bank_dir = repo / "generated/banks/rf3"
    log_dir = repo / "records/builds"
    selected = [m for m in modules if m.code and (not wanted or m.id in wanted)]
    missing = sorted(wanted - {m.id for m in modules if m.code})
    if missing:
        print(f"build_banks: unknown/invalid module(s): {', '.join(missing)}",
              file=sys.stderr)
        return 2

    results = []
    ok_all = True
    for module in selected:
        config_path = repo / str(module.config)
        if (args.only_missing and
                (bank_dir / f"{module.bank}_dispatch.c").is_file()):
            results.append({"module": module.id, "bank": module.bank,
                            "ok": True, "skipped": True})
            continue
        binary = heal.module_image(repo, module, reader)
        if binary is None:
            results.append({"module": module.id, "bank": module.bank,
                            "ok": False, "error": "module image missing"})
            ok_all = False
            continue
        stamp = utc_now().replace(":", "").replace("-", "")
        log_path = log_dir / f"{module.id}_{stamp}.log"
        ok, output = run_recompiler(recompiler, module, config_path, binary,
                                    bank_dir, log_path, cwd=repo)
        results.append({
            "module": module.id,
            "bank": module.bank,
            "ok": ok,
            "log": str(log_path),
            "tail": output.splitlines()[-4:],
        })
        ok_all = ok_all and ok
        if not args.json:
            print(f"{'ok  ' if ok else 'FAIL'} {module.id:5s} -> {module.bank}")

    if any(item.get("ok") for item in results):
        heal.registration_order(bank_dir)

    summary = {"ok": ok_all, "banks": len({r['bank'] for r in results}),
               "results": results, "bank_dir": str(bank_dir)}
    if args.json:
        print(json.dumps(summary, indent=2, sort_keys=True))
    elif not selected:
        print("build_banks: no modules selected")
    return 0 if ok_all else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
