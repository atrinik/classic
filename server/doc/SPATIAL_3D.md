# Classic physical 3D space

This contract owns server geometry, gameplay perception, targeting and moving
combat effects. [MAP_RENDERING.md](MAP_RENDERING.md) owns aggregate radiance,
MAP2 publication, structural camera disclosure and client composition. The
world remains tiled maps with per-cell objects; it is not a continuous mesh or
a persisted voxel database. Protocol revision 1084 coordinates target identity
with the existing linked-depth MAP2 records.

## Geometry and policies

`src/include/spatial.h` and `src/server/spatial.c` own coordinate resolution
and integer supercover traversal. One tile and one linked story have equal
geometric size. Coordinates resolve through resident reciprocal tiled links
and their integer transforms. The physical stack admits thirteen levels;
MAP2 advertises relative depths -6 through +6. Viewer clipping is not a bound
on physical lighting or stable cover analysis. Missing, ambiguous, cyclic,
over-bound or unavailable topology fails closed.

Resolution itself does not load maps, so geometry never changes inside LOS,
lighting or MAP2 publication. Before each player view update,
`spatial_autoload_view()` walks tiled links from the viewer's map through
every map overlapping the exact MAP2 rectangle and loads each one's vertical
stack: twelve levels up, for sky light, and six down. A neighbor's extent is
known only once it is resident; one that misses the rectangle in either axis
is not walked. Every walked map covers at least one view cell, so
`SPATIAL_VIEW_AUTOLOAD_MAPS` (the client view area) bounds the walk without
dropping visible maps. All views share `SPATIAL_TICK_AUTOLOAD_BUDGET`
synchronous loads per server tick, each viewer's own column first, so the
remainder loads over later ticks; once the maps are resident the walk costs
only link checks. Views that need loads queue first in, first out through a
per-player position: once any view waited, only the longest waiter loads on
the next tick, and a served view that still needs more rejoins at the back,
so a viewer drawn early in every tick cannot starve the others. A seam whose load fails
waits `SPATIAL_AUTOLOAD_RETRY_TICKS` before it is retried, so it cannot
monopolize the budget or log on every update. Unauthored world neighbors
load as dynamic copies of their originating map, as before.
While enabled, coordinate resolution loads and links an unloaded tiled
neighbor when the requested cell lies across that seam, as
`get_map_from_tiled()` did for the pre-3D map view. This keeps the levels
above a viewer resident, so a `sky_above linked` map receives sky light
through them. Loading is bounded: only seams on the path toward the requested
cell are followed, one resolution loads at most `SPATIAL_AUTOLOAD_BUDGET`
maps, and no resolution loads while a resolution-triggered load is in
progress, so a load cannot cascade through the world. Offset searches never
load.

The API runs on the server thread with borrowed map/object pointers and bounded
temporary lookup storage. A retained cursor requires retained map lifetime.
Finite segment deltas admit horizontal components through 4096 and vertical
components strictly within thirteen; directional component ratios admit
magnitudes through 65536 and at most 12288 boundary events. Consumers impose
smaller operation-specific limits where required.

Starting at a cell center, compare boundary times as integer ratios, with
checked wide products. Equal boundary times form one event. Visit every
nonempty subset of tied axes (up to seven cells) and every crossed or grazing
face (up to twelve). A diagonal cannot tunnel through a touching wall, slab or
three-axis corner. Distinct events retain their order; no floating-point
sampling or independent horizontal/vertical ray approximation is permitted.

Sight and combat share events but retain distinct predicates. Sight tests
`P_BLOCKSVIEW`; combat tests closed doors, player-only, no-pass and pass-through
blocking policy. Every vertical crossing checks the upper cell's floor or
hidden wall-layer roof slab. A terminal-cell exception may permit seeing an
opaque target surface, but does not excuse a crossed slab or intermediate
corner blocker. Light tests oriented face coefficients and combines
simultaneous faces by minimum; sequential crossings attenuate sequentially.
Camera hiding/cutaway never changes a physical predicate.

## Gameplay authorization and camera disclosure

`los.c` maintains a separate mask for every advertised relative depth. Refresh
physical sight before use; darkness, hidden/system flags, invisibility and
existing xray/operator exceptions remain separate authorization checks.
`perception.c` checks a multipart actor's live parts and head identity. Player
selection must authorize the exact physical part, not merely a visible head
or a remembered sprite. Retained counts and pointers are revalidated before
use and after script/plugin visibility callbacks.

