import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
_HAS_UNIXNU_BASE = (DEVICE.parent / ".bk-cache/pinned-unixnu").is_dir() or (
    DEVICE.parent.parent / "UniXNU"
).is_dir()


def _load_real_bindings():
    spec = importlib.util.spec_from_file_location(
        "enuma_real_bindings", DEVICE / "profiles/enuma/real-bindings.py")
    module = importlib.util.module_from_spec(spec)
    if _HAS_UNIXNU_BASE:
        spec.loader.exec_module(module)
        return module
    profile_dir = str(DEVICE / "profiles/enuma")
    added = profile_dir not in sys.path
    if added:
        sys.path.insert(0, profile_dir)
    try:
        import unixnu_pin
        with mock.patch.object(
            unixnu_pin, "resolve_and_verify_unixnu_base",
            return_value=DEVICE.parent.parent / "UniXNU",
        ):
            spec.loader.exec_module(module)
    finally:
        if added and profile_dir in sys.path:
            sys.path.remove(profile_dir)
    return module


bindings = _load_real_bindings()


def _has_source_input(inputs, rel_path):
    for item in inputs:
        if item.get("path") == rel_path and item.get("kind") == "source":
            if "sha256" in item:
                actual = hashlib.sha256((DEVICE / rel_path).read_bytes()).hexdigest()
                if actual != item["sha256"]:
                    raise AssertionError(f"sha256 mismatch for {rel_path}")
            return True
    return False


class RealBindingsTests(unittest.TestCase):
    def test_replacement_requires_one_exact_anchor(self):
        self.assertEqual(bindings.one("a-b", "-", ":"), "a:b")
        for source in ("ab", "a--b"):
            with self.assertRaisesRegex(ValueError, "anchor differs"):
                bindings.one(source, "-", ":")

    def test_three_groups_depend_on_generated_bootstrap_prelink(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for group in ("display", "hid", "pmgr"):
            node = profile["nodes"][group + "-binding"]
            self.assertIn({"node": "bootstrap-prelink", "kind": "generated"}, node["inputs"])
            self.assertTrue(node["command"][2].endswith(f"binding_{group}.py"))
            self.assertTrue(_has_source_input(node["inputs"], "profiles/enuma/bindings_common.py"))
            self.assertTrue(_has_source_input(node["inputs"], f"profiles/enuma/binding_{group}.py"))
            self.assertEqual(len(node["outputs"]), 3)
            self.assertTrue(node["outputs"][2].endswith(group + "-audit.tar"))

    def test_gpu_and_board_use_isolated_entry_scripts(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for node_name, script_name in (("gpu-binding", "binding_gpu.py"),
                                       ("board-drivers", "binding_board.py")):
            node = profile["nodes"][node_name]
            self.assertEqual(node["command"][1], f"profiles/enuma/{script_name}")
            self.assertTrue(_has_source_input(node["inputs"], "profiles/enuma/bindings_common.py"))
            self.assertTrue(_has_source_input(node["inputs"], f"profiles/enuma/{script_name}"))
            self.assertFalse(any("real-bindings.py" in item.get("path", "") for item in node["inputs"]))

    def test_pinned_display_and_hid_sources_match_declared_hashes(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for group in ("display", "hid"):
            node = profile["nodes"][group + "-binding"]
            source_inputs = [item for item in node["inputs"]
                             if "/external/enuma-full-ext/" in item.get("path", "")]
            self.assertEqual(len(source_inputs), 3 if group == "display" else 2)
            for item in source_inputs:
                self.assertRegex(item["sha256"], r"^[0-9a-f]{64}$")
                src_path = Path(item["path"])
                if src_path.is_file():
                    actual = hashlib.sha256(src_path.read_bytes()).hexdigest()
                    self.assertEqual(actual, item["sha256"])


if __name__ == "__main__":
    unittest.main()
