# Map geometry for the area around the player

Status: implemented in the server, 2026-12-23, except step 4 ("Later"). The store is
`map_geometry.c`, the area and the commands are `map_area.c`. No client uses it yet;
the desktop client is not meant to. This document is the contract for a client's
author; a change to the wire layouts is made here first.

## Decisions by the maintainer

| Question | Decision, 2026-12-23 |
| --- | --- |
| What hides creatures, players and items | A circle around the player **and** walls, decided by the server |
| How much geometry | All of it in the area, also of rooms not yet visited; the client keeps unexplored dungeon rooms dark |
| Fixed things one can use | Stairs, ladders and portals are part of the geometry. Chests, levers and switches are not |
| A door or wall that changes out of sight | Shows as last seen, or as authored, until it comes into sight |
| Invisible fixed room lights | Included, with place, strength and colour |
| Largest distance | 64 tiles |

## Problem

MAP2 sends what the character can see: at most 32 × 32 tiles on 13 levels,
decided by a sight check that runs again whenever the player moves. Floors,
walls and lamps therefore come and go with sight, and so do their shadows. The
window is also smaller than a large screen, whose corners are about 26 tiles
from the player at the usual zoom and about 52 at the widest.

## Principle

Two kinds of map content travel separately:

| | Geometry | Everything else |
| --- | --- | --- |
| What | Floors, walls, roofs, doors, fixed decoration, fixed lamps, heights | Creatures, players, items, spells, sounds, and every difference from the geometry |
| Which | The area around the player, on all linked levels | What the player may see |
| Carried by | `MAP_AREA` and `MAP_PIECE` (this document) | MAP2, unchanged |
| When | Once per map; the client keeps it | As it changes |

**A piece is the map as its author drew it, not its live state.** It is read
from the map file, never from the running map. That single decision removes most
of the work:

- A piece never changes while the server runs. Doors, gates, scripts, lamps
  somebody put out and map resets never update a piece.
- A piece cannot tell a player that something happened out of sight. This keeps
  the rule of [CLIENT_LIGHTING.md](CLIENT_LIGHTING.md) and
  [CLIENT_CELESTIAL.md](CLIENT_CELESTIAL.md) that unseen activity and its timing
  stay secret.
- No map has to be loaded for it. Loaded maps keep all their creatures active
  and loading one recalculates every player's sight, so a larger area must not
  load any.
- Every player shares one copy.

What really stands there reaches the client through MAP2 when the player sees
it, and wins over the piece (Composition).

The desktop client does not use any of this, and its packets do not change, except for
one capability bit it ignores (Discovery).

## Measurements

Measured 2026-12-23 with content 1.42.0 in optimized builds (Ryzen 9 9950X3D, server
alone, other programs running on the machine). The present cost and the comparison of
grids come from a throwaway probe at commit `7151d96fe`. Its cell record had 2 bytes of
structure instead of 4. All else about pieces and areas is measured on the
implementation; `--map_geometry_check` prints it again (see
[README](../README.md)).

### The present cost, per player

The 517 steps of the [`brynknot-v1` walking route](WALKING_ROUTE.md), maps
already loaded:

| | 32 × 32 view | 17 × 17 view |
| --- | --- | --- |
| Sight check after a step, p50 / p95 | 2.8 / 4.5 ms | 0.4 / 1.0 ms |
| Rest of the update, p50 / p95 | 1.5 / 5.1 ms | 0.4 / 4.7 ms |
| Update while standing, p50 / p95 | 0.9 / 1.7 ms | 0.2 / 0.5 ms |
| MAP2 bytes a step, p50 / p95 | 5.7 / 10.0 kB | 2.3 / 4.4 kB |
| Tiles in the view on all levels, p50 | 3920 | 1164 |
| Tiles holding something that is not geometry, p50 / max | 42 / 69 | 7 / 39 |

A tick is 125 ms, so 32 × 32 costs a walking player about 3.5 % of one tick.

### Pieces

Sizes in the probe, by the grid the world is cut into:

| Grid | Pieces | Deflated, whole world | Largest piece |
| --- | --- | --- | --- |
| 8 × 8 | 32,623 | 3.8 MB | 0.6 kB |
| 12 × 12 | 14,509 | 2.6 MB | 1.1 kB |
| 16 × 16 | 14,477 | 2.6 MB | 1.7 kB |
| 24 × 24 | 3,652 | 1.7 MB | 3.0 kB |

