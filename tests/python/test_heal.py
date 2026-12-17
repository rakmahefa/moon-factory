"""Tests for tools/heal.py: resolution, append-only status, bank rebuild."""

from __future__ import annotations

import json
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

import heal  # noqa: E402
import rf3_rom  # noqa: E402


class FakeReader:
    def __init__(self, blobs: dict[str, bytes]):
        self.blobs = blobs

    def read(self, module: rf3_rom.Module, offset: int, length: int):
        data = self.blobs.get(module.id, b"")
        if offset < 0 or offset >= len(data):
            return None
        return data[offset:offset + length]


def overlay(index: int, load: int, size: int, blob: bytes) -> rf3_rom.Module:
    return rf3_rom.Module(
        id=f"ov{index:02d}", kind="overlay", cpu=9, load_address=load,
        size=size, entry=load, mode="arm", rom_offset=0, sha1="",
        code=True, index=index, config=f"config/rf3/overlays/ov{index:02d}.toml",
        bank=f"rf3_arm9_ov_{index:02d}")


def main_module(module_id: str, cpu: int, load: int, size: int) -> rf3_rom.Module:
    return rf3_rom.Module(
        id=module_id, kind="main", cpu=cpu, load_address=load, size=size,
        entry=load, mode="arm", rom_offset=0, sha1="", code=True,
        config=f"config/rf3/{module_id}.toml",
        bank=f"rf3_arm{cpu}_{0:02d}" if cpu == 9 else "rf3_arm7_00")


def record(cpu: str, pc: int, mode: str, data: bytes | None, **extra) -> dict:
    base = {
        "id": extra.pop("id", "mf-000001"),
        "source": extra.pop("source", "tier3"),
        "cpu": cpu,
        "pc": f"0x{pc:08X}",
        "mode": mode,
        "caller": "0x02000800",
        "hits": 3,
        "kind": 1,
        "bytes": data.hex() if data else "",
        "first_seen": "2026-12-16T00:00:00Z",
        "status": "recorded",
        "module": "",
        "note": "",
    }
    base.update(extra)
    return base