MAP2 performs the structural-column prepass across the complete resolved
thirteen-level stack, then applies the player's advertised -6..+6 range.
Camera-visible exterior walls and roof silhouettes may be serialized without
actors, items, effects or interior floor faces. Covered wall-only disclosure
suppresses `MAP2_FLAG2_EXIT` even if the underlying wall-layer object is an exit.
Roof-only upper cells count as cover; they do not require `FLAG_IS_FLOOR` or
`P_BLOCKSVIEW`. Remembered geometry grants no target or combat authority.

The player viewport update owns an operation-local coordinate cache: at most
thirteen retained cells per projected column and nineteen checked relative
queries (-6 through +12). A valid result beyond the storage bound uses exact
resolution without retaining it. Equal-sized validated local vertical chains
share transforms inside the origin map; seam coordinates retain full resolution.
The cache is freed before returning and grants no later action authority.

After camera classification, the same synchronous read-only operation may build
per-depth prefix sums for opaque/unresolved cells and floor/roof slabs. Every
integer supercover cell lies inside the closed box between the two endpoints.
A ray is proven clear only when every plane in that box has zero opaque and
unresolved cells, and every upper plane of a crossed vertical boundary has zero
slabs. Same-story rays cross no slab; upward rays do not cross their origin's
floor. Any nonzero sum selects the unchanged exact traversal, including its
corner and terminal-slab rules. Prefix storage is bounded by two `uint16_t`
fields per prefix coordinate on each advertised depth (56,628 bytes at the
32-by-32 compile-time limit). No mutation, plugin call or yield may separate
the snapshot from its use. Fresh physical action checks use current default
traversal. Fresh camera checks inspect the requested column across every
possible overhead story, without a full viewport build or its column allocation.
Only relevant covered cells (and a positive-depth target itself) need a fresh
cutaway membership test. That test lazily searches the current cardinally
connected surface component and its nonrecursive diagonal wall perimeter.
When the player's stack ends in a sealed top, the test instead reads only the
loaded upper links of the player's map and the tested column's map, with no
resolution or flood.
Open same-story columns require at most 25 default cell resolutions (31 for
a downward query); bounded topology-resolver scratch remains unchanged. A pathological
connected cutaway can still visit the viewport once per relevant overhead
level. No result survives the synchronous query or is reused across callbacks.

Completed camera classifications and sight masks may be retained across idle
socket posts. Their key includes a process-wide nonwrapping LOS geometry epoch,
origin map incarnation, player position, viewport dimensions and center offsets,
true-line-of-sight mode, blindness and xray state; the existing dirty flag also
forces recomputation. No actor identity, light sample or action authorization is
retained by this cache. Geometry changes in every map schema invalidate it;
ordinary nonblocking actor movement does not. Cell signatures distinguish sight
opacity, any floor, hidden wall-layer roofs, and any wall-layer object. Map
lifecycle and topology changes invalidate absent and conflicting dependencies as
well as existing links. A build whose epoch changes cannot become cache-valid.

MAP2 buffers every level and continuation until serialization finishes. Script
visibility callbacks revalidate observer and actor lifetimes, location and the
view generation before another borrowed value is used. A separate nonwrapping
publication mutation epoch covers mapped-object mutations, including ordinary
actor insertion/removal and Python field/flag assignments. It cannot invalidate
idle geometry masks, but detects a callback changing an already serialized actor.
Native plugins must publish mapped-object mutations through the normal object
mutation/update APIs; raw unsignaled writes are unsupported. Changed geometry or
publication state aborts
the whole pending MAP2 publication, clears its delta cache and target publication
references, and requests a complete map on the next socket post. Exploration
grants are deferred until the same publication fence passes. The final fence and
queue append run synchronously without callbacks or yields.
Visibility callbacks may synchronously log out the observer or another player.
Packet-local buffers are released independently; connection cleanup first checks
live-list membership, controller/socket identity and observer incarnation. The
socket post pass snapshots connection identities and skips deleted or replaced
entries after callbacks, including target-stat authorization before map drawing.
New connections wait until the next post pass. A linked connection remains live
while its avatar is removed or unmapped; spatial activity checks belong to map
and action callers, so connection keepalives and queued output continue.
The incoming target command applies the same post-callback identity fence.
Command dispatch, queued-frame removal and the player action loop revalidate the
connection before resuming after target authorization; destroyed observers leave
no borrowed queue or controller access. Active-tick retained-target refreshes
also fence their callbacks before updating selection or continuing combat.

Test-only counters distinguish sight candidates, camera-pruned cells, coordinate
resolution calls, successful clear-volume proofs and actual ray traversals, plus
cumulative viewport builds and idle cache hits.
The uncached reference bypasses coordinate caching and clear-volume proofs;
regressions compare complete camera and sight masks across seams, negative
depths, slabs, corner blockers, conflicting links and unavailable dependencies.

