/* Copyright 2026 The Atrinik Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <global.h>
#include <object.h>
#include <celestial_structure.h>
#include <spatial.h>

#define SPATIAL_GRAPH_LIMIT 65536U
#define SPATIAL_COORD_LIMIT 1048576

typedef struct spatial_node {
    mapstruct *map;
    int offset[3];
    unsigned depth;
    bool relevant;
} spatial_node;

static spatial_observer active_observer;
static bool autoload_enabled;
/* Loads remaining for the current view pass, shared by all views of a tick. */
static unsigned *view_budget;
/* The current view pass skipped a load it needed for lack of budget. */
static bool view_wanted;
static long view_budget_tick = -1;
static unsigned tick_budget;
/* First-in, first-out queue numbers for views waiting on loads. */
static unsigned long wait_sequence, admitted_wait, oldest_wait;

typedef struct view_map {
    mapstruct *map;
    int x, y;
} view_map;
static view_map view_maps[SPATIAL_VIEW_AUTOLOAD_MAPS];
static struct {
    const mapstruct *map;
    unsigned long generation;
} view_index[SPATIAL_VIEW_AUTOLOAD_MAPS * 2];
static unsigned long view_generation;
static bool view_active;

bool spatial_observer_active(void) {
    return active_observer.visit != NULL;
}

spatial_observer spatial_observer_exchange(spatial_observer observer) {
    spatial_observer previous = active_observer;
    active_observer = observer;
    return previous;
}

bool spatial_autoload_exchange(bool enabled) {
    bool previous = autoload_enabled;
    autoload_enabled = enabled;
    return previous;
}

/* Load and link one tiled neighbor on demand, as get_map_from_tiled() did for
 * pre-3D map views. Loading stays disabled while the neighbor loads, so its
 * lighting, objects and scripts see only resident maps and cannot chain into
 * further loads. The caller's budget bounds the loads of a single resolution.
 * Each attempt spends budget because a failed load costs the same disk work;
 * a failed seam then waits before retrying so later seams make progress. */
static void autoload(mapstruct *map, int direction, unsigned *budget) {
    if (budget == NULL || !autoload_enabled || map->tile_path[direction] == NULL ||
        map->tile_autoload_retry[direction] > pticks) {
        return;
    }
    mapstruct *other = map->tile_map[direction];
    if (other != NULL && other->in_memory == MAP_IN_MEMORY) {
        return;
    }
    if (*budget == 0 || (view_budget != NULL && *view_budget == 0)) {
        view_wanted = true;
        return;
    }
    (*budget)--;
    if (view_budget != NULL) {
        (*view_budget)--;
    }
    autoload_enabled = false;
    mapstruct *loaded = get_map_from_tiled(map, direction);
    autoload_enabled = true;
    map->tile_autoload_retry[direction] =
        loaded == NULL ? pticks + SPATIAL_AUTOLOAD_RETRY_TICKS : 0;
}

/* Record a map overlapping the view once; false when already visited. */
static bool view_map_add(mapstruct *map, int x, int y, size_t *count) {
    size_t mask = arraysize(view_index) - 1;
    size_t slot = ((uintptr_t)map >> 4) & mask;
    while (view_index[slot].generation == view_generation) {
        if (view_index[slot].map == map) {
            return false;
        }
        slot = (slot + 1) & mask;
    }
    if (*count == SPATIAL_VIEW_AUTOLOAD_MAPS) {
        return false;
    }
    view_index[slot].map = map;
    view_index[slot].generation = view_generation;
    view_maps[*count] = (view_map){.map = map, .x = x, .y = y};
    (*count)++;
    return true;
}