There are 3638 maps. 3600 are 24 × 24, six are larger, and the largest is
45 × 47 tiles. **One piece is therefore one whole map.** Smaller pieces cost more
bytes and more bookkeeping and save nothing.

The implementation, over all 3638 maps, all of which are offered:

| One map | p50 | p95 | max | Whole world |
| --- | --- | --- | --- | --- |
| Piece before compression | 0.7 kB | 3.8 kB | 11.0 kB | 4.6 MB |
| Piece, deflated | 0.3 kB | 1.2 kB | 3.4 kB | 1.6 MB |
| Read the file | 0.13 ms | 0.24 ms | 1.0 ms | 0.49 s |
| Read, encode, deflate and digest | 0.19 ms | 0.39 ms | 1.4 ms | 0.75 s |

### An area

Computed for a player on each of the 3638 maps, over all 13 levels:

| Distance from the edge of the player's map | 32 or 48 tiles | 64 tiles |
| --- | --- | --- |
| Maps, p50 / p95 / max | 25 / 66 / 94 | 49 / 110 / 145 |
| Pieces, deflated, p50 / p95 / max | 7 / 44 / 56 kB | 14 / 75 / 88 kB |
| New pieces when crossing into a linked map, p50 / p95 / max | 2.3 / 11.7 / 35 kB | 3.3 / 15.3 / 67 kB |
| The list of maps, sent on each crossing, p50 / p95 / max | 1.3 / 3.4 / 4.8 kB | 2.5 / 5.6 / 7.4 kB |

Entering the game with the largest area costs as many bytes as about 17 steps of
MAP2 today. Crossing into the next map, at least 24 steps apart when walking on,
usually costs about one.

## What a piece holds

An object of the map file is included only when **all** of these hold. Anything
not listed, including any type added later, stays out.

| Rule | Reason |
| --- | --- |
| Its type is in the table below | An allowlist fails closed |
| It cannot be picked up, on any layer but living (6) and system (0) | Items and creatures stay with MAP2 |
| It is not invisible, and not hidden except on the wall layer, where hidden means a roof. Every part of a hidden object is hidden | Invisible and hidden objects are secrets |
| No script decides per viewer whether it is shown (`EVENT_ASK_SHOW`) | The answer depends on the player |

| Type | Examples | In the world |
| --- | --- | --- |
| `FLOOR`, `SHOP_FLOOR` | Ground, floors | about 1.8 million |
| `WALL` | Walls, roofs, windows, fences, wall hangings | about 75,000 |
| `MISC_OBJECT` | Trees, rocks, furniture, carpets, candles | about 150,000 |
| `LIGHT_APPLY`, `LIGHT_SOURCE` | Wall torches, lamps one can see | about 2,200 |
| `DOOR`, `GATE` | Doors, gates, grates | about 1,300 |
| `EXIT` | Stairs, ladders, portals one can see | about 800 |
| `SIGN`, `HOLY_ALTAR`, `SAVEBED` | Signs, altars, beds | about 370 |

Chests and other fixed containers (about 1,700) and levers and switches (about 50)
are left out by decision and appear through MAP2.

*Room light.* Most authored light has no lamp to see: about 4,700 `LIGHT_SOURCE`
objects on the system layer (0), which is never drawn, in 396 maps, 244 of which
have no visible lamp at all. Without them such rooms would be dark outside the MAP2
window and brighten when it reaches them. A piece therefore lists their place,
strength and colour, and nothing else about them. This is a decided exception to the
rule of CLIENT_LIGHTING.md that a source out of sight is known only coarsely. It
covers only objects of that type on that layer, written in the map file, not
creatures, carried or script-made lights, an object with the invisible flag on
another layer, or anything else that glows unseen.

Each layer and sub-layer of a tile keeps one object. Going from the last in the map
file to the first, which is the order MAP2 shows them in, invisible objects,
creatures and things that can be picked up are passed over. The first other object
decides: it is included if it passes the rules, and otherwise the place stays empty,
so that nothing is drawn that a left-out chest or lever covers.

A piece never says:

- that a tile can be walked through although it looks like a wall. About 110 walls
  block sight but not feet, among them secret passages; here they look like any
  other wall;
- where an exit leads, whether it is usable, or whether a door is locked;
- names, texts, scripts, connections, traps, spawn points, sounds or regions.

Two numbers of a tile, base light and support height, are those MAP2 sends for it and
so count floor objects the rules leave out as well. No current map
has a hidden or invisible floor.

