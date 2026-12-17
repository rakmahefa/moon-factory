"""Tests for tools/hooks.py codegen and validation."""

from __future__ import annotations

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2] / "tools"


def load_hooks_module():
    spec = importlib.util.spec_from_file_location("moon_hooks", TOOLS / "hooks.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


hooks = load_hooks_module()


def entry(**overrides) -> dict:
    base = {
        "id": "mfhook.arm9.02000800.arm",
        "name": "arm9_entry",
        "category": "boot",
        "description": "reset",
        "module": "arm9",
        "address": "0x02000800",
        "mode": "arm",
        "source": "seed",
        "enabled": True,
    }
    base.update(overrides)
    return base


class HookCodegenTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="moon-hooks-")
        self.root = Path(self.temp.name)
        self.catalog = self.root / "catalog.jsonl"
        self.out = self.root / "generated"
        self.repo = self.root

    def tearDown(self) -> None:
        self.temp.cleanup()

    def write(self, *entries: dict) -> None:
        self.catalog.write_text(
            "".join(json.dumps(item) + "\n" for item in entries),
            encoding="utf-8")

    def run_tool(self, *extra: str) -> int:
        return hooks.main(["--repo", str(self.repo), "--catalog",
                           str(self.catalog), "--out-dir", str(self.out),
                           *extra])

    def test_generates_header_and_source(self) -> None:
        self.write(entry(
            id="mfhook.ov01.021616e0.thumb",
            module="ov01", address="0x021616E0", mode="thumb",
            description='quote " and \\ backslash', category="overlay"))
        self.assertEqual(self.run_tool(), 0)
        header = (self.out / "hook_catalog.generated.h").read_text()
        source = (self.out / "hook_catalog.generated.cpp").read_text()
        self.assertIn("generated_hooks()", header)
        self.assertIn("mfhook.ov01.021616e0.thumb", source)
        self.assertIn('\\"', source)
        self.assertIn("\\\\", source)
        self.assertIn("0x021616E0u", source)
        self.assertIn("kHookCount = 1", source)

    def test_empty_catalog_is_valid(self) -> None:
        self.catalog.write_text("", encoding="utf-8")
        self.assertEqual(self.run_tool(), 0)
        source = (self.out / "hook_catalog.generated.cpp").read_text()
        self.assertIn("kHookCount = 0", source)
        self.assertIn("nullptr", source)

    def test_duplicate_id_rejected(self) -> None:
        self.write(entry(), entry(name="other"))
        self.assertEqual(self.run_tool(), 1)
        self.assertFalse((self.out / "hook_catalog.generated.cpp").exists())

    def test_duplicate_target_same_module_rejected(self) -> None:
        self.write(entry(), entry(id="mfhook.arm9.other"))
        self.assertEqual(self.run_tool(), 1)

    def test_overlay_addresses_may_repeat_across_modules(self) -> None:
        self.write(entry(id="a", module="ov01", address="0x021616E0"),
                   entry(id="b", module="ov02", address="0x021616E0"))
        self.assertEqual(self.run_tool(), 0)

    def test_invalid_mode_and_address_rejected(self) -> None:
        self.write(entry(mode="armx"))
        self.assertEqual(self.run_tool(), 1)
        self.write(entry(address="0x1_0000_0000"))
        self.assertEqual(self.run_tool(), 1)

    def test_check_mode_writes_nothing(self) -> None:
        self.write(entry())
        self.assertEqual(self.run_tool("--check"), 0)
        self.assertFalse(self.out.exists())

    def test_generated_source_compiles_shape(self) -> None:
        self.write(entry())
        self.assertEqual(self.run_tool(), 0)
        source = (self.out / "hook_catalog.generated.cpp").read_text()
        # One aggregate initialiser with all eight GeneratedHook fields.
        row = [line for line in source.splitlines()
               if "mfhook.arm9.02000800.arm" in line][0]
        self.assertEqual(row.count(",") >= 7, True)
        self.assertIn('"boot"', row)
        self.assertIn("true", row)

    def test_multiline_description_is_escaped(self) -> None:
        self.write(entry(description="line one\nline two"))
        self.assertEqual(self.run_tool(), 0)
        source = (self.out / "hook_catalog.generated.cpp").read_text()
        self.assertIn("line one\\nline two", source)


if __name__ == "__main__":
    unittest.main()
