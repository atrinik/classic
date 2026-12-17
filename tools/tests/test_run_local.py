from __future__ import annotations

import importlib.machinery
import importlib.util
import itertools
import json
import os
from pathlib import Path
import re
import signal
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
        self.assertIn(run_local.BUILD_IMAGE, (ROOT / "README.md").read_text())

    def test_containers_are_hardened(self) -> None:
        build = ROOT / "build/integrated-linux-debug"
        for command in (run_local.build_command("b", "linux-debug"),
                        run_local.server_command("s", 40123, Path("/r"), Path("/s")),
                        run_local.client_command("c", 40123, "ab" * 32, build, Path("/r"),
                                                 Path("/s"), [], [])):
            self.assertIn("--init", command)
            self.assertEqual(command[command.index("--cap-drop") + 1], "ALL")
            self.assertEqual(command[command.index("--security-opt") + 1], "no-new-privileges")

    def test_each_state_has_its_own_session_directory(self) -> None:
        build = ROOT / "build/integrated-linux-debug"
        self.assertEqual(run_local.session_directory(build, None), build / "run-local/default")
        self.assertEqual(run_local.session_directory(build, ROOT / "build/books"),
                         build / "run-local/build-books")
        elsewhere = run_local.session_directory(build, Path("/srv/x y"))
        self.assertRegex(elsewhere.name, r"^x_y-[0-9a-f]{12}$")
        self.assertNotEqual(elsewhere, run_local.session_directory(build, Path("/tmp/x y")))

    def test_state_must_not_contain_the_checkout(self) -> None:
        for state in (ROOT, ROOT.parent, Path("/"), Path.home().resolve()):
            with self.assertRaises(run_local.RunError):
                run_local.check_state(state)
        run_local.check_state(ROOT / "build/state")

    def test_a_state_directory_is_used_by_one_run_at_a_time(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            lock = run_local.lock_directory(Path(directory) / "session", "lock")
            try:
                with self.assertRaisesRegex(run_local.RunError, "another run-local"):
                    run_local.lock_directory(Path(directory) / "session", "lock")
            finally:
                lock.close()
            run_local.lock_directory(Path(directory) / "session", "lock").close()

    def test_containers_are_stopped_by_name_even_before_they_start(self) -> None:
        containers = run_local.Containers()
        with mock.patch.object(run_local.subprocess, "Popen",
                               side_effect=OSError("docker vanished")), \
             self.assertRaises(OSError):
            containers.start("atrinik-run-local-server-1", ["true"])
        with mock.patch.object(run_local.subprocess, "run") as run:
            containers.stop_all()
        self.assertEqual([call.args[0] for call in run.call_args_list],
                         [["docker", "stop", "--time", "10", "atrinik-run-local-server-1"],
                          ["docker", "rm", "--force", "atrinik-run-local-server-1"]])

    def test_main_stops_the_server_when_the_client_cannot_start(self) -> None:
        server = mock.Mock()
        server.poll.side_effect = itertools.chain([None], itertools.repeat(0))
        before = {number: signal.getsignal(number) for number in run_local.SIGNALS}
        with tempfile.TemporaryDirectory() as directory, \
             mock.patch.object(run_local, "ROOT", Path(directory)), \
             mock.patch.object(run_local, "desktop_arguments", return_value=[]), \
             mock.patch.object(run_local, "ensure_runtime_image"), \
             mock.patch.object(run_local, "prepare_server_runtime"), \
             mock.patch.object(run_local, "wait_for_server", return_value="ab" * 32), \
             mock.patch.object(run_local.subprocess, "Popen",
                               side_effect=[server, OSError("no docker")]), \
             mock.patch.object(run_local.subprocess, "run") as run, \
             mock.patch("sys.stdout"), mock.patch("sys.stderr"):
            code = run_local.main(["--no-build", "--gpu", "nvidia",
                                   "--state", str(Path(directory) / "state")])
            # The locks were released.
            run_local.lock_directory(Path(directory) / "state", ".run-local.lock").close()
        self.assertEqual(code, 2)
        removed = [call.args[0][-1] for call in run.call_args_list
                   if call.args[0][:3] == ["docker", "rm", "--force"]]
        self.assertEqual(len(removed), 2)
        self.assertTrue(removed[0].startswith("atrinik-run-local-client-"))
        self.assertTrue(removed[1].startswith("atrinik-run-local-server-"))
        self.assertEqual({number: signal.getsignal(number) for number in run_local.SIGNALS},
                         before)

    def test_a_state_in_use_by_another_preset_is_refused_before_building(self) -> None:
        with tempfile.TemporaryDirectory() as directory, \
             mock.patch.object(run_local, "ROOT", Path(directory)), \
             mock.patch.object(run_local, "sync_dependencies") as sync, \
             mock.patch("sys.stderr") as stderr:
            state = Path(directory) / "state"
            held = run_local.lock_directory(state, ".run-local.lock")
            try:
                code = run_local.main(["--preset", "linux-release", "--server-only",
                                       "--state", str(state)])
            finally:
                held.close()
        self.assertEqual(code, 2)
        sync.assert_not_called()
        self.assertIn("another run-local", "".join(
            call.args[0] for call in stderr.write.call_args_list))

    def test_a_signal_while_a_container_starts_still_removes_it(self) -> None:
        process = mock.Mock()
        process.poll.side_effect = itertools.chain([None, None], itertools.repeat(0))
        process.wait.side_effect = run_local.subprocess.TimeoutExpired("docker", 1)
        with mock.patch.object(run_local.subprocess, "run") as run:
            run_local.stop("c", process)
        commands = [call.args[0][:2] for call in run.call_args_list]
        self.assertEqual(commands, [["docker", "stop"], ["docker", "stop"], ["docker", "rm"]])

    def test_only_the_first_signal_counts(self) -> None:
        self.addCleanup(setattr, run_local, "stop_signal", None)
        run_local.request_stop(signal.SIGHUP, None)
        run_local.request_stop(signal.SIGTERM, None)
        with self.assertRaises(run_local.Interrupted) as raised:
            run_local.check_stop()
        self.assertEqual(raised.exception.signum, signal.SIGHUP)

    def test_waits_notice_a_stop_request(self) -> None:
        self.addCleanup(setattr, run_local, "stop_signal", None)
        process = mock.Mock()
        process.poll.return_value = None
        run_local.stop_signal = signal.SIGTERM
        with self.assertRaises(run_local.Interrupted):
            run_local.wait(process)
        with tempfile.TemporaryDirectory() as directory, \
             self.assertRaises(run_local.Interrupted):
            run_local.wait_for_server(process, Path(directory) / "server.log")
        with mock.patch.object(run_local.subprocess, "Popen") as popen, \
             self.assertRaises(run_local.Interrupted):
            run_local.Containers().start("c", ["true"])
        popen.assert_not_called()

    def test_ctrl_c_failing_a_child_reports_the_signal(self) -> None:
        def sync() -> None:
            os.kill(os.getpid(), signal.SIGINT)
            raise run_local.subprocess.CalledProcessError(-2, "sync")

        with tempfile.TemporaryDirectory() as directory, \
             mock.patch.object(run_local, "ROOT", Path(directory)), \
             mock.patch.object(run_local, "sync_dependencies", side_effect=sync), \
             mock.patch("sys.stderr") as stderr:
            self.assertEqual(run_local.main(["--server-only"]), 130)
        stderr.write.assert_not_called()
        self.assertIsNone(run_local.stop_signal)

    def test_sigterm_exits_143(self) -> None:
        with tempfile.TemporaryDirectory() as directory, \
             mock.patch.object(run_local, "ROOT", Path(directory)), \
             mock.patch.object(run_local, "sync_dependencies",
                               side_effect=lambda: os.kill(os.getpid(), signal.SIGTERM)), \
             mock.patch.object(run_local.subprocess, "Popen") as popen:
            self.assertEqual(run_local.main(["--server-only"]), 143)
        popen.assert_not_called()

    def test_two_different_signals_while_running_still_clean_up(self) -> None:
        server = mock.Mock()
        polls = itertools.count()

        def poll() -> int | None:
            # Two distinct signals land together while the run is waiting.
            if next(polls) == 0:
                os.kill(os.getpid(), signal.SIGHUP)
                os.kill(os.getpid(), signal.SIGTERM)
                return None
            return None if run_local.stop_signal is None else 0

        server.poll.side_effect = poll
        before = {number: signal.getsignal(number) for number in run_local.SIGNALS}
        with tempfile.TemporaryDirectory() as directory, \
             mock.patch.object(run_local, "ROOT", Path(directory)), \
             mock.patch.object(run_local, "prepare_server_runtime"), \
             mock.patch.object(run_local, "wait_for_server", return_value="ab" * 32), \
             mock.patch.object(run_local.subprocess, "Popen", return_value=server), \
             mock.patch.object(run_local.subprocess, "run") as run, \
             mock.patch("sys.stdout"):
            code = run_local.main(["--no-build", "--server-only",
                                   "--state", str(Path(directory) / "state")])
        self.assertEqual(code, 128 + signal.SIGHUP)
        self.assertTrue(any(call.args[0][:3] == ["docker", "rm", "--force"]
                            for call in run.call_args_list))
        self.assertEqual({number: signal.getsignal(number) for number in run_local.SIGNALS},
                         before)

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
