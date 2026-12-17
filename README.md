# Atrinik Classic

This is the maintained classic Atrinik game implementation in one monorepo. It
combines the complete, path-preserving histories of the former client, server,
editor, libatrinik, and protocol repositories so coordinated maintenance can
happen in one branch and pull request.

The next-generation MIT implementation remains in separate repositories.
Consolidating Atrinik Classic does not change that direction or this
repository's GPL-2.0-or-later distribution terms. Those terms are not a blanket
outbound reuse ban. Under the
[canonical provenance policy](https://github.com/atrinik/atrinik/blob/main/docs/PROVENANCE.md),
an MIT destination may inspect exact, independently separable material as
source reference, copy it, migrate or port it, translate or adapt it, or
relicense it only after the canonical audit proves each selected contribution
is the applicable named grantor's original work. Each contribution must be
solely authored by that grantor and fall within the row's temporal scope.
Distinct contributions may cite different rows only when each independently
satisfies one row. Rows cannot be combined to cover jointly authored
contributions, generated output, or inseparable mixed work. Later material needs
contemporaneous compatible permission. This does not change the source license
here or approve a GPL dependency or bundle.

## Layout

| Path | Ownership |
| --- | --- |
| `client/` | SDL3 C17 graphical client |
| `server/` | C17 game server and classic scripting runtime |
| `editor/` | Gridarta packaging utility |
| `libatrinik/` | Shared C17 libraries |
| `protocol/` | Classic command schema and bindings |

Authored maps and gameplay content remain in
[`atrinik/content`](https://github.com/atrinik/content). Classic builds select
the immutable `classic` runtime target derived from `main`; replacement
development consumes the corresponding `main` target. Sound and resources also
remain external so both implementations can consume compatible releases.

## Building

Clone this repository on its own; it needs no workspace wrapper. Use one
`git worktree` per change, so each has its own `build/`:

```sh
git clone https://github.com/atrinik/classic.git
cd classic
git worktree add ../classic-my-change -b feat/my-change
```

The supported Linux toolchain is the pinned `classic-build` image, so the host
needs only Docker and Python 3. Fetch the locked content, resources, sound, and
GPU shader inputs, then build and test with the root presets inside the image:

```sh
python3 client/tools/dependencies.py sync --root client
python3 server/tools/dependencies.py sync --root server
docker run --rm --user "$(id -u):$(id -g)" --env HOME=/tmp/home \
  --volume "$PWD:/workspace" --workdir /workspace \
  ghcr.io/atrinik/classic-build:1.18.0@sha256:86d3c4182dc786db8ace56d9d8dc57ff4f14c1c4f517b728547626f576280449 \
  bash -c '
    set -euo pipefail
    tools/ci/prepare_gpu_shaders.sh /workspace build/downloads build/gpu-shaders
    cmake --preset linux-debug -DATRINIK_GPU_SHADER_DIRECTORY=/workspace/build/gpu-shaders \
      -DCMAKE_TOOLCHAIN_FILE=/workspace/cmake/toolchains/llvm.cmake
    cmake --build --preset linux-debug
    ctest --preset linux-debug
  '
```

Server tests that create private state refuse group- or world-writable parent
directories; on hosts with a `002` umask, run `chmod g-w` on the checkout and
its parents first.

The root presets use the supported integrated CMake graph. That graph
configures `protocol/` and `libatrinik/` once, then links the client and server
to the same `Atrinik::Protocol` and `Atrinik::Core` targets.

### Running a local server and client

`tools/dev/run-local` builds the `linux-debug` preset as above, then starts a
server on a free UDP port on 127.0.0.1 and a client connected to it. The server
runs in the `classic-build` image; the client runs in the qualified
`linux-build` runtime image with your desktop session and GPU, shared by
`tools/ci/linux_platform.py`. State (server data and client configuration)
lives in `build/integrated-linux-debug/run-local/default/state` and is kept
between runs; logs are in `build/integrated-linux-debug/run-local/default/logs`.

The `linux-build` client image is private: run `docker login ghcr.io` first with
a token that can read atrinik packages. `--server-only` and `--offline` need
only the public `classic-build` image. On X11, set `XAUTHORITY` to your private
authority file (for example `XAUTHORITY=~/.Xauthority`) if the session leaves it
unset.

```sh
tools/dev/run-local --gpu nvidia          # needs the NVIDIA Container Toolkit
tools/dev/run-local --gpu mesa --render-device /dev/dri/renderD128
tools/dev/run-local --server-only         # connect any client yourself
tools/dev/run-local --no-build --exit-after 60 --gpu mesa --render-device ...
```

It has no account or scenario setup: create an account and character in the
client. Use `--state DIR` for another state directory (run-local sets it to
mode 0700; a state at `build/x` logs to `run-local/build-x/logs`), `--port
N` for a fixed port, and pass extra client arguments after `--`. Only one run
may use a state directory at a time. Delete the state directory to start from
fresh data. Stopping the client (or Ctrl-C) stops the server.

The `linux-release`, `linux-coverage`, and `linux-sanitizers` root presets use
the same graph. Shared warning, coverage, and sanitizer options are explicit
across both consumers. The Classic client uses direct module headers and no
precompiled header; `ATRINIK_SERVER_ENABLE_PRECOMPILED_HEADERS` controls only
the server core. Coverage and sanitizers are rejected together because they
would request incompatible instrumentation; the coverage preset disables the
server precompiled header to retain the conventional diagnostic path.
Consumer-specific behavior such as `ENABLE_PYTHON_PLUGIN` remains scoped to its
target. The component presets in `client/`, `server/`, and `libatrinik/` remain
the supported standalone, packaging, and installed-consumer paths.

Client, server, and integrated builds accept one optional immutable release
input, `-DATRINIK_PACKAGE_VERSION=MAJOR.MINOR.PATCH`. When it is omitted,
CMake uses a packaged `VERSION` file, then an exact `vMAJOR.MINOR.PATCH` tag,
then the deterministic developer version recorded by the shared CMake module.
The resolved value and client provenance fields are compiled into their
targets; configuration never writes a version header into authored source.

See [CONTRIBUTING.md](CONTRIBUTING.md), [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md),
and the nearest component `AGENTS.md` before editing.

## History

The import rewrote each source history below its destination path, so ordinary
path history remains useful:

```sh
git log --follow -- client/src/client/main.c
git log --follow -- server/src/server/main.c
```

Original-to-rewritten commit maps and verification instructions are in
[docs/history/README.md](docs/history/README.md). The former repositories remain
available as read-only release and closed-issue archives.

## Releases

After the documented post-merge rehearsal and activation step, one successful
`Classic validation` result on `main` drives the complete repository through
semantic-release. The first unified version is `v5.6.0`; later tags remain on
the unprefixed `v5.x.x` line and are derived from the squash-merge title.
Source archives, the protocol wheel, portable Windows packages, the Linux
AppImage, SPDX, checksums, locked runtime-input evidence, attestations, and
`ghcr.io/atrinik/classic-server` are built from the same commit. See
[docs/RELEASING.md](docs/RELEASING.md) for the artifact,
digest-pinned durable dependency bundle, offline rehearsal, recovery, and
rollback contracts.

The Linux client download is
`atrinik-classic-client-VERSION-linux-x86_64.AppImage`. On Ubuntu 24.04 or newer
x86_64 (glibc 2.39 or newer), verify its `SHA256SUMS`, then run:

```sh
chmod +x atrinik-classic-client-VERSION-linux-x86_64.AppImage
./atrinik-classic-client-VERSION-linux-x86_64.AppImage
```

SDL and the other application libraries are bundled; installing SDL through APT
is unnecessary. A supported hardware GPU, its installed drivers, Vulkan loader
and desktop/audio services remain host requirements. If FUSE mounting is
unavailable, use `--appimage-extract-and-run`. Downloading a newer file and
replacing the old one preserves `.atrinik/<major>.x/` user data. See
[Linux client installation](docs/RELEASING.md#installing-the-linux-client) for
the support boundary and qualification requirements.
