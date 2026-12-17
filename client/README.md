=================================================
=                Atrinik Client                 =
=================================================

[![Coverage](https://codecov.io/gh/atrinik/classic/graph/badge.svg?branch=main&flag=client-gpu)](https://codecov.io/gh/atrinik/classic)

 Website: http://www.atrinik.org/

 Client package for the Atrinik game.

=================================================
= 1. Compiling the Atrinik client               =
=================================================

 See INSTALL for complete dependency and source-artifact instructions.

 From the repository root, build a Linux debug client with:
  $ python3 tools/dependencies.py sync
  $ python3 tools/prepare_gpu_shader_toolchain.py --cache build/gpu-shader-downloads --output build/gpu-shader-toolchain
  $ cmake --preset linux-debug
  $ cmake --build --preset linux-debug
  $ ctest --preset linux-debug

 The executable is written to build/linux-debug/atrinik.

 To collect line, function, and branch coverage from the native tests in a full
 Classic checkout, use the pinned LLVM 23.1.3 toolchain and native profiles:
  $ cmake --preset llvm-coverage
  $ cmake --build --preset llvm-coverage
  $ python3 ../tools/ci/llvm_coverage.py prepare --build-dir build/llvm-coverage
  $ ctest --preset llvm-coverage
  $ python3 ../tools/ci/llvm_coverage.py export --build-dir build/llvm-coverage \
      --source-root .. --component client --output coverage.lcov

 The llvm-coverage preset selects the pinned toolchain and its own
 build/llvm-coverage cache and profiles. Existing linux-coverage build trees
 remain available for the previously released producer.

 The client requires SDL 3.4 or newer, SDL3_image 3.2 or newer, SDL3_ttf 3.2
 or newer, and SDL3_mixer 3.2.4 or newer. The supported mixer contract contains
 exactly WAV, STBVORBIS, OPUS, VOC, AIFF, AU, DRMP3, SINEWAVE, and RAW; MIDI and
 module decoders are deliberately absent. Sound effects and music are required
 on every supported platform. The production client requires a hardware GPU
 supported by SDL_GPU through Vulkan, Direct3D 12, or Metal, including RGBA8
 and R32_UINT render-target support, D32_FLOAT depth attachments, and fragment
 storage buffers. There is no
 software renderer or fallback;
 startup reports the selected backend, device, and driver failure and exits if
 the required GPU contract is unavailable.
On Windows qualified Direct3D 12 evidence additionally maps SDL's selected
device name and UMD version to exactly one hardware-capable DXGI adapter,
records that adapter's DXGI LUID, and queries the driver description by that
LUID. Ambiguous matches or unavailable native attestation remain unqualified;
environment variables never synthesize a selected-adapter identity.

 Successful trusted main-push validation releases checked batches through the
 shared publication queue. semantic-release parses Conventional Commit titles
 and advances main batches to the next minor version on the 5.x.x line; numeric
 maintenance branches publish only patches. Each unified release contains an
 atrinik-classic-client-VERSION source archive, a portable
 atrinik-classic-client-VERSION-windows-x86_64 ZIP, a Linux
 atrinik-classic-client-VERSION-linux-x86_64.AppImage, and SHA-256 checksums.
 The repository tag is the authoritative build version.
 The scoped source archive embeds the matching protocol and libatrinik source
 under dependencies/ and selects it automatically outside the monorepo.

=================================================
= 2. Running the client                         =
=================================================

 Run the executable with the repository root as the working directory so it can find its
 configuration, graphics, fonts, sounds, and other data files:
  $ build/linux-debug/atrinik

 On Ubuntu 24.04 or newer x86_64 (glibc >= 2.39), the released AppImage runs
 independently of the source tree:
  $ chmod +x atrinik-classic-client-VERSION-linux-x86_64.AppImage
  $ ./atrinik-classic-client-VERSION-linux-x86_64.AppImage

 Verify SHA256SUMS before running it. SDL and application libraries are bundled;
 the host supplies hardware GPU drivers, the Vulkan loader and desktop/audio
 services. No APT SDL installation is needed. When FUSE mounting is unavailable,
 append --appimage-extract-and-run; host libfuse2 is unnecessary. Upgrade by
 replacing the download, preserving the user-data directory described below.
 There is no automatic updater or store integration. See ../docs/RELEASING.md
 for the support boundary and desktop qualification; Alpine/musl and ARM are
 outside the AppImage contract.

 Set `ATRINIK_CONFIG_DIR` to give a process an isolated configuration base.
 The client creates its normal `.atrinik/<major>.x/` hierarchy below that
 directory. This is useful when running concurrent development clients without
 sharing settings, cached server data, or connection preferences:
  $ ATRINIK_CONFIG_DIR=/absolute/path/to/client-state build/linux-debug/atrinik

 On first use of a `.atrinik/<major>.x/` directory, the client checks for
 legacy same-major directories such as `5.34`, `5.35`, or `5.34~`. It selects
 the highest valid numeric version (including patch components, with
 deterministic suffix handling) and migrates its files without overwriting
 existing user data. The source is retained until the destination is usable;
 interrupted or conflicting migrations leave a recovery marker and resume on
 a later run. Directories for unrelated or older major releases are left
 untouched and are never imported.

 Access-management responses appear as readable summaries in the private book
 window, with token labels and IDs, UTC dates, and a command for the next list
 page when available. A newly issued access code appears once: copy it before
 closing the window, because it cannot be retrieved again.
 After an uncertain mutation, use `/access result REQUEST_ID` to recover its
 receipt. If it remains pending and identifies a token, explicitly revoke or
 remove that exact token with `/access revoke TOKEN_ID` or `/access remove
 TOKEN_ID`. New issuance stays blocked until `/access result REQUEST_ID`
 confirms a terminal receipt. If cleanup itself is uncertain, keep recovering
 the original mutation: a missing cleanup receipt cannot establish its outcome.
 Mutations are never automatically retried.

 If you used a different BUILD_DIR or CMake preset, adjust the executable path
 accordingly. Extracted portable Windows packages contain atrinik.exe and all
 required runtime assets and DLLs; run atrinik.exe from inside that package.

=================================================
= 2.0. Discord Rich Presence                    =
=================================================

 Discord Rich Presence is optional, Linux- and Windows-only, and defaults to
 `Server, zone and character`. Choose a privacy tier under Client settings:

 - `Off` opens no Discord IPC connection and clears activity published by this
   client run.
 - `Game only` shares only `Playing Atrinik Classic` and elapsed play time.
 - `Server` additionally shares `On <friendly server>`.
 - `Server and zone` additionally shares `Exploring <friendly zone>`.
 - `Server, zone and character` additionally shares `<character name> - Level
   <level>` and combines the friendly server and zone in the other field.

 Activity exists only while a character is in the playing state. It is cleared
 on logout, disconnect, opt-out/privacy reduction, and clean shutdown. Direct,
 manual, and command-line servers are always shown as `Private server`; only a
 public-directory display name may be shared. Zone text uses the friendly map
 display name and then friendly region name. Markup, controls, invalid UTF-8,
 whitespace, and length are normalized before any update. Account names,
 host/IP, port, server ID, certificate fingerprint, internal map path,
 coordinates, connection data, invites, passwords, party data, OAuth material,
 and Discord secrets are never included. The active character name and level
 are shared only by the highest tier while playing; they are normalized and
 bounded like all other presence text. This feature has no join, spectate,
 deep-link, account-linking, or Discord authentication capability.

 Discord must be running locally. If it is absent, starts later, restarts,
 refuses data, or returns malformed data, the game continues normally and the
 bounded nonblocking backend retries and logs each failure-state transition
 once without payload data. Linux socket peers and Windows named-pipe servers
 must belong to the current user. Activity updates, including reconnect
 replays and clears, are deduplicated, coalesced, and kept below Discord's
 rate limit. The elapsed timestamp begins
 once per transition into play and remains stable across map changes.

 Source builds have no Application ID by default and therefore perform no
 Discord IPC. For local testing, set the public, non-secret
 `ATRINIK_DISCORD_APPLICATION_ID` environment variable, create the ignored
 one-line `data/discord-application-id`, or configure an installed build with
 `-DATRINIK_DISCORD_APPLICATION_ID_FILE=/absolute/path/to/file`. The ID is
 validated as a numeric Discord snowflake. It is observable in every configured
 package and the opening IPC handshake and grants no authenticated access.

 Official Windows packages obtain that file only in the `discord-release`
 GitHub Actions environment from `DISCORD_APPLICATION_ID`. The production
 value is staged with restrictive permissions, retained for one day, installed
 as package data, never compiled into the executable, and never printed. Release
 rehearsal and normal CI use no production ID. The Discord application uses the
 project-owned blue-crystal icon and matching nocturnal-crystal cover selected
 for this feature; its Rich Presence large-image asset key is `atrinik` with
 hover text `Atrinik Classic`.

 An opt-in live smoke test requires a developer-owned application with an
 `atrinik` Rich Presence art asset and a running Discord desktop client. Start
 Atrinik with its Application ID, enter a character, confirm the selected tier,
 change zones, select `Off`, re-enable it, restart Discord, and confirm update,
 clear, and reconnect behavior. This smoke is deliberately outside CTest and
 must never use OAuth or any secret; deterministic CTest coverage uses a fake
 partial-I/O peer instead.

 The main server screen has a Route button for choosing a preferred direct
 route per server. The client races all candidates concurrently and selects a
 successful route in the order LAN, global IPv6, peer-reflexive, mapped, STUN,
 then directory. A specific choice is moved to the front of its direct or NAT
 group without disabling fallback routes. Private/ULA IPv6 addresses are
 treated as LAN candidates. The log reports punch send/receive totals for
 diagnosing restrictive NATs. These choices are stored in
 settings/connection-preferences.dat beneath the client's versioned user
 configuration directory.

 Protected servers use one 16-character access code for both private discovery
 and game admission. The masked prompt retains a normalized code only for the
 current attempt. The client never accepts an access code through command-line
 arguments or configuration and never saves it. Public open servers show no
 prompt. A protected public-directory entry may prompt before connecting; the
 mandatory encrypted access-policy announcement remains authoritative for
 every connection, including direct endpoints.

 Private discovery derives a purpose-separated routing capability and sends it
 only in the body of the canonical HTTPS access-resolve request. The response
 must bind a current endpoint and rendezvous grant to the server's validated
 DER-leaf identity. The client verifies the separately trusted or explicitly
 confirmed identity pin before sending the raw code on the encrypted QUIC
 connection. A code never silently approves an arbitrary first certificate.

 The packaged directory configuration is an explicit trusted endpoint set:

     metaserver = https://classic.meta.atrinik.org/index.xml https://rendezvous.meta.atrinik.org/v1/classic https://rendezvous.meta.atrinik.org

 The intro screen always includes a provider button. `Dev` switches to
 `https://classic.dev.meta.atrinik.org/index.xml` with
 `https://rendezvous.dev.meta.atrinik.org/v1/classic` and the trusted access
 origin `https://rendezvous.dev.meta.atrinik.org`; `Default` switches back
 to the packaged endpoint set above. Its label names the destination. Clicking
 refreshes the listing, clears the selection and pending access credentials,
 and replaces custom endpoints or `--nometa` for the current session. The choice
 is not saved; startup configuration applies again on the next launch.

 The first value is the complete static protocol-6 XML URL. The second is the
 public dynamic-signaling origin and classic path prefix. The third is the bare
 trusted HTTPS origin for access resolution and protected rendezvous. Additional
 metaserver lines are tried last-to-first as complete triples; endpoints from
 different lines are never combined or derived. The former two-value format is
 rejected with migration guidance. Userinfo, query/fragment, encoded or
 traversal paths, and unsupported schemes fail closed.

 `--nometa` disables metaserver access and discards every endpoint loaded so
 far. A later explicit `--metaserver="DIRECTORY RENDEZVOUS ACCESS_ORIGIN"` starts a new list
 and re-enables access. This ordered form lets supervised or canary launches
 select only their explicit endpoint set without retaining the packaged production
 endpoint as a fallback. A later `--nometa` disables the new list again.

 Protocol 6 requires one bounded, fresh, transactionally valid snapshot with at
 most 512 certificate-pinned servers. Address and Port are either both omitted
 for rendezvous-only bootstrap or both present as an explicit canonical DNS
 endpoint. HTTP 200 bodies are committed to the local cache only after complete
 XML, content-type, strong-ETag, freshness, ordering, and generation validation.
 A 304 reuses that exact cached body only before its embedded expiry. A network
 or malformed-response failure may use the same unexpired last-known-good body;
 an expired body remains only a generation high-water mark and is never shown.
 Equal generations must be byte-identical and older generations never replace
 newer ones. The cache contains only the public directory projection. Access
 codes, routing capabilities, grants, authorization transcripts, and private
 endpoints are never cached there.

 The raw access-code attempt buffer is cleansed immediately after the single
 authentication packet is queued and on every earlier connection failure,
 cancellation, directory refresh, server replacement, or client shutdown. The
 sensitive packet buffer is cleansed after transmission or teardown. Rejected,
 missing, revoked, and expired codes produce the same bounded
 access-unavailable message.
 Account passwords remain a separate account-login credential and retain their
 existing protected-file automation path.

 In-game `/access` management uses the dedicated encrypted administration
 packets only while a character is playing. The server authorizes every request
 against that current character's `access` command permission; characters in
 the `[OP]` permission group qualify through its wildcard grant. Account names
 and account-level allowlists do not grant this access. Permission is checked
 again before a queued private result is delivered, so revocation prevents an
 undelivered code from reaching the client even if the accepted mutation later
 commits.

 Administration results use a private book that is cleansed when it closes and
 across logout, account selection, and character entry. This targeted cleanup
 leaves ordinary books open. Built-in screenshots, recordings, and diagnostic
 captures deny new submissions while private results are retained and until a
 fresh clean frame is successfully presented after closing them. Recordings
 pause capture while their bounded queues and shutdown continue; safe frames
 already submitted may finish. External screen capture cannot be prevented.
 A code that was already displayed, copied, or
 captured cannot be recalled by later permission or token revocation.

 Directory entries may intentionally omit a public hostname and port. Those
 servers remain joinable through authenticated rendezvous candidates, so
 launching a private friend server does not require publishing its raw IP.

 Direct rendezvous uses `stun.cloudflare.com:3478` over UDP by default to
 discover the public address of the same socket later used for UDP punching
 and QUIC candidate checks. This sends a DNS query and a STUN request to
 Cloudflare during an Internet connection attempt. Override the endpoint with
 `--stun_server=HOST:PORT` or the equivalent `stun_server = HOST:PORT`
 configuration entry. Use `--stun_server=off` or `stun_server = off` to make
 no STUN DNS or UDP request. STUN only discovers an address; it is not TURN or
 a gameplay relay and cannot guarantee traversal through every NAT, CGNAT, VPN,
 or firewall. LAN, global IPv6, mapped, and directory routes remain available
 when STUN is disabled or discovery fails.

 Region maps are stored beneath a directory scoped by the stable server ID or
 authenticated certificate fingerprint, so a reused hostname and port cannot
 inherit another server's cache. On later visits the client sends the cached
 size and SHA-256 digest; the server returns a compact not-modified response
 when they match. A changed map is downloaded once, digest-verified, and
 atomically replaces the cached copy. HTTP/CDN bodies are accepted only after
 their size and SHA-256 match metadata obtained over authenticated QUIC;
 non-loopback origins must use HTTPS.

 In-band bodies use up to three independent QUIC asset streams. Gameplay keeps
 its own long-lived stream and receives the first service opportunity on every
 transport-thread pass. Each asset response declares one immutable size and
 SHA-256 digest, streams the body without per-chunk request round trips, and is
 rejected on early EOF, surplus bytes, reset, oversize, or digest mismatch.
 Cancelling one request resets only its stream. Required startup files are fed
 into the same bounded scheduler instead of downloading serially.

=================================================
= 2.1. Frozen renderer evidence                 =
=================================================

 The files under `src/tests/fixtures/player_view/` preserve the immutable MAP,
 asset, ordering, settings, and pixel evidence captured before the software
 renderer was removed. Test builds expose `--gpu-player-view MANIFEST`, which
 verifies those inputs and feeds them through the normal MAP/MAP2 decoder,
 `map_draw_map()`, production GPU composition, presentation fence, and explicit
 final-frame readback. The deleted CPU renderer and former `--player-view*`
 software command family are not linked. Movement manifests additionally replay
 the frozen closed MAP2 stream and an A-to-B-to-A map lifecycle; the returned A
 checkpoint must be byte-identical to the initial completed GPU frame.

 GPU correctness and performance evidence must come from fenced production-path
 runs on qualified Vulkan, Direct3D 12, and Metal hardware. Those runs record
 exact revision and dirty identity, backend, driver, device, shader cohort,
 viewport/depth workload, CPU submission, GPU completion, present wait, upload
 and allocation counts, retained bytes, recovery events, and final readback
 checkpoints. A software or CPU-emulated GPU may supplement conformance testing
 but never satisfies release performance qualification.

 Configure a Release test build, then run `--gpu-player-view-benchmark MANIFEST
 WORKLOAD` from the client data directory. Set `ATRINIK_GPU_CONFORMANCE_OUTPUT`
 to the destination JSONL artifact and `ATRINIK_GPU_CONFORMANCE_DRIVER` to the
 backend under test. Controlled runners on the documented reference or
 minimum-supported GPU additionally set
 `ATRINIK_GPU_CONFORMANCE_QUALIFIED_HARDWARE=1` and
 `ATRINIK_GPU_CONFORMANCE_HARDWARE_TIER=reference|minimum`. This entry point
 uses the production widget, popup, tooltip, minimap, map, and presentation
 path; backend-native attestation, not the environment request, establishes
 hardware qualification. It rejects dirty builds and unknown revision
 identity. Run every workload row three times in a fresh process. Each record
 contains raw frame windows and separate stage, cold-upload, steady-state
 churn, retained-resource, and changing animation checkpoints. Upload evidence
 attributes immutable source textures, changed painter instances, compact
 light data, and per-batch stable-slot uniforms independently. Static plateaus
 require source, instance, and light uploads to remain zero and skip the
 retained world pass; animation rows additionally permit only bounded
 actor-effect source and instance deltas. Animation rows require no full
 redraw (cold publication and the first light upload finish during warmup) and
 one damage frame per animated frame plus at most one per minimap refresh.
 Stable-slot uniforms remain one
 16 to 1024-byte push per submitted world batch.

 Live movement diagnostics use `--live-movement-route=/absolute/route.xml`
 and `--live-movement-report=/absolute/new-report.jsonl` with the normal client
 startup and authenticated connection. Run them with `tools/dev/run-local` and an
 isolated state, passing the options after `--`; the client sees the repository
 read-only at `/workspace` and the state directory at `/state`, so put the
 report under `/state`. The report path must not exist. A closed `live-movement-route`
 version-1 XML document specifies `timeout-ms`, `step-timeout-ms`, and ordered
 `checkpoint` elements with absolute server `map`, `x`, `y`, and keypad
 `direction`. The first checkpoint has direction 0 and verifies the start;
 later checkpoints use directions 1–9 except 5 and identify each destination.
 The route allows at most 50,000 checkpoints and one hour. It issues one normal
 movement command at a time, without retries, and fails on divergence,
 disconnect, deadline, or incomplete evidence. Gameplay input is suppressed
 during this dedicated run; window and quit events retain normal behavior.
 A visible diagnostic window renders and animates without keyboard focus;
 hiding or minimizing it fails the run. The first complete world checkpoint
 must arrive within 120 seconds of initialization, or the shorter route
 deadline. Startup, lighting setup, and captures never reset the global deadline.

 `python3 tools/verify_live_movement.py ROUTE REPORT` checks the exact route
 hash, every observed arrival, primary-map presentation, and successful final
 observation period before producing coverage and frame-time quantiles.
 CPU stage totals, renderer work, uploads, asset queues, and connection health
 are recorded separately. GPU host submission and fence timings are not
 hardware GPU execution time. Record the content, source and runtime
 coordinates of the run alongside the report. Live routes exercise the server, map changes,
 assets and NPCs; snapshot benchmarks remain separate renderer diagnostics.

 Optional `--live-movement-initial-capture=/absolute/initial.png` and
 `--live-movement-final-capture=/absolute/final.png` create private, exclusive
 PNGs in the report directory. They wait for normal visibility fades and asset
 completion; readback and PNG encoding run outside the walking measurement
 interval. Each bounded asynchronous capture records its exact file digest,
 location, server time, and primary-map publication. Missing or failed captures
 fail the run. With captures, `--live-movement-lighting-phase=PHASE` accepts only
 `day`, `new-moon`, or `full-moon`. In an isolated scenario with normal command
 permission, it uses fixed `/settime` and `/celestial` commands at the starting
 checkpoint. Opposite-hour and target-hour observations must each have a fresh
 complete map publication before the target view can be captured. These options
 do not grant permissions or modify account or saved-player files.

 Linux clients can record the complete composed gameplay window, including UI,
 with `--record-video=/absolute/new-recording.avi`. Recording waits for gameplay
 so login and character-selection screens are excluded, and stops when gameplay
 ends. During play, `/record start /absolute/new-recording.avi` starts another
 recording and `/record stop` finishes it asynchronously. These are local client
 commands. The chat window and log report armed, active, finalizing, saved and
 failed states, including the output path. Normal client exit finishes the file.
 Existing output files and symlinks are never overwritten; new files have mode
 0600. Choose an existing private output directory. Recording includes visible
 gameplay chat and UI; it does not export configuration or authentication data.

 The format is video-only Motion JPEG AVI at 20 frames per second, with JPEG
 quality 85. It needs no FFmpeg installation or additional codec dependency.
 Standard AVI players can replay the file on other platforms. JPEG compression
 produces larger files than H.264, but frames remain independently decodable for
 visual diagnostics. Capture uses the final composed GPU frame after successful
 presentation, and encoding runs in an isolated process fed by a worker thread.
 One pending GPU readback, two queued surfaces and one transmitting surface bound
 parent pixel storage to 128 MiB at the maximum 8-megapixel window; helper storage
 is separately bounded. Busy capture/encoding drops new samples and repeats the
 previous encoded frame for those elapsed 50-ms slots, preserving chronological
 real-time playback rather than speeding up a slow client. The first captured
 gameplay frame starts the movie clock. Recording changes performance and must
 be reported separately from unrecorded benchmarks.

 A recording stops at one hour or the AVI writer's 2-GiB limit. Window dimensions
 must stay fixed, at most 4096 pixels per side and 8,388,608 pixels in total;
 resizing during recording reports an encoder failure. Disk, readback and encoder
 errors preserve the partial file and report failure. Stop allows five seconds
 for the owned encoder to finish before terminating it; forceful termination can
 leave an incomplete AVI. Wait for the saved message before using the file.
 Recording currently requires Linux 5.9 or newer with the `close_range` syscall
 permitted for descriptor isolation. Windows and macOS client
 builds remain supported, but recording requests fail explicitly until their
 descriptor/handle isolation is qualified. The private `--video-encoder` mode
 is an internal bounded pixel-stream endpoint, not a gameplay launch option.

 The client deliberately uses a 1:1 logical-to-output-pixel window contract.
 High-density backing stores are not requested: one SDL window coordinate is
 one renderer output pixel, which preserves nearest-neighbor pixel-art sampling
 and makes fixture, screenshot, fullscreen, and benchmark coordinates
 identical. Qualification rejects a workload when the queried logical window
 or renderer output size differs from its declared pixel dimensions.

 Run `--gpu-player-view-lifecycle
 src/tests/fixtures/player_view/brynknot-movement.xml` with
 `ATRINIK_GPU_CONFORMANCE_LIFECYCLE_OUTPUT` set to record production-path cold
 upload, resize/restore, teleport, reconnect state cleanup, foreground resume, fullscreen,
 display migration, swapchain recreation, device loss, and screenshot
 readback. Each action records its own elapsed time, uploads, resource churn,
 and bounded recovery result before the statistics reset for 40 fenced
 complete-client frames. Lifecycle mode uses a visible headful window and real
 SDL window transitions; hidden windows remain confined to fixture and
 benchmark collection. Every event is followed by those 40 frames and
 must return to the applicable steady-state row budget without source, light,
 or instance upload, readback, fallback, or resource churn; slot uniforms stay
 within the same per-world-batch bound. The manual `GPU qualification`
 workflow runs and validates both contracts for Vulkan, Direct3D 12, and Metal
 on reference and minimum hardware tiers. Fullscreen approval is keyed by GPU
 backend, hardware tier, and the recorded output-pixel display mode; changing a
 runner's display mode therefore requires a fresh human-reviewed golden.

 An unmerged candidate cannot dispatch a newly added standalone workflow
 through GitHub's default-branch workflow registry. Before this qualification
 workflow reaches the default branch, dispatch the existing `Check` workflow
 at the exact candidate ref with `gpu_qualification=true`; its reusable
 qualification job executes the same six backend/hardware-tier rows from that
 ref. For example:

     gh workflow run check.yml --ref CANDIDATE_REF -f gpu_qualification=true

 After the standalone workflow exists on the default branch, it may also be
 dispatched directly at an exact candidate ref. In both cases, preserve every
 uploaded JSONL and PNG artifact for human review before approving goldens.

 Every production fixture pins the shared widget defaults and saved layout.
 The collection also includes `gpu-ui-closure.xml`; its named state sweep
 covers the intro server browser, the ready account/password login form,
 gameplay widgets and text, overlays,
 popup families (character selection, settings, color picker, connection and
 credential modals, credits, book, painting, and region map), region-map/minimap
 FOW updates, and both player screenshot
 commands. Screenshot copies are enqueued asynchronously and completed by
 later event-loop fence polling; synchronous readback is reserved for the
 qualification checkpoint helper. Qualification writes hash-bound PNG review
 artifacts for the initial/final frames, every UI state, and every lifecycle
 event; the verifier rehashes them and validates their PNG dimensions before
 the workflow uploads them for human approval. `--collect-lifecycle` checks the
 complete structural artifact without consuming the pixel contract;
 `--lifecycle` is the later closure gate that requires human-approved goldens.

 Map records carry stable sparse-cell identities and semantic draw variants.
 Each primary or auxiliary target retains its own command snapshot and instance
 buffer, compares the next painter stream by identity, and uploads only changed
 contiguous instance ranges. Queued commands retain their source asset through
 submission, including when a surface cache entry is invalidated or evicted.

=================================================
= 3.1. Licensing (Atrinik client)               =
=================================================

 This program is free software; you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation; either version 2 of the License, or
 (at your option) any later version.

 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with this program; if not, write to the Free Software
 Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

 The author can be reached at admin@atrinik.org

=================================================
= 3.2. Licensing (Atrinik client graphics)      =
=================================================
 See the monorepo's root `ATTRIBUTIONS.md`.

=================================================
= 3.3. Licensing (Atrinik client sounds)        =
=================================================
 See the LICENSE file in the 'sound/background' directory for background music,
 or the LICENSE file in the 'sound/effects' directory for sound effects.

=================================================
= 3.4. Licensing (Atrinik client fonts)         =
=================================================
 See the respective font file's copyright field.

=================================================
= 3.5. Licensing (uthash)                       =
=================================================

 Copyright (c) 2005-2011, Troy D. Hanson    http://uthash.sourceforge.net
 All rights reserved.

 Redistribution and use in source and binary forms, with or without
 modification, are permitted provided that the following conditions are met:

     * Redistributions of source code must retain the above copyright
       notice, this list of conditions and the following disclaimer.

 THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS
 IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
 OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.


Book writing
------------
 Apply a pen while carrying writable books to open the book editor. The marked
 book is the initial destination. Use the destination and copy-source Next buttons
 to choose books by title and object identity. Enter inserts a newline in Contents;
 Tab changes the focused field. Save commits title and contents. Server rejection
 (including insufficient ink) retains the draft. Close with X to mark the pen
 and apply an ink bottle to refill; then mark the same book and apply the pen to reopen
 with the retained draft. A different book requires confirmation to discard it;
 changed saved title/text requires confirmation to rebase it before saving.
 Cancel, Escape and X-close retain the draft and end the server session without
 saving or spending ink. Reopen the same book to resume it. Disconnect clears the
 local draft; replacing it through Copy or another destination requires confirmation.
 Copy confirms source and destination before replacing the destination; copies
 remain unsigned. Save edits before Sign, then confirm permanent signing. A signed
 book is read only. Ink charges cover inserted UTF-8 bytes after the server's byte
 LCS diff; title changes, deletions and signing are free.

 The editor uses BOOK_EDIT at classic wire revision 1083. BOOK retains its original
 NUL-terminated text, optionally followed by exactly two NUL-terminated UTF-8
 strings: authenticated signer and in-game date, each at most 127 bytes. Both must
 be nonempty and no trailing bytes are accepted. Unsigned books omit the suffix.
 The reader renders signature metadata in a separate unformatted footer.

 Focused regression validation is `ctest --test-dir BUILD -R client-book-edit
 --output-on-failure`; the normal client suite also exercises command dispatch and
 retained popup/GPU behavior. Use the documented llvm-coverage preset for native
 coverage, and `tools/dev/run-local` for integrated client/server execution.