void spatial_autoload_view(mapstruct *origin, int min_x, int min_y, int max_x, int max_y,
                           unsigned long *wait) {
    if (view_active || origin == NULL || origin->in_memory != MAP_IN_MEMORY ||
        wait == NULL || min_x > max_x || min_y > max_y) {
        return;
    }
    if (view_budget_tick != pticks) {
        view_budget_tick = pticks;
        tick_budget = SPATIAL_TICK_AUTOLOAD_BUDGET;
        admitted_wait = oldest_wait;
        oldest_wait = 0;
    }
    /* Once a view had to wait, only the longest waiter may load, so a viewer
     * drawn early in every tick cannot starve the ones drawn after it. */
    bool admitted = admitted_wait == 0 || (*wait != 0 && *wait <= admitted_wait);
    unsigned none = 0, before = tick_budget, budget = UINT_MAX;

    /* Walk tiled links directly: this runs on every view update, so it must
     * cost only link checks once everything is resident. Starting from the
     * viewer's map, visit every map overlapping the view rectangle at its
     * offset from the origin and load each one's vertical stack, the viewer's
     * own column first, upward before downward. A neighbor's extent is known
     * only once it is resident; one that misses the rectangle is not walked. */
    static const int sx[TILED_UP] = {0, 1, 0, -1, 1, 1, -1, -1};
    static const int sy[TILED_UP] = {-1, 0, 1, 0, -1, 1, 1, -1};
    view_active = true;
    view_generation++;
    size_t count = 0;
    (void)view_map_add(origin, 0, 0, &count);
    unsigned *previous_budget = view_budget;
    view_budget = admitted ? &tick_budget : &none;
    view_wanted = false;
    bool previous = spatial_autoload_exchange(true);
    for (size_t i = 0; i < count && !view_wanted; i++) {
        mapstruct *base = view_maps[i].map;
        int base_x = view_maps[i].x, base_y = view_maps[i].y;
        for (int direction = TILED_UP; direction <= TILED_DOWN; direction++) {
            int levels = direction == TILED_UP ? SPATIAL_STACK_LEVELS - 1 : MAP2_MAX_DEPTH;
            mapstruct *map = base;
            for (int depth = 0; depth < levels; depth++) {
                autoload(map, direction, &budget);
                map = map->tile_map[direction];
                if (map == NULL || map->in_memory != MAP_IN_MEMORY) {
                    break;
                }
            }
        }
        for (int direction = 0; direction < TILED_UP; direction++) {
            if ((sx[direction] < 0 && min_x >= base_x) ||
                (sx[direction] > 0 && max_x < base_x + MAP_WIDTH(base)) ||
                (sy[direction] < 0 && min_y >= base_y) ||
                (sy[direction] > 0 && max_y < base_y + MAP_HEIGHT(base))) {
                continue;
            }
            autoload(base, direction, &budget);
            mapstruct *next = base->tile_map[direction];
            if (next == NULL || next->in_memory != MAP_IN_MEMORY) {
                continue;
            }
            int next_x = base_x + (sx[direction] < 0 ? -MAP_WIDTH(next) :
                                   sx[direction] > 0 ? MAP_WIDTH(base) : 0);
            int next_y = base_y + (sy[direction] < 0 ? -MAP_HEIGHT(next) :
                                   sy[direction] > 0 ? MAP_HEIGHT(base) : 0);
            if (next_x > max_x || next_x + MAP_WIDTH(next) <= min_x ||
                next_y > max_y || next_y + MAP_HEIGHT(next) <= min_y) {
                continue;
            }
            (void)view_map_add(next, next_x, next_y, &count);
        }
    }
    (void)spatial_autoload_exchange(previous);
    view_budget = previous_budget;
    view_active = false;

    if (!view_wanted) {
        *wait = 0;
        return;
    }
    /* A view that loaded and still needs more rejoins at the back. */
    if (*wait == 0 || tick_budget != before) {
        *wait = ++wait_sequence;
    }
    if (oldest_wait == 0 || *wait < oldest_wait) {
        oldest_wait = *wait;
    }
}

static bool resident(const mapstruct *map) {
    if (map != NULL && active_observer.visit != NULL) {
        active_observer.visit(map, active_observer.context);
    }
    return map != NULL && map->in_memory == MAP_IN_MEMORY &&
           map->spaces != NULL && MAP_WIDTH(map) > 0 && MAP_HEIGHT(map) > 0;
}

/* Identity transforms on vertical links are meaningful only for a complete,
 * reciprocal, equal-sized, finite stack. Pointer identity catches cycles even
 * when paths are absent (e.g. isolated generated/test maps). */
static bool stack_valid(mapstruct *map) {
    mapstruct *seen[SPATIAL_STACK_LEVELS];
    unsigned count = 1;
    seen[0] = map;
    for (int direction = TILED_UP; direction <= TILED_DOWN; direction++) {
        mapstruct *current = map;
        while (current->tile_map[direction] != NULL) {
            mapstruct *next = current->tile_map[direction];
            if (!resident(next) || next->tile_map[map_tiled_reverse[direction]] != current ||
                MAP_WIDTH(next) != MAP_WIDTH(current) ||
                MAP_HEIGHT(next) != MAP_HEIGHT(current) || count == SPATIAL_STACK_LEVELS) {
                return false;
            }
            for (unsigned i = 0; i < count; i++) {
                if (seen[i] == next) {
                    return false;
                }
            }
            seen[count++] = next;
            current = next;
        }
    }
    return true;
}

