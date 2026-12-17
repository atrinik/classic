# Classic monorepo architecture

The repository is one physical Git checkout with five logical modules. Module
boundaries remain explicit because they encode runtime ownership, focused
tests, and reusable APIs.

```text
protocol ──> libatrinik ──> client
    │              └──────> server
    ├─────────────────────> client
    └─────────────────────> server

content@main (Classic target) + resources ──> server
sound ────────────────────> client
Gridarta checkout ────────> editor packaging
```

The arrows are dependency direction. Protocol identifiers originate only in
`protocol/`. Reusable C runtime mechanisms belong in `libatrinik/`; gameplay
and presentation policy remain in server and client respectively. Editor is a
packaging boundary for external Gridarta rather than a copy of its source.

Classic builds and runs on its own. Locked content, resources, and sound come
from `client/tools/dependencies.py sync` and `server/tools/dependencies.py
sync`; the root CMake presets build every module in the pinned `classic-build`
image; `tools/dev/run-local` runs a local server and client with separate state.
This repository must not vendor those external inputs. (The former
`atrinik/atrinik` workspace wrapper is retired.)

Root formatting, ignore, contribution, GitHub, dependency-update, validation,
and release metadata are authoritative for the whole monorepo. The root release
pipeline builds every module from one commit and one unprefixed version. Nested
component workflow/release copies were retired after the root rehearsal and
first unified releases proved equivalence; Git history preserves the migration
evidence. Module-specific build presets, fallback locks, documentation, agent
guidance, packaging tools, provenance, and attribution remain with their owning
modules.