Monster acquisition scans loaded cells in three dimensions with a horizontal
radius capped at 35 cells and relative vertical range capped at six. This is
an explicit acquisition work limit, not unlimited world search. Existing
sleep/blindness, stealth, friendship and aggro rules still apply. Retained
hidden enemies may drive pursuit; aimed attacks and retaliation must pass
fresh physical perception. There is no promise of vertical pathfinding merely
because perception and ranged combat can cross stories.

## Target protocol 1084

Authored `protocol/include/atrinik/protocol/target.h` owns the layout. Existing
command and subtype identities remain unchanged; TALK appends the NPC_TARGET
mode. The version handshake rejects older peers; update native and Python
consumers together.

| Direction/action | Payload in field order |
| --- | --- |
| C2S SELECT | subtype `u8`, viewport x `u8`, y `u8`, relative depth `i8`, actor count `u32` (exactly 8 bytes) |
| C2S CLEAR | subtype `u8` (exactly 1 byte) |
| S2C result | type `u8`, color cstring, name cstring, level `u8`, actor count `u32`, relative depth `i8`, combat `u8`, combat force `u8` |

Integers use existing network byte order. SELECT is PLAYING-only and binds a
physical MAP2 part to its head's nonzero actor count; zero is never a wildcard.
Malformed packets preserve state. The connection admits at most one completely
framed, in-range SELECT per simulation tick (`pticks`), including zero/stale
counts and unavailable publications. Admission occurs before map resolution or
visibility callbacks. Further SELECTs in that tick are discarded without a
reply or selection change: first selection wins, and clients must issue a new
selection on a later tick if desired. There is no deferred selection or saved
actor/map pointer. CLEAR is immediate and never replenishes admission; therefore
SELECT, CLEAR, SELECT in one tick ends at SELF. Publication withdrawal and avatar
changes do not reset connection admission; fresh connection initialization does.
An admitted unauthorized request returns SELF
without disclosing the rejected actor. SELF carries count/depth zero. Parsers
validate the complete payload and reject trailing bytes before mutation.
Server action authority also requires a previously completely queued MAP2
publication, plus fresh perception. Each living sub-layer caches its own head
actor count; a count from another sub-layer cannot authorize an overlapping
part. The socket publication binds the origin map and map count, center x/y,
viewport dimensions and complete depth set. Reject pending publications,
unloaded/recycled origins, unavailable depths, fog/clear cells, missing living
faces, mismatched counts and physical coordinates that no longer resolve to
the cached exact part. Queue the full header and all continuations before
publishing this authority; queuing is not a client delivery acknowledgement.
Withdraw borrowed origin references and clear their caches before map unload,
delete or reuse, including playing, admission and pre-login sockets.

Clicks, retained targets, retaliation, target HP/level metadata, player
projectile aiming and targeted spells use this same publication authority.
After a visibility callback, revalidate observer, target, multipart head and
part counts, identity relationships, location and flags; then check exact-part
publication again. A callback can remove, hide, move or recycle any borrowed
actor, so a pre-callback authorization result cannot be retained as authority.

Reconnect clears target identity. Client clicks and cycling use current live
MAP2 records and resolved sprite ownership; remembered structural records do
not become candidates. Combat revalidates retained identity and authorization.

### Exact NPC conversation

TALK mode `NPC_TARGET` (7) carries viewport x/y `u8`, relative depth `i8`,
nonzero actor count `u32`, and a nonempty NUL-terminated message of at most 4095
bytes. The mode byte precedes these fields; trailing bytes are rejected.
`protocol/include/atrinik/protocol/talk.h` owns the layout, and the schema owns
shared C/Python mode identities and the message limit. Existing TALK modes
retain their layouts and ordinary typed-talk behavior.

The map-menu action sends one identity-bound TALK. It needs no TARGET reply,
keepalive fence, client retry queue or previously selected actor. The server
parses the complete packet before mutation, then admits at most one such
request per connection and simulation tick, separately from SELECT. Thus a
right-click SELECT cannot suppress its subsequent conversation, while added
interaction work is bounded to one exact TALK action per tick. Stale/unpublished
identities consume the allowance and normal talk action cost; malformed fields,
zero count and empty messages do not. Neither publication withdrawal nor avatar
changes replenish admission; a new connection resets it.

