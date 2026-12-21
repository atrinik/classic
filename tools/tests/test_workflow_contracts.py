from __future__ import annotations

from pathlib import Path
import json
import os
import re
import shutil
import subprocess
import tempfile
import textwrap
import unittest


ROOT = Path(__file__).resolve().parents[2]
WINDOWS_PRODUCER_REVISION = "4af130578df18a1944880cd279c7f23afe9cc668"
WINDOWS_GENERAL_DIGEST = "01065f081cdf843a6591abf25f2b27734103ab385c5aa003b2eeb9a3a1ca0e5a"
WINDOWS_FOCUSED_DIGEST = "5140299dee8e89a90c05c8372bc3e41a1819fdef5a9cfc9fcdbb0eaa07859bfd"
WINDOWS_GENERAL_IMAGE = f"ghcr.io/atrinik/windows-build:1.18.0@sha256:{WINDOWS_GENERAL_DIGEST}"
WINDOWS_FOCUSED_IMAGE = f"ghcr.io/atrinik/windows-build:classic-check-1.18.0@sha256:{WINDOWS_FOCUSED_DIGEST}"


class WorkflowContractTests(unittest.TestCase):
    def text(self, name: str) -> str:
        return (ROOT / ".github" / "workflows" / name).read_text(encoding="utf-8")

    def test_final_published_provider_pins_and_installed_library_lane(self) -> None:
        classic = "ghcr.io/atrinik/classic-build:1.18.0@sha256:86d3c4182dc786db8ace56d9d8dc57ff4f14c1c4f517b728547626f576280449"
        for name in ("check.yml", "pr-benchmarks.yml", "daily-client-performance.yml",
                     "build-release-candidate.yml", "package-release.yml", "gpu-qualification.yml"):
            with self.subTest(workflow=name):
                workflow = self.text(name)
                self.assertIn(f"CLASSIC_LINUX_IMAGE: {classic}", workflow)
                if name in ("check.yml", "pr-benchmarks.yml", "daily-client-performance.yml"):
                    self.assertIn("CLASSIC_LINUX_IMAGE_DIGEST: sha256:86d3c4182dc786db8ace56d9d8dc57ff4f14c1c4f517b728547626f576280449", workflow)
        compiler = json.loads((ROOT / "tools/ci/appimage/packaging.lock.json").read_text())["compiler"]
        self.assertEqual(compiler["image"], classic)
        self.assertIn(f"FROM {classic} AS build", (ROOT / "server/Dockerfile").read_text())
        self.assertIn(f"grep -Fx 'FROM {classic} AS build' server/Dockerfile",
                      self.text("qualify-server-image.yml"))
        candidate = self.text("build-release-candidate.yml")
        sources = candidate[candidate.index("  sources:"):candidate.index("  client-linux:")]
        lane = sources[sources.index("      - name: Pull the immutable installed-library"):]
        self.assertIn('docker pull "${CLASSIC_LINUX_IMAGE}"', lane)
        self.assertIn("bash tools/ci/check_installed_library.sh", lane)
        self.assertIn('"${RELEASE_VERSION}" "${RELEASE_REVISION}"', lane)
        self.assertIn("RELEASE_REVISION: ${{ needs.metadata.outputs.commit }}", lane)
        self.assertIn("persist-credentials: false", sources)
        self.assertIn("permissions:\n      contents: read", sources)
        for forbidden in ("apt-get", "pip install", "docker/login-action", "GH_TOKEN"):
            self.assertNotIn(forbidden, lane)
        self.assertNotIn("apt-get", sources)

    def test_windows_sdk_roles_preserve_python_worldmaker_and_historical_baseline(self) -> None:
        check = self.text("check.yml")
        baseline = check[check.index("      - name: Build the original pinned Windows font baseline"):
                         check.index("      - name: Cross-build and stage standalone tests")]
        target = check[check.index("      - name: Cross-build and stage standalone tests"):
                       check.index("      - name: Build portable Windows server package")]
        package = check[check.index("      - name: Build portable Windows server package"):
                        check.index("  windows-test:")]
        self.assertEqual(target.count(WINDOWS_GENERAL_IMAGE), 2)
        self.assertNotIn(WINDOWS_FOCUSED_IMAGE, target)
        self.assertEqual(target.count("-DENABLE_PYTHON_PLUGIN=OFF"), 2)
        self.assertNotIn("worldmaker", target)
        self.assertNotIn("WINDOWS_PYTHON", target)
        self.assertIn(WINDOWS_GENERAL_IMAGE, package)
        self.assertNotIn(WINDOWS_FOCUSED_IMAGE, package)
        self.assertIn("bash tools/build-windows-package.sh", package)
        server_helper = (ROOT / "server/tools/build-windows-package.sh").read_text()
        self.assertIn("--worldmaker", server_helper)
        self.assertIn("ATRINIK_WINDOWS_PYTHON_RUNTIME_DIR", server_helper)
        self.assertIn("/opt/llvm-23.1.3/bin", server_helper)
        self.assertIn("CLASSIC_WINDOWS_FONT_BASELINE_IMAGE: ghcr.io/atrinik/windows-build:1.16.0@sha256:4266256d4b4196241df6463e687dd286022e24e3bc46dfafb4f877744a731d69", check)
        self.assertNotIn("candidate-sha-", baseline)
        self.assertIn("fd4943252ac872fce2995c286b10a0c6d249aba3", baseline)
        gpu = self.text("gpu-qualification.yml")
        self.assertIn(f"CLASSIC_WINDOWS_IMAGE: {WINDOWS_GENERAL_IMAGE}", gpu)
        self.assertNotIn(WINDOWS_FOCUSED_IMAGE, gpu)
        for digest in (WINDOWS_GENERAL_DIGEST, WINDOWS_FOCUSED_DIGEST):
            self.assertRegex(digest, r"^[0-9a-f]{64}$")

    @unittest.skipUnless(shutil.which("cmake"), "CMake unavailable")
    def test_windows_server_sdk_roles_include_host_lexer_generators_with_python_off(self) -> None:
        # Use the actual unconditional server lookup, without compiling the app.
        # PythonOFF removes its plugin, not the Flex-generated loader sources.
        server = (ROOT / "server/CMakeLists.txt").read_text()
        required_flex = re.findall(r"^find_package\(FLEX REQUIRED\)$", server, re.MULTILINE)
        self.assertEqual(required_flex, ["find_package(FLEX REQUIRED)"])
        self.assertIn("flex_target(${name}", server)
        integrated = (ROOT / "CMakeLists.txt").read_text()
        self.assertIn('option(ATRINIK_BUILD_SERVER "Build the classic server" ON)', integrated)
        self.assertIn("add_subdirectory(server)", integrated)
        check = self.text("check.yml")
        for name, next_name, source in (
            ("Cross-build and stage standalone tests", "Cross-build Windows server", "."),
            ("Cross-build Windows server", "Build portable Windows server package", "server"),
        ):
            with self.subTest(step=name):
                step = check[check.index(f"      - name: {name}\n"):
                             check.index(f"      - name: {next_name}\n")]
                self.assertIn(WINDOWS_GENERAL_IMAGE, step)
                self.assertNotIn(WINDOWS_FOCUSED_IMAGE, step)
                commands = re.sub(r"\\\n\s*", " ", step)
                configure = next(line for line in commands.splitlines()
                                 if line.strip().startswith("cmake ") and f"-S {source} " in line)
                self.assertIn("-DENABLE_PYTHON_PLUGIN=OFF", configure)
                self.assertIn("-DFETCHCONTENT_SOURCE_DIR_LIBPCPNATPMP=/workspace/build/libpcpnatpmp-mingw-source", configure)
                if source == ".":
                    self.assertIn("-DATRINIK_GPU_SHADER_DIRECTORY=/workspace/build/gpu-shaders", configure)
                    self.assertIn('-DPATCH_EXECUTABLE="$(command -v patch)"', step)
                    self.assertIn("-P /workspace/server/cmake/apply_patch_idempotent.cmake", step)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            fixture = root / "required-generators.cmake"
            fixture.write_text("\n".join((
                "set(ENABLE_PYTHON_PLUGIN OFF)",
                "set(CMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH FALSE)",
                "set(CMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH FALSE)",
                "set(CMAKE_FIND_USE_CMAKE_SYSTEM_PATH FALSE)",
                required_flex[0],
                # Bison belongs to the general producer's host generator cohort;
                # the current server directly invokes Flex for its three lexers.
                "find_package(BISON REQUIRED)",
            )) + "\n")
            for role in ("general", "focused"):
                sdk = root / role
                sdk.mkdir()
                if role == "general":
                    for tool, version in (("flex", "flex 2.6.4"), ("bison", "bison (GNU Bison) 3.8.2")):
                        executable = sdk / tool
                        executable.write_text(f"#!/bin/sh\nprintf '%s\\n' '{version}'\n")
                        executable.chmod(0o755)
                # Ambient host SDK selectors must not supply missing generators
                # to the focused fixture. Only its explicit CLI path is eligible.
                result = subprocess.run([shutil.which("cmake"), f"-DCMAKE_PROGRAM_PATH={sdk}",
                                         "-P", str(fixture)], capture_output=True, text=True,
                                        env=dict(os.environ, CMAKE_PROGRAM_PATH=str(root / "general"),
                                                 CMAKE_PREFIX_PATH=str(root / "general")))
                with self.subTest(sdk=role):
                    if role == "focused":
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("FLEX_EXECUTABLE", result.stdout + result.stderr)
                    else:
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertIn("Found FLEX", result.stdout)
                        self.assertIn("Found BISON", result.stdout)

    def test_native_consumers_require_llvm_and_native_lcov(self) -> None:
        for name in ("check.yml", "pr-benchmarks.yml", "daily-client-performance.yml"):
            workflow = self.text(name)
            with self.subTest(workflow=name):
                self.assertIn("CLASSIC_LINUX_CCACHE_COMPILER: clang-23.1.3-lld-compiler-rt", workflow)
                self.assertIn('CLASSIC_LINUX_CCACHE_EPOCH: "2"', workflow)
                # Every cached native workload selects LLVM inside its container.
                self.assertEqual(workflow.count("--env ATRINIK_LLVM_TOOLCHAIN=1"),
                                 workflow.count("--env CCACHE_DIR=/cache/ccache") +
                                 (1 if name == "check.yml" else 0))
                self.assertNotIn("gcc-15.2.0", workflow)
                if name != "daily-client-performance.yml":
                    self.assertEqual(workflow.count("--material cmake/toolchains/llvm.cmake"),
                                     workflow.count("--material tools/ci/run_linux_check.sh"))
                    self.assertEqual(workflow.count("--material tools/ci/llvm_coverage.py"),
                                     workflow.count("--material tools/ci/run_linux_check.sh"))
        check = self.text("check.yml")
        for report in ("libatrinik/coverage.lcov", "client/coverage.lcov",
                       "server/coverage.lcov", "server/coverage-admin-root.lcov",
                       "server/coverage-admin-nonroot.lcov"):
            self.assertIn(report, check)
        self.assertIn("files: tools/coverage.xml", check)
        self.assertEqual(check.count('ATRINIK_LLVM_TOOLCHAIN: "1"'), 2)
        qualify = self.text("gpu-qualification.yml")
        self.assertIn('-DCMAKE_TOOLCHAIN_FILE=/workspace/cmake/toolchains/llvm.cmake', qualify)
        self.assertIn("-DCMAKE_BUILD_TYPE=Release", qualify)
        self.assertIn("name: Build matching Windows qualification bundle", qualify)
        self.assertIn("needs: [shaders, windows-bundle]", qualify)
        self.assertIn("--readobj llvm-readobj", qualify)
        self.assertIn("--runtime-dir \"${ATRINIK_WINDOWS_RUNTIME_DIR}\"", qualify)
        self.assertIn('test "$(cat client/build/gpu-qualification/source-revision)" = "${GITHUB_SHA}"', qualify)
        self.assertIn("sha256sum --check client/build/gpu-qualification/shader-manifest.sha256", qualify)
        self.assertIn("windows-gpu-qualification-${{ github.sha }}", qualify)
        self.assertIn("if: runner.os == 'macOS'", qualify)
        self.assertNotIn("matching native LLVM-MinGW toolchain required", qualify)
        self.assertIn("--source-root \"${GITHUB_WORKSPACE}\" --check-runtime", qualify)
        self.assertEqual(qualify.count("python3 ../tools/ci/run_gpu_qualification.py"), 4)
        self.assertIn("tools/ci/llvm_coverage.py,target=/workspace/tools/ci/llvm_coverage.py,readonly", check)

    def test_gpu_qualification_pulls_the_private_runtime_image_with_the_job_token(self) -> None:
        # linux-build is private: a Linux-only step logs in with the job's own
        # token (packages: read, granted by the caller too) in a throwaway
        # Docker config, so no registry credential reaches the self-hosted
        # runner user's config and no other step sees the token.
        qualify = self.text("gpu-qualification.yml")
        job = qualify[qualify.index("  qualify:"):]
        self.assertIn("    permissions:\n      contents: read\n      packages: read\n    steps:", job)
        self.assertEqual(job.count("${{ github.token }}"), 1)
        pull = job[job.index("      - name: Pull pinned Linux build and runtime images"):]
        pull = pull[:pull.index("      - name: ", 1)]
        self.assertIn("        if: runner.os == 'Linux'\n", pull)
        self.assertIn("GHCR_TOKEN: ${{ github.token }}", pull)
        self.assertIn('DOCKER_CONFIG=$(mktemp -d "${RUNNER_TEMP}/ghcr-login.XXXXXX")', pull)
        self.assertIn("export DOCKER_CONFIG", pull)
        login = pull.index("docker login ghcr.io")
        self.assertLess(pull.index("trap 'rm -rf -- \"${DOCKER_CONFIG}\"' EXIT"), login)
        self.assertLess(pull.index("export DOCKER_CONFIG"), login)
        self.assertIn("--password-stdin", pull)
        self.assertLess(login, pull.index('docker pull "${CLASSIC_LINUX_IMAGE}"'))
        self.assertLess(login, pull.index('docker pull "${CLASSIC_LINUX_RUNTIME_IMAGE}"'))
        configure = job[job.index("      - name: Configure clean Release qualification build"):]
        configure = configure[:configure.index("      - name: ", 1)]
        self.assertNotIn("docker pull", configure)
        self.assertNotIn("GHCR_TOKEN", configure)
        self.assertLess(job.index("Pull pinned Linux build and runtime images"),
                        job.index("Configure clean Release qualification build"))
        check = self.text("check.yml")
        caller = check[check.index("  gpu-qualification:"):check.index("  changes:")]
        self.assertIn("      packages: read\n    uses: ./.github/workflows/gpu-qualification.yml", caller)

    def test_windows_font_baseline_is_separate_and_native_comparison_is_required(self) -> None:
        workflow = self.text("check.yml")
        build = workflow[workflow.index("  windows-test-build:"):workflow.index("  windows-test:")]
        native = workflow[workflow.index("  windows-test:"):workflow.index("  server:\n    name: Server validation")]
        baseline = build[build.index("      - name: Build the original pinned Windows font baseline"):
                         build.index("      - name: Cross-build and stage standalone tests")]
        self.assertIn("CLASSIC_WINDOWS_FONT_BASELINE_IMAGE", baseline)
        self.assertIn("x86_64-w64-mingw32.shared-cmake -S tools/ci/font-render-probe", baseline)
        self.assertIn("client-rich-presence-tests client-font-render-probe", build)
        self.assertIn('cmake -E copy_directory build/font-baseline-bundle "${stage}/font-baseline"', build)
        self.assertIn("ref: fd4943252ac872fce2995c286b10a0c6d249aba3", build)
        self.assertIn("python3 tools/ci/stage_historical_windows_font.py", baseline)
        self.assertIn("--historical-helper build/font-baseline-source/tools/ci/stage_windows_runtime.py", baseline)
        self.assertIn("--notice-dir /opt/mxe/usr/x86_64-w64-mingw32.shared/share/licenses", baseline)
        self.assertIn("--objdump x86_64-w64-mingw32.shared-objdump", baseline)
        self.assertIn("staging-helper.sha256", baseline)
        self.assertIn('--output-dir "${stage}/font-candidate"', build)
        self.assertIn('cmake -E copy_directory client/fonts "${stage}/font-inputs"', build)
        self.assertIn("font-baseline/client-font-render-probe.exe", native)
        self.assertIn("font-candidate/client-font-render-probe.exe", native)
        self.assertIn("compare_font_render.py", native)
        self.assertIn('cmake -E copy client/tools/tests/test_font_output.py "${stage}"', build)
        self.assertIn('foreach ($producer in @("font-baseline", "font-candidate"))', native)
        self.assertIn('throw "Font output regression failed:', native)
        self.assertIn('throw "LLVM font rendering differs:', native)
        self.assertIn("$process.WaitForExit(120000)", native)
        self.assertIn("$process.Kill($true)", native)
        self.assertIn("name: native-windows-font-comparison-", native)
        comparison = native[native.index("      - name: Require identical baseline and LLVM font rendering"):]
        self.assertNotIn("continue-on-error", comparison)
        self.assertIn("if: always()", comparison)

    def test_windows_font_probe_logs_preserve_strict_comparison_and_failure_evidence(self) -> None:
        comparison = self.text("check.yml").split(
            "      - name: Require identical baseline and LLVM font rendering\n", 1)[1].split(
                "  server:\n    name: Server validation", 1)[0]
        capture = comparison.split("          function Invoke-FontProbe(", 1)[1].split(
            '          Invoke-FontProbe "baseline"', 1)[0]
        self.assertLess(capture.index("Font result directory is not empty:"),
                        capture.index("Start-Process -FilePath"))
        self.assertIn("Font result directory already exists:", comparison)
        self.assertNotIn("New-Item -ItemType Directory -Force", comparison)
        self.assertIn('$output = Join-Path $result "render"', capture)
        self.assertIn('-RedirectStandardOutput $stdout -RedirectStandardError $stderr', capture)
        self.assertIn('$stdout = Join-Path $result "probe.stdout.log"', capture)
        self.assertIn('$stderr = Join-Path $result "probe.stderr.log"', capture)
        self.assertIn('Font probe start: producer=$producer executable=$executable', capture)
        self.assertIn('Font probe launched: producer=$producer native_pid=$($process.Id)', capture)
        self.assertIn('} finally {', capture)
        self.assertIn('Font probe finish: producer=$producer native_pid=$nativePid exit_code=$exitCode', capture)
        self.assertIn('Get-Content -LiteralPath $log -Tail 40', capture)
        self.assertIn('$_.Length -gt 1024', capture)
        self.assertIn('Write-Warning "Cannot read font probe log tail:', capture)
        self.assertNotIn('ReadToEnd', capture)
        self.assertNotIn('2>&1', capture)
        self.assertIn('$baseline = Join-Path $baselineResult "render"', comparison)
        self.assertIn('$candidate = Join-Path $candidateResult "render"', comparison)
        self.assertIn('client-font-render-probe.exe") $baselineResult', comparison)
        self.assertIn('client-font-render-probe.exe") $candidateResult', comparison)
        self.assertIn('"compare_font_render.py") $baseline $candidate', comparison)
        self.assertIn('build/native-windows-tests/font-baseline-result', comparison)
        self.assertIn('build/native-windows-tests/font-candidate-result', comparison)
        self.assertIn('if: always()', comparison)

    def test_native_version_package_acceptance_runs_in_pinned_core_container(self) -> None:
        core = self.text("check.yml").split("  core:\n", 1)[1].split("  windows-test-build:\n", 1)[0]
        self.assertIn("CI='' python3 -m coverage run --append", core)
        native = core.split("      - name: Build and test core packages in the pinned environment", 1)[1].split("      - uses:", 1)[0]
        self.assertIn('"${CLASSIC_LINUX_IMAGE}"', native)
        self.assertIn("CI=1 python3 -m unittest -v", native)
        self.assertIn("tools.tests.test_version_metadata.VersionMetadataTests.test_pathfinding_physical_tag_untagged_and_installed_package", native)
        self.assertIn("set -euo pipefail", native)
        self.assertNotIn("continue-on-error", native)

    def test_windows_publisher_uses_the_staged_ctest_fixture(self) -> None:
        workflow = self.text("check.yml")
        jobs = dict(
            re.findall(
                r"^  ([\w-]+):\n(.*?)(?=^  [\w-]+:\n|\Z)",
                workflow[workflow.index("jobs:\n") :],
                re.MULTILINE | re.DOTALL,
            )
        )
        producer = jobs["windows-test-build"]
        consumer = jobs["windows-test"]
        self.assertIn(
            'cmake -E copy_directory libatrinik/tests/fixtures "${stage}/fixtures"',
            producer,
        )
        self.assertIn(
            '& (Join-Path $bundle "libatrinik-metaserver-publisher.exe") $publisher',
            consumer,
        )
        fixture_paths = re.findall(
            r'\$publisher = Join-Path \$bundle "fixtures/([^"/]+)"', consumer
        )
        self.assertEqual(len(fixture_paths), 1)
        fixture_path = ROOT / "libatrinik/tests/fixtures" / fixture_paths[0]
        self.assertTrue(fixture_path.is_file(), f"unstaged publisher fixture: {fixture_path}")
        cmake = (ROOT / "libatrinik/CMakeLists.txt").read_text(encoding="utf-8")
        ctest_fixtures = re.findall(
            r'add_test\(NAME libatrinik-metaserver-publisher\s+'
            r'COMMAND libatrinik-metaserver-publisher\s+'
            r'"\$\{CMAKE_CURRENT_SOURCE_DIR\}/tests/fixtures/([^"/]+)"\)',
            cmake,
        )
        self.assertEqual(fixture_paths, ctest_fixtures)
        fixture = json.loads(fixture_path.read_text(encoding="utf-8"))
        self.assertEqual(json.loads(fixture["body"])["schema"], "atrinik-classic-publish-v3")

    def test_check_routes_immutable_inputs_to_the_consumers_revision(self) -> None:
        workflow = self.text("check.yml")
        # Job boundaries keep an unrelated checkout or artifact declaration from
        # satisfying the producer/consumer identity contract.
        jobs = dict(
            re.findall(
                r"^  ([\w-]+):\n(.*?)(?=^  [\w-]+:\n|\Z)",
                workflow[workflow.index("jobs:\n") :],
                re.MULTILINE | re.DOTALL,
            )
        )
        for producer, artifact in (
            ("dependency-inputs", "classic-dependency-inputs"),
            ("gpu-shaders", "classic-gpu-shaders"),
        ):
            with self.subTest(producer=producer):
                job = jobs[producer]
                self.assertIn("fail-fast: false", job)
                self.assertIn(
                    "cohort: ${{ fromJSON(github.event_name == 'pull_request' && "
                    "'[\"validation\", \"windows-head\"]' || '[\"validation\"]') }}",
                    job,
                )
                self.assertIn(
                    "INPUT_REVISION: ${{ matrix.cohort == 'windows-head' && "
                    "github.event.pull_request.head.sha || github.sha }}",
                    job,
                )
                self.assertIn("ref: ${{ env.INPUT_REVISION }}", job)
                self.assertIn(
                    'test "$(git rev-parse HEAD)" = "${INPUT_REVISION}"', job
                )
                self.assertIn('test -z "$(git status --short)"', job)
                self.assertIn("name: " + artifact + "-${{ env.INPUT_REVISION }}", job)
                self.assertLess(
                    job.index('test "$(git rev-parse HEAD)"'),
                    job.index("actions/cache"),
                )
        self.assertIn(
            "${{ github.run_id }}-${{ github.run_attempt }}-${{ matrix.cohort }}",
            jobs["dependency-inputs"],
        )
        consumers = {
            "server": ("classic-dependency-inputs",),
            "client": ("classic-dependency-inputs", "classic-gpu-shaders"),
            "gpu-coverage": ("classic-dependency-inputs", "classic-gpu-shaders"),
            "integrated": ("classic-dependency-inputs", "classic-gpu-shaders"),
            "windows-test-build": ("classic-dependency-inputs", "classic-gpu-shaders"),
        }
        for consumer, artifacts in consumers.items():
            with self.subTest(consumer=consumer):
                job = jobs[consumer]
                if consumer == "windows-test-build":
                    revision = "env.COVERAGE_SHA"
                    self.assertIn("ref: ${{ env.COVERAGE_SHA }}", job)
                else:
                    revision = "github.sha"
                    # These jobs retain the event checkout, including PR merges.
                    self.assertNotIn("ref:", job)
                for artifact in artifacts:
                    self.assertIn("name: " + artifact + "-${{ " + revision + " }}", job)
                self.assertNotIn("name: classic-dependency-inputs\n", job)
                self.assertNotIn("name: classic-gpu-shaders\n", job)

    def test_external_actions_use_immutable_commits(self) -> None:
        for path in (ROOT / ".github/workflows").glob("*.yml"):
            for action in re.findall(r"(?m)^\s*(?:- )?uses:\s*(\S+)", path.read_text()):
                if not action.startswith("./"):
                    with self.subTest(workflow=path.name, action=action):
                        self.assertRegex(action, r"^[A-Za-z0-9_./-]+@[0-9a-f]{40}$")

    def test_client_linux_presets_consume_the_validated_shader_cohort(self) -> None:
        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        client_case = runner[
            runner.index("  client)\n") : runner.index("  client-benchmark)\n")
        ]

        self.assertEqual(client_case.count('"${shader_arguments[@]}"'), 3)

    def test_gpu_qualification_quotes_the_cross_platform_shader_path(self) -> None:
        workflow = self.text("gpu-qualification.yml")

        self.assertIn(
            "ATRINIK_QUALIFICATION_SHADER_DIRECTORY: "
            "${{ github.workspace }}/build/gpu-shaders",
            workflow,
        )
        self.assertIn(
            '"-DATRINIK_GPU_SHADER_DIRECTORY='
            '${ATRINIK_QUALIFICATION_SHADER_DIRECTORY}"',
            workflow,
        )
        self.assertNotIn(
            "-DATRINIK_GPU_SHADER_DIRECTORY=${{ github.workspace }}", workflow
        )
        self.assertIn("name: Bind qualification source identity", workflow)
        self.assertIn("revision=$(git rev-parse --verify HEAD)", workflow)
        self.assertIn("ATRINIK_BENCHMARK_REVISION=${revision}", workflow)
        self.assertIn("ATRINIK_BENCHMARK_DIRTY=false", workflow)

    def test_gpu_fixture_provenance_is_gated_before_qualification(self) -> None:
        workflow = self.text("gpu-qualification.yml")
        cmake = (ROOT / "client/CMakeLists.txt").read_text(encoding="utf-8")
        client_package = (ROOT / "client/tools/build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        server_package = (ROOT / "server/tools/build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        coverage = (ROOT / "tools/ci/run_gpu_coverage.sh").read_text(
            encoding="utf-8"
        )

        self.assertIn("Verify frozen GPU fixture provenance", workflow)
        self.assertIn(
            "run: python3 client/tools/verify_gpu_fixture_provenance.py", workflow
        )
        self.assertIn("client-gpu-fixture-provenance", cmake)
        self.assertIn("DEPENDS client-gpu-fixture-provenance", cmake)
        self.assertIn('"${host_python}" tools/verify_gpu_fixture_provenance.py', client_package)
        self.assertIn(
            '"${host_python}" ../client/tools/verify_gpu_fixture_provenance.py '
            "--content-runtime runtime/content",
            server_package,
        )
        self.assertIn(
            "python3 client/tools/verify_gpu_fixture_provenance.py", coverage
        )

    def test_release_builds_use_one_cmake_version_interface(self) -> None:
        check = self.text("check.yml")
        candidate = self.text("build-release-candidate.yml")
        package = self.text("package-release.yml")
        client_script = (ROOT / "client/tools/build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        server_script = (ROOT / "server/tools/build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        dockerfile = (ROOT / "server/Dockerfile").read_text(encoding="utf-8")

        for text in (check, candidate, package, client_script, server_script, dockerfile):
            self.assertNotIn("-DPACKAGE_VERSION", text)
        self.assertGreaterEqual(check.count("-DATRINIK_PACKAGE_VERSION=0.0.0"), 2)
        self.assertEqual(client_script.count("-DATRINIK_PACKAGE_VERSION="), 1)
        self.assertEqual(server_script.count("-DATRINIK_PACKAGE_VERSION="), 2)
        self.assertEqual(dockerfile.count("-DATRINIK_PACKAGE_VERSION="), 1)
        self.assertEqual(candidate.count("build-args: ATRINIK_PACKAGE_VERSION="), 1)
        self.assertEqual(package.count("build-args: ATRINIK_PACKAGE_VERSION="), 1)
        self.assertEqual(candidate.count("hashFiles('cmake/**'"), 2)

    def test_server_image_copies_authoritative_cmake_version_module(self) -> None:
        dockerfile = (ROOT / "server/Dockerfile").read_text(encoding="utf-8")
        dockerignore = (ROOT / ".dockerignore").read_text(encoding="utf-8")
        server_cmake = (ROOT / "server/CMakeLists.txt").read_text(encoding="utf-8")

        copy_lines = {
            line.strip()
            for line in dockerfile.splitlines()
            if line.lstrip().startswith("COPY ")
        }
        self.assertEqual(
            copy_lines & {"COPY cmake ./cmake"}, {"COPY cmake ./cmake"}
        )
        self.assertEqual(dockerfile.count("COPY cmake ./cmake"), 1)
        dockerignore_lines = {
            line.strip()
            for line in dockerignore.splitlines()
            if line.strip() and not line.lstrip().startswith("#")
        }
        self.assertIn("!cmake/", dockerignore_lines)
        self.assertIn("!cmake/**", dockerignore_lines)
        self.assertIn(
            '"${ATRINIK_COMPONENT_SOURCE_DIR}/../cmake/AtrinikVersion.cmake"',
            server_cmake,
        )
        self.assertTrue((ROOT / "cmake/AtrinikVersion.cmake").is_file())
        self.assertFalse((ROOT / "server/cmake/AtrinikVersion.cmake").exists())

    def test_content_updater_has_a_narrow_human_reviewed_mutation_boundary(self) -> None:
        workflow = self.text("update-content.yml")
        self.assertIn("  schedule:\n", workflow)
        self.assertIn("  workflow_dispatch:\n", workflow)
        self.assertIn("group: classic-content-lock-update", workflow)
        self.assertIn("cancel-in-progress: false", workflow)
        self.assertIn(
            "github.event_name == 'workflow_dispatch' || vars.DEPENDENCY_UPDATE_SCHEDULE_ENABLED == 'true'",
            workflow,
        )
        self.assertEqual(workflow[: workflow.index("jobs:")].count("contents: read"), 1)
        self.assertNotIn("\n  contents: write", workflow)
        self.assertNotIn("\n  pull-requests: write", workflow)
        self.assertIn("persist-credentials: false", workflow)
        self.assertIn("test \"${GITHUB_REF}\" = refs/heads/main", workflow)
        self.assertIn("tools/release/update_content_lock.py", workflow)
        token = workflow.index("name: Mint the installation token")
        verification = workflow.index("name: Verify all content releases")
        ownership = workflow.index("name: Fail closed on unexpected automation")
        mutation = workflow.index("name: Create or update the single App-owned")
        self.assertLess(verification, ownership)
        self.assertLess(ownership, token)
        self.assertLess(token, mutation)
        self.assertRegex(workflow, r"actions/create-github-app-token@[0-9a-f]{40}\b")
        self.assertIn("permission-contents: write", workflow)
        self.assertIn("permission-pull-requests: write", workflow)
        self.assertIn("--force-with-lease=", workflow)
        self.assertIn("server/dependencies.lock.json", workflow)
        for forbidden in (
            "gh pr review", "gh pr merge", "gh release", "git tag",
            "workflow dispatch", "repos/${GITHUB_REPOSITORY}/branches/main",
        ):
            self.assertNotIn(forbidden, workflow)

    def test_sound_updater_and_check_gate_are_bound_to_verified_releases(self) -> None:
        workflow = self.text("update-sound.yml")
        check = self.text("check.yml")
        self.assertIn("  schedule:\n", workflow)
        self.assertIn("  workflow_dispatch:\n", workflow)
        self.assertIn("group: classic-sound-lock-update", workflow)
        self.assertIn("cancel-in-progress: false", workflow)
        self.assertIn(
            "github.event_name == 'workflow_dispatch' || vars.DEPENDENCY_UPDATE_SCHEDULE_ENABLED == 'true'",
            workflow,
        )
        self.assertEqual(workflow[: workflow.index("jobs:")].count("contents: read"), 1)
        self.assertNotIn("\n  contents: write", workflow)
        self.assertNotIn("\n  pull-requests: write", workflow)
        self.assertIn("persist-credentials: false", workflow)
        self.assertIn("tools/release/update_sound_lock.py", workflow)
        self.assertIn("client/dependencies.lock.json", workflow)
        token = workflow.index("name: Mint the installation token")
        verification = workflow.index("name: Verify all Sound releases")
        ownership = workflow.index("name: Fail closed on unexpected automation")
        mutation = workflow.index("name: Create or update the single App-owned")
        self.assertLess(verification, ownership)
        self.assertLess(ownership, token)
        self.assertLess(token, mutation)
        self.assertIn("permission-contents: write", workflow)
        self.assertIn("permission-pull-requests: write", workflow)
        self.assertIn("--force-with-lease=", workflow)
        for forbidden in (
            "gh pr review", "gh pr merge", "gh release", "git tag",
            "workflow dispatch", "repos/${GITHUB_REPOSITORY}/branches/main",
        ):
            self.assertNotIn(forbidden, workflow)
        self.assertIn("Verify the published Sound lock coordinate", check)
        self.assertIn("python3 tools/release/update_sound_lock.py --verify", check)

    @unittest.skipUnless(shutil.which("jq"), "jq is required for workflow shell checks")
    def test_sound_updater_creates_drafts_and_preserves_existing_review_state(self) -> None:
        workflow = self.text("update-sound.yml")
        mutation = workflow.split(
            "      - name: Create or update the single App-owned pull request\n", 1,
        )[1]
        script = textwrap.dedent(mutation.split("        run: |\n", 1)[1])
        payload_script = script[
            script.index('title="chore(deps): update sound lock'):
            script.rindex("jq -e \\\n")
        ]
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            build = directory / "build/sound-update"
            build.mkdir(parents=True)
            body = "## Summary\n\nVerified Sound `v1.3.0`.\n"
            (build / "pull-request.md").write_text(body)
            commands = directory / "bin"
            commands.mkdir()
            gh = commands / "gh"
            gh.write_text(f"#!{shutil.which('python3')}\n" + textwrap.dedent('''\
                import json, os, sys
                from pathlib import Path
                args = sys.argv[1:]
                Path(os.environ["CAPTURE"]).write_text(json.dumps({
                    "method": args[args.index("--method") + 1],
                    "endpoint": args[args.index("--method") + 2],
                    "payload": json.loads(Path(args[args.index("--input") + 1]).read_text()),
                }))
                print("{}")
                '''))
            gh.chmod(0o755)
            for existing in ("", "47"):
                with self.subTest(existing_pr=existing):
                    capture = directory / "request.json"
                    result = subprocess.run(
                        ["bash", "-euo", "pipefail", "-c", payload_script],
                        cwd=directory, capture_output=True, text=True, check=False,
                        env=dict(os.environ, PATH=f"{commands}:{os.environ['PATH']}",
                                 CAPTURE=str(capture), EXISTING_PR=existing,
                                 GITHUB_REPOSITORY="atrinik/classic", NEW_TAG="v1.3.0",
                                 UPDATE_BRANCH="automation/sound-update"),
                    )
                    self.assertEqual(result.returncode, 0, result.stderr)
                    request = json.loads(capture.read_text())
                    payload = request["payload"]
                    self.assertEqual(payload["title"], "chore(deps): update sound lock to v1.3.0")
                    self.assertEqual(payload["body"], body)
                    self.assertEqual(request["method"], "PATCH" if existing else "POST")
                    self.assertEqual(request["endpoint"], "repos/atrinik/classic/pulls" +
                                     (f"/{existing}" if existing else ""))
                    if existing:
                        self.assertEqual(set(payload), {"title", "body"})
                    else:
                        self.assertIs(payload["draft"], True)
                        self.assertEqual(payload["base"], "main")
                        self.assertEqual(payload["head"], "automation/sound-update")

    def test_nested_component_automation_remains_retired(self) -> None:
        for module in ("client", "editor", "libatrinik", "protocol", "server"):
            with self.subTest(module=module):
                github = ROOT / module / ".github"
                if github.exists():
                    self.assertFalse(
                        any(
                            path.is_file() or path.is_symlink()
                            for path in github.rglob("*")
                        )
                    )
                self.assertFalse((ROOT / module / ".releaserc.json").exists())

    def test_semantic_release_follows_successful_current_release_branch_check(self) -> None:
        workflow = self.text("release.yml")
        self.assertIn("  workflow_dispatch:\n", workflow)
        self.assertIn("  push:\n", workflow)
        self.assertNotIn("      - main\n", workflow)
        self.assertIn("workflows: [Check, Package Release]", workflow)
        self.assertIn("types: [completed]", workflow)
        self.assertIn("github.event.workflow_run.event == 'push'", workflow)
        self.assertIn("github.event.workflow_run.head_branch == 'main'", workflow)
        self.assertIn("github.event.workflow_run.head_repository.full_name == github.repository", workflow)
        self.assertIn("github.event.workflow_run.event == 'workflow_dispatch'", workflow)
        self.assertIn("      - '[0-9]+.[0-9]+.x'\n", workflow)
        self.assertIn("tools/release/select_release_batch.py", workflow)
        self.assertIn("ref: ${{ steps.batch.outputs.revision }}", workflow)
        self.assertIn("if: steps.batch.outputs.proceed == 'true'", workflow)
        self.assertIn("if: steps.current.outputs.proceed == 'true'", workflow)
        self.assertIn("node tools/tests/test_release_policy.cjs", workflow)
        self.assertIn('export GITHUB_REF="refs/heads/${ATRINIK_RELEASE_BRANCH}"', workflow)
        self.assertIn('export GITHUB_REF_NAME="${ATRINIK_RELEASE_BRANCH}"', workflow)
        self.assertIn('release_commit=$(git rev-parse HEAD)', workflow)
        self.assertIn('export GITHUB_SHA="${release_commit}"', workflow)

    def test_rehearsal_is_bound_to_current_main(self) -> None:
        workflow = self.text("release-rehearsal.yml")
        candidate = self.text("build-release-candidate.yml")
        self.assertIn('test "${DISPATCH_REF}" = refs/heads/main', workflow)
        self.assertIn("refs/remotes/origin/main", workflow)
        self.assertIn("needs: preflight", workflow)
        self.assertNotIn("contents: write", workflow)
        self.assertNotIn("contents: write", candidate)
        self.assertIn("source_epoch: ${{ needs.preflight.outputs.source_epoch }}", workflow)

    def test_release_consumers_use_the_digest_pinned_bundle_offline(self) -> None:
        candidate = self.text("build-release-candidate.yml")
        package = self.text("package-release.yml")
        descriptor = json.loads((ROOT / "dependencies.bundle.json").read_text())
        self.assertEqual(descriptor["image"], "ghcr.io/atrinik/classic-dependencies")
        self.assertRegex(descriptor["digest"], r"^sha256:[0-9a-f]{64}$")
        self.assertRegex(descriptor["material_digest"], r"^sha256:[0-9a-f]{64}$")
        self.assertIn("Verify durable dependency bundle", candidate)
        self.assertEqual(candidate.count("candidate-dependencies-${{"), 6)
        self.assertNotIn("name: release-dependencies-", candidate)
        # Four package builds, two image inventories, trusted probe readers, clean runtime loop, and graphical qualification.
        self.assertEqual(candidate.count("--network none"), 9)
        self.assertEqual(candidate.count("ATRINIK_DEPENDENCY_DOWNLOADS="), 4)
        self.assertEqual(candidate.count("ATRINIK_DEPENDENCY_CACHE_DIR="), 1)
        self.assertIn("tools/release/install_dependency_bundle.sh", candidate)
        self.assertIn("tools/release/install_dependency_bundle.sh", package)
        self.assertNotIn("dependencies.py sync", candidate)
        client_script = (ROOT / "client/tools/build-windows-package.sh").read_text()
        self.assertIn('dependency_sync_arguments+=(--cache "${dependency_downloads}" --refresh --offline)', client_script)
        installer = (ROOT / "tools/release/install_dependency_bundle.sh").read_text()
        self.assertIn('gh attestation verify "oci://${reference}"', installer)
        self.assertGreaterEqual(candidate.count("GH_TOKEN: ${{ github.token }}"), 1)

    def test_windows_package_profile_sound_override_is_explicit_and_bounded(self) -> None:
        script = (ROOT / "client/tools/build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        server_script = (ROOT / "server/tools/build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn('profile_sound=${ATRINIK_PROFILE_SOUND_DIR:-}', script)
        self.assertIn('expected_sound=$(realpath -e sound)', script)
        self.assertIn('selected_sound=$(realpath -e "${profile_sound}")', script)
        self.assertIn('find -P "${profile_sound}" ! -type d ! -type f', script)
        self.assertIn('"${host_python}" tools/dependencies.py sync', script)
        self.assertIn('"${host_python}" tools/dependencies.py verify', script)
        self.assertIn(
            'profile_content=${ATRINIK_PROFILE_CONTENT_DIR:-}', server_script
        )
        self.assertIn(
            'profile_resources=${ATRINIK_PROFILE_RESOURCES_DIR:-}', server_script
        )
        self.assertIn("validate_profile_tree ATRINIK_PROFILE_CONTENT_DIR", server_script)
        self.assertIn("validate_profile_tree ATRINIK_PROFILE_RESOURCES_DIR", server_script)
        self.assertIn(
            "PYTHONDONTWRITEBYTECODE=1 native_llvm ./atrinik-server", server_script
        )
        self.assertIn('"${host_python}" tools/dependencies.py sync', server_script)
        self.assertIn('"${host_python}" tools/dependencies.py verify', server_script)
        for workflow in ("build-release-candidate.yml", "package-release.yml"):
            workflow_text = self.text(workflow)
            self.assertNotIn("ATRINIK_PROFILE_SOUND_DIR", workflow_text)
            self.assertNotIn("ATRINIK_PROFILE_CONTENT_DIR", workflow_text)
            self.assertNotIn("ATRINIK_PROFILE_RESOURCES_DIR", workflow_text)

    def test_dependency_bundle_publication_is_trusted_and_digest_preserving(self) -> None:
        workflow = self.text("publish-dependency-bundle.yml")
        self.assertIn("branches: [main]", workflow)
        self.assertNotIn("paths:", workflow)
        self.assertIn("if: github.ref == 'refs/heads/main'", workflow)
        self.assertIn('test "${GITHUB_REF}" = refs/heads/main', workflow)
        self.assertIn("refs/remotes/origin/main", workflow)
        self.assertIn("packages: write", workflow)
        self.assertIn("oras cp --from-oci-layout", workflow)
        self.assertRegex(workflow, r"[0-9a-f]{64}  build/oras/oras\.tar\.gz")
        self.assertIn("sha256sum --check", workflow)
        self.assertIn("dependency_bundle.py build", workflow)
        self.assertNotIn("recover_attested_dependency_bundle.sh", workflow)
        self.assertNotIn("--trusted-bundle", workflow)
        self.assertIn("immutable dependency material tag exists", workflow)
        self.assertIn("tools/release/check_registry_version.py", workflow)
        self.assertIn("steps.material-tag.outputs.package_exists", workflow)
        self.assertIn("steps.material-tag.outputs.exists", workflow)
        self.assertIn("steps.material-tag.outputs.digest", workflow)
        self.assertIn('case "${PACKAGE_EXISTS}:${TAG_EXISTS}" in', workflow)
        self.assertIn("bootstrap_missing_package:", workflow)
        self.assertIn("github.event_name == 'workflow_dispatch'", workflow)
        self.assertRegex(workflow, r"materials-[0-9a-f]{64}\b")
        self.assertRegex(workflow, r"sha256:[0-9a-f]{64}\b")
        self.assertIn("use the documented recovery path", workflow)
        self.assertNotIn("oras repo tags", workflow)
        self.assertNotIn("pull_request:", workflow)
        self.assertNotIn("contents: write", workflow)
        self.assertIn("attestations: read", self.text("release.yml"))
        self.assertIn("attestations: read", self.text("release-rehearsal.yml"))
        package = self.text("package-release.yml")
        candidate_job = package.split("\n  candidate:\n", 1)[1].split(
            "\n  publish:\n", 1
        )[0]
        self.assertIn("attestations: read", candidate_job)

    def test_dependency_bundle_publication_bootstrap_is_explicit_and_fail_closed(self) -> None:
        workflow = self.text("publish-dependency-bundle.yml")
        step = workflow.index("        name: Publish or verify the immutable material tag")
        start = workflow.index("        run: |\n", step) + len("        run: |\n")
        lines = []
        for line in workflow[start:].splitlines(keepends=True):
            if line.strip() and not line.startswith("          "):
                break
            lines.append(line)
        script = textwrap.dedent("".join(lines))
        expected = json.loads(
            (ROOT / "dependencies.bundle.json").read_text(encoding="utf-8")
        )["digest"]

        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            fake_oras = directory / "oras"
            fake_oras.write_text(
                "#!/bin/sh\n"
                "printf '%s\\n' \"$*\" >>\"${ORAS_LOG}\"\n"
                "case \"$1\" in\n"
                "  cp) exit 0 ;;\n"
                "  resolve) printf '%s\\n' \"${EXPECTED_RESOLVE}\" ;;\n"
                "  *) exit 2 ;;\n"
                "esac\n",
                encoding="utf-8",
            )
            fake_oras.chmod(0o755)

            def run_case(
                *, package_exists: str, tag_exists: str,
                allow_missing: str, existing_digest: str = "",
            ) -> tuple[subprocess.CompletedProcess[str], str]:
                log = directory / "oras.log"
                log.unlink(missing_ok=True)
                output = directory / "github-output"
                output.unlink(missing_ok=True)
                environment = os.environ.copy()
                environment.update(
                    {
                        "ALLOW_MISSING_PACKAGE": allow_missing,
                        "EXISTING_DIGEST": existing_digest,
                        "EXPECTED_RESOLVE": expected,
                        "GITHUB_OUTPUT": str(output),
                        "ORAS_LOG": str(log),
                        "PACKAGE_EXISTS": package_exists,
                        "TAG_EXISTS": tag_exists,
                    }
                )
                result = subprocess.run(
                    [
                        "bash", "-euo", "pipefail", "-c",
                        script.replace("build/oras/oras", str(fake_oras)),
                    ],
                    cwd=ROOT,
                    env=environment,
                    check=False,
                    capture_output=True,
                    text=True,
                )
                return result, log.read_text() if log.exists() else ""

            result, log = run_case(
                package_exists="false", tag_exists="false", allow_missing="false"
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("use the documented recovery path", result.stderr)
            self.assertEqual(log, "")

            result, log = run_case(
                package_exists="false", tag_exists="false", allow_missing="true"
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("package is missing after bootstrap", result.stderr)
            self.assertEqual(log, "")

            result, log = run_case(
                package_exists="true", tag_exists="false", allow_missing="false"
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(log.count("cp --from-oci-layout"), 1)
            self.assertEqual(
                log.count("resolve ghcr.io/atrinik/classic-dependencies:"), 1
            )

            result, log = run_case(
                package_exists="true",
                tag_exists="true",
                allow_missing="false",
                existing_digest=expected,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn("cp --from-oci-layout", log)
            self.assertEqual(
                log.count("resolve ghcr.io/atrinik/classic-dependencies:"), 1
            )

            result, log = run_case(
                package_exists="true",
                tag_exists="true",
                allow_missing="false",
                existing_digest="sha256:" + "0" * 64,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("exists at sha256:", result.stderr)
            self.assertEqual(log, "")

            result, log = run_case(
                package_exists="false", tag_exists="true", allow_missing="true"
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("invalid material-tag audit result", result.stderr)
            self.assertEqual(log, "")

    def test_release_rebinds_current_release_branch_after_waiting_for_bundle(self) -> None:
        workflow = self.text("release.yml")
        bundle = workflow.index("Require the exact durable dependency bundle")
        rebind = workflow.index("Rebind release mutation to the current release branch")
        pending = workflow.index("Detect an incomplete semantic release")
        self.assertLess(bundle, rebind)
        self.assertLess(rebind, pending)
        rebind_step = workflow[rebind:pending]
        self.assertIn('select_release_batch.py --recheck', rebind_step)
        self.assertIn('--branch "${RELEASE_BRANCH}" --revision "${RELEASE_TRIGGER_SHA}"', rebind_step)
        self.assertIn('RELEASE_TRIGGER_SHA: ${{ steps.batch.outputs.revision }}', rebind_step)

    def test_dependency_bundle_install_fails_before_pull_without_attestation(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            binaries = Path(temporary)
            (binaries / "gh").write_text(
                "#!/usr/bin/env sh\nexit 42\n", encoding="utf-8"
            )
            docker_marker = binaries / "docker-called"
            (binaries / "docker").write_text(
                f"#!/usr/bin/env sh\ntouch '{docker_marker}'\nexit 0\n",
                encoding="utf-8",
            )
            (binaries / "gh").chmod(0o755)
            (binaries / "docker").chmod(0o755)
            environment = os.environ.copy()
            environment.update(
                {
                    "GITHUB_REPOSITORY": "atrinik/classic",
                    "PATH": f"{binaries}:{environment['PATH']}",
                }
            )
            result = subprocess.run(
                ["tools/release/install_dependency_bundle.sh"],
                cwd=ROOT,
                env=environment,
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 42)
            self.assertFalse(docker_marker.exists())

    def test_package_dispatch_is_bound_to_a_tag_or_current_main_recovery(self) -> None:
        workflow = self.text("package-release.yml")
        self.assertIn('test "${RELEASE_REF_TYPE}" = tag', workflow)
        self.assertIn('test "${GITHUB_REF}" = "refs/tags/${RELEASE_TAG}"', workflow)
        self.assertIn('test "${RELEASE_REF_TYPE}" = branch', workflow)
        self.assertIn('source_branch:', workflow)
        self.assertIn('test "${GITHUB_REF}" = "refs/heads/${RELEASE_SOURCE_BRANCH}"', workflow)
        self.assertIn('refs/remotes/origin/${RELEASE_SOURCE_BRANCH}', workflow)
        self.assertIn('test "$(git rev-parse HEAD)"', workflow)
        self.assertIn('refs/tags/${RELEASE_TAG}^{commit}', workflow)
        self.assertIn('select(.name == "Classic validation"', workflow)
        self.assertNotIn("immutable-releases", workflow)
        trusted_verifier_start = workflow.index(
            "      - name: Check out the trusted release verifier"
        )
        trusted_verifier_end = workflow.index(
            "      - uses: actions/download-artifact", trusted_verifier_start
        )
        trusted_verifier = workflow[trusted_verifier_start:trusted_verifier_end]
        self.assertNotIn("if: github.ref_type == 'branch'", trusted_verifier)
        self.assertIn("ref: ${{ github.sha }}", trusted_verifier)
        self.assertEqual(
            workflow.count(
                "python3 build/release-automation/tools/release/sync_release_assets.py"
            ),
            3,
        )
        self.assertNotIn("python3 tools/release/sync_release_assets.py", workflow)
        self.assertIn("--verify-only", workflow)
        self.assertIn(
            "RELEASE_ID: ${{ steps.final-assets.outputs.release_id }}", workflow
        )
        self.assertIn("--method PATCH", workflow)
        self.assertIn(
            '"repos/${RELEASE_REPOSITORY}/releases/${RELEASE_ID}"', workflow
        )
        self.assertIn("-F draft=false", workflow)
        self.assertIn('test "${published_tag}" = "${RELEASE_TAG}"', workflow)
        self.assertNotIn("gh release edit", workflow)
        self.assertLess(
            workflow.index("--verify-only"),
            workflow.index("--method PATCH"),
        )

    def test_production_metadata_can_read_drafts_without_broad_write_access(self) -> None:
        package = self.text("package-release.yml")
        candidate = self.text("build-release-candidate.yml")
        preflight_job = package[
            package.index("  preflight:") : package.index("  discord-config:")
        ]
        candidate_job = package[
            package.index("  candidate:") : package.index("  publish:")
        ]
        metadata_job = candidate[
            candidate.index("  metadata:") : candidate.index("  sources:")
        ]
        self.assertIn("contents: write", preflight_job)
        self.assertIn("Validate tag, release, checks, and ancestry", preflight_job)
        self.assertNotIn("gh release edit", preflight_job)
        for job in (candidate_job, metadata_job):
            self.assertIn("contents: read", job)
            self.assertNotIn("contents: write", job)
        self.assertEqual(package[: package.index("jobs:")].count("contents: read"), 1)

    def test_retained_publication_preflight_uses_the_current_branch_verifier(self) -> None:
        workflow = self.text("package-release.yml")
        preflight_job = workflow[
            workflow.index("  preflight:") : workflow.index("  discord-config:")
        ]
        self.assertIn("Check out the current release-branch recovery definition", preflight_job)
        self.assertIn("fetch-depth: 0", preflight_job)
        self.assertIn("ref: ${{ github.ref }}", preflight_job)
        self.assertIn('test "${GITHUB_REF}" = "refs/heads/${RELEASE_SOURCE_BRANCH}"', preflight_job)
        self.assertIn("python3 tools/release/validate_release.py", preflight_job)
        retained = preflight_job[preflight_job.index("name: Validate the retained complete candidate"):]
        self.assertIn('--recovery-branch "${RELEASE_SOURCE_BRANCH}"', retained)

    def test_candidate_builds_and_their_attestations_are_bound_to_the_tag(self) -> None:
        # GitHub signs attestations with the run's own ref and commit, so only
        # a tag-ref run can produce provenance that names the release tag.
        workflow = self.text("package-release.yml")
        preflight_job = workflow[
            workflow.index("  preflight:") : workflow.index("  discord-config:")
        ]
        guard = preflight_job[
            preflight_job.index("Require an immutable tag or validated release-branch definition"):
            preflight_job.index("id: metadata")
        ]
        self.assertIn("RELEASE_CANDIDATE_RUN_ID: ${{ inputs.candidate_run_id }}", guard)
        branch_mode = guard[guard.index("          else\n"):]
        self.assertLess(
            branch_mode.index('if test -z "${RELEASE_CANDIDATE_RUN_ID}"; then'),
            branch_mode.index('test "${RELEASE_REF_TYPE}" = branch'),
        )
        self.assertIn(
            'echo "candidate builds must run from refs/tags/${RELEASE_TAG}" >&2\n'
            "              exit 1\n",
            branch_mode,
        )
        metadata = preflight_job[
            preflight_job.index("id: metadata"):preflight_job.index("id: retained")
        ]
        self.assertIn("if: inputs.candidate_run_id == ''", metadata)
        self.assertIn('test "${GITHUB_REF_TYPE}" = tag', metadata)
        self.assertNotIn("--recovery-branch", metadata)
        retained = preflight_job[preflight_job.index("id: retained"):]
        self.assertIn(".head_sha, .head_branch] | @tsv", retained)
        self.assertIn('test "${run_ref}" = "${RELEASE_TAG}"', retained)
        self.assertIn(
            'test "${run_commit}" = "$(git rev-parse "refs/tags/${RELEASE_TAG}^{commit}")"',
            retained,
        )
        # Branch-ref publication never builds: both build jobs need no candidate run.
        for start, end in (("  discord-config:", "  candidate:"), ("  candidate:", "  publish:")):
            job = workflow[workflow.index(start) : workflow.index(end)]
            self.assertIn("inputs.candidate_run_id == ''", job)

    def test_publication_requires_tag_bound_provenance_after_every_attestation(self) -> None:
        workflow = self.text("package-release.yml")
        publish = workflow[workflow.index("  publish:") : workflow.index("  queue-latest:")]
        helper = "bash build/release-automation/tools/release/verify_tag_provenance.sh"
        self.assertEqual(publish.count(helper), 2)
        assets = publish.index("name: Require tag-bound provenance for every release asset")
        image = publish.index("name: Require tag-bound provenance for the server image")
        # Assets are verified after this run attests them and before any upload.
        self.assertLess(publish.index("name: Attest downloadable artifact provenance"), assets)
        self.assertLess(publish.index("name: Attest downloadable artifact SBOM"), assets)
        self.assertLess(assets, publish.index("name: Resume draft assets or verify the immutable release"))
        # The image is verified after its attestation and before publication.
        self.assertLess(publish.index("name: Verify the GitHub server-image attestation"), image)
        self.assertLess(image, publish.index("name: Recheck the exact release assets immediately before publication"))
        self.assertLess(image, publish.index("name: Publish the complete draft release"))
        for start, end in ((assets, publish.index("      - id: assets")),
                           (image, publish.index("      - id: final-assets"))):
            step = publish[start:end]
            self.assertNotIn("        if:", step)
            self.assertIn(helper, step)
        self.assertIn("assets=(build/release/*)", publish[assets:image])
        self.assertIn('"oci://ghcr.io/atrinik/classic-server@${IMAGE_DIGEST}"', publish[image:])
        script = (ROOT / "tools/release/verify_tag_provenance.sh").read_text(encoding="utf-8")
        for flag in ('--signer-workflow "${RELEASE_REPOSITORY}/.github/workflows/package-release.yml"',
                     '--source-digest "${RELEASE_COMMIT}"',
                     '--source-ref "refs/tags/${RELEASE_TAG}"',
                     "--deny-self-hosted-runners"):
            self.assertIn(flag, script)

    def test_release_validation_selects_the_aggregate_check_by_name(self) -> None:
        # Each Package Release attempt adds check runs to the tag commit; an
        # unfiltered first page can lose the aggregate after a few attempts.
        query = "check-runs?check_name=Classic%20validation&per_page=100"
        package = self.text("package-release.yml")
        self.assertIn(query, package)
        self.assertNotIn("check-runs?per_page=100", package)
        for helper in ("validate_release.py", "recover_release.py"):
            source = (ROOT / "tools/release" / helper).read_text(encoding="utf-8")
            self.assertIn('/check-runs"\n', source)
            self.assertIn('"?check_name=Classic%20validation&per_page=100"', source)
            self.assertNotIn("check-runs?per_page=100", source)

    def test_semantic_release_skips_cross_repository_issue_comments(self) -> None:
        config = (ROOT / ".releaserc.cjs").read_text(encoding="utf-8")
        workflow = self.text("release.yml")
        self.assertIn("failCommentCondition: false", config)
        self.assertIn("successCommentCondition: false", config)
        self.assertNotIn("issues: write", workflow)
        self.assertNotIn("pull-requests: write", workflow)

    def test_semantic_release_resolves_one_pending_draft_before_analysis(self) -> None:
        workflow = self.text("release.yml")
        detection = workflow.index("id: pending-release")
        recovery = workflow.index("Resume the incomplete package release")
        deletion = workflow.index("Delete the policy-listed empty failed draft")
        analysis = workflow.index("Analyze commits, tag, and publish release notes")
        self.assertLess(detection, recovery)
        self.assertLess(detection, deletion)
        self.assertLess(recovery, analysis)
        self.assertLess(deletion, analysis)
        self.assertIn("tools/release/resolve_pending_release.py", workflow)
        self.assertIn("steps.pending-release.outputs.action == 'resume'", workflow)
        self.assertIn(
            "steps.pending-release.outputs.action == 'delete-empty-draft'", workflow
        )
        self.assertIn("Resume the retained complete candidate", workflow)
        self.assertIn(
            "steps.pending-release.outputs.action == 'resume-retained-candidate'",
            workflow,
        )
        self.assertIn('--field "candidate_run_id=${CANDIDATE_RUN_ID}"', workflow)
        self.assertIn("Record pending release recovery disposition", workflow)
        self.assertIn("steps.pending-release.outputs.failure_class != ''", workflow)
        self.assertEqual(workflow.count("tools/release/resolve_pending_release.py"), 2)
        delete_step = workflow[deletion:recovery]
        self.assertIn('RELEASE_TAG: ${{ steps.pending-release.outputs.tag }}', delete_step)
        self.assertIn("--delete-policy-listed-empty-draft", delete_step)
        self.assertIn('--expected-tag "${RELEASE_TAG}"', delete_step)
        self.assertIn('--expected-release-id "${RELEASE_ID}"', delete_step)
        self.assertNotIn("gh api --method DELETE", delete_step)
        resume_step = workflow[recovery : workflow.index("Resume the retained complete candidate")]
        self.assertIn('[[ ${RELEASE_TAG} =~ ^v[0-9]+\\.[0-9]+\\.[0-9]+$ ]]', resume_step)
        self.assertIn('--ref "${RELEASE_TAG}"', resume_step)
        self.assertNotIn('--ref "${ATRINIK_RELEASE_BRANCH}"', resume_step)
        self.assertNotIn("--ref main", resume_step)
        self.assertIn('--field "source_branch=${ATRINIK_RELEASE_BRANCH}"', resume_step)
        self.assertIn(
            "steps.pending-release.outputs.action == 'none' ||",
            workflow,
        )
        self.assertIn(
            "steps.pending-release.outputs.action == 'delete-empty-draft'",
            workflow,
        )

    def test_retained_candidate_recovery_is_bound_and_does_not_rebuild(self) -> None:
        workflow = self.text("package-release.yml")
        self.assertIn("candidate_run_id:", workflow)
        self.assertIn("if: inputs.candidate_run_id == ''", workflow)
        self.assertIn("if: inputs.candidate_run_id != ''", workflow)
        self.assertIn("complete-release-candidate-'", workflow)
        self.assertIn("Validate complete release candidate", workflow)
        self.assertIn("Publish unified release", workflow)
        self.assertIn(".size_in_bytes > 0", workflow)
        self.assertIn('startswith("sha256:")', workflow)
        self.assertIn(".github/workflows/package-release.yml", workflow)
        self.assertIn(".head_repository.full_name", workflow)
        self.assertIn('"${run_commit}" HEAD', workflow)
        self.assertIn("run-id: ${{ inputs.candidate_run_id || github.run_id }}", workflow)
        self.assertIn("retained candidate has no matching versioned server image", workflow)
        self.assertIn("--recovery-branch", workflow)
        self.assertIn(
            "build/release-automation/tools/release/locked_inputs.py", workflow
        )
        self.assertNotIn("--clobber", workflow)

    def test_release_mutations_share_one_concurrency_namespace(self) -> None:
        release = self.text("release.yml")
        package = self.text("package-release.yml")
        recovery = self.text("recover-release.yml")
        candidate = self.text("build-release-candidate.yml")
        self.assertIn("group: classic-release-publication", release)
        self.assertIn("group: classic-release-publication", package)
        self.assertIn("group: classic-release-publication", recovery)
        self.assertIn("classic-release-candidate-", candidate)
        for workflow in (release, package, recovery):
            self.assertIn("queue: max", workflow)
            self.assertIn("cancel-in-progress: false", workflow)

    def test_semantic_mutation_sites_recheck_after_pending_resolution(self) -> None:
        workflow = self.text("release.yml")
        mutations = workflow.split("      - name: ")
        for name in ("Delete the policy-listed empty failed draft",
                     "Resume the incomplete package release", "Resume the retained complete candidate",
                     "Analyze commits, tag, and publish release notes"):
            step = next(step for step in mutations if step.startswith(name))
            self.assertIn("select_release_batch.py --recheck --require-current", step)
            fence = step.index("select_release_batch.py --recheck --require-current")
            write = min(step.index(command) for command in
                        ("--delete-policy-listed-empty-draft", "gh workflow run", "npx --yes")
                        if command in step)
            self.assertLess(fence, write)

    def test_latest_alias_has_one_globally_serialized_owner(self) -> None:
        package = self.text("package-release.yml")
        promoter = self.text("promote-latest.yml")
        queue_job = package[package.index("  queue-latest:") :]
        self.assertNotIn("imagetools create", package)
        self.assertIn("push-to-registry: true", package)
        self.assertIn("needs: publish", queue_job)
        self.assertIn("if: always() && needs.publish.result == 'success'", queue_job)
        self.assertIn("group: classic-promote-latest", promoter)
        self.assertIn("contents: write", promoter)
        self.assertIn("Check out the trusted promotion verifier", promoter)
        self.assertIn("path: build/release-automation", promoter)
        self.assertIn("ref: ${{ github.sha }}", promoter)
        self.assertIn(
            "build/release-automation/tools/release/locked_inputs.py", promoter
        )
        self.assertIn('--root "${GITHUB_WORKSPACE}"', promoter)
        self.assertIn(
            "build/release-automation/tools/release/check_registry_version.py",
            promoter,
        )
        self.assertEqual(
            promoter.count(
                "build/release-automation/tools/release/check_latest_release.py"
            ),
            2,
        )
        self.assertEqual(
            promoter.count(
                "build/release-automation/tools/release/check_registry_version.py"
            ),
            2,
        )
        self.assertIn("gh attestation verify", promoter)
        self.assertIn("Reconcile GitHub's latest release designation", promoter)
        self.assertIn("-f make_latest=true", promoter)
        self.assertIn("--tag latest", promoter)
        resolver = (ROOT / "tools" / "release" / "check_latest_release.py").read_text(
            encoding="utf-8"
        )
        self.assertIn("--paginate", resolver)
        self.assertIn('"--jq"', resolver)
        self.assertIn('".[]"', resolver)
        self.assertNotIn("--slurp", resolver)
        self.assertIn("/releases?per_page=100", resolver)

    def test_recovery_and_manual_promotion_require_main_definitions(self) -> None:
        recovery = self.text("recover-release.yml")
        promoter = self.text("promote-latest.yml")
        self.assertIn("RELEASE_SOURCE_BRANCH: ${{ inputs.source_branch || 'main' }}", recovery)
        self.assertIn('test "${GITHUB_REF}" = "refs/heads/${RELEASE_SOURCE_BRANCH}"', recovery)
        self.assertIn("--source-branch", recovery)
        self.assertIn('test "${GITHUB_REF}" = refs/heads/main', promoter)
        self.assertIn("Require the exact current main promotion definition", promoter)
        self.assertIn("PROMOTION_WORKFLOW_SHA: ${{ github.sha }}", promoter)
        self.assertIn('test "$(git rev-parse HEAD)"', promoter)
        self.assertIn("refs/remotes/origin/main", promoter)

    def test_automatic_and_recovery_notes_use_the_same_pinned_toolchain(self) -> None:
        release = self.text("release.yml")
        recovery = self.text("recover-release.yml")
        check = self.text("check.yml")
        packages = (
            "--package=semantic-release@25.0.9",
            "--package=@semantic-release/commit-analyzer@13.0.1",
            "--package=@semantic-release/release-notes-generator@14.1.1",
            "--package=@semantic-release/exec@7.1.0",
            "--package=conventional-changelog-conventionalcommits@9.3.1",
        )
        for workflow in (release, recovery, check):
            for package in packages:
                with self.subTest(package=package):
                    self.assertEqual(workflow.count(package), 1)
        self.assertIn("node tools/release/run_semantic_release.mjs", release)
        self.assertIn("node tools/release/generate_release_notes.mjs", recovery)
        self.assertIn("node --test tools/tests/test_first_parent_release.mjs", check)
        self.assertIn("node tools/tests/test_release_policy.cjs", check)

    def test_recovery_uses_first_parent_notes_file(self) -> None:
        recovery = self.text("recover-release.yml")
        self.assertIn("--github-output", recovery)
        self.assertIn("steps.recovery.outputs.previous_tag", recovery)
        self.assertIn("--notes-file build/release-notes.md", recovery)
        self.assertNotIn("--generate-notes", recovery)

    def test_rehearsal_image_requests_provenance_and_sbom(self) -> None:
        candidate = self.text("build-release-candidate.yml")
        self.assertGreaterEqual(candidate.count("provenance: mode=max"), 1)
        self.assertGreaterEqual(candidate.count("sbom: true"), 1)

    @staticmethod
    def runner_component(runner: str, component: str) -> str:
        block = runner[runner.index(f"\n  {component})\n") :]
        return block[: block.index("\n    ;;")]

    def test_server_validation_matrix_covers_every_variant(self) -> None:
        workflow = self.text("check.yml")
        server = workflow[
            workflow.index("  server:\n    name: Server validation") : workflow.index(
                "  client:\n    name: Client validation"
            )
        ]
        self.assertIn("      fail-fast: false\n", server)
        self.assertIn("        variant: [coverage, release, sanitizers]\n", server)
        # A variant that may fail quietly would hide from the job result.
        self.assertNotIn("continue-on-error", server[: server.index("    steps:")])
        self.assertIn(
            "tools/ci/run_linux_check.sh 'server-${{ matrix.variant }}' /workspace",
            server,
        )
        self.assertIn("name: linux-server-${{ matrix.variant }}-ccache-", server)
        self.assertIn("path: build/ci-evidence/ccache-server-${{ matrix.variant }}.tsv", server)
        for name in (
            "Cover local admin socket with root and unauthorized peers",
            "Upload coverage",
        ):
            self.assertIn(
                f"      - name: {name}\n        if: matrix.variant == 'coverage'\n",
                server,
            )
        self.assertEqual(server.count("if: matrix.variant"), 2)
        aggregate = workflow[workflow.index("  classic-validation:") :]
        self.assertIn("      - server\n", aggregate)
        self.assertIn("--server-result '${{ needs.server.result }}'", aggregate)

    def test_server_validation_exercises_release_ndebug(self) -> None:
        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn(".tools.clang", runner)
        self.assertIn("= 23.1.3", runner)
        self.assertIn("--build-dir build/llvm-coverage", runner)
        self.assertNotIn("coverage_preset=linux-coverage", runner)
        self.assertNotIn("ATRINIK_LLVM_TOOLCHAIN", runner)
        variants = {
            variant: self.runner_component(runner, f"server-{variant}")
            for variant in ("coverage", "release", "sanitizers")
        }
        # Each variant configures, builds and tests exactly its own preset.
        for variant, preset, build, test in (
            ("coverage", "llvm-coverage",
             "cmake --build --preset llvm-coverage --parallel",
             "ctest --preset llvm-coverage --parallel 4 -LE performance"),
            ("release", "linux-release",
             'cmake --build "${release_directory}" --parallel',
             'ctest --test-dir "${release_directory}" --output-on-failure --parallel 4 -LE performance'),
            ("sanitizers", "linux-sanitizers",
             'cmake --build "${sanitizer_directory}" --parallel',
             'ctest --test-dir "${sanitizer_directory}" --output-on-failure --parallel 4 -LE performance'),
        ):
            with self.subTest(variant=variant):
                server = variants[variant]
                self.assertEqual(
                    re.findall(r"cmake --preset (\S+)", server), [preset]
                )
                self.assertLess(server.index(f"cmake --preset {preset}"),
                                server.index(build))
                self.assertLess(server.index(build), server.index(test))
                self.assertEqual(server.count("ctest "), 1)
                self.assertIn("python3 tools/dependencies.py verify", server)
        self.assertIn("export_coverage server", variants["coverage"])
        self.assertIn(
            "env ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1",
            variants["sanitizers"],
        )
        tool_tests = "python3 -m unittest discover -s tools/tests -p 'test_*.py'"
        self.assertEqual(
            [name for name, block in variants.items() if tool_tests in block],
            ["release"],
        )

        presets = json.loads((ROOT / "server/CMakePresets.json").read_text())
        self.assertEqual(
            {
                preset["name"]: preset["execution"]["jobs"]
                for preset in presets["testPresets"]
            },
            {
                "linux-debug": 4,
                "linux-sanitizers": 4,
                "linux-coverage": 4,
                "llvm-coverage": 4,
                "linux-release": 4,
            },
        )

        cmake = (ROOT / "server/CMakeLists.txt").read_text()
        self.assertNotIn("RESOURCE_LOCK server-test-runtime", cmake)
        self.assertIn("tools/run_isolated_test.py", cmake)
        self.assertIn("-fprofile-update=atomic", cmake)

        migration = (
            ROOT / "server/src/tests/assetspath_migration.py"
        ).read_text()
        self.assertNotIn("timeout=15", migration)
        self.assertEqual(
            migration.count("timeout=SERVER_TIMEOUT_SECONDS"), 3
        )

    def test_core_validation_runs_libatrinik_sanitizers(self) -> None:
        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        core = self.runner_component(runner, "core")
        self.assertIn("cmake --preset linux-sanitizers", core)
        self.assertIn('cmake --build "${sanitizer_directory}" --parallel', core)
        self.assertIn('ctest --test-dir "${sanitizer_directory}" --output-on-failure', core)
        self.assertIn("ASAN_OPTIONS=detect_leaks=0:halt_on_error=1", core)
        self.assertIn("UBSAN_OPTIONS=halt_on_error=1", core)

        presets = json.loads((ROOT / "libatrinik/CMakePresets.json").read_text())
        for section in ("configurePresets", "buildPresets", "testPresets"):
            self.assertIn(
                "linux-sanitizers",
                {preset["name"] for preset in presets[section]},
            )

    def test_component_validation_compares_conventional_and_pch_builds(self) -> None:
        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        server = "".join(
            self.runner_component(runner, f"server-{variant}")
            for variant in ("coverage", "release", "sanitizers")
        )
        client = self.runner_component(runner, "client")
        for name, component in (("server", server), ("client", client)):
            with self.subTest(component=name):
                coverage = component.index("cmake --preset llvm-coverage")
                release = component.index("cmake --preset linux-release")
                sanitizers = component.index("cmake --preset linux-sanitizers")
                self.assertLess(coverage, release)
                self.assertLess(release, sanitizers)
                if name == "server":
                    self.assertIn("-DENABLE_PRECOMPILED_HEADERS=OFF", component)
                    self.assertEqual(
                        component.count("-DENABLE_PRECOMPILED_HEADERS=OFF"), 1
                    )
                else:
                    self.assertNotIn("-DENABLE_PRECOMPILED_HEADERS=OFF", component)
                self.assertIn("ctest --preset llvm-coverage", component)
                self.assertIn('ctest --test-dir "${release_directory}" --output-on-failure', component)
                self.assertIn('ctest --test-dir "${sanitizer_directory}" --output-on-failure', component)

    def test_linux_validation_routes_every_noncoverage_operation_to_selected_tree(self) -> None:
        runner = (ROOT / "tools/ci/run_linux_check.sh").read_text()
        for name, directory in (
            ("release_directory", "build/llvm-release"),
            ("integrated_release_directory", "build/integrated-llvm-release"),
            ("sanitizer_directory", "build/llvm-sanitizers"),
            ("protocol_directory", "build/llvm-check"),
            ("library_release_directory", "build/llvm-release"),
            ("install_directory", "build/llvm-install"),
            ("consumer_directory", "build/llvm-consumer"),
        ):
            self.assertIn(f"{name}={directory}\n", runner)
        self.assertNotIn("cmake --build --preset linux-release", runner)
        self.assertNotIn("cmake --build --preset linux-sanitizers", runner)
        self.assertNotIn("ctest --preset linux-release", runner)
        self.assertNotIn("ctest --preset linux-sanitizers", runner)
        for line in runner.splitlines():
            if "cmake --preset linux-release" in line:
                self.assertRegex(line, r'-B "\$\{(?:integrated_)?release_directory\}"')
            elif "cmake --preset linux-sanitizers" in line:
                self.assertIn('-B "${sanitizer_directory}"', line)
        for root in ("source_root", "baseline_root"):
            self.assertIn(f'${{{root}}}/client/${{release_directory}}/atrinik', runner)
        self.assertIn('${source_root}/server/${release_directory}', runner)
        for operation in (
            'cmake -S "${source_root}/protocol" -B "${source_root}/protocol/${protocol_directory}"',
            'cmake --build "${source_root}/protocol/${protocol_directory}"',
            'ctest --test-dir "${source_root}/protocol/${protocol_directory}"',
            'cmake -S . -B "${library_release_directory}" -DCMAKE_BUILD_TYPE=Release',
            'cmake --build "${library_release_directory}"',
            'cmake --install "${library_release_directory}"',
            '-DCMAKE_INSTALL_PREFIX="${PWD}/${install_directory}"',
            'cmake -S tests/consumer -B "${consumer_directory}"',
            '-DCMAKE_PREFIX_PATH="${PWD}/${install_directory}"',
            'cmake --build "${consumer_directory}"',
            '"${consumer_directory}/libatrinik-consumer"',
            'cmake --build "${integrated_release_directory}"',
        ):
            self.assertIn(operation, runner)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ctest"), "CMake and CTest required")
    def test_noncoverage_ctest_executes_selected_tree_with_stale_preset_tree_present(self) -> None:
        runner = (ROOT / "tools/ci/run_linux_check.sh").read_text()
        ctest = os.environ.get("ATRINIK_CTEST_COMPAT_EXECUTABLE", shutil.which("ctest"))
        with tempfile.TemporaryDirectory() as temporary:
            fixture = Path(temporary)
            binaries = fixture / "bin"
            binaries.mkdir()
            (binaries / "ctest").symlink_to(ctest)
            for component, module, count in (
                ("core", "libatrinik", 1),
                ("server-release", "server", 1),
                ("server-sanitizers", "server", 1),
                ("client", "client", 2),
            ):
                block = self.runner_component(runner, component)
                commands = [line.strip() for line in block.splitlines()
                            if 'ctest --test-dir "${release_directory}"' in line
                            or 'ctest --test-dir "${sanitizer_directory}"' in line]
                self.assertEqual(len(commands), count)
                source = fixture / component
                source.mkdir()
                (source / "CMakePresets.json").write_text((ROOT / module / "CMakePresets.json").read_text())
                (source / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.21)\nproject(ctest_directory NONE)\n"
                    "enable_testing()\n"
                    "if(WRONG_TREE)\n"
                    "  add_test(NAME wrong_preset_tree COMMAND ${CMAKE_COMMAND} -E false)\n"
                    "else()\n"
                    "  add_test(NAME selected_tree COMMAND ${CMAKE_COMMAND} -E echo selected-tree-executed)\n"
                    "  if(PERFORMANCE_FIXTURE)\n"
                    "    add_test(NAME excluded_performance COMMAND ${CMAKE_COMMAND} -E false)\n"
                    "    set_tests_properties(excluded_performance PROPERTIES LABELS performance)\n"
                    "  endif()\nendif()\n"
                )
                for command in commands:
                    variant = "release" if "release_directory" in command else "sanitizers"
                    for cohort in ("linux", "llvm"):
                        directory = source / "build" / f"{cohort}-{variant}"
                        configure = subprocess.run(
                            ["cmake", "-S", str(source), "-B", str(directory),
                             "-DWRONG_TREE=ON" if cohort == "linux" else "-DWRONG_TREE=OFF",
                             "-DPERFORMANCE_FIXTURE=OFF" if component == "core" else "-DPERFORMANCE_FIXTURE=ON"],
                            capture_output=True, text=True,
                        )
                        self.assertEqual(configure.returncode, 0, configure.stdout + configure.stderr)
                    result = subprocess.run(
                        ["bash", "-euc", command], cwd=source, capture_output=True, text=True,
                        env={**os.environ, "PATH": str(binaries) + os.pathsep + os.environ["PATH"],
                             "release_directory": "build/llvm-release", "sanitizer_directory": "build/llvm-sanitizers"},
                    )
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn("selected_tree", result.stdout)
                    self.assertNotIn("wrong_preset_tree", result.stdout)
                    self.assertNotIn("excluded_performance", result.stdout)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ctest") and shutil.which("cc") and shutil.which("ninja"), "CMake, CTest, Ninja and a C compiler required")
    def test_linux_validation_preserves_old_compiler_caches_in_both_orders(self) -> None:
        runner = (ROOT / "tools/ci/run_linux_check.sh").read_text()
        selection = runner[runner.index("release_directory="):runner.index("\nlauncher=(")]
        names = (
            "release_directory", "integrated_release_directory", "sanitizer_directory",
            "protocol_directory", "library_release_directory", "install_directory",
            "consumer_directory",
        )
        previous = ("build/linux-release", "build/integrated-linux-release", "build/linux-sanitizers",
                    "build/check", "build/release", "build/install", "build/consumer")
        expected = ("build/llvm-release", "build/integrated-llvm-release", "build/llvm-sanitizers",
                    "build/llvm-check", "build/llvm-release", "build/llvm-install", "build/llvm-consumer")
        result = subprocess.run(
            ["bash", "-euc", selection + '\nprintf "%s\\n" ' +
             " ".join(f'"${{{name}}}"' for name in names)],
            capture_output=True, text=True, check=True)
        selected = tuple(result.stdout.splitlines())
        self.assertEqual(selected, expected)
        self.assertTrue(all(old != native for old, native in zip(previous, selected)))
        with tempfile.TemporaryDirectory() as temporary:
            fixture = Path(temporary)
            # Distinct fixture paths use the available host compiler to exercise
            # CMake's persistent compiler cache; this is not a Classic build or
            # a simulated LLVM identity used to bypass production validation.
            drivers = {}
            for name in ("previous", "selected"):
                driver = fixture / (name + "-compiler-driver")
                driver.symlink_to(shutil.which("cc"))
                drivers[name] = driver
            for order in (("previous", "selected", "previous"),
                          ("selected", "previous", "selected")):
                source = fixture / (order[0] + "-first")
                source.mkdir()
                (source / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.20)\nproject(cache_fixture C)\n"
                    "enable_testing()\nadd_test(NAME cache_fixture COMMAND ${CMAKE_COMMAND} -E true)\n")
                (source / "CMakePresets.json").write_text(
                    (ROOT / "client/CMakePresets.json").read_text())
                visited = set()
                for mode in order:
                    visited.add(mode)
                    directories = previous if mode == "previous" else selected
                    for name, directory in zip(names, directories):
                        if name == "install_directory":
                            continue
                        build = source / name / directory
                        preset = (
                            "linux-release" if name in ("release_directory", "integrated_release_directory")
                            else "linux-sanitizers" if name == "sanitizer_directory" else None)
                        configure = (
                            ["cmake", "--preset", preset, "-B", str(build)] if preset
                            else ["cmake", "-S", str(source), "-B", str(build), "-G", "Ninja"])
                        result = subprocess.run(
                            configure, cwd=source, env={**os.environ, "CC": str(drivers[mode])},
                            capture_output=True, text=True)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        cache = (build / "CMakeCache.txt").read_text()
                        self.assertIn(f"CMAKE_C_COMPILER:FILEPATH={drivers[mode]}\n", cache)
                        if preset:
                            build_type = "Debug" if preset == "linux-sanitizers" else "Release"
                            self.assertIn(f"CMAKE_BUILD_TYPE:STRING={build_type}\n", cache)
                            result = subprocess.run(
                                ["cmake", "--build", str(build)], capture_output=True, text=True)
                            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                            result = subprocess.run(
                                ["ctest", "--test-dir", str(build), "--output-on-failure", "--no-tests=error"],
                                cwd=source, capture_output=True, text=True)
                            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                            self.assertIn("cache_fixture", result.stdout)
                    # Check every cache after each switch to prove both coordinates
                    # retain the compiler selected by their own first configure.
                    for configured in visited:
                        cached = previous if configured == "previous" else selected
                        for name, directory in zip(names, cached):
                            if name == "install_directory":
                                continue
                            cache = source / name / directory / "CMakeCache.txt"
                            if cache.exists():
                                self.assertIn(f"CMAKE_C_COMPILER:FILEPATH={drivers[configured]}\n",
                                              cache.read_text())

    def test_movement_regression_compares_immutable_baselines_across_contracts(self) -> None:
        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        client_start = runner.index("  client-benchmark)")
        client = runner[client_start : runner.index("esac", client_start)]

        self.assertIn("movement_contract_paths=(", client)
        self.assertIn("movement_rendering_paths=(", client)
        for path in (
            "client/src/client/animations.c",
            "client/src/client/image.c",
            "client/src/client/lighting.c",
            "client/src/client/sprite.c",
            "client/src/client/texture.c",
            "client/src/client/video.c",
            "client/src/gui/misc/effects.c",
            "client/src/gui/toolkit/surface_primitives.c",
            "client/src/gui/widgets/map.c",
            "client/src/gui/widgets/minimap.c",
            "client/src/gui/widgets/render_profiler.c",
        ):
            self.assertIn(path, client)
        self.assertIn('"${movement_rendering_paths[@]}"', client)
        self.assertIn("client/tools/verify_movement_probe_control.py", client)
        self.assertIn(
            'python3 "${source_root}/client/tools/verify_movement_probe_control.py"',
            client,
        )
        self.assertIn(
            '"${benchmark_base_sha}:client/tools/movement_benchmark_schema.py"',
            client,
        )
        self.assertIn(
            "comparison_note=bootstrap-base-missing-movement-instrumentation",
            client,
        )
        self.assertIn(
            "comparison_note=baseline-movement-schema-mismatch",
            client,
        )
        mismatch = client.index("comparison_note=baseline-movement-schema-mismatch")
        normal = client.index(
            "comparison_note=performance-calibration-pending-sibling-integration",
            mismatch,
        )
        self.assertIn("movement_action=compare", client[mismatch:normal])
        self.assertIn("baseline_needed=true", client[mismatch:normal])
        self.assertIn('--comparison-note "${comparison_note}"', client)
        self.assertIn("--informational-performance", client)
        self.assertIn('--baseline-schema "${movement_baseline_schema}"', client)
        self.assertIn('cp -- "${baseline_root}/client/tools/movement_benchmark_schema.py"', client)
        self.assertIn("movement_event_name} == merge_group", client)
        self.assertIn("the full movement matrix is candidate-only", client)
        self.assertEqual(client.count("--discrete-manifest"), 2)
        self.assertIn("movement_matrix_arguments+=(--full-matrix)", client)
        self.assertIn("lighting-regression-generation-failed", client)
        self.assertIn(
            "lighting-base-missing-benchmark-instrumentation",
            client,
        )
        self.assertNotIn("lighting_bootstrap", client)
        self.assertNotIn("instrumentation_patch", client)
        self.assertNotIn('git -C "${baseline_root}" apply', client)
        self.assertIn(
            'git -C "${baseline_root}" diff --quiet HEAD --',
            client,
        )

    def test_timed_pr_benchmarks_are_explicit_isolated_and_fork_safe(self) -> None:
        check = self.text("check.yml")
        client = check[
            check.index("  client:\n    name: Client validation") : check.index(
                "  integrated:"
            )
        ]
        benchmark_materials = (
            "client/tools/benchmark_lighting_regression.py",
            "client/tools/benchmark_movement_regression.py",
            "client/tools/movement_benchmark_schema.py",
            "client/src/tests/fixtures/player_view/movement-lighting-isolated.xml",
            "client/src/tests/fixtures/player_view/movement-lighting-static-delta.map2.hex",
        )
        self.assertNotIn("ATRINIK_BENCHMARK", client)
        for material in benchmark_materials:
            self.assertNotIn(f"--material {material}", client)
        self.assertNotIn("movement-comment.md", check)
        self.assertNotIn("movement-regression-comment", check)
        self.assertIn("linux-client-ccache-${{ github.run_attempt }}", client)
        self.assertIn("path: build/ci-evidence/ccache-client.tsv", client)
        for runner_identity in ("CI", "ImageOS", "ImageVersion", "RUNNER_ARCH", "RUNNER_OS"):
            self.assertIn(f"--env {runner_identity} \\", client)
        self.assertNotIn("schedule", check[: check.index("jobs:")])
        self.assertIn("  workflow_dispatch:\n", check[: check.index("jobs:")])
        self.assertIn(
            "github.event_name == 'workflow_dispatch' && github.run_id || github.ref",
            check[: check.index("jobs:")],
        )
        core = check[
            check.index("  core:\n    name: Core validation") : check.index(
                "  server:\n    name: Server validation"
            )
        ]
        self.assertIn("CHECK_EVENT_NAME: ${{ github.event_name }}", core)
        self.assertIn("tools/ci/release_history_ref.py", core)
        self.assertIn('--event "${CHECK_EVENT_NAME}"', core)
        self.assertIn('--release-history-ref "${release_history_ref}"', core)

        workflow = self.text("pr-benchmarks.yml")
        triggers = workflow[: workflow.index("jobs:")]
        for action in ("opened", "reopened", "synchronize", "labeled", "unlabeled"):
            self.assertIn(action, triggers)
        self.assertNotIn("pull_request_target", workflow)
        self.assertIn("contains(github.event.pull_request.labels.*.name, 'ci: benchmark')", workflow)
        self.assertIn("benchmark_client=false", workflow)
        self.assertIn("benchmark_server=false", workflow)
        self.assertIn("event_relevant=false", workflow)
        self.assertIn("unrelated label transition was ignored", workflow)
        self.assertIn("github.run_id || github.event.pull_request.number", workflow)
        self.assertIn("no benchmark-sensitive path changed", workflow)
        self.assertIn("tools/ci/run_linux_check.sh client-benchmark", workflow)
        client_benchmark = workflow[
            workflow.index("  client:\n    name: Requested client benchmarks") : workflow.index(
                "  server:\n    name: Requested server content benchmark"
            )
        ]
        for material in benchmark_materials:
            self.assertEqual(client_benchmark.count(f"--material {material}"), 1)
        self.assertIn("python3 tools/ci/server_benchmark.py compare", workflow)
        self.assertIn('--base "${BASE_SHA}" --head "${HEAD_SHA}"', workflow)
        self.assertNotIn("tools/ci/run_linux_check.sh server-benchmark /workspace", workflow)
        self.assertNotIn("recover_attested_dependency_bundle.sh", workflow)
        self.assertNotIn("--trusted-bundle", workflow)
        self.assertIn("github.event.pull_request.base.sha", workflow)
        self.assertIn("github.event.pull_request.head.sha", workflow)
        self.assertIn("--network none", workflow)
        self.assertIn("persist-credentials: false", workflow)
        self.assertIn("if: always()", workflow)
        aggregate = check[check.index("  classic-validation:") :]
        self.assertNotIn("benchmark", aggregate.lower())
        self.assertIn("name: Classic validation", aggregate)
        self.assertIn("CHANGES_RESULT: ${{ needs.changes.result }}", workflow)
        self.assertIn("classification finished with", workflow)
        comment = workflow[workflow.index("  movement-comment:") :]
        self.assertIn(
            "github.event.pull_request.head.repo.full_name == github.repository",
            comment,
        )
        self.assertIn("      actions: read\n      pull-requests: write\n", comment)
        self.assertNotIn("contents: write", comment)
        self.assertNotIn("id-token: write", comment)
        self.assertIn("continue-on-error: true", comment)
        self.assertIn("Publish one bounded pre-rendered summary comment", comment)
        self.assertIn("evidence/movement-comment.md", comment)
        self.assertIn("test \"$(wc -c <evidence/movement-comment.md)\" -le 65536", comment)
        self.assertIn("--paginate", comment)
        self.assertNotIn("--slurp", comment)
        self.assertIn("sed -n '1p'", comment)

    def test_windows_packages_persist_toolchain_bound_compiler_caches(self) -> None:
        candidate = self.text("build-release-candidate.yml")
        cache_action = "actions/cache@"
        self.assertEqual(candidate.count(cache_action), 3)
        self.assertIn("name: Build release GPU shader cohort", candidate)
        self.assertIn("candidate-gpu-shaders-${{ needs.metadata.outputs.tag }}", candidate)
        client_job = candidate[
            candidate.index("  client-windows:") : candidate.index("  server-windows:")
        ]
        server_job = candidate[
            candidate.index("  server-windows:") : candidate.index("  server-image:")
        ]
        digest = WINDOWS_GENERAL_DIGEST
        image = WINDOWS_GENERAL_IMAGE
        self.assertEqual(
            candidate.count(f"WINDOWS_BUILD_CACHE_EPOCH: llvm-23.1.3-{WINDOWS_PRODUCER_REVISION}-{digest}"), 1
        )
        from tools.release.windows_producer import LLVM_IMAGE, MXE_IMAGE
        self.assertEqual(LLVM_IMAGE, image)
        self.assertNotEqual(MXE_IMAGE, LLVM_IMAGE)
        self.assertIn("windows_cache_epoch: ${{ steps.metadata.outputs.windows_cache_epoch }}", candidate)
        self.assertNotIn("ghcr.io/atrinik/windows-build:1.0.5", candidate)
        for job, component in ((client_job, "client"), (server_job, "server")):
            with self.subTest(component=component):
                self.assertIn(f"path: {component}/build/ccache", job)
                self.assertIn(f"windows-{component}-ccache-v1-", job)
                self.assertIn("WINDOWS_BUILD_IMAGE: ${{ needs.metadata.outputs.windows_image }}", job)
                self.assertIn("WINDOWS_BUILD_CACHE_EPOCH: ${{ needs.metadata.outputs.windows_cache_epoch }}", job)
                self.assertEqual(job.count('"${WINDOWS_BUILD_IMAGE}"'), 2)
                self.assertEqual(job.count("${{ env.WINDOWS_BUILD_CACHE_EPOCH }}"), 2)
                self.assertIn("${{ runner.os }}-${{ runner.arch }}", job)
                self.assertIn("${{ needs.metadata.outputs.version }}", job)
                self.assertIn(f"'{component}/src/**'", job)
                self.assertNotIn(f"'{component}/**'", job)
                self.assertIn("ccache --zero-stats", job)
                self.assertIn("ccache --show-stats", job)
                self.assertIn("--env CCACHE_MAXSIZE=500M", job)
                self.assertIn(
                    f"--env CCACHE_TEMPDIR=/tmp/atrinik-{component}-ccache", job
                )
                self.assertIn('"${producer_environment[@]}"', job)
                self.assertIn('--format docker-env > "${arguments_path}"', job)
        self.assertEqual(candidate.count("ccache --zero-stats"), 2)
        self.assertEqual(candidate.count("ccache --show-stats"), 2)
        self.assertEqual(candidate.count("--env CCACHE_MAXSIZE=500M"), 2)
        self.assertEqual(candidate.count('"${producer_environment[@]}"'), 2)

    def test_discord_application_id_is_release_only_package_data(self) -> None:
        package = self.text("package-release.yml")
        candidate = self.text("build-release-candidate.yml")
        config = package[
            package.index("  discord-config:") : package.index("  candidate:")
        ]
        candidate_job = package[
            package.index("  candidate:") : package.index("  publish:")
        ]
        client = candidate[
            candidate.index("  client-windows:") : candidate.index("  server-windows:")
        ]
        cmake = (ROOT / "client" / "CMakeLists.txt").read_text(encoding="utf-8")
        package_script = (ROOT / "client" / "tools" / "build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("if: inputs.candidate_run_id == ''", config)
        self.assertIn("needs: preflight", config)
        self.assertIn("environment: discord-release", config)
        self.assertIn("secrets.DISCORD_APPLICATION_ID", config)
        self.assertIn("umask 077", config)
        self.assertNotIn("echo", config)
        self.assertIn("retention-days: 1", config)
        artifact_name = "name: discord-application-id-${{ inputs.tag }}"
        self.assertEqual(config.count(artifact_name), 1)
        self.assertEqual(client.count(artifact_name), 1)
        self.assertIn("needs: [preflight, discord-config]", candidate_job)
        self.assertIn("needs.discord-config.result == 'success'", candidate_job)
        self.assertNotIn("environment: discord-release", candidate)
        self.assertNotIn("secrets.DISCORD_APPLICATION_ID", candidate)
        self.assertIn("ATRINIK_DISCORD_APPLICATION_ID_FILE", client)
        self.assertIn("/workspace/build/discord-config/discord-application-id", client)
        self.assertIn('PATTERN "discord-application-id" EXCLUDE', cmake)
        self.assertIn("18446744073709551615", cmake)
        self.assertIn("if: inputs.rehearsal != true", client)
        self.assertIn(
            'discord_config_file=${ATRINIK_DISCORD_APPLICATION_ID_FILE:-}',
            package_script,
        )
        self.assertIn(
            '"-DATRINIK_DISCORD_APPLICATION_ID_FILE=${discord_config_file}"',
            package_script,
        )

    def test_candidate_windows_jobs_execute_the_authenticated_producer_environment(self) -> None:
        from tools.release.windows_producer import select_producer
        workflow = self.text("build-release-candidate.yml")
        # Current recipe authentication follows the exact committed source,
        # while the historical cases remain fixed to their reviewed commits.
        current_revision = subprocess.run(
            ["git", "-C", str(ROOT), "rev-parse", "--verify", "HEAD^{commit}"],
            check=True, capture_output=True, text=True,
        ).stdout.strip()
        for revision in (current_revision,
                         "fd4943252ac872fce2995c286b10a0c6d249aba3",
                         "34bbad5c3f4d9b303c17aec5e2c75b3550ec8983",
                         "994e6fdc20da962be9c11055bda28ef5561a1dea",
                         "24bee6c8a830aa7372a30be6b842210b07639f73",
                         "c5a8f9fa2bdcfbae9311093fb69907c8d64b35d4",
                         "2349e0e14276fee251250cd451da6da0e68a3148"):
            with tempfile.TemporaryDirectory() as temporary:
                workspace = Path(temporary) / "source"
                subprocess.run(["git", "clone", "--quiet", "--shared", "--no-checkout", str(ROOT), str(workspace)], check=True)
                subprocess.run(["git", "-C", str(workspace), "checkout", "--quiet", "--detach", revision], check=True)
                expected = select_producer(workspace, revision)
                self.assertEqual(expected["windows_mode"], "llvm" if revision == current_revision else "mxe")
                self.assertEqual(subprocess.run(
                    ["git", "-C", str(workspace), "status", "--porcelain"],
                    check=True, capture_output=True, text=True,
                ).stdout, "")
                trusted = workspace / "build/windows-automation/tools/release"
                trusted.mkdir(parents=True)
                shutil.copyfile(ROOT / "tools/release/windows_producer.py", trusted / "windows_producer.py")
                binary = workspace / "fixture-bin"
                binary.mkdir()
                docker = binary / "docker"
                docker.write_text("#!/usr/bin/env python3\nimport json,pathlib,sys\npathlib.Path('docker-arguments.json').write_text(json.dumps(sys.argv[1:]))\n")
                docker.chmod(0o755)
                for job, end in (("client-windows", "server-windows"), ("server-windows", "server-image")):
                    with self.subTest(revision=revision, job=job):
                        section = workflow.split("  " + job + ":\n", 1)[1].split("  " + end + ":\n", 1)[0]
                        self.assertIn("WINDOWS_BUILD_IMAGE: ${{ needs.metadata.outputs.windows_image }}", section)
                        self.assertIn("WINDOWS_BUILD_CACHE_EPOCH: ${{ needs.metadata.outputs.windows_cache_epoch }}", section)
                        self.assertIn('docker pull "${WINDOWS_BUILD_IMAGE}"', section)
                        step = section.split("      - name: Build portable package from monorepo siblings", 1)[1].split("      - uses:", 1)[0]
                        script = textwrap.dedent(step.split("        run: |\n", 1)[1])
                        environment = dict(os.environ, PATH=str(binary) + ":" + os.environ["PATH"],
                                           GITHUB_WORKSPACE=str(workspace), RUNNER_TEMP=str(workspace),
                                           RELEASE_REVISION=revision, RELEASE_VERSION="0.0.0", DISCORD_CONFIG_FILE="",
                                           WINDOWS_BUILD_IMAGE=expected["windows_image"])
                        result = subprocess.run(["bash", "-euo", "pipefail", "-c", script], cwd=workspace,
                                                env=environment, capture_output=True, text=True)
                        self.assertEqual(result.returncode, 0, result.stderr)
                        arguments = json.loads((workspace / "docker-arguments.json").read_text())
                        selected = dict(argument.split("=", 1) for index, argument in enumerate(arguments)
                                        if index and arguments[index - 1] == "--env")
                        for name, value in expected["environment"].items():
                            self.assertEqual(selected[name], value)
                        if revision == current_revision:
                            self.assertEqual(selected["ATRINIK_WINDOWS_HOST_PYTHON"], "/usr/bin/python3")
                            self.assertEqual(arguments.count("ATRINIK_WINDOWS_HOST_PYTHON=/usr/bin/python3"), 1)
                        else:
                            self.assertNotIn("ATRINIK_WINDOWS_HOST_PYTHON", selected)
                        forbidden_prefix = "ATRINIK_WINDOWS_" if expected["windows_mode"] == "mxe" else "MXE_"
                        self.assertFalse(any(name.startswith(forbidden_prefix) for name in selected))
                        self.assertIn(expected["windows_image"], arguments)
                        self.assertNotIn("classic-check", expected["windows_image"])
                        self.assertEqual(arguments[arguments.index("--network") + 1], "none")
                # Selector failure must stop the actual workflow before Docker.
                # Commits can return while detached auto-maintenance still writes the clone.
                subprocess.run(["git", "-C", str(workspace), "-c", "commit.gpgsign=false",
                                "-c", "maintenance.auto=false", "-c", "gc.auto=0",
                                "-c", "user.name=Windows producer fixture",
                                "-c", "user.email=fixture@example.invalid",
                                "commit", "--quiet", "--allow-empty", "-m", "other head"], check=True)
                (workspace / "docker-arguments.json").unlink()
                rejected = subprocess.run(["bash", "-euo", "pipefail", "-c", script], cwd=workspace,
                                          env=environment, capture_output=True, text=True)
                self.assertNotEqual(rejected.returncode, 0)
                self.assertFalse((workspace / "docker-arguments.json").exists())

    def test_release_producer_validation_checkouts_require_history(self) -> None:
        candidate = self.text("build-release-candidate.yml")
        metadata_job = candidate[
            candidate.index("  metadata:") : candidate.index("  sources:")
        ]
        appimage = candidate[candidate.index("  client-appimage:"):candidate.index("  client-windows:")]
        finalizer = candidate[candidate.index("  candidate:"):]
        verifier = candidate[candidate.index("  appimage-prebuilt:"):candidate.index("  candidate:")]
        self.assertEqual(candidate.count("fetch-depth: 0"), 3)
        # The token-holding image verifier never checks out candidate source.
        self.assertNotIn("candidate-source", verifier)
        self.assertNotIn("needs.metadata.outputs.commit", verifier)
        self.assertEqual(verifier.count("actions/checkout@"), 1)
        self.assertIn("ref: ${{ github.sha }}", verifier)
        self.assertIn("source_packaging_lock: ${{ steps.metadata.outputs.source_packaging_lock }}", metadata_job)
        self.assertIn('--source-packaging-lock-output "${source_packaging_lock}"', metadata_job)
        # The lock crosses jobs as one environment string, which the kernel
        # caps at 128 KiB; the raw base64 lock exceeded it.
        self.assertIn('gzip -9n < "${source_packaging_lock}" | base64 -w0', metadata_job)
        self.assertIn('base64 -d | gzip -dc > "${source_lock_path}"', verifier)
        self.assertEqual(metadata_job.count("fetch-depth: 0"), 1)
        self.assertEqual(appimage.count("fetch-depth: 0"), 1)
        self.assertIn("path: candidate-source\n          persist-credentials: false\n          fetch-depth: 0", appimage)
        self.assertEqual(finalizer.count("fetch-depth: 0"), 1)

    def test_core_uploads_exercised_python_release_tool_coverage(self) -> None:
        workflow = self.text("check.yml")
        core = workflow[workflow.index("  core:") : workflow.index("  windows-test-build:")]
        self.assertIn("python3 -m pip install coverage==7.15.3", core)
        self.assertIn("python3 -m coverage run --branch --source=tools", core)
        self.assertIn("python3 -m coverage run --append --branch --source=tools", core)
        self.assertIn("python3 -m coverage xml --omit='tools/tests/*'", core)
        tools_upload = core[
            core.index("- name: Upload release-tool coverage") : core.index(
                "- name: Upload libatrinik coverage"
            )
        ]
        libatrinik_upload = core[core.index("- name: Upload libatrinik coverage") :]
        self.assertIn("files: tools/coverage.xml", tools_upload)
        self.assertIn("flags: release-tools", tools_upload)
        self.assertNotIn("libatrinik/coverage.lcov", tools_upload)
        self.assertIn("files: libatrinik/coverage.lcov", libatrinik_upload)
        self.assertIn("flags: libatrinik", libatrinik_upload)
        self.assertNotIn("tools/coverage.xml", libatrinik_upload)

    def test_native_worldmaker_build_uses_the_server_compiler_cache(self) -> None:
        script = (ROOT / "server" / "tools" / "build-windows-package.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("command -v ccache", script)
        self.assertIn("-DCMAKE_C_COMPILER_LAUNCHER=", script)
        self.assertIn(
            'cmake -E copy runtime/content/manifest.json "${package_root}/manifest.json"',
            script,
        )
        self.assertIn(
            'cmake -E copy_directory runtime/content/attribution "${package_root}/attribution"',
            script,
        )
        self.assertIn(
            '"${package_root}/compatibility.json"',
            script,
        )

    def test_native_windows_security_tests_are_cross_built_and_run_on_windows(self) -> None:
        workflow = self.text("check.yml")
        build = workflow[
            workflow.index("  windows-test-build:") : workflow.index("  windows-test:")
        ]
        server_build = build[build.index("      - name: Cross-build Windows server") :]
        run_start = workflow.index("  windows-test:")
        run = workflow[run_start : workflow.index("  server:", run_start)]
        aggregate = workflow[workflow.index("  classic-validation:") :]

        self.assertIn("if: needs.changes.outputs.windows == 'true'", build)
        self.assertNotIn(WINDOWS_FOCUSED_IMAGE, build)
        self.assertEqual(build.count(WINDOWS_GENERAL_IMAGE), 4)
        self.assertNotIn("windows-build:1.16.0", build)
        self.assertNotIn("ghcr.io/atrinik/windows-build:1.0.5", build)
        self.assertEqual(build.count("--network none"), 4)
        self.assertIn("persist-credentials: false", build)
        self.assertIn("ref: ${{ env.COVERAGE_SHA }}", build)
        self.assertIn('test "$(git rev-parse HEAD)" = "${COVERAGE_SHA}"', build)
        self.assertIn('test -z "$(git status --short)"', build)
        self.assertIn("Verify and stage deterministic package inputs offline", build)
        self.assertIn("bundle-verify", build)
        self.assertIn("server/tools/dependencies.py source", build)
        self.assertIn("--source-lock server/cmake/immutable_sources.lock.json", build)
        self.assertGreaterEqual(build.count("--offline"), 3)
        self.assertNotIn("curl --fail --location --proto '=https'", build)
        self.assertIn("--env CCACHE_DIR=/tmp/atrinik-libatrinik-ccache", build)
        self.assertIn("-S server", build)
        self.assertIn("-B server/build/windows-pr-server", build)
        self.assertIn("-DENABLE_PYTHON_PLUGIN=OFF", build)
        self.assertIn("--target atrinik-server", build)
        self.assertIn("--network none", server_build)
        self.assertIn("--env GH_TOKEN=", server_build)
        self.assertIn("--env GITHUB_TOKEN=", server_build)
        self.assertNotIn("-DPATCH_EXECUTABLE=", server_build)
        self.assertIn(
            "-DFETCHCONTENT_SOURCE_DIR_LIBPCPNATPMP=/workspace/build/libpcpnatpmp-mingw-source",
            server_build,
        )
        self.assertLess(
            server_build.index("-DCMAKE_TOOLCHAIN_FILE="),
            server_build.index("cmake --build server/build/windows-pr-server"),
        )
        self.assertIn(
            "--env CCACHE_TEMPDIR=/tmp/atrinik-libatrinik-ccache-tmp", build
        )
        self.assertIn("--env CCACHE_MAXSIZE=250M", build)
        self.assertNotIn("--env CCACHE_DIR=/opt/mxe", build)
        baseline_start = build.index("      - name: Build the original pinned Windows font baseline")
        baseline_end = build.index("      - name: Cross-build and stage standalone tests", baseline_start)
        candidate_build = build[:baseline_start] + build[baseline_end:]
        self.assertNotIn("/opt/mxe", candidate_build)
        self.assertNotIn("x86_64-w64-mingw32.shared-cmake", candidate_build)
        self.assertEqual(build.count("--env ATRINIK_WINDOWS_TARGET=x86_64-w64-mingw32"), 3)
        self.assertEqual(build.count('-DCMAKE_TOOLCHAIN_FILE="${ATRINIK_WINDOWS_TOOLCHAIN_FILE}"'), 4)
        self.assertEqual(build.count("-DCMAKE_C_COMPILER_LAUNCHER=ccache"), 4)
        self.assertIn("--readobj llvm-readobj", build)
        self.assertIn('--runtime-dir "${ATRINIK_WINDOWS_RUNTIME_DIR}"', build)
        self.assertIn("-DBUILD_TESTING=ON", build)
        self.assertIn("python3 client/tools/dependencies.py sync --root client", build)
        self.assertIn("python3 server/tools/dependencies.py sync --root server", build)
        self.assertIn("bash tools/build-windows-package.sh", build)
        self.assertIn("ATRINIK_DISCORD_APPLICATION_ID_FILE", build)
        self.assertIn("/data/discord-application-id", build)
        self.assertIn("not in archive.read(executable)", build)
        self.assertIn(
            "--target libatrinik-console libatrinik-path libatrinik-rendezvous "
            "libatrinik-signals \\",
            build,
        )
        self.assertIn("libatrinik-metaserver-publisher \\", build)
        self.assertIn(
            "libatrinik-metaserver-url libatrinik-socket-address "
            "libatrinik-socket-quic \\",
            build,
        )
        self.assertIn("libatrinik-stun \\", build)
        staged_tests = build.split("stage=libatrinik/build/windows-test-bundle", 1)[1]
        staged_tests = staged_tests.split("cmake -E copy_directory", 1)[0]
        self.assertIn("python3 tools/ci/stage_windows_runtime.py", staged_tests)
        self.assertIn(
            "libatrinik/build/windows-tests/libatrinik-console.exe", staged_tests
        )
        self.assertIn(
            "libatrinik/build/windows-tests/libatrinik-socket-address.exe", build
        )
        self.assertIn(
            "libatrinik/build/windows-tests/libatrinik-socket-quic.exe", build
        )
        self.assertIn(
            "libatrinik/build/windows-tests/libatrinik-stun.exe", build
        )
        self.assertIn(
            "libatrinik/build/windows-tests/libatrinik-signals.exe", build
        )
        self.assertIn("client-rich-presence-tests.exe", build)
        self.assertIn("-B client/build/windows-tests", build)
        self.assertIn("cmake --build client/build/windows-tests \\", build)
        self.assertIn("client/build/windows-tests/client-rich-presence-tests.exe", build)
        self.assertNotIn("client/build/windows-release/client-rich-presence-tests.exe", build)
        self.assertIn("python3 tools/ci/stage_windows_runtime.py", build)
        self.assertRegex(build, r"actions/upload-artifact@[0-9a-f]{40}\b")
        self.assertIn("Build portable Windows server package", build)
        self.assertIn("bash tools/build-windows-package.sh build/windows-pr-package", build)
        self.assertIn(
            "--env ATRINIK_DEPENDENCY_DOWNLOADS=/workspace/build/dependency-inputs/downloads",
            build,
        )
        self.assertIn(
            "--env ATRINIK_DEPENDENCY_CACHE_DIR=/workspace/build/dependency-source-cache",
            build,
        )
        self.assertIn("smoke_windows_server_package.ps1", build)
        self.assertIn("server/build/windows-pr-package/*.zip", build)
        self.assertEqual(build.count('--env ATRINIK_BENCHMARK_REVISION="${COVERAGE_SHA}"'), 2)
        self.assertEqual(build.count("--env ATRINIK_BENCHMARK_DIRTY=false"), 2)
        self.assertIn("tools/release/compose_windows_review_bundle.py", build)
        self.assertIn("--revision \"${COVERAGE_SHA}\"", build)
        self.assertIn("windows-one-click-${COVERAGE_SHA:0:7}.zip", build)

        self.assertIn("runs-on: windows-2025", run)
        self.assertRegex(run, r"actions/checkout@[0-9a-f]{40}\b")
        self.assertIn("ref: ${{ env.COVERAGE_SHA }}", run)
        self.assertIn("Verify the exact Windows checkout and GPU fixture bytes", run)
        self.assertIn(
            "client/tools/verify_gpu_fixture_bytes.py --source-root client", run
        )
        self.assertIn(
            "Verify staged client package GPU fixture bytes before launch", run
        )
        self.assertIn("--package-root $packageRoots[0].FullName", run)
        self.assertLess(
            run.index("client/tools/verify_gpu_fixture_bytes.py --source-root client"),
            run.index("actions/download-artifact"),
        )
        self.assertLess(
            run.index("Verify staged client package GPU fixture bytes before launch"),
            run.index('"smoke_windows_review_bundle.ps1"'),
        )
        self.assertNotIn('"atrinik-classic-issue-477-windows-one-click-*.zip"', run)
        self.assertRegex(run, r"actions/download-artifact@[0-9a-f]{40}\b")
        self.assertRegex(
            run,
            r'& \(Join-Path \$bundle "libatrinik-console\.exe"\)\s+'
            r'if \(\$LASTEXITCODE -ne 0\) \{\s+'
            r'throw "libatrinik-console\.exe failed with exit code '
            r'\$\{LASTEXITCODE\}"\s+\}',
        )
        self.assertIn('"libatrinik-path.exe"', run)
        self.assertIn("New-Item -ItemType Junction", run)
        self.assertIn('"libatrinik-path.exe") $junction', run)
        self.assertIn('"libatrinik-rendezvous.exe"', run)
        self.assertIn('"libatrinik-signals.exe"', run)
        self.assertIn('"libatrinik-signals-test-traceback-*.txt"', run)
        self.assertIn('"Expected exactly one traceback block"', run)
        self.assertIn("Start-Process", run)
        self.assertIn('"C0000005"', run)
        self.assertIn("--handled-exception", run)
        self.assertIn("--exception-guard", run)
        self.assertIn("$originalAppData", run)
        self.assertIn("Remove-Item Env:APPDATA -ErrorAction SilentlyContinue", run)
        self.assertIn("Remove-Item Env:APPDATA", run)
        self.assertIn('"Exception code: 0xc0000005"', run)
        self.assertIn('"Access type: write (1)"', run)
        self.assertIn('"Exception module base:"', run)
        self.assertIn('"Exception module name:"', run)
        self.assertIn("libatrinik-signals\\.exe", run)
        self.assertIn("$orderedFields", run)
        self.assertIn('"libatrinik-metaserver-publisher.exe"', run)
        self.assertIn('"libatrinik-metaserver-url.exe"', run)
        self.assertIn('"libatrinik-socket-address.exe"', run)
        self.assertIn('"libatrinik-socket-quic.exe"', run)
        self.assertIn('"libatrinik-stun.exe"', run)
        self.assertIn('"client-rich-presence-tests.exe"', run)
        self.assertIn('"atrinik-classic-issue-521-windows-one-click-*.zip"', run)
        self.assertIn('"smoke_windows_review_bundle.ps1"', run)
        self.assertIn("-Revision $env:COVERAGE_SHA", run)
        review_smoke = (
            ROOT / "tools" / "ci" / "smoke_windows_review_bundle.ps1"
        ).read_text(encoding="utf-8")
        client_main = (ROOT / "client" / "src" / "client" / "main.c").read_text(
            encoding="utf-8"
        )
        self.assertIn("clioption_connect_value_clear", client_main)
        self.assertIn("clioptions_option_connect_password_file", client_main)
        self.assertIn("path_read_secret", client_main)
        self.assertIn(
            "Connect password file must be readable only by the owner",
            client_main,
        )
        self.assertNotIn(
            "Connect password file %s is readable or writable by group/other",
            client_main,
        )
        self.assertIn("clioptions_enable_sensitive(cli)", client_main)
        self.assertIn("BUNDLE-MANIFEST.json", review_smoke)
        self.assertIn("Language.Parser]::ParseFile", review_smoke)
        self.assertIn("Get-FileHash -Algorithm SHA256", review_smoke)
        self.assertIn("Get-NetUDPEndpoint -LocalPort $serverPort", review_smoke)
        self.assertIn("$launcherStartInfo.RedirectStandardOutput = $true", review_smoke)
        self.assertIn("$launcherStartInfo.RedirectStandardError = $true", review_smoke)
        self.assertIn('Environment["ATRINIK_REVIEW_NO_PAUSE"] = "1"', review_smoke)
        self.assertIn("Launcher stdout", review_smoke)
        self.assertIn("Get-LauncherLogTail", review_smoke)
        self.assertIn("-Tail 40", review_smoke)
        self.assertIn("[redacted-url]", review_smoke)
        self.assertIn("Server log tail", review_smoke)
        self.assertIn("Client log tail", review_smoke)
        self.assertIn("Launcher failure log tail", review_smoke)
        self.assertIn("$_.OwningProcess -eq $process.Id", review_smoke)
        self.assertIn('"atrinik-server.exe"', review_smoke)
        self.assertIn("$launcherStartInfo.FileName = $env:ComSpec", review_smoke)
        self.assertIn('$launcherStartInfo.ArgumentList.Add("/d")', review_smoke)
        self.assertIn('$launcherStartInfo.ArgumentList.Add("/c")', review_smoke)
        self.assertIn('$launcherStartInfo.ArgumentList.Add("call")', review_smoke)
        self.assertIn("$launcherStartInfo.ArgumentList.Add($launchers[0].FullName)", review_smoke)
        self.assertNotIn("& $launcherPath", review_smoke)
        self.assertIn('"atrinik.exe"', review_smoke)
        self.assertIn("Get-NetUDPEndpoint -LocalPort 1731", review_smoke)
        self.assertIn("CloseMainWindow", review_smoke)
        self.assertIn("WaitForExit(30000)", review_smoke)
        self.assertIn("$launcherClientExitCode", review_smoke)
        self.assertIn("$launcherServerExitCode", review_smoke)
        self.assertIn("launcher and batch exit codes below are authoritative", review_smoke)
        self.assertIn("Server ready\\. Waiting for connections", review_smoke)
        self.assertIn("Connection .*: player .* logged in", review_smoke)
        self.assertIn("Connection established to selected server", review_smoke)
        self.assertIn("Gameplay ready", review_smoke)
        self.assertIn("HTTP request origin=", review_smoke)
        self.assertIn("endpoint=(?:(?:http|https)-loopback)$", review_smoke)
        self.assertIn("unexpectedly targeted a remote endpoint", review_smoke)
        self.assertNotIn("Stop-Process -Id $launcher", review_smoke)
        self.assertIn(
            "One-click launcher did not prove loopback login and gameplay readiness",
            review_smoke,
        )
        review_shutdown_loop = review_smoke[
            review_smoke.index("$shutdownDeadline =") : review_smoke.index(
                'if ($process.ExitCode -ne 0)',
                review_smoke.index("$shutdownDeadline ="),
            )
        ]
        self.assertIn("AddSeconds(30)", review_shutdown_loop)
        self.assertIn("while (-not $process.HasExited", review_shutdown_loop)
        self.assertIn('$process.StandardInput.WriteLine("shutdown")', review_shutdown_loop)
        self.assertIn("$process.WaitForExit(1000)", review_shutdown_loop)
        self.assertIn("$shutdownTimedOut", review_shutdown_loop)
        self.assertIn("$process.Kill($true)", review_shutdown_loop)
        self.assertLess(
            review_smoke.index("$remainderTask.Result"),
            review_smoke.index(
                '"Flat review-bundle server did not shut down after $shutdownAttempts "'
            ),
        )
        self.assertIn('"atrinik-classic-server-*-windows-x86_64.zip"', run)
        self.assertIn('"smoke_windows_server_package.ps1"', run)
        smoke = (ROOT / "tools" / "ci" / "smoke_windows_server_package.ps1").read_text(
            encoding="utf-8"
        )
        self.assertIn('"maps/regions.reg"', smoke)
        self.assertIn('$ErrorActionPreference = "Stop"', smoke)
        self.assertIn('$startInfo.RedirectStandardError = $true', smoke)
        self.assertIn('        "call",', smoke)
        self.assertNotIn('        "2>&1"', smoke)
        self.assertIn('$errorTask = $process.StandardError.ReadToEndAsync()', smoke)
        self.assertIn('Get-CapturedOutput', smoke)
        self.assertIn('Captured output:', smoke)
        self.assertIn('Captured output available before the deadline:', smoke)
        self.assertIn('Get-ProcessTreeEvidence', smoke)
        self.assertIn('Get-PackagedServerProcesses', smoke)
        self.assertIn('Get-PortEvidence', smoke)
        self.assertIn('Remaining UDP endpoints:', smoke)
        self.assertLess(
            smoke.index('$errorTask = $process.StandardError.ReadToEndAsync()'),
            smoke.index('$deadline ='),
        )
        self.assertLess(
            smoke.index('$remainderTask = $process.StandardOutput.ReadToEndAsync()'),
            smoke.index('$listenerEndpoints ='),
        )
        self.assertIn("$listenerEndpoints = @(Get-PortEvidence -Port $serverPort)", smoke)
        self.assertIn('$state = Join-Path $smokeRoot "server-data"', smoke)
        self.assertIn(
            'Copy-Item -LiteralPath (Join-Path $serverRoot "install_data") '
            '-Destination $state -Recurse',
            smoke,
        )
        self.assertIn(
            'New-Item -ItemType Directory -Force -Path (Join-Path $state "tmp")',
            smoke,
        )
        self.assertIn('"--datapath=$state"', smoke)
        self.assertIn('"--server_public=false"', smoke)
        self.assertLess(smoke.index('$state = Join-Path'), smoke.index('$startInfo ='))
        process_start = smoke.index('$process = [System.Diagnostics.Process]::new()')
        self.assertLess(smoke.index('Copy-Item -LiteralPath'), process_start)
        self.assertLess(smoke.index('"--datapath=$state"'), process_start)
        self.assertLess(smoke.index('"--server_public=false"'), process_start)
        shutdown_loop = smoke[
            smoke.index("$shutdownDeadline =") : smoke.index(
                'if ($process.ExitCode -ne 0)', smoke.index("$shutdownDeadline =")
            )
        ]
        self.assertIn("AddSeconds(30)", shutdown_loop)
        self.assertIn("while (-not $process.HasExited", shutdown_loop)
        self.assertIn('$process.StandardInput.WriteLine("shutdown")', shutdown_loop)
        self.assertIn("$process.StandardInput.Flush()", shutdown_loop)
        self.assertIn("$process.WaitForExit(1000)", shutdown_loop)
        self.assertIn("$shutdownAttempts", shutdown_loop)
        self.assertIn("$shutdownTimedOut", shutdown_loop)
        self.assertIn("$process.Kill($true)", shutdown_loop)
        self.assertLess(
            smoke.index("$process.StandardOutput.ReadToEndAsync()"),
            smoke.index("$shutdownDeadline ="),
        )
        self.assertLess(
            smoke.index("$remainderTask.Result"),
            smoke.index('"Packaged server did not shut down after $shutdownAttempts "'),
        )
        self.assertIn('"--port_mapping=off"', smoke)
        self.assertIn('"--stun_server=off"', smoke)
        self.assertIn('[System.Net.Sockets.UdpClient]::new(0)', smoke)
        self.assertIn('"--port_quic=$serverPort"', smoke)
        self.assertIn('"--network_stack=ipv4=127.0.0.1"', smoke)
        self.assertIn('[void]$startInfo.Environment.Remove($name)', smoke)
        self.assertIn('$startInfo.Environment["NO_PROXY"]', smoke)
        self.assertIn(
            '"--metaserver_publish_origin=http://127.0.0.1:9"', smoke
        )
        self.assertIn(
            '"--metaserver_rendezvous_origin=http://127.0.0.1:9/v1/classic"',
            smoke,
        )
        self.assertIn("Get-NetUDPEndpoint -ErrorAction Stop", smoke)
        self.assertIn("Where-Object { $_.LocalPort -eq $Port }", smoke)
        self.assertIn('$listenerEndpoints[0].LocalAddress -ne "127.0.0.1"', smoke)
        self.assertIn('if ($output -match "Discovered a direct")', smoke)
        self.assertIn("$bodySucceeded -and $cleanupFailures.Count -ne 0", smoke)
        self.assertIn("Packaged server cleanup left", smoke)
        self.assertIn("Process tree before containment", smoke)
        self.assertIn("$stdinOpen = $false", smoke)
        self.assertLess(smoke.index("$cleanupDeadline ="), smoke.index("$bodySucceeded = $true"))
        self.assertIn('$process.StandardInput.WriteLine("shutdown")', smoke)
        self.assertLess(
            smoke.index('"Server ready\\. Waiting for connections"'),
            smoke.index('$process.StandardInput.WriteLine("shutdown")'),
        )
        self.assertIn("AddSeconds(60)", smoke)
        self.assertNotIn("WaitForExit(30000)", smoke)
        self.assertIn("$remainderTask.Wait(10000)", smoke)
        self.assertIn("WaitForExit(10000)", smoke)
        self.assertIn("$process.Kill($true)", smoke)
        self.assertIn("$process.Dispose()", smoke)
        self.assertIn('"Server ready\\. Waiting for connections"', smoke)
        self.assertIn('"fixtures/metaserver-classic-publisher-v3.json"', run)

        self.assertIn("- windows-test", aggregate)
        self.assertIn("--windows-required", aggregate)
        self.assertIn("--windows-result", aggregate)

    def test_check_stages_one_verified_bundle_for_offline_consumers(self) -> None:
        workflow = self.text("check.yml")
        staging = workflow[
            workflow.index("  dependency-inputs:") : workflow.index("  core:")
        ]
        self.assertIn("name: Verified dependency inputs", staging)
        self.assertIn("bundle-key", staging)
        self.assertIn("bundle-stage", staging)
        self.assertNotIn("recover_attested_dependency_bundle.sh", staging)
        self.assertNotIn("docker login ghcr.io", staging)
        self.assertNotIn("--trusted-bundle", staging)
        for material in (
            "client/dependencies.lock.json",
            "server/dependencies.lock.json",
            "server/cmake/immutable_sources.lock.json",
        ):
            self.assertEqual(staging.count(material), 2)
        self.assertIn("actions/cache/restore@", staging)
        self.assertIn("actions/cache/save@", staging)
        self.assertIn("classic-dependency-archives-v1-", staging)
        self.assertIn("steps.dependency-key.outputs.digest", staging)
        self.assertIn("github.run_id", staging)
        self.assertIn("github.run_attempt", staging)
        self.assertIn("steps.dependency-stage.outputs.cache_changed == 'true'", staging)
        self.assertIn("restore-keys:", staging)
        self.assertIn("name: classic-dependency-inputs", staging)
        self.assertIn("retention-days: 1", staging)
        self.assertNotIn("contents: write", staging)

        core = workflow[
            workflow.index("  core:") : workflow.index("  windows-test-build:")
        ]
        self.assertIn("needs: dependency-inputs", core)
        self.assertIn("--network none", core)

        consumers = {
            "windows": workflow[
                workflow.index("  windows-test-build:") : workflow.index(
                    "  windows-test:"
                )
            ],
            "server": workflow[
                workflow.index("  server:\n    name: Server validation") : workflow.index(
                    "  client:\n    name: Client validation"
                )
            ],
            "client": workflow[
                workflow.index("  client:\n    name: Client validation") : workflow.index(
                    "  gpu-coverage:\n    name: Trusted GPU renderer coverage"
                )
            ],
            "integrated": workflow[
                workflow.index("  integrated:\n    name: Integrated client/server graph") : workflow.index(
                    "  classic-validation:"
                )
            ],
        }
        for name, job in consumers.items():
            with self.subTest(name=name):
                self.assertIn("dependency-inputs", job)
                self.assertIn("name: classic-dependency-inputs", job)
                self.assertIn("path: build/dependency-inputs", job)
                self.assertIn("--network none", job)
                self.assertNotRegex(job, r"\b(curl|wget)\b")

        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("bundle-verify", runner)
        self.assertEqual(runner.count("--offline"), 8)
        benchmark = (ROOT / "tools/ci/server_benchmark.py").read_text()
        self.assertEqual(benchmark.count('"--offline"'), 2)
        self.assertIn('"bundle-verify"', benchmark)
        self.assertIn('build/dependency-source-cache', runner)
        self.assertIn('--downloads "${dependency_downloads}"', runner)
        self.assertIn('"${baseline_root}/client/dependencies.lock.json"', runner)
        self.assertIn("FETCHCONTENT_SOURCE_DIR_LIBPCPNATPMP", runner)
        aggregate = workflow[workflow.index("  classic-validation:") :]
        self.assertIn("- dependency-inputs", aggregate)
        self.assertIn("- gpu-shaders", aggregate)
        self.assertIn(
            "--gpu-shaders-result '${{ needs.gpu-shaders.result }}'", aggregate
        )
        self.assertIn("--dependency-inputs-result", aggregate)

    def test_daily_report_stages_verified_inputs_and_keeps_timing_informational(
        self,
    ) -> None:
        workflow = self.text("daily-client-performance.yml")
        benchmark = workflow[
            workflow.index("  benchmark:") : workflow.index("  project:")
        ]
        self.assertIn("ref: ${{ github.sha }}", benchmark)
        self.assertIn(
            'test "$(git rev-parse HEAD)" = "${GITHUB_SHA}"', benchmark
        )
        self.assertIn("bundle-key", benchmark)
        self.assertIn("bundle-stage", benchmark)
        self.assertNotIn("recover_attested_dependency_bundle.sh", benchmark)
        self.assertNotIn("docker login ghcr.io", benchmark)
        self.assertNotIn("--trusted-bundle", benchmark)
        self.assertIn("--output build/dependency-inputs", benchmark)
        self.assertIn("actions/cache/restore@", benchmark)
        self.assertIn("actions/cache/save@", benchmark)
        self.assertIn("steps.dependency-stage.outputs.cache_changed == 'true'", benchmark)
        self.assertIn("--network none", benchmark)
        self.assertIn("ATRINIK_MOVEMENT_EVENT_NAME: schedule", benchmark)
        self.assertIn("ATRINIK_MOVEMENT_MATRIX: full", benchmark)
        self.assertIn("tools/ci/run_linux_check.sh client-benchmark /workspace", benchmark)
        self.assertNotIn("continue-on-error: true", benchmark)
        self.assertIn("id: benchmark", benchmark)
        self.assertIn("CLIENT_RESULT: ${{ steps.benchmark.outcome }}", benchmark)
        self.assertIn('--client-result "${CLIENT_RESULT}"', benchmark)
        self.assertIn("path: build/ci-evidence", benchmark)
        self.assertIn(
            "daily-client-performance-${{ github.run_id }}-${{ github.run_attempt }}",
            benchmark,
        )
        self.assertIn("retention-days: 90", benchmark)
        self.assertIn("missing-movement-evidence.json", benchmark)
        self.assertIn("steps.evidence.outputs.present == 'true'", benchmark)
        self.assertNotIn("contents: write", benchmark)

        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        start = runner.index("elif [[ ${movement_action} == candidate-only ]]")
        candidate_only = runner[start : runner.index("else\n      python3", start)]
        self.assertIn('--comparison-note "${comparison_note}"', candidate_only)
        self.assertIn("movement_matrix_arguments+=(--full-matrix)", candidate_only)

        project = workflow[
            workflow.index("  project:") : workflow.index("  deploy:")
        ]
        self.assertIn("needs.benchmark.result == 'success'", project)
        self.assertIn("actions: read", project)
        self.assertIn("contents: read", project)
        self.assertNotIn("contents: write", project)
        self.assertNotIn("issues: write", project)
        self.assertNotIn("pages: write", project)
        self.assertIn("ref: ${{ github.sha }}", project)
        self.assertIn(
            'test "$(git rev-parse HEAD)" = "${GITHUB_SHA}"', project
        )
        self.assertIn("mkdir -p build", project)
        self.assertIn("bab40ecefefa5b6052d42eab6390c504b9482e81", workflow)
        self.assertIn("daily_performance_site.py fetch", project)
        self.assertIn("status=success&per_page=20", project)
        self.assertIn("successful-performance-runs.json", project)
        self.assertIn("performance-checkpoint/v1/manifest.json", project)
        self.assertIn(".source_sha build/performance-checkpoint/v1/manifest.json", project)
        predecessor = project[
            project.index("      - name: Load the exact predecessor checkpoint") :
            project.index("      - name: Build and validate the complete static deployment")
        ]
        self.assertIn("GH_TOKEN: ${{ github.token }}", predecessor)
        self.assertIn("--legacy-final-ref", project)
        self.assertIn("daily_performance_site.py build", project)
        self.assertIn("daily_performance_site.py validate", project)
        self.assertIn("publish: ${{ steps.evidence.outputs.publish }}", project)
        self.assertIn("daily_performance_site.py classify-evidence", project)
        self.assertLess(project.index("daily_performance_site.py classify-evidence"),
                        project.index("      - name: Load the exact predecessor checkpoint"))
        self.assertEqual(project.count("if: steps.evidence.outputs.publish == 'true'"), 4)
        self.assertRegex(project, r"actions/upload-pages-artifact@[0-9a-f]{40}\b")
        self.assertNotIn("benchmark-data:refs", workflow)
        self.assertNotIn("HEAD:benchmark-data", workflow)
        self.assertNotIn("contents: write", workflow)

        deploy = workflow[
            workflow.index("  deploy:") : workflow.index("  alerts:")
        ]
        self.assertIn("pages: write", deploy)
        self.assertIn("id-token: write", deploy)
        self.assertIn("if: needs.project.outputs.publish == 'true'", deploy)
        self.assertNotIn("issues: write", deploy)
        self.assertIn("environment:\n      name: github-pages", deploy)
        self.assertRegex(deploy, r"actions/deploy-pages@[0-9a-f]{40}\b")

        alerts = workflow[workflow.index("  alerts:") :]
        self.assertIn("needs: [project, deploy]", alerts)
        self.assertIn("if: needs.project.outputs.publish == 'true'", alerts)
        self.assertIn("issues: write", alerts)
        self.assertNotIn("pages: write", alerts)
        self.assertIn("reconcile_performance_alerts.py", alerts)
        self.assertIn("daily_performance_site.py validate-artifact", alerts)
        self.assertNotIn("pull_request:", workflow[: workflow.index("jobs:")])

    @unittest.skipUnless(shutil.which("jq"), "jq is required for workflow shell checks")
    def test_daily_predecessor_skips_successful_runs_without_a_deployment(self) -> None:
        workflow = self.text("daily-client-performance.yml")
        step = workflow.split("      - name: Load the exact predecessor checkpoint\n", 1)[1]
        script = textwrap.dedent(step.split("        run: |\n", 1)[1].split(
            "      - name: Build and validate the complete static deployment\n", 1)[0])
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / "build").mkdir()
            commands = directory / "bin"
            commands.mkdir()
            gh = commands / "gh"
            gh.write_text(f"#!{shutil.which('python3')}\n" + textwrap.dedent('''\
                import json, os, sys
                endpoint = sys.argv[-1]
                with open(os.environ["READ_LOG"], "a") as log:
                    log.write(endpoint + "\\n")
                if "/workflows/" in endpoint:
                    if "page=1" in endpoint:
                        runs = [{"id": number, "event": "schedule", "run_attempt": 1,
                                 "head_sha": "b" * 40} for number in range(22, 2, -1)]
                    else:
                        runs = [{"id": 2, "event": "schedule", "run_attempt": 1,
                                 "head_sha": "a" * 40}]
                    value = {"workflow_runs": runs}
                else:
                    success = "/runs/2/" in endpoint and os.environ["DEPLOY_RESULT"] == "success"
                    value = {"total_count": 1, "jobs": [{
                        "name": "Deploy the validated performance site", "status": "completed",
                        "conclusion": "success" if success else "skipped"}]}
                print(json.dumps(value))
                '''))
            gh.chmod(0o755)
            fetch = commands / "python3"
            fetch.write_text(f"#!{shutil.which('python3')}\n" + textwrap.dedent('''\
                import json
                from pathlib import Path
                path = Path("build/performance-checkpoint/v1")
                path.mkdir(parents=True, exist_ok=True)
                (path / "manifest.json").write_text(json.dumps({
                    "run_id": "2", "run_attempt": "1", "source_sha": "a" * 40}))
                '''))
            fetch.chmod(0o755)
            for outcome in ("success", "skipped"):
                with self.subTest(deployed=outcome):
                    log = directory / "reads.log"
                    log.unlink(missing_ok=True)
                    result = subprocess.run(
                        ["bash", "-euo", "pipefail", "-c", script], cwd=directory,
                        env=dict(os.environ, PATH=f"{commands}:{os.environ['PATH']}",
                                 CHECKPOINT_SOURCE="pages", GITHUB_REPOSITORY="atrinik/classic",
                                 PAGES_URL="https://atrinik.github.io/classic/",
                                 READ_LOG=str(log), DEPLOY_RESULT=outcome),
                        capture_output=True, text=True, check=False,
                    )
                    if outcome == "success":
                        self.assertEqual(result.returncode, 0, result.stderr)
                    else:
                        self.assertNotEqual(result.returncode, 0)
                    self.assertIn("per_page=20&page=2", log.read_text())
                    self.assertIn("/runs/3/jobs", log.read_text())
                    self.assertIn("/runs/2/jobs", log.read_text())

    def test_linux_checks_pin_image_and_isolate_compiler_caches(self) -> None:
        workflow = self.text("check.yml")
        match = re.search(
            r"CLASSIC_LINUX_IMAGE: (ghcr\.io/atrinik/classic-build:[^\s@]+@sha256:([0-9a-f]{64}))",
            workflow,
        )
        self.assertIsNotNone(match)
        image, digest = match.groups()
        self.assertIn(f"CLASSIC_LINUX_IMAGE_DIGEST: sha256:{digest}", workflow)
        cache_action = "actions/cache@"

        self.assertEqual(workflow.count(image), 1)
        self.assertEqual(workflow.count(f"sha256:{digest}"), 2)
        self.assertEqual(workflow.count(cache_action), 5)
        self.assertEqual(workflow.count("actions/cache/restore@"), 1)
        self.assertEqual(workflow.count("actions/cache/save@"), 1)
        self.assertEqual(workflow.count("tools/ci/linux_cache_key.py"), 4)
        self.assertEqual(workflow.count("tools/ci/run_linux_check.sh"), 8)
        self.assertEqual(workflow.count("--env CCACHE_DIR=/cache/ccache"), 4)
        self.assertEqual(workflow.count("chmod 1777"), 4)
        self.assertIn("tools/ci/measure_linux_image.sh", workflow)
        self.assertNotIn("classic-client-sdl-mixer-ubuntu", workflow)
        dependency_inputs = workflow[
            workflow.index("  dependency-inputs:") : workflow.index("  core:")
        ]
        # Two grants only: the trusted GPU coverage job, and the call to the
        # GPU qualification workflow, whose Linux rows pull the private
        # runtime image.
        self.assertEqual(workflow.count("packages: read"), 2)
        qualification_call = workflow[
            workflow.index("  gpu-qualification:") : workflow.index("  changes:")
        ]
        self.assertIn("packages: read", qualification_call)
        coverage = workflow[workflow.index("    name: Trusted GPU renderer coverage"):]
        self.assertIn("packages: read", coverage[: coverage.index("    steps:")])
        self.assertNotIn("packages: read", dependency_inputs)
        self.assertNotIn("docker/login-action", workflow)
        self.assertNotIn("packages: read", self.text("codeql.yml"))

        core = workflow[
            workflow.index("  core:") : workflow.index("  windows-test-build:")
        ]
        server = workflow[
            workflow.index("  server:\n    name: Server validation") : workflow.index(
                "  client:\n    name: Client validation"
            )
        ]
        client = workflow[
            workflow.index("  client:\n    name: Client validation") : workflow.index(
                "  gpu-coverage:\n    name: Trusted GPU renderer coverage"
            )
        ]
        gpu_coverage_job = workflow[
            workflow.index("  gpu-coverage:\n    name: Trusted GPU renderer coverage") : workflow.index(
                "  integrated:\n    name: Integrated client/server graph"
            )
        ]
        integrated = workflow[
            workflow.index("  integrated:\n    name: Integrated client/server graph") : workflow.index(
                "  classic-validation:\n    name: Classic validation"
            )
        ]
        gpu_shaders = workflow[
            workflow.index("  gpu-shaders:") : workflow.index("  gpu-qualification:")
        ]
        self.assertIn("tools/ci/prepare_gpu_shaders.sh", gpu_shaders)
        self.assertIn("client/shaders/toolchain.lock.json", gpu_shaders)
        self.assertIn("name: classic-gpu-shaders", gpu_shaders)
        self.assertNotIn("packages: read", client)
        self.assertNotIn("GH_TOKEN", client)
        self.assertNotIn("GHCR_TOKEN: ${{ github.token }}", client)
        self.assertIn("packages: read", gpu_coverage_job)
        self.assertIn("GHCR_TOKEN: ${{ github.token }}", gpu_coverage_job)
        self.assertIn(
            "needs: [changes, dependency-inputs, gpu-shaders, client]",
            gpu_coverage_job,
        )
        self.assertIn(
            "name: Pull pinned build and GPU coverage environments",
            gpu_coverage_job,
        )
        self.assertIn(
            "github.event.pull_request.head.repo.full_name == github.repository",
            gpu_coverage_job[: gpu_coverage_job.index("    steps:")],
        )
        self.assertIn("docker login ghcr.io", gpu_coverage_job)
        self.assertIn("docker logout ghcr.io", gpu_coverage_job)
        self.assertIn(
            "name: Probe public GPU coverage image access for fork pull requests",
            client,
        )
        self.assertIn("if docker pull \"${CLASSIC_GPU_COVERAGE_IMAGE}\"", client)
        self.assertIn(
            "steps.gpu-coverage-image-public.outputs.available == 'true'", client
        )
        self.assertIn("name: classic-gpu-shaders", client)
        self.assertIn("name: classic-gpu-shaders", gpu_coverage_job)
        self.assertIn("name: classic-gpu-shaders", integrated)
        self.assertNotIn(
            "Wait for complete client coverage processing", gpu_coverage_job
        )
        self.assertNotIn("api.codecov.io", gpu_coverage_job)
        self.assertIn("flags: client-unit", client)
        self.assertIn("flags: client-gpu", gpu_coverage_job)
        self.assertIn("fail_ci_if_error: false", gpu_coverage_job)
        self.assertLess(gpu_coverage_job.index("name: Build and exercise complete GPU coverage"),
                        gpu_coverage_job.index("name: Upload GPU-complete client coverage"))
        self.assertIn(
            "COVERAGE_SHA: ${{ github.event.pull_request.head.sha || github.sha }}",
            workflow,
        )
        self.assertIn("override_commit: ${{ env.COVERAGE_SHA }}", server)
        self.assertIn("override_commit: ${{ env.COVERAGE_SHA }}", client)
        self.assertIn("override_commit: ${{ env.COVERAGE_SHA }}", gpu_coverage_job)
        self.assertNotIn("\n          commit:", workflow)
        client_readme = (ROOT / "client" / "README.md").read_text(encoding="utf-8")
        self.assertEqual(client_readme.count("flag=client-gpu"), 1)
        self.assertNotIn("flag=client)]", client_readme)
        aggregate = workflow[workflow.index("  classic-validation:") :]
        self.assertIn("- gpu-coverage", aggregate)
        self.assertIn("--gpu-coverage-required", aggregate)
        self.assertIn(
            "--gpu-coverage-result '${{ needs.gpu-coverage.result }}'", aggregate
        )
        expected_materials = {
            "core": {
                ".github/workflows/check.yml",
                "tools/ci/run_linux_check.sh",
                "protocol/CMakeLists.txt",
                "libatrinik/CMakeLists.txt",
                "libatrinik/CMakePresets.json",
            },
            "server": {
                ".github/workflows/check.yml",
                "tools/ci/run_linux_check.sh",
                "server/CMakeLists.txt",
                "server/CMakePresets.json",
            },
            "client": {
                ".github/workflows/check.yml",
                "tools/ci/run_linux_check.sh",
                "tools/ci/run_gpu_coverage.sh",
                "client/CMakeLists.txt",
                "client/CMakePresets.json",
            },
            "integrated": {
                ".github/workflows/check.yml",
                "tools/ci/run_linux_check.sh",
                "CMakeLists.txt",
                "CMakePresets.json",
                "protocol/CMakeLists.txt",
                "libatrinik/CMakeLists.txt",
                "client/CMakeLists.txt",
                "server/CMakeLists.txt",
            },
        }
        jobs = (
            (core, "core", True),
            (server, "server", True),
            (client, "client", True),
            (integrated, "integrated", False),
        )
        for job, component, uploads_coverage in jobs:
            with self.subTest(component=component):
                if uploads_coverage:
                    self.assertIn("id-token: write", job)
                self.assertIn("persist-credentials: false", job)
                if component == "server":
                    # Each configuration owns a separate cache and key.
                    self.assertIn("--component 'server-${{ matrix.variant }}' ", job)
                    self.assertEqual(
                        job.count("classic-ccache/"),
                        job.count("classic-ccache/server-${{ matrix.variant }}"),
                    )
                else:
                    self.assertIn(f"--component {component} ", job)
                self.assertIn(f"classic-ccache/{component}", job)
                self.assertEqual(
                    job.count("--material tools/ci/run_linux_check.sh"), 1
                )
                for material in expected_materials[component]:
                    self.assertEqual(job.count(f"--material {material}"), 1)
                self.assertIn("restore-keys:", job)
                if component == "core":
                    # Host-only payload fixtures need SquashFS inspection.
                    # Native compilation still uses only the pinned image.
                    preparation, native = job.split("      - name: Install Python test coverage tooling", 1)
                    self.assertIn("squashfs-tools llvm libzstd1", preparation)
                    self.assertNotIn("apt-get", native)
                else:
                    self.assertNotIn("apt-get", job)
                self.assertNotIn("ubuntu@sha256:", job)

        runner = (ROOT / "tools" / "ci" / "run_linux_check.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("-DCMAKE_C_COMPILER_LAUNCHER=ccache", runner)
        self.assertIn("-DCMAKE_CXX_COMPILER_LAUNCHER=ccache", runner)
        self.assertIn("CCACHE_BASEDIR", runner)
        self.assertIn("CCACHE_NOHASHDIR=true", runner)
        self.assertIn("ccache --zero-stats", runner)
        self.assertIn("ccache --print-stats", runner)
        self.assertIn("ccache --show-config", runner)
        self.assertIn("ccache --show-stats", runner)

        gpu_coverage = (ROOT / "tools" / "ci" / "run_gpu_coverage.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("ATRINIK_GPU_CONFORMANCE_REQUIRED=1", gpu_coverage)
        self.assertIn("xvfb-run -a", gpu_coverage)
        self.assertIn("client-gpu-renderer-integration-tests", gpu_coverage)
        self.assertIn("gpu-ui-closure.xml", gpu_coverage)
        self.assertIn('expected_revision=$(git -C "${source_root}" rev-parse', gpu_coverage)
        self.assertIn('--env ATRINIK_BENCHMARK_REVISION="${expected_revision}"', gpu_coverage)
        self.assertIn("verify_gpu_coverage_record.py", gpu_coverage)
        self.assertIn("ATRINIK_GPU_CONFORMANCE_TEST_SUPPRESS_ROOT_GLYPH", gpu_coverage)
        self.assertIn("coverage_build=${client_root}/build/llvm-coverage", gpu_coverage)
        self.assertIn('--env LLVM_PROFILE_FILE="${compiled_home}/build/llvm-coverage/llvm-profiles/%m-%p.profraw"', gpu_coverage)
        self.assertIn("cmake --preset llvm-coverage", gpu_coverage)
        self.assertIn("ctest --preset llvm-coverage", gpu_coverage)
        self.assertNotIn("ATRINIK_LLVM_TOOLCHAIN", gpu_coverage)
        self.assertIn("lvp_icd.json", gpu_coverage)
        self.assertIn("--network none", gpu_coverage)
        self.assertIn("tools/ci/run_gpu_coverage.sh", client)
        self.assertIn("tools/ci/run_gpu_coverage.sh", gpu_coverage_job)
        broad_image = (
            "ghcr.io/atrinik/linux-build:1.18.0@sha256:"
            "613cf43ab07634db005a28462a009c4c28c90dccb1b5175e13e8072b6dfe8d72"
        )
        self.assertIn(f"CLASSIC_GPU_COVERAGE_IMAGE: {broad_image}", workflow)
        self.assertIn(
            f"CLASSIC_LINUX_RUNTIME_IMAGE: {broad_image}",
            self.text("gpu-qualification.yml"),
        )

        measurement = (ROOT / "tools" / "ci" / "measure_linux_image.sh").read_text(
            encoding="utf-8"
        )
        for field in (
            "runner_image_os",
            "runner_image_version",
            "runner_arch",
            "kernel",
            "cpu_count",
            "docker_client_version",
            "docker_server_version",
            "cold_pull_ms",
            "warm_pull_ms",
            "cold_start_ms",
            "warm_start_ms",
        ):
            with self.subTest(measurement_field=field):
                self.assertIn(f"printf '{field}\\t", measurement)


    def test_codecov_reporting_is_informational_without_weakening_native_coverage(
        self,
    ) -> None:
        config = (ROOT / "codecov.yml").read_text(encoding="utf-8")
        self.assertIn("    project:\n      default:\n        informational: true", config)
        self.assertIn("    patch:\n      default:\n        informational: true", config)

        workflow = self.text("check.yml")
        self.assertEqual(workflow.count("uses: codecov/codecov-action@"), 5)
        self.assertEqual(workflow.count("fail_ci_if_error: false"), 5)
        self.assertNotIn("fail_ci_if_error: true", workflow)
        self.assertNotIn("api.codecov.io", workflow)
        upload_steps = [
            re.split(r"(?m)^  [a-zA-Z0-9_-]+:", step, maxsplit=1)[0]
            for step in re.split(r"(?m)(?=^      - )", workflow)
            if "uses: codecov/codecov-action@" in step
        ]
        self.assertEqual(len(upload_steps), 5)
        for step in upload_steps:
            with self.subTest(upload_step=step.splitlines()[0]):
                self.assertIn("        continue-on-error: true", step)
                self.assertIn("        timeout-minutes: 2", step)
                self.assertIn("        fail_ci_if_error: false", step)

        gpu_coverage = workflow[
            workflow.index("  gpu-coverage:\n    name: Trusted GPU renderer coverage") :
            workflow.index("  integrated:\n    name: Integrated client/server graph")
        ]
        self.assertIn("tools/ci/run_gpu_coverage.sh", gpu_coverage)
        self.assertIn("files: client/coverage.lcov", gpu_coverage)
        self.assertIn("flags: client-gpu", gpu_coverage)
        native_coverage = gpu_coverage.split(
            "      - name: Upload GPU-complete client coverage", 1
        )[0]
        self.assertIn("name: Build and exercise complete GPU coverage", native_coverage)
        self.assertNotIn("continue-on-error: true", native_coverage)

        aggregate = workflow[workflow.index("  classic-validation:") :]
        self.assertIn("- gpu-coverage", aggregate)
        self.assertIn("--gpu-coverage-required", aggregate)
        self.assertIn(
            "--gpu-coverage-result '${{ needs.gpu-coverage.result }}'", aggregate
        )



if __name__ == "__main__":
    unittest.main()