static bool neighbor(const spatial_node *node, int direction, spatial_node *next) {
    mapstruct *map = node->map;
    mapstruct *other = map->tile_map[direction];
    if (!resident(other) || other->tile_map[map_tiled_reverse[direction]] != map) {
        return false;
    }
    *next = *node;
    next->map = other;
    next->depth++;
    static const int sx[TILED_NUM] = {0,1,0,-1,1,1,-1,-1,0,0};
    static const int sy[TILED_NUM] = {-1,0,1,0,-1,1,1,-1,0,0};
    next->offset[0] += sx[direction] < 0 ? -MAP_WIDTH(other) :
                       sx[direction] > 0 ? MAP_WIDTH(map) : 0;
    next->offset[1] += sy[direction] < 0 ? -MAP_HEIGHT(other) :
                       sy[direction] > 0 ? MAP_HEIGHT(map) : 0;
    next->offset[2] += direction == TILED_UP ? 1 : direction == TILED_DOWN ? -1 : 0;
    if (direction >= TILED_UP &&
        (MAP_WIDTH(map) != MAP_WIDTH(other) || MAP_HEIGHT(map) != MAP_HEIGHT(other))) {
        return false;
    }
    return abs(next->offset[0]) <= SPATIAL_COORD_LIMIT &&
           abs(next->offset[1]) <= SPATIAL_COORD_LIMIT &&
           abs(next->offset[2]) < SPATIAL_STACK_LEVELS;
}

/* A direct tiled edge must agree with the local two-edge routes between the
 * same identities. In particular NE cannot override disagreeing N,E geometry.
 * Only complete alternatives consult stack validity: a malformed unrelated
 * branch cannot reject a sound edge. All consulted intermediates pass through
 * resident(), including failed dependencies reported to the observer. */
static bool local_alternatives_valid(const spatial_node *source,
                                     const spatial_node *destination) {
    for (int first = 0; first < TILED_NUM; first++) {
        mapstruct *middle = source->map->tile_map[first];
        if (!resident(middle)) {
            continue;
        }
        for (int second = 0; second < TILED_NUM; second++) {
            if (middle->tile_map[second] != destination->map) {
                continue;
            }
            spatial_node intermediate, alternative;
            if (!neighbor(source, first, &intermediate) || !stack_valid(middle) ||
                !neighbor(&intermediate, second, &alternative) ||
                memcmp(alternative.offset, destination->offset,
                       sizeof(alternative.offset)) != 0) {
                return false;
            }
        }
    }
    return true;
}

/* Coordinate-directed search considers both orders of a vertical/horizontal
 * seam. Every visited identity must have one transform. Unlike recursive map
 * lookup this bounds cycles. A coordinate search with a budget loads only the
 * seams it follows toward the requested cell; a target search never loads. */