The map files are public in `atrinik/content`, so an area discloses nothing a
determined player cannot already look up. The limits here keep the game itself
from pointing it out.

## Which maps

- Starting at the player's own map, tile links are followed in all ten directions.
  Most maps do not write their links down; the loader derives them from the
  coordinates in the file name (`derive_map_filename_tiles()`), and the area uses
  the same links. A link to a file that does not exist is no link. A map belongs to
  the area when its rectangle is less than the granted distance from the rectangle
  of the player's map, on levels -6 to +6 relative to it (the range MAP2 uses). The
  area so changes only when the player's map does.
- Each map is placed once, where the walk along the links reaches it first: the
  player's map, then the maps it links to, then theirs, each map's links in the order
  1 to 10. Three maps in the world have links that contradict each other, so another
  order could put them elsewhere.
- Only maps that come from the map files are offered. Private copies (apartments),
  generated maps, maps created by scripts and the empty ones the server makes up beyond
  the edge of the authored world are not: inside one, the area is empty and the client
  uses MAP2 alone, as today. An ordinary map that links to nothing is an area of one.
- At most 256 maps are offered; the area ends there. The largest in the world has 145.
- Only maps of celestial schema 1 are offered. All current maps are.
- A map whose encoded piece does not fit in one packet is not offered.

### Limits against abuse

- The client names a distance; the server clamps it to 64 tiles. It can never
  name a map, a position or a level.
- It can ask only for pieces the server has offered it.
- The server sends one player at most 16 KiB of pieces per tick, whatever is asked, and
  answers at most 32 waiting ids. A larger piece goes alone in its tick. Pieces also
  wait while 16 KiB or more of earlier packets have not left the server, so that a slow
  connection gets the game first.
- Reading and encoding is limited to 8 maps per tick for the whole server, about
  1.6 ms. Every map is read at most once per server run, so the whole world costs
  about 0.8 s and 5 MB in total.

The corner of the widest view is about 52 tiles away, so 64 covers it with a margin.

## Protocol

### Discovery

The client puts the byte 4 (`CMD_SETUP_ASSET_TRANSPORT`), which has no payload, into
its `SETUP` command. The answer holds the same byte followed by one capability byte.
Bit `0x04` of that byte means "map geometry, format 1"; bits 0x01 and 0x02 belong to
the transport of files.

This needs **no new protocol version**; revision 1085 stays:

- The server answers that subtype only to a client that asked for it. The desktop
  client always asks, and masks the answer to the bits it knows
  (`asset_transport_capabilities` in `client/src/client/asset.c`), so the new bit
  has no effect there. That byte is the only one that changes for it.
  `ASSET_TRANSPORT_CAP_ALL` keeps its present value.
- New commands get the next free numbers. The server sends them only to a client
  that turned the feature on, and a client may send them only after seeing the
  bit. An older server logs and ignores an unknown command.

| Command | Direction | Number |
| --- | --- | --- |
| `MAP_AREA` | client to server | 27 |
| `MAP_AREA` | server to client | 36 |
| `MAP_PIECE` | server to client | 37 |

All of them use the game stream, so their order relative to MAP is fixed and no
new stream kind is needed. Numbers are big-endian, as everywhere in MAP2.

### Client to server: `MAP_AREA`

First byte: action.

| Action | Payload | Meaning |
| --- | --- | --- |
| 0, set | `uint8` distance | 0 turns the feature off, the initial state. 1..255 turns it on; the server uses at most its own maximum |
| 1, get | `uint8` count 1..32, then `uint32` ids | Asks for pieces by the ids of the last `MAP_AREA` |

**Set** is accepted while playing and may be repeated, for example when the player
zooms out. After a "set" with a distance of at least 1 a new `MAP_AREA` comes, even if
the distance stays the same, as described under Server to client. Several sent before
that list are answered together by one for the last of them, so a client does not count
answers. The list names the distance in use: the one asked for, or 64 if that is less.
A "set" 0 before it cancels it. The server sends no `MAP_AREA` for "set" 0; it answers
all waiting ids with status 1 and forgets the list. The setting belongs to the connection:
a client that connects again sends it again.

**Get.** Every id asked for gets exactly one `MAP_PIECE`, except that an id already
waiting is not queued twice and gets one answer. Ids are looked up in the last
`MAP_AREA` the server has sent, when their turn comes. An id that is not in it gets
status 1. That is no fault: the area may have changed while the request was on its way.
At most 256 ids wait per player and are answered in the order asked. Ids beyond that
get status 1 at once. While the feature is off every id gets status 1 at once.

