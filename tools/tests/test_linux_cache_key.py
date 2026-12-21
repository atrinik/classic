from __future__ import annotations

from pathlib import Path
import re
import tempfile
import unittest

from tools.ci import linux_cache_key


COMMIT = "a" * 40
DIGEST = "sha256:" + "b" * 64


class LinuxCacheKeyTests(unittest.TestCase):
    def test_trust_scopes_are_isolated(self) -> None:
        self.assertEqual(
            linux_cache_key.cache_scope("push", "refs/heads/main", "", COMMIT),
            "trusted-main",
        )
        self.assertEqual(
            linux_cache_key.cache_scope(
                "pull_request", "refs/pull/85/merge", "85", COMMIT
            ),
            "pr-85",
        )
        self.assertEqual(
            linux_cache_key.cache_scope("merge_group", "refs/heads/queue", "", COMMIT),
            f"merge-{COMMIT}",
        )
        self.assertEqual(
            linux_cache_key.cache_scope(
                "workflow_dispatch", "refs/heads/benchmark", "", COMMIT
            ),
            f"dispatch-{COMMIT}",
        )
        with self.assertRaises(linux_cache_key.CacheKeyError):
            linux_cache_key.cache_scope(
                "push", "refs/heads/untrusted", "", COMMIT
            )

    def test_manual_dispatch_cache_is_commit_bound(self) -> None:
        first = linux_cache_key.cache_scope(
            "workflow_dispatch", "refs/heads/benchmark", "", COMMIT
        )
        second = linux_cache_key.cache_scope(
            "workflow_dispatch", "refs/heads/benchmark", "", "c" * 40
        )
        self.assertNotEqual(first, second)
        self.assertNotEqual(first, "trusted-main")

    def test_every_material_input_invalidates_the_prefix(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            materials = [root / "contract.txt", root / "flags.txt"]
            for material in materials:
                material.write_text("flags=-O2\n", encoding="utf-8")
            arguments = {
                "component": "server-coverage",
                "event": "pull_request",
                "ref": "refs/pull/85/merge",
                "pr_number": "85",
                "commit": COMMIT,
                "image_digest": DIGEST,
                "compiler": "gcc-15.2.0",
                "epoch": "1",
                "materials": [material.name for material in materials],
                "root": root,
            }
            original = linux_cache_key.build_prefix(**arguments)
            variants = (
                {"image_digest": "sha256:" + "c" * 64},
                {"compiler": "gcc-15.2.1"},
                {"epoch": "2"},
                {"component": "client"},
                {"component": "server-release"},
                {"component": "server-sanitizers"},
            )
            for change in variants:
                with self.subTest(change=change):
                    changed = dict(arguments)
                    changed.update(change)
                    self.assertNotEqual(
                        original, linux_cache_key.build_prefix(**changed)
                    )
            for material in materials:
                with self.subTest(material=material.name):
                    material.write_text("flags=-O3\n", encoding="utf-8")
                    self.assertNotEqual(
                        original, linux_cache_key.build_prefix(**arguments)
                    )
                    material.write_text("flags=-O2\n", encoding="utf-8")

    def test_workflows_use_exactly_the_supported_components(self) -> None:
        variants = ("coverage", "release", "sanitizers")
        used = set()
        for path in (linux_cache_key.ROOT / ".github/workflows").glob("*.yml"):
            text = path.read_text(encoding="utf-8")
            for value in re.findall(
                r"linux_cache_key\.py \\\n\s+--component (.+) \\\n", text
            ):
                value = value.strip("'\"")
                if "${{ matrix.variant }}" in value:
                    self.assertIn(f"variant: [{', '.join(variants)}]", text)
                    used.update(
                        value.replace("${{ matrix.variant }}", variant)
                        for variant in variants
                    )
                else:
                    used.add(value)
        self.assertEqual(used, linux_cache_key.COMPONENTS)

    def test_unsafe_or_missing_materials_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with self.assertRaises(linux_cache_key.CacheKeyError):
                linux_cache_key.material_digest(["../escape"], root)
            with self.assertRaises(linux_cache_key.CacheKeyError):
                linux_cache_key.material_digest(["missing"], root)

    def test_material_symlinks_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)
            root = temporary / "root"
            outside = temporary / "outside"
            root.mkdir()
            outside.mkdir()
            material = outside / "material.txt"
            material.write_text("flags=-O2\n", encoding="utf-8")

            (root / "final-link").symlink_to(material)
            (root / "ancestor-link").symlink_to(outside, target_is_directory=True)
            for value in ("final-link", "ancestor-link/material.txt"):
                with self.subTest(value=value):
                    with self.assertRaises(linux_cache_key.CacheKeyError):
                        linux_cache_key.material_digest([value], root)


if __name__ == "__main__":
    unittest.main()
