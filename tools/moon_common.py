#!/usr/bin/env python3
"""Shared paths and small helpers for the moon-factory Python tools."""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_ROM = REPO_ROOT / "rom/rf3-usa.nds"
MANIFEST_PATH = REPO_ROOT / "config/rf3/manifest.json"
RECORDS_PATH = REPO_ROOT / "records/heal/functions.jsonl"
NEEDS_REVIEW_PATH = REPO_ROOT / "records/heal/needs_review.jsonl"
BANK_DIR = REPO_ROOT / "generated/banks/rf3"
MODULE_DIR = REPO_ROOT / "generated/rf3/modules"
BUILD_LOG_DIR = REPO_ROOT / "records/heal/builds"
HOOK_CATALOG = REPO_ROOT / "records/hooks/catalog.jsonl"

DEFAULT_RECOMPILER = (
    REPO_ROOT / "external/ndsrecomp/recompiler/build/nds_recompile")


def hex_addr(value: int) -> str:
    return f"0x{value:08X}"


def parse_addr(value: str | int | None) -> int:
    if value is None:
        return 0
    if isinstance(value, int):
        return value
    text = value.strip()
    if text.lower().startswith("0x"):
        text = text[2:]
    return int(text, 16)


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def sha1_hex(data: bytes) -> str:
    return hashlib.sha1(data).hexdigest()


def sha1_path(path: Path) -> str:
    digest = hashlib.sha1()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def json_line(record: dict) -> str:
    return json.dumps(record, ensure_ascii=False, separators=(",", ":")) + "\n"


def append_json_line(path: Path, record: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a", encoding="utf-8", newline="\n") as handle:
        handle.write(json_line(record))


def atomic_write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(text, encoding="utf-8", newline="\n")
    os.replace(temporary, path)


def read_jsonl(path: Path) -> list[dict]:
    records: list[dict] = []
    if not path.is_file():
        return records
    with path.open("r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            try:
                value = json.loads(line)
            except json.JSONDecodeError:
                continue
            if isinstance(value, dict):
                records.append(value)
    return records


def load_manifest(path: Path | None = None) -> dict:
    path = path or MANIFEST_PATH
    return json.loads(path.read_text(encoding="utf-8"))


def find_recompiler(explicit: str | None = None) -> Path | None:
    candidates = []
    if explicit:
        candidates.append(Path(explicit))
    if os.environ.get("NDS_RECOMPILE"):
        candidates.append(Path(os.environ["NDS_RECOMPILE"]))
    candidates.append(DEFAULT_RECOMPILER)
    candidates.append(Path("nds_recompile"))
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
        resolved = Path.cwd() / candidate
        if resolved.is_file():
            return resolved.resolve()
    return None


def recompile_command(recompiler: Path, module, config: Path, binary: Path,
                      out_dir: Path) -> list[str]:
    command = [
        str(recompiler),
        "--config", str(config),
        "--bin", str(binary),
        "--out", str(out_dir),
        "--bank", module.bank,
    ]
    # Overlay banks share load addresses, so every row must carry a content
    # validation. Coalescing lets one validated span cover fall-through
    # neighbours instead of one hash check per basic block.
    if module.kind == "overlay":
        command.extend(["--validate-live-bytes", "--coalesce-fallthroughs"])
    return command


def run_recompiler(recompiler: Path, module, config: Path, binary: Path,
                   out_dir: Path, log_path: Path,
                   cwd: Path | None = None) -> tuple[bool, str]:
    out_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f"moon-{module.id}-",
                                     dir=str(out_dir)) as temporary:
        command = recompile_command(recompiler, module, config, binary,
                                    Path(temporary))
        started = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        try:
            result = subprocess.run(
                command, cwd=str(cwd or REPO_ROOT), capture_output=True,
                text=True, timeout=1800)
            output = result.stdout + result.stderr
            ok = result.returncode == 0
        except subprocess.TimeoutExpired as error:
            output = (error.stdout or "") + (error.stderr or "")
            output += "\n[moon] recompiler timed out after 1800 s\n"
            ok = False
        log_path.parent.mkdir(parents=True, exist_ok=True)
        log_path.write_text(
            f"# {started}\n# {' '.join(command)}\n\n{output}",
            encoding="utf-8", newline="\n")
        if not ok:
            return False, output

        produced = sorted(Path(temporary).glob(f"{module.bank}*"))
        if not produced:
            return False, output + "\n[moon] recompiler produced no bank files\n"
        # Publish only a complete set. Old files for this bank are replaced
        # after the new build succeeded, so a failed heal never leaves the
        # bank directory half-written.
        for path in produced:
            destination = out_dir / path.name
            os.replace(path, destination)
        return True, output


def udiv_round(value: float) -> str:
    return f"{value:.1f}"


def stderr(message: str) -> None:
    print(message, file=sys.stderr)