So a client keeps at most 256 ids unanswered, and never asks again at once for an id
that got status 1. If the id is in the newest list the client has, the feature is off:
it stops asking until a new list comes. Otherwise the map has left the area.

A malformed payload (an unknown action, a count of 0 or above 32, missing or extra
bytes) is logged and ignored as a whole: no answer comes. As for other game commands,
sending it before the player is in the game ends the connection.

An operator can withdraw the feature. The capability bit is then clear, "set" counts as
"set" 0, and every id gets status 1. If that happens while a client uses it, waiting ids
get status 1 and no further list comes, nor any other answer to "set". The client can
go on with what it has, shifting it as below, until a MAP packet of type 1 voids it.
From then on it uses MAP2 alone. The capability byte says whether the feature is back;
`SETUP` may be sent again while playing.

### Server to client: `MAP_AREA`

A complete list; it replaces the previous one. Coordinates belong to the
player's map named by the last MAP packet of type 1 or 2 before it. It is sent
after that packet, as soon as every map in it has been read. That is normally the
same tick, and then directly after the MAP packet. On a freshly started server the
largest area takes up to 2.5 seconds, and longer while several players wait, because
the limit is shared. MAP packets of type 0 (same map) and type 3 (continuations) may
come between; the coordinates still belong to the last one of type 1 or 2.
A player who leaves the map before then gets only the list for the new map.

| Field | Type | Meaning |
| --- | --- | --- |
| distance | `uint8` | the distance in use |
| count | `uint16` | 0..256 |
| per map: id | `uint32` | names the piece for "get"; a random number. A map keeps its id in every list of a connection, so a request under way stays valid while the map is listed. Another connection may see other ids |
| x, y | `int16` each | the map's tile (0, 0) in tiles of the player's map |
| level | `int8` | -6..6 relative to the player's map |
| sky | `uint8` | 1 open, 2 a map is linked above, 3 sealed |
| seams | `uint32` | two bits for each of the ten links, link 1 in the lowest: 0 no link, 1 light does not cross, 2 light crosses if the other side says so too |
| slot | `uint8` | `CELESTIAL` profile slot, or 255 |
| size | `uint32` | bytes of the piece before compression, at most 262,144 |
| digest | 32 bytes | SHA-256 of the piece before compression |

Link numbers: 1 north, 2 east, 3 south, 4 west, 5 north-east, 6 south-east,
7 south-west, 8 north-west, 9 up, 10 down.

The player's own map is first, at (0, 0) on level 0, unless the list is empty. The order
of the rest is the order of placement, so nearer maps tend to come first; a client may
ask for pieces in any order.

After a MAP packet of type 2 and until the next `MAP_AREA`, a client can keep using
the old list by shifting it. In old coordinates the new map's origin is the player's
old tile plus the packet's x and y offsets minus the player's new tile; subtract it
from every x and y. Subtract the packet's depth offset from every level and drop
entries outside -6..6. After type 1 the old list and everything last seen are void.
The server sends a list for every such change, even an empty one.

### Server to client: `MAP_PIECE`

| Field | Type | Meaning |
| --- | --- | --- |
| id | `uint32` | as requested |
| status | `uint8` | 0 a piece follows, 1 not offered |
| body | to the end | zlib stream of the piece, only for status 0 |

A client checks size and digest after unpacking and may keep the unpacked piece
under its digest for as long as it likes, also between visits. There is no other
version: the same bytes always decode the same way. Face and animation ids are
the server's current ones, so a kept piece must be interpreted with the current
`bmaps` and `anims`, and pictures derived from it must not be cached under its
digest. When a release renumbers the faces, the digests change by themselves.

### The piece

| Field | Type | Meaning |
| --- | --- | --- |
| format | `uint8` | 1 |
| width, height | `uint8` each | tiles |
| objects | `uint16` | number of object records |
| room lights | `uint16` | number of room light records |
| cells | `uint16` | number of cell records, at least 1 |
| object records | | below |
| room light records | 7 bytes each | x, y (`uint8` each), then an emitter as in the object record |
| cell records | | below |
| tiles | width × height indexes into the cell records | row by row, x fastest; `uint8` each if there are at most 256 cell records, else `uint16` |