static bool resolve_search(mapstruct *origin, int x, int y, int z,
                           mapstruct *target, spatial_node *result, unsigned *budget) {
    if (!resident(origin) || !stack_valid(origin) ||
        z <= -SPATIAL_STACK_LEVELS || z >= SPATIAL_STACK_LEVELS ||
        x < -SPATIAL_COORD_LIMIT || x > SPATIAL_COORD_LIMIT ||
        y < -SPATIAL_COORD_LIMIT || y > SPATIAL_COORD_LIMIT) {
        return false;
    }
    spatial_node local_nodes[32];
    size_t local_index[64] = {0};
    size_t capacity = 32, count = 1, index_capacity = 64;
    spatial_node *nodes = local_nodes;
    size_t *index = local_index;
    size_t origin_slot = ((uintptr_t)origin >> 4) & (index_capacity - 1);
    index[origin_slot] = 1;
    nodes[0] = (spatial_node){.map = origin};
    bool found = false, valid = true;
    unsigned target_depth = SPATIAL_GRAPH_LIMIT;
    for (size_t cursor = 0; cursor < count && valid; cursor++) {
        spatial_node node = nodes[cursor];
        if (target != NULL && node.depth >= target_depth) {
            continue;
        }
        int rx = x - node.offset[0], ry = y - node.offset[1];
        bool contains = rx >= 0 && ry >= 0 && rx < MAP_WIDTH(node.map) &&
                        ry < MAP_HEIGHT(node.map) && z == node.offset[2];
        if ((target != NULL && node.map == target) || (target == NULL && contains)) {
            if (found && (result->map != node.map ||
                          memcmp(result->offset, node.offset, sizeof(node.offset)) != 0)) {
                valid = false;
                break;
            }
            *result = node;
            found = true;
        }
        int horizontal = -1;
        if (rx < 0) {
            horizontal = ry < 0 ? TILED_NORTHWEST :
                         ry >= MAP_HEIGHT(node.map) ? TILED_SOUTHWEST : TILED_WEST;
        } else if (rx >= MAP_WIDTH(node.map)) {
            horizontal = ry < 0 ? TILED_NORTHEAST :
                         ry >= MAP_HEIGHT(node.map) ? TILED_SOUTHEAST : TILED_EAST;
        } else if (ry < 0) {
            horizontal = TILED_NORTH;
        } else if (ry >= MAP_HEIGHT(node.map)) {
            horizontal = TILED_SOUTH;
        }
        for (int direction = 0; direction < TILED_NUM; direction++) {
            if (target == NULL && direction != horizontal &&
                !(direction == TILED_UP && z > node.offset[2]) &&
                !(direction == TILED_DOWN && z < node.offset[2])) {
                continue;
            }
            if (target == NULL) {
                autoload(node.map, direction, budget);
            }
            spatial_node next;
            if (!neighbor(&node, direction, &next)) {
                if (target == NULL && node.map->tile_map[direction] != NULL) {
                    valid = false;
                }
                continue;
            }
            if (target == NULL && !local_alternatives_valid(&node, &next)) {
                valid = false;
                break;
            }
            if (target != NULL && next.map == target) {
                if (!stack_valid(next.map) ||
                    (found && memcmp(result->offset, next.offset, sizeof(next.offset)) != 0)) {
                    valid = false;
                    break;
                }
                *result = next;
                found = true;
                target_depth = next.depth;
            }
            size_t slot = ((uintptr_t)next.map >> 4) & (index_capacity - 1);
            while (index[slot] != 0 && nodes[index[slot] - 1].map != next.map) {
                slot = (slot + 1) & (index_capacity - 1);
            }
            if (index[slot] != 0) {
                if (memcmp(nodes[index[slot] - 1].offset, next.offset,
                           sizeof(next.offset)) != 0) {
                    valid = false;
                }
                continue;
            }
            if (count == SPATIAL_GRAPH_LIMIT) {
                valid = false;
                break;
            }
            if (!stack_valid(next.map)) {
                if (target == NULL) {
                    valid = false;
                    break;
                }
                continue;
            }
            if (count == capacity) {
                capacity *= 2;
                if (nodes == local_nodes) {
                    nodes = xmallocarray(capacity, sizeof(*nodes));
                    memcpy(nodes, local_nodes, count * sizeof(*nodes));
                } else {
                    nodes = xreallocarray(nodes, capacity, sizeof(*nodes));
                }
            }
            nodes[count++] = next;
            index[slot] = count;
            if (count * 2 == index_capacity) {
                if (index != local_index) {
                    free(index);
                }
                index_capacity *= 2;
                index = xcalloc(index_capacity, sizeof(*index));
                for (size_t i = 0; i < count; i++) {
                    size_t entry = ((uintptr_t)nodes[i].map >> 4) & (index_capacity - 1);
                    while (index[entry] != 0) {
                        entry = (entry + 1) & (index_capacity - 1);
                    }
                    index[entry] = i + 1;
                }
            }
        }
    }
    if (valid && found && target != NULL) {
        /* Nodes are in breadth-first order. Walk backwards to mark every
         * shortest predecessor route to the target, validating local diamond
         * alternatives only on those routes, never remote unrelated branches. */
        for (size_t cursor = count; cursor-- > 0;) {
            spatial_node *node = &nodes[cursor];
            if (node->map == target) {
                node->relevant = true;
                continue;
            }
            if (node->depth >= target_depth) {
                continue;
            }
            for (int direction = 0; direction < TILED_NUM; direction++) {
                mapstruct *other = node->map->tile_map[direction];
                if (other == NULL) {
                    continue;
                }
                size_t slot = ((uintptr_t)other >> 4) & (index_capacity - 1);
                while (index[slot] != 0 && nodes[index[slot] - 1].map != other) {
                    slot = (slot + 1) & (index_capacity - 1);
                }
                if (index[slot] == 0) {
                    continue;
                }
                spatial_node *child = &nodes[index[slot] - 1];
                if (!child->relevant || child->depth != node->depth + 1) {
                    continue;
                }
                spatial_node edge;
                if (!neighbor(node, direction, &edge) ||
                    memcmp(edge.offset, child->offset, sizeof(edge.offset)) != 0 ||
                    !local_alternatives_valid(node, child)) {
                    valid = false;
                    break;
                }
                node->relevant = true;
            }
            if (!valid) {
                break;
            }
        }
    }
    if (nodes != local_nodes) {
        free(nodes);
    }
    if (index != local_index) {
        free(index);
    }
    return valid && found;
}