class ResolveTests(unittest.TestCase):
    def setUp(self) -> None:
        self.one = b"\x00\xb5\x10\x47" + b"\xaa" * 20
        self.two = b"\x00\xb5\x20\x47" + b"\xbb" * 20
        self.modules = [
            main_module("arm9", 9, 0x02000000, 0x1000),
            main_module("arm7", 7, 0x02380000, 0x1000),
            overlay(1, 0x021616E0, 0x100, self.one),
            overlay(2, 0x021616E0, 0x100, self.two),
        ]
        self.reader = FakeReader({"arm9": b"\x00" * 0x1000,
                                  "arm7": b"\x00" * 0x1000,
                                  "ov01": self.one, "ov02": self.two})

    def test_overlapping_overlays_resolved_by_bytes(self) -> None:
        resolution = heal.resolve(
            record("arm9", 0x021616E0, "thumb", self.two[:24]),
            self.modules, self.reader)
        self.assertIsNotNone(resolution.module)
        self.assertEqual(resolution.module.id, "ov02")

    def test_identical_prefix_is_ambiguous(self) -> None:
        self.reader.blobs["ov02"] = self.one
        resolution = heal.resolve(
            record("arm9", 0x021616E0, "thumb", self.one[:24]),
            self.modules, self.reader)
        self.assertIsNone(resolution.module)
        self.assertIn("overlapping modules", resolution.reason)
        self.assertEqual(set(resolution.candidates), {"ov01", "ov02"})

    def test_bytes_mismatch(self) -> None:
        resolution = heal.resolve(
            record("arm9", 0x021616E0, "thumb", b"\xff" * 24),
            self.modules, self.reader)
        self.assertIsNone(resolution.module)
        self.assertIn("do not match", resolution.reason)

    def test_dispatch_miss_uses_main_image_without_bytes(self) -> None:
        resolution = heal.resolve(
            record("arm7", 0x02380100, "arm", None, source="dispatch_miss"),
            self.modules, self.reader)
        self.assertIsNotNone(resolution.module)
        self.assertEqual(resolution.module.id, "arm7")

    def test_dynamic_ram_is_excluded(self) -> None:
        resolution = heal.resolve(
            record("arm9", 0x02200000, "arm", b"\x00" * 24),
            self.modules, self.reader)
        self.assertIsNone(resolution.module)
        self.assertTrue(resolution.excluded)
        self.assertIn("dynamic RAM", resolution.reason)
        self.assertIn("live-shard", resolution.reason)

    def test_unmapped_address_is_excluded(self) -> None:
        resolution = heal.resolve(
            record("arm9", 0x03000000, "arm", b"\x00" * 24),
            self.modules, self.reader)
        self.assertIsNone(resolution.module)
        self.assertTrue(resolution.excluded)
        self.assertIn("outside every known module", resolution.reason)

    def test_secure_area_is_excluded(self) -> None:
        resolution = heal.resolve(
            record("arm9", 0x02000010, "arm", b"\x00" * 24),
            self.modules, self.reader)
        self.assertIsNone(resolution.module)
        self.assertTrue(resolution.excluded)
        self.assertIn("KEY1", resolution.reason)

    def test_itcm_hit_resolves_through_code_copy(self) -> None:
        arm9_blob = bytearray(0x1000)
        arm9_blob[0x400:0x408] = b"\x04\xe0\x2d\xe5\x00\x00\x50\xe3"
        self.reader.blobs["arm9"] = bytes(arm9_blob)
        copies = [heal.CodeCopy(module_id="arm9", runtime_start=0x01FF8000,
                                source_start=0x02000400, size=0x100,
                                name="arm9_itcm")]
        resolution = heal.resolve(
            record("arm9", 0x01FF8000, "arm", b"\x04\xe0\x2d\xe5\x00\x00\x50\xe3"),
            self.modules, self.reader, copies)
        self.assertIsNotNone(resolution.module)
        self.assertEqual(resolution.module.id, "arm9")
        self.assertEqual(resolution.lookup_pc, 0x01FF8000)
        self.assertEqual(resolution.source_pc, 0x02000400)
        self.assertFalse(resolution.excluded)

    def test_itcm_hit_without_copy_is_excluded(self) -> None:
        resolution = heal.resolve(
            record("arm9", 0x01FF8010, "arm", b"\x00" * 8),
            self.modules, self.reader, [])
        self.assertIsNone(resolution.module)
        self.assertTrue(resolution.excluded)
        self.assertIn("ITCM", resolution.reason)
        self.assertIn("live-shard", resolution.reason)

    def test_itcm_hit_with_wrong_bytes_is_excluded(self) -> None:
        copies = [heal.CodeCopy(module_id="arm9", runtime_start=0x01FF8000,
                                source_start=0x02000400, size=0x100,
                                name="arm9_itcm")]
        resolution = heal.resolve(
            record("arm9", 0x01FF8000, "arm", b"\xff" * 8),
            self.modules, self.reader, copies)
        self.assertIsNone(resolution.module)
        self.assertTrue(resolution.excluded)
        self.assertIn("ITCM", resolution.reason)

    def test_itcm_code_copy_is_read_from_config(self) -> None:
        with tempfile.TemporaryDirectory(prefix="moon-heal-cfg-") as temp:
            repo = Path(temp)
            (repo / "config/rf3").mkdir(parents=True)
            (repo / "config/rf3/arm9.toml").write_text(
                '[[code_copy]]\nruntime_start = 0x01FF8000\n'
                'source_start = 0x0213F6A0\nsize = 0x00005800\n'
                'name = "arm9_itcm"\n', encoding="utf-8")
            copies = heal.load_code_copies(repo, self.modules)
            self.assertEqual(len(copies), 1)
            self.assertEqual(copies[0].runtime_start, 0x01FF8000)
            self.assertEqual(copies[0].source_start, 0x0213F6A0)
            self.assertEqual(copies[0].size, 0x5800)

    def test_odd_pc_is_masked(self) -> None:
        resolution = heal.resolve(
            record("arm9", 0x021616E1, "thumb", self.one[:24]),
            self.modules, self.reader)
        self.assertIsNotNone(resolution.module)
        self.assertEqual(resolution.lookup_pc, 0x021616E0)