**Object record.** The meaning of each value is that of the MAP2 layer field of
the same name.

| Field | Type | Present | When absent |
| --- | --- | --- | --- |
| flags | `uint8` | always | |
| kind | `uint8` | always | |
| face id | `uint16` | flag 0x01 clear; 0 for a part that draws nothing | an animation follows |
| animation id, speed, facing, animation flags | `uint16`, 3 × `uint8` | flag 0x01 | a still face |
| height z | `int16` | flag 0x02 | 0 |
| align | `int16` | flag 0x04 | 0 |
| part (shape and number) | `uint8` | flag 0x08 | 0, a single tile |
| alpha | `uint8` | flag 0x10 | opaque |
| rotation | `int16` | flag 0x20 | 0 |
| zoom x, y | `uint16` each, percent; 0 means 100 | flag 0x40 | 100 |
| emitter: radius, flags, red, green, blue | `int8`, 4 × `uint8` | flag 0x80 | no light |
| direction | `uint8` | kind bit 8 | |

Facing is a direction plus 1, as in MAP2; the last field is the direction itself, as in
the table of sides below. The state byte that MAP2 adds to some animations does not
occur here.

| Kind bit | Meaning |
| --- | --- |
| 1 | door or gate, drawn closed or open as authored |
| 2 | roof |
| 4 | drawn twice (MAP2 "double") |
| 8 | shown only from some sides: the client applies the viewer rule below |
| 16 | an object of type `EXIT`. Unlike MAP2's exit flag it does not say that the exit can be used, and a few look like scenery, so a client must not highlight exits by it; it serves rule 2 of Composition |
| 32..128 | reserved, zero |

A multi-part object carries its picture on its head only: the lowest part number it has,
normally 0. The head is always in the piece of the map that holds the object. Its other
parts are present with face 0, except those that fall on a neighbouring map, which are
left out. (The game does not place an object that reaches over an edge without a
neighbour. A piece would show it; no current map has one.) The part byte holds the shape
in its high and the part number in its low four bits. Parts are numbered row by row, x
fastest, so part `n` of a shape `w` wide lies at `(n mod w, n div w)` from part 0:

| Shape | 1 | 2 | 3 | 4 | 5 | 6 | 15 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Tiles, x × y | 1 × 2 | 2 × 1 | 2 × 2 | 2 × 3 | 3 × 2 | 3 × 3 | 4 × 4 |

Shapes 7 to 14 are unused. Two pillar ruins use only some part
numbers of theirs: 1, 3, 5 of shape 4, and 3, 4, 5 of shape 5. Their head is not part 0.

*Shown only from some sides.* Wall hangings are drawn only while the viewer stands
on the right side of them. The server decides this for MAP2
(`map2_direction_shown()`); for pieces the client does. With `dx` and `dy` the
tile's position minus the player's:

| Direction | Shown when |
| --- | --- |
| 1 or 5 (north, south) | `dx <= 0` and `dy <= 0`, or `dx > 0` and `dy < 0` |
| 3 or 7 (east, west) | `dx <= 0` and `dy <= 0`, or `dx < 0` and `dy > 0` |
| any other | `dx <= 0` and `dy <= 0` |

**Cell record.**

| Field | Type | Meaning |
| --- | --- | --- |
| count | `uint8` | layer entries, 0..49 |
| structure | `uint32` | bits 0..17 of the closure value of CLIENT_CELESTIAL.md, for all objects of the tile in the piece; other bits zero. Bit 15 is always set, also on a tile without entries |
| occluder | 5 bytes | as `MAP2_FLAG_EXT_OCCLUDER`, with bits 8..13 (faces closed for this viewer) always zero |
| base light | `int16` | signed Q4.11, as MAP2's scalar light of a tile |
| support height | `int16` | as MAP2's |
| entries | count × (`uint8` layer index, `uint16` object record) | layer index as in MAP2: 7 × sub-layer + layer - 1, strictly increasing |

A tile without entries is empty: one sees through it to the level below.

Decoders reject a piece with any index, count, reserved bit or length out of
range, or with trailing bytes, and then behave as if it had not been offered.

## What this needs from MAP2

A client needs a working MAP2 decoder. Its layout is defined in `libatrinik/socket.h`
(`MAP2_...`) and `libatrinik/map_protocol.h`, its light fields in
[CLIENT_LIGHTING.md](CLIENT_LIGHTING.md), and what is remembered or cleared in
[MAP_RENDERING.md](MAP_RENDERING.md). The terms used here:

