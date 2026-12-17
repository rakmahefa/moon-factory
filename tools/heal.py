#!/usr/bin/env python3
"""Turn recorded first hits into recompiled banks.

The host app appends every new Tier-3 observation and every static
dispatch miss to ``records/heal/functions.jsonl``. Healing is deliberately a
separate, auditable step:

1. read all records (later lines override earlier ones, matching the host);
2. resolve each pending record to exactly one module by comparing the bytes
   the guest actually executed with the module image extracted from the ROM
   (overlay load addresses overlap, so a range check alone is not enough);
3. append ``[[entry_point]]`` blocks to that module's TOML;
4. rebuild the module's bank with ``nds_recompile``;
5. append a status update line (``healed`` / ``failed`` / ``needs_review`` /
   ``excluded``) to the same JSONL file so the next host session, and the
   next build, starts from the new state.

ARM9 ITCM hits (0x01FF8000-0x01FFFFFF, the 32 KiB high mirror) are healed
through the module's declared ``[[code_copy]]`` mapping: the entry point is
added at the ITCM runtime address and the recompiler reads its bytes from
``source_start + (pc - runtime_start)``. ITCM code that is not a declared
static copy is runtime-written code; it is marked ``excluded`` and belongs
to ndsrecomp's live-shard pipeline.

Status updates are append-only. That keeps the heal tool safe to run while
the game is recording: the host merges records by ``cpu:pc:mode`` and simply
sees the newer line. ``--compact`` rewrites the file to one line per key, but
only for offline use.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import rf3_rom
from moon_common import (
    append_json_line,
    find_recompiler,
    json_line,
    load_manifest,
    parse_addr,
    read_jsonl,
    run_recompiler,
    utc_now,
)

NON_HEAL_SOURCES = {"mock"}
TERMINAL_STATUSES = {"ignored", "excluded"}

# ARM9 ITCM high mirror (32 KiB) in the DS memory map.
ITCM_RUNTIME_START = 0x01FF8000
ITCM_RUNTIME_END = 0x02000000


@dataclass(frozen=True)
class CodeCopy:
    module_id: str
    runtime_start: int
    source_start: int
    size: int
    name: str = ""

    @property
    def runtime_end(self) -> int:
        return self.runtime_start + self.size


def load_code_copies(repo: Path,
                     modules: list[rf3_rom.Module]) -> list[CodeCopy]:
    """Read declared ``[[code_copy]]`` ranges from module TOML configs."""
    copies: list[CodeCopy] = []
    for module in modules:
        if not module.code or not module.config:
            continue
        path = repo / str(module.config)
        try:
            text = path.read_text(encoding="utf-8")
        except OSError:
            continue
        for match in re.finditer(r"\[\[code_copy\]\]([^\[]*)", text):
            block = match.group(1)
            values: dict[str, str] = {}
            for key in ("runtime_start", "source_start", "size"):
                field_match = re.search(
                    rf"^\s*{key}\s*=\s*([^\s#]+)", block, re.M)
                if not field_match:
                    break
                values[key] = field_match.group(1).strip().strip('"')
            if len(values) != 3:
                continue
            try:
                runtime_start = int(values["runtime_start"], 0)
                source_start = int(values["source_start"], 0)
                size = int(values["size"], 0)
            except ValueError:
                continue
            name_match = re.search(
                r'^\s*name\s*=\s*"([^"]*)"', block, re.M)
            copies.append(CodeCopy(
                module_id=module.id,
                runtime_start=runtime_start,
                source_start=source_start,
                size=size,
                name=name_match.group(1) if name_match else "",
            ))
    return copies


@dataclass
class Resolution:
    module: rf3_rom.Module | None
    reason: str = ""
    candidates: list[str] = field(default_factory=list)
    lookup_pc: int = 0
    source_pc: int = 0
    excluded: bool = False


def record_key(record: dict) -> tuple[str, int, str]:
    cpu = str(record.get("cpu", "arm9")).lower()
    pc = parse_addr(record.get("pc", 0))
    mode = str(record.get("mode", "arm")).lower()
    return cpu, pc, mode


def merge_records(path: Path) -> list[dict]:
    """Later lines override earlier ones for the same cpu:pc:mode."""
    records: list[dict] = []
    index: dict[tuple[str, int, str], int] = {}
    for record in read_jsonl(path):
        key = record_key(record)
        if key in index:
            records[index[key]] = record
        else:
            index[key] = len(records)
            records.append(record)
    return records


def decode_bytes(record: dict) -> bytes | None:
    text = str(record.get("bytes", "")).strip()
    if not text:
        return None
    text = text.replace(" ", "").replace("_", "")
    if len(text) % 2:
        text = text[:-1]
    try:
        return bytes.fromhex(text)
    except ValueError:
        return None


class ModuleReader:
    """Reads module bytes from the ROM, falling back to extracted dumps."""

    def __init__(self, repo: Path, rom_path: Path | None):
        self.repo = repo
        self.rom = None
        self.rom_error = ""
        self.dumps: dict[str, bytes] = {}
        if rom_path and rom_path.is_file():
            try:
                self.rom = rf3_rom.Rom.open(rom_path)
            except (OSError, ValueError) as error:
                self.rom_error = str(error)
        elif rom_path:
            self.rom_error = f"ROM not found: {rom_path}"

    def read(self, module: rf3_rom.Module, offset: int,
             length: int) -> bytes | None:
        if offset < 0 or length <= 0 or offset >= module.size:
            return None
        length = min(length, module.size - offset)
        if self.rom is not None:
            start = module.rom_offset + offset
            return self.rom.data[start:start + length]
        if module.id not in self.dumps:
            path = (self.repo / "generated/rf3/modules" /
                    f"{module.id}.bin")
            try:
                self.dumps[module.id] = path.read_bytes()
            except OSError:
                self.dumps[module.id] = b""
        data = self.dumps.get(module.id, b"")
        if not data:
            return None
        return data[offset:offset + length]


def resolve(record: dict, modules: list[rf3_rom.Module],
            reader: ModuleReader,
            code_copies: list[CodeCopy] | None = None) -> Resolution:
    pc = parse_addr(record.get("pc", 0))
    lookup_pc = pc & ~1
    cpu = 7 if str(record.get("cpu", "arm9")).lower() == "arm7" else 9
    resolution = Resolution(module=None, lookup_pc=lookup_pc)
    if (cpu == 9 and ITCM_RUNTIME_START <= lookup_pc < ITCM_RUNTIME_END):
        return resolve_itcm(record, lookup_pc, modules, reader,
                            code_copies or [])
    candidates = [m for m in modules
                  if m.code and m.cpu == cpu and
                  m.load_address <= lookup_pc < m.end]
    names = [f"{m.id}@{m.load_address:08X}+{m.size:X}" for m in candidates]
    resolution.candidates = names
    if not candidates:
        if lookup_pc >= 0x02000000 and lookup_pc < 0x02400000:
            resolution.reason = (
                "address is dynamic RAM, not a static main image or extracted "
                "overlay; ndsrecomp's live-shard pipeline "
                "(external/ndsrecomp/tools/compile_live_shards.py) is the "
                "compile path for copied code")
            resolution.excluded = True
        else:
            resolution.reason = (
                "address is outside every known module and outside mapped "
                "NDS RAM; it cannot be recompiled from the static images")
            resolution.excluded = True
        return resolution

    # The KEY1 secure area is copied by the boot ROM; the raw ARM9 image does
    # not contain the code that runs there.
    secure = next((m for m in candidates
                   if m.id == "arm9" and lookup_pc < 0x02000800), None)
    if secure is not None:
        resolution.reason = (
            "address lies in the ARM9 KEY1 secure area (0x02000000-0x02000800), "
            "which is not present in the raw ROM image; the boot ROM loads "
            "that code at runtime, so it cannot be recompiled from this dump")
        resolution.excluded = True
        return resolution

    payload = decode_bytes(record)
    if payload:
        matches = []
        for module in candidates:
            actual = reader.read(module, lookup_pc - module.load_address,
                                 len(payload))
            if actual is None:
                continue
            if actual[:len(payload)] == payload[:len(actual)]:
                matches.append(module)
        if len(matches) == 1:
            resolution.module = matches[0]
            resolution.reason = "recorded bytes match exactly one module"
            return resolution
        if not matches:
            resolution.reason = (
                "recorded bytes do not match any module covering this "
                "address; the overlay may have been reloaded from different "
                "content since the hit was recorded")
            return resolution
        # Several overlapping overlays can share a byte prefix. Main images
        # never overlap overlays, so a main-only match was already handled
        # above; anything left needs a human or a live-overlay observation.
        resolution.candidates = [m.id for m in matches]
        resolution.reason = (
            f"{len(matches)} overlapping modules match the recorded byte "
            "prefix; identify the live overlay (tier3_coverage + "
            "live_overlay_status) or capture more bytes")
        return resolution

    # No bytes. Static dispatch misses are main-image code by definition.
    if str(record.get("source", "")) == "dispatch_miss":
        mains = [m for m in candidates if m.kind == "main"]
        if len(mains) == 1:
            resolution.module = mains[0]
            resolution.reason = "static dispatch miss in the main image"
            return resolution
    if len(candidates) == 1:
        resolution.module = candidates[0]
        resolution.reason = "only one module covers the address (no bytes)"
        return resolution
    resolution.reason = (
        "no captured bytes and several modules cover the address; re-record "
        "with a live runner so tools/heal.py can verify the overlay")
    return resolution


def resolve_itcm(record: dict, lookup_pc: int,
                 modules: list[rf3_rom.Module],
                 reader: ModuleReader,
                 code_copies: list[CodeCopy]) -> Resolution:
    """Resolve an ARM9 ITCM high-mirror hit through declared copies."""
    by_id = {module.id: module for module in modules}
    covering = [copy for copy in code_copies
                if copy.runtime_start <= lookup_pc < copy.runtime_end]
    if not covering:
        return Resolution(
            module=None,
            reason=(f"address 0x{lookup_pc:08X} is in the ARM9 ITCM high "
                    "mirror (0x01FF8000-0x01FFFFFF) but no module declares a "
                    "[[code_copy]] covering it; runtime-written ITCM code "
                    "belongs to ndsrecomp's live-shard pipeline "
                    "(compile_live_shards.py)"),
            lookup_pc=lookup_pc,
            excluded=True)

    payload = decode_bytes(record)
    for copy in covering:
        module = by_id.get(copy.module_id)
        if module is None:
            continue
        source_pc = copy.source_start + (lookup_pc - copy.runtime_start)
        if not (module.load_address <= source_pc < module.end):
            continue
        if payload:
            actual = reader.read(module,
                                 source_pc - module.load_address,
                                 len(payload))
            if actual is None or actual[:len(payload)] != payload:
                continue
        result = Resolution(
            module=module,
            reason=(f"address 0x{lookup_pc:08X} is in the ARM9 ITCM high "
                    f"mirror; bytes match [[code_copy]] '{copy.name}' "
                    f"mapped to {module.id} 0x{source_pc:08X}"),
            lookup_pc=lookup_pc,
            source_pc=source_pc)
        return result

    return Resolution(
        module=None,
        reason=(f"address 0x{lookup_pc:08X} is in the ARM9 ITCM high "
                "mirror, but its bytes do not match any declared "
                "[[code_copy]] source (runtime-patched ITCM code); live-shard "
                "pipeline handles it"),
        lookup_pc=lookup_pc,
        excluded=True)


def module_image(repo: Path, module: rf3_rom.Module,
                 reader: ModuleReader) -> Path | None:
    path = repo / "generated/rf3/modules" / f"{module.id}.bin"
    if path.is_file() and path.stat().st_size == module.size:
        return path
    if reader.rom is not None:
        payload = reader.rom.module_bytes(module.id)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(payload)
        return path
    return None


def entry_name(module: rf3_rom.Module, address: int) -> str:
    return f"heal_{module.id}_{address:08X}".lower()


def registration_order(bank_dir: Path) -> None:
    """Put whole-module main banks before overlapping overlay banks."""
    banks = sorted(path.name[:-len("_dispatch.c")]
                   for path in bank_dir.glob("*_dispatch.c"))
    mains = [b for b in banks if "_arm9_" in b and "_ov_" not in b]
    mains += [b for b in banks if "_arm7_" in b]
    overlays = [b for b in banks if b not in mains]
    ordered = mains + overlays
    if not ordered:
        return
    bank_dir.mkdir(parents=True, exist_ok=True)
    lines = [
        "# Registration priority written by tools/heal.py.",
        "# Whole-module banks first; unlisted banks follow alphabetically.",
    ]
    lines += ordered
    (bank_dir / "registration-order.txt").write_text(
        "\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def status_update(record: dict, status: str, module_id: str,
                  note: str) -> dict:
    updated = dict(record)
    updated["status"] = status
    updated["module"] = module_id
    updated["note"] = note
    updated["healed_at"] = utc_now()
    return updated


def update_needs_review(path: Path, records_path: Path,
                        updated_keys: set[tuple[str, int, str]],
                        new_entries: list[dict]) -> None:
    """Drop review lines for keys that are no longer needs_review."""
    merged = {record_key(record): record
              for record in merge_records(records_path)}
    kept: list[dict] = []
    if path.is_file():
        for entry in read_jsonl(path):
            key = record_key(entry)
            if key in updated_keys:
                continue
            current = merged.get(key)
            if current is not None and \
                    str(current.get("status", "")) != "needs_review":
                continue
            kept.append(entry)
    kept.extend(new_entries)
    if not kept and not path.is_file():
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix="needs-review-", suffix=".jsonl",
                                     dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            for entry in kept:
                handle.write(json_line(entry))
        os.replace(temporary, path)
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise


def compact_records(path: Path, records: list[dict]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix="functions-", suffix=".jsonl",
                                     dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            for record in records:
                handle.write(json_line(record))
        os.replace(temporary, path)
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise


def main(argv: list[str]) -> int:
    repo = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", default=str(repo),
                        help="project root (default: repository of this tool)")
    parser.add_argument("--rom", default=None,
                        help="ROM path (default: <repo>/rom/rf3-usa.nds)")
    parser.add_argument("--apply", action="store_true",
                        help="write configs, rebuild banks and append statuses")
    parser.add_argument("--recompiler", default=None,
                        help="nds_recompile path override")
    parser.add_argument("--record-id", action="append", default=None,
                        help="heal only this record id (repeatable)")
    parser.add_argument("--limit", type=int, default=0,
                        help="heal at most N pending records")
    parser.add_argument("--retry-failed", action="store_true",
                        help="also retry records whose last status is failed")
    parser.add_argument("--recheck", action="store_true",
                        help="also re-evaluate records marked needs_review")
    parser.add_argument("--compact", action="store_true",
                        help="rewrite functions.jsonl to one line per key "
                             "(offline only)")
    parser.add_argument("--dry-run", action="store_true",
                        help="alias for the default report-only mode")
    parser.add_argument("--json", action="store_true",
                        help="print a machine-readable summary")
    args = parser.parse_args(argv)

    repo = Path(args.repo).resolve()
    rom_path = Path(args.rom) if args.rom else repo / "rom/rf3-usa.nds"
    records_path = repo / "records/heal/functions.jsonl"
    needs_review_path = repo / "records/heal/needs_review.jsonl"
    bank_dir = repo / "generated/banks/rf3"
    build_log_dir = repo / "records/heal/builds"

    manifest_path = repo / "config/rf3/manifest.json"
    if not manifest_path.is_file():
        print(f"heal: missing {manifest_path}; run tools/rf3_extract.py first",
              file=sys.stderr)
        return 2
    try:
        manifest = load_manifest(manifest_path)
    except (OSError, json.JSONDecodeError) as error:
        print(f"heal: cannot read manifest: {error}", file=sys.stderr)
        return 2
    modules = rf3_rom.modules_from_manifest(manifest)
    by_id = {module.id: module for module in modules}

    records = merge_records(records_path)
    if not records:
        if args.json:
            print(json.dumps({"ok": True, "records": 0, "healed": [],
                              "needs_review": [], "failed": [],
                              "banks_rebuilt": [], "excluded": []}, indent=2))
        else:
            print(f"heal: no records in {records_path}")
        return 0

    wanted_ids = set(args.record_id or [])
    healable_status = {"recorded"}
    if args.retry_failed:
        healable_status.add("failed")
    if args.recheck:
        healable_status.add("needs_review")

    pending = []
    for record in records:
        if wanted_ids and str(record.get("id", "")) not in wanted_ids:
            continue
        status = str(record.get("status", "recorded"))
        if status not in healable_status:
            continue
        if str(record.get("source", "")) in NON_HEAL_SOURCES:
            continue
        pending.append(record)
    if args.limit > 0:
        pending = pending[:args.limit]

    reader = ModuleReader(repo, rom_path)
    if reader.rom_error and not args.json:
        print(f"heal: note: {reader.rom_error}", file=sys.stderr)

    code_copies = load_code_copies(repo, modules)
    plan: list[tuple[dict, Resolution]] = []
    review: list[tuple[dict, Resolution]] = []
    exclusions: list[tuple[dict, Resolution]] = []
    for record in pending:
        resolution = resolve(record, modules, reader, code_copies)
        if resolution.module is None:
            if resolution.excluded:
                exclusions.append((record, resolution))
            else:
                review.append((record, resolution))
        else:
            plan.append((record, resolution))

    recompiler = find_recompiler(args.recompiler)
    result = {
        "ok": True,
        "applied": bool(args.apply),
        "records": len(records),
        "pending": len(pending),
        "healed": [],
        "needs_review": [],
        "excluded": [],
        "failed": [],
        "banks_rebuilt": [],
        "builds": {},
    }

    # Group entry points by module so each bank is rebuilt once.
    groups: dict[str, list[tuple[dict, Resolution]]] = {}
    for record, resolution in plan:
        groups.setdefault(resolution.module.id, []).append(
            (record, resolution))

    if args.apply:
        if plan and not recompiler:
            message = ("nds_recompile not found; set $NDS_RECOMPILE or pass "
                       "--recompiler (see docs/BUILDING.md)")
            print(f"heal: {message}", file=sys.stderr)
            result["ok"] = False
            result["error"] = message
            if args.json:
                print(json.dumps(result, indent=2, sort_keys=True))
            return 1

        for module_id, items in sorted(groups.items()):
            module = by_id[module_id]
            config_path = repo / str(module.config)
            if not config_path.is_file():
                for record, _ in items:
                    note = f"config {module.config} is missing"
                    append_json_line(records_path, status_update(
                        record, "failed", module_id, note))
                    result["failed"].append(
                        {"id": record.get("id"), "module": module_id,
                         "reason": note})
                continue
            text = config_path.read_text(encoding="utf-8")
            new_entries = []
            for record, resolution in items:
                address = resolution.lookup_pc
                note = (f"{record.get('source', 'unknown')} first hit "
                        f"{record.get('id', '')} caller "
                        f"{record.get('caller', '0x0')}")
                new_entries.append((address, str(record.get("mode", "arm")),
                                    entry_name(module, address), note))
            updated = rf3_rom.append_entry_points(text, new_entries)
            if updated != text:
                config_path.write_text(updated, encoding="utf-8", newline="\n")

            binary = module_image(repo, module, reader)
            if binary is None:
                for record, _ in items:
                    note = (f"module image missing: run tools/rf3_extract.py "
                            f"or provide {rom_path}")
                    append_json_line(records_path, status_update(
                        record, "failed", module_id, note))
                    result["failed"].append(
                        {"id": record.get("id"), "module": module_id,
                         "reason": note})
                continue

            stamp = utc_now().replace(":", "").replace("-", "")
            log_path = build_log_dir / f"{module_id}_{stamp}.log"
            ok, output = run_recompiler(recompiler, module, config_path,
                                        binary, bank_dir, log_path, cwd=repo)
            result["builds"][module_id] = {
                "ok": ok,
                "log": str(log_path),
                "tail": output.splitlines()[-8:],
            }
            if ok:
                result["banks_rebuilt"].append(module.bank)
                for record, resolution in items:
                    note = (f"recompiled into {module.bank}; "
                            f"{len(new_entries)} new entry point(s); "
                            f"log {log_path.relative_to(repo)}")
                    append_json_line(records_path, status_update(
                        record, "healed", module_id, note))
                    result["healed"].append(
                        {"id": record.get("id"), "module": module_id,
                         "pc": f"0x{resolution.lookup_pc:08X}",
                         "entry": entry_name(module, resolution.lookup_pc)})
            else:
                tail = " | ".join(output.strip().splitlines()[-3:])[:400]
                for record, _ in items:
                    note = f"recompile failed for {module.bank}: {tail}"
                    append_json_line(records_path, status_update(
                        record, "failed", module_id, note))
                    result["failed"].append(
                        {"id": record.get("id"), "module": module_id,
                         "reason": note})
                result["ok"] = False

        review_entries: list[dict] = []
        for record, resolution in review:
            note = resolution.reason
            if resolution.candidates:
                note += "; candidates: " + ", ".join(resolution.candidates)
            append_json_line(records_path, status_update(
                record, "needs_review", "", note))
            review_entries.append({
                "id": record.get("id", ""),
                "cpu": record.get("cpu", ""),
                "pc": record.get("pc", ""),
                "mode": record.get("mode", ""),
                "source": record.get("source", ""),
                "caller": record.get("caller", ""),
                "bytes": record.get("bytes", ""),
                "candidates": resolution.candidates,
                "reason": note,
                "reviewed_at": utc_now(),
            })
            result["needs_review"].append(
                {"id": record.get("id"), "pc": record.get("pc"),
                 "reason": note})

        for record, resolution in exclusions:
            note = resolution.reason
            append_json_line(records_path, status_update(
                record, "excluded", "", note))
            result["excluded"].append(
                {"id": record.get("id"), "pc": record.get("pc"),
                 "reason": note})

        updated_keys = {record_key(record) for record, _ in
                        plan + review + exclusions}
        if updated_keys or needs_review_path.is_file():
            update_needs_review(needs_review_path, records_path,
                                updated_keys, review_entries)

        if result["banks_rebuilt"]:
            registration_order(bank_dir)
        result["ok"] = (not result["failed"])

    else:
        for record, resolution in plan:
            result["healed"].append({
                "id": record.get("id"),
                "module": resolution.module.id,
                "pc": f"0x{resolution.lookup_pc:08X}",
                "reason": resolution.reason,
            })
        for record, resolution in review:
            note = resolution.reason
            if resolution.candidates:
                note += "; candidates: " + ", ".join(resolution.candidates)
            result["needs_review"].append(
                {"id": record.get("id"), "pc": record.get("pc"),
                 "reason": note})
        for record, resolution in exclusions:
            result["excluded"].append(
                {"id": record.get("id"), "pc": record.get("pc"),
                 "reason": resolution.reason})
        if not recompiler:
            result["warning"] = "nds_recompile not found; --apply would fail"

    if args.compact:
        compact_records(records_path, merge_records(records_path))

    if args.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        print(f"records  {len(records)}  pending {len(pending)}")
        for item in result["healed"]:
            status = "healed" if args.apply else "resolvable"
            print(f"  {status:10s} {item['id']} -> {item['module']} "
                  f"{item['pc']}")
        for item in result["needs_review"]:
            print(f"  review     {item['id']} {item['pc']}: {item['reason']}")
        for item in result["excluded"]:
            print(f"  excluded   {item['id']} {item['pc']}: {item['reason']}")
        for item in result["failed"]:
            print(f"  failed     {item['id']} {item['module']}: "
                  f"{item['reason']}")
        if result["banks_rebuilt"]:
            print("banks    " + ", ".join(result["banks_rebuilt"]))
        if not args.apply:
            print("dry run; pass --apply to write configs and rebuild banks")
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