bool spatial_resolve(mapstruct *origin, int x, int y, int z, spatial_cell *cell) {
    if (cell == NULL) {
        return false;
    }
    *cell = (spatial_cell){.x = x, .y = y, .z = z};
    unsigned budget = SPATIAL_AUTOLOAD_BUDGET;
    bool in_column = resident(origin) && z > -SPATIAL_STACK_LEVELS &&
                     z < SPATIAL_STACK_LEVELS && x >= 0 && y >= 0 &&
                     x < MAP_WIDTH(origin) && y < MAP_HEIGHT(origin);
    if (in_column) {
        /* Load only the levels between the origin and the requested depth. */
        mapstruct *map = origin;
        int direction = z < 0 ? TILED_DOWN : TILED_UP;
        for (int depth = 0; depth < abs(z) && map != NULL; depth++) {
            autoload(map, direction, &budget);
            map = map->tile_map[direction];
            if (map != NULL && map->in_memory != MAP_IN_MEMORY) {
                break;
            }
        }
    }
    if (in_column && stack_valid(origin)) {
        mapstruct *map = origin;
        int direction = z < 0 ? TILED_DOWN : TILED_UP;
        for (int depth = 0; depth < abs(z); depth++) {
            map = map->tile_map[direction];
            if (map == NULL) {
                return false;
            }
        }
        cell->map = map;
        return true;
    }
    spatial_node node;
    if (!resolve_search(origin, x, y, z, NULL, &node, &budget)) {
        return false;
    }
    cell->map = node.map;
    cell->x -= node.offset[0];
    cell->y -= node.offset[1];
    return true;
}

bool spatial_offset(mapstruct *origin, mapstruct *target, int *dx, int *dy, int *dz) {
    if (origin == target && resident(origin) && stack_valid(origin) &&
        dx != NULL && dy != NULL && dz != NULL) {
        *dx = *dy = *dz = 0;
        return true;
    }
    if (target != NULL && dx != NULL && dy != NULL && dz != NULL &&
        resident(origin) && stack_valid(origin)) {
        /* Immediate reciprocal seams are independent of remote branches. Check
         * every direct alias of the target, so conflicting direct transforms
         * still fail closed without inspecting the rest of the component. */
        spatial_node source = {.map = origin}, direct;
        bool direct_found = false;
        for (int direction = 0; direction < TILED_UP; direction++) {
            if (origin->tile_map[direction] != target) {
                continue;
            }
            spatial_node candidate;
            if (!neighbor(&source, direction, &candidate) || !stack_valid(target) ||
                !local_alternatives_valid(&source, &candidate) ||
                (direct_found && memcmp(direct.offset, candidate.offset,
                                        sizeof(candidate.offset)) != 0)) {
                return false;
            }
            direct = candidate;
            direct_found = true;
        }
        if (direct_found) {
            *dx = direct.offset[0];
            *dy = direct.offset[1];
            *dz = direct.offset[2];
            return true;
        }
        for (int direction = TILED_UP; direction <= TILED_DOWN; direction++) {
            mapstruct *map = origin->tile_map[direction];
            for (int depth = 1; map != NULL; depth++, map = map->tile_map[direction]) {
                if (map == target) {
                    spatial_node previous = {.map = origin};
                    for (int step = 0; step < depth; step++) {
                        spatial_node next;
                        if (!neighbor(&previous, direction, &next) ||
                            !local_alternatives_valid(&previous, &next)) {
                            return false;
                        }
                        previous = next;
                    }
                    *dx = *dy = 0;
                    *dz = direction == TILED_UP ? depth : -depth;
                    return true;
                }
            }
        }
    }
    spatial_node node;
    if (target == NULL || dx == NULL || dy == NULL || dz == NULL ||
        !resolve_search(origin, 0, 0, 0, target, &node, NULL)) {
        return false;
    }
    *dx = node.offset[0];
    *dy = node.offset[1];
    *dz = node.offset[2];
    return true;
}