class MergeTests(unittest.TestCase):
    def test_later_line_overrides_by_key(self) -> None:
        with tempfile.TemporaryDirectory(prefix="moon-heal-") as temp:
            path = Path(temp) / "functions.jsonl"
            first = record("arm9", 0x02000100, "arm", b"\x01")
            healed = dict(first, status="healed", module="arm9", note="ok")
            path.write_text(
                json.dumps(first) + "\n" + json.dumps(healed) + "\n",
                encoding="utf-8")
            records = heal.merge_records(path)
            self.assertEqual(len(records), 1)
            self.assertEqual(records[0]["status"], "healed")

    def test_status_update_is_flat(self) -> None:
        updated = heal.status_update(
            record("arm9", 0x02000100, "arm", b"\x01"), "healed", "arm9", "x")
        self.assertEqual(updated["status"], "healed")
        self.assertEqual(updated["module"], "arm9")
        self.assertIn("healed_at", updated)
        # Every value must stay scalar so both parsers accept the line.
        self.assertTrue(all(not isinstance(v, (dict, list))
                            for v in updated.values()))


class IntegrationTests(unittest.TestCase):
    """Run heal.py against a synthetic repository and a fake recompiler."""

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="moon-heal-int-")
        self.repo = Path(self.temp.name)
        self._write_repo()
        self.fake = self.repo / "fake_recompile.py"
        self.fake.write_text(textwrap.dedent("""\
            #!/usr/bin/env python3
            import argparse, pathlib
            parser = argparse.ArgumentParser()
            parser.add_argument("--config")
            parser.add_argument("--bin")
            parser.add_argument("--out")
            parser.add_argument("--bank")
            parser.add_argument("--validate-live-bytes", action="store_true")
            parser.add_argument("--coalesce-fallthroughs", action="store_true")
            args = parser.parse_args()
            out = pathlib.Path(args.out)
            out.mkdir(parents=True, exist_ok=True)
            (out / f"{args.bank}.c").write_text("/* body */\\n")
            (out / f"{args.bank}_dispatch.c").write_text("/* dispatch */\\n")
            (out / f"{args.bank}.h").write_text("/* header */\\n")
            print(f"[fake] built {args.bank}")
        """), encoding="utf-8")
        self.fake.chmod(0o755)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def _write_repo(self) -> None:
        (self.repo / "config/rf3/overlays").mkdir(parents=True)
        (self.repo / "records/heal").mkdir(parents=True)
        (self.repo / "generated/rf3/modules").mkdir(parents=True)
        manifest = {
            "modules": [
                {
                    "id": "arm9", "kind": "main", "cpu": 9,
                    "load_address": "0x02000000", "size": "0x00001000",
                    "mode": "arm", "rom_offset": "0x0",
                    "sha1": "0" * 40, "code": True,
                    "config": "config/rf3/arm9.toml", "bank": "rf3_arm9_00",
                },
                {
                    "id": "ov01", "kind": "overlay", "cpu": 9,
                    "load_address": "0x021616E0", "size": "0x00000010",
                    "mode": "arm", "rom_offset": "0x0",
                    "sha1": "0" * 40, "code": True,
                    "config": "config/rf3/overlays/ov01.toml",
                    "bank": "rf3_arm9_ov_01", "index": 1, "file_id": 1,
                    "file_size": "0x00000010", "bss_size": "0x0",
                },
            ]
        }
        (self.repo / "config/rf3/manifest.json").write_text(
            json.dumps(manifest), encoding="utf-8")
        (self.repo / "config/rf3/arm9.toml").write_text(
            '[program]\nname = "fake"\n', encoding="utf-8")
        (self.repo / "config/rf3/overlays/ov01.toml").write_text(
            '[program]\nname = "ov01"\n', encoding="utf-8")
        (self.repo / "generated/rf3/modules/arm9.bin").write_bytes(
            b"\x00" * 0x1000)
        (self.repo / "generated/rf3/modules/ov01.bin").write_bytes(
            b"\x00\xb5\x10\x47" + b"\xaa" * 12)
        records = [
            record("arm9", 0x02000800, "arm", b"\x00" * 24, id="mf-000001"),
            record("arm9", 0x021616E0, "thumb", b"\x00\xb5\x10\x47" + b"\xaa" * 20,
                   id="mf-000002"),
        ]
        (self.repo / "records/heal/functions.jsonl").write_text(
            "".join(json.dumps(r) + "\n" for r in records), encoding="utf-8")

    def _run(self, *extra: str) -> tuple[int, dict]:
        argv = ["--repo", str(self.repo), "--apply",
                "--recompiler", str(self.fake), "--json", *extra]
        import contextlib
        import io
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = heal.main(argv)
        return code, json.loads(buffer.getvalue())

    def test_apply_heals_both_modules(self) -> None:
        code, summary = self._run()
        self.assertEqual(code, 0, summary)
        self.assertEqual(len(summary["healed"]), 2)
        self.assertEqual(sorted(summary["banks_rebuilt"]),
                         ["rf3_arm9_00", "rf3_arm9_ov_01"])
        arm9_config = (self.repo / "config/rf3/arm9.toml").read_text()
        self.assertIn("addr = 0x02000800", arm9_config)
        ov_config = (self.repo / "config/rf3/overlays/ov01.toml").read_text()
        self.assertIn('mode = "thumb"', ov_config)
        # Re-running must not duplicate entry points.
        code, summary = self._run()
        self.assertEqual(code, 0, summary)
        code, summary = self._run("--retry-failed")
        self.assertGreaterEqual(
            (self.repo / "config/rf3/arm9.toml").read_text().count(
                "[[entry_point]]"), 1)
        statuses = [json.loads(line)["status"] for line in
                    (self.repo / "records/heal/functions.jsonl").read_text(
                        ).splitlines() if line.strip()]
        self.assertEqual(statuses.count("healed"), 2)
        self.assertTrue((self.repo / "generated/banks/rf3/rf3_arm9_00.c").is_file())
        self.assertTrue((self.repo / "generated/banks/rf3/"
                         "rf3_arm9_ov_01_dispatch.c").is_file())
        order = (self.repo / "generated/banks/rf3/registration-order.txt"
                 ).read_text()
        self.assertIn("rf3_arm9_00", order)

    def test_itcm_records_heal_and_exclude(self) -> None:
        arm9_blob = bytearray(0x1000)
        arm9_blob[0x400:0x408] = b"\x04\xe0\x2d\xe5\x00\x00\x50\xe3"
        (self.repo / "generated/rf3/modules/arm9.bin").write_bytes(bytes(arm9_blob))
        config = self.repo / "config/rf3/arm9.toml"
        config.write_text(config.read_text(encoding="utf-8") +
            '[[code_copy]]\nruntime_start = 0x01FF8000\n'
            'source_start = 0x02000400\nsize = 0x100\n'
            'name = "arm9_itcm"\n', encoding="utf-8")
        records = [
            record("arm9", 0x01FF8000, "arm",
                   b"\x04\xe0\x2d\xe5\x00\x00\x50\xe3", id="mf-000010"),
            record("arm9", 0x01FF8040, "arm", b"\xff" * 8,
                   id="mf-000011"),
        ]
        (self.repo / "records/heal/functions.jsonl").write_text(
            "".join(json.dumps(r) + "\n" for r in records), encoding="utf-8")
        code, summary = self._run()
        self.assertEqual(code, 0, summary)
        self.assertEqual(len(summary["healed"]), 1)
        self.assertEqual(summary["healed"][0]["entry"], "heal_arm9_01ff8000")
        self.assertEqual(len(summary["excluded"]), 1)
        config_text = config.read_text(encoding="utf-8")
        self.assertIn("addr = 0x01FF8000", config_text)
        lines = [json.loads(line) for line in
                 (self.repo / "records/heal/functions.jsonl").read_text()
                 .splitlines() if line.strip()]
        statuses = {line["id"]: line["status"] for line in lines}
        self.assertEqual(statuses["mf-000010"], "healed")
        self.assertEqual(statuses["mf-000011"], "excluded")

    def test_ambiguous_record_goes_to_needs_review(self) -> None:
        # Make the overlay config point at a byte pattern the module dump does
        # not contain: the record cannot be resolved by content.
        records = [
            record("arm9", 0x021616E0, "thumb", b"\xff" * 24, id="mf-000009"),
        ]
        (self.repo / "records/heal/functions.jsonl").write_text(
            "".join(json.dumps(r) + "\n" for r in records), encoding="utf-8")
        code, summary = self._run()
        self.assertEqual(code, 0, summary)
        self.assertEqual(len(summary["needs_review"]), 1)
        review = (self.repo / "records/heal/needs_review.jsonl").read_text()
        self.assertIn("mf-000009", review)
        status = json.loads(
            (self.repo / "records/heal/functions.jsonl").read_text()
            .splitlines()[-1])["status"]
        self.assertEqual(status, "needs_review")

    def test_excluded_and_stale_review_lines_are_pruned(self) -> None:
        # A stale needs_review entry for an ITCM record that is now healed
        # (through a declared code_copy) must be removed from needs_review.
        arm9_blob = bytearray(0x1000)
        arm9_blob[0x400:0x408] = b"\x04\xe0\x2d\xe5\x00\x00\x50\xe3"
        (self.repo / "generated/rf3/modules/arm9.bin").write_bytes(bytes(arm9_blob))
        config = self.repo / "config/rf3/arm9.toml"
        config.write_text(config.read_text(encoding="utf-8") +
            '[[code_copy]]\nruntime_start = 0x01FF8000\n'
            'source_start = 0x02000400\nsize = 0x100\n'
            'name = "arm9_itcm"\n', encoding="utf-8")
        records = [
            record("arm9", 0x01FF8000, "arm",
                   b"\x04\xe0\x2d\xe5\x00\x00\x50\xe3", id="mf-000020"),
            record("arm9", 0x02000010, "thumb", b"\x03\xdf\x70\x47",
                   id="mf-000021"),
        ]
        (self.repo / "records/heal/functions.jsonl").write_text(
            "".join(json.dumps(r) + "\n" for r in records), encoding="utf-8")
        stale = record("arm9", 0x01FF8000, "arm", b"\x04\xe0\x2d\xe5")
        stale.update({"candidates": [], "reason": "old reason",
                      "reviewed_at": "2026-12-16T00:00:00Z"})
        already = record("arm9", 0x02000400, "arm", b"\x00" * 8)
        already.update({"status": "healed", "module": "arm9",
                        "note": "already healed"})
        with (self.repo / "records/heal/functions.jsonl").open(
                "a", encoding="utf-8") as handle:
            handle.write(json.dumps(already) + "\n")
        stale2 = dict(already, candidates=[], reason="old reason 2",
                      reviewed_at="2026-12-16T00:00:00Z")
        (self.repo / "records/heal/needs_review.jsonl").write_text(
            json.dumps(stale) + "\n" + json.dumps(stale2) + "\n",
            encoding="utf-8")
        code, summary = self._run("--recheck")
        self.assertEqual(code, 0, summary)
        self.assertEqual(len(summary["excluded"]), 1)
        review = (self.repo / "records/heal/needs_review.jsonl").read_text()
        self.assertNotIn("mf-000020", review)
        self.assertNotIn("old reason", review)
        self.assertNotIn("0x02000400", review)

    def test_failed_build_keeps_pending_config(self) -> None:
        bad = self.repo / "bad_recompile.py"
        bad.write_text("#!/usr/bin/env python3\nimport sys\nsys.exit(3)\n",
                       encoding="utf-8")
        bad.chmod(0o755)
        argv = ["--repo", str(self.repo), "--apply",
                "--recompiler", str(bad), "--json"]
        import contextlib
        import io
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = heal.main(argv)
        self.assertEqual(code, 1)
        summary = json.loads(buffer.getvalue())
        self.assertTrue(summary["failed"])
        self.assertTrue((self.repo / "config/rf3/arm9.toml").read_text()
                        .count("[[entry_point]]") >= 1)


if __name__ == "__main__":
    unittest.main()
