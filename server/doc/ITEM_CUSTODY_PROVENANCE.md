# Item custody provenance

Custody provenance is private server state. It is never included in normal item
packets or player-facing UI. Operators with the existing command permission can
inspect an item in their inventory with `/custody <item>`.

Each observed item lineage has a random persistent `item:` identifier, a first
acquirer, and its most recent relinquisher. A character has an account-scoped,
random persistent actor identifier; this survives character renames and makes a
later character with the same name distinct. The actor identifier is created
only by server code and is not an object key/value or content-script field.

## Semantic boundaries

The first acquirer is set once as part of a successful acquisition into player
custody. The relinquisher is set in the same logical transaction as a successful
ground drop, external transfer, shop return, or sale. Each semantic producer
syncs its journal intent after veto/capacity checks but before split, merge,
insertion, or destruction; provenance changes with the surviving object and the
terminal commit follows. Vetoed pickup/drop events do not reach this boundary.
The private gameplay journal therefore records one committed `item` transaction
for each observed acquisition, relinquishment, transfer, or sale, keyed by the
persistent lineage.

Movement between a player's inventory, open containers, or nested containers is
not a custody transfer. A container and all of its contents retain their own
records when it moves. A partial stack receives an exact quantity slice of its
lineage segments on split/copy. Equivalent gameplay objects merge even when
their hidden custody fields differ: the server combines their bounded,
deterministic quantity-bearing segments instead of making audit metadata
fragment the inventory. The private `custody_provenance` save field uses
`lineage@quantity|lineage@quantity` and retains up to eight distinct segments.
When a merge or quantity increase brings more lineages together, the seven
largest segments are kept (equal quantities in lineage order) and the rest,
`legacy:unknown` included, fold into one `custody:aggregate` segment. The total
quantity is unchanged and the bound never splits a stack. A folded lineage is
no longer named by the saved stack; its committed acquisition and transfer
records stay in the gameplay journal. The custody fields refuse a merge only
for malformed or arithmetically overflowing provenance and for the pending
currency tags below. Legacy objects with
only `custody_lineage` are treated as one segment covering their current
quantity. An otherwise untracked object merged with a tracked object is
represented as `legacy:unknown`, preserving the quantity without inventing a
historical lineage. Stacks that an older server saved apart because their
lineages did not fit the bound merge at the next normal merge point, including
when the character or container holding them is loaded.

A stack's count is authoritative over its segments. Some writers change the
count without the segments (coin payments and bank deposits, script count
adjustments, and stacks an older server saved after refusing a ninth lineage),
so saved segments can cover fewer or more items than the stack. Every segment
update (a split, decrease or merge, or an item count adjustment through
`object_set_nrof_reason()`) first reconciles the segments with the count,
before the count changes: a shortfall becomes `legacy:unknown` (folded by the
same bound) and an excess comes off the end of the lineage-ordered list, the
same way a decrease takes quantity. Partial pickups, drops and sales therefore
move exactly the requested quantity. The saved string is corrected the next
time the stack's segments change, so `/custody` can show an unreconciled string
until then.

Currency outputs tagged with `currency:<transaction>` remain merge barriers
until the journal transaction retires the tag. This keeps ambiguous or
restart-reconciled outputs discoverable by their transaction lineage; once
settled, the normal segment merge rules apply. Coins delivered to the floor
because the player cannot carry them are flagged unique so the map's
unique-object component keeps them. Coins use that flag only as a map's
top-level objects, so coins inserted into any inventory or container drop it,
including coins loaded from a save, and stack with other coins once any pending
currency tag is retired.

Objects with no provenance are legacy/unknown. A new observed semantic transfer
assigns a lineage, but never invents a historical acquirer: `first` is set only
when the action actually acquires player custody. Direct trusted persisted
grants use `object_insert_into_reason()` (or the corresponding Python method)
with a bounded semantic reason; starting gear, treasure, quest objectives, and
script grants follow this path. Trusted removals and non-routine destruction use
`object_remove_reason()`. Unpaid shop pickup/return and purely internal
same-player reordering do not masquerade as custody transfer. Destroyed items
retain their final journal evidence but have no new owner.

The runtime object tag and combat/effect owner fields remain unrelated to this
feature. Map and player serialization persist custody fields verbatim; old
records simply omit them and remain unknown. Migration deliberately performs no
backfill because there is no trustworthy historical source. Journal lineage and
transaction IDs remain the stable operator correlation keys, while `/custody`
exposes the private segment string for contributor debugging.