- The first byte of a MAP packet is its type: 0 same map, 1 new map, 2 linked map with
  offsets, 3 continuation of the packet before.
- MAP2 describes a window of w × h cells on several levels around the player. Cell
  (ax, ay) on a level is the tile (player x + ax - floor(w / 2), player y + ay -
  floor(h / 2)) in tiles of the player's map. The level is counted like that of
  `MAP_AREA`. So the tile of a piece is that position minus the x and y of its map.
- A layer entry has the layer index 7 × sub-layer + layer - 1. The value 255 instead
  says that the layer named by the next byte is now empty.
- Each cell record begins with a `uint16` mask: ax in bits 11..15, ay in bits 6..10.
  Bit 0x02 is "clear", and the record ends there; with bit 0x10 as well it is a *hard
  clear*, without it a *soft clear*. Bit 0x20 says that a fog byte follows. It is sent
  only when the fog is not what the client knows.
- Either clear sets the cell's fog to 1, and a cell new to the window starts with fog 1.
  Later records for such a cell, even in the same packet, may carry only light or
  support height, without layers and without a fog byte. The cell stays out of sight
  until a fog byte of 0 comes. In general a cell keeps its fog and the layers a record
  does not name.

## Composition

How a client combines a piece with MAP2. These rules are part of the contract:
they make the authored piece correct.

1. **MAP2 wins where it is present.** A layer entry of MAP2 replaces the piece's
   entry with the same tile and layer index.
2. **A tile in sight is as MAP2 says.** For a tile whose MAP2 record is live (fog
   0), the piece's entries for floor, floor mask and wall (layers 1, 2 and 5) that
   MAP2 does not list are absent: the wall was torn down, the door is gone. For the
   other layers, a missing entry leaves the piece's decoration in place, because
   MAP2 also withholds them for darkness. A missing exit (kind bit 16) also stays,
   on any layer: MAP2 withholds exits under cover even in a record with fog 0. An
   exit that a script removed therefore stays drawn, a known limit.
3. **Out of sight, only structure is remembered.** On a soft clear the client keeps
   what it last saw on layers 1, 2 and 5, including that an entry other than an exit
   was absent, and drops everything else MAP2 had put there: creatures, items,
   effects, and entries on the other layers. There it shows the piece again. The
   same holds for a tile that leaves the MAP2 window.
4. **Fog 1 withholds.** A record with fog 1 describes a tile not seen into, for
   example a room under its roof. Entries it carries win as usual. A layer it clears
   or does not list is withheld, not absent: the client keeps what it last saw in
   sight on layers 1, 2 and 5 and shows the piece on the others.
5. **A hard clear forgets.** The client drops everything last seen on the tile and
   shows the piece. MAP2 sends it for tiles cut away by the camera, where the piece
   is right. Two other cases are known limits: on levels below the player every loss of
   sight is a hard clear, so an opened door there shows as authored again; and a tile in
   sight that has become completely empty gets one too, so a removed floor or wall that
   leaves nothing at all still shows.
6. **One picture per object.** MAP2 carries a multi-part picture on the first part
   the viewer sees, a piece on the head. Entries with the same shape and picture
   whose part numbers give the same position for part 0, whether or not the object has
   that part, are one object.
7. **Explored tiles** are those MAP2 has shown live. Nothing in this protocol says
   which other tiles the player should not see yet; keeping unexplored rooms dark
   and hiding levels above a covered player is the client's presentation.

## Light

The client has steady input for the whole area:

| Part | From |
| --- | --- |
| Environment | base light of the piece; of MAP2 where it was sent |
| Fixed lamps | emitters of the piece, by the rules for sent emitters in CLIENT_LIGHTING.md; the MAP2 entry of the same lamp replaces them |
| What blocks light | occluders and structure of the pieces; for a tile in sight MAP2's, but only the parts below |
| Room lights | the piece's list |
| Sun, moon and sky | the slot of each map and the shared model of CLIENT_CELESTIAL.md |
| Creatures' and carried lights | MAP2 only |
| Coarse local light | MAP2 only. It already includes the lamps nearby, so use the stronger of it and the client's own result, never the sum |