bool spatial_direction_init(spatial_cursor *cursor, mapstruct *origin, int x, int y,
                            int dx, int dy, int dz, unsigned max_events) {
    if (cursor == NULL) {
        return false;
    }
    memset(cursor, 0, sizeof(*cursor));
    cursor->failed = true;
    spatial_cell start;
    if (max_events == 0 || max_events > SPATIAL_MAX_EVENTS ||
        dx < -65536 || dx > 65536 || dy < -65536 || dy > 65536 ||
        dz < -65536 || dz > 65536 || (dx == 0 && dy == 0 && dz == 0) ||
        !spatial_resolve(origin, x, y, 0, &start)) {
        return false;
    }
    cursor->origin = origin;
    cursor->position[0] = x;
    cursor->position[1] = y;
    cursor->direction[0] = dx;
    cursor->direction[1] = dy;
    cursor->direction[2] = dz;
    cursor->limit = max_events;
    cursor->failed = false;
    return true;
}

bool spatial_ray_init(spatial_cursor *cursor, mapstruct *origin, int x, int y,
                      int dx, int dy, int dz) {
    if (dx < -4096 || dx > 4096 || dy < -4096 || dy > 4096 ||
        dz <= -SPATIAL_STACK_LEVELS || dz >= SPATIAL_STACK_LEVELS) {
        return false;
    }
    bool stationary = dx == 0 && dy == 0 && dz == 0;
    if (!spatial_direction_init(cursor, origin, x, y, stationary ? 1 : dx,
                                dy, dz, SPATIAL_MAX_EVENTS)) {
        return false;
    }
    cursor->segment = true;
    cursor->endpoint[0] = x + dx;
    cursor->endpoint[1] = y + dy;
    cursor->endpoint[2] = dz;
    return true;
}

int spatial_ray_next_resolved(spatial_cursor *cursor, spatial_event *event,
                              spatial_resolver_fn resolver, void *context) {
    if (cursor == NULL || event == NULL || cursor->failed) {
        return -1;
    }
    memset(event, 0, sizeof(*event));
    if (cursor->segment && memcmp(cursor->position, cursor->endpoint,
                                  sizeof(cursor->position)) == 0) {
        return 0;
    }
    if (cursor->events == cursor->limit) {
        cursor->failed = true;
        return -1;
    }
    int first = -1;
    unsigned axes = 0;
    for (int axis = 0; axis < 3; axis++) {
        if (cursor->direction[axis] == 0) {
            continue;
        }
        if (first < 0) {
            first = axis;
            axes = 1U << axis;
            continue;
        }
        uint64_t left = (2ULL * cursor->crossed[axis] + 1) *
                        (unsigned)abs(cursor->direction[first]);
        uint64_t right = (2ULL * cursor->crossed[first] + 1) *
                         (unsigned)abs(cursor->direction[axis]);
        if (left < right) {
            first = axis;
            axes = 1U << axis;
        } else if (left == right) {
            axes |= 1U << axis;
        }
    }
    spatial_cell cells[8];
    event->valid = true;
    event->axes = axes;
    for (unsigned mask = 0; mask < 8; mask++) {
        if ((mask & ~axes) != 0) {
            continue;
        }
        int point[3];
        for (int axis = 0; axis < 3; axis++) {
            point[axis] = cursor->position[axis] +
                ((mask & (1U << axis)) != 0 ? (cursor->direction[axis] > 0 ? 1 : -1) : 0);
        }
        cells[mask] = (spatial_cell){.x = point[0], .y = point[1], .z = point[2]};
        bool resolved;
        if (resolver == NULL) {
            resolved = spatial_resolve(cursor->origin, point[0], point[1], point[2],
                                       &cells[mask]);
        } else {
            resolved = resolver(cursor->origin, point[0], point[1], point[2],
                                &cells[mask], context);
            /* Keep an erroneous/missing cache entry from exposing an invalid
             * cell to geometry predicates. This checks live residency only;
             * the operation-local cache owns its already validated topology. */
            if (resolved) {
                resolved = resident(cells[mask].map) && cells[mask].x >= 0 &&
                           cells[mask].y >= 0 && cells[mask].z == point[2] &&
                           cells[mask].x < MAP_WIDTH(cells[mask].map) &&
                           cells[mask].y < MAP_HEIGHT(cells[mask].map);
            }
        }
        if (!resolved) {
            cells[mask].map = NULL;
            event->valid = false;
        }
        if (mask != 0) {
            event->cells[event->cell_count++] = cells[mask];
        }
    }
    for (unsigned mask = 0; mask < 8; mask++) {
        if ((mask & ~axes) != 0) {
            continue;
        }
        for (int axis = 0; axis < 3; axis++) {
            unsigned bit = 1U << axis;
            if ((axes & bit) == 0 || (mask & bit) != 0) {
                continue;
            }
            spatial_face *face = &event->faces[event->face_count++];
            face->from = cells[mask];
            face->to = cells[mask | bit];
            face->normal[axis] = cursor->direction[axis] > 0 ? 1 : -1;
        }
    }
    for (int axis = 0; axis < 3; axis++) {
        if ((axes & (1U << axis)) != 0) {
            cursor->position[axis] += cursor->direction[axis] > 0 ? 1 : -1;
            cursor->crossed[axis]++;
        }
    }
    cursor->events++;
    event->destination = cells[axes];
    event->terminal = cursor->segment && memcmp(cursor->position, cursor->endpoint,
                                                sizeof(cursor->position)) == 0;
    if (!event->valid) {
        cursor->failed = true;
    }
    return 1;
}

