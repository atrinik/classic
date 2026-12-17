from __future__ import annotations

import importlib.machinery
import importlib.util
import json
from pathlib import Path
import re
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools/dev/run-local"
loader = importlib.machinery.SourceFileLoader("run_local", str(SCRIPT))
spec = importlib.util.spec_from_loader("run_local", loader)
assert spec is not None
run_local = importlib.util.module_from_spec(spec)
loader.exec_module(run_local)


class RunLocalTests(unittest.TestCase):
    def test_images_match_gpu_qualification_pins(self) -> None:
        workflow = (ROOT / ".github/workflows/gpu-qualification.yml").read_text()
        pins = dict(re.findall(r"^  (CLASSIC_LINUX(?:_RUNTIME)?_IMAGE): (\S+)$", workflow, re.M))
        self.assertEqual(run_local.BUILD_IMAGE, pins["CLASSIC_LINUX_IMAGE"])
        self.assertEqual(run_local.RUNTIME_IMAGE, pins["CLASSIC_LINUX_RUNTIME_IMAGE"])

    def test_server_command_uses_state_port_and_no_publication(self) -> None:
        command = run_local.server_command("name", 40123, Path("/r"), Path("/s"))
        self.assertIn("--port_quic=40123", command)
        self.assertIn("--port_mapping=off", command)
        self.assertIn("--server_public=false", command)
        self.assertIn("--datapath=/state/server-data", command)
        self.assertIn("type=bind,source=/s,target=/state", command)
        self.assertIn(f"type=bind,source={ROOT},target=/workspace,readonly", command)
        self.assertEqual(command[command.index("--network") + 1], "host")

    def test_x11_hostname_is_dropped_only_when_it_is_the_hosts(self) -> None:
        report = {"docker_arguments": ["--user", "1:1", "--hostname", "here", "--env", "DISPLAY=:0"]}
        result = SimpleNamespace(returncode=0, stdout=json.dumps(report), stderr="")
        with mock.patch.object(run_local.subprocess, "run", return_value=result) as run, \
             mock.patch.object(run_local.socket, "gethostname", return_value="here"):
            self.assertEqual(run_local.desktop_arguments("x11", "nvidia", [], True),
                             ["--user", "1:1", "--env", "DISPLAY=:0"])
        self.assertIn("--audio", run.call_args.args[0])
        with mock.patch.object(run_local.subprocess, "run", return_value=result), \
             mock.patch.object(run_local.socket, "gethostname", return_value="elsewhere"):
            with self.assertRaises(run_local.RunError):
                run_local.desktop_arguments("x11", "nvidia", [], False)

    def test_failed_capability_probe_is_reported(self) -> None:
        result = SimpleNamespace(returncode=2, stdout="", stderr="x11-display: use a local :N display")
        with mock.patch.object(run_local.subprocess, "run", return_value=result):
            with self.assertRaisesRegex(run_local.RunError, "x11-display"):
                run_local.desktop_arguments("x11", "mesa", [Path("/dev/dri/renderD128")], False)

    def test_client_connects_to_the_servers_certificate_without_metaserver(self) -> None:
        build = ROOT / "build/integrated-linux-debug"
        command = run_local.client_command("c", 40123, "ab" * 32, build, Path("/r"), Path("/s"),
                                           ["--device", "/dev/dri/renderD128"], ["--extra"])
        self.assertIn(f"--server=127.0.0.1 40123 {'ab' * 32}", command)
        self.assertIn("--nometa", command)
        self.assertIn("/workspace/build/integrated-linux-debug/client/atrinik", command)
        self.assertIn("ATRINIK_CONFIG_DIR=/state/client-config", command)
        self.assertEqual(command[-1], "--extra")

    def test_client_requires_an_explicit_gpu(self) -> None:
        with mock.patch("sys.stderr"), self.assertRaises(SystemExit):
            run_local.main(["--no-build"])

    def test_server_runtime_links_build_outputs_and_seeds_private_state(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build = root / "build/integrated-linux-debug"
            for name in ("atrinik-server", "libplugin_arena.so", "libplugin_python.so"):
                (build / "server").mkdir(parents=True, exist_ok=True)
                (build / "server" / name).touch()
            for name in ("lib", "maps"):
                (root / "server/runtime/content" / name).mkdir(parents=True)
            (root / "server/install_data/keys").mkdir(parents=True)
            state = root / "state"
            state.mkdir()
            with mock.patch.object(run_local, "ROOT", root):
                run_local.prepare_server_runtime(build, build / "run-local", state)
            runtime = build / "run-local/server"
            self.assertEqual(str((runtime / "atrinik-server").readlink()),
                             "/workspace/build/integrated-linux-debug/server/atrinik-server")
            self.assertEqual(str((runtime / "data").readlink()), "/state/server-data")
            self.assertEqual((state / "server-data").stat().st_mode & 0o777, 0o700)
            self.assertTrue((state / "server-data/keys").is_dir())
            self.assertTrue((state / "client-config").is_dir())


if __name__ == "__main__":
    unittest.main()