For a player with the feature on, the profiles of the maps in the area join those of
the maps MAP2 shows, in every `CELESTIAL` from then on. `CELESTIAL` and
`CELESTIAL_STRUCTURE` stay one publication directly before a MAP packet, as
CLIENT_CELESTIAL.md requires. When an area needs a new slot, that publication goes
out with the next MAP packet and `MAP_AREA` after it. A slot keeps its number and
meaning while the client's current list names it. Other players' packets stay byte
for byte the same.

From a live MAP2 occluder take only bits 0..3 and the two attenuation fields, and
from `CELESTIAL_STRUCTURE` only bits 0..14. Their other bits describe the edge of the
viewer's window: MAP2 closes every face towards a tile that is not in view. Used here
they would bring back shadows that move with each step.

Within a map light crosses freely between tiles, except where occluders stop it.
Between two maps light crosses only when both sides say so and their slots are
equal. Between a tile and the one above it, bit 16 of the lower tile's structure
must also be set, in either direction. A map marked "linked above" whose upper map
is not in the area has no sky.

A lamp a player put out far away still shines in the client until somebody sees
it. This is the same choice as for doors.

## Server

- `map_geometry.c` owns a store with one entry per map file: size, links, seams,
  sky, compressed piece, digest. Entries are made when an area first needs them
  and kept until the server stops. Maps that cannot be read are remembered as not
  offered.
- The builder uses the object loader in its `MAP_STYLE` mode, which skips type
  initialisation: the normal mode would register every beacon a second time. The
  matching clean-up is skipped too. `object_destroy()` always runs it, and would
  take the beacon of the loaded map out of the global table, so objects that were
  only read are freed by `object_destroy_authored()`.
- `map_read_authored()` reads a file into a private map structure marked
  `authored_copy`. It is in no list, linked to no other map and freed as soon as the
  piece is encoded. The mark makes the header reader skip what would tell the
  running game: map registration, looking up linked maps, and marking cached sight and
  light as out of date. Stacking objects, structure, base light and support height
  use the same code as for a running map, so the two cannot drift apart.
- Profile inputs are evaluated by region instead of by loaded map.
- The loader is not thread-safe, so this happens on the server thread under the
  limit above.
- `map_area_collect()` follows the links. `draw_client_map()` prepares the area before
  the MAP packet, so that new profiles are in the `CELESTIAL` before it, and sends the
  list after it. `map_area_service()` answers requests at the end of each tick.
- A player with the feature on holds the current list and a queue of requested ids:
  under 4 KiB. While a list waits to be sent, up to 6 KiB more.
- The `stats` command has a "Map geometry" line: pieces read with total and longest
  time, lists and pieces sent with their bytes, and requests refused.
- `map_area = false` in `server.cfg` turns the capability bit off, so an operator can
  withdraw the feature without a release.

### Cost

Measured on the implementation, with a client that keeps pieces and asks for 64 tiles,
on the 517 steps of the walking route. It crosses into another map 36 times:

| | 32 × 32 view | 17 × 17 view |
| --- | --- | --- |
| Update after a step or while standing, p50 without / with the feature | 1.15 / 1.19 ms | 0.38 / 0.37 ms |
| The same, p95 | 2.1 / 2.4 ms | 0.9 / 1.0 ms |
| Longest answer to requests in a tick | 0.4 ms | 0.6 ms |
| MAP packets of the whole walk | 2,171 kB | 1,036 kB |
| Lists, together | 190 kB, about 5.3 kB each | the same |
| Pieces, together | 112 kB, 164 pieces | the same |

One run each, on a machine that was busy with other things, so these small differences
mean little. Finding the area takes 0.016 ms (p50) and at most 0.1 ms on any map, once
its maps have been read. Reading a map took 0.4 ms on average on this route, for at
most 8 maps a tick.

| | Before | With geometry offered | After step 4 |
| --- | --- | --- | --- |
| Server time for a step, 32 × 32, p50 | 4.3 ms | the same, plus well under 0.1 ms when crossing into another map | under 1 ms, to be measured |
| Bytes a step, p50 | 5.7 kB | the same, plus about 0.6 kB on average, most of it lists | to be measured |
| Memory | | about 5 MB for the world, 4 KiB a player | the same |

So this step costs almost nothing, and saves nothing yet.

## Later: sight only for what is not geometry (step 4)

For a player with geometry on, MAP2 needs to say only what differs from it. Today
the sight check covers about 3900 tiles for a step, while about 42 hold something
else. In the probe, testing just those 42 with the existing exact check took
0.02 ms (p50) and 0.17 ms (p99) instead of 2.8 ms.