int spatial_ray_next(spatial_cursor *cursor, spatial_event *event) {
    return spatial_ray_next_resolved(cursor, event, NULL, NULL);
}

static bool slab(const spatial_cell *cell) {
    if (cell->map == NULL) {
        return true;
    }
    for (const object *op = GET_MAP_OB(cell->map, cell->x, cell->y);
         op != NULL; op = op->above) {
        if (QUERY_FLAG(op, FLAG_IS_FLOOR) ||
            (op->layer == LAYER_WALL && QUERY_FLAG(op, FLAG_HIDDEN))) {
            return true;
        }
    }
    return false;
}

bool spatial_event_clear(const spatial_event *event, spatial_policy policy,
                         bool allow_terminal) {
    if (event == NULL || !event->valid) {
        return false;
    }
    for (size_t i = 0; i < event->face_count; i++) {
        const spatial_face *face = &event->faces[i];
        if (face->normal[2] != 0 && slab(face->normal[2] > 0 ? &face->to : &face->from)) {
            return false;
        }
    }
    for (size_t i = 0; i < event->cell_count; i++) {
        const spatial_cell *cell = &event->cells[i];
        if (allow_terminal && event->terminal && cell->map == event->destination.map &&
            cell->x == event->destination.x && cell->y == event->destination.y &&
            cell->z == event->destination.z) {
            continue;
        }
        uint32_t mask = policy == SPATIAL_SIGHT ? P_BLOCKSVIEW :
                       P_DOOR_CLOSED | P_PLAYER_ONLY | P_NO_PASS | P_PASS_THRU;
        if ((GET_MAP_FLAGS(cell->map, cell->x, cell->y) & mask) != 0) {
            return false;
        }
    }
    return true;
}

unsigned spatial_event_blocked_axes(const spatial_event *event, spatial_policy policy) {
    if (event == NULL) {
        return 7;
    }
    if (!event->valid) {
        return event->axes;
    }
    unsigned axes = 0;
    uint32_t mask = policy == SPATIAL_SIGHT ? P_BLOCKSVIEW :
                   P_DOOR_CLOSED | P_PLAYER_ONLY | P_NO_PASS | P_PASS_THRU;
    for (size_t i = 0; i < event->face_count; i++) {
        const spatial_face *face = &event->faces[i];
        bool blocked = (GET_MAP_FLAGS(face->to.map, face->to.x, face->to.y) & mask) != 0;
        if (face->normal[2] != 0 && slab(face->normal[2] > 0 ? &face->to : &face->from)) {
            blocked = true;
        }
        if (blocked) {
            for (int axis = 0; axis < 3; axis++) {
                if (face->normal[axis] != 0) {
                    axes |= 1U << axis;
                }
            }
        }
    }
    return axes;
}

bool spatial_ray_clear(mapstruct *origin, int x, int y, int dx, int dy, int dz,
                       spatial_policy policy, bool allow_terminal) {
    spatial_cursor cursor;
    if (!spatial_ray_init(&cursor, origin, x, y, dx, dy, dz)) {
        return false;
    }
    spatial_event event;
    int result;
    while ((result = spatial_ray_next(&cursor, &event)) == 1) {
        if (!spatial_event_clear(&event, policy, allow_terminal)) {
            return false;
        }
    }
    return result == 0;
}

