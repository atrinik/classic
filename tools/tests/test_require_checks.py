from __future__ import annotations

import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import unittest
from unittest import mock


MODULE_PATH = Path(__file__).resolve().parents[1] / "ci" / "require_checks.py"
SPEC = importlib.util.spec_from_file_location("require_checks", MODULE_PATH)
assert SPEC is not None and SPEC.loader is not None
require_checks = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(require_checks)


class RequireChecksTests(unittest.TestCase):
    def test_selected_component_must_succeed(self) -> None:
        require_checks.require_component("client", "true", "success")
        with self.assertRaisesRegex(require_checks.CheckResultError, "did not succeed"):
            require_checks.require_component("client", "true", "skipped")

    def test_unselected_component_may_be_skipped(self) -> None:
        require_checks.require_component("server", "false", "skipped")
        with self.assertRaisesRegex(
            require_checks.CheckResultError, "unexpected result"
        ):
            require_checks.require_component("server", "false", "success")

    def test_selected_native_windows_check_must_succeed(self) -> None:
        require_checks.require_component("native Windows", "true", "success")
        with self.assertRaisesRegex(require_checks.CheckResultError, "did not succeed"):
            require_checks.require_component("native Windows", "true", "skipped")

    def test_selected_integrated_check_must_succeed(self) -> None:
        require_checks.require_component("integrated", "true", "success")
        with self.assertRaisesRegex(require_checks.CheckResultError, "did not succeed"):
            require_checks.require_component("integrated", "true", "failure")

    def test_trusted_gpu_coverage_is_required_only_when_selected(self) -> None:
        require_checks.require_component("trusted GPU coverage", "true", "success")
        require_checks.require_component("trusted GPU coverage", "false", "skipped")
        with self.assertRaisesRegex(require_checks.CheckResultError, "did not succeed"):
            require_checks.require_component("trusted GPU coverage", "true", "failure")

    def classic_status(self, **overrides: str) -> int:
        arguments = {
            "classifier-result": "success",
            "gpu-shaders-result": "success",
            "dependency-inputs-result": "success",
            "core-result": "success",
            "client-required": "true",
            "client-result": "success",
            "gpu-coverage-required": "true",
            "gpu-coverage-result": "success",
            "server-required": "true",
            "server-result": "success",
            "integrated-required": "true",
            "integrated-result": "success",
            "windows-required": "true",
            "windows-result": "success",
        }
        arguments.update(
            {name.replace("_", "-"): value for name, value in overrides.items()}
        )
        command = ["require_checks.py", "classic"]
        for name, value in arguments.items():
            command += [f"--{name}", value]
        with (
            mock.patch.object(sys, "argv", command),
            contextlib.redirect_stdout(io.StringIO()),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            try:
                return require_checks.main()
            except SystemExit as error:
                return int(error.code or 0)

    def test_classic_aggregator_requires_the_whole_server_matrix(self) -> None:
        # GitHub folds the server variants into one result: any failed or
        # cancelled variant makes needs.server.result something but success.
        self.assertEqual(self.classic_status(), 0)
        for result in ("failure", "cancelled", "skipped", ""):
            with self.subTest(result=result):
                self.assertEqual(self.classic_status(server_result=result), 1)
        self.assertEqual(
            self.classic_status(server_required="false", server_result="skipped"), 0
        )
        for required in ("", "maybe"):
            with self.subTest(required=required):
                self.assertEqual(
                    self.classic_status(
                        server_required=required, server_result="skipped"
                    ),
                    1,
                )

    def test_missing_or_malformed_classifier_output_fails_closed(self) -> None:
        for required in ("", "TRUE", "yes", "0"):
            with self.subTest(required=required):
                with self.assertRaisesRegex(
                    require_checks.CheckResultError, "exactly true or false"
                ):
                    require_checks.require_component("client", required, "skipped")

    def test_classifier_and_core_results_must_be_exact_success(self) -> None:
        for result in ("", "skipped", "failure", "cancelled"):
            with self.subTest(result=result):
                with self.assertRaises(require_checks.CheckResultError):
                    require_checks.require_success("core", result)


if __name__ == "__main__":
    unittest.main()