Execution requires the exact live published physical part and head count,
fresh perception, and the existing explicitly selected NPC interaction range:
the bounded `SIZEOFFREE2` horizontal offsets on the same physical level,
including loaded horizontal neighbor maps. Vertical visibility alone does not
grant conversation range. Moving, deleted, replaced, hidden, unauthorized or
out-of-range actors cause rejection without a nearby-NPC fallback or selecting
the requested actor. Malformed input preserves state; callback invalidation may
clear an existing stale target or conversation. Success invokes the ordinary
conversation and selection update. The
server retains no deferred lookup or conversation request. Callback boundaries
revalidate connection and storage identity before further dialogue bookkeeping;
retained conversation references require current allocation ownership before
any pointer/count read.

## Projectiles

An embedded numeric value record owns flight state rather than borrowed map
pointers: version 1, signed three-component Q16 heading bounded by 65536,
three fractions in 0..65536 (cell center 32768), nonnegative remaining range,
and signed launch-relative depth within -6..+6. Heading is normalized by its
largest absolute component, so one movement event spans at most one dominant
tile/story. Remaining range tracks `last_sp` at processing time. Boundary
comparison uses wide integer products; deterministic movement truncates
noncrossed components and rounds the time budget upward.

Inspect every shared tied-cell/face event before actor hits. Wall/slab
reflection flips only contacted axes and consumes the event; movement resumes
outward on the next tick. Actor reflection reverses all three components.
Homing uses fresh projectile sight to re-aim; otherwise it retains heading.
Missing topology cannot be traversed. Stop, pickup and refire reset flight
state. Recoverable arrows persist one `projectile3d` numeric record containing
version, heading, fractions, range and depth; copying preserves values. A
legacy missing record initializes the existing planar direction; a malformed
record fails loading. No runtime pointer or map-lifetime token is saved.

## Propagating effects

Propagation state is cast-owned and transient. A resident map checkpoint through
[`new_save_map()`](../src/server/map.c) (including `Map.Save`) preserves pending
work, cast reservations and linked-map cast groups on both success and failure;
the resident simulation continues. Actual map free/unload teardown through
`free_map()` expires the complete cast touching that map, including linked
members on surviving maps, rather than leaving a subset that could resume from
stale borrowed topology. No cast frontier/visited state is persisted and no save
schema migration is required. Admission reserves the complete bounded volume before effects or costs: at
most 65536 entries per cast and 1048576 entries globally. A fair round-robin
scheduler shares one aggregate 4096-expansion budget per simulation tick and
retains pending work for later ticks. Failed admission creates no partial cast
or charged cast costs; it cannot create an unbounded synchronous flood.

Spell admission reserves capacity before `MEVENT_SPELL_CAST` callbacks or cast
costs. A stack-scoped escrow reserves the complete bounding volume and swarm
children; callback-triggered nested casts have independent admission scopes
and cannot consume the outer reservation. Activate the escrow only after
callbacks return and source/caster/target counts and targeted authorization
are checked again. Cast creation transfers credits without double reservation;
every return path releases unused credits. A failed capacity check produces
no partial cast and cannot run the spell callback before admission. Swarm
credits transfer to child explosions, share the aggregate bound and whole-group
map expiry, and release unused child capacity when the parent ends.

Wave/explosion expansion uses 26 neighbours with shared combat boundary tests.
It may spread around cover through a reachable path; it cannot pass through a
blocked face/corner. Cone expansion also requires the fixed 45-degree angular
constraint on each neighbour step. Expansion remains within launch-relative
depths -6..+6. Cast identity prevents duplicate initial hits without suppressing
existing periodic part damage. A camera-hidden effect follows the same
physical propagation as a visible effect.

## Validation boundaries

Required focused regressions cover loaded/ambiguous seams, vertical slab and
hole sight, two-/three-axis corners, light attenuation order, roof-only cover,
fresh cross-depth perception, exact-part authorization, stale/depth/count
selection rejection and transactional target parsing. Projectile tests cover
numeric copy/save round trips, floor/hole reflection, homing and simultaneous
axis reflection. Effects require around-cover paths, cast deduplication,
periodic damage, aggregate work/memory exhaustion, resident checkpoint
preservation and whole-cast free/unload expiry. The three iterations of
`test_resident_save_preserves_pending_propagation_until_teardown` in
[`propagation.c`](../src/tests/unit/server/propagation.c) cover checkpoint
success, primary-file open failure and atomic publication failure after
serialization. Each verifies that pending work and linked-group reservations
survive the checkpoint, then that teardown of one map expires the entire linked
group and releases its capacity. Lighting requires the algorithm-2 cases in
MAP_RENDERING.md.

Run generated protocol checks and affected native CTest suites on the
integrated revision with the root preset build in the pinned `classic-build`
image. Offline unit evidence
alone does not prove playable movement, live presentation, audible behavior or
release hardware qualification. Record those acceptance results separately.