uint16_t spatial_cell_cover(const spatial_cell *cell) {
    /* Typed virtual covers belong to the plane immediately above this cell.
     * An OPEN rectangle can remove only the sealed virtual cap, never an
     * actual upper floor (which spatial_face_light tests independently). */
    for (size_t i = 0; i < cell->map->celestial_rectangle_count; i++) {
        const celestial_rectangle_t *rectangle = &cell->map->celestial_rectangles[i];
        if (cell->x < rectangle->x || cell->y < rectangle->y ||
            cell->x >= rectangle->x + rectangle->width ||
            cell->y >= rectangle->y + rectangle->height) {
            continue;
        }
        if (rectangle->type == CELESTIAL_RECT_SKY_COVERED) {
            return 0;
        }
        if (rectangle->type == CELESTIAL_RECT_SKY_OPEN) {
            return SPATIAL_LIGHT_SCALE;
        }
    }
    return cell->map->celestial_schema == 1 &&
           cell->map->celestial_sky_above == CELESTIAL_SKY_SEALED ?
           0 : SPATIAL_LIGHT_SCALE;
}

uint16_t spatial_cell_light_face(const spatial_cell *cell, int nx, int ny, int nz,
                                 bool *aperture) {
    if (aperture != NULL) {
        *aperture = false;
    }
    if (cell == NULL || !resident(cell->map) || cell->x < 0 || cell->y < 0 ||
        cell->x >= MAP_WIDTH(cell->map) || cell->y >= MAP_HEIGHT(cell->map)) {
        return 0;
    }
    if (nz > 0) {
        return spatial_cell_cover(cell);
    }
    uint8_t face = nz < 0 ? CELESTIAL_FACE_DOWN : nz > 0 ? 0 :
                   nx < 0 ? CELESTIAL_FACE_WEST : nx > 0 ? CELESTIAL_FACE_EAST :
                   ny < 0 ? CELESTIAL_FACE_NORTH : ny > 0 ? CELESTIAL_FACE_SOUTH : 0;
    uint16_t coefficient = SPATIAL_LIGHT_SCALE;
    bool found = false;
    for (const object *op = GET_MAP_OB(cell->map, cell->x, cell->y);
         op != NULL; op = op->above) {
        uint8_t faces = celestial_structure_faces(op);
        if (op->layer == LAYER_WALL && QUERY_FLAG(op, FLAG_HIDDEN)) {
            faces |= CELESTIAL_FACE_DOWN;
        }
        if ((faces & face) == 0) {
            continue;
        }
        found = true;
        const char *value;
        if (op->type == DOOR || op->type == GATE) {
            bool closed = op->type == DOOR ? QUERY_FLAG(op, FLAG_DOOR_CLOSED) :
                                            QUERY_FLAG(op, FLAG_NO_PASS);
            value = object_get_value(op, closed ? "celestial_transmission_closed" :
                                                  "celestial_transmission_open");
            if (aperture != NULL) {
                *aperture = true;
            }
        } else {
            value = object_get_value(op, "celestial_transmission");
            if (aperture != NULL && value != NULL) {
                *aperture = true;
            }
        }
        celestial_transmission_t transmission = celestial_structure_transmission(value);
        coefficient = MIN(coefficient, transmission == CELESTIAL_TRANSMISSION_INVALID ?
                                        0 : (uint16_t)transmission);
    }
    if (!found && face != 0 && face != CELESTIAL_FACE_DOWN &&
        (GET_MAP_FLAGS(cell->map, cell->x, cell->y) & P_BLOCKSVIEW) != 0) {
        coefficient = 0;
    }
    return coefficient;
}

uint16_t spatial_face_light(const spatial_face *face, bool *aperture) {
    if (face->normal[2] != 0) {
        uint16_t physical = spatial_cell_light_face(
            face->normal[2] > 0 ? &face->to : &face->from, 0, 0, -1, aperture);
        uint16_t virtual_cover = spatial_cell_light_face(
            face->normal[2] > 0 ? &face->from : &face->to, 0, 0, 1, NULL);
        return MIN(physical, virtual_cover);
    }
    return spatial_cell_light_face(&face->from, face->normal[0], face->normal[1], 0,
                                   aperture);
}

uint16_t spatial_event_light(const spatial_event *event) {
    if (event == NULL || !event->valid) {
        return 0;
    }
    uint16_t coefficient = SPATIAL_LIGHT_SCALE;
    for (size_t i = 0; i < event->face_count; i++) {
        coefficient = MIN(coefficient, spatial_face_light(&event->faces[i], NULL));
    }
    return coefficient;
}

int32_t spatial_light_attenuate(int32_t value, uint16_t coefficient) {
    return (int32_t)(((uint64_t)MAX(value, 0) * MIN(coefficient, SPATIAL_LIGHT_SCALE) +
                      SPATIAL_LIGHT_SCALE / 2) / SPATIAL_LIGHT_SCALE);
}