1. Each loaded tile keeps a mark "holds something not in the piece": a creature,
   an item, an effect, an opened door, a removed wall. It is maintained where
   objects are inserted, removed or changed.
2. For each marked tile in the window the server asks the present question, sight
   and camera together (`los_player_can_see_cell()`), and additionally whether the
   tile is inside the circle.
3. MAP2 sends these tiles only.

What must hold:

- **Nobody is seen who is not seen today.** The test is the present one on fewer
  tiles, with the circle on top. A test compares both on every step of the walking
  route.
- **Targeting follows what was sent.** `target_player_authorized()` keeps asking
  whether this creature was published to this player and is still perceived.
  Automatic targeting, spells and arrows use it, so they follow without a rule of
  their own.
- **Darkness, invisibility and scripts** keep deciding per object as now.
- The desktop client keeps the present path.

The size of the circle, how "seen" is reported for tiles that are now left out
(for exploration and for rule 2 above), and the exact packet belong to that step's
own design.

## Rejected alternatives

| Alternative | Why not |
| --- | --- |
| Live pieces with a version, sent again when a door opens | Tells players about activity they cannot see; needs hooks in every map change; every open door invalidates a piece for everyone |
| Live pieces, but only for loaded maps | A piece would show whether another player is near |
| Pieces of 8 or 16 tiles | More bytes and more bookkeeping, see above |
| A new QUIC stream kind like face batches | Useful for large transfers. An area is at most 100 kB, and the game stream gives ordering for free and works through the web gateway unchanged |
| The whole world as one download | Simple and only 1.6 MB, but every browser would fetch it again after each content release, and the requirement is the area around the player |
| Building all pieces when the server starts | Also possible (0.8 s). Building on demand keeps test servers fast and needs only a small limit |

## Tests

- **Every map of the content release** (`server-map-geometry`, an offline mode like the
  content benchmark):
  build each piece, decode it, and compare it with a freshly loaded map: the same
  top object per layer after the rules, occluder, structure, base light and support
  height. Any object in a piece that breaks a rule fails the test.
- Placement (also in `server-map-geometry`): for every map, sampled tiles of a 32 × 32
  view on all levels resolve through `spatial_resolve()` to the map and tile the area
  gives.
- Unit fixtures: door, gate, roof, invisible wall, hidden floor object, item,
  creature, scripted visibility, secret passage, room light on layer 0, exit under
  cover, multi-part object at a map edge, oversized and unreadable map.
- Privacy: opening a door, removing a wall, putting out a lamp, resetting and
  unloading a map change neither digest nor area.
- Building an area changes no map's residency, no sight or light epoch and no
  global table; the beacon of a loaded map is still found afterwards.
- Protocol (`tests/unit/server/map_area.c`): exact bytes, truncated, oversized and
  unknown requests, ids never offered, unsent pieces after an area change, a full
  queue, the 16 KiB and 8-map limits, two players sharing the latter, leaving a map
  before its area is read, off and on again, a second connection, the operator's
  setting, and profiles of maps the view does not show.
- Desktop client: packets on the walking route are byte for byte the same; its
  capability mask is unchanged. (Compared by hand with a probe that is not in the
  repository.)
- The measurements above, repeated on the real implementation.

## Pull requests

1. **Store and format** (implemented). No protocol and no change for players.
   - `map_read_authored()`: a map file without side effects.
   - `map_geometry.c`: the rules, with the one function that says whether an object is
     geometry (`map_geometry_choose()`), encoder, compression, digest and store.
   - `map_geometry_check.c`: a strict decoder and `--map_geometry_check`, which compares
     every map's piece with the loaded map and measures it. All 3638 maps pass.
   - The desktop client's packets on the walking route were compared before and after,
     with creatures acting and a fixed random seed: all 5,433 packets of the 17 × 17
     view and all 5,467 of the 32 × 32 view are identical.
2. **Protocol** (implemented). Capability bit, commands, area, limits, celestial slots,
   setting and metrics. After its release a client can use it.
   - `--map_geometry_check` compares the area of all 3638 maps with the links the game
     follows, at 228,000 tiles.
   - Without the feature, all 5,433 packets of the 17 × 17 view and all 5,467 of the
     32 × 32 view on the walking route are identical to those before.
   - The desktop client built without these changes walked 160 steps over 7 maps on
     this server, and logged the same as on the server without them.
3. **Step 4**, with a design of its own first.
