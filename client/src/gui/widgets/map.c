/*************************************************************************
 *           Atrinik, a Multiplayer Online Role Playing Game             *
 *                                                                       *
 *   Copyright (C) 2009-2026 Zoey Rose and Atrinik Development Team      *
 *                                                                       *
 * Fork from Crossfire (Multiplayer game for X-windows).                 *
 *                                                                       *
 * This program is free software; you can redistribute it and/or modify  *
 * it under the terms of the GNU General Public License as published by  *
 * the Free Software Foundation; either version 2 of the License, or     *
 * (at your option) any later version.                                   *
 *                                                                       *
 * This program is distributed in the hope that it will be useful,       *
 * but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 * GNU General Public License for more details.                          *
 *                                                                       *
 * You should have received a copy of the GNU General Public License     *
 * along with this program; if not, write to the Free Software           *
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.             *
 *                                                                       *
 * The author can be reached at admin@atrinik.org                        *
 ************************************************************************/

/**
 * @file
 * Implements map type widgets.
 *
 * @author Zoey Rose
 */

#include <atrinik/protocol/target.h>
#include <atrinik/protocol/talk.h>
#include <mouse.h>
#include <ctype.h>
#include <errno.h>
#include <video.h>
#include <surface_primitives.h>
#include <client_socket.h>
#include <client.h>
#include <config.h>
#include <commands.h>
#include <effects.h>
#include <event.h>
#include <gpu_map_renderer.h>
#include <gpu_renderer.h>
#include <image.h>
#include <main.h>
#include <misc.h>
#include <map.h>
#include <toolkit/celestial_closure.h>
#include <player.h>
#include <client_celestial.h>
#include <animations.h>
#include <map_transform.h>
#include <settings.h>
#include <sound.h>
#include <sprite.h>
#include <text.h>
#include <toolkit/toolkit.h>
#include <widget.h>
#include <region_map.h>
#include <render_profiler.h>
#include <rich_presence.h>
#include <popup.h>
#include <toolkit/packet.h>
#include <toolkit/map_protocol.h>
#include <toolkit/light_profile.h>
#include <client_lighting.h>
#include <toolkit/string.h>
#include <toolkit/bresenham.h>
#include <toolkit/clioptions.h>
#include <toolkit/path.h>

/**
 * Map cells.
 */
typedef struct map_cell_layer_record {
    struct map_cell_layer_record *next;
    uint8_t layer;
    uint8_t quick_pos;
    uint8_t flags;
    uint8_t roof;
    uint8_t draw_double;
    uint8_t alpha;
    uint8_t infravision;
    uint8_t anim_last;
    uint8_t anim_speed;
    uint8_t anim_facing;
    uint8_t anim_state;
    uint8_t glow_speed;
    uint8_t glow_state;
    int16_t face;
    int16_t height;
    int16_t zoom_x;
    int16_t zoom_y;
    int16_t align;
    int16_t rotate;
    map_visibility_fade_t visibility;
    uint32_t visibility_actor_id;
    uint64_t presentation_token;
    bool visibility_local_player;
    char glow[COLOR_BUF];
} map_cell_layer_record_t;

/** Protocol 1085 emitter of one sent layer: 6 packed bytes, no pointer. */
typedef struct map_cell_emitter {
    uint8_t layer;
    int8_t radius;
    uint8_t flags;
    uint8_t rgb[3];
} map_cell_emitter_t;

/** Packed emitters of one cell, allocated only for emitting cells and bounded
 * by its sent layer records; entries stay sorted by layer. */
typedef struct map_cell_emitters {
    uint8_t count;
    map_cell_emitter_t entries[];
} map_cell_emitters_t;

typedef struct map_cell_sublayer_record {
    struct map_cell_sublayer_record *next;
    uint8_t sub_layer;
    uint8_t door;
    uint8_t exit;
    uint8_t priority;
    uint8_t secondpass;
    int32_t stretch;
} map_cell_sublayer_record_t;

typedef struct map_cell_actor_record {
    struct map_cell_actor_record *next;
    uint8_t sub_layer;
    uint8_t probe;
    uint8_t target_is_friend;
    uint8_t anim_flags;
    uint32_t target_object_count;
    char name[64];
    char color[COLOR_BUF];
} map_cell_actor_record_t;

typedef struct map_cell_light_record {
    struct map_cell_light_record *next;
    uint8_t sub_layer;
    uint8_t known;
    uint8_t rgb_explicit;
    uint8_t next_known;
    uint8_t next_rgb_explicit;
    uint16_t radiance;
    uint16_t rgb_radiance[3];
    uint16_t next_radiance;
    uint16_t next_rgb_radiance[3];
} map_cell_light_record_t;

typedef struct map_cell_light_keyframe_record {
    uint64_t generation;
    uint64_t start_seconds;
    uint64_t end_seconds;
    uint8_t flags;
    uint8_t valid;
} map_cell_light_keyframe_record_t;

/** Compact owner for sparse records associated with one populated coordinate. */
typedef struct map_cell {
    map_cell_layer_record_t *layers;
    map_cell_sublayer_record_t *sub_layers;
    map_cell_actor_record_t *actors;
    map_cell_light_record_t *lights;
    map_cell_light_keyframe_record_t *light_keyframe;
    map_cell_emitters_t *emitters;
    /** Monotonic identity retained across transaction clones for painter reuse. */
    uint64_t painter_identity;
    uint8_t fow;
    uint8_t structural_fow;
    uint8_t stretch_dirty;
    /** Whether remembered_tick times a live-to-remembered light fade. */
    uint8_t remembered_fade;
    int16_t stretch_top_height;
    int16_t stretch_upper_height;
    int16_t level_support_height;
    int16_t render_max_height;
    /** Presentation-only LastTick at which a soft clear took this live cell
     * out of sight, for the remembered-light fade. */
    uint32_t remembered_tick;
} map_cell_t;

/** Provenance retained independently of compact light records. */
typedef enum map_light_cache_state {
    MAP_LIGHT_CACHE_UNKNOWN,
    MAP_LIGHT_CACHE_RECEIVED,
    MAP_LIGHT_CACHE_CLEARED,
} map_light_cache_state_t;

typedef struct map_cell_store {
    map_cell_t **slots;
    struct map_cell_header *headers;
    size_t count;
} map_cell_store_t;

/** Dense, compact state retained for every cache coordinate. */
typedef struct map_cell_header {
    uint32_t generation;
    uint16_t revision;
    int16_t support_height;
    uint8_t occupancy;
    uint8_t fow;
    uint8_t structural_fow;
    uint8_t light_state;
    /** Protocol 1085 coarse local light per sub-layer: signed level and vision floor. */
    uint8_t local_light[NUM_SUB_LAYERS];
    /** Bit 0: local_light received; bit 1: occluder received; bit 2: the
     * celestial field was solved. */
    uint8_t client_light_known;
    /** Protocol 1085 vertical attenuation byte of the occluder. */
    uint8_t occluder_vertical;
    /** Protocol 1085 occluder bits of the cell. */
    uint16_t occluder;
    /** Protocol 1085 horizontal face attenuation nibbles (N, E, S, W). */
    uint16_t occluder_horizontal;
    /** Celestial field the client solved for the current and next hour:
     * scalar, then red, green and blue, and the hour (game seconds / 3600)
     * whose start the blend between them counts from. A remembered cell keeps
     * the field it was last solved with. The hour keeps its low 32 bits, so
     * the header grows by 4 bytes with no padding: a cell is never solved
     * after the published hour, which restores the full value
     * (map_cell_celestial_hour()). */
    int16_t celestial[2][4];
    uint32_t celestial_hour;
} map_cell_header_t;

/* Every cache coordinate carries a header: the celestial field adds 20 bytes
 * and no alignment padding (CLIENT_CELESTIAL.md budget). */
_Static_assert(sizeof(map_cell_header_t) == 48, "map cache header grew");

static map_cell_store_t *cells;
static map_cell_store_t *level_cells[MAP2_LEVELS];
#ifdef ATRINIK_WIDGET_TESTS
static uint64_t map_cell_allocation_count;
static uint64_t map_cell_allocation_bytes;
#endif
static uint64_t map_cell_retained_bytes;
static uint64_t map_cell_peak_retained_bytes;
static uint64_t map_cell_next_painter_identity = 1;
static uint64_t map_next_presentation_token = 1;
static uint64_t level_lighting_revision[MAP2_LEVELS];
/* Advances only when a level's emitters, occluders or live residency change,
 * so base-light and timed-light updates do not rebuild the emitter field.
 * Values come from one clock and are never reused, so a revision moves with
 * its store through level scrolls and is restored on abort without ever
 * matching a field built from other cells. */
static uint64_t level_emitter_revision[MAP2_LEVELS];
static uint64_t level_emitter_clock;

/* Live-to-remembered light fades run from one shared start window: while any
 * may still be in progress, a frame at a new tick relights the map. The
 * publication that started a fade redraws it at progress zero, so an unmoved
 * clock never relights (and retained frames stay reusable). */
static bool map_remembered_fade_active;
static uint32_t map_remembered_fade_started;
static uint32_t map_remembered_fade_presented;

static void map_remembered_fade_begin(void) {
    map_remembered_fade_active = true;
    map_remembered_fade_started = LastTick;
    map_remembered_fade_presented = LastTick;
}

/** Progress of a remembered cell toward its dimmed look: full unless a soft
 * clear took it out of sight within the fade duration. */
static uint16_t map_cell_remembered_progress(const map_cell_t *cell) {
    if (cell == NULL || !cell->remembered_fade) {
        return MAP_VISIBILITY_FIELD_UNIT;
    }
    return map_visibility_remembered_progress(LastTick - cell->remembered_tick);
}

static void map_emitter_revision_bump(size_t level) {
    level_emitter_revision[level] = ++level_emitter_clock;
}

/** Client-evaluated local light of one level's visible window (protocol 1085). */
typedef struct map_client_lighting_field {
    bool valid;
    const map_cell_store_t *store;
    uint64_t revision;
    int cache_origin_x;
    int cache_origin_y;
    /* The cache scroll counters when the field was built: their difference
     * to the current counters is the exact scroll since, never a guess from
     * wrapped origins. */
    int64_t scroll_x;
    int64_t scroll_y;
    int origin_x;
    int origin_y;
    int width;
    int height;
    /** Whether any cell carries light from emitters that opted in to flicker. */
    bool has_flicker;
    client_lighting_cell_t *cells;
} map_client_lighting_field_t;

static map_client_lighting_field_t map_client_lighting_fields[MAP2_LEVELS];
/** Accumulated cache scroll offsets, unwrapped. */
static int64_t map_cache_scroll_x;
static int64_t map_cache_scroll_y;

/**
 * A level lost emitters or its store: give it a fresh revision and drop its
 * field, so no frame presents the revoked emitters while a rebuild waits for
 * the per-frame budget; until it is rebuilt the level composes coarse light
 * only, and an allocator reusing the store's address cannot revive it.
 */
static void map_emitter_revoke(size_t level) {
    map_emitter_revision_bump(level);
    map_client_lighting_fields[level].valid = false;
}
static void map_emitter_revoke_cell(size_t level, const map_cell_t *cell);
static void map_emitter_revoke_reach(size_t level, int radius);
static size_t current_level_index = MAP2_DEPTH_INDEX(0);
/** Offline proofs only: the discrete per-tile projection pinned by approved
 * conformance goldens. Players always get smooth lighting. */
static bool map_discrete_lighting_proof;
static uint16_t map_level_mask;
static int map_width;
static int map_height;

/**
 * The player's view column. The server places the player at width / 2 of
 * every view, odd or even (its mapx_2; MAP2 walks x down from
 * pl->x + (mapx + 1) / 2 - 1 to view column 0). width - width / 2 - 1 agrees
 * only on odd views and is one column west on the even look sizes.
 */
static int map_player_view_x(void) {
    return map_width / 2;
}

/** The player's view row: height / 2, the server's mapy_2. */
static int map_player_view_y(void) {
    return map_height / 2;
}

static int map_cache_origin_x;
static int map_cache_origin_y;
static map_benchmark_statistics_t map_benchmark_statistics;
static uint64_t map_benchmark_animation_command_digest;
static bool map_benchmark_animation_command_digest_valid;
static uint32_t map_pending_redraw_reasons;
static bool map_animation_redraw_flag;
/* The temporal light presentation is invalidated at one-minute game-time
 * buckets, never by an exact per-frame clock value. */
static uint64_t map_temporal_lighting_bucket = UINT64_MAX;
static void map_hard_clear_abort_pending(void);

typedef struct map_light_keyframe_stage {
    int depth;
    int x;
    int y;
    uint8_t scalar_bitmap;
    uint16_t scalar[NUM_SUB_LAYERS];
    uint8_t rgb_bitmap;
    uint16_t rgb[NUM_SUB_LAYERS][3];
} map_light_keyframe_stage_t;

static struct {
    bool active;
    uint64_t generation;
    uint64_t start_seconds;
    uint64_t end_seconds;
    uint8_t flags;
    size_t count;
    size_t capacity;
    map_light_keyframe_stage_t *entries;
} map_light_keyframe_transaction;

void map_redraw_request(map_redraw_reason_t reason) {
    HARD_ASSERT(reason != 0);
    map_pending_redraw_reasons |= (uint32_t)reason;
    if (reason == MAP_REDRAW_REASON_ANIMATION) {
        map_animation_redraw_flag = true;
    } else {
        map_redraw_flag = 1;
    }
}

bool map_redraw_due(void) {
    return map_redraw_flag != 0;
}

bool map_animation_redraw_due(void) {
    return map_animation_redraw_flag;
}

uint32_t map_redraw_pending_reasons(void) {
    if (!map_redraw_due() && !map_animation_redraw_due()) {
        return 0;
    }
    return map_pending_redraw_reasons != 0 ? map_pending_redraw_reasons
                                           : MAP_REDRAW_REASON_EXTERNAL;
}

void map_redraw_consume(void) {
    map_redraw_flag = 0;
    map_animation_redraw_flag = false;
    map_pending_redraw_reasons = 0;
}

void map_animation_redraw_consume(void) {
    map_animation_redraw_flag = false;
    map_pending_redraw_reasons &= ~(uint32_t)MAP_REDRAW_REASON_ANIMATION;
}

void map_benchmark_statistics_reset(void) {
#ifdef ATRINIK_WIDGET_TESTS
    map_cell_allocation_count = 0;
    map_cell_allocation_bytes = 0;
#endif
    map_cell_peak_retained_bytes = map_cell_retained_bytes;
    map_benchmark_statistics = (map_benchmark_statistics_t){0};
    map_benchmark_animation_command_digest = 0;
    map_benchmark_animation_command_digest_valid = false;
}

void map_benchmark_statistics_get(map_benchmark_statistics_t *statistics) {
    HARD_ASSERT(statistics != NULL);
    *statistics = map_benchmark_statistics;
}

void map_benchmark_statistics_present(bool success) {
    map_benchmark_statistics.presents++;
    map_benchmark_statistics.present_failures += !success;
}

static map_cell_store_t *map_cell_store_create(size_t count);
static void map_cell_store_destroy(map_cell_store_t *store);
static map_cell_t *map_cell_store_slot(map_cell_store_t *store, size_t index, bool create);
static void map_cell_store_clear_slot(map_cell_store_t *store, size_t index);
static void map_cell_store_trim_slot(map_cell_store_t *store, size_t index);
static bool
map_cell_store_set_support_height(map_cell_store_t *store, size_t index, int16_t height);
static void map_cell_store_set_light_state(map_cell_store_t *store,
                                           size_t index,
                                           map_light_cache_state_t state);
static void
map_cell_store_set_fow(map_cell_store_t *store, size_t index, bool fow, bool structural_fow);
static void map_mark_stretch_dirty(int x, int y);
static int map_level_support_height(int x, int y, int depth);
static void map_clear_expired_visibility_layer(map_cell_t *cell, int sub_layer, int object_layer);

static void *map_cell_record_allocate(size_t size) {
    void *record = xcalloc(1, size);
#ifdef ATRINIK_WIDGET_TESTS
    map_cell_allocation_count++;
    map_cell_allocation_bytes += size;
#endif
    map_cell_retained_bytes += size;
    map_cell_peak_retained_bytes = MAX(map_cell_peak_retained_bytes, map_cell_retained_bytes);
    return record;
}

static void map_cell_record_release(void *record, size_t size) {
    if (record == NULL) {
        return;
    }
    HARD_ASSERT(map_cell_retained_bytes >= size);
    map_cell_retained_bytes -= size;
    free(record);
}

static size_t map_cell_emitters_size(size_t count) {
    return sizeof(map_cell_emitters_t) + count * sizeof(map_cell_emitter_t);
}

static const map_cell_emitter_t *map_cell_emitter_record(const map_cell_t *cell, int layer) {
    if (cell == NULL || cell->emitters == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < cell->emitters->count; i++) {
        if (cell->emitters->entries[i].layer == layer) {
            return &cell->emitters->entries[i];
        }
    }
    return NULL;
}

/** Release every emitter of a cell; live light never outlives visibility. */
static void map_cell_emitters_release(map_cell_t *cell) {
    if (cell->emitters != NULL) {
        map_cell_record_release(cell->emitters, map_cell_emitters_size(cell->emitters->count));
    }
    cell->emitters = NULL;
}

static map_cell_layer_record_t *map_cell_layer_record(map_cell_t *cell, int layer, bool create) {
    HARD_ASSERT(cell != NULL);
    HARD_ASSERT(layer >= 0 && layer < NUM_REAL_LAYERS);
    for (map_cell_layer_record_t *record = cell->layers; record != NULL; record = record->next) {
        if (record->layer == layer) {
            return record;
        }
    }
    if (!create) {
        return NULL;
    }
    map_cell_layer_record_t *record = map_cell_record_allocate(sizeof(*record));
    record->layer = (uint8_t)layer;
    record->next = cell->layers;
    cell->layers = record;
    return record;
}

static const map_cell_layer_record_t *map_cell_layer_record_read(const map_cell_t *cell,
                                                                 int layer) {
    static const map_cell_layer_record_t empty;
    map_cell_layer_record_t *record = map_cell_layer_record((map_cell_t *)cell, layer, false);
    return record != NULL ? record : &empty;
}

static void map_cell_layer_record_remove(map_cell_t *cell, int layer) {
    map_cell_layer_record_t **link = &cell->layers;
    while (*link != NULL) {
        map_cell_layer_record_t *record = *link;
        if (record->layer == layer) {
            *link = record->next;
            map_cell_record_release(record, sizeof(*record));
            return;
        }
        link = &record->next;
    }
}

static bool map_cell_layer_record_empty(const map_cell_layer_record_t *record) {
    return record->quick_pos == 0 && record->flags == 0 && record->roof == 0 &&
           record->draw_double == 0 && record->alpha == 0 && record->infravision == 0 &&
           record->anim_last == 0 && record->anim_speed == 0 && record->anim_facing == 0 &&
           record->anim_state == 0 && record->glow_speed == 0 && record->glow_state == 0 &&
           record->face == 0 && record->height == 0 && record->zoom_x == 0 && record->zoom_y == 0 &&
           record->align == 0 && record->rotate == 0 && !record->visibility.initialized &&
           record->glow[0] == '\0';
}

static map_cell_sublayer_record_t *
map_cell_sublayer_record(map_cell_t *cell, int sub_layer, bool create) {
    HARD_ASSERT(cell != NULL);
    HARD_ASSERT(sub_layer >= 0 && sub_layer < NUM_SUB_LAYERS);
    for (map_cell_sublayer_record_t *record = cell->sub_layers; record != NULL;
         record = record->next) {
        if (record->sub_layer == sub_layer) {
            return record;
        }
    }
    if (!create) {
        return NULL;
    }
    map_cell_sublayer_record_t *record = map_cell_record_allocate(sizeof(*record));
    record->sub_layer = (uint8_t)sub_layer;
    record->next = cell->sub_layers;
    cell->sub_layers = record;
    return record;
}

static const map_cell_sublayer_record_t *map_cell_sublayer_record_read(const map_cell_t *cell,
                                                                       int sub_layer) {
    static const map_cell_sublayer_record_t empty;
    map_cell_sublayer_record_t *record =
        map_cell_sublayer_record((map_cell_t *)cell, sub_layer, false);
    return record != NULL ? record : &empty;
}

static void map_cell_sublayer_record_trim(map_cell_t *cell, int sub_layer) {
    map_cell_sublayer_record_t **link = &cell->sub_layers;
    while (*link != NULL) {
        map_cell_sublayer_record_t *record = *link;
        if (record->sub_layer != sub_layer) {
            link = &record->next;
            continue;
        }
        if (record->door == 0 && record->exit == 0 && record->priority == 0 &&
            record->secondpass == 0 && record->stretch == 0) {
            *link = record->next;
            map_cell_record_release(record, sizeof(*record));
        }
        return;
    }
}

static map_cell_actor_record_t *
map_cell_actor_record(map_cell_t *cell, int sub_layer, bool create) {
    HARD_ASSERT(cell != NULL);
    HARD_ASSERT(sub_layer >= 0 && sub_layer < NUM_SUB_LAYERS);
    for (map_cell_actor_record_t *record = cell->actors; record != NULL; record = record->next) {
        if (record->sub_layer == sub_layer) {
            return record;
        }
    }
    if (!create) {
        return NULL;
    }
    map_cell_actor_record_t *record = map_cell_record_allocate(sizeof(*record));
    record->sub_layer = (uint8_t)sub_layer;
    record->next = cell->actors;
    cell->actors = record;
    return record;
}

static const map_cell_actor_record_t *map_cell_actor_record_read(const map_cell_t *cell,
                                                                 int sub_layer) {
    static const map_cell_actor_record_t empty;
    map_cell_actor_record_t *record = map_cell_actor_record((map_cell_t *)cell, sub_layer, false);
    return record != NULL ? record : &empty;
}

static void map_cell_actor_record_trim(map_cell_t *cell, int sub_layer) {
    map_cell_actor_record_t **link = &cell->actors;
    while (*link != NULL) {
        map_cell_actor_record_t *record = *link;
        if (record->sub_layer != sub_layer) {
            link = &record->next;
            continue;
        }
        if (record->probe == 0 && record->target_is_friend == 0 && record->anim_flags == 0 &&
            record->target_object_count == 0 && record->name[0] == '\0' &&
            record->color[0] == '\0') {
            *link = record->next;
            map_cell_record_release(record, sizeof(*record));
        }
        return;
    }
}

static map_cell_light_record_t *
map_cell_light_record(map_cell_t *cell, int sub_layer, bool create) {
    HARD_ASSERT(cell != NULL);
    HARD_ASSERT(sub_layer >= 0 && sub_layer < NUM_SUB_LAYERS);
    for (map_cell_light_record_t *record = cell->lights; record != NULL; record = record->next) {
        if (record->sub_layer == sub_layer) {
            return record;
        }
    }
    if (!create) {
        return NULL;
    }
    map_cell_light_record_t *record = map_cell_record_allocate(sizeof(*record));
    record->sub_layer = (uint8_t)sub_layer;
    record->next = cell->lights;
    cell->lights = record;
    return record;
}

static const map_cell_light_record_t *map_cell_light_record_read(const map_cell_t *cell,
                                                                 int sub_layer) {
    static const map_cell_light_record_t empty;
    map_cell_light_record_t *record = map_cell_light_record((map_cell_t *)cell, sub_layer, false);
    return record != NULL ? record : &empty;
}

static void map_cell_light_record_trim(map_cell_t *cell, int sub_layer) {
    map_cell_light_record_t **link = &cell->lights;
    while (*link != NULL) {
        map_cell_light_record_t *record = *link;
        if (record->sub_layer != sub_layer) {
            link = &record->next;
            continue;
        }
        if (record->known == 0 && record->rgb_explicit == 0 && record->next_known == 0 &&
            record->next_rgb_explicit == 0 && record->radiance == 0 &&
            record->rgb_radiance[0] == 0 && record->rgb_radiance[1] == 0 &&
            record->rgb_radiance[2] == 0 && record->next_radiance == 0 &&
            record->next_rgb_radiance[0] == 0 && record->next_rgb_radiance[1] == 0 &&
            record->next_rgb_radiance[2] == 0) {
            *link = record->next;
            map_cell_record_release(record, sizeof(*record));
        }
        return;
    }
}

static map_cell_light_keyframe_record_t *map_cell_light_keyframe_record(map_cell_t *cell,
                                                                        bool create) {
    HARD_ASSERT(cell != NULL);
    if (cell->light_keyframe == NULL && create) {
        cell->light_keyframe = map_cell_record_allocate(sizeof(*cell->light_keyframe));
    }
    return cell->light_keyframe;
}

static const map_cell_light_keyframe_record_t *
map_cell_light_keyframe_record_read(const map_cell_t *cell) {
    static const map_cell_light_keyframe_record_t empty;
    return cell->light_keyframe != NULL ? cell->light_keyframe : &empty;
}

static uint64_t map_cell_hash_bytes(uint64_t hash, const void *data, size_t size) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; i++) {
        hash ^= bytes[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

/** Stable semantic fingerprint used by compact MAP packet change tokens. */
static uint64_t map_cell_content_hash(const map_cell_t *cell) {
    if (cell == NULL) {
        return 0;
    }

    bool has_sparse_content = cell->layers != NULL || cell->sub_layers != NULL ||
                              cell->actors != NULL || cell->lights != NULL ||
                              cell->light_keyframe != NULL || cell->emitters != NULL ||
                              cell->stretch_dirty != 0 ||
                              cell->stretch_top_height != 0 || cell->stretch_upper_height != 0 ||
                              cell->level_support_height != 0 || cell->render_max_height != 0;
    if (!has_sparse_content) {
        return 0;
    }

    uint64_t hash = UINT64_C(14695981039346656037);
    hash = map_cell_hash_bytes(hash, &cell->stretch_dirty, sizeof(cell->stretch_dirty));
    hash = map_cell_hash_bytes(hash, &cell->stretch_top_height, sizeof(cell->stretch_top_height));
    hash =
        map_cell_hash_bytes(hash, &cell->stretch_upper_height, sizeof(cell->stretch_upper_height));
    hash =
        map_cell_hash_bytes(hash, &cell->level_support_height, sizeof(cell->level_support_height));
    hash = map_cell_hash_bytes(hash, &cell->render_max_height, sizeof(cell->render_max_height));
    for (int layer = 0; layer < NUM_REAL_LAYERS; layer++) {
        const map_cell_layer_record_t *record =
            map_cell_layer_record((map_cell_t *)cell, layer, false);
        if (record != NULL) {
            hash = map_cell_hash_bytes(hash,
                                       (const uint8_t *)record +
                                           offsetof(map_cell_layer_record_t, layer),
                                       sizeof(*record) - offsetof(map_cell_layer_record_t, layer));
        }
    }
    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        const map_cell_sublayer_record_t *sub_record =
            map_cell_sublayer_record((map_cell_t *)cell, sub_layer, false);
        if (sub_record != NULL) {
            hash = map_cell_hash_bytes(
                hash,
                (const uint8_t *)sub_record + offsetof(map_cell_sublayer_record_t, sub_layer),
                sizeof(*sub_record) - offsetof(map_cell_sublayer_record_t, sub_layer));
        }
        const map_cell_actor_record_t *actor_record =
            map_cell_actor_record((map_cell_t *)cell, sub_layer, false);
        if (actor_record != NULL) {
            hash = map_cell_hash_bytes(
                hash,
                (const uint8_t *)actor_record + offsetof(map_cell_actor_record_t, sub_layer),
                sizeof(*actor_record) - offsetof(map_cell_actor_record_t, sub_layer));
        }
        const map_cell_light_record_t *light_record =
            map_cell_light_record((map_cell_t *)cell, sub_layer, false);
        if (light_record != NULL) {
            hash = map_cell_hash_bytes(
                hash,
                (const uint8_t *)light_record + offsetof(map_cell_light_record_t, sub_layer),
                sizeof(*light_record) - offsetof(map_cell_light_record_t, sub_layer));
        }
    }
    if (cell->light_keyframe != NULL) {
        hash = map_cell_hash_bytes(hash, cell->light_keyframe, sizeof(*cell->light_keyframe));
    }
    if (cell->emitters != NULL) {
        hash = map_cell_hash_bytes(hash,
                                   cell->emitters,
                                   map_cell_emitters_size(cell->emitters->count));
    }
    return hash;
}

static uint8_t map_cell_light_rgb_bitmap(const map_cell_t *cell) {
    uint8_t bitmap = 0;
    for (const map_cell_light_record_t *record = cell->lights; record != NULL;
         record = record->next) {
        if (record->rgb_explicit) {
            bitmap |= UINT8_C(1) << record->sub_layer;
        }
    }
    return bitmap;
}

static void map_cell_release_contents(map_cell_t *cell) {
    map_cell_layer_record_t *layer = cell->layers;
    while (layer != NULL) {
        map_cell_layer_record_t *next = layer->next;
        map_cell_record_release(layer, sizeof(*layer));
        layer = next;
    }
    map_cell_sublayer_record_t *sub_layer = cell->sub_layers;
    while (sub_layer != NULL) {
        map_cell_sublayer_record_t *next = sub_layer->next;
        map_cell_record_release(sub_layer, sizeof(*sub_layer));
        sub_layer = next;
    }
    map_cell_actor_record_t *actor = cell->actors;
    while (actor != NULL) {
        map_cell_actor_record_t *next = actor->next;
        map_cell_record_release(actor, sizeof(*actor));
        actor = next;
    }
    map_cell_light_record_t *light = cell->lights;
    while (light != NULL) {
        map_cell_light_record_t *next = light->next;
        map_cell_record_release(light, sizeof(*light));
        light = next;
    }
    map_cell_record_release(cell->light_keyframe, sizeof(*cell->light_keyframe));
    map_cell_emitters_release(cell);
    cell->layers = NULL;
    cell->sub_layers = NULL;
    cell->actors = NULL;
    cell->lights = NULL;
    cell->light_keyframe = NULL;
}

static void map_cell_release(map_cell_t *cell) {
    if (cell == NULL) {
        return;
    }
    map_cell_release_contents(cell);
    map_cell_record_release(cell, sizeof(*cell));
}

static map_cell_t *map_cell_clone(const map_cell_t *source) {
    if (source == NULL) {
        return NULL;
    }
    map_cell_t *clone = map_cell_record_allocate(sizeof(*clone));
    clone->painter_identity = source->painter_identity;
    clone->fow = source->fow;
    clone->structural_fow = source->structural_fow;
    clone->stretch_dirty = source->stretch_dirty;
    clone->stretch_top_height = source->stretch_top_height;
    clone->stretch_upper_height = source->stretch_upper_height;
    clone->level_support_height = source->level_support_height;
    clone->render_max_height = source->render_max_height;
    clone->remembered_fade = source->remembered_fade;
    clone->remembered_tick = source->remembered_tick;

    for (const map_cell_layer_record_t *record = source->layers; record != NULL;
         record = record->next) {
        map_cell_layer_record_t *copy = map_cell_record_allocate(sizeof(*copy));
        *copy = *record;
        copy->next = clone->layers;
        clone->layers = copy;
    }
    for (const map_cell_sublayer_record_t *record = source->sub_layers; record != NULL;
         record = record->next) {
        map_cell_sublayer_record_t *copy = map_cell_record_allocate(sizeof(*copy));
        *copy = *record;
        copy->next = clone->sub_layers;
        clone->sub_layers = copy;
    }
    for (const map_cell_actor_record_t *record = source->actors; record != NULL;
         record = record->next) {
        map_cell_actor_record_t *copy = map_cell_record_allocate(sizeof(*copy));
        *copy = *record;
        copy->next = clone->actors;
        clone->actors = copy;
    }
    for (const map_cell_light_record_t *record = source->lights; record != NULL;
         record = record->next) {
        map_cell_light_record_t *copy = map_cell_record_allocate(sizeof(*copy));
        *copy = *record;
        copy->next = clone->lights;
        clone->lights = copy;
    }
    if (source->light_keyframe != NULL) {
        clone->light_keyframe = map_cell_record_allocate(sizeof(*clone->light_keyframe));
        *clone->light_keyframe = *source->light_keyframe;
    }
    if (source->emitters != NULL) {
        size_t size = map_cell_emitters_size(source->emitters->count);
        clone->emitters = map_cell_record_allocate(size);
        memcpy(clone->emitters, source->emitters, size);
    }
    return clone;
}

/** Clear live presentation while retaining remembered static geometry. */
static void map_cell_clear_live_state(map_cell_t *cell) {
    HARD_ASSERT(cell != NULL);
    uint8_t remembered_layer_mask = 0;
    for (int object_layer = 1; object_layer <= NUM_LAYERS; object_layer++) {
        if (map_layer_is_remembered((uint8_t)object_layer)) {
            remembered_layer_mask |= UINT8_C(1) << (object_layer - 1);
        }
    }
    uint8_t live_layer_mask = (uint8_t)~remembered_layer_mask;

    map_cell_sublayer_record_t **sub_link = &cell->sub_layers;
    while (*sub_link != NULL) {
        map_cell_sublayer_record_t *record = *sub_link;
        record->door &= (uint8_t)~live_layer_mask;
        record->exit &= (uint8_t)~live_layer_mask;
        record->priority &= (uint8_t)~live_layer_mask;
        record->secondpass &= (uint8_t)~live_layer_mask;
        if (record->door == 0 && record->exit == 0 && record->priority == 0 &&
            record->secondpass == 0 && record->stretch == 0) {
            *sub_link = record->next;
            map_cell_record_release(record, sizeof(*record));
        } else {
            sub_link = &record->next;
        }
    }

    map_cell_actor_record_t *actor = cell->actors;
    while (actor != NULL) {
        map_cell_actor_record_t *next = actor->next;
        map_cell_record_release(actor, sizeof(*actor));
        actor = next;
    }
    cell->actors = NULL;

    map_cell_layer_record_t **layer_link = &cell->layers;
    while (*layer_link != NULL) {
        map_cell_layer_record_t *record = *layer_link;
        int object_layer = record->layer % NUM_LAYERS + 1;
        if (map_layer_is_remembered((uint8_t)object_layer) ||
            (record->visibility.initialized && record->visibility.alpha != 0)) {
            layer_link = &record->next;
            continue;
        }
        *layer_link = record->next;
        map_cell_record_release(record, sizeof(*record));
    }
}

#ifdef ATRINIK_WIDGET_TESTS
/** Discard presentation light knowledge while retaining scalar cache values;
 * only the sparse-state test still needs it, since fog keeps light state. */
static void map_cell_clear_light_state(map_cell_t *cell) {
    HARD_ASSERT(cell != NULL);
    map_cell_light_record_t **link = &cell->lights;
    while (*link != NULL) {
        map_cell_light_record_t *record = *link;
        record->known = 0;
        memset(record->rgb_radiance, 0, sizeof(record->rgb_radiance));
        record->rgb_explicit = 0;
        record->next_radiance = 0;
        record->next_known = 0;
        memset(record->next_rgb_radiance, 0, sizeof(record->next_rgb_radiance));
        record->next_rgb_explicit = 0;
        if (record->radiance == 0) {
            *link = record->next;
            map_cell_record_release(record, sizeof(*record));
        } else {
            link = &record->next;
        }
    }
    map_cell_record_release(cell->light_keyframe, sizeof(*cell->light_keyframe));
    cell->light_keyframe = NULL;
}
#endif

#ifdef ATRINIK_WIDGET_TESTS
bool widget_map_sparse_state_test(void) {
    const size_t cache_side = (MAP_MAX_SIZE + MAP_RENDER_OVERSCAN * 2U) * MAP_FOW_SIZE;
    const size_t slots = cache_side * cache_side;
    map_cell_store_t *stores[MAP2_LEVELS] = {0};
    uint64_t saved_allocation_count = map_cell_allocation_count;
    uint64_t saved_allocation_bytes = map_cell_allocation_bytes;
    uint64_t saved_retained_bytes = map_cell_retained_bytes;
    uint64_t saved_peak_retained_bytes = map_cell_peak_retained_bytes;

    bool success = true;
    for (size_t level = 0; level < MAP2_LEVELS; level++) {
        stores[level] = map_cell_store_create(slots);
    }
    uint64_t empty_bytes = map_cell_retained_bytes - saved_retained_bytes;
    uint64_t expected_empty_bytes =
        MAP2_LEVELS *
        (sizeof(map_cell_store_t) + slots * (sizeof(map_cell_t *) + sizeof(map_cell_header_t)));
    success = empty_bytes == expected_empty_bytes && empty_bytes < 64U * 1024U * 1024U;

    const size_t logical_cells = MAP_MAX_SIZE * MAP_MAX_SIZE;
    size_t populated_cells = 0;
    size_t layer_records = 0;
    size_t sublayer_records = 0;
    size_t actor_records = 0;
    size_t light_records = 0;
    size_t keyframe_records = 0;
    for (size_t level = 0; level < MAP2_LEVELS && success; level++) {
        for (size_t tile = 0; tile < logical_cells; tile++) {
            map_cell_t *record = map_cell_store_slot(stores[level], tile, true);
            success = record != NULL;
            if (record == NULL) {
                break;
            }
            populated_cells++;
            map_cell_layer_record(record, GET_MAP_LAYER(LAYER_FLOOR, 0), true)->face = 1;
            layer_records++;
            if (tile % 4U == 0) {
                map_cell_layer_record(record, GET_MAP_LAYER(LAYER_WALL, 0), true)->face = 2;
                layer_records++;
            }
            if (tile < 10U) {
                map_cell_layer_record(record, GET_MAP_LAYER(LAYER_EFFECT, 0), true)->face = 3;
                layer_records++;
            }
            if (level == MAP2_DEPTH_INDEX(0) && tile < 64U) {
                map_cell_layer_record(record, GET_MAP_LAYER(LAYER_LIVING, 0), true)->face = 4;
                map_cell_actor_record_t *actor = map_cell_actor_record(record, 0, true);
                actor->target_object_count = (uint32_t)tile + 1U;
                snprintf((actor->name), sizeof((actor->name)), "actor-%" PRIu64, (uint64_t)tile);
                layer_records++;
                actor_records++;
            }
            if (tile % 16U == 0) {
                map_cell_sublayer_record(record, 0, true)->door = UINT8_C(1) << (LAYER_WALL - 1);
                sublayer_records++;
            }
            map_cell_light_record_t *light = map_cell_light_record(record, 0, true);
            light->radiance = 128;
            light->known = 1;
            light_records++;
            if (tile % 32U == 0) {
                map_cell_light_keyframe_record(record, true)->valid = 1;
                keyframe_records++;
            }
        }
    }
    uint64_t populated_bytes = map_cell_retained_bytes - saved_retained_bytes;
    uint64_t expected_populated_bytes = empty_bytes + populated_cells * sizeof(map_cell_t) +
                                        layer_records * sizeof(map_cell_layer_record_t) +
                                        sublayer_records * sizeof(map_cell_sublayer_record_t) +
                                        actor_records * sizeof(map_cell_actor_record_t) +
                                        light_records * sizeof(map_cell_light_record_t) +
                                        keyframe_records * sizeof(map_cell_light_keyframe_record_t);
    success = success && populated_bytes == expected_populated_bytes;

    map_cell_t *clear_record = map_cell_store_slot(stores[MAP2_DEPTH_INDEX(0)], 0, false);
    map_cell_clear_live_state(clear_record);
    map_cell_clear_light_state(clear_record);
    success = success &&
              map_cell_layer_record(clear_record, GET_MAP_LAYER(LAYER_FLOOR, 0), false) != NULL &&
              map_cell_layer_record(clear_record, GET_MAP_LAYER(LAYER_LIVING, 0), false) == NULL &&
              map_cell_layer_record(clear_record, GET_MAP_LAYER(LAYER_EFFECT, 0), false) == NULL &&
              map_cell_actor_record(clear_record, 0, false) == NULL &&
              map_cell_light_record_read(clear_record, 0)->radiance == 128 &&
              !map_cell_light_record_read(clear_record, 0)->known &&
              clear_record->light_keyframe == NULL;
    populated_bytes = map_cell_retained_bytes - saved_retained_bytes;
    expected_populated_bytes -= 2U * sizeof(map_cell_layer_record_t) +
                                sizeof(map_cell_actor_record_t) +
                                sizeof(map_cell_light_keyframe_record_t);
    success = success && populated_bytes == expected_populated_bytes;

    for (size_t level = 0; level < MAP2_LEVELS && success; level++) {
        size_t index = logical_cells + level;
        map_cell_store_set_fow(stores[level], index, true, false);
        bool support_changed = map_cell_store_set_support_height(stores[level], index, 17);
        support_changed &= map_cell_store_set_support_height(stores[level], index, 0);
        success = map_cell_store_slot(stores[level], index, false) == NULL &&
                  stores[level]->headers[index].fow != 0 &&
                  stores[level]->headers[index].support_height == 0 && support_changed;
    }
    success = success && map_cell_retained_bytes - saved_retained_bytes == populated_bytes;

    size_t trim_index = logical_cells + MAP2_LEVELS + 1U;
    uint64_t before_trim = map_cell_retained_bytes;
    map_cell_t *trim_owner = map_cell_store_slot(stores[MAP2_DEPTH_INDEX(0)], trim_index, true);
    map_cell_layer_record_t *trim_layer =
        map_cell_layer_record(trim_owner, GET_MAP_LAYER(LAYER_EFFECT, 0), true);
    success = success && trim_layer != NULL && map_cell_retained_bytes > before_trim;
    map_cell_layer_record_remove(trim_owner, GET_MAP_LAYER(LAYER_EFFECT, 0));
    map_cell_store_trim_slot(stores[MAP2_DEPTH_INDEX(0)], trim_index);
    success = success && map_cell_retained_bytes == before_trim &&
              stores[MAP2_DEPTH_INDEX(0)]->headers[trim_index].occupancy == 0;

    /* Expiry must clear only the visual payload, not the sparse record's
     * lookup key or next pointer. Exercise tail, middle and head records
     * with remembered floor geometry interleaved in the same cell. */
    map_cell_t *expired_owner = map_cell_store_slot(stores[MAP2_DEPTH_INDEX(0)], trim_index, true);
    const int expiry_layers[] = {LAYER_ITEM, LAYER_LIVING, LAYER_EFFECT};
    map_cell_layer_record_t *expiry_records[arraysize(expiry_layers)];
    for (size_t index = 0; index < arraysize(expiry_layers); index++) {
        map_cell_layer_record_t *record =
            map_cell_layer_record(expired_owner, GET_MAP_LAYER(expiry_layers[index], 0), true);
        record->face = (uint16_t)(index + 2);
        record->visibility.initialized = true;
        expiry_records[index] = record;
        if (index == 0) {
            map_cell_layer_record(expired_owner, GET_MAP_LAYER(LAYER_FLOOR, 0), true)->face = 1;
        }
    }
    uint64_t before_expiry = map_cell_retained_bytes;
    for (size_t index = 0; index < arraysize(expiry_layers); index++) {
        map_clear_expired_visibility_layer(expired_owner, 0, expiry_layers[index]);
        map_cell_layer_record_t *record =
            map_cell_layer_record(expired_owner, GET_MAP_LAYER(expiry_layers[index], 0), false);
        success = success && record == expiry_records[index] && record->face == 0 &&
                  record->visibility.initialized && !record->visibility.authorized &&
                  record->visibility.alpha == 0 && map_cell_retained_bytes == before_expiry;
        for (size_t other = 0; other < arraysize(expiry_layers); other++) {
            success = success && map_cell_layer_record(expired_owner,
                                                       GET_MAP_LAYER(expiry_layers[other], 0),
                                                       false) == expiry_records[other];
        }
        success =
            success &&
            map_cell_layer_record_read(expired_owner, GET_MAP_LAYER(LAYER_FLOOR, 0))->face == 1;
    }
    map_cell_store_clear_slot(stores[MAP2_DEPTH_INDEX(0)], trim_index);
    success = success && map_cell_retained_bytes == before_trim;

    for (size_t level = 0; level < MAP2_LEVELS; level++) {
        map_cell_store_destroy(stores[level]);
    }
    success = success && map_cell_retained_bytes == saved_retained_bytes;
    map_cell_allocation_count = saved_allocation_count;
    map_cell_allocation_bytes = saved_allocation_bytes;
    map_cell_retained_bytes = saved_retained_bytes;
    map_cell_peak_retained_bytes = saved_peak_retained_bytes;
    return success;
}

bool widget_map_transaction_abort_test(void) {
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        if (level_cells[level] != NULL) {
            return false;
        }
    }

    map_width = 3;
    map_height = 3;
    map_cache_origin_x = 0;
    map_cache_origin_y = 0;
    current_level_index = MAP2_DEPTH_INDEX(0);
    map_level_mask = UINT16_C(1) << current_level_index;
    if (!map_select_level(0, true)) {
        return false;
    }
    uint64_t initial_retained_bytes = map_cell_retained_bytes;
    bool success = true;

    map_cell_snapshot_t empty_snapshot;
    map_cell_snapshot(0, 0, &empty_snapshot);
    size_t middle_index = (size_t)MAP_STARTY * (map_width * MAP_FOW_SIZE) + MAP_STARTX;
    map_cell_t *empty_owner = map_cell_store_slot(cells, middle_index, true);
    success = success && !map_cell_changed(0, 0, &empty_snapshot);
    map_cell_snapshot(0, 0, &empty_snapshot);
    map_cell_layer_record(empty_owner, GET_MAP_LAYER(LAYER_FLOOR, 0), true)->face = 1;
    success = success && map_cell_changed(0, 0, &empty_snapshot);
    map_cell_store_clear_slot(cells, middle_index);
    success = success && map_cell_retained_bytes == initial_retained_bytes;

    map_set_structural_support_height(0, 0, 37);
    success = success && map_cell_store_slot(cells, middle_index, false) == NULL &&
              map_level_support_height(MAP_STARTX, MAP_STARTY, 1) == 37 &&
              map_cell_retained_bytes == initial_retained_bytes;
    map_state_transaction_begin(false);
    map_clear_cell(0, 0, true);
    map_cell_t *replacement = map_cell_store_slot(cells, middle_index, true);
    map_cell_layer_record(replacement, GET_MAP_LAYER(LAYER_EFFECT, 0), true)->face = 2;
    success = success && map_level_support_height(MAP_STARTX, MAP_STARTY, 1) == 0;
    map_state_transaction_abort();
    success = success && map_cell_store_slot(cells, middle_index, false) == NULL &&
              map_level_support_height(MAP_STARTX, MAP_STARTY, 1) == 37 &&
              map_cell_retained_bytes == initial_retained_bytes;
    map_set_structural_support_height(0, 0, 0);

    map_mark_stretch_dirty(1, 1);
    adjust_tile_stretch();
    success = success && map_cell_retained_bytes == initial_retained_bytes;

    for (size_t attempt = 0; attempt < 2; attempt++) {
        map_state_transaction_begin(false);
        map_set_fow(0, 0, true);
        map_mark_stretch_dirty(1, 1);
        map_state_transaction_abort();
        success =
            success && !map_get_fow(0, 0) && map_cell_retained_bytes == initial_retained_bytes;
    }

    map_cell_t *baseline = map_cell_store_slot(cells, middle_index, true);
    map_cell_layer_record_t *baseline_floor =
        map_cell_layer_record(baseline, GET_MAP_LAYER(LAYER_FLOOR, 0), true);
    baseline_floor->face = 7;
    map_state_transaction_begin(true);
    baseline_floor->face = 8;
    MapData.continuation.pending = true;
    MapData.continuation.total = 2;
    MapData.continuation.next = 1;
    success = success && map_state_transaction_active() && baseline_floor->face == 8;
    baseline_floor->face = 9;
    map_state_transaction_abort();
    baseline = map_cell_store_slot(cells, middle_index, false);
    success = success && !map_state_transaction_active() && !MapData.continuation.pending &&
              baseline != NULL &&
              map_cell_layer_record_read(baseline, GET_MAP_LAYER(LAYER_FLOOR, 0))->face == 7;

    map_state_transaction_begin(false);
    MapData.continuation.pending = true;
    MapData.continuation.total = 2;
    MapData.continuation.next = 1;
    map_hard_clear_abort_pending();
    success = success && !map_state_transaction_active() && !MapData.continuation.pending;
    success = success && socket_command_map_buffered_generation_test_begin();
    map_hard_clear_abort_pending();
    success = success && !socket_command_map_buffered_generation_test_pending();
    map_cell_store_clear_slot(cells, middle_index);
    success = success && map_cell_retained_bytes == initial_retained_bytes;

    map_cell_store_destroy(level_cells[current_level_index]);
    level_cells[current_level_index] = NULL;
    cells = NULL;
    map_width = 0;
    map_height = 0;
    map_level_mask = 0;
    return success;
}

bool widget_map_light_keyframe_capacity_test(void) {
    int saved_width = map_width;
    int saved_height = map_height;
    const int wire_ceiling = 32;
    uint16_t scalar[NUM_SUB_LAYERS] = {0};
    uint16_t rgb[NUM_SUB_LAYERS][3] = {{0}};

    map_width = wire_ceiling;
    map_height = wire_ceiling;
    bool success = map_light_keyframe_transaction_begin(1, 1, 2, MAP2_LIGHT_KEYFRAME_SNAP);
    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH && success; depth++) {
        for (int x = 0; x < map_width && success; x++) {
            for (int y = 0; y < map_height; y++) {
                success = map_light_keyframe_transaction_stage(depth, x, y, 0, scalar, 0, rgb);
                if (!success) {
                    break;
                }
            }
        }
    }
    success = success && !map_light_keyframe_transaction_stage(0, 0, 0, 0, scalar, 0, rgb);
    map_light_keyframe_transaction_abort();
    map_width = saved_width;
    map_height = saved_height;
    return success;
}

#endif
static map_cell_store_t *map_cell_store_create(size_t count) {
    map_cell_store_t *store = xcalloc(1, sizeof(*store));
    store->slots = xcalloc(count, sizeof(*store->slots));
    store->headers = xcalloc(count, sizeof(*store->headers));
    store->count = count;
    size_t bytes = sizeof(*store) + count * (sizeof(*store->slots) + sizeof(*store->headers));
#ifdef ATRINIK_WIDGET_TESTS
    map_cell_allocation_count += 3;
    map_cell_allocation_bytes += bytes;
#endif
    map_cell_retained_bytes += bytes;
    map_cell_peak_retained_bytes = MAX(map_cell_peak_retained_bytes, map_cell_retained_bytes);
    return store;
}

static void map_cell_store_destroy(map_cell_store_t *store) {
    if (store == NULL) {
        return;
    }
    for (size_t i = 0; i < store->count; i++) {
        map_cell_release(store->slots[i]);
    }
    map_cell_retained_bytes -=
        sizeof(*store) + store->count * (sizeof(*store->slots) + sizeof(*store->headers));
    free(store->headers);
    free(store->slots);
    free(store);
}

static map_cell_store_t *map_cell_store_clone(const map_cell_store_t *store) {
    if (store == NULL) {
        return NULL;
    }
    map_cell_store_t *clone = map_cell_store_create(store->count);
    memcpy(clone->headers, store->headers, store->count * sizeof(*store->headers));
    for (size_t i = 0; i < store->count; i++) {
        clone->slots[i] = map_cell_clone(store->slots[i]);
    }
    return clone;
}

static map_cell_t *map_cell_store_slot(map_cell_store_t *store, size_t index, bool create) {
    HARD_ASSERT(store != NULL);
    HARD_ASSERT(index < store->count);
    if (store->slots[index] == NULL && create) {
        store->slots[index] = map_cell_record_allocate(sizeof(*store->slots[index]));
        store->slots[index]->painter_identity = map_cell_next_painter_identity++;
        if (map_cell_next_painter_identity == 0) {
            map_cell_next_painter_identity = 1;
        }
        store->slots[index]->fow = store->headers[index].fow;
        store->slots[index]->structural_fow = store->headers[index].structural_fow;
        store->headers[index].occupancy = 1;
        store->headers[index].generation++;
        store->headers[index].revision++;
    }
    return store->slots[index];
}

static void map_cell_store_clear_slot(map_cell_store_t *store, size_t index) {
    HARD_ASSERT(store != NULL);
    HARD_ASSERT(index < store->count);
    if (store->slots[index] != NULL) {
        map_cell_release(store->slots[index]);
        store->slots[index] = NULL;
        store->headers[index].occupancy = 0;
        store->headers[index].revision++;
    }
}

static bool map_cell_sparse_empty(const map_cell_t *cell) {
    return cell != NULL && cell->layers == NULL && cell->sub_layers == NULL &&
           cell->actors == NULL && cell->lights == NULL && cell->light_keyframe == NULL &&
           cell->emitters == NULL &&
           cell->stretch_dirty == 0 && cell->stretch_top_height == 0 &&
           cell->stretch_upper_height == 0 && cell->level_support_height == 0 &&
           cell->render_max_height == 0;
}

static void map_cell_store_trim_slot(map_cell_store_t *store, size_t index) {
    HARD_ASSERT(store != NULL);
    HARD_ASSERT(index < store->count);
    if (map_cell_sparse_empty(store->slots[index])) {
        map_cell_store_clear_slot(store, index);
    }
}

static bool
map_cell_store_set_support_height(map_cell_store_t *store, size_t index, int16_t height) {
    HARD_ASSERT(store != NULL);
    HARD_ASSERT(index < store->count);
    map_cell_header_t *header = &store->headers[index];
    if (header->support_height == height) {
        return false;
    }
    header->support_height = height;
    header->generation++;
    header->revision++;
    return true;
}

static void map_cell_store_set_light_state(map_cell_store_t *store,
                                           size_t index,
                                           map_light_cache_state_t state) {
    HARD_ASSERT(store != NULL);
    HARD_ASSERT(index < store->count);
    if (store->headers[index].light_state == (uint8_t)state) {
        return;
    }
    store->headers[index].light_state = (uint8_t)state;
}

static void
map_cell_store_set_fow(map_cell_store_t *store, size_t index, bool fow, bool structural_fow) {
    HARD_ASSERT(store != NULL);
    HARD_ASSERT(index < store->count);
    map_cell_header_t *header = &store->headers[index];
    if ((header->fow != 0) == fow && (header->structural_fow != 0) == structural_fow) {
        return;
    }
    header->fow = fow;
    header->structural_fow = structural_fow;
    header->generation++;
    header->revision++;
    if (store->slots[index] != NULL) {
        store->slots[index]->fow = fow;
        store->slots[index]->structural_fow = structural_fow;
    }
}

/** Shared immutable-by-convention value for an absent sparse cell. */
static map_cell_t map_empty_cell;
static map_cell_t map_fow_cell = {.fow = 1};
static map_cell_t map_structural_fow_cell = {.fow = 1, .structural_fow = 1};

/** Resolve one logical slot in the circular fog-of-war cache. */
static map_cell_t *map_cache_cell_at(map_cell_store_t *level,
                                     int x,
                                     int y,
                                     int width,
                                     int height,
                                     int origin_x,
                                     int origin_y,
                                     bool create) {
    HARD_ASSERT(level != NULL);
    HARD_ASSERT(x >= 0 && x < width);
    HARD_ASSERT(y >= 0 && y < height);

    int physical_x = (x + origin_x) % width;
    int physical_y = (y + origin_y) % height;
    size_t index = (size_t)physical_y * width + physical_x;
    bool existed = level->slots[index] != NULL;
    map_cell_t *cell = map_cell_store_slot(level, index, create);
    if (cell != NULL) {
        if (create && existed) {
            level->headers[index].generation++;
            level->headers[index].revision++;
        }
        return cell;
    }
    if (level->headers[index].structural_fow) {
        return &map_structural_fow_cell;
    }
    return level->headers[index].fow ? &map_fow_cell : &map_empty_cell;
}

static map_cell_t *map_cache_cell(map_cell_store_t *level, int x, int y) {
    return map_cache_cell_at(level,
                             x,
                             y,
                             map_width * MAP_FOW_SIZE,
                             map_height * MAP_FOW_SIZE,
                             map_cache_origin_x,
                             map_cache_origin_y,
                             false);
}

static map_cell_t *map_cache_cell_mutable(map_cell_store_t *level, int x, int y) {
    return map_cache_cell_at(level,
                             x,
                             y,
                             map_width * MAP_FOW_SIZE,
                             map_height * MAP_FOW_SIZE,
                             map_cache_origin_x,
                             map_cache_origin_y,
                             true);
}

static size_t map_cache_physical_index(int x, int y) {
    int width = map_width * MAP_FOW_SIZE;
    int height = map_height * MAP_FOW_SIZE;
    HARD_ASSERT(x >= 0 && x < width);
    HARD_ASSERT(y >= 0 && y < height);
    int physical_x = (x + map_cache_origin_x) % width;
    int physical_y = (y + map_cache_origin_y) % height;
    return (size_t)physical_y * (size_t)width + (size_t)physical_x;
}

static void map_clear_live_cell(map_cell_t *cell);
static void map_state_transaction_record_physical(size_t level, int x, int y);
static void map_state_transaction_record_cell(int x, int y);
static bool map_state_transaction_should_defer_level_free(void);
static void map_dirty_lighting_fow(int dx, int dy);

/** Mark the clipped logical rectangle as explored fog. */
static void map_cache_mark_fow(map_cell_store_t *level,
                               size_t level_index,
                               int x_start,
                               int x_end,
                               int y_start,
                               int y_end,
                               int width,
                               int height) {
    x_start = MAX(0, x_start);
    x_end = MIN(width, x_end);
    y_start = MAX(0, y_start);
    y_end = MIN(height, y_end);

    for (int x = x_start; x < x_end; x++) {
        for (int y = y_start; y < y_end; y++) {
            map_state_transaction_record_physical(level_index, x, y);
            int physical_x = (x + map_cache_origin_x) % width;
            int physical_y = (y + map_cache_origin_y) % height;
            size_t index = (size_t)physical_y * width + physical_x;
            map_cell_t *cell = map_cell_store_slot(level, index, false);
            /* Cells leaving the window keep their signed base radiance,
             * keyframe, remembered occluders and coarse levels, as a soft
             * clear does; their emitters are revoked. */
            if (cell != NULL && cell->emitters != NULL && !cell->fow) {
                /* Fields of linked levels include these emitters too. */
                map_emitter_revoke_cell(level_index, cell);
            }
            if (cell != NULL && (!cell->fow || cell->structural_fow)) {
                map_clear_live_cell(cell);
            }
            map_cell_store_set_fow(level, index, true, false);
            map_cell_store_trim_slot(level, index);
        }
    }
}

#define MAP_CELL_GET(_x, _y) map_cache_cell(cells, (_x), (_y))
#define MAP_CELL_GET_MIDDLE(_x, _y) MAP_CELL_GET((_x) + MAP_STARTX, (_y) + MAP_STARTY)
#define MAP_CELL_GET_MUTABLE(_x, _y) map_cache_cell_mutable(cells, (_x), (_y))
#define MAP_CELL_GET_MIDDLE_MUTABLE(_x, _y) \
    MAP_CELL_GET_MUTABLE((_x) + MAP_STARTX, (_y) + MAP_STARTY)

/** Vertical screen projection of one linked physical map level. */
#define MAP_LEVEL_PIXEL_HEIGHT 46

/** Radius of the nearest-known light sample search around an unseen cell. */
#define MAP_LIGHTING_FOW_SEARCH_RADIUS 6
/** Keep FOW invalidation rectangles small enough for diagonal projections. */
#define MAP_LIGHTING_FOW_SEGMENT 4
/** Cover the interpolated tile and the current player-height offset. */
#define MAP_LIGHTING_FOW_MARGIN 8

/** Primary-map outlines reveal silhouettes without exposing interiors. */
#define DOOR_HINT_RADIUS 3
#define MAP_OUTLINE_COLOR "ffc64a"
#define MAP_LIVING_OUTLINE_COLOR "53d8fb"

/** Select one protocol map depth, allocating its cache on demand. */
bool map_select_level(int depth, bool create) {
    if (depth < -MAP2_MAX_DEPTH || depth > MAP2_MAX_DEPTH) {
        return false;
    }

    size_t index = (size_t)MAP2_DEPTH_INDEX(depth);
    if (level_cells[index] == NULL && create) {
        size_t count = (size_t)map_width * MAP_FOW_SIZE * (size_t)map_height * MAP_FOW_SIZE;
        level_cells[index] = map_cell_store_create(count);
    }

    current_level_index = index;
    cells = level_cells[index];
    return cells != NULL;
}

void map_set_level_mask(uint16_t mask) {
    map_level_mask = mask;

    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        size_t index = (size_t)MAP2_DEPTH_INDEX(depth);

        uint16_t bit = UINT16_C(1) << index;
        if (!(mask & bit) && level_cells[index] != NULL) {
            if (map_state_transaction_should_defer_level_free()) {
                level_lighting_revision[index]++;
                continue;
            }
            map_cell_store_destroy(level_cells[index]);
            level_cells[index] = NULL;
            level_lighting_revision[index]++;
            /* Fields of neighboring depths read its emitters too. */
            map_emitter_revoke_reach(index, LIGHT_PROFILE_RADIUS_MAX);
        }
    }

    lighting_set_level_mask(mask);
    map_select_level(0, true);
}

uint16_t map_get_level_mask(void) {
    return map_level_mask;
}

unsigned int map_active_level_count(void) {
    unsigned int count = 0;
    for (unsigned int index = 0; index < MAP2_LEVELS; index++) {
        count += (map_level_mask & (UINT16_C(1) << index)) != 0;
    }
    return count;
}
/**
 * Map animation queue.
 */
static map_anim_t *first_anim = NULL;

/**
 * Current shown map: mapname, length, etc
 */
_mapdata MapData;

/**
 * Multi-part object data.
 */
_multi_part_obj MultiArchs[16];

/** Snapshot of the bounded cache and map metadata for one MAP2 packet. */
static struct {
    bool active;
    bool full_snapshot;
    int width;
    int height;
    int origin_x;
    int origin_y;
    int64_t scroll_x;
    int64_t scroll_y;
    size_t current_level_index;
    uint16_t level_mask;
    uint64_t lighting_revision[MAP2_LEVELS];
    uint64_t emitter_revision[MAP2_LEVELS];
    /** Each emitter field's validity and build revision at the start, so an
     * abort restores the fields the update's changes had revoked. */
    bool field_valid[MAP2_LEVELS];
    uint64_t field_revision[MAP2_LEVELS];
    map_cell_store_t *original_levels[MAP2_LEVELS];
    map_cell_store_t *full_snapshot_levels[MAP2_LEVELS];
    map_anim_t *animations;
    _mapdata map_data;
    uint32_t *region_fow_bitmap;
    size_t region_fow_bitmap_size;
    region_map_fow_tile_t *region_fow_tiles;
    size_t region_fow_tile_count;
    struct {
        size_t level;
        size_t index;
        bool existed;
        map_cell_header_t header;
        map_cell_t *value;
    } *cells;
    size_t cells_count;
    size_t cells_capacity;
    bool ambient_clear;
    int ambient_scroll_x;
    int ambient_scroll_y;
    bool clear_target;
    /** The update moved the cache: fragments still to solve address the
     * window before it, so the solve is cancelled once the move commits. */
    bool celestial_cancel;
} map_state_transaction;

static bool map_state_transaction_should_defer_level_free(void) {
    return map_state_transaction.active && !map_state_transaction.full_snapshot;
}

static void map_state_transaction_release_snapshot(void) {
    for (size_t i = 0; i < arraysize(map_state_transaction.full_snapshot_levels); i++) {
        map_cell_store_destroy(map_state_transaction.full_snapshot_levels[i]);
        map_state_transaction.full_snapshot_levels[i] = NULL;
    }
    map_anim_t *animation = map_state_transaction.animations;
    while (animation != NULL) {
        map_anim_t *next = animation->next;
        free(animation);
        animation = next;
    }
    map_state_transaction.animations = NULL;
    free(map_state_transaction.region_fow_bitmap);
    map_state_transaction.region_fow_bitmap = NULL;
    map_state_transaction.region_fow_bitmap_size = 0;
    for (size_t i = 0; i < map_state_transaction.region_fow_tile_count; i++) {
        free(map_state_transaction.region_fow_tiles[i].path);
    }
    free(map_state_transaction.region_fow_tiles);
    map_state_transaction.region_fow_tiles = NULL;
    map_state_transaction.region_fow_tile_count = 0;
    for (size_t i = 0; i < map_state_transaction.cells_count; i++) {
        map_cell_release(map_state_transaction.cells[i].value);
    }
    free(map_state_transaction.cells);
    map_state_transaction.cells = NULL;
    map_state_transaction.cells_count = 0;
    map_state_transaction.cells_capacity = 0;
}

static map_anim_t *map_anims_clone(void) {
    map_anim_t *clone_head = NULL;
    map_anim_t *clone_tail = NULL;

    for (map_anim_t *animation = first_anim; animation != NULL; animation = animation->next) {
        map_anim_t *clone = xmalloc(sizeof(*clone));
        *clone = *animation;
        clone->prev = clone_tail;
        clone->next = NULL;
        if (clone_tail == NULL) {
            clone_head = clone;
        } else {
            clone_tail->next = clone;
        }
        clone_tail = clone;
    }

    return clone_head;
}

static void map_state_transaction_snapshot_region_fow(void) {
    region_map_t *region_map = MapData.region_map;
    if (region_map == NULL || region_map->fow == NULL) {
        return;
    }

    if (region_map->fow->bitmap != NULL) {
        map_state_transaction.region_fow_bitmap_size = RM_MAP_FOW_BITMAP_SIZE(region_map);
        map_state_transaction.region_fow_bitmap =
            xmalloc(map_state_transaction.region_fow_bitmap_size);
        memcpy(map_state_transaction.region_fow_bitmap,
               region_map->fow->bitmap,
               map_state_transaction.region_fow_bitmap_size);
    }

    if (region_map->fow->tiles == NULL) {
        return;
    }

    map_state_transaction.region_fow_tile_count = utarray_len(region_map->fow->tiles);
    if (map_state_transaction.region_fow_tile_count == 0) {
        return;
    }

    map_state_transaction.region_fow_tiles =
        xcalloc(map_state_transaction.region_fow_tile_count,
                sizeof(*map_state_transaction.region_fow_tiles));
    for (size_t i = 0; i < map_state_transaction.region_fow_tile_count; i++) {
        region_map_fow_tile_t *source =
            (region_map_fow_tile_t *)utarray_eltptr(region_map->fow->tiles, i);
        map_state_transaction.region_fow_tiles[i] = *source;
        map_state_transaction.region_fow_tiles[i].path = xstrdup(source->path);
    }
}

static void map_state_transaction_restore_region_fow(void) {
    region_map_t *region_map = MapData.region_map;
    if (region_map == NULL || region_map->fow == NULL) {
        return;
    }

    if (map_state_transaction.region_fow_bitmap != NULL && region_map->fow->bitmap != NULL) {
        memcpy(region_map->fow->bitmap,
               map_state_transaction.region_fow_bitmap,
               map_state_transaction.region_fow_bitmap_size);
    }

    if (region_map->fow->tiles == NULL) {
        return;
    }

    for (size_t i = 0; i < utarray_len(region_map->fow->tiles); i++) {
        region_map_fow_tile_t *tile =
            (region_map_fow_tile_t *)utarray_eltptr(region_map->fow->tiles, i);
        free(tile->path);
    }
    utarray_clear(region_map->fow->tiles);
    for (size_t i = 0; i < map_state_transaction.region_fow_tile_count; i++) {
        utarray_push_back(region_map->fow->tiles, &map_state_transaction.region_fow_tiles[i]);
        map_state_transaction.region_fow_tiles[i].path = NULL;
    }
}

void map_state_transaction_begin(bool full_snapshot) {
    HARD_ASSERT(!map_state_transaction.active);

    map_state_transaction.full_snapshot = full_snapshot;
    map_state_transaction.width = map_width;
    map_state_transaction.height = map_height;
    map_state_transaction.origin_x = map_cache_origin_x;
    map_state_transaction.origin_y = map_cache_origin_y;
    map_state_transaction.scroll_x = map_cache_scroll_x;
    map_state_transaction.scroll_y = map_cache_scroll_y;
    map_state_transaction.current_level_index = current_level_index;
    map_state_transaction.level_mask = map_level_mask;
    map_state_transaction.map_data = MapData;
    map_state_transaction.animations = map_anims_clone();
    map_state_transaction_snapshot_region_fow();
    memcpy(map_state_transaction.original_levels, level_cells, sizeof(level_cells));
    memcpy(map_state_transaction.lighting_revision,
           level_lighting_revision,
           sizeof(level_lighting_revision));
    memcpy(map_state_transaction.emitter_revision,
           level_emitter_revision,
           sizeof(level_emitter_revision));
    for (size_t level = 0; level < MAP2_LEVELS; level++) {
        map_state_transaction.field_valid[level] = map_client_lighting_fields[level].valid;
        map_state_transaction.field_revision[level] = map_client_lighting_fields[level].revision;
    }
    map_state_transaction.ambient_clear = false;
    map_state_transaction.ambient_scroll_x = 0;
    map_state_transaction.ambient_scroll_y = 0;
    map_state_transaction.clear_target = false;
    map_state_transaction.celestial_cancel = false;

    if (full_snapshot) {
        for (size_t i = 0; i < arraysize(level_cells); i++) {
            if (level_cells[i] == NULL) {
                continue;
            }
            map_state_transaction.full_snapshot_levels[i] = map_cell_store_clone(level_cells[i]);
        }
    }

    map_state_transaction.active = true;
}

bool map_state_transaction_active(void) {
    return map_state_transaction.active;
}

static void map_visibility_reconcile_actors(void);

void map_state_transaction_commit(void) {
    if (!map_state_transaction.active) {
        return;
    }

    if (!map_state_transaction.full_snapshot) {
        for (size_t i = 0; i < arraysize(level_cells); i++) {
            if (!(map_level_mask & (UINT16_C(1) << i))) {
                /* A depth whose destruction was deferred to commit is
                 * revoked now, so a reused store address cannot revive its
                 * emitter field. */
                if (level_cells[i] != NULL) {
                    map_emitter_revoke_reach(i, LIGHT_PROFILE_RADIUS_MAX);
                }
                map_cell_store_destroy(level_cells[i]);
                level_cells[i] = NULL;
            }
        }
    }

    map_visibility_reconcile_actors();

    bool region_changed =
        strcmp(map_state_transaction.map_data.region_name, MapData.region_name) != 0;
    bool ambient_clear = map_state_transaction.ambient_clear;
    int ambient_scroll_x = map_state_transaction.ambient_scroll_x;
    int ambient_scroll_y = map_state_transaction.ambient_scroll_y;
    bool clear_target = map_state_transaction.clear_target;
    bool celestial_cancel = map_state_transaction.celestial_cancel;
    map_state_transaction_release_snapshot();
    map_state_transaction.active = false;
    if (celestial_cancel) {
        client_celestial_cancel();
    }
    if (region_changed) {
        region_map_update(MapData.region_map, MapData.region_name);
    }
    if (ambient_clear) {
        gpu_map_renderer_invalidate_target(false);
        sound_ambient_clear();
    } else if (ambient_scroll_x != 0 || ambient_scroll_y != 0) {
        sound_ambient_mapcroll(ambient_scroll_x, ambient_scroll_y);
    }
    if (clear_target) {
        cpl.target_object_index = 0;
    }
}

void map_state_transaction_abort(void) {
    if (!map_state_transaction.active) {
        return;
    }

    if (map_state_transaction.full_snapshot) {
        for (size_t i = 0; i < arraysize(level_cells); i++) {
            map_cell_store_destroy(level_cells[i]);
            level_cells[i] = map_state_transaction.full_snapshot_levels[i];
            map_state_transaction.full_snapshot_levels[i] = NULL;
        }
    } else {
        for (size_t i = 0; i < map_state_transaction.cells_count; i++) {
            size_t level = map_state_transaction.cells[i].level;
            size_t index = map_state_transaction.cells[i].index;
            if (level_cells[level] != NULL) {
                if (map_state_transaction.cells[i].existed) {
                    map_cell_release(level_cells[level]->slots[index]);
                    level_cells[level]->slots[index] =
                        map_cell_clone(map_state_transaction.cells[i].value);
                } else {
                    map_cell_store_clear_slot(level_cells[level], index);
                }
                level_cells[level]->headers[index] = map_state_transaction.cells[i].header;
            }
        }
        for (size_t i = 0; i < arraysize(level_cells); i++) {
            if (level_cells[i] != map_state_transaction.original_levels[i]) {
                map_cell_store_destroy(level_cells[i]);
                level_cells[i] = map_state_transaction.original_levels[i];
            }
        }
    }

    map_width = map_state_transaction.width;
    map_height = map_state_transaction.height;
    map_cache_origin_x = map_state_transaction.origin_x;
    map_cache_origin_y = map_state_transaction.origin_y;
    map_cache_scroll_x = map_state_transaction.scroll_x;
    map_cache_scroll_y = map_state_transaction.scroll_y;
    current_level_index = map_state_transaction.current_level_index;
    map_level_mask = map_state_transaction.level_mask;
    memcpy(level_lighting_revision,
           map_state_transaction.lighting_revision,
           sizeof(level_lighting_revision));
    /* The restored cells are the ones the saved revisions describe; a field
     * built meanwhile holds a newer clock value and is rebuilt, while fields
     * of untouched levels stay valid, so a no-op abort relights nothing. */
    memcpy(level_emitter_revision,
           map_state_transaction.emitter_revision,
           sizeof(level_emitter_revision));
    /* A field the update's changes revoked, but which was not rebuilt
     * meanwhile and was built on the store now restored, describes the
     * restored cells again: it is valid, so the abort does not leave its
     * depth on coarse light until the per-frame rebuild budget reaches it. */
    for (size_t level = 0; level < MAP2_LEVELS; level++) {
        map_client_lighting_field_t *field = &map_client_lighting_fields[level];
        if (!field->valid && map_state_transaction.field_valid[level] &&
            field->revision == map_state_transaction.field_revision[level] &&
            field->store == level_cells[level]) {
            field->valid = true;
        }
    }
    MapData = map_state_transaction.map_data;
    map_state_transaction_restore_region_fow();
    cells = level_cells[current_level_index];
    lighting_set_level_mask(map_level_mask);
    map_anims_clear();
    first_anim = map_state_transaction.animations;
    map_state_transaction.animations = NULL;

    map_state_transaction_release_snapshot();
    map_state_transaction.active = false;
}

/** Journal one cache cell before a normal MAP2 transaction mutates it. */
static void map_state_transaction_record_physical(size_t level, int x, int y) {
    if (!map_state_transaction.active || map_state_transaction.full_snapshot ||
        level >= arraysize(level_cells)) {
        return;
    }

    int width = map_width * MAP_FOW_SIZE;
    int height = map_height * MAP_FOW_SIZE;
    if (level_cells[level] == NULL || width <= 0 || height <= 0 || x < 0 || x >= width || y < 0 ||
        y >= height) {
        return;
    }

    int physical_x = (x + map_cache_origin_x) % width;
    int physical_y = (y + map_cache_origin_y) % height;
    size_t index = (size_t)physical_y * (size_t)width + (size_t)physical_x;
    for (size_t i = 0; i < map_state_transaction.cells_count; i++) {
        if (map_state_transaction.cells[i].level == level &&
            map_state_transaction.cells[i].index == index) {
            return;
        }
    }

    if (map_state_transaction.cells_count == map_state_transaction.cells_capacity) {
        map_state_transaction.cells_capacity = map_state_transaction.cells_capacity == 0
                                                   ? 64
                                                   : map_state_transaction.cells_capacity * 2;
        map_state_transaction.cells = xreallocarray(map_state_transaction.cells,
                                                    map_state_transaction.cells_capacity,
                                                    sizeof(*map_state_transaction.cells));
    }
    size_t snapshot = map_state_transaction.cells_count++;
    map_state_transaction.cells[snapshot].level = level;
    map_state_transaction.cells[snapshot].index = index;
    map_state_transaction.cells[snapshot].header = level_cells[level]->headers[index];
    map_cell_t *cell = map_cell_store_slot(level_cells[level], index, false);
    map_state_transaction.cells[snapshot].existed = cell != NULL;
    map_state_transaction.cells[snapshot].value = map_cell_clone(cell);
}

static void map_state_transaction_record_cell(int x, int y) {
    map_state_transaction_record_physical(current_level_index, x + MAP_STARTX, y + MAP_STARTY);
}

/**
 * Holds coordinates of the last map square the mouse was over.
 */
static int old_map_mouse_x = -1, old_map_mouse_y = -1;
/**
 * If true, show the mouse map square indicator.
 */
static bool map_show_mouse = false;
/**
 * When the right button was pressed on the map widget. -1 = not
 * pressed.
 */
static int right_click_ticks = -1;

/**
 * If true, will print tile coordinates.
 */
static bool tiles_debug = false;

#ifdef ATRINIK_WIDGET_TESTS
static bool map_interaction_test_active;
static int map_interaction_test_moves;
static int map_interaction_test_targets;
static packet_struct *map_interaction_test_target_packet;
static int map_interaction_test_talks;
static bool map_interaction_test_target_available;
static map_target_struct map_interaction_test_mouse_target;
static packet_struct *map_interaction_test_talk_packet;
static bool map_ui_test_active;
static int map_ui_test_names;
static int map_ui_test_targets;
static bool map_animation_test_active;
static int map_animation_test_damage_draws;
static int map_animation_test_kill_draws;
static int map_animation_test_elevated_draws;
static int map_animation_test_source_floor_height;
static int map_animation_test_player_floor_height;
static int map_animation_test_layer_content_draws;
static int map_animation_test_expected_depth;
static int map_animation_test_expected_sub_layer;
static SDL_Surface *map_animation_test_death_texture;
#endif

static int get_top_floor_height(map_cell_t *cell, int sub_layer);

/**
 * Description of the --tiles_debug command.
 */
static const char *clioptions_option_tiles_debug_desc =
    "Enable map tiles debugging (shows tile coordinates).";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_tiles_debug(const char *arg, char **errmsg) {
    tiles_debug = true;
    return true;
}

/** Parse the complete fixed-size multipart geometry table. */
static bool load_mapdef_line(const char *line, _multi_part_obj *object) {
    int values[34];
    const char *cursor = line;

    for (size_t i = 0; i < arraysize(values); i++) {
        while (isspace((unsigned char)*cursor)) {
            cursor++;
        }
        if (*cursor == '\0') {
            return false;
        }

        errno = 0;
        char *end;
        long value = strtol(cursor, &end, 10);
        int minimum = i < 2 ? 0 : -4096;
        if (errno != 0 || end == cursor || value < minimum || value > 4096) {
            return false;
        }
        values[i] = (int)value;
        cursor = end;
    }
    while (isspace((unsigned char)*cursor)) {
        cursor++;
    }
    if (*cursor != '\0') {
        return false;
    }

    object->xlen = values[0];
    object->ylen = values[1];
    for (size_t i = 0; i < arraysize(object->part); i++) {
        object->part[i].xoff = values[2 + i * 2];
        object->part[i].yoff = values[3 + i * 2];
    }
    return true;
}

static bool load_mapdef_stream(FILE *stream) {
    _multi_part_obj parsed[arraysize(MultiArchs)];
    char line[MAX_BUF];
    memset(parsed, 0, sizeof(parsed));

    for (size_t i = 0; i < arraysize(parsed); i++) {
        if (fgets(line, sizeof(line), stream) == NULL) {
            return false;
        }
        if (strchr(line, '\n') == NULL && !feof(stream)) {
            return false;
        }
        char *newline = strchr(line, '\n');
        if (newline != NULL) {
            *newline = '\0';
        }
        size_t line_length = strlen(line);
        if (line_length != 0 && line[line_length - 1] == '\r') {
            line[line_length - 1] = '\0';
        }
        if (!load_mapdef_line(line, &parsed[i])) {
            return false;
        }
    }

    while (fgets(line, sizeof(line), stream) != NULL) {
        for (const char *cp = line; *cp != '\0'; cp++) {
            if (!isspace((unsigned char)*cp)) {
                return false;
            }
        }
    }
    if (ferror(stream)) {
        return false;
    }

    memcpy(MultiArchs, parsed, sizeof(parsed));
    return true;
}

bool load_mapdef_file(const char *path) {
    HARD_ASSERT(path != NULL);

    FILE *stream = fopen(path, "r");
    if (stream == NULL) {
        return false;
    }
    bool success = load_mapdef_stream(stream);
    if (fclose(stream) != 0) {
        success = false;
    }
    return success;
}

void map_cell_snapshot(int x, int y, map_cell_snapshot_t *snapshot) {
    HARD_ASSERT(snapshot != NULL);
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    const map_cell_header_t *header = &cells->headers[index];
    *snapshot = (map_cell_snapshot_t){
        .content_hash = map_cell_content_hash(cells->slots[index]),
        .support_height = header->support_height,
        .fow = header->fow,
        .structural_fow = header->structural_fow,
        .occluder = header->occluder,
        .occluder_horizontal = header->occluder_horizontal,
        .occluder_vertical = header->occluder_vertical,
        .client_light_known = header->client_light_known,
    };
    memcpy(snapshot->local_light, header->local_light, sizeof(snapshot->local_light));
}

bool map_cell_changed(int x, int y, const map_cell_snapshot_t *snapshot) {
    HARD_ASSERT(snapshot != NULL);
    map_cell_snapshot_t current;
    map_cell_snapshot(x, y, &current);
    return snapshot->content_hash != current.content_hash ||
           snapshot->support_height != current.support_height || snapshot->fow != current.fow ||
           snapshot->structural_fow != current.structural_fow ||
           memcmp(snapshot->local_light, current.local_light, sizeof(current.local_light)) != 0 ||
           snapshot->occluder != current.occluder ||
           snapshot->occluder_horizontal != current.occluder_horizontal ||
           snapshot->occluder_vertical != current.occluder_vertical ||
           snapshot->client_light_known != current.client_light_known;
}

/**
 * Loads multi-arch object data offsets.
 */
void load_mapdef_dat(void) {

    clioption_t *cli;
    CLIOPTIONS_CREATE(cli, tiles_debug, "Enable map tiles debugging");

    FILE *stream = path_fopen(ARCHDEF_FILE, "r");

    if (stream == NULL) {
        LOG(BUG, "Can't open file %s", ARCHDEF_FILE);
        return;
    }
    if (!load_mapdef_stream(stream)) {
        LOG(BUG, "Invalid multipart geometry in %s", ARCHDEF_FILE);
    }

    fclose(stream);
}

/**
 * Clear the map.
 * @param hard
 * Hard reset
 */
static void map_hard_clear_abort_pending(void) {
    socket_command_map_abort_pending();
    gpu_map_renderer_invalidate_target(false);
    gpu_map_renderer_invalidate_target(true);
    minimap_invalidate_map_generation();
}

/**
 * Cancel the celestial solve because the cache it writes into moved, was
 * replaced or remapped its depths: fragments still to solve address the
 * old cache. Inside a MAP2 transaction the cancel waits for the commit, since
 * an abort restores that cache and the solve may go on.
 */
static void map_celestial_cancel_request(void) {
    if (map_state_transaction.active) {
        map_state_transaction.celestial_cancel = true;
    } else {
        client_celestial_cancel();
    }
}

void clear_map(bool hard) {
    map_celestial_cancel_request();
    /* Slots cleared in place keep the cache origin, so the emitter field must
     * not mistake the next map's cells for the previous ones. */
    for (size_t level = 0; level < MAP2_LEVELS; level++) {
        map_emitter_revoke(level);
    }
    if (hard) {
        map_hard_clear_abort_pending();
    } else {
        map_light_keyframe_transaction_abort();
    }

    /* Cache the map width and height. */
    map_width = MAP_LOOK_TO_WIRE_SIZE(setting_get_int(OPT_CAT_MAP, OPT_MAP_WIDTH));
    map_height = MAP_LOOK_TO_WIRE_SIZE(setting_get_int(OPT_CAT_MAP, OPT_MAP_HEIGHT));

    for (size_t i = 0; i < arraysize(level_cells); i++) {
        if (level_cells[i] != NULL) {
            for (size_t cell = 0; cell < level_cells[i]->count; cell++) {
                map_cell_store_clear_slot(level_cells[i], cell);
                memset(&level_cells[i]->headers[cell], 0, sizeof(level_cells[i]->headers[cell]));
            }
            level_lighting_revision[i]++;
        }
    }

    map_level_mask = UINT16_C(1) << MAP2_DEPTH_INDEX(0);
    map_protocol_continuation_reset(&MapData.continuation);
    MapData.light_keyframe_generation = 0;
    MapData.light_keyframe_start_seconds = 0;
    MapData.light_keyframe_end_seconds = 0;
    MapData.light_keyframe_flags = 0;
    MapData.light_keyframe_valid = false;
    map_temporal_lighting_bucket = UINT64_MAX;
    map_cache_origin_x = 0;
    map_cache_origin_y = 0;
    map_select_level(0, true);
    if (map_state_transaction.active) {
        map_state_transaction.ambient_clear = true;
        map_state_transaction.ambient_scroll_x = 0;
        map_state_transaction.ambient_scroll_y = 0;
    } else {
        gpu_map_renderer_invalidate_target(false);
        sound_ambient_clear();
    }
    map_anims_clear();

    if (hard) {
        region_map_reset(MapData.region_map);
        MapData.region_name[0] = '\0';
        MapData.region_longname[0] = '\0';
        MapData.region_has_map = false;
    }
}

/**
 * Update map size.
 *
 * @param w
 * New width.
 * @param h
 * New height.
 */
void map_update_size(int w, int h) {
    int old_w = map_width;
    int old_h = map_height;

    if (w != 0) {
        map_width = w;
    }

    if (h != 0) {
        map_height = h;
    }

    display_mapscroll((old_w - map_width) * (MAP_FOW_SIZE / 2),
                      (old_h - map_height) * (MAP_FOW_SIZE / 2),
                      old_w * MAP_FOW_SIZE,
                      old_h * MAP_FOW_SIZE);
}

/**
 * Scroll the map.
 * @param dx
 * X offset.
 * @param dy
 * Y offset.
 * @param old_w
 * Old width. 0 if width hasn't changed.
 * @param old_h
 * Old height. 0 if height hasn't changed.
 */
void display_mapscroll(int dx, int dy, int old_w, int old_h) {
    map_redraw_request(MAP_REDRAW_REASON_SCROLL);
    int width = map_width * MAP_FOW_SIZE;
    int height = map_height * MAP_FOW_SIZE;

    if (dx != 0 || dy != 0 || (old_w != 0 && old_h != 0 && (old_w != width || old_h != height))) {
        map_celestial_cancel_request();
    }

    if (old_w != 0 && old_h != 0 && (old_w != width || old_h != height)) {
        int old_origin_x = map_cache_origin_x;
        int old_origin_y = map_cache_origin_y;

        for (size_t level = 0; level < arraysize(level_cells); level++) {
            if (level_cells[level] == NULL) {
                continue;
            }

            map_cell_store_t *old_cells = level_cells[level];
            map_cell_store_t *new_cells = map_cell_store_create((size_t)width * height);
            for (int x = 0; x < width; x++) {
                for (int y = 0; y < height; y++) {
                    int source_x = x + dx;
                    int source_y = y + dy;
                    if (source_x < 0 || source_x >= old_w || source_y < 0 || source_y >= old_h) {
                        continue;
                    }

                    int physical_x = (source_x + old_origin_x) % old_w;
                    int physical_y = (source_y + old_origin_y) % old_h;
                    size_t old_index = (size_t)physical_y * old_w + physical_x;
                    size_t new_index = (size_t)y * width + x;
                    new_cells->headers[new_index] = old_cells->headers[old_index];
                    map_cell_t *source = map_cell_store_slot(old_cells, old_index, false);
                    if (source != NULL) {
                        new_cells->slots[new_index] = map_cell_clone(source);
                    }
                }
            }

            map_cell_store_destroy(old_cells);
            level_cells[level] = new_cells;
            level_lighting_revision[level]++;
            map_emitter_revoke(level);
        }

        map_cache_origin_x = 0;
        map_cache_origin_y = 0;
    } else {
        if (abs(dx) >= width || abs(dy) >= height) {
            for (size_t level = 0; level < arraysize(level_cells); level++) {
                if (level_cells[level] != NULL) {
                    for (size_t cell = 0; cell < level_cells[level]->count; cell++) {
                        map_cell_store_clear_slot(level_cells[level], cell);
                        memset(&level_cells[level]->headers[cell],
                               0,
                               sizeof(level_cells[level]->headers[cell]));
                    }
                    level_lighting_revision[level]++;
                    /* The origin may not move, so the store alone must stop
                     * matching a field built from the discarded cells. */
                    map_emitter_revoke(level);
                }
            }
            map_cache_origin_x = 0;
            map_cache_origin_y = 0;
        } else if (dx != 0 || dy != 0) {
            map_cache_origin_x = (map_cache_origin_x + dx + width) % width;
            map_cache_origin_y = (map_cache_origin_y + dy + height) % height;
            map_cache_scroll_x += dx;
            map_cache_scroll_y += dy;

            int view_x = map_width * (MAP_FOW_SIZE / 2);
            int view_y = map_height * (MAP_FOW_SIZE / 2);
            for (size_t level = 0; level < arraysize(level_cells); level++) {
                if (level_cells[level] == NULL) {
                    continue;
                }

                map_cell_store_t *level_cells_current = level_cells[level];

                /* Clear only the cache strips newly exposed by the scroll.
                 * The old implementation allocated and copied the complete
                 * five-window FOW cache for every map level on every step. */
                int clear_x_start = dx > 0 ? width - dx : 0;
                int clear_x_end = dx > 0 ? width : -dx;
                for (int x = clear_x_start; x < clear_x_end; x++) {
                    for (int y = 0; y < height; y++) {
                        map_state_transaction_record_physical(level, x, y);
                        int physical_x = (x + map_cache_origin_x) % width;
                        int physical_y = (y + map_cache_origin_y) % height;
                        size_t index = (size_t)physical_y * width + physical_x;
                        map_cell_store_clear_slot(level_cells_current, index);
                        memset(&level_cells_current->headers[index],
                               0,
                               sizeof(level_cells_current->headers[index]));
                    }
                }

                int clear_y_start = dy > 0 ? height - dy : 0;
                int clear_y_end = dy > 0 ? height : -dy;
                for (int y = clear_y_start; y < clear_y_end; y++) {
                    for (int x = 0; x < width; x++) {
                        map_state_transaction_record_physical(level, x, y);
                        int physical_x = (x + map_cache_origin_x) % width;
                        int physical_y = (y + map_cache_origin_y) % height;
                        size_t index = (size_t)physical_y * width + physical_x;
                        map_cell_store_clear_slot(level_cells_current, index);
                        memset(&level_cells_current->headers[index],
                               0,
                               sizeof(level_cells_current->headers[index]));
                    }
                }

                /* Cells leaving the visible window become explored FOW. The
                 * rest of the history already carries its prior FOW state. */
                int shifted_view_x = view_x - dx;
                int shifted_view_y = view_y - dy;
                int fow_x_start = dx > 0 ? shifted_view_x : view_x + map_width;
                int fow_x_end = dx > 0 ? view_x : shifted_view_x + map_width;
                map_cache_mark_fow(level_cells_current,
                                   level,
                                   fow_x_start,
                                   fow_x_end,
                                   shifted_view_y,
                                   shifted_view_y + map_height,
                                   width,
                                   height);

                int fow_y_start = dy > 0 ? shifted_view_y : view_y + map_height;
                int fow_y_end = dy > 0 ? view_y : shifted_view_y + map_height;
                map_cache_mark_fow(level_cells_current,
                                   level,
                                   shifted_view_x,
                                   shifted_view_x + map_width,
                                   fow_y_start,
                                   fow_y_end,
                                   width,
                                   height);
            }
        }

        lighting_scroll((dy - dx) * MAP_TILE_YOFF, -(dx + dy) * MAP_TILE_XOFF);
        map_dirty_lighting_fow(dx, dy);
    }

    map_select_level(0, true);

    if (map_state_transaction.active) {
        if (!map_state_transaction.ambient_clear) {
            map_state_transaction.ambient_scroll_x += dx;
            map_state_transaction.ambient_scroll_y += dy;
        }
        map_state_transaction.clear_target = true;
    } else {
        sound_ambient_mapcroll(dx, dy);
        cpl.target_object_index = 0;
    }
    map_anims_mapscroll(dx, dy);
}

/** Shift independently cached levels after moving through an up/down link. */
void map_level_scroll(int dz) {
    if (dz == 0) {
        return;
    }
    /* Depth stores are remapped under any fragment still to solve. */
    map_celestial_cancel_request();

    map_cell_store_t *shifted[MAP2_LEVELS] = {0};
    uint64_t shifted_revisions[MAP2_LEVELS] = {0};
    /* Emitter fields move with their stores, so a level scroll rebuilds none. */
    map_client_lighting_field_t shifted_fields[MAP2_LEVELS] = {0};
    uint64_t shifted_emitter_revisions[MAP2_LEVELS];
    for (size_t i = 0; i < MAP2_LEVELS; i++) {
        /* A depth without a source store starts a fresh field. */
        shifted_emitter_revisions[i] = ++level_emitter_clock;
    }
    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        int source_depth = depth + dz;

        if (source_depth >= -MAP2_MAX_DEPTH && source_depth <= MAP2_MAX_DEPTH) {
            shifted[MAP2_DEPTH_INDEX(depth)] = level_cells[MAP2_DEPTH_INDEX(source_depth)];
            shifted_revisions[MAP2_DEPTH_INDEX(depth)] =
                level_lighting_revision[MAP2_DEPTH_INDEX(source_depth)];
            /* The emitter field's revision moves with its store. */
            shifted_emitter_revisions[MAP2_DEPTH_INDEX(depth)] =
                level_emitter_revision[MAP2_DEPTH_INDEX(source_depth)];
            shifted_fields[MAP2_DEPTH_INDEX(depth)] =
                map_client_lighting_fields[MAP2_DEPTH_INDEX(source_depth)];
            map_client_lighting_fields[MAP2_DEPTH_INDEX(source_depth)].cells = NULL;
            /* A field whose vertical reach read a depth the shift drops keeps
             * that depth's emitters, which no revision can revoke any more:
             * it rebuilds instead. */
            int reach = MIN(LIGHT_PROFILE_RADIUS_MAX, 2 * MAP2_MAX_DEPTH);
            for (int read = source_depth - reach; read <= source_depth + reach; read++) {
                int destination = read - dz;
                if (read >= -MAP2_MAX_DEPTH && read <= MAP2_MAX_DEPTH &&
                    (destination < -MAP2_MAX_DEPTH || destination > MAP2_MAX_DEPTH)) {
                    shifted_fields[MAP2_DEPTH_INDEX(depth)].valid = false;
                    break;
                }
            }
            level_cells[MAP2_DEPTH_INDEX(source_depth)] = NULL;
        }
    }

    for (size_t i = 0; i < arraysize(level_cells); i++) {
        map_cell_store_destroy(level_cells[i]);
        level_cells[i] = shifted[i];
        level_lighting_revision[i] = shifted_revisions[i];
        level_emitter_revision[i] = shifted_emitter_revisions[i];
        free(map_client_lighting_fields[i].cells);
        map_client_lighting_fields[i] = shifted_fields[i];
    }

    if (dz > 0) {
        map_level_mask >>= dz;
    } else {
        map_level_mask <<= -dz;
    }
    map_level_mask &= (UINT16_C(1) << MAP2_LEVELS) - 1;
    lighting_level_scroll(dz);
    map_select_level(0, true);
    map_anims_clear();
}

/**
 * Update map's name.
 * @param name
 * New map name.
 */
void update_map_name(const char *name) {
    snprintf(MapData.name_new, sizeof(MapData.name_new), "%s", name);
    rich_presence_zone_changed();
}

/**
 * Update map's weather.
 * @param weather
 * New weather.
 */
void update_map_weather(const char *weather) {
    effect_start(weather);
}

/**
 * Update map's height difference rendering flag.
 */
void update_map_height_diff(uint8_t height_diff) {
    MapData.height_diff = height_diff;
}

/**
 * Update map's region name.
 * @param region_name
 * New region name.
 */
void update_map_region_name(const char *region_name) {
    if (strcmp(MapData.region_name, region_name) == 0) {
        return;
    }

    snprintf((MapData.region_name), sizeof((MapData.region_name)), "%s", region_name);
    if (!map_state_transaction.active) {
        region_map_update(MapData.region_map, region_name);
    }
}

/**
 * Update map's region long name.
 * @param region_longname
 * New region long name.
 */
void update_map_region_longname(const char *region_longname) {
    snprintf((MapData.region_longname), sizeof((MapData.region_longname)), "%s", region_longname);
}

/**
 * Update map's path.
 * @param map_path
 * New map path.
 */
void update_map_path(const char *map_path) {
    snprintf((MapData.map_path), sizeof((MapData.map_path)), "%s", map_path);
}

/**
 * Get player's direction.
 * @return
 * Player's direction.
 */
int map_get_player_direction(void) {
    map_cell_t *cell;
    int direction;

    cell = MAP_CELL_GET_MIDDLE(map_player_view_x(), map_player_view_y());

    direction =
        map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_LIVING, MapData.player_sub_layer))
            ->anim_facing;

    if (direction == 0) {
        return 1;
    }

    return direction - 1;
}

/**
 * Get real map X/Y coordinates adjusted for player's position.
 * @param[out] x Will contain X coordinate.
 * @param[out] y Will contain Y coordinate.
 */
void map_get_real_coords(int *x, int *y) {
    *x = MapData.posx - (map_width / 2);
    *y = MapData.posy - (map_height / 2);
}

/**
 * Initialize map's data.
 * @param xl
 * Map width.
 * @param yl
 * Map height.
 * @param px
 * Player's X position.
 * @param py
 * Player's Y position.
 */
void init_map_data(int xl, int yl, int px, int py) {
    if (xl != -1) {
        MapData.xlen = xl;
    }

    if (yl != -1) {
        MapData.ylen = yl;
    }

    if (px != -1) {
        MapData.posx = px;
    }

    if (py != -1) {
        MapData.posy = py;
    }

    if (xl > 0) {
        clear_map(false);
    }
}

#define MAX_STRETCH 8
#define MAX_STRETCH_DIAG 12

/** Return one floor height used to join a stretched tile to its neighbor. */
static int map_cell_stretch_height(int x, int y, int w, int h, int sub_layer, int my_height) {
    if (x < 0 || x >= w || y < 0 || y >= h) {
        return 0;
    }

    map_cell_t *cell = map_cache_cell(cells, x, y);

    /* A negative floor beside stacked terrain joins to that terrain's top
     * floor. This used to infer stacked terrain from LAYER_EFFECT objects;
     * floor geometry itself is the authoritative source. */
    if (my_height < 0) {
        if (cell->stretch_upper_height != 0) {
            return cell->stretch_upper_height;
        }

        if (sub_layer != 0) {
            return cell->stretch_top_height;
        }
    }

    return map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_FLOOR, sub_layer))->height;
}

/**
 * Align tile stretch based on X/Y.
 * @param x
 * X position.
 * @param y
 * Y position.
 * @param w
 * Max width.
 * @param h
 * Max height.
 * @param sub_layer
 * Sub-layer.
 */
static void align_tile_stretch(int x, int y, int w, int h, int sub_layer) {
    int top, bottom, right, left, min_ht;
    int32_t stretch;
    int nw_height, n_height, ne_height, sw_height, s_height, se_height, w_height, e_height,
        my_height;

    if (x < 0 || y < 0 || x >= w || y >= h) {
        return;
    }

    my_height = map_cell_stretch_height(x, y, w, h, sub_layer, 0);
    nw_height = map_cell_stretch_height(x - 1, y - 1, w, h, sub_layer, my_height);
    n_height = map_cell_stretch_height(x, y - 1, w, h, sub_layer, my_height);
    ne_height = map_cell_stretch_height(x + 1, y - 1, w, h, sub_layer, my_height);
    sw_height = map_cell_stretch_height(x - 1, y + 1, w, h, sub_layer, my_height);
    s_height = map_cell_stretch_height(x, y + 1, w, h, sub_layer, my_height);
    se_height = map_cell_stretch_height(x + 1, y + 1, w, h, sub_layer, my_height);
    w_height = map_cell_stretch_height(x - 1, y, w, h, sub_layer, my_height);
    e_height = map_cell_stretch_height(x + 1, y, w, h, sub_layer, my_height);

    if (abs(my_height - e_height) > MAX_STRETCH) {
        e_height = my_height;
    }

    if (abs(my_height - se_height) > MAX_STRETCH_DIAG) {
        se_height = my_height;
    }

    if (abs(my_height - s_height) > MAX_STRETCH) {
        s_height = my_height;
    }

    if (abs(my_height - sw_height) > MAX_STRETCH_DIAG) {
        sw_height = my_height;
    }

    if (abs(my_height - w_height) > MAX_STRETCH) {
        w_height = my_height;
    }

    if (abs(my_height - nw_height) > MAX_STRETCH_DIAG) {
        nw_height = my_height;
    }

    if (abs(my_height - n_height) > MAX_STRETCH) {
        n_height = my_height;
    }

    if (abs(my_height - ne_height) > MAX_STRETCH_DIAG) {
        ne_height = my_height;
    }

    top = MAX(w_height, nw_height);
    top = MAX(top, n_height);
    top = MAX(top, my_height);

    bottom = MAX(s_height, se_height);
    bottom = MAX(bottom, e_height);
    bottom = MAX(bottom, my_height);

    right = MAX(n_height, ne_height);
    right = MAX(right, e_height);
    right = MAX(right, my_height);

    left = MAX(w_height, sw_height);
    left = MAX(left, s_height);
    left = MAX(left, my_height);

    min_ht = MIN(top, bottom);
    min_ht = MIN(min_ht, left);
    min_ht = MIN(min_ht, right);
    min_ht = MIN(min_ht, my_height);

    if (my_height < 0 && left == 0 && right == 0 && top == 0 && bottom == 0) {
        int top2 = MIN(w_height, nw_height);
        top2 = MIN(top2, n_height);
        top2 = MIN(top2, my_height);

        int bottom2 = MIN(s_height, se_height);
        bottom2 = MIN(bottom2, e_height);
        bottom2 = MIN(bottom2, my_height);

        int right2 = MIN(n_height, ne_height);
        right2 = MIN(right2, e_height);
        right2 = MIN(right2, my_height);

        int left2 = MIN(w_height, sw_height);
        left2 = MIN(left2, s_height);
        left2 = MIN(left2, my_height);

        top = top2 - top;
        bottom = bottom2 - bottom;
        right = right2 - right;
        left = left2 - left;

        min_ht = MIN(top, bottom);
        min_ht = MIN(min_ht, left);
        min_ht = MIN(min_ht, right);
        min_ht = MIN(min_ht, my_height);

        min_ht = abs(min_ht);
        top = abs(top);
        bottom = abs(bottom);
        left = abs(left);
        right = abs(right);
    }

    /* Normalize these... */
    top -= min_ht;
    bottom -= min_ht;
    left -= min_ht;
    right -= min_ht;

    stretch = abs(bottom) + (abs(left) << 8) + (abs(right) << 16) + (abs(top) << 24);
    map_cell_t *cell = map_cache_cell_mutable(cells, x, y);
    map_cell_sublayer_record_t *record = map_cell_sublayer_record(cell, sub_layer, stretch != 0);
    if (record != NULL) {
        record->stretch = stretch;
        map_cell_sublayer_record_trim(cell, sub_layer);
    }
}

/**
 * Adjust the tile stretch of a map.
 *
 * Scans the visible window and updates only cells marked dirty by incremental
 * map changes. A tile's stretch depends on its eight neighbors, so the setter
 * propagates dirtiness to that complete neighborhood.
 */
void adjust_tile_stretch(void) {
    int xoff, yoff, w, h, x, y, sub_layer;

    xoff = map_width * (MAP_FOW_SIZE / 2);
    yoff = map_height * (MAP_FOW_SIZE / 2);
    w = map_width * MAP_FOW_SIZE;
    h = map_height * MAP_FOW_SIZE;

    for (x = xoff; x < xoff + map_width; x++) {
        for (y = yoff; y < yoff + map_height; y++) {
            map_cell_t *cell = MAP_CELL_GET(x, y);
            if (!cell->stretch_dirty) {
                continue;
            }

            for (sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                align_tile_stretch(x, y, w, h, sub_layer);
            }
            cell->stretch_dirty = 0;
            map_cell_store_trim_slot(cells, map_cache_physical_index(x, y));
        }
    }
}

/** Mark every stretch result affected by one changed map cell. */
static void map_mark_stretch_dirty(int x, int y) {
    int cache_width = map_width * MAP_FOW_SIZE;
    int cache_height = map_height * MAP_FOW_SIZE;
    int cache_x = x + map_width * (MAP_FOW_SIZE / 2);
    int cache_y = y + map_height * (MAP_FOW_SIZE / 2);

    for (int neighbor_x = cache_x - 1; neighbor_x <= cache_x + 1; neighbor_x++) {
        for (int neighbor_y = cache_y - 1; neighbor_y <= cache_y + 1; neighbor_y++) {
            if (neighbor_x >= 0 && neighbor_x < cache_width && neighbor_y >= 0 &&
                neighbor_y < cache_height) {
                map_state_transaction_record_physical(current_level_index, neighbor_x, neighbor_y);
                MAP_CELL_GET_MUTABLE(neighbor_x, neighbor_y)->stretch_dirty = 1;
            }
        }
    }
}

/** Refresh the floor-only geometry summary used by the tilestretcher. */
static void map_update_stretch_geometry(map_cell_t *cell) {
    cell->stretch_top_height = 0;
    cell->stretch_upper_height = 0;
    cell->level_support_height = 0;

    for (int sub_layer = NUM_SUB_LAYERS - 1; sub_layer >= 0; sub_layer--) {
        int16_t height =
            map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_FLOOR, sub_layer))->height;
        cell->level_support_height = MAX(cell->level_support_height, height);
        if (height == 0) {
            continue;
        }

        if (cell->stretch_top_height == 0) {
            cell->stretch_top_height = height;
        }

        if (sub_layer != 0 && cell->stretch_upper_height == 0) {
            cell->stretch_upper_height = height;
        }
    }
}

/** Refresh the maximum elevation used for whole-cell screen rejection. */
static void map_update_render_height(map_cell_t *cell) {
    cell->render_max_height = 0;

    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        cell->render_max_height =
            MAX(cell->render_max_height,
                map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_FLOOR, sub_layer))->height);
        cell->render_max_height =
            MAX(cell->render_max_height,
                map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_EFFECT, sub_layer))->height);
    }
}

/** Clear live MAP2 presentation while retaining remembered static geometry. */
static void map_clear_live_cell(map_cell_t *cell) {
    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        for (int object_layer = LAYER_ITEM; object_layer <= LAYER_EFFECT; object_layer++) {
            int layer = GET_MAP_LAYER(object_layer, sub_layer);
            map_cell_layer_record_t *record = map_cell_layer_record(cell, layer, false);
            if (record == NULL) {
                continue;
            }
            map_visibility_fade_t *fade = &record->visibility;
            if (fade->initialized && fade->authorized) {
                map_visibility_fade_revoke(fade, LastTick);
                if (record->visibility_local_player) {
                    fade->alpha = 0;
                }
            }
        }
    }
    /* Remembered floor and wall records stay, but no record keeps live
     * emitter light once the cell is no longer visible. */
    map_cell_emitters_release(cell);
    map_cell_clear_live_state(cell);
    map_update_render_height(cell);
}

static bool map_visibility_transient_layer(int layer) {
    return layer == LAYER_ITEM || layer == LAYER_ITEM2 || layer == LAYER_LIVING ||
           layer == LAYER_EFFECT;
}

/** Return whether a decoded transient is the local player's living record. */
static bool map_visibility_is_local_player(int x, int y, int object_layer, int sub_layer) {
    return current_level_index == MAP2_DEPTH_INDEX(0) && x == map_player_view_x() &&
           y == map_player_view_y() && object_layer == LAYER_LIVING &&
           sub_layer == MIN(MapData.player_sub_layer, NUM_SUB_LAYERS - 1);
}

/** Compare semantic appearance inputs, excluding timers and visibility state. */
static bool map_presentation_payload_equal(const map_cell_layer_record_t *a,
                                           const map_cell_layer_record_t *b) {
    return a->face == b->face && a->quick_pos == b->quick_pos && a->flags == b->flags &&
           a->roof == b->roof && a->draw_double == b->draw_double && a->alpha == b->alpha &&
           a->infravision == b->infravision && a->height == b->height && a->zoom_x == b->zoom_x &&
           a->zoom_y == b->zoom_y && a->align == b->align && a->rotate == b->rotate &&
           a->anim_speed == b->anim_speed && a->anim_facing == b->anim_facing &&
           a->anim_state == b->anim_state && a->glow_speed == b->glow_speed &&
           strcmp(a->glow, b->glow) == 0 && a->visibility_actor_id == b->visibility_actor_id;
}

/** Authorize one decoded transient while distinguishing baseline from re-entry. */
static void map_visibility_authorize_record(map_cell_layer_record_t *record, bool force_opaque) {
    map_visibility_fade_t *fade = &record->visibility;
    bool complete_snapshot_baseline =
        !fade->initialized && map_state_transaction.active && map_state_transaction.full_snapshot;
    map_visibility_fade_authorize(fade, UINT8_MAX, LastTick);
    /* The first complete MAP2 snapshot is the renderer's baseline;
     * transitions apply to later visibility enters/reappearances. */
    if (complete_snapshot_baseline || force_opaque) {
        fade->alpha = UINT8_MAX;
        fade->from_alpha = UINT8_MAX;
        fade->target_alpha = UINT8_MAX;
        fade->transition_started = LastTick;
    }
}

/** Clear one expired live layer after its presentation fade reaches zero. */
static void map_clear_expired_visibility_layer(map_cell_t *cell, int sub_layer, int object_layer) {
    int layer = GET_MAP_LAYER(object_layer, sub_layer);
    uint8_t object_layer_mask = UINT8_C(1) << (object_layer - 1);

    map_cell_sublayer_record_t *sub_record = map_cell_sublayer_record(cell, sub_layer, false);
    if (sub_record != NULL) {
        sub_record->door &= (uint8_t)~object_layer_mask;
        sub_record->exit &= (uint8_t)~object_layer_mask;
        sub_record->priority &= (uint8_t)~object_layer_mask;
        sub_record->secondpass &= (uint8_t)~object_layer_mask;
        map_cell_sublayer_record_trim(cell, sub_layer);
    }
    if (object_layer == LAYER_LIVING) {
        map_cell_actor_record_t *actor = map_cell_actor_record(cell, sub_layer, false);
        if (actor != NULL) {
            actor->anim_flags = 0;
            actor->probe = 0;
            actor->target_object_count = 0;
            actor->target_is_friend = 0;
            actor->name[0] = '\0';
            actor->color[0] = '\0';
            map_cell_actor_record_trim(cell, sub_layer);
        }
    }

    map_cell_layer_record_t *record = map_cell_layer_record(cell, layer, false);
    if (record != NULL) {
        /* Preserve a zero-alpha tombstone for this cache generation.  A later
         * authoritative reappearance can then fade in from zero instead of
         * being mistaken for the initial complete-snapshot baseline. */
        *record = (map_cell_layer_record_t){
            .next = record->next,
            .layer = record->layer,
            .visibility = record->visibility,
        };
    }
}

/** One currently authorized actor in the bounded, published map cache. */
typedef struct map_visible_actor {
    uint32_t id;
    map_cell_layer_record_t *record;
    map_cell_header_t *header;
} map_visible_actor_t;

static int map_visible_actor_compare(const void *left, const void *right) {
    uint32_t a = ((const map_visible_actor_t *)left)->id;
    uint32_t b = ((const map_visible_actor_t *)right)->id;
    return (a > b) - (a < b);
}

static void map_visibility_record_changed(map_cell_header_t *header) {
    if (++header->revision == 0) {
        header->generation++;
    }
    map_redraw_request(MAP_REDRAW_REASON_MAP_PACKET);
}

/** Preserve an existing actor's transition when its authorized position moves. */
static void map_visibility_transfer_actors(const map_cell_t *before,
                                           map_visible_actor_t *actors,
                                           size_t count) {
    if (before == NULL || before->fow || count == 0) {
        return;
    }
    for (const map_cell_layer_record_t *old = before->layers; old != NULL; old = old->next) {
        if (old->visibility_actor_id == 0 || old->face == 0 || !old->visibility.authorized) {
            continue;
        }
        map_visible_actor_t key = {.id = old->visibility_actor_id};
        map_visible_actor_t *current =
            bsearch(&key, actors, count, sizeof(*actors), map_visible_actor_compare);
        if (current == NULL) {
            continue;
        }
        map_visibility_fade_t visibility = old->visibility;
        map_visibility_fade_advance(&visibility, LastTick);
        if (memcmp(&current->record->visibility, &visibility, sizeof(visibility)) != 0) {
            current->record->visibility = visibility;
            map_visibility_record_changed(current->header);
        }
    }
}

/** Reconcile identity only after every MAP2 continuation has been applied.
 *
 * Non-local living records carry the server's stable object count. A removed
 * pose is a disappearance only while that identity has no current authorized
 * pose. No face/name matching or new visibility authority is involved. The
 * cache scan also retires a prior disappearance if re-entry is published in
 * a later transaction. All storage is bounded by the existing MAP2 cache.
 */
static void map_visibility_reconcile_actors(void) {
    map_visible_actor_t *actors = NULL;
    size_t count = 0, capacity = 0;
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        map_cell_store_t *store = level_cells[level];
        if (store == NULL || !(map_level_mask & (UINT16_C(1) << level))) {
            continue;
        }
        for (size_t index = 0; index < store->count; index++) {
            map_cell_t *cell = store->slots[index];
            if (cell == NULL || cell->fow) {
                continue;
            }
            for (map_cell_layer_record_t *record = cell->layers; record != NULL;
                 record = record->next) {
                if (record->visibility_actor_id == 0 || record->face == 0 ||
                    !record->visibility.authorized) {
                    continue;
                }
                if (count == capacity) {
                    capacity = capacity == 0 ? 16 : capacity * 2;
                    actors = xreallocarray(actors, capacity, sizeof(*actors));
                }
                actors[count++] = (map_visible_actor_t){
                    .id = record->visibility_actor_id,
                    .record = record,
                    .header = &store->headers[index],
                };
            }
        }
    }
    if (count == 0) {
        free(actors);
        return;
    }
    qsort(actors, count, sizeof(*actors), map_visible_actor_compare);
    /* NEW/reset starts a different identity domain. CONNECTED snapshots may
     * still contain the same actors and must preserve their presentation. */
    if (!map_state_transaction.ambient_clear) {
        if (map_state_transaction.full_snapshot) {
            for (size_t level = 0; level < arraysize(level_cells); level++) {
                map_cell_store_t *store = map_state_transaction.full_snapshot_levels[level];
                if (store == NULL) {
                    continue;
                }
                for (size_t index = 0; index < store->count; index++) {
                    map_visibility_transfer_actors(store->slots[index], actors, count);
                }
            }
        } else {
            for (size_t i = 0; i < map_state_transaction.cells_count; i++) {
                map_visibility_transfer_actors(map_state_transaction.cells[i].value, actors, count);
            }
        }
    }
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        map_cell_store_t *store = level_cells[level];
        if (store == NULL) {
            continue;
        }
        for (size_t index = 0; index < store->count; index++) {
            map_cell_t *cell = store->slots[index];
            if (cell == NULL) {
                continue;
            }
            for (map_cell_layer_record_t *record = cell->layers; record != NULL;
                 record = record->next) {
                if (record->visibility_actor_id == 0 || record->face == 0 ||
                    record->visibility.authorized) {
                    continue;
                }
                map_visible_actor_t key = {.id = record->visibility_actor_id};
                if (bsearch(&key, actors, count, sizeof(*actors), map_visible_actor_compare) ==
                    NULL) {
                    continue;
                }
                map_visibility_fade_init(&record->visibility);
                map_clear_expired_visibility_layer(cell, record->layer / NUM_LAYERS, LAYER_LIVING);
                map_visibility_record_changed(&store->headers[index]);
            }
        }
    }
    free(actors);
}

/**
 * Set data for map cell.
 *
 * Remembered static geometry is updated independently from live presentation.
 * @param x
 * X of the cell.
 * @param y
 * Y of the cell.
 * @param layer
 * Layer we're doing this for.
 * @param face
 * Face to set.
 * @param quick_pos
 * Is this a multi-arch?
 * @param obj_flags
 * Flags.
 * @param name
 * Player's name.
 * @param name_color
 * Player's name color.
 * @param height
 * Z position of the tile.
 * @param probe
 * Target's HP bar.
 * @param zoom
 * How much to zoom the face by.
 * @param align
 * X align.
 * @param rotate
 * Rotation in degrees.
 * @param infravision
 * Whether to show the object in red.
 */
void map_set_data(int x,
                  int y,
                  int layer,
                  int16_t face,
                  uint8_t quick_pos,
                  uint8_t obj_flags,
                  const char *name,
                  const char *name_color,
                  int16_t height,
                  uint8_t probe,
                  int16_t zoom_x,
                  int16_t zoom_y,
                  int16_t align,
                  uint8_t draw_double,
                  uint8_t alpha,
                  int16_t rotate,
                  uint8_t infravision,
                  uint32_t target_object_count,
                  uint8_t target_is_friend,
                  uint8_t anim_speed,
                  uint8_t anim_facing,
                  uint8_t anim_flags,
                  uint8_t anim_state,
                  uint8_t priority,
                  uint8_t secondpass,
                  uint8_t roof,
                  uint8_t door,
                  uint8_t exit,
                  const char *glow,
                  uint8_t glow_speed) {
    map_cell_t *cell;
    int sub_layer;

    map_state_transaction_record_cell(x, y);
    cell = MAP_CELL_GET_MIDDLE_MUTABLE(x, y);
    sub_layer = layer / NUM_LAYERS;
    int object_layer = (layer % NUM_LAYERS) + 1;
    const map_cell_layer_record_t *old_layer = map_cell_layer_record_read(cell, layer);
    map_cell_layer_record_t old_presentation = *old_layer;
    bool stretch_geometry_changed =
        object_layer == LAYER_FLOOR && (old_layer->face != face || old_layer->height != height);
    bool lighting_geometry_changed =
        object_layer == LAYER_FLOOR && (old_layer->face != face || old_layer->height != height);
    bool render_height_changed = (object_layer == LAYER_FLOOR || object_layer == LAYER_EFFECT) &&
                                 old_layer->height != height;
    map_cell_layer_record_t *layer_record = map_cell_layer_record(cell, layer, true);
    map_cell_sublayer_record_t *sub_record = map_cell_sublayer_record(cell, sub_layer, true);
    map_cell_actor_record_t *actor_record =
        object_layer == LAYER_LIVING ? map_cell_actor_record(cell, sub_layer, true) : NULL;
    uint8_t old_anim_flags = actor_record != NULL ? actor_record->anim_flags : 0;

    if (anim_speed != 0 && old_layer->face != face) {
        layer_record->anim_state = 0;
    }

    uint8_t object_layer_mask = UINT8_C(1) << (object_layer - 1);
    sub_record->priority &= (uint8_t)~object_layer_mask;
    sub_record->secondpass &= (uint8_t)~object_layer_mask;
    if (priority) {
        sub_record->priority |= object_layer_mask;
    }
    if (secondpass) {
        sub_record->secondpass |= object_layer_mask;
    }

    bool retain_visibility_fade = face == 0 && map_visibility_transient_layer(object_layer) &&
                                  old_layer->face != 0 && old_layer->visibility.initialized &&
                                  old_layer->visibility.alpha != 0 &&
                                  !old_layer->visibility_local_player;
    if (retain_visibility_fade) {
        map_visibility_fade_revoke(&layer_record->visibility, LastTick);
        sub_record->door &= (uint8_t)~object_layer_mask;
        sub_record->exit &= (uint8_t)~object_layer_mask;
        sub_record->priority &= (uint8_t)~object_layer_mask;
        sub_record->secondpass &= (uint8_t)~object_layer_mask;
        if (object_layer == LAYER_LIVING) {
            actor_record->probe = 0;
            actor_record->target_is_friend = 0;
            actor_record->anim_flags = 0;
            actor_record->target_object_count = 0;
            actor_record->name[0] = '\0';
            actor_record->color[0] = '\0';
            map_cell_actor_record_trim(cell, sub_layer);
        }
        map_cell_sublayer_record_trim(cell, sub_layer);
        map_cell_store_trim_slot(cells, map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY));
        return;
    }

    if ((face == 0 && layer_record->visibility_local_player) ||
        (face != 0 && object_layer == LAYER_LIVING &&
         layer_record->visibility_actor_id != target_object_count)) {
        map_visibility_fade_init(&layer_record->visibility);
    }
    layer_record->visibility_actor_id = object_layer == LAYER_LIVING ? target_object_count : 0;
    layer_record->visibility_local_player =
        face != 0 && target_object_count == 0 &&
        map_visibility_is_local_player(x, y, object_layer, sub_layer);
    layer_record->face = face;
    layer_record->flags = obj_flags;
    layer_record->roof = roof;
    sub_record->door &= (uint8_t)~object_layer_mask;
    if (door) {
        sub_record->door |= object_layer_mask;
    }
    sub_record->exit &= (uint8_t)~object_layer_mask;
    if (exit) {
        sub_record->exit |= object_layer_mask;
    }

    layer_record->quick_pos = quick_pos;
    snprintf((layer_record->glow), sizeof((layer_record->glow)), "%s", glow);
    layer_record->height = height;
    layer_record->zoom_x = zoom_x;
    layer_record->zoom_y = zoom_y;
    layer_record->align = align;
    layer_record->draw_double = draw_double;
    layer_record->alpha = alpha;
    if (map_visibility_transient_layer(object_layer)) {
        map_visibility_fade_t *fade = &layer_record->visibility;
        if (face == 0) {
            map_visibility_fade_revoke(fade, LastTick);
        } else {
            map_visibility_authorize_record(layer_record, layer_record->visibility_local_player);
        }
    }
    layer_record->rotate = rotate;
    layer_record->infravision = infravision;
    layer_record->glow_speed = glow_speed;

    if (stretch_geometry_changed) {
        map_update_stretch_geometry(cell);
        map_mark_stretch_dirty(x, y);
    }

    if (render_height_changed) {
        map_update_render_height(cell);
    }

    layer_record->anim_speed = anim_speed;
    layer_record->anim_facing = anim_facing;

    if (object_layer == LAYER_LIVING) {
        if (actor_record->target_object_count != target_object_count ||
            actor_record->target_is_friend != target_is_friend) {
            cpl.target_object_index = 0;
        }

        actor_record->probe = probe;
        actor_record->target_object_count = target_object_count;
        actor_record->target_is_friend = target_is_friend;
        snprintf((actor_record->color), sizeof((actor_record->color)), "%s", name_color);
        snprintf((actor_record->name), sizeof((actor_record->name)), "%s", name);

        if (anim_flags & ANIM_FLAG_ATTACKING && !(actor_record->anim_flags & ANIM_FLAG_ATTACKING)) {
            layer_record->anim_state = 0;
        } else if (anim_flags & ANIM_FLAG_MOVING &&
                   !(actor_record->anim_flags & ANIM_FLAG_MOVING)) {
            layer_record->anim_state = anim_state;
        }

        actor_record->anim_flags = anim_flags;
    }

    if (anim_speed != 0) {
        if (!check_animation_status(face)) {
            layer_record->face = 0;
            layer_record->anim_speed = 0;
        }
    } else {
        image_request_face(face);
    }

    if (face != 0 && map_visibility_transient_layer(object_layer) &&
        (old_presentation.presentation_token == 0 || !old_presentation.visibility.authorized ||
         !map_presentation_payload_equal(&old_presentation, layer_record) ||
         (object_layer == LAYER_LIVING && old_anim_flags != anim_flags))) {
        layer_record->presentation_token = map_next_presentation_token++;
        if (map_next_presentation_token == 0) {
            map_next_presentation_token = 1;
        }
    }
    if (face == 0 && layer_record->visibility.initialized && !layer_record->visibility.authorized &&
        layer_record->visibility.alpha == 0) {
        memset(&layer_record->visibility, 0, sizeof(layer_record->visibility));
    }
    if (object_layer == LAYER_LIVING) {
        map_cell_actor_record_trim(cell, sub_layer);
    }
    map_cell_sublayer_record_trim(cell, sub_layer);
    if (map_cell_layer_record_empty(layer_record)) {
        map_cell_layer_record_remove(cell, layer);
    }
    map_cell_store_trim_slot(cells, map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY));

    if (lighting_geometry_changed) {
        level_lighting_revision[current_level_index]++;
    }
}

/**
 * Clear map's cell.
 *
 * In reality, this only clears some data on the cell, and sets the FOW flag
 * to mark that the cell is actually FOW.
 * @param x X of the cell.
 * @param y Y of the cell.
 * @param hard Whether to discard cached geometry instead of retaining FOW.
 */
/**
 * Revoke protocol 1085 client-light state of a cache coordinate. A soft clear
 * turns the cell into remembered fog, which keeps its occluders and its coarse
 * level: the server keeps updating that level while its cache is valid. A
 * hard clear revokes both.
 */
/** The occluder word the emitter field evaluates for a cell: zero when unknown. */
static uint64_t map_cell_effective_occluder(const map_cell_header_t *header) {
    return (header->client_light_known & 2U)
               ? client_lighting_occluder(header->occluder, header->occluder_horizontal,
                                          header->occluder_vertical)
               : 0;
}

static void map_cell_clear_client_light(size_t index, bool hard) {
    map_cell_header_t *header = &cells->headers[index];
    if (!hard || header->client_light_known == 0) {
        return;
    }
    header->client_light_known = 0;
    memset(header->local_light, 0, sizeof(header->local_light));
    memset(header->celestial, 0, sizeof(header->celestial));
    header->occluder = 0;
    header->occluder_horizontal = 0;
    header->occluder_vertical = 0;
    level_lighting_revision[current_level_index]++;
}

/** Whether a stored celestial field may still be blending toward its next
 * hour; set on store, cleared lazily once a scan finds none. */
static bool map_celestial_moving;

/** The full hour a cell was solved for: at or before the published hour,
 * within 2^32 hours of it. */
static uint64_t map_cell_celestial_hour(const map_cell_header_t *header) {
    uint64_t published = client_celestial_start_seconds() / 3600;
    return published - (uint32_t)((uint32_t)published - header->celestial_hour);
}

/** Saturate a solved celestial word into its cache cell. */
static int16_t map_celestial_word(int32_t value) {
    return (int16_t)MAX(INT16_MIN, MIN(INT16_MAX, value));
}

void map_celestial_store(void *context, int depth, int x, int y, const int32_t current[4],
                         const int32_t next[4]) {
    (void)context;
    if (depth < -MAP2_MAX_DEPTH || depth > MAP2_MAX_DEPTH) {
        return;
    }
    size_t level = MAP2_DEPTH_INDEX(depth);
    map_cell_store_t *store = level_cells[level];
    if (store == NULL || x < 0 || y < 0 || x + MAP_STARTX >= map_width * MAP_FOW_SIZE ||
        y + MAP_STARTY >= map_height * MAP_FOW_SIZE) {
        return;
    }
    map_cell_header_t *header =
        &store->headers[map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY)];
    for (size_t i = 0; i < 4; i++) {
        header->celestial[0][i] = map_celestial_word(current[i]);
        header->celestial[1][i] = map_celestial_word(next[i]);
    }
    header->celestial_hour = (uint32_t)(client_celestial_start_seconds() / 3600);
    header->client_light_known |= 4U;
    if (memcmp(header->celestial[0], header->celestial[1], sizeof(header->celestial[0])) != 0) {
        map_celestial_moving = true;
    }
    level_lighting_revision[level]++;
    map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
    /* The dynamic minimap retains its own target. */
    minimap_redraw_request();
}

/**
 * The celestial field of a cell at the client's game time: the current and
 * next hour blended as c + round((n - c) * p / 3600), rounding half away from
 * zero, for p game seconds since its hour started, clamped to 0..3600.
 */
static void map_celestial_blend(const map_cell_header_t *header, int64_t progress,
                                int64_t field[4]) {
    for (size_t i = 0; i < 4; i++) {
        int64_t delta = ((int64_t)header->celestial[1][i] - header->celestial[0][i]) * progress;
        int64_t step = delta >= 0 ? (delta + 1800) / 3600 : -((-delta + 1800) / 3600);
        field[i] = header->celestial[0][i] + step;
    }
}

static bool map_cell_celestial(const map_cell_header_t *header, int64_t field[4]) {
    if ((header->client_light_known & 4U) == 0) {
        return false;
    }
    uint64_t now, start = map_cell_celestial_hour(header) * 3600;
    int64_t progress = 0;
    if (telemetry_game_time_seconds(&now) && now > start) {
        progress = (int64_t)MIN(now - start, UINT64_C(3600));
    }
    map_celestial_blend(header, progress, field);
    return true;
}

/** Whether any stored cell's field changes during its hour after now. */
static bool map_celestial_any_moving(uint64_t now) {
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        const map_cell_store_t *store = level_cells[level];
        for (size_t i = 0; store != NULL && i < store->count; i++) {
            const map_cell_header_t *header = &store->headers[i];
            if ((header->client_light_known & 4U) != 0 &&
                now < (map_cell_celestial_hour(header) + 1) * 3600 &&
                memcmp(header->celestial[0], header->celestial[1],
                       sizeof(header->celestial[0])) != 0) {
                return true;
            }
        }
    }
    return false;
}

/** The game minute the celestial fields were last relit for. */
static uint64_t map_celestial_minute = UINT64_MAX;

/** Relight once a game minute while a stored celestial field moves. */
static void map_celestial_temporal_update(void) {
    uint64_t now;
    if (!map_celestial_moving || !telemetry_game_time_seconds(&now) ||
        now / 60 == map_celestial_minute) {
        return;
    }
    map_celestial_minute = now / 60;
    /* Equal endpoints, or an hour fully blended, present nothing new: once
     * none remain, relight a last time to land the final blend, then stop.
     * The scan is far cheaper than the relight it gates. */
    if (!map_celestial_any_moving(now)) {
        map_celestial_moving = false;
    }
    for (size_t level = 0; level < arraysize(level_lighting_revision); level++) {
        level_lighting_revision[level]++;
    }
    map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
    minimap_redraw_request();
}

void map_celestial_clock_changed(void) {
    /* Fields may have been presented before the clock was known, at the
     * start of their hour, or at another minute: the next frame relights
     * them at the synchronized time, even within a minute already shown. */
    map_celestial_minute = UINT64_MAX;
    map_celestial_moving = true;
}

void map_celestial_retire_outside(const celestial_closure_t *closure) {
    /* A cell the new closure leaves out has no field of this publication:
     * it is cleared rather than keep the previous one. */
    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        size_t level = MAP2_DEPTH_INDEX(depth);
        map_cell_store_t *store = level_cells[level];
        bool changed = false;
        for (int y = 0; store != NULL && y < closure->window_height; y++) {
            for (int x = 0; x < closure->window_width; x++) {
                if (x + MAP_STARTX >= map_width * MAP_FOW_SIZE ||
                    y + MAP_STARTY >= map_height * MAP_FOW_SIZE ||
                    celestial_closure_value(closure, depth, x, y) != 0) {
                    continue;
                }
                map_cell_header_t *header =
                    &store->headers[map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY)];
                if ((header->client_light_known & 4U) != 0) {
                    header->client_light_known &= (uint8_t)~4U;
                    memset(header->celestial, 0, sizeof(header->celestial));
                    changed = true;
                }
            }
        }
        if (changed) {
            level_lighting_revision[level]++;
            map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
            /* The dynamic minimap retains its own target. */
            minimap_redraw_request();
        }
    }
}

bool map_celestial_field(int depth, int x, int y, bool next, int16_t field[4]) {
    if (depth < -MAP2_MAX_DEPTH || depth > MAP2_MAX_DEPTH) {
        return false;
    }
    map_cell_store_t *store = level_cells[MAP2_DEPTH_INDEX(depth)];
    if (store == NULL || x < 0 || y < 0 || x + MAP_STARTX >= map_width * MAP_FOW_SIZE ||
        y + MAP_STARTY >= map_height * MAP_FOW_SIZE) {
        return false;
    }
    const map_cell_header_t *header =
        &store->headers[map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY)];
    if ((header->client_light_known & 4U) == 0) {
        return false;
    }
    memcpy(field, header->celestial[next ? 1 : 0], sizeof(header->celestial[0]));
    return true;
}

/**
 * Revoke every field that may include an emitter of this radius on the
 * given level: the levels within its reach, by magnitude, since darkness
 * emitters carry negative radii. Fields then compose coarse light until
 * rebuilt, rather than keep drawing a removed emitter while rebuilds wait.
 */
static void map_emitter_revoke_reach(size_t level, int radius) {
    int reach = MIN(abs(radius), LIGHT_PROFILE_RADIUS_MAX);
    for (int dz = -reach; dz <= reach; dz++) {
        int target = (int)level + dz;
        if (target >= 0 && target < MAP2_LEVELS) {
            map_emitter_revoke((size_t)target);
        }
    }
}

/** As map_emitter_revoke_reach() for the emitters of a cell. Co-located
 * radii are summed before their profile is chosen, so no single radius
 * bounds the cell's reach: the full profile reach is revoked. */
static void map_emitter_revoke_cell(size_t level, const map_cell_t *cell) {
    (void)cell;
    map_emitter_revoke_reach(level, LIGHT_PROFILE_RADIUS_MAX);
}

void map_clear_cell(int x, int y, bool hard) {
    map_state_transaction_record_cell(x, y);
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    map_cell_t *cell = map_cell_store_slot(cells, index, false);
    /* Only a clear that removes emitters, or an evaluated occluder on a hard
     * clear, changes the emitter field; an idempotent clear relights nothing. */
    if (cell != NULL && cell->emitters != NULL) {
        map_emitter_revoke_cell(current_level_index, cell);
    } else if (hard && map_cell_effective_occluder(&cells->headers[index]) != 0) {
        /* As a changed occluder: every field whose light crossed it, on any
         * level within reach, fails closed until rebuilt. */
        map_emitter_revoke_reach(current_level_index, LIGHT_PROFILE_RADIUS_MAX);
    }
    map_cell_clear_client_light(index, hard);
    if (cell == NULL) {
        if (hard) {
            map_cell_store_set_support_height(cells, index, 0);
        }
        if (cells->headers[index].light_state != MAP_LIGHT_CACHE_UNKNOWN) {
            map_cell_store_set_light_state(cells, index, MAP_LIGHT_CACHE_CLEARED);
        }
        map_cell_store_set_fow(cells, index, true, false);
        return;
    }
    bool had_known_light = false;
    bool had_light_state = cells->headers[index].light_state != MAP_LIGHT_CACHE_UNKNOWN ||
                           cell->lights != NULL || cell->light_keyframe != NULL;
    for (size_t sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        had_known_light |= map_cell_light_record_read(cell, sub_layer)->known != 0;
    }

    if (hard) {
        bool had_floor_geometry = false;
        for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
            had_floor_geometry |=
                map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_FLOOR, sub_layer))->face != 0;
        }

        map_cell_store_clear_slot(cells, index);
        map_cell_store_set_support_height(cells, index, 0);
        if (had_light_state) {
            map_cell_store_set_light_state(cells, index, MAP_LIGHT_CACHE_CLEARED);
        }
        map_cell_store_set_fow(cells, index, true, false);

        if (had_floor_geometry) {
            map_mark_stretch_dirty(x, y);
        }

        if (had_known_light || had_floor_geometry) {
            level_lighting_revision[current_level_index]++;
        }

        return;
    }

    bool left_sight = cells->headers[index].fow == 0;
    map_clear_live_cell(cell);
    /* A remembered tile keeps its base radiance: its coarse level keeps
     * arriving and composes onto it in fog, presented dimmed. A tile that
     * was live until now fades into that look instead of snapping. */
    if (left_sight) {
        cell->remembered_fade = 1;
        cell->remembered_tick = LastTick;
        map_remembered_fade_begin();
    }
    map_cell_store_set_fow(cells, index, true, false);
    map_cell_store_trim_slot(cells, index);

    if (had_known_light || left_sight) {
        level_lighting_revision[current_level_index]++;
    }
}

/** Store base-map elevation needed to project independently cached upper levels. */
void map_set_structural_support_height(int x, int y, int16_t height) {
    map_state_transaction_record_cell(x, y);
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    if (!map_cell_store_set_support_height(cells, index, height)) {
        return;
    }
    level_lighting_revision[current_level_index]++;
}

/** Replace the emitter of one sent layer; radius 0 removes it. */
void map_set_layer_emitter(int x, int y, int layer, int8_t radius, uint8_t flags, uint32_t color) {
    HARD_ASSERT(layer >= 0 && layer < NUM_REAL_LAYERS);
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    map_cell_t *cell = map_cell_store_slot(cells, index, false);
    const map_cell_emitter_t *old = map_cell_emitter_record(cell, layer);
    color = radius != 0 ? color & UINT32_C(0xffffff) : 0;
    flags = radius != 0 ? flags : 0;
    map_cell_emitter_t entry = {
        .layer = (uint8_t)layer,
        .radius = radius,
        .flags = flags,
        .rgb = {(uint8_t)(color >> 16), (uint8_t)(color >> 8), (uint8_t)color},
    };
    if (old == NULL && radius == 0) {
        return;
    }
    if (old != NULL && memcmp(old, &entry, sizeof(entry)) == 0) {
        return;
    }
    map_state_transaction_record_cell(x, y);
    cell = MAP_CELL_GET_MIDDLE_MUTABLE(x, y);
    size_t count = cell->emitters != NULL ? cell->emitters->count : 0;
    size_t position = 0;
    while (position < count && cell->emitters->entries[position].layer < layer) {
        position++;
    }
    bool present = position < count && cell->emitters->entries[position].layer == layer;
    size_t next_count = count + (radius == 0 ? 0 : 1) - (present ? 1 : 0);
    map_cell_emitters_t *next = NULL;
    if (next_count != 0) {
        next = map_cell_record_allocate(map_cell_emitters_size(next_count));
        next->count = (uint8_t)next_count;
        size_t out = 0;
        for (size_t i = 0; i < position; i++) {
            next->entries[out++] = cell->emitters->entries[i];
        }
        if (radius != 0) {
            next->entries[out++] = entry;
        }
        for (size_t i = position + (present ? 1 : 0); i < count; i++) {
            next->entries[out++] = cell->emitters->entries[i];
        }
    }
    map_cell_emitters_release(cell);
    cell->emitters = next;
    map_cell_store_trim_slot(cells, index);
    level_lighting_revision[current_level_index]++;
    map_emitter_revision_bump(current_level_index);
    if (present || count != 0) {
        /* A removed or replaced emitter, or one added beside others, changes
         * its cell's summed profile, perhaps its sign or reach: every level
         * within the full profile reach fails closed rather than keep the
         * old contribution. */
        map_emitter_revoke_reach(current_level_index, LIGHT_PROFILE_RADIUS_MAX);
    }
}

/** Return the emitter of one sent layer, if any. */
bool map_get_layer_emitter(int x, int y, int layer, int8_t *radius, uint8_t *flags,
                           uint32_t *color) {
    HARD_ASSERT(layer >= 0 && layer < NUM_REAL_LAYERS);
    const map_cell_emitter_t *record = map_cell_emitter_record(MAP_CELL_GET_MIDDLE(x, y), layer);
    if (record == NULL) {
        return false;
    }
    *radius = record->radius;
    *flags = record->flags;
    *color = (uint32_t)record->rgb[0] << 16 | (uint32_t)record->rgb[1] << 8 | record->rgb[2];
    return true;
}

/** Store validated coarse local light levels: level i is sub-layer i's, and
 * sub-layers from count on reuse the last one. */
void map_set_local_light_layers(int x, int y, uint8_t count, const uint8_t *levels) {
    HARD_ASSERT(count >= 1 && count <= NUM_SUB_LAYERS);
    uint8_t expanded[NUM_SUB_LAYERS];
    for (uint8_t sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        int8_t level;
        bool vision_floor;
        expanded[sub_layer] = levels[MIN(sub_layer, count - 1)];
        bool valid = map_protocol_local_light_decode(expanded[sub_layer], &level, &vision_floor);
        HARD_ASSERT(valid);
        (void)valid;
    }
    map_state_transaction_record_cell(x, y);
    map_cell_header_t *header =
        &cells->headers[map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY)];
    if ((header->client_light_known & 1U) &&
        memcmp(header->local_light, expanded, sizeof(expanded)) == 0) {
        return;
    }
    memcpy(header->local_light, expanded, sizeof(expanded));
    header->client_light_known |= 1U;
    level_lighting_revision[current_level_index]++;
}

/** Store one coarse local light level for every sub-layer of a cell. */
void map_set_local_light(int x, int y, uint8_t value) {
    map_set_local_light_layers(x, y, 1, &value);
}

/** Store the occluder bits of a cell; remembered cells keep their last bits. */
void map_set_occluder(int x, int y, uint16_t bits, uint16_t horizontal, uint8_t vertical) {
    map_state_transaction_record_cell(x, y);
    map_cell_header_t *header =
        &cells->headers[map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY)];
    if ((header->client_light_known & 2U) && header->occluder == bits &&
        header->occluder_horizontal == horizontal && header->occluder_vertical == vertical) {
        return;
    }
    /* The emitter field reads only the evaluated occluder word, an unknown
     * occluder reading as zero, so a change of any other bit or of knownness
     * alone never rebuilds it. */
    bool evaluated = map_cell_effective_occluder(header) !=
                     client_lighting_occluder(bits, horizontal, vertical);
    header->occluder = bits;
    header->occluder_horizontal = horizontal;
    header->occluder_vertical = vertical;
    header->client_light_known |= 2U;
    level_lighting_revision[current_level_index]++;
    if (evaluated) {
        /* A changed occluder, such as a closing door, alters every field
         * whose light crosses it: they fail closed to coarse light rather
         * than keep the old transport while rebuilds are deferred. */
        map_emitter_revoke_reach(current_level_index, LIGHT_PROFILE_RADIUS_MAX);
    }
}

bool map_lighting_is_smooth(void) {
    return !map_discrete_lighting_proof;
}

void map_set_discrete_lighting_proof(bool discrete) {
    if (map_discrete_lighting_proof == discrete) {
        return;
    }
    map_discrete_lighting_proof = discrete;
    map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
}

/** Return the signed coarse level, vision floor and viewer flags of a
 * sub-layer: MAP2_LOCAL_LIGHT_TLI (add the viewer's tli daylight during
 * composition). */
bool map_get_local_light_layer(
    int x, int y, uint8_t sub_layer, int8_t *level, bool *vision_floor, uint8_t *flags) {
    const map_cell_header_t *header =
        &cells->headers[map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY)];
    if (!(header->client_light_known & 1U) || sub_layer >= NUM_SUB_LAYERS ||
        !map_protocol_local_light_decode(header->local_light[sub_layer], level, vision_floor)) {
        return false;
    }
    if (flags != NULL) {
        *flags = header->local_light[sub_layer] & MAP2_LOCAL_LIGHT_TLI;
    }
    return true;
}

/** Return the signed coarse local light level and vision floor of sub-layer 0. */
bool map_get_local_light(int x, int y, int8_t *level, bool *vision_floor) {
    return map_get_local_light_layer(x, y, 0, level, vision_floor, NULL);
}

/** Return the occluder bits and vertical byte of a cell, if received. */
bool map_get_occluder(int x, int y, uint16_t *bits, uint16_t *horizontal, uint8_t *vertical) {
    const map_cell_header_t *header =
        &cells->headers[map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY)];
    if (!(header->client_light_known & 2U)) {
        return false;
    }
    *bits = header->occluder;
    *horizontal = header->occluder_horizontal;
    *vertical = header->occluder_vertical;
    return true;
}

/** Apply an explicit server visibility state after a tile's layer deltas. */
void map_set_fow(int x, int y, bool fow) {
    map_state_transaction_record_cell(x, y);
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    map_cell_t *cell = map_cell_store_slot(cells, index, false);

    if (fow && cell != NULL && !cell->fow) {
        map_clear_cell(x, y, false);
    }

    map_cell_header_t *header = &cells->headers[index];
    if ((header->fow != 0) == fow && (header->structural_fow != 0) == fow) {
        return;
    }

    map_cell_store_set_fow(cells, index, fow, fow);
    level_lighting_revision[current_level_index]++;
    /* The emitter field skips fog cells' emitters, so only a cell that still
     * carries emitters changes it; an emitter-free toggle relights nothing. */
    cell = map_cell_store_slot(cells, index, false);
    if (cell != NULL && cell->emitters != NULL) {
        if (fow) {
            map_emitter_revoke_cell(current_level_index, cell);
        } else {
            map_emitter_revision_bump(current_level_index);
        }
    }
}

/** Return the currently cached visibility state for one map tile. */
bool map_get_fow(int x, int y) {
    return MAP_CELL_GET_MIDDLE(x, y)->fow != 0;
}

/**
 * Set pre-tone Q5.11 scalar radiance for a map cell.
 * @param x
 * X of the cell.
 * @param y
 * Y of the cell.
 * @param sub_layer
 * Sub-layer.
 * @param radiance
 * Q5.11 scalar radiance to set.
 */
void map_set_light_radiance(int x, int y, int sub_layer, uint16_t radiance) {
    map_cell_t *cell;

    map_state_transaction_record_cell(x, y);
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    cell = MAP_CELL_GET_MIDDLE_MUTABLE(x, y);
    map_cell_light_record_t *light = map_cell_light_record(cell, sub_layer, true);
    map_cell_store_set_light_state(cells, index, MAP_LIGHT_CACHE_RECEIVED);
    bool changed = !light->known || light->radiance != radiance;
    light->radiance = radiance;
    light->known = 1;
    if (!light->rgb_explicit) {
        for (size_t channel = 0; channel < 3; channel++) {
            light->rgb_radiance[channel] = radiance;
        }
    }
    /* A current endpoint without a timed extension is an authoritative
     * snap/rebase. The following keyframe extension, when present, replaces
     * this provisional target in the same tile transaction. */
    light->next_radiance = radiance;
    light->next_known = 0;
    memcpy(light->next_rgb_radiance, light->rgb_radiance, sizeof(light->next_rgb_radiance));
    if (changed && !cell->fow) {
        level_lighting_revision[current_level_index]++;
    }
}

/** Apply one complete per-tile colored-light state. */
void map_set_light_rgb_radiance(int x,
                                int y,
                                uint8_t bitmap,
                                const uint16_t rgb[NUM_SUB_LAYERS][3]) {
    map_state_transaction_record_cell(x, y);
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    map_cell_t *cell = map_cell_store_slot(cells, index, bitmap != 0);
    if (cell == NULL) {
        return;
    }
    bool changed = map_cell_light_rgb_bitmap(cell) != bitmap;

    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        bool explicit_rgb = (bitmap & (UINT8_C(1) << sub_layer)) != 0;
        map_cell_light_record_t *light = map_cell_light_record(cell, sub_layer, explicit_rgb);
        if (light == NULL) {
            continue;
        }
        uint16_t resolved[3];
        if (explicit_rgb) {
            memcpy(resolved, rgb[sub_layer], sizeof(resolved));
        } else {
            for (size_t channel = 0; channel < 3; channel++) {
                resolved[channel] = light->radiance;
            }
        }

        if (memcmp(light->rgb_radiance, resolved, sizeof(resolved)) != 0) {
            memcpy(light->rgb_radiance, resolved, sizeof(resolved));
            changed = true;
        }
        light->rgb_explicit = explicit_rgb;
        memcpy(light->next_rgb_radiance, light->rgb_radiance, sizeof(light->next_rgb_radiance));
        light->next_rgb_explicit = light->rgb_explicit;
        map_cell_light_record_trim(cell, sub_layer);
    }
    if (bitmap != 0) {
        map_cell_store_set_light_state(cells, index, MAP_LIGHT_CACHE_RECEIVED);
    }
    bool visible = !cell->fow;
    map_cell_store_trim_slot(cells, index);
    if (changed && visible) {
        level_lighting_revision[current_level_index]++;
    }
}

void map_set_light_keyframe(int x,
                            int y,
                            uint64_t generation,
                            uint64_t start_seconds,
                            uint64_t end_seconds,
                            uint8_t flags,
                            uint8_t scalar_bitmap,
                            const uint16_t scalar[NUM_SUB_LAYERS],
                            uint8_t rgb_bitmap,
                            const uint16_t rgb[NUM_SUB_LAYERS][3]) {
    map_state_transaction_record_cell(x, y);
    if (generation == 0 || start_seconds >= end_seconds) {
        return;
    }
    size_t index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
    map_cell_t *cell = map_cell_store_slot(cells, index, false);
    if (cell != NULL && map_cell_light_keyframe_record_read(cell)->valid &&
        generation < map_cell_light_keyframe_record_read(cell)->generation) {
        return;
    }
    cell = map_cell_store_slot(cells, index, true);

    map_cell_light_keyframe_record_t *keyframe = map_cell_light_keyframe_record(cell, true);
    bool changed = !keyframe->valid || keyframe->generation != generation ||
                   keyframe->start_seconds != start_seconds ||
                   keyframe->end_seconds != end_seconds || keyframe->flags != flags;
    keyframe->generation = generation;
    keyframe->start_seconds = start_seconds;
    keyframe->end_seconds = end_seconds;
    keyframe->flags = flags;
    keyframe->valid = 1;
    map_cell_store_set_light_state(cells, index, MAP_LIGHT_CACHE_RECEIVED);
    for (uint8_t sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        bool scalar_present = (scalar_bitmap & (UINT8_C(1) << sub_layer)) != 0;
        bool rgb_present = (rgb_bitmap & (UINT8_C(1) << sub_layer)) != 0;
        map_cell_light_record_t *light =
            map_cell_light_record(cell, sub_layer, scalar_present || rgb_present);
        if (light == NULL) {
            continue;
        }
        uint16_t next_scalar =
            (scalar_bitmap & (UINT8_C(1) << sub_layer)) ? scalar[sub_layer] : light->radiance;
        if (!light->next_known || light->next_radiance != next_scalar) {
            changed = true;
        }
        light->next_radiance = next_scalar;
        light->next_known = 1;
        for (size_t channel = 0; channel < 3; channel++) {
            uint16_t next_rgb = (rgb_bitmap & (UINT8_C(1) << sub_layer))
                                    ? rgb[sub_layer][channel]
                                    : light->rgb_radiance[channel];
            if (light->next_rgb_radiance[channel] != next_rgb) {
                changed = true;
            }
            light->next_rgb_radiance[channel] = next_rgb;
        }
        light->next_rgb_explicit = (rgb_bitmap & (UINT8_C(1) << sub_layer)) != 0;
    }
    if (changed && !cell->fow) {
        level_lighting_revision[current_level_index]++;
    }
}

bool map_light_keyframe_transaction_begin(uint64_t generation,
                                          uint64_t start_seconds,
                                          uint64_t end_seconds,
                                          uint8_t flags) {
    if (generation == 0 || end_seconds <= start_seconds || flags == 0 ||
        (flags & ~(MAP2_LIGHT_KEYFRAME_CONTINUOUS | MAP2_LIGHT_KEYFRAME_SNAP)) != 0) {
        return false;
    }
    map_light_keyframe_transaction_abort();
    map_light_keyframe_transaction.active = true;
    map_light_keyframe_transaction.generation = generation;
    map_light_keyframe_transaction.start_seconds = start_seconds;
    map_light_keyframe_transaction.end_seconds = end_seconds;
    map_light_keyframe_transaction.flags = flags;
    return true;
}

bool map_light_keyframe_transaction_pending(void) {
    return map_light_keyframe_transaction.active;
}

bool map_light_keyframe_transaction_stage(int depth,
                                          int x,
                                          int y,
                                          uint8_t scalar_bitmap,
                                          const uint16_t scalar[NUM_SUB_LAYERS],
                                          uint8_t rgb_bitmap,
                                          const uint16_t rgb[NUM_SUB_LAYERS][3]) {
    if (!map_light_keyframe_transaction.active || depth < -MAP2_MAX_DEPTH ||
        depth > MAP2_MAX_DEPTH || x < 0 || x >= map_width || y < 0 || y >= map_height ||
        map_width <= 0 || map_height <= 0) {
        return false;
    }
    size_t maximum = (size_t)map_width * (size_t)map_height * MAP2_LEVELS;
    if (map_light_keyframe_transaction.count >= maximum) {
        return false;
    }
    if (map_light_keyframe_transaction.count == map_light_keyframe_transaction.capacity) {
        size_t capacity = map_light_keyframe_transaction.capacity == 0
                              ? MIN((size_t)256, maximum)
                              : MIN(map_light_keyframe_transaction.capacity * 2, maximum);
        map_light_keyframe_transaction.entries =
            xreallocarray(map_light_keyframe_transaction.entries,
                          capacity,
                          sizeof(*map_light_keyframe_transaction.entries));
        map_light_keyframe_transaction.capacity = capacity;
    }
    map_light_keyframe_stage_t *entry =
        &map_light_keyframe_transaction.entries[map_light_keyframe_transaction.count++];
    entry->depth = depth;
    entry->x = x;
    entry->y = y;
    entry->scalar_bitmap = scalar_bitmap;
    memcpy(entry->scalar, scalar, sizeof(entry->scalar));
    entry->rgb_bitmap = rgb_bitmap;
    memcpy(entry->rgb, rgb, sizeof(entry->rgb));
    return true;
}

void map_light_keyframe_transaction_commit(void) {
    if (!map_light_keyframe_transaction.active) {
        return;
    }
    for (size_t i = 0; i < map_light_keyframe_transaction.count; i++) {
        map_light_keyframe_stage_t *entry = &map_light_keyframe_transaction.entries[i];
        if (!map_select_level(entry->depth, false)) {
            continue;
        }
        map_set_light_keyframe(entry->x,
                               entry->y,
                               map_light_keyframe_transaction.generation,
                               map_light_keyframe_transaction.start_seconds,
                               map_light_keyframe_transaction.end_seconds,
                               map_light_keyframe_transaction.flags,
                               entry->scalar_bitmap,
                               entry->scalar,
                               entry->rgb_bitmap,
                               entry->rgb);
    }
    map_select_level(0, true);
    map_light_keyframe_transaction_abort();
}

void map_light_keyframe_transaction_abort(void) {
    free(map_light_keyframe_transaction.entries);
    memset(&map_light_keyframe_transaction, 0, sizeof(map_light_keyframe_transaction));
}

/**
 * Get the height of the topmost floor on the specified square.
 * @param x
 * X position.
 * @param y
 * Y position.
 * @return
 * The height.
 */
static int get_top_floor_height(map_cell_t *cell, int sub_layer) {
    int16_t height;

    height = map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_FLOOR, sub_layer))->height;

    return MAX(0, height);
}

static void map_animation_redraw_request(int layer) {
    map_redraw_request(MAP_REDRAW_REASON_ANIMATION);
    if (layer <= LAYER_FMASK) {
        map_redraw_flag = 1;
    }
}

static bool map_animate_object(map_cell_t *cell, int layer) {
    Animations *animation;
    map_cell_layer_record_t *record = map_cell_layer_record(cell, layer, false);

    if (record == NULL || record->face == 0 || record->anim_speed == 0 ||
        record->anim_facing == 0) {
        return false;
    }

    animation = animation_get(record->face);
    if (animation == NULL) {
        record->face = 0;
        record->anim_speed = 0;
        return true;
    }

    if (!(record->flags & FFLAG_SLEEP) && !(record->flags & FFLAG_PARALYZED)) {
        record->anim_state++;
        map_animation_redraw_request(layer);
    } else {
        return false;
    }

    /* If beyond drawable states, reset */
    if (record->anim_state >= animation->frame) {
        record->anim_state = 0;
    }
    return true;
}

/** Advance presentation-only live alpha without mutating MAP2 authority. */
static bool map_animate_visibility(map_cell_t *cell) {
    bool changed = false;
    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        for (int object_layer = LAYER_ITEM; object_layer <= LAYER_EFFECT; object_layer++) {
            if (!map_visibility_transient_layer(object_layer)) {
                continue;
            }
            int layer = GET_MAP_LAYER(object_layer, sub_layer);
            map_cell_layer_record_t *record = map_cell_layer_record(cell, layer, false);
            if (record == NULL) {
                continue;
            }
            map_visibility_fade_t *fade = &record->visibility;
            if (!fade->initialized) {
                continue;
            }
            bool local_player = record->visibility_local_player;
            if (!fade->authorized || record->face == 0 || cell->fow) {
                map_visibility_fade_revoke(fade, LastTick);
                if (local_player) {
                    changed |= fade->alpha != 0;
                    fade->alpha = 0;
                    fade->from_alpha = 0;
                }
            } else {
                if (local_player) {
                    changed |= fade->alpha != UINT8_MAX || fade->target_alpha != UINT8_MAX;
                    fade->alpha = UINT8_MAX;
                    fade->from_alpha = UINT8_MAX;
                    fade->target_alpha = UINT8_MAX;
                    fade->transition_started = LastTick;
                } else {
                    map_visibility_fade_set_target(fade, UINT8_MAX, LastTick);
                }
            }
            if (!local_player || !fade->authorized || record->face == 0 || cell->fow) {
                changed |= map_visibility_fade_advance(fade, LastTick);
            }
            if (!fade->authorized && fade->alpha == 0 && record->face != 0) {
                map_clear_expired_visibility_layer(cell, sub_layer, object_layer);
            }
        }
    }
    if (changed) {
        map_animation_redraw_request(LAYER_LIVING);
    }
    return changed;
}

/** Publish a presentation-only record change to retained painter cohorts. */
static void map_cell_presentation_changed(size_t physical_index) {
    map_cell_header_t *header = &cells->headers[physical_index];
    header->revision++;
    if (header->revision == 0) {
        header->generation++;
    }
}

/**
 * Request one redraw when the visible timed-light blend enters a new game
 * minute.  The renderer still samples the exact bounded clock position, but
 * the redraw/cache invalidation boundary remains deliberately coarse and
 * deterministic.
 */
static void map_temporal_lighting_update(void) {
    if (!MapData.light_keyframe_valid ||
        MapData.light_keyframe_end_seconds <= MapData.light_keyframe_start_seconds) {
        map_temporal_lighting_bucket = UINT64_MAX;
        return;
    }

    uint64_t now;
    if (!telemetry_game_time_seconds(&now)) {
        return;
    }

    uint64_t duration = MapData.light_keyframe_end_seconds - MapData.light_keyframe_start_seconds;
    uint64_t progress = now <= MapData.light_keyframe_start_seconds
                            ? 0
                            : now - MapData.light_keyframe_start_seconds;
    progress = MIN(progress, duration);
    uint64_t bucket = (progress * UINT64_C(60)) / duration;
    if (bucket == map_temporal_lighting_bucket) {
        return;
    }
    map_temporal_lighting_bucket = bucket;

    bool endpoint_differs = false;
    size_t cell_count = (size_t)map_width * MAP_FOW_SIZE * map_height * MAP_FOW_SIZE;
    for (size_t level = 0; level < arraysize(level_cells) && !endpoint_differs; level++) {
        if (level_cells[level] == NULL || !(map_level_mask & (UINT16_C(1) << level))) {
            continue;
        }
        for (size_t index = 0; index < cell_count && !endpoint_differs; index++) {
            const map_cell_t *cell = map_cell_store_slot(level_cells[level], index, false);
            if (cell == NULL) {
                continue;
            }
            if (!map_cell_light_keyframe_record_read(cell)->valid) {
                continue;
            }
            for (uint8_t sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                if (!map_cell_light_record_read(cell, sub_layer)->next_known) {
                    continue;
                }
                if (map_cell_light_record_read(cell, sub_layer)->radiance !=
                    map_cell_light_record_read(cell, sub_layer)->next_radiance) {
                    endpoint_differs = true;
                    break;
                }
                for (size_t channel = 0; channel < 3; channel++) {
                    if (map_cell_light_record_read(cell, sub_layer)->rgb_radiance[channel] !=
                        map_cell_light_record_read(cell, sub_layer)->next_rgb_radiance[channel]) {
                        endpoint_differs = true;
                        break;
                    }
                }
            }
        }
    }

    if (!endpoint_differs) {
        return;
    }
    for (size_t level = 0; level < arraysize(level_lighting_revision); level++) {
        level_lighting_revision[level]++;
    }
    map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
}

static void map_flicker_lighting_update(void);
static void map_flicker_carry_forward(void);

void map_animate(void) {
    int x, y, layer;
    map_cell_t *cell;

    map_temporal_lighting_update();
    map_celestial_temporal_update();
    map_flicker_lighting_update();

    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        if (!(map_level_mask & (UINT16_C(1) << MAP2_DEPTH_INDEX(depth))) ||
            !map_select_level(depth, false)) {
            continue;
        }

        for (x = 0; x < map_width; x++) {
            for (y = 0; y < map_height; y++) {
                cell = MAP_CELL_GET_MIDDLE(x, y);
                size_t physical_index = map_cache_physical_index(x + MAP_STARTX, y + MAP_STARTY);
                bool cell_changed = map_animate_visibility(cell);

                if (cell->fow) {
                    /* A finished fade must not return when the tick wraps. */
                    if (cell->remembered_fade &&
                        LastTick - cell->remembered_tick >= MAP_VISIBILITY_FADE_DURATION_MS) {
                        cell->remembered_fade = 0;
                    }
                    map_cell_store_trim_slot(cells, physical_index);
                    if (cell_changed) {
                        map_cell_presentation_changed(physical_index);
                    }
                    continue;
                }

                for (layer = 0; layer < NUM_REAL_LAYERS; layer++) {
                    map_cell_layer_record_t *record = map_cell_layer_record(cell, layer, false);
                    if (record == NULL) {
                        continue;
                    }
                    if (record->glow_speed > 1) {
                        record->glow_state++;
                        map_animation_redraw_request(layer);
                        cell_changed = true;

                        if (record->glow_state > record->glow_speed) {
                            record->glow_state = 0;
                        }
                    }

                    if (record->anim_speed == 0) {
                        continue;
                    }

                    if (record->anim_last >= record->anim_speed) {
                        cell_changed |= map_animate_object(cell, layer);
                        record->anim_last = 1;
                    } else {
                        record->anim_last++;
                    }
                }
                map_cell_store_trim_slot(cells, physical_index);
                if (cell_changed) {
                    map_cell_presentation_changed(physical_index);
                }
            }
        }
    }

    map_select_level(0, true);
}

static uint16_t map_object_get_face(map_cell_t *cell, int layer) {
    int sub_layer, dir;
    Animations *animation;
    uint16_t face;

    const map_cell_layer_record_t *record = map_cell_layer_record_read(cell, layer);
    if (record->anim_speed == 0) {
        return record->face;
    }

    animation = animation_get(record->face);
    if (animation == NULL || record->anim_facing == 0) {
        return 0;
    }

    sub_layer = layer / NUM_LAYERS;
    dir = record->anim_facing - 1;

    if (animation->facings >= 25) {
        if (map_cell_actor_record_read(cell, sub_layer)->anim_flags & ANIM_FLAG_ATTACKING) {
            dir += 16;
        } else if (map_cell_actor_record_read(cell, sub_layer)->anim_flags & ANIM_FLAG_MOVING) {
            dir += 8;
        }
    }

    return animation_get_face(record->face, dir, record->anim_state, &face) ? face : 0;
}

/** Deferred UI annotation associated with a rendered map object. */
typedef struct map_annotation {
    map_cell_t *cell;
    sprite_effects_t effects;
    int32_t xl;
    int32_t yl;
    int32_t xoff;
    int32_t xoff2;
    int32_t xlen;
    int32_t bitmap_w;
    uint64_t record_identity;
    uint32_t cell_generation;
    uint16_t cell_revision;
    int16_t tile_x;
    int16_t tile_y;
    int8_t depth;
    uint8_t map_layer;
    uint8_t sub_layer;
} map_annotation_t;

/** One sprite deferred into the unified isometric painter order. */
typedef struct map_render_command {
    SDL_Surface *source;
    sprite_effects_t effects;
    int32_t x;
    int32_t y;
    int32_t bounds_x;
    int32_t bounds_y;
    int32_t bounds_w;
    int32_t bounds_h;
    int32_t sort_x;
    int32_t sort_y;
    int16_t tile_x;
    int16_t tile_y;
    size_t sequence;
    uint64_t record_identity;
    uint64_t presentation_token;
    int32_t presentation_x;
    int32_t presentation_y;
    uint8_t presentation_start_alpha;
    bool presentation_stale;
    uint32_t cell_generation;
    uint16_t cell_revision;
    uint8_t record_layer;
    uint8_t object_layer;
    uint8_t sub_layer;
    int8_t depth;
    int16_t midx;
    int16_t midy;
    int32_t projection_y;
    int32_t player_height_offset;
    int32_t level_support_height;
    int32_t elevation;
    bool draw_double;
    bool door;
    bool roof;
    bool door_hint;
    bool exit;
    bool local_player;
    bool fogged; ///< The cached tile is outside the current visible area.
    bool ground;
    bool ground_coverage;
    bool smooth_lighting;
    bool primary_level;
    SDL_Surface *living_occlusion_mask;
    bool transformed;
} map_render_command_t;

/** One deferred draw invocation retained even when it currently emits nothing. */
typedef struct map_render_candidate {
    size_t sequence;
    int16_t x;
    int16_t y;
    int16_t midx;
    int16_t midy;
    int32_t xpos;
    int32_t ypos;
    int32_t player_height_offset;
    int32_t level_support_height;
    uint8_t layer;
    uint8_t sub_layer;
    uint8_t alpha_forced;
    int8_t depth;
    bool smooth_lighting;
    bool lightmap_pending;
    bool ground_pass;
    bool primary_level;
} map_render_candidate_t;

/** Contiguous retained output and candidate ranges for one projected cell pass. */
typedef struct map_render_cohort {
    size_t candidates_first;
    size_t candidates_num;
    size_t commands_first;
    size_t commands_num;
    size_t annotations_first;
    size_t annotations_num;
    size_t tiles_first;
    size_t tiles_num;
    uint64_t record_identity;
    uint32_t cell_generation;
    uint16_t cell_revision;
    int16_t tile_x;
    int16_t tile_y;
    int8_t depth;
} map_render_cohort_t;

/** Per-frame command totals that can be replayed without walking the painter list. */
typedef struct map_benchmark_command_summary {
    uint64_t stretched_commands;
    uint64_t double_commands;
    uint64_t living_commands;
    uint64_t door_commands;
    uint64_t roof_commands;
    uint16_t command_depth_mask;
    uint16_t living_depth_mask;
    uint16_t door_depth_mask;
    uint16_t roof_depth_mask;
    bool frame_stretch;
    bool frame_living;
    bool frame_door;
    bool frame_roof;
} map_benchmark_command_summary_t;

/** Output accumulated while traversing independently cached map levels. */
typedef struct map_render_context {
    map_render_command_t *commands;
    map_annotation_t *annotations;
    SDL_Rect *tiles;
    map_render_candidate_t *candidates;
    map_render_cohort_t *cohorts;
    size_t commands_num;
    size_t commands_capacity;
    size_t annotations_num;
    size_t annotations_capacity;
    size_t tiles_num;
    size_t tiles_capacity;
    size_t candidates_num;
    size_t candidates_capacity;
    size_t cohorts_num;
    size_t cohorts_capacity;
    size_t next_sequence;
    map_cell_t *target_cell;
    SDL_Rect target_rect;
    uint64_t target_identity;
    uint32_t target_generation;
    uint16_t target_revision;
    int16_t target_tile_x;
    int16_t target_tile_y;
    int8_t target_depth;
    uint8_t target_sub_layer;
    bool commands_sorted;
    bool capture_candidates;
    map_benchmark_command_summary_t benchmark_summary;
} map_render_context_t;

static void map_render_context_sort(map_render_context_t *context);

static void map_benchmark_commands_accumulate(map_render_context_t *context,
                                              size_t commands_num,
                                              bool primary_surface,
                                              bool animation_only) {
    bool frame_stretch = false;
    bool frame_living = false;
    bool frame_door = false;
    bool frame_roof = false;
    map_benchmark_command_summary_t summary = {0};
    uint64_t animation_digest = UINT64_C(14695981039346656037);
    for (size_t index = 0; index < commands_num; index++) {
        const map_render_command_t *command = &context->commands[index];
        bool stretch = command->effects.stretch != 0;
        bool living = command->object_layer == LAYER_LIVING;
        summary.stretched_commands += stretch;
        summary.double_commands += command->draw_double;
        summary.living_commands += living;
        summary.door_commands += command->door;
        summary.roof_commands += command->roof;
        if (!primary_surface) {
            continue;
        }
        uint16_t depth_bit = UINT16_C(1) << MAP2_DEPTH_INDEX(command->depth);
        summary.command_depth_mask |= depth_bit;
        if (living)
            summary.living_depth_mask |= depth_bit;
        if (command->door)
            summary.door_depth_mask |= depth_bit;
        if (command->roof)
            summary.roof_depth_mask |= depth_bit;
        frame_stretch |= stretch;
        frame_living |= living;
        frame_door |= command->door;
        frame_roof |= command->roof;
        if (animation_only && (living || command->door || command->roof)) {
            animation_digest =
                map_cell_hash_bytes(animation_digest, &command->source, sizeof(command->source));
            animation_digest =
                map_cell_hash_bytes(animation_digest, &command->x, sizeof(command->x));
            animation_digest =
                map_cell_hash_bytes(animation_digest, &command->y, sizeof(command->y));
            animation_digest =
                map_cell_hash_bytes(animation_digest, &command->effects, sizeof(command->effects));
        }
    }
    context->benchmark_summary = summary;
    map_benchmark_statistics.stretched_commands += summary.stretched_commands;
    map_benchmark_statistics.double_commands += summary.double_commands;
    map_benchmark_statistics.living_commands += summary.living_commands;
    map_benchmark_statistics.door_commands += summary.door_commands;
    map_benchmark_statistics.roof_commands += summary.roof_commands;
    if (primary_surface) {
        summary.frame_stretch = frame_stretch;
        summary.frame_living = frame_living;
        summary.frame_door = frame_door;
        summary.frame_roof = frame_roof;
        context->benchmark_summary = summary;
        map_benchmark_statistics.command_depth_mask |= summary.command_depth_mask;
        map_benchmark_statistics.living_depth_mask |= summary.living_depth_mask;
        map_benchmark_statistics.door_depth_mask |= summary.door_depth_mask;
        map_benchmark_statistics.roof_depth_mask |= summary.roof_depth_mask;
        map_benchmark_statistics.primary_frames_with_stretch += summary.frame_stretch;
        map_benchmark_statistics.primary_frames_with_living += summary.frame_living;
        map_benchmark_statistics.primary_frames_with_door += summary.frame_door;
        map_benchmark_statistics.primary_frames_with_roof += summary.frame_roof;
    }
    if (animation_only) {
        map_benchmark_statistics.animation_reason_draws++;
        if (map_benchmark_animation_command_digest_valid &&
            animation_digest != map_benchmark_animation_command_digest) {
            map_benchmark_statistics.animation_command_transitions++;
        }
        map_benchmark_animation_command_digest = animation_digest;
        map_benchmark_animation_command_digest_valid = true;
    }
}

static void map_benchmark_commands_retain(const map_render_context_t *context) {
    const map_benchmark_command_summary_t *summary = &context->benchmark_summary;
    map_benchmark_statistics.render_commands += context->commands_num;
    map_benchmark_statistics.reused_render_commands += context->commands_num;
    map_benchmark_statistics.stretched_commands += summary->stretched_commands;
    map_benchmark_statistics.double_commands += summary->double_commands;
    map_benchmark_statistics.living_commands += summary->living_commands;
    map_benchmark_statistics.door_commands += summary->door_commands;
    map_benchmark_statistics.roof_commands += summary->roof_commands;
    map_benchmark_statistics.command_depth_mask |= summary->command_depth_mask;
    map_benchmark_statistics.living_depth_mask |= summary->living_depth_mask;
    map_benchmark_statistics.door_depth_mask |= summary->door_depth_mask;
    map_benchmark_statistics.roof_depth_mask |= summary->roof_depth_mask;
    map_benchmark_statistics.primary_frames_with_stretch += summary->frame_stretch;
    map_benchmark_statistics.primary_frames_with_living += summary->frame_living;
    map_benchmark_statistics.primary_frames_with_door += summary->frame_door;
    map_benchmark_statistics.primary_frames_with_roof += summary->frame_roof;
    map_benchmark_statistics.peak_render_commands =
        MAX(map_benchmark_statistics.peak_render_commands, context->commands_num);
}

/** Stable geometry identity for one visible exit cue member. */
typedef struct map_exit_cue_key {
    int16_t tile_x;
    int16_t tile_y;
    int32_t x;
    int32_t y;
    int32_t elevation;
    int8_t depth;
    int16_t zoom_x;
    int16_t zoom_y;
    int16_t rotate;
    SDL_Surface *source;
    Uint64 source_generation;
    bool draw_double;
} map_exit_cue_key_t;

/** One cached outer perimeter for a connected group of exits. */
typedef struct map_exit_cue {
    SDL_Surface *surface;
    int32_t x;
    int32_t y;
    map_exit_cue_key_t *keys;
    size_t keys_num;
} map_exit_cue_t;

/** Grouped exit geometry retained between a full and animation-only redraw. */
typedef struct map_exit_cue_cache {
    map_exit_cue_t *groups;
    size_t groups_num;
    map_exit_cue_key_t *keys;
    size_t keys_num;
    bool valid;
} map_exit_cue_cache_t;

/** Geometry/effect identity that controls one living-occlusion result. */
typedef struct map_living_outline_key {
    SDL_Surface *source;
    Uint64 source_generation;
    int32_t x;
    int32_t y;
    uint32_t flags;
    uint32_t stretch;
    int16_t zoom_x;
    int16_t zoom_y;
    int16_t rotate;
    uint8_t dark_level;
    uint8_t alpha;
    uint8_t object_layer;
    bool draw_double;
    bool local_player;
    bool fogged;
} map_living_outline_key_t;

/** One retained final outline submitted without rebuilding a CPU effect. */
typedef struct map_living_outline {
    SDL_Surface *surface;
    int32_t x;
    int32_t y;
} map_living_outline_t;

/** Living silhouettes retained while their complete geometry cohort is stable. */
typedef struct map_living_outline_cache {
    map_living_outline_key_t *keys;
    size_t keys_num;
    map_living_outline_t *outlines;
    size_t outlines_num;
    bool valid;
} map_living_outline_cache_t;

static map_exit_cue_cache_t map_animation_exit_cues;
static map_living_outline_cache_t map_animation_living_outlines;

/**
 * Structure used to pass data between the rendering loops in map_draw_map()
 * and the actual rendering logic in draw_map_object().
 *
 * Try to keep this structure aligned whenever extending it.
 */
typedef struct map_render_data {
    int16_t x; ///< X index in the cells array.
    int16_t y; ///< Y index in the cells array.

    int16_t midx; ///< X index in the cells array of the middlemost cell.
    int16_t midy; ///< Y index in the cells array of the middlemost cell.

    int32_t xpos; ///< X coordinate where to render.
    int32_t ypos; ///< Y coordinate where to render.
    int32_t player_height_offset; ///< Player height offset.
    int32_t level_support_height; ///< Ground elevation supporting an upper level.

    map_cell_t *cell; ///< Cell that is being rendered.
    map_render_context_t *render_context; ///< Unified output for every physical level.

    uint8_t layer; ///< Layer to render on.
    uint8_t sub_layer; ///< Sub-layer to render on.
    uint8_t alpha_forced; ///< Force applying the specified alpha value.
    bool smooth_lighting; ///< Whether smooth world lighting is enabled.
    bool lightmap_pending; ///< Whether the ground lightmap has not been composited yet.
    bool defer_rendering; ///< Queue this sprite in the global painter order.
    bool ground_pass; ///< This command belongs to the cached linked-level ground pass.
    bool world_surface; ///< Whether this is a world-rendering surface.
    bool primary_level; ///< Whether this is the player's physical level.
    int8_t depth; ///< Linked-map depth relative to the player.
} map_render_data_t;

/** One map cell that passed the projection and viewport visibility checks. */
typedef struct map_visible_tile {
    int16_t x;
    int16_t y;
    int32_t xpos;
    int32_t ypos;
    int32_t level_support_height;
    map_cell_t *cell;
} map_visible_tile_t;

static uint8_t map_lighting_sub_layer(const map_cell_t *cell);

/** Ground and authored roofs sample the projected light field. */
static bool map_object_uses_projected_lighting(const map_render_data_t *data,
                                               const map_cell_layer_record_t *record) {
    return data->ground_pass || record->roof;
}

static void map_lighting_radiance(int x,
                                  int y,
                                  const map_cell_t *cell,
                                  uint8_t sub_layer,
                                  uint16_t *scalar,
                                  uint16_t rgb[3]);

static void
map_client_lighting_apply(int x, int y, uint8_t sub_layer, uint16_t *scalar, uint16_t rgb[3]);

/** Historical scalar storage is not current lighting authority after a soft clear. */
static uint16_t map_remembered_discrete_radiance(int x,
                                                 int y,
                                                 const map_cell_t *cell,
                                                 uint8_t sub_layer,
                                                 uint16_t composed) {
    const map_cell_light_record_t *light = map_cell_light_record_read(cell, sub_layer);
    uint16_t radiance = composed;
    uint16_t rgb[3] = {composed, composed, composed};
    if (!light->known) {
        map_lighting_radiance(x, y, cell, sub_layer, &radiance, rgb);
    }
    map_visibility_apply_remembered(&radiance, rgb, map_cell_remembered_progress(cell));
    return radiance;
}

static void draw_map_object(SDL_Surface *surface, map_render_data_t *data) {
    HARD_ASSERT(surface != NULL);
    HARD_ASSERT(data != NULL);

    map_render_context_t *capture = data->render_context;
    if (capture != NULL && capture->capture_candidates) {
        if (capture->candidates_num == capture->candidates_capacity) {
            capture->candidates_capacity =
                capture->candidates_capacity == 0 ? 512 : capture->candidates_capacity * 2;
            capture->candidates = xreallocarray(capture->candidates,
                                                capture->candidates_capacity,
                                                sizeof(*capture->candidates));
        }
        size_t candidate_index = capture->candidates_num++;
        capture->candidates[candidate_index] = (map_render_candidate_t){
            .sequence = candidate_index,
            .x = data->x,
            .y = data->y,
            .midx = data->midx,
            .midy = data->midy,
            .xpos = data->xpos,
            .ypos = data->ypos,
            .player_height_offset = data->player_height_offset,
            .level_support_height = data->level_support_height,
            .layer = data->layer,
            .sub_layer = data->sub_layer,
            .alpha_forced = data->alpha_forced,
            .depth = data->depth,
            .smooth_lighting = data->smooth_lighting,
            .lightmap_pending = data->lightmap_pending,
            .ground_pass = data->ground_pass,
            .primary_level = data->primary_level,
        };
    }

    uint8_t map_layer = GET_MAP_LAYER(data->layer, data->sub_layer);
    bool remembered = map_layer_is_remembered(data->layer);
    bool transient = map_visibility_transient_layer(data->layer);
    const map_cell_layer_record_t *record = map_cell_layer_record_read(data->cell, map_layer);
    const map_visibility_fade_t *fade = &record->visibility;
    bool stale = transient && !fade->authorized && data->world_surface;
    sprite_struct *face_sprite = NULL;
    SDL_Surface *source;
    if (stale) {
        /* Revocation clears actor animation flags. Do not resolve a new hidden
         * face (or require it to be loaded) before replaying the shown source. */
        source = gpu_renderer_map_presentation_source(data->cell->painter_identity,
                                                      (uint32_t)map_layer << 2U,
                                                      record->presentation_token);
        if (source == NULL) {
            return;
        }
    } else {
        uint16_t face = map_object_get_face(data->cell, map_layer);
        if (face == 0 || face >= MAX_FACE_TILES) {
            return;
        }
        face_sprite = image_get_sprite(face);
        if (face_sprite == NULL || face_sprite->bitmap == NULL) {
            return;
        }
        source = face_sprite->bitmap;
    }

    /* When rendering on the map surface, avoid rendering the object
     * when it's too high up and either in the FoW or the map has the
     * "height difference" feature enabled. */
    if (data->world_surface && ((data->cell->fow && !remembered) || MapData.height_diff) &&
        abs(get_top_floor_height(data->cell, data->sub_layer) - data->player_height_offset) >
            HEIGHT_MAX_RENDER) {
        return;
    }

    int bitmap_h = source->h;
    int bitmap_w = source->w;

    sprite_effects_t effects = {0};
    effects.rotate = map_cell_layer_record_read(data->cell, map_layer)->rotate;
    effects.zoom_x = map_cell_layer_record_read(data->cell, map_layer)->zoom_x;
    effects.zoom_y = map_cell_layer_record_read(data->cell, map_layer)->zoom_y;

    if (effects.rotate != 0) {
        rotozoomSurfaceSizeXY(bitmap_w,
                              bitmap_h,
                              effects.rotate,
                              effects.zoom_x != 0 ? effects.zoom_x / 100.0 : 1.0,
                              effects.zoom_y != 0 ? effects.zoom_y / 100.0 : 1.0,
                              &bitmap_w,
                              &bitmap_h);
    } else if ((effects.zoom_x != 0 && effects.zoom_x != 100) ||
               (effects.zoom_y != 0 && effects.zoom_y != 100)) {
        zoomSurfaceSize(bitmap_w,
                        bitmap_h,
                        effects.zoom_x != 0 ? effects.zoom_x / 100.0 : 1.0,
                        effects.zoom_y != 0 ? effects.zoom_y / 100.0 : 1.0,
                        &bitmap_w,
                        &bitmap_h);
    }

    int xlen;
    int xoff;
    int yl;
    int xl;
    /* Multi-part object? */
    if (map_cell_layer_record_read(data->cell, map_layer)->quick_pos) {
        uint8_t mnr = map_cell_layer_record_read(data->cell, map_layer)->quick_pos;
        uint8_t mid = mnr >> 4;
        mnr &= 0x0f;
        xlen = MultiArchs[mid].xlen;
        yl = data->ypos - MultiArchs[mid].part[mnr].yoff + MultiArchs[mid].ylen - bitmap_h;

        /* Center overlapping X borders */
        xl = 0;
        if (bitmap_w > MultiArchs[mid].xlen) {
            xl = (MultiArchs[mid].xlen - bitmap_w) >> 1;
        }

        xoff = data->xpos - MultiArchs[mid].part[mnr].xoff;
        xl += xoff;
    } else {
        /* Calculate offsets */
        xlen = MAP_TILE_POS_XOFF;
        yl = (data->ypos + MAP_TILE_POS_YOFF) - bitmap_h;
        xoff = xl = data->xpos;

        if (bitmap_w > MAP_TILE_POS_XOFF) {
            xl -= (bitmap_w - MAP_TILE_POS_XOFF) / 2;
        }
    }

    xl += map_cell_layer_record_read(data->cell, map_layer)->align;

    snprintf((effects.glow), sizeof((effects.glow)), "%s", map_cell_layer_record_read(data->cell, map_layer)->glow);
    effects.glow_speed = map_cell_layer_record_read(data->cell, map_layer)->glow_speed;
    effects.glow_state = map_cell_layer_record_read(data->cell, map_layer)->glow_state;

    if (effect_has_overlay()) {
        BIT_SET(effects.flags, SPRITE_FLAG_EFFECTS);
    }

    if (data->cell->fow && !remembered &&
        (!data->cell->structural_fow || data->layer <= LAYER_FMASK)) {
        BIT_SET(effects.flags, SPRITE_FLAG_FOW);
    } else if (map_cell_layer_record_read(data->cell, map_layer)->infravision) {
        BIT_SET(effects.flags, SPRITE_FLAG_RED);
    } else if (map_cell_layer_record_read(data->cell, map_layer)->flags & FFLAG_INVISIBLE) {
        BIT_SET(effects.flags, SPRITE_FLAG_GRAY);
    } else if (data->world_surface && data->smooth_lighting && !data->lightmap_pending) {
        if (map_object_uses_projected_lighting(data,
                                               map_cell_layer_record_read(data->cell, map_layer))) {
            BIT_SET(effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE);
        } else {
            BIT_SET(effects.flags, SPRITE_FLAG_SMOOTH_DARK);
            effects.smooth_dark_y =
                data->ypos + MAP_TILE_POS_YOFF -
                map_cell_layer_record_read(data->cell, GET_MAP_LAYER(LAYER_FLOOR, data->sub_layer))
                    ->height +
                data->player_height_offset;
        }
    } else if (!data->lightmap_pending) {
        BIT_SET(effects.flags, SPRITE_FLAG_DARK);
    }

    if (!data->world_surface) {
        BITMASK_CLEAR(effects.flags, BIT_MASK(SPRITE_FLAG_RED) | BIT_MASK(SPRITE_FLAG_FOW));
        BIT_SET(effects.flags, SPRITE_FLAG_DARK);
    }

    if (BIT_QUERY(effects.flags, SPRITE_FLAG_DARK)) {
        uint16_t radiance = map_cell_light_record_read(data->cell, data->sub_layer)->radiance;
        /* Discrete lighting composes client light like the smooth path, on
         * remembered cells too: they keep receiving their coarse level. */
        uint16_t rgb[3] = {radiance, radiance, radiance};
        map_client_lighting_apply(data->x, data->y, data->sub_layer, &radiance, rgb);
        if (data->cell->fow && remembered) {
            radiance = map_remembered_discrete_radiance(
                data->x, data->y, data->cell, data->sub_layer, radiance);
        } else if (data->world_surface && data->primary_level && data->depth == 0 &&
                   !data->cell->fow) {
            radiance = map_visibility_add_player_radiance(
                radiance,
                map_visibility_field_weight(data->x - data->midx, data->y - data->midy));
        }
        effects.dark_level =
            (UINT8_MAX - lighting_radiance_to_level(radiance)) * DARK_LEVELS / UINT8_MAX;
    }

    effects.alpha = map_cell_layer_record_read(data->cell, map_layer)->alpha;
    uint8_t authored_alpha = effects.alpha != 0 ? effects.alpha : UINT8_MAX;
    if (transient) {
        if (!fade->initialized || fade->alpha == 0) {
            return;
        }
        if (effects.alpha != 0) {
            effects.alpha = MIN(effects.alpha, fade->alpha);
        } else {
            effects.alpha = fade->alpha;
        }
    }

    if (data->alpha_forced != 0) {
        if (effects.alpha != 0) {
            effects.alpha = MIN(effects.alpha, data->alpha_forced);
        } else {
            effects.alpha = data->alpha_forced;
        }
    }

    uint8_t presentation_start_alpha = transient ? MIN(authored_alpha, fade->from_alpha) : 0;
    if (data->alpha_forced != 0) {
        presentation_start_alpha = MIN(presentation_start_alpha, data->alpha_forced);
    }

    /* Stretch floor and floor mask layers. */
    if (data->layer <= LAYER_FMASK) {
        effects.stretch = map_cell_sublayer_record_read(data->cell, data->sub_layer)->stretch;
    }

    if (data->layer == LAYER_LIVING || data->layer == LAYER_EFFECT || data->layer == LAYER_ITEM ||
        data->layer == LAYER_ITEM2) {
        yl -= get_top_floor_height(data->cell, data->sub_layer);
    } else {
        yl -= map_cell_layer_record_read(data->cell, GET_MAP_LAYER(LAYER_FLOOR, data->sub_layer))
                  ->height;
    }

    yl += data->player_height_offset;

    /* Move the object up/down depending on its height, but only for
     * non-floor layers. */
    if (data->layer > LAYER_FLOOR) {
        yl -= map_cell_layer_record_read(data->cell, map_layer)->height;
    }

    const map_cell_header_t *cell_header =
        &cells->headers[map_cache_physical_index(data->x, data->y)];
    HARD_ASSERT(data->defer_rendering);
    {
        map_render_context_t *context = data->render_context;
        HARD_ASSERT(context != NULL);
        if (context->commands_num == context->commands_capacity) {
            context->commands_capacity =
                context->commands_capacity == 0 ? 256 : context->commands_capacity * 2;
            context->commands = xreallocarray(context->commands,
                                              context->commands_capacity,
                                              sizeof(*context->commands));
        }
        bool transformed = stale || effects.rotate != 0 ||
                           (effects.zoom_x != 0 && effects.zoom_x != 100) ||
                           (effects.zoom_y != 0 && effects.zoom_y != 100);
        int bounds_x = xl;
        int bounds_y = yl;
        int bounds_w = bitmap_w;
        int bounds_h = bitmap_h;
        if (!transformed) {
            bounds_x += face_sprite->border_left;
            bounds_y += face_sprite->border_up;
            bounds_w -= face_sprite->border_left + face_sprite->border_right;
            bounds_h -= face_sprite->border_up + face_sprite->border_down;
        }
        if (map_cell_layer_record_read(data->cell, map_layer)->draw_double) {
            bounds_y -= 22;
            bounds_h += 22;
        }
        context->commands[context->commands_num] = (map_render_command_t){
            .source = source,
            .effects = effects,
            .x = xl,
            .y = yl,
            .bounds_x = bounds_x,
            .bounds_y = bounds_y,
            .bounds_w = MAX(1, bounds_w),
            .bounds_h = MAX(1, bounds_h),
            .sort_x = data->xpos,
            /* Preserve the established world-tile traversal from the top corner
             * down. The physical level's 46-pixel display lift must not move
             * that tile earlier or later in painter order; levels sharing the
             * same world diagonal retain their low-to-high queue sequence. */
            .sort_y =
                data->ypos + data->depth * MAP_LEVEL_PIXEL_HEIGHT + data->level_support_height,
            .sequence =
                context->capture_candidates ? context->candidates_num - 1U : context->next_sequence,
            .record_identity = data->cell->painter_identity,
            .presentation_token =
                transient && data->world_surface &&
                        !map_cell_layer_record_read(data->cell, map_layer)->visibility_local_player
                    ? map_cell_layer_record_read(data->cell, map_layer)->presentation_token
                    : 0,
            .presentation_x = data->xpos,
            .presentation_y = data->ypos + data->player_height_offset,
            .presentation_start_alpha = presentation_start_alpha,
            .presentation_stale = transient && !fade->authorized,
            .cell_generation = cell_header->generation,
            .cell_revision = cell_header->revision,
            .record_layer = map_layer,
            .tile_x = data->x,
            .tile_y = data->y,
            .object_layer = data->layer,
            .sub_layer = data->sub_layer,
            .depth = data->depth,
            .midx = data->midx,
            .midy = data->midy,
            .projection_y = data->ypos,
            .player_height_offset = data->player_height_offset,
            .level_support_height = data->level_support_height,
            .elevation =
                data->level_support_height +
                map_cell_layer_record_read(data->cell, GET_MAP_LAYER(LAYER_FLOOR, data->sub_layer))
                    ->height +
                (data->layer > LAYER_FLOOR
                     ? map_cell_layer_record_read(data->cell, map_layer)->height
                     : 0),
            .draw_double = map_cell_layer_record_read(data->cell, map_layer)->draw_double,
            .door = (map_cell_sublayer_record_read(data->cell, data->sub_layer)->door &
                     (UINT8_C(1) << (data->layer - 1))) != 0,
            .roof = map_cell_layer_record_read(data->cell, map_layer)->roof != 0,
            .exit = !data->cell->fow &&
                    (map_cell_sublayer_record_read(data->cell, data->sub_layer)->exit &
                     (UINT8_C(1) << (data->layer - 1))) != 0,
            .local_player = data->primary_level && data->x == data->midx && data->y == data->midy &&
                            data->layer == LAYER_LIVING &&
                            data->sub_layer == MIN(MapData.player_sub_layer, NUM_SUB_LAYERS - 1),
            .fogged = data->cell->fow && !remembered,
            .ground = data->ground_pass,
            .ground_coverage = data->ground_pass && data->layer >= LAYER_FLOOR &&
                               data->layer <= LAYER_FMASK &&
                               data->sub_layer == map_lighting_sub_layer(data->cell) &&
                               !map_cell_layer_record_read(data->cell, map_layer)->roof,
            .smooth_lighting = data->smooth_lighting,
            .primary_level = data->primary_level,
            .transformed = transformed,
        };
        context->next_sequence++;
        context->commands_num++;
    }

    /* Rest of the code deals with rendering on the map widget. */
    if (!data->world_surface) {
        return;
    }

    int xoff2;
    if (xlen == MAP_TILE_POS_XOFF) {
        xoff2 = (int)(((double)xlen / 100.0) * 25.0);
    } else {
        xoff2 = (int)(((double)xlen / 100.0) * 20.0);
    }

    if ((!transient || map_visibility_fade_interactive(fade)) &&
        ((data->layer == LAYER_LIVING &&
          map_cell_actor_record_read(data->cell, data->sub_layer)->name[0] != '\0') ||
         map_cell_layer_record_read(data->cell, map_layer)->flags != 0)) {
        map_render_context_t *context = data->render_context;
        if (context->annotations_num == context->annotations_capacity) {
            context->annotations_capacity =
                context->annotations_capacity == 0 ? 64 : context->annotations_capacity * 2;
            context->annotations = xreallocarray(context->annotations,
                                                 context->annotations_capacity,
                                                 sizeof(*context->annotations));
        }
        map_annotation_t *annotation = &context->annotations[context->annotations_num++];
        *annotation = (map_annotation_t){
            .cell = data->cell,
            .xl = xl,
            .yl = yl,
            .xoff = xoff,
            .xoff2 = xoff2,
            .xlen = xlen,
            .bitmap_w = bitmap_w,
            .record_identity = data->cell->painter_identity,
            .cell_generation = cell_header->generation,
            .cell_revision = cell_header->revision,
            .tile_x = data->x,
            .tile_y = data->y,
            .depth = data->depth,
            .map_layer = map_layer,
            .sub_layer = data->sub_layer,
        };
        annotation->effects.alpha = effects.alpha;
        annotation->effects.stretch = effects.stretch;
        annotation->effects.zoom_x = effects.zoom_x;
        annotation->effects.zoom_y = effects.zoom_y;
        annotation->effects.rotate = effects.rotate;
    }

    if (data->layer == LAYER_FLOOR && tiles_debug) {
        map_render_context_t *context = data->render_context;
        if (context->tiles_num == context->tiles_capacity) {
            context->tiles_capacity =
                context->tiles_capacity == 0 ? 128 : context->tiles_capacity * 2;
            context->tiles =
                xreallocarray(context->tiles, context->tiles_capacity, sizeof(*context->tiles));
        }
        context->tiles[context->tiles_num].x = xl;
        context->tiles[context->tiles_num].y = yl;
        context->tiles[context->tiles_num].w = data->x;
        context->tiles[context->tiles_num].h = data->y;
        context->tiles_num++;
    }

    if (data->layer == LAYER_LIVING && !data->cell->fow &&
        (!transient || map_visibility_fade_interactive(fade)) &&
        map_cell_actor_record_read(data->cell, data->sub_layer)->probe != 0) {
        map_render_context_t *context = data->render_context;
        context->target_cell = data->cell;
        context->target_identity = data->cell->painter_identity;
        context->target_generation = cell_header->generation;
        context->target_revision = cell_header->revision;
        context->target_tile_x = data->x;
        context->target_tile_y = data->y;
        context->target_depth = data->depth;
        context->target_sub_layer = data->sub_layer;
        context->target_rect.x = xoff + xoff2;
        context->target_rect.y = yl - 9;
        context->target_rect.w = (xlen - xoff2 * 2);
        context->target_rect.h = 1;
    }
}

/** Draw names and status icons after world lighting has been composited. */
static void map_draw_annotations(SDL_Surface *surface, map_render_context_t *context) {
    HARD_ASSERT(context != NULL);

    for (size_t i = 0; i < context->annotations_num; i++) {
        map_annotation_t *annotation = &context->annotations[i];
        map_cell_t *cell = annotation->cell;
        uint8_t map_layer = annotation->map_layer;
        uint8_t sub_layer = annotation->sub_layer;

        if ((map_layer % NUM_LAYERS) + 1 == LAYER_LIVING &&
            map_cell_actor_record_read(cell, sub_layer)->name[0] != '\0' &&
            setting_get_int(OPT_CAT_MAP, OPT_PLAYER_NAMES)) {
            bool draw_name = false;
            const char *name = map_cell_actor_record_read(cell, sub_layer)->name;

            if (setting_get_int(OPT_CAT_MAP, OPT_PLAYER_NAMES) == 1) {
                draw_name = true;
            } else if (setting_get_int(OPT_CAT_MAP, OPT_PLAYER_NAMES) == 2) {
                draw_name = map_cell_actor_record_read(cell, sub_layer)->target_object_count != 0;
            } else if (setting_get_int(OPT_CAT_MAP, OPT_PLAYER_NAMES) == 3) {
                draw_name = map_cell_actor_record_read(cell, sub_layer)->target_object_count == 0;
            }

            if (draw_name) {
#ifdef ATRINIK_WIDGET_TESTS
                if (map_ui_test_active) {
                    map_ui_test_names++;
                }
#endif
                int x = annotation->xoff + annotation->xoff2 +
                        (annotation->xlen - annotation->xoff2 * 2) / 2 -
                        text_get_width(FONT_SANS9, name, 0) / 2 - 2;
                if (surface != NULL) {
                    text_show(surface,
                              FONT_SANS9,
                              name,
                              x,
                              annotation->yl - 24,
                              map_cell_actor_record_read(cell, sub_layer)->color,
                              TEXT_OUTLINE,
                              NULL);
                } else {
                    text_show_root(FONT_SANS9,
                                   name,
                                   x,
                                   annotation->yl - 24,
                                   map_cell_actor_record_read(cell, sub_layer)->color,
                                   TEXT_OUTLINE,
                                   NULL);
                }
            }
        }

        if (map_cell_layer_record_read(cell, map_layer)->flags & FFLAG_SLEEP) {
            surface_show_effects(surface,
                                 annotation->xl + annotation->bitmap_w / 2,
                                 annotation->yl - 5,
                                 NULL,
                                 TEXTURE_CLIENT("sleep"),
                                 &annotation->effects);
        }

        if (map_cell_layer_record_read(cell, map_layer)->flags & FFLAG_CONFUSED) {
            surface_show_effects(surface,
                                 annotation->xl + annotation->bitmap_w / 2 - 1,
                                 annotation->yl - 4,
                                 NULL,
                                 TEXTURE_CLIENT("confused"),
                                 &annotation->effects);
        }

        if (map_cell_layer_record_read(cell, map_layer)->flags & FFLAG_SCARED) {
            surface_show_effects(surface,
                                 annotation->xl + annotation->bitmap_w / 2 + 10,
                                 annotation->yl - 4,
                                 NULL,
                                 TEXTURE_CLIENT("scared"),
                                 &annotation->effects);
        }

        if (map_cell_layer_record_read(cell, map_layer)->flags & FFLAG_BLINDED) {
            surface_show_effects(surface,
                                 annotation->xl + annotation->bitmap_w / 2 + 3,
                                 annotation->yl - 6,
                                 NULL,
                                 TEXTURE_CLIENT("blind"),
                                 &annotation->effects);
        }

        if (map_cell_layer_record_read(cell, map_layer)->flags & FFLAG_PARALYZED) {
            surface_show_effects(surface,
                                 annotation->xl + annotation->bitmap_w / 2 + 3,
                                 annotation->yl + 3,
                                 NULL,
                                 TEXTURE_CLIENT("paralyzed"),
                                 &annotation->effects);
        }
    }

    context->annotations_num = 0;
}

/**
 * Calculates whether the specified coordinates are behind a wall.
 *
 * @param dx
 * Start X.
 * @param dy
 * Start Y.
 * @param sx
 * End X.
 * @param sy
 * End Y.
 * @return
 * Whether the coordinates @p dx and @p dy are behind a wall or not.
 */
static bool obj_is_behind_wall(int dx, int dy, int sx, int sy) {
    int fraction, dx2, dy2, stepx, stepy;
    int x = sx, y = sy;
    int distance_x = dx - sx;
    int distance_y = dy - sy;

    BRESENHAM_INIT(distance_x, distance_y, fraction, stepx, stepy, dx2, dy2);

    while (1) {
        if (x == dx && y == dy) {
            return false;
        }

        if (x < 0 || x >= map_width || y < 0 || y >= map_height) {
            return false;
        }

        for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
            map_cell_t *cell = MAP_CELL_GET_MIDDLE(x, y);

            if (map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_WALL, sub_layer))->face != 0) {
                return true;
            }
        }

        BRESENHAM_STEP(x, y, fraction, stepx, stepy, dx2, dy2);
    }
}

/** Return the base-map elevation that supports a linked level at one tile. */
static int map_level_support_height(int x, int y, int depth) {
    if (depth <= 0) {
        return 0;
    }

    map_cell_store_t *base_cells = level_cells[MAP2_DEPTH_INDEX(0)];
    int cache_width = map_width * MAP_FOW_SIZE;
    int cache_height = map_height * MAP_FOW_SIZE;
    if (base_cells == NULL || x < 0 || x >= cache_width || y < 0 || y >= cache_height) {
        return 0;
    }

    size_t index = map_cache_physical_index(x, y);
    return base_cells->headers[index].support_height;
}

/**
 * Determine if an object being rendered should be culled.
 *
 * @param surface
 * Surface that rendering is being done for.
 * @param data
 * Rendering data.
 * @return
 * Whether the object should be culled.
 */
static bool map_should_cull(SDL_Surface *surface, map_render_data_t *data) {
    /* Determine the distance of the object relative to the PC. */
    int distance_x = data->x - map_width * MAP_FOW_SIZE / 2;
    int distance_y = data->y - map_height * MAP_FOW_SIZE / 2;
    int distance = isqrt(distance_x * distance_x + distance_y * distance_y);
    if (distance > 3) {
        /* Too far away, no culling. */
        return false;
    }

    /* Must be in the southern or eastern quadrant to be culled. */
    if (data->x < map_width * MAP_FOW_SIZE / 2 || data->y < map_height * MAP_FOW_SIZE / 2) {
        return false;
    }

    bool cull = false;
    int range = 2;

    for (int sub_layer2 = NUM_SUB_LAYERS - 1; sub_layer2 > 0; sub_layer2--) {
        int16_t height =
            map_cell_layer_record_read(data->cell, GET_MAP_LAYER(LAYER_EFFECT, sub_layer2))->height;
        if (height - data->player_height_offset > 50) {
            range = 0;
        }
    }

    if (range == 0) {
        cull = true;
    }

    for (int nx = data->x - range; nx <= data->x && !cull; nx++) {
        for (int ny = data->y - range; ny <= data->y && !cull; ny++) {
            map_cell_t *cell2 = MAP_CELL_GET(nx, ny);

            for (int sub_layer2 = 0; sub_layer2 < NUM_SUB_LAYERS; sub_layer2++) {
                if (map_cell_sublayer_record_read(cell2, sub_layer2)->secondpass &
                        (1 << (LAYER_WALL - 1)) &&
                    !obj_is_behind_wall(nx,
                                        ny,
                                        map_width * MAP_FOW_SIZE / 2,
                                        map_height * MAP_FOW_SIZE / 2)) {
                    cull = true;
                    break;
                }
            }
        }
    }

    return cull && range != 0;
}

/**
 * Determine if a specified tile should be rendered.
 *
 * Assigns the cell to be rendered in the map render data structure on success.
 *
 * @param surface
 * Surface rendering is being done on.
 * @param data
 * Map rendering data.
 * @return
 * Whether the tile should be rendered.
 */
static bool map_should_draw(SDL_Surface *surface, map_render_data_t *data) {
    HARD_ASSERT(surface != NULL);
    HARD_ASSERT(data != NULL);

    data->xpos = surface->w / 2 - MAP_TILE_POS_XOFF / 2 + (data->x - data->midx) * MAP_TILE_YOFF -
                 (data->y - data->midy) * MAP_TILE_YOFF;
    data->ypos = surface->h / 2 - MAP_TILE_POS_YOFF / 2 + (data->x - data->midx) * MAP_TILE_XOFF +
                 (data->y - data->midy) * MAP_TILE_XOFF;
    data->level_support_height = map_level_support_height(data->x, data->y, data->depth);
    data->ypos -= data->depth * MAP_LEVEL_PIXEL_HEIGHT;
    data->ypos -= data->level_support_height;

    if (!data->world_surface) {
        data->ypos -= map_width * MAP_TILE_XOFF + map_height * MAP_TILE_XOFF * (MAP_FOW_SIZE / 2);
        data->ypos -= map_height * MAP_TILE_YOFF;
    }

    data->cell = MAP_CELL_GET(data->x, data->y);
    return true;
}

/** Build the stable traversal set reused by a level's ground and object passes. */
static map_visible_tile_t *map_visible_tiles_create(SDL_Surface *surface,
                                                    const map_render_data_t *prototype,
                                                    int x,
                                                    int y,
                                                    int w,
                                                    int h,
                                                    size_t *tiles_num) {
    HARD_ASSERT(surface != NULL);
    HARD_ASSERT(prototype != NULL);
    HARD_ASSERT(tiles_num != NULL);

    size_t capacity = (size_t)(w - x) * (size_t)(h - y);
    if (capacity == 0) {
        *tiles_num = 0;
        return NULL;
    }

    map_visible_tile_t *tiles = xmallocarray(capacity, sizeof(*tiles));
    map_render_data_t data = *prototype;
    size_t output = 0;
    for (data.x = x; data.x < w; data.x++) {
        for (data.y = y; data.y < h; data.y++) {
            if (!map_should_draw(surface, &data)) {
                continue;
            }

            tiles[output++] = (map_visible_tile_t){
                .x = data.x,
                .y = data.y,
                .xpos = data.xpos,
                .ypos = data.ypos,
                .level_support_height = data.level_support_height,
                .cell = data.cell,
            };
        }
    }
    *tiles_num = output;
    return tiles;
}

/**
 * Setup the base information in a map render data structure and calculate
 * X/Y cell indexes and maximum dimensions.
 *
 * @param surface
 * Surface rendering is being done for.
 * @param[out] data Map rendering data.
 * @param[out] x Will contain X index of the cell to render. Can be NULL.
 * @param[out] y Will contain Y index of the cell to render. Can be NULL.
 * @param[out] w Maximum width. Can be NULL.
 * @param[out] h Maximum height. Can be NULL.
 */
static void map_setup_render_data(SDL_Surface *surface,
                                  map_render_data_t *data,
                                  int *x,
                                  int *y,
                                  int *w,
                                  int *h) {
    HARD_ASSERT(surface != NULL);
    HARD_ASSERT(data != NULL);

    data->x = map_player_view_x();
    data->y = map_player_view_y();
    data->cell = MAP_CELL_GET_MIDDLE(data->x, data->y);
    map_cell_store_t *base_cells = level_cells[MAP2_DEPTH_INDEX(0)];
    if (data->world_surface && base_cells != NULL) {
        map_cell_t *base_cell =
            map_cache_cell(base_cells, data->x + MAP_STARTX, data->y + MAP_STARTY);
        data->player_height_offset = get_top_floor_height(base_cell, MapData.player_sub_layer);
    } else {
        data->player_height_offset = get_top_floor_height(data->cell, MapData.player_sub_layer);
    }

    if (data->world_surface) {
        data->midx = map_width * MAP_FOW_SIZE / 2;
        data->midy = map_height * MAP_FOW_SIZE / 2;

        /* The negotiated wire window already includes MAP_RENDER_OVERSCAN on
         * every edge. Traverse that complete bounded window and let the GPU
         * scissor actual sprite bounds; anchor-only culling drops wide/tall
         * sprites whose owning tile lies just outside the viewport. */
        int first_x = data->midx - map_width / 2;
        int first_y = data->midy - map_height / 2;
        int end_x = first_x + map_width;
        int end_y = first_y + map_height;

        if (x != NULL) {
            *x = MAX(0, first_x);
        }

        if (y != NULL) {
            *y = MAX(0, first_y);
        }

        if (w != NULL) {
            *w = MIN(map_width * MAP_FOW_SIZE, end_x);
        }

        if (h != NULL) {
            *h = MIN(map_height * MAP_FOW_SIZE, end_y);
        }
    } else {
        if (x != NULL) {
            *x = 0;
        }

        if (y != NULL) {
            *y = 0;
        }

        if (w != NULL) {
            *w = map_width * MAP_FOW_SIZE;
        }

        if (h != NULL) {
            *h = map_height * MAP_FOW_SIZE;
        }
    }
}

/** Choose the visible floor, or canonical no-floor sample, representing a cell. */
static uint8_t map_lighting_sub_layer(const map_cell_t *cell) {
    uint8_t selected = MIN(MapData.player_sub_layer, NUM_SUB_LAYERS - 1);
    uint8_t selected_floor_layer = GET_MAP_LAYER(LAYER_FLOOR, selected);
    bool selected_has_floor = map_cell_layer_record_read(cell, selected_floor_layer)->face != 0;
    int selected_height = map_cell_layer_record_read(cell, selected_floor_layer)->height;

    for (uint8_t sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        uint8_t floor_layer = GET_MAP_LAYER(LAYER_FLOOR, sub_layer);
        int height = map_cell_layer_record_read(cell, floor_layer)->height;

        if (map_cell_layer_record_read(cell, floor_layer)->face != 0 &&
            (!selected_has_floor || height >= selected_height)) {
            selected = sub_layer;
            selected_height = height;
            selected_has_floor = true;
        }
    }

    /* Linked roof maps commonly contain only a wall-layer roof object. Their
     * lighting belongs to the canonical object sub-layer, not necessarily the
     * player's base-map sub-layer. Falling back to the latter can select an
     * intentionally empty zero-valued sample and shade the roof fully black. */
    return selected_has_floor ? selected : 0;
}

/** Dirty the lighting projection of one FOW boundary segment and its light halo. */
static void
map_dirty_lighting_fow_segment(size_t level, int depth, int x0, int x1, int y0, int y1) {
    map_cell_store_t *level_cells_current = level_cells[level];
    if (level_cells_current == NULL) {
        return;
    }

    int cache_width = map_width * MAP_FOW_SIZE;
    int cache_height = map_height * MAP_FOW_SIZE;
    x0 = MAX(0, x0 - MAP_LIGHTING_FOW_SEARCH_RADIUS);
    x1 = MIN(cache_width, x1 + MAP_LIGHTING_FOW_SEARCH_RADIUS);
    y0 = MAX(0, y0 - MAP_LIGHTING_FOW_SEARCH_RADIUS);
    y1 = MIN(cache_height, y1 + MAP_LIGHTING_FOW_SEARCH_RADIUS);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    int mid_x = map_width * MAP_FOW_SIZE / 2;
    int mid_y = map_height * MAP_FOW_SIZE / 2;
    int min_x = 0;
    int min_y = 0;
    int max_x = 0;
    int max_y = 0;
    bool found = false;
    for (int x = x0; x < x1; x++) {
        for (int y = y0; y < y1; y++) {
            map_cell_t *cell = map_cache_cell(level_cells_current, x, y);
            uint8_t sub_layer = map_lighting_sub_layer(cell);
            int floor_height = MAX(
                0,
                map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_FLOOR, sub_layer))->height);
            int support_height = depth > 0 ? map_level_support_height(x, y, depth) : 0;
            int screen_x = (x - mid_x) * MAP_TILE_YOFF - (y - mid_y) * MAP_TILE_YOFF;
            int screen_y = (x - mid_x) * MAP_TILE_XOFF + (y - mid_y) * MAP_TILE_XOFF -
                           floor_height - support_height;
            if (!found) {
                min_x = screen_x;
                min_y = screen_y;
                max_x = screen_x;
                max_y = screen_y;
                found = true;
            } else {
                min_x = MIN(min_x, screen_x);
                min_y = MIN(min_y, screen_y);
                max_x = MAX(max_x, screen_x);
                max_y = MAX(max_y, screen_y);
            }
        }
    }

    if (!found) {
        return;
    }
    lighting_dirty_screen_rect(depth,
                               min_x - MAP_LIGHTING_FOW_MARGIN,
                               min_y - MAP_LIGHTING_FOW_MARGIN,
                               max_x + MAP_LIGHTING_FOW_MARGIN + 1,
                               max_y + MAP_LIGHTING_FOW_MARGIN + 1);
}

/** Dirty a short projected strip without widening its diagonal envelope. */
static void map_dirty_lighting_fow_strip(size_t level, int depth, int x0, int x1, int y0, int y1) {
    for (int x = x0; x < x1; x += MAP_LIGHTING_FOW_SEGMENT) {
        for (int y = y0; y < y1; y += MAP_LIGHTING_FOW_SEGMENT) {
            map_dirty_lighting_fow_segment(level,
                                           depth,
                                           x,
                                           MIN(x1, x + MAP_LIGHTING_FOW_SEGMENT),
                                           y,
                                           MIN(y1, y + MAP_LIGHTING_FOW_SEGMENT));
        }
    }
}

/** Dirty every physical level whose light samples lose FOW-known neighbors. */
static void map_dirty_lighting_fow(int dx, int dy) {
    if (dx == 0 && dy == 0) {
        return;
    }

    int view_x = map_width * (MAP_FOW_SIZE / 2);
    int view_y = map_height * (MAP_FOW_SIZE / 2);
    int shifted_view_x = view_x - dx;
    int shifted_view_y = view_y - dy;
    int lighting_width = 0;
    int lighting_height = 0;
    int map_projection_width = (map_width + map_height) * MAP_TILE_YOFF;
    int map_projection_height = (map_width + map_height) * MAP_TILE_XOFF;
    bool dirty_incoming_fow = lighting_viewport_size_get(&lighting_width, &lighting_height) &&
                              lighting_width >= map_projection_width &&
                              lighting_height >= map_projection_height;
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        int depth = (int)level - MAP2_MAX_DEPTH;
        /* FOW transitions alter the base lighting field. Linked physical
         * levels consume that field's support geometry and do not own an
         * independent visible FOW boundary. */
        if (depth != 0) {
            continue;
        }
        if (dirty_incoming_fow) {
            if (dx > 0) {
                int boundary_x = shifted_view_x + map_width;
                map_dirty_lighting_fow_strip(level,
                                             depth,
                                             boundary_x,
                                             boundary_x + dx,
                                             shifted_view_y,
                                             shifted_view_y + map_height);
            } else if (dx < 0) {
                int boundary_x = shifted_view_x;
                map_dirty_lighting_fow_strip(level,
                                             depth,
                                             boundary_x,
                                             boundary_x - dx,
                                             shifted_view_y,
                                             shifted_view_y + map_height);
            }
            if (dy > 0) {
                int boundary_y = shifted_view_y + map_height;
                map_dirty_lighting_fow_strip(level,
                                             depth,
                                             shifted_view_x,
                                             shifted_view_x + map_width,
                                             boundary_y,
                                             boundary_y + dy);
            } else if (dy < 0) {
                int boundary_y = shifted_view_y;
                map_dirty_lighting_fow_strip(level,
                                             depth,
                                             shifted_view_x,
                                             shifted_view_x + map_width,
                                             boundary_y,
                                             boundary_y - dy);
            }
        }

        if (dx > 0) {
            for (int y = shifted_view_y; y < shifted_view_y + map_height;
                 y += MAP_LIGHTING_FOW_SEGMENT) {
                map_dirty_lighting_fow_segment(
                    level,
                    depth,
                    shifted_view_x,
                    view_x,
                    y,
                    MIN(shifted_view_y + map_height, y + MAP_LIGHTING_FOW_SEGMENT));
            }
        } else if (dx < 0) {
            for (int y = shifted_view_y; y < shifted_view_y + map_height;
                 y += MAP_LIGHTING_FOW_SEGMENT) {
                map_dirty_lighting_fow_segment(
                    level,
                    depth,
                    view_x + map_width,
                    shifted_view_x + map_width,
                    y,
                    MIN(shifted_view_y + map_height, y + MAP_LIGHTING_FOW_SEGMENT));
            }
        }

        if (dy > 0) {
            for (int x = shifted_view_x; x < shifted_view_x + map_width;
                 x += MAP_LIGHTING_FOW_SEGMENT) {
                map_dirty_lighting_fow_segment(
                    level,
                    depth,
                    x,
                    MIN(shifted_view_x + map_width, x + MAP_LIGHTING_FOW_SEGMENT),
                    shifted_view_y,
                    view_y);
            }
        } else if (dy < 0) {
            for (int x = shifted_view_x; x < shifted_view_x + map_width;
                 x += MAP_LIGHTING_FOW_SEGMENT) {
                map_dirty_lighting_fow_segment(
                    level,
                    depth,
                    x,
                    MIN(shifted_view_x + map_width, x + MAP_LIGHTING_FOW_SEGMENT),
                    view_y + map_height,
                    shifted_view_y + map_height);
            }
        }
    }
}

/** Interpolate signed Q4.11 endpoints, rounding half away from zero. */
static uint16_t map_lighting_interpolate_signed(uint16_t current,
                                                uint16_t next,
                                                uint64_t progress,
                                                uint64_t duration) {
    if (progress == 0 || current == next) {
        return current;
    }
    if (progress >= duration) {
        return next;
    }
    int64_t delta = (int64_t)(int16_t)next - (int16_t)current;
    int64_t scaled = delta * (int64_t)progress;
    int64_t step = (scaled + (scaled < 0 ? -(int64_t)duration / 2 : (int64_t)duration / 2)) /
                   (int64_t)duration;
    return (uint16_t)(int16_t)((int16_t)current + step);
}

/** Resolve one cell's temporal aggregate endpoint before spatial filtering. */
static bool map_lighting_temporal_sample(const map_cell_t *cell,
                                         uint8_t sub_layer,
                                         uint16_t *scalar,
                                         uint16_t rgb[3],
                                         bool count_benchmark) {
    if (!map_cell_light_keyframe_record_read(cell)->valid ||
        !map_cell_light_record_read(cell, sub_layer)->known ||
        !map_cell_light_record_read(cell, sub_layer)->next_known) {
        return false;
    }

    uint64_t now;
    if (!telemetry_game_time_seconds(&now)) {
        return false;
    }
    uint64_t duration = map_cell_light_keyframe_record_read(cell)->end_seconds -
                        map_cell_light_keyframe_record_read(cell)->start_seconds;
    uint64_t progress = now <= map_cell_light_keyframe_record_read(cell)->start_seconds
                            ? 0
                            : now - map_cell_light_keyframe_record_read(cell)->start_seconds;
    uint16_t (*interpolate)(uint16_t, uint16_t, uint64_t, uint64_t) =
        map_lighting_interpolate_signed;
    *scalar = interpolate(map_cell_light_record_read(cell, sub_layer)->radiance,
                          map_cell_light_record_read(cell, sub_layer)->next_radiance,
                          progress,
                          duration);
    for (size_t channel = 0; channel < 3; channel++) {
        rgb[channel] = interpolate(
            map_cell_light_record_read(cell, sub_layer)->rgb_radiance[channel],
            map_cell_light_record_read(cell, sub_layer)->next_rgb_radiance[channel],
            progress,
            duration);
    }
    if (count_benchmark) {
        map_benchmark_statistics.temporal_light_samples++;
    }
    return true;
}


/* Emitter-field rebuilds a presented frame may run. A server can legitimately
 * change an emitter, or move the cache window, on every depth in every update,
 * so without a bound one update could cost 13 full field evaluations on the
 * render path. Beyond the budget a depth presents its previous field (moved
 * with the cache window when it scrolled) or, with no usable field, no
 * emitter light, and following frames rebuild it. */
#define MAP_EMITTER_REBUILDS_PER_FRAME 2
static bool map_emitter_budget_enabled = true;
static bool map_emitter_frame_active;
static unsigned map_emitter_frame_rebuilds;
static bool map_emitter_rebuild_deferred;

void map_set_emitter_rebuild_budget(bool enabled) {
    map_emitter_budget_enabled = enabled;
}

/** Start counting rebuilds for one presented primary frame. */
static void map_emitter_frame_begin(void) {
    map_emitter_frame_active = map_emitter_budget_enabled;
    map_emitter_frame_rebuilds = 0;
}

/** Join an auxiliary view (the dynamic minimap) to the presented frame's
 * budget without restarting its count. */
static void map_emitter_auxiliary_begin(void) {
    map_emitter_frame_active = map_emitter_budget_enabled;
}

/** After a frame's redraw is consumed: schedule the deferred rebuilds. */
static void map_emitter_frame_end(void) {
    map_emitter_frame_active = false;
    if (map_emitter_rebuild_deferred) {
        map_emitter_rebuild_deferred = false;
        map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
    }
}

/** Whether an out-of-date field may be rebuilt now; counts every rebuild. */
static bool map_emitter_rebuild_allowed(void) {
    if (!map_emitter_frame_active) {
        return true;
    }
    if (map_emitter_frame_rebuilds >= MAP_EMITTER_REBUILDS_PER_FRAME) {
        map_emitter_rebuild_deferred = true;
        return false;
    }
    map_emitter_frame_rebuilds++;
    return true;
}

/**
 * Present a field built before the cache window scrolled: a physical cell's
 * light moves with it by the exact accumulated scroll, cells newly exposed at
 * the edge start unlit, and the field stays out of date until a frame within
 * the budget rebuilds it.
 * @return False, leaving the field unusable, when the scroll moved every cell
 * out of it.
 */
static bool map_client_lighting_translate(map_client_lighting_field_t *field) {
    int64_t scroll_dx = map_cache_scroll_x - field->scroll_x;
    int64_t scroll_dy = map_cache_scroll_y - field->scroll_y;
    if (scroll_dx <= -field->width || scroll_dx >= field->width ||
        scroll_dy <= -field->height || scroll_dy >= field->height) {
        field->valid = false;
        return false;
    }
    int dx = (int)scroll_dx, dy = (int)scroll_dy;
    size_t count = (size_t)field->width * field->height;
    client_lighting_cell_t *moved = xcalloc(count, sizeof(*moved));
    for (int y = 0; y < field->height; y++) {
        int source_y = y + dy;
        if (source_y < 0 || source_y >= field->height) {
            continue;
        }
        for (int x = 0; x < field->width; x++) {
            int source_x = x + dx;
            if (source_x >= 0 && source_x < field->width) {
                moved[(size_t)y * field->width + x] =
                    field->cells[(size_t)source_y * field->width + source_x];
            }
        }
    }
    free(field->cells);
    field->cells = moved;
    field->cache_origin_x = map_cache_origin_x;
    field->cache_origin_y = map_cache_origin_y;
    field->scroll_x = map_cache_scroll_x;
    field->scroll_y = map_cache_scroll_y;
    /* No revision is ever this value, so the field stays out of date. */
    field->revision = UINT64_MAX;
    return true;
}

/** Rebuild the current level's emitter field from sent emitters and occluders. */
/** Levels whose emitters and occluders a level's emitter field reads: those
 * within the vertical reach of the largest profile. */
static void map_client_lighting_levels(size_t level, size_t *lowest, size_t *highest) {
    *lowest = level >= LIGHT_PROFILE_RADIUS_MAX ? level - LIGHT_PROFILE_RADIUS_MAX : 0;
    *highest = MIN(level + LIGHT_PROFILE_RADIUS_MAX, MAP2_LEVELS - 1);
}

/** Revision of a level's emitter field inputs: the newest emitter revision of
 * the levels it reads. Revisions come from one clock and never repeat, so any
 * change to one of them changes this. */
static uint64_t map_client_lighting_revision(size_t level) {
    size_t lowest, highest;
    map_client_lighting_levels(level, &lowest, &highest);
    uint64_t revision = 0;
    for (size_t i = lowest; i <= highest; i++) {
        revision = MAX(revision, level_emitter_revision[i]);
    }
    return revision;
}

static void map_client_lighting_rebuild(map_client_lighting_field_t *field) {
    int margin = LIGHT_PROFILE_RADIUS_MAX;
    int width = map_width + margin * 2, height = map_height + margin * 2;
    size_t count = (size_t)width * height;
    if (field->cells == NULL || field->width * field->height != width * height) {
        free(field->cells);
        field->cells = xcalloc(count, sizeof(*field->cells));
    }
    field->width = width;
    field->height = height;
    field->origin_x = MAP_STARTX - margin;
    field->origin_y = MAP_STARTY - margin;
    field->cache_origin_x = map_cache_origin_x;
    field->cache_origin_y = map_cache_origin_y;
    field->scroll_x = map_cache_scroll_x;
    field->scroll_y = map_cache_scroll_y;
    field->revision = map_client_lighting_revision(current_level_index);
    field->store = cells;
    field->valid = true;

    /* Local light crosses levels as the server's transport does: the field of
     * this level sums every level within reach through their occluders. */
    size_t lowest, highest;
    map_client_lighting_levels(current_level_index, &lowest, &highest);
    int levels = (int)(highest - lowest + 1);
    int cache_width = map_width * MAP_FOW_SIZE, cache_height = map_height * MAP_FOW_SIZE;
    uint64_t *occluders = xcalloc(count * (size_t)levels, sizeof(*occluders));
    client_lighting_emitter_t *emitters = NULL;
    size_t emitter_count = 0, emitter_capacity = 0;
    for (int z = 0; z < levels; z++) {
        map_cell_store_t *store = level_cells[lowest + (size_t)z];
        if (store == NULL) {
            continue;
        }
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                int cache_x = field->origin_x + x, cache_y = field->origin_y + y;
                if (cache_x < 0 || cache_y < 0 || cache_x >= cache_width ||
                    cache_y >= cache_height) {
                    continue;
                }
                const map_cell_header_t *header =
                    &store->headers[map_cache_physical_index(cache_x, cache_y)];
                occluders[((size_t)z * height + y) * width + x] =
                    map_cell_effective_occluder(header);
                /* Remembered cells keep their occluders, but their remembered
                 * objects' emitters may have changed since: compose none.
                 * Only the live wire window is current; cells beside it, such
                 * as those a resize leaves behind, are never live. */
                const map_cell_t *cell = map_cache_cell(store, cache_x, cache_y);
                bool live = cache_x >= MAP_STARTX && cache_x < MAP_STARTX + map_width &&
                            cache_y >= MAP_STARTY && cache_y < MAP_STARTY + map_height;
                if (!live || cell->fow || cell->emitters == NULL) {
                    continue;
                }
                /* Past the evaluator's work cap the stack composes no emitter
                 * field anyway, so gathering stops one emitter beyond it. */
                for (size_t i = 0;
                     i < cell->emitters->count && emitter_count <= CLIENT_LIGHTING_EMITTERS_MAX;
                     i++) {
                    const map_cell_emitter_t *record = &cell->emitters->entries[i];
                    if (emitter_count == emitter_capacity) {
                        emitter_capacity = emitter_capacity == 0 ? 64 : emitter_capacity * 2;
                        emitters = xreallocarray(emitters, emitter_capacity, sizeof(*emitters));
                    }
                    emitters[emitter_count++] = (client_lighting_emitter_t){
                        .x = x,
                        .y = y,
                        .z = z,
                        .radius = record->radius,
                        .flags = record->flags,
                        .color = (uint32_t)record->rgb[0] << 16 |
                                 (uint32_t)record->rgb[1] << 8 | record->rgb[2]};
                }
            }
        }
    }
    client_lighting_evaluate_stack(levels, (int)(current_level_index - lowest), width, height,
                                   occluders, emitters, emitter_count, field->cells);
    field->has_flicker = false;
    for (size_t index = 0; index < (size_t)width * height && !field->has_flicker; index++) {
        /* Grouping can cap the scalar while hue still flickers. */
        const client_lighting_cell_t *cell = &field->cells[index];
        field->has_flicker = cell->flicker_scalar != 0 || cell->flicker_rgb[0] != 0 ||
                             cell->flicker_rgb[1] != 0 || cell->flicker_rgb[2] != 0;
    }
    free(emitters);
    free(occluders);
}

/** Whether a shown level flickers, so the next frame must be drawn too. */
static bool map_flicker_carry;

static bool map_flicker_level(size_t level) {
    return map_client_lighting_fields[level].valid && map_client_lighting_fields[level].has_flicker &&
           (map_level_mask & (UINT16_C(1) << level));
}

/** Relight while a live-to-remembered fade is in progress, then once more at
 * its end so the final dimmed look is presented. */
static void map_remembered_fade_update(void) {
    if (!map_remembered_fade_active || LastTick == map_remembered_fade_presented) {
        return;
    }
    map_remembered_fade_presented = LastTick;
    if (LastTick - map_remembered_fade_started >= MAP_VISIBILITY_FADE_DURATION_MS) {
        map_remembered_fade_active = false;
    }
    /* A retained smooth frame rebuilds its light grid, so the fade stays on
     * the animation path; discrete darkness lives in the compiled commands. */
    map_redraw_request(map_lighting_is_smooth() ? MAP_REDRAW_REASON_ANIMATION
                                                : MAP_REDRAW_REASON_LIGHTING);
    /* A dynamic minimap retains its own target: fade it with the map. A
     * region map shows no remembered light. */
    minimap_dynamic_redraw_request();
}

/** Relight levels whose emitter field flickers; flicker needs no server traffic. */
static void map_flicker_lighting_update(void) {
    map_remembered_fade_update();
    bool flickering = false;
    for (size_t level = 0; level < MAP2_LEVELS && !flickering; level++) {
        flickering = map_flicker_level(level);
    }
    map_flicker_carry = flickering;
    /* Driven by presentation frames as well as the animation tick, so the
     * interpolated gain is shown between its 125 ms keys. */
    static uint32_t last_tick;
    if (!flickering || LastTick - last_tick < 16) {
        return;
    }
    last_tick = LastTick;
    for (size_t level = 0; level < MAP2_LEVELS; level++) {
        if (map_flicker_level(level)) {
            level_lighting_revision[level]++;
        }
    }
    map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
    /* A dynamic minimap retains its own target: advance its flicker too, at
     * its own throttle. */
    minimap_redraw_request();
}

/**
 * A redraw requested while drawing is consumed with that frame, so a static
 * scene would only advance flicker on the 125 ms animation tick: after a
 * presented frame, request the next one while a shown level flickers or a
 * remembered-light fade is in progress.
 */
static void map_flicker_carry_forward(void) {
    if (map_flicker_carry) {
        map_redraw_request(MAP_REDRAW_REASON_LIGHTING);
    } else if (map_remembered_fade_active) {
        /* Carried from the fade's first frame on. The next frame's fade update
         * runs before it decides whether to reuse retained lighting, so it
         * relights once the tick has moved and never on an unmoved clock. */
        map_redraw_request(MAP_REDRAW_REASON_ANIMATION);
    }
}

/**
 * Negative clamp, then common-vector overflow scaling that keeps hue, with the
 * server's rule: scale by 65536 / peak, rounding half up, then clamp.
 */
static void map_lighting_scale_overflow(int64_t channels[3]) {
    int64_t peak = 0;
    for (size_t channel = 0; channel < 3; channel++) {
        channels[channel] = MAX(0, channels[channel]);
        peak = MAX(peak, channels[channel]);
    }
    if (peak > (int64_t)UINT16_MAX) {
        for (size_t channel = 0; channel < 3; channel++) {
            channels[channel] =
                MIN((int64_t)UINT16_MAX, (channels[channel] * 65536 + peak / 2) / peak);
        }
    }
}

/** Signed raw light to Q5.11 radiance, unsaturated, rounding as the server. */
static int64_t map_lighting_raw_to_radiance_signed(int64_t raw) {
    /* The base encoding's rounding without its saturation: only the base is
     * bounded (to raw +-20479), so base + local stays exact whenever the
     * environment lies in that range, residuals included. */
    int64_t magnitude = raw < 0 ? -raw : raw;
    int64_t radiance = (magnitude * 8 + 2) / 5;
    return raw < 0 ? -radiance : radiance;
}

/**
 * Compose client local light onto a received signed base sample and return
 * the unsigned presentation radiance.
 */
static void
map_client_lighting_apply(int x, int y, uint8_t sub_layer, uint16_t *scalar, uint16_t rgb[3]) {
    const map_cell_header_t *header = &cells->headers[map_cache_physical_index(x, y)];
    int8_t level = 0;
    bool vision_floor = false;
    /* Visible and remembered cells alike compose their coarse level; a cell
     * without one composes only the emitter field. */
    if (!(header->client_light_known & 1U) ||
        sub_layer >= NUM_SUB_LAYERS ||
        !map_protocol_local_light_decode(header->local_light[sub_layer], &level, &vision_floor)) {
        level = 0;
        vision_floor = false;
    }
    /* The viewer's tli override is a neutral raw term, refreshed by the
     * server on remembered tiles too, never part of the base. */
    int64_t tli = (header->client_light_known & 1U) && sub_layer < NUM_SUB_LAYERS &&
                          (header->local_light[sub_layer] & MAP2_LOCAL_LIGHT_TLI) != 0
                      ? MAP2_LOCAL_LIGHT_TLI_RAW
                      : 0;

    map_client_lighting_field_t *field = &map_client_lighting_fields[current_level_index];
    bool usable = field->valid && field->cells != NULL && field->store == cells &&
                  field->width == map_width + LIGHT_PROFILE_RADIUS_MAX * 2 &&
                  field->height == map_height + LIGHT_PROFILE_RADIUS_MAX * 2;
    bool moved = usable && (field->cache_origin_x != map_cache_origin_x ||
                            field->cache_origin_y != map_cache_origin_y ||
                            field->scroll_x != map_cache_scroll_x ||
                            field->scroll_y != map_cache_scroll_y);
    if (!usable || moved ||
        field->revision != map_client_lighting_revision(current_level_index)) {
        if (map_emitter_rebuild_allowed()) {
            map_client_lighting_rebuild(field);
            usable = true;
        } else if (moved) {
            usable = map_client_lighting_translate(field);
        }
    }
    const client_lighting_cell_t *local = NULL;
    int fx = x - field->origin_x, fy = y - field->origin_y;
    if (usable && fx >= 0 && fy >= 0 && fx < field->width && fy < field->height) {
        local = &field->cells[(size_t)fy * field->width + fx];
    }

    int32_t emitter = local != NULL ? local->scalar : 0;
    int32_t composed = client_lighting_compose(emitter, level);
    /* Flicker modulates the composed value only where the emitter field
     * supplied it (L = E), as L + E' - E, so the coarse floor of a block the
     * emitter lights cannot suppress it; a dominating coarse floor carries
     * other steady light and is left alone. Channel-only flicker counts. */
    int64_t flicker_scalar = 0, flicker_rgb[3] = {0, 0, 0};
    /* An emitter field equal to a nonzero coarse floor may coincide with
     * hidden steady light, so equality counts as coarse-dominated. */
    if (local != NULL && composed == emitter &&
        (level == 0 || emitter != level * MAP2_LOCAL_LIGHT_LEVEL_RAW) &&
        (local->flicker_scalar != 0 || local->flicker_rgb[0] != 0 ||
         local->flicker_rgb[1] != 0 || local->flicker_rgb[2] != 0)) {
        int64_t gain = (int64_t)client_lighting_flicker_gain(LastTick) - 256;
        flicker_scalar = local->flicker_scalar * gain / 256;
        for (size_t channel = 0; channel < 3; channel++) {
            flicker_rgb[channel] = local->flicker_rgb[channel] * gain / 256;
        }
    }
    /* Celestial light is the client's own: the base carries none, so the
     * solved field joins the raw terms on visible and remembered cells. */
    int64_t celestial[4] = {0, 0, 0, 0};
    (void)map_cell_celestial(header, celestial);
    /* Base words are signed Q4.11. Everything stays signed and unsaturated
     * until the vision floor, then clamps, scales and saturates once. */
    int64_t scalar_value =
        (int16_t)*scalar +
        map_lighting_raw_to_radiance_signed(composed + flicker_scalar + tli + celestial[0]);
    int64_t channels[3];
    for (size_t channel = 0; channel < 3; channel++) {
        /* The emitter field's per-channel hue delta rides on the composed
         * scalar; coarse light beyond it is neutral, celestial light its own
         * color. */
        int64_t channel_raw =
            (int64_t)composed + flicker_rgb[channel] + tli + celestial[1 + channel];
        if (local != NULL) {
            channel_raw += local->rgb[channel] - local->scalar;
        }
        channels[channel] = (int16_t)rgb[channel] + map_lighting_raw_to_radiance_signed(channel_raw);
    }

    if (vision_floor) {
        int64_t floor_value = light_profile_raw_to_radiance(MAP2_LOCAL_LIGHT_VISION_FLOOR_RAW);
        if (scalar_value < floor_value) {
            for (size_t channel = 0; channel < 3; channel++) {
                channels[channel] += floor_value - scalar_value;
            }
            scalar_value = floor_value;
        }
    }

    /* Remembered tiles get the remembered-world lift on the signed values,
     * before the negative clamp, as C_display = max(0, C + lift) requires;
     * the later presentation floor is then already met. */
    if (header->fow != 0 && scalar_value < (int64_t)MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE) {
        int64_t lift = (int64_t)MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE - scalar_value;
        for (size_t channel = 0; channel < 3; channel++) {
            channels[channel] += lift;
        }
        scalar_value = MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE;
    }

    map_lighting_scale_overflow(channels);
    scalar_value = MAX(0, MIN((int64_t)UINT16_MAX, scalar_value));

    *scalar = (uint16_t)scalar_value;
    for (size_t channel = 0; channel < 3; channel++) {
        rgb[channel] = (uint16_t)channels[channel];
    }
}

/**
 * Resolve a light sample without treating an unseen map-cache cell as dark.
 *
 * Newly exposed cells arrive incrementally after a map scroll. Until their
 * authoritative light values arrive, use the average of the closest known
 * ring. This extends the known field naturally at map and FOW boundaries and
 * prevents temporary dark bands from influencing nearby structures.
 */
static bool map_lighting_radiance_ex(int x,
                                     int y,
                                     const map_cell_t *cell,
                                     uint8_t sub_layer,
                                     uint16_t *scalar,
                                     uint16_t rgb[3],
                                     bool count_benchmark,
                                     bool *interpolated,
                                     bool *borrowed) {
    int cache_width = map_width * MAP_FOW_SIZE;
    int cache_height = map_height * MAP_FOW_SIZE;

    if (interpolated != NULL) {
        *interpolated = false;
    }
    if (borrowed != NULL) {
        *borrowed = false;
    }

    if (map_cell_light_record_read(cell, sub_layer)->known) {
        if (!map_lighting_temporal_sample(cell, sub_layer, scalar, rgb, count_benchmark)) {
            *scalar = map_cell_light_record_read(cell, sub_layer)->radiance;
            memcpy(rgb,
                   map_cell_light_record_read(cell, sub_layer)->rgb_radiance,
                   sizeof(map_cell_light_record_read(cell, 0)->rgb_radiance));
        } else if (interpolated != NULL) {
            *interpolated = true;
        }
        map_client_lighting_apply(x, y, sub_layer, scalar, rgb);
        return true;
    }

    /* The rasterizer includes a two-cell border around the drawable map.
     * Searching one cell beyond that is enough to extend authoritative
     * samples across the boundary without turning cache-key generation into
     * an unbounded nearest-neighbour scan while map data is still arriving. */
    const int search_radius = 3;
    for (int radius = 1; radius <= search_radius; radius++) {
        uint32_t total[4] = {0};
        unsigned int samples = 0;
        unsigned int temporal_samples = 0;

        for (int offset_x = -radius; offset_x <= radius; offset_x++) {
            for (int offset_y = -radius; offset_y <= radius; offset_y++) {
                if (abs(offset_x) != radius && abs(offset_y) != radius) {
                    continue;
                }

                int sample_x = x + offset_x;
                int sample_y = y + offset_y;
                if (sample_x < 0 || sample_x >= cache_width || sample_y < 0 ||
                    sample_y >= cache_height) {
                    continue;
                }

                map_cell_t *sample_cell = MAP_CELL_GET(sample_x, sample_y);
                uint8_t sample_sub_layer = map_lighting_sub_layer(sample_cell);
                if (!map_cell_light_record_read(sample_cell, sample_sub_layer)->known) {
                    continue;
                }

                uint16_t sample_scalar;
                uint16_t sample_rgb[3];
                if (!map_lighting_temporal_sample(sample_cell,
                                                  sample_sub_layer,
                                                  &sample_scalar,
                                                  sample_rgb,
                                                  count_benchmark)) {
                    sample_scalar =
                        map_cell_light_record_read(sample_cell, sample_sub_layer)->radiance;
                    memcpy(sample_rgb,
                           map_cell_light_record_read(sample_cell, sample_sub_layer)->rgb_radiance,
                           sizeof(sample_rgb));
                } else {
                    temporal_samples++;
                    if (interpolated != NULL) {
                        *interpolated = true;
                    }
                }
                /* Borrow the neighbor's composed light, as it is drawn. */
                map_client_lighting_apply(sample_x, sample_y, sample_sub_layer, &sample_scalar,
                                          sample_rgb);
                total[0] += sample_scalar;
                for (size_t channel = 0; channel < 3; channel++) {
                    total[channel + 1] += sample_rgb[channel];
                }
                samples++;
            }
        }

        if (samples != 0) {
            if (count_benchmark) {
                map_benchmark_statistics.borrowed_light_samples++;
                map_benchmark_statistics.borrowed_temporal_light_samples += temporal_samples != 0;
            }
            *scalar = (uint16_t)((total[0] + samples / 2) / samples);
            for (size_t channel = 0; channel < 3; channel++) {
                rgb[channel] = (uint16_t)((total[channel + 1] + samples / 2) / samples);
            }
            if (borrowed != NULL) {
                *borrowed = true;
            }
            return true;
        }
    }

    *scalar = 0;
    memset(rgb, 0, sizeof(uint16_t) * 3);
    return false;
}

static void map_lighting_radiance(int x,
                                  int y,
                                  const map_cell_t *cell,
                                  uint8_t sub_layer,
                                  uint16_t *scalar,
                                  uint16_t rgb[3]) {
    (void)map_lighting_radiance_ex(x, y, cell, sub_layer, scalar, rgb, true, NULL, NULL);
}

static bool map_cell_has_remembered_geometry(const map_cell_t *cell) {
    if (cell == NULL) {
        return false;
    }

    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        for (int object_layer = LAYER_FLOOR; object_layer <= LAYER_WALL; object_layer++) {
            if (!map_layer_is_remembered((uint8_t)object_layer)) {
                continue;
            }
            const map_cell_layer_record_t *record =
                map_cell_layer_record((map_cell_t *)cell,
                                      GET_MAP_LAYER(object_layer, sub_layer),
                                      false);
            if (record != NULL && record->face != 0) {
                return true;
            }
        }
    }
    return false;
}

static void map_lighting_diagnostic_present(map_lighting_diagnostic_t *diagnostic) {
    if (!diagnostic->working_available) {
        return;
    }

    diagnostic->presentation_available = true;
    if (!diagnostic->smooth_lighting) {
        diagnostic->presentation_brightness =
            lighting_radiance_to_level(diagnostic->working_scalar);
        for (size_t channel = 0; channel < 3; channel++) {
            diagnostic->presentation_rgb[channel] = diagnostic->presentation_brightness;
        }
        return;
    }

    uint16_t linear[3];
    lighting_tone_map_linear(diagnostic->working_scalar, diagnostic->working_rgb, linear);
    for (size_t channel = 0; channel < 3; channel++) {
        diagnostic->presentation_rgb[channel] = lighting_linear_to_srgb8(linear[channel]);
    }

    uint16_t neutral[3] = {diagnostic->working_scalar,
                           diagnostic->working_scalar,
                           diagnostic->working_scalar};
    lighting_tone_map_linear(diagnostic->working_scalar, neutral, linear);
    diagnostic->presentation_brightness = lighting_linear_to_srgb8(linear[0]);
}

/** Remove all numeric light data before a fogged diagnostic leaves this layer. */
static void map_lighting_diagnostic_redact(map_lighting_diagnostic_t *diagnostic) {
    if (!diagnostic->fogged) {
        return;
    }

    diagnostic->received = false;
    diagnostic->received_scalar = 0;
    memset(diagnostic->received_rgb, 0, sizeof(diagnostic->received_rgb));
    diagnostic->received_rgb_explicit = false;
    diagnostic->keyframe_valid = false;
    diagnostic->next_known = false;
    diagnostic->keyframe_generation = 0;
    diagnostic->keyframe_start_seconds = 0;
    diagnostic->keyframe_end_seconds = 0;
    diagnostic->next_scalar = 0;
    memset(diagnostic->next_rgb, 0, sizeof(diagnostic->next_rgb));
    diagnostic->next_rgb_explicit = false;
    diagnostic->working_available = false;
    diagnostic->interpolated = false;
    diagnostic->borrowed = false;
    diagnostic->working_scalar = 0;
    memset(diagnostic->working_rgb, 0, sizeof(diagnostic->working_rgb));
    diagnostic->presentation_available = false;
    diagnostic->presentation_brightness = 0;
    memset(diagnostic->presentation_rgb, 0, sizeof(diagnostic->presentation_rgb));

    diagnostic->reasons = 0;
    if (diagnostic->stale) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_STALE;
    }
    if (diagnostic->missing) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_UNAVAILABLE;
    }
}

bool map_lighting_diagnostic_get(int depth,
                                 int x,
                                 int y,
                                 int sub_layer,
                                 bool smooth_lighting,
                                 map_lighting_diagnostic_t *diagnostic) {
    if (diagnostic == NULL) {
        return false;
    }
    memset(diagnostic, 0, sizeof(*diagnostic));
    diagnostic->x = x;
    diagnostic->y = y;
    diagnostic->depth = depth;
    diagnostic->sub_layer = (uint8_t)MAX(0, sub_layer);
    diagnostic->smooth_lighting = smooth_lighting;

    if (map_state_transaction.active || map_light_keyframe_transaction.active || map_width <= 0 ||
        map_height <= 0 || depth < -MAP2_MAX_DEPTH || depth > MAP2_MAX_DEPTH || x < 0 ||
        x >= map_width || y < 0 || y >= map_height || sub_layer < 0 ||
        sub_layer >= NUM_SUB_LAYERS) {
        return false;
    }

    size_t level_index = (size_t)MAP2_DEPTH_INDEX(depth);
    if (!(map_level_mask & (UINT16_C(1) << level_index)) || level_cells[level_index] == NULL) {
        return false;
    }

    map_cell_store_t *saved_cells = cells;
    size_t saved_level_index = current_level_index;
    map_cell_store_t *level = level_cells[level_index];
    cells = level;
    current_level_index = level_index;

    int cache_x = x + MAP_STARTX;
    int cache_y = y + MAP_STARTY;
    size_t physical_index = map_cache_physical_index(cache_x, cache_y);
    const map_cell_header_t *header = &level->headers[physical_index];
    const map_cell_t *cell = level->slots[physical_index];
    if (cell == NULL) {
        cell = map_cache_cell(level, cache_x, cache_y);
    }

    diagnostic->visible = header->fow == 0;
    diagnostic->remembered = !diagnostic->visible && map_cell_has_remembered_geometry(cell);
    diagnostic->fogged = !diagnostic->visible;
    diagnostic->cleared = header->light_state == MAP_LIGHT_CACHE_CLEARED;

    const map_cell_light_record_t *light = map_cell_light_record_read(cell, sub_layer);
    diagnostic->received = light->known != 0;
    /* Base endpoints are signed words; report them as composition reads them. */
    diagnostic->received_scalar = (int16_t)light->radiance;
    for (size_t channel = 0; channel < 3; channel++) {
        diagnostic->received_rgb[channel] = (int16_t)light->rgb_radiance[channel];
    }
    diagnostic->received_rgb_explicit = light->rgb_explicit != 0;

    const map_cell_light_keyframe_record_t *keyframe = map_cell_light_keyframe_record_read(cell);
    diagnostic->keyframe_valid = keyframe->valid != 0;
    diagnostic->keyframe_generation = keyframe->generation;
    diagnostic->keyframe_start_seconds = keyframe->start_seconds;
    diagnostic->keyframe_end_seconds = keyframe->end_seconds;
    diagnostic->next_known = light->next_known != 0;
    diagnostic->next_scalar = (int16_t)light->next_radiance;
    for (size_t channel = 0; channel < 3; channel++) {
        diagnostic->next_rgb[channel] = (int16_t)light->next_rgb_radiance[channel];
    }
    diagnostic->next_rgb_explicit = light->next_rgb_explicit != 0;
    diagnostic->missing = !diagnostic->received && !diagnostic->received_rgb_explicit &&
                          !diagnostic->keyframe_valid && light->radiance == 0;
    diagnostic->stale = !diagnostic->received && light->radiance != 0;

    bool clamped = false;
    diagnostic->working_available = map_lighting_radiance_ex(cache_x,
                                                             cache_y,
                                                             cell,
                                                             (uint8_t)sub_layer,
                                                             &diagnostic->working_scalar,
                                                             diagnostic->working_rgb,
                                                             false,
                                                             &diagnostic->interpolated,
                                                             &diagnostic->borrowed);

    /* Match map_lighting_vertex(): the local player field is presentation-only,
     * primary-level, and never applied to a fogged tile. */
    if (diagnostic->working_available && diagnostic->depth == 0 && diagnostic->visible) {
        int player_x = map_player_view_x();
        int player_y = map_player_view_y();
        uint16_t weight = map_visibility_field_weight(x - player_x, y - player_y);
        uint16_t player_addition = map_visibility_add_player_radiance(0, weight);
        if ((uint32_t)diagnostic->working_scalar + player_addition > UINT16_MAX) {
            clamped = true;
        }
        diagnostic->working_scalar =
            map_visibility_add_player_radiance(diagnostic->working_scalar, weight);
        for (size_t channel = 0; channel < 3; channel++) {
            if ((uint32_t)diagnostic->working_rgb[channel] + player_addition > UINT16_MAX) {
                clamped = true;
            }
            diagnostic->working_rgb[channel] =
                map_visibility_add_player_radiance(diagnostic->working_rgb[channel], weight);
        }
    }

    /* As map_lighting_vertex(): remembered geometry shows dimmed light. */
    if (diagnostic->working_available && diagnostic->remembered) {
        map_visibility_apply_remembered(&diagnostic->working_scalar,
                                        diagnostic->working_rgb,
                                        map_cell_remembered_progress(cell));
    }

    if (diagnostic->working_available && smooth_lighting) {
        map_visibility_apply_window_fade(x,
                                         y,
                                         map_width,
                                         map_height,
                                         &diagnostic->working_scalar,
                                         diagnostic->working_rgb);
    }

    if (!diagnostic->working_available) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_UNAVAILABLE;
    } else if (diagnostic->working_scalar == 0) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_ZERO;
    }
    if (diagnostic->stale) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_STALE;
    }
    if (clamped) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_CLAMPED;
    }
    if (diagnostic->keyframe_valid && diagnostic->next_known) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_REPLACED;
    }
    if (diagnostic->borrowed) {
        diagnostic->reasons |= MAP_LIGHTING_DIAGNOSTIC_REASON_BORROWED;
    }
    map_lighting_diagnostic_present(diagnostic);
    map_lighting_diagnostic_redact(diagnostic);

    cells = saved_cells;
    current_level_index = saved_level_index;
    return true;
}

static const char *map_lighting_diagnostic_reason_name(uint32_t reason) {
    switch (reason) {
        case MAP_LIGHTING_DIAGNOSTIC_REASON_ZERO:
            return "zero";
        case MAP_LIGHTING_DIAGNOSTIC_REASON_UNAVAILABLE:
            return "unavailable";
        case MAP_LIGHTING_DIAGNOSTIC_REASON_STALE:
            return "stale";
        case MAP_LIGHTING_DIAGNOSTIC_REASON_CLAMPED:
            return "clamped";
        case MAP_LIGHTING_DIAGNOSTIC_REASON_REPLACED:
            return "replaced";
        case MAP_LIGHTING_DIAGNOSTIC_REASON_BORROWED:
            return "borrowed";
        default:
            return "unknown";
    }
}

static void map_lighting_diagnostic_reason_text(uint32_t reasons, char *text, size_t text_size) {
    static const uint32_t reason_flags[] = {
        MAP_LIGHTING_DIAGNOSTIC_REASON_ZERO,
        MAP_LIGHTING_DIAGNOSTIC_REASON_UNAVAILABLE,
        MAP_LIGHTING_DIAGNOSTIC_REASON_STALE,
        MAP_LIGHTING_DIAGNOSTIC_REASON_CLAMPED,
        MAP_LIGHTING_DIAGNOSTIC_REASON_REPLACED,
        MAP_LIGHTING_DIAGNOSTIC_REASON_BORROWED,
    };
    if (text == NULL || text_size == 0) {
        return;
    }
    size_t used = 0;
    text[0] = '\0';
    for (size_t index = 0; index < arraysize(reason_flags); index++) {
        if (!(reasons & reason_flags[index]) || used >= text_size) {
            continue;
        }
        int written = snprintf(text + used,
                               text_size - used,
                               "%s%s",
                               used == 0 ? "" : ",",
                               map_lighting_diagnostic_reason_name(reason_flags[index]));
        if (written < 0) {
            text[0] = '\0';
            return;
        }
        used += (size_t)MIN(written, (int)(text_size - used - 1));
    }
    if (used == 0 && text_size > 1) {
        snprintf(text, text_size, "none");
    }
}

static void
map_lighting_diagnostic_emit_tile(int depth, int x, int y, int sub_layer, bool smooth_lighting) {
    map_lighting_diagnostic_t diagnostic;
    if (!map_lighting_diagnostic_get(depth, x, y, sub_layer, smooth_lighting, &diagnostic)) {
        draw_info_format(COLOR_RED,
                         "lightdiag v%u x=%d y=%d depth=%d sub=%d state=unavailable",
                         MAP_LIGHTING_DIAGNOSTIC_VERSION,
                         x,
                         y,
                         depth,
                         sub_layer);
        return;
    }

    char reasons[96];
    map_lighting_diagnostic_reason_text(diagnostic.reasons, reasons, sizeof(reasons));
    if (diagnostic.fogged) {
        /* Do not print cached radiance, temporal endpoints, or presentation
         * values for a fogged tile. The state labels remain useful at a fog
         * boundary without turning diagnostics into a hidden-map channel. */
        draw_info_format(COLOR_WHITE,
                         "lightdiag v%u x=%d y=%d depth=%d sub=%u "
                         "state=visible:%u remembered:%u fogged:%u stale:%u missing:%u cleared:%u "
                         "source=redacted field=redacted presentation=redacted reasons=%s",
                         MAP_LIGHTING_DIAGNOSTIC_VERSION,
                         diagnostic.x,
                         diagnostic.y,
                         diagnostic.depth,
                         diagnostic.sub_layer,
                         diagnostic.visible,
                         diagnostic.remembered,
                         diagnostic.fogged,
                         diagnostic.stale,
                         diagnostic.missing,
                         diagnostic.cleared,
                         reasons);
        return;
    }

    draw_info_format(COLOR_WHITE,
                     "lightdiag v%u x=%d y=%d depth=%d sub=%u "
                     "state=visible:%u remembered:%u fogged:%u stale:%u missing:%u cleared:%u "
                     "source=server-map2-signed-base received:%u scalar:%d rgb:%d,%d,%d "
                     "rgb-explicit:%u unit=signed-Q4.11(sample/2048) "
                     "keyframe:valid:%u generation:%" PRIu64 " start:%" PRIu64 " end:%" PRIu64
                     " next:%u scalar:%d rgb:%d,%d,%d rgb-explicit:%u "
                     "working:available:%u scalar:%u rgb:%u,%u,%u interpolated:%u borrowed:%u "
                     "presentation:mode:%s available:%u brightness:%u rgb:%u,%u,%u reasons=%s",
                     MAP_LIGHTING_DIAGNOSTIC_VERSION,
                     diagnostic.x,
                     diagnostic.y,
                     diagnostic.depth,
                     diagnostic.sub_layer,
                     diagnostic.visible,
                     diagnostic.remembered,
                     diagnostic.fogged,
                     diagnostic.stale,
                     diagnostic.missing,
                     diagnostic.cleared,
                     diagnostic.received,
                     diagnostic.received_scalar,
                     diagnostic.received_rgb[0],
                     diagnostic.received_rgb[1],
                     diagnostic.received_rgb[2],
                     diagnostic.received_rgb_explicit,
                     diagnostic.keyframe_valid,
                     diagnostic.keyframe_generation,
                     diagnostic.keyframe_start_seconds,
                     diagnostic.keyframe_end_seconds,
                     diagnostic.next_known,
                     diagnostic.next_scalar,
                     diagnostic.next_rgb[0],
                     diagnostic.next_rgb[1],
                     diagnostic.next_rgb[2],
                     diagnostic.next_rgb_explicit,
                     diagnostic.working_available,
                     diagnostic.working_scalar,
                     diagnostic.working_rgb[0],
                     diagnostic.working_rgb[1],
                     diagnostic.working_rgb[2],
                     diagnostic.interpolated,
                     diagnostic.borrowed,
                     diagnostic.smooth_lighting ? "smooth" : "discrete",
                     diagnostic.presentation_available,
                     diagnostic.presentation_brightness,
                     diagnostic.presentation_rgb[0],
                     diagnostic.presentation_rgb[1],
                     diagnostic.presentation_rgb[2],
                     reasons);
}

#define MAP_LIGHTING_DIAGNOSTIC_GRID_MAX_RADIUS 4

static const char *map_lighting_diagnostic_skip_space(const char *cursor) {
    while (*cursor != '\0' && isspace((unsigned char)*cursor)) {
        cursor++;
    }
    return cursor;
}

static bool
map_lighting_diagnostic_parse_int(const char **cursor, int minimum, int maximum, int *value) {
    const char *start = map_lighting_diagnostic_skip_space(*cursor);
    if (*start == '\0') {
        return false;
    }
    errno = 0;
    char *end;
    long parsed = strtol(start, &end, 10);
    if (errno == ERANGE || end == start || parsed < minimum || parsed > maximum) {
        return false;
    }
    *value = (int)parsed;
    *cursor = end;
    return true;
}

static bool map_lighting_diagnostic_at_end(const char *cursor) {
    return *map_lighting_diagnostic_skip_space(cursor) == '\0';
}

static char map_lighting_diagnostic_grid_glyph(const map_lighting_diagnostic_t *diagnostic) {
    if (diagnostic->fogged) {
        if (diagnostic->cleared) {
            return 'c';
        }
        if (diagnostic->stale) {
            return 's';
        }
        return diagnostic->remembered ? 'r' : 'f';
    }
    if (!diagnostic->working_available) {
        return '?';
    }
    if (diagnostic->presentation_brightness == 0) {
        return '0';
    }
    if (diagnostic->presentation_brightness < 86) {
        return '1';
    }
    if (diagnostic->presentation_brightness < 171) {
        return '2';
    }
    return '#';
}

static void
map_lighting_diagnostic_emit_grid(int radius, int depth, int sub_layer, bool smooth_lighting) {
    if (map_width <= 0 || map_height <= 0) {
        draw_info(COLOR_RED, "lightdiag grid unavailable: no MAP2 window is cached.");
        return;
    }

    int center_x = map_player_view_x();
    int center_y = map_player_view_y();
    draw_info_format(COLOR_WHITE,
                     "lightgrid v%u center=%d,%d depth=%d sub=%d radius=%d mode=%s "
                     "legend=0..2/# visible ?missing rremembered ffogged sstale ccleared "
                     "fogged values redacted",
                     MAP_LIGHTING_DIAGNOSTIC_VERSION,
                     center_x,
                     center_y,
                     depth,
                     sub_layer,
                     radius,
                     smooth_lighting ? "smooth" : "discrete");

    const int diameter = radius * 2 + 1;
    for (int offset_y = -radius; offset_y <= radius; offset_y++) {
        char row[MAP_LIGHTING_DIAGNOSTIC_GRID_MAX_RADIUS * 2 + 2];
        for (int offset_x = -radius; offset_x <= radius; offset_x++) {
            int x = center_x + offset_x;
            int y = center_y + offset_y;
            char glyph = '-';
            if (x >= 0 && x < map_width && y >= 0 && y < map_height) {
                map_lighting_diagnostic_t diagnostic;
                if (map_lighting_diagnostic_get(depth,
                                                x,
                                                y,
                                                sub_layer,
                                                smooth_lighting,
                                                &diagnostic)) {
                    glyph = map_lighting_diagnostic_grid_glyph(&diagnostic);
                } else {
                    glyph = '!';
                }
            }
            row[offset_x + radius] = glyph;
        }
        row[diameter] = '\0';
        draw_info_format(COLOR_WHITE,
                         "lightgrid y=%d x0=%d cells=%s",
                         center_y + offset_y,
                         center_x - radius,
                         row);
    }
}

void map_lighting_diagnostic_command(const char *params) {
    const char *cursor = map_lighting_diagnostic_skip_space(params != NULL ? params : "");
    /* The command is normally reached after settings_init(), but keep the
     * standalone map-state diagnostic safe before client startup completes. */
    bool smooth_lighting = map_lighting_is_smooth();
    int default_sub_layer = MIN(MapData.player_sub_layer, NUM_SUB_LAYERS - 1);
    int center_x = map_player_view_x();
    int center_y = map_player_view_y();

    if (*cursor == '\0') {
        map_lighting_diagnostic_emit_tile(0,
                                          center_x,
                                          center_y,
                                          default_sub_layer,
                                          smooth_lighting);
        return;
    }

    if (strncmp(cursor, "grid", 4) == 0 &&
        (cursor[4] == '\0' || isspace((unsigned char)cursor[4]))) {
        cursor = map_lighting_diagnostic_skip_space(cursor + 4);
        int radius = 2;
        int depth = 0;
        int sub_layer = default_sub_layer;
        if (*cursor != '\0' &&
            (!map_lighting_diagnostic_parse_int(&cursor,
                                                0,
                                                MAP_LIGHTING_DIAGNOSTIC_GRID_MAX_RADIUS,
                                                &radius) ||
             (*map_lighting_diagnostic_skip_space(cursor) != '\0' &&
              !map_lighting_diagnostic_parse_int(&cursor,
                                                 -MAP2_MAX_DEPTH,
                                                 MAP2_MAX_DEPTH,
                                                 &depth)) ||
             (*map_lighting_diagnostic_skip_space(cursor) != '\0' &&
              !map_lighting_diagnostic_parse_int(&cursor, 0, NUM_SUB_LAYERS - 1, &sub_layer)) ||
             !map_lighting_diagnostic_at_end(cursor))) {
            draw_info(COLOR_RED,
                      "Usage: /d_lighting [tile x y [depth [sub-layer]] | grid [radius [depth "
                      "[sub-layer]]]]");
            return;
        }
        map_lighting_diagnostic_emit_grid(radius, depth, sub_layer, smooth_lighting);
        return;
    }

    if (strncmp(cursor, "tile", 4) == 0 &&
        (cursor[4] == '\0' || isspace((unsigned char)cursor[4]))) {
        cursor = map_lighting_diagnostic_skip_space(cursor + 4);
    }

    int x;
    int y;
    int depth = 0;
    int sub_layer = default_sub_layer;
    if (!map_lighting_diagnostic_parse_int(&cursor, 0, MAX(MAP_WIRE_SIZE_MAX, map_width), &x) ||
        !map_lighting_diagnostic_parse_int(&cursor, 0, MAX(MAP_WIRE_SIZE_MAX, map_height), &y) ||
        (*map_lighting_diagnostic_skip_space(cursor) != '\0' &&
         !map_lighting_diagnostic_parse_int(&cursor, -MAP2_MAX_DEPTH, MAP2_MAX_DEPTH, &depth)) ||
        (*map_lighting_diagnostic_skip_space(cursor) != '\0' &&
         !map_lighting_diagnostic_parse_int(&cursor, 0, NUM_SUB_LAYERS - 1, &sub_layer)) ||
        !map_lighting_diagnostic_at_end(cursor)) {
        draw_info(COLOR_RED,
                  "Usage: /d_lighting [tile x y [depth [sub-layer]] | grid [radius [depth "
                  "[sub-layer]]]]");
        return;
    }
    map_lighting_diagnostic_emit_tile(depth, x, y, sub_layer, smooth_lighting);
}

#ifdef ATRINIK_WIDGET_TESTS
bool widget_map_temporal_lighting_test(void) {
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        if (level_cells[level] != NULL) {
            return false;
        }
    }

    uint64_t saved_generation = MapData.light_keyframe_generation;
    uint64_t saved_start = MapData.light_keyframe_start_seconds;
    uint64_t saved_end = MapData.light_keyframe_end_seconds;
    uint8_t saved_flags = MapData.light_keyframe_flags;
    bool saved_valid = MapData.light_keyframe_valid;
    map_width = 3;
    map_height = 3;
    map_cache_origin_x = 0;
    map_cache_origin_y = 0;
    current_level_index = MAP2_DEPTH_INDEX(0);
    map_level_mask = UINT16_C(1) << current_level_index;
    if (!map_select_level(0, true)) {
        return false;
    }

    map_cell_t *neighbor = MAP_CELL_GET_MIDDLE_MUTABLE(1, 0);
    map_cell_light_record_t *light = map_cell_light_record(neighbor, 0, true);
    light->known = 1;
    light->radiance = 100;
    light->next_known = 1;
    light->next_radiance = 300;
    for (size_t channel = 0; channel < 3; channel++) {
        light->rgb_radiance[channel] = 200;
        light->next_rgb_radiance[channel] = 400;
    }
    map_cell_light_keyframe_record_t *keyframe = map_cell_light_keyframe_record(neighbor, true);
    keyframe->generation = 9;
    keyframe->start_seconds = 100;
    keyframe->end_seconds = 200;
    keyframe->valid = 1;

    MapData.light_keyframe_generation = 9;
    MapData.light_keyframe_start_seconds = 100;
    MapData.light_keyframe_end_seconds = 200;
    MapData.light_keyframe_flags = MAP2_LIGHT_KEYFRAME_SNAP;
    MapData.light_keyframe_valid = true;
    telemetry_game_time_sync(150, 60000);
    uint16_t scalar = 0;
    uint16_t rgb[3] = {0};
    map_lighting_radiance(MAP_STARTX, MAP_STARTY, MAP_CELL_GET_MIDDLE(0, 0), 0, &scalar, rgb);
    bool success = scalar == 200 && rgb[0] == 300 && rgb[1] == 300 && rgb[2] == 300;

    map_cell_t *remembered = MAP_CELL_GET_MIDDLE_MUTABLE(0, 0);
    map_cell_light_record_t *historical = map_cell_light_record(remembered, 0, true);
    historical->radiance = UINT16_MAX;
    historical->known = 1;
    /* The tile is live until this soft clear takes it out of sight. */
    map_cell_store_set_fow(cells, map_cache_physical_index(MAP_STARTX, MAP_STARTY), false, false);
    map_clear_cell(0, 0, false);
    /* A remembered tile keeps its base radiance in fog. */
    success = success && historical->radiance == UINT16_MAX && historical->known;
    /* Without a retained sample the neighbors' interpolated light applies. */
    historical->known = 0;
    success = success &&
              map_remembered_discrete_radiance(MAP_STARTX, MAP_STARTY, remembered, 0, historical->radiance) == 200;
    /* Current authoritative samples keep their established discrete transfer. */
    historical->known = 1;
    historical->radiance = 2048;
    success =
        success && map_remembered_discrete_radiance(MAP_STARTX, MAP_STARTY, remembered, 0, historical->radiance) == 2048;
    historical->known = 0;
    historical->radiance = UINT16_MAX;
    light->known = 0;
    success = success &&
              map_remembered_discrete_radiance(MAP_STARTX, MAP_STARTY, remembered, 0, historical->radiance) ==
                  MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE &&
              historical->radiance == UINT16_MAX;
    light->known = 1;

    /* Those checks ran at the soft clear's own tick, so the cell still showed
     * its live light. The remembered look is reached over the fade: half way,
     * then a capped, scaled daylight sample. */
    const uint32_t saved_tick = LastTick;
    uint32_t stamped = remembered->remembered_tick;
    success = success && remembered->remembered_fade && stamped == saved_tick &&
              map_remembered_fade_active;
    historical->known = 1;
    historical->radiance = 2048;
    LastTick = stamped + MAP_VISIBILITY_FADE_DURATION_MS / 2U;
    uint16_t dimmed = map_remembered_discrete_radiance(MAP_STARTX, MAP_STARTY, remembered, 0, 2048);
    success = success && dimmed == 1120;
    LastTick = stamped + MAP_VISIBILITY_FADE_DURATION_MS;
    dimmed = map_remembered_discrete_radiance(MAP_STARTX, MAP_STARTY, remembered, 0, 2048);
    success = success && dimmed == MAP_VISIBILITY_MEMORY_CAP_RADIANCE;
    /* Clearing an already remembered cell does not restart its fade. */
    map_clear_cell(0, 0, false);
    success = success && remembered->remembered_tick == stamped;
    /* A cell that never left sight in this cache shows the dimmed look. */
    remembered->remembered_fade = 0;
    LastTick = stamped;
    dimmed = map_remembered_discrete_radiance(MAP_STARTX, MAP_STARTY, remembered, 0, 2048);
    success = success && dimmed == MAP_VISIBILITY_MEMORY_CAP_RADIANCE;
    LastTick = saved_tick;
    map_remembered_fade_active = false;
    historical->known = 0;
    historical->radiance = UINT16_MAX;

    uint64_t revision = level_lighting_revision[current_level_index];
    map_temporal_lighting_bucket = UINT64_MAX;
    map_redraw_consume();
    map_temporal_lighting_update();
    success = success && level_lighting_revision[current_level_index] == revision + 1 &&
              (map_redraw_pending_reasons() & MAP_REDRAW_REASON_LIGHTING) != 0;
    map_redraw_consume();

    map_cell_store_destroy(level_cells[current_level_index]);
    level_cells[current_level_index] = NULL;
    cells = NULL;
    map_width = 0;
    map_height = 0;
    map_level_mask = 0;
    map_temporal_lighting_bucket = UINT64_MAX;
    MapData.light_keyframe_generation = saved_generation;
    MapData.light_keyframe_start_seconds = saved_start;
    MapData.light_keyframe_end_seconds = saved_end;
    MapData.light_keyframe_flags = saved_flags;
    MapData.light_keyframe_valid = saved_valid;
    return success;
}

/** Whether a fade update relit the map on the path its lighting mode needs:
 * smooth frames stay animation-only, discrete darkness needs a full redraw. */
static bool map_remembered_fade_relit(void) {
    return map_lighting_is_smooth() ? map_animation_redraw_due() && !map_redraw_due()
                                    : map_redraw_due();
}

/** Verify protocol 1085 emitter, coarse local light and occluder state. */
bool widget_map_client_lighting_state_test(void) {
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        if (level_cells[level] != NULL) {
            return false;
        }
    }

    int saved_width = map_width;
    int saved_height = map_height;
    int saved_origin_x = map_cache_origin_x;
    int saved_origin_y = map_cache_origin_y;
    size_t saved_level_index = current_level_index;
    uint16_t saved_level_mask = map_level_mask;
    map_cell_store_t *saved_cells = cells;
    uint64_t saved_allocation_count = map_cell_allocation_count;
    uint64_t saved_allocation_bytes = map_cell_allocation_bytes;
    uint64_t saved_retained_bytes = map_cell_retained_bytes;
    uint64_t saved_peak_retained_bytes = map_cell_peak_retained_bytes;
    uint64_t saved_next_painter_identity = map_cell_next_painter_identity;
    uint64_t saved_revisions[MAP2_LEVELS];
    memcpy(saved_revisions, level_lighting_revision, sizeof(saved_revisions));

    map_width = 17;
    map_height = 17;
    map_cache_origin_x = 0;
    map_cache_origin_y = 0;
    current_level_index = MAP2_DEPTH_INDEX(0);
    map_level_mask = UINT16_C(1) << current_level_index;
    bool success = map_select_level(0, true);

    int layer = GET_MAP_LAYER(LAYER_ITEM, 0);
    int8_t radius = 0;
    uint8_t emitter_flags = 0;
    uint32_t color = 0;
    uint16_t bits = 0, horizontal = 0;
    uint8_t vertical = 0;
    int8_t level = 0;
    bool vision_floor = false;
    success = success && !map_get_layer_emitter(4, 4, layer, &radius, &emitter_flags, &color) &&
              !map_get_local_light(4, 4, &level, &vision_floor) &&
              !map_get_occluder(4, 4, &bits, &horizontal, &vertical);

    /* An emitter is a packed sidecar entry and changes the lighting revision. */
    uint64_t revision = level_lighting_revision[current_level_index];
    map_set_layer_emitter(4, 4, layer, 9, MAP2_EMITTER_FLICKER, UINT32_C(0x12ff8040));
    success = success && map_get_layer_emitter(4, 4, layer, &radius, &emitter_flags, &color) &&
              radius == 9 && emitter_flags == MAP2_EMITTER_FLICKER &&
              color == UINT32_C(0xff8040) &&
              level_lighting_revision[current_level_index] != revision;
    revision = level_lighting_revision[current_level_index];
    map_set_layer_emitter(4, 4, layer, 9, MAP2_EMITTER_FLICKER, UINT32_C(0xff8040));
    success = success && level_lighting_revision[current_level_index] == revision;
    /* A flag-only change is a change. */
    map_set_layer_emitter(4, 4, layer, 9, 0, UINT32_C(0xff8040));
    success = success && level_lighting_revision[current_level_index] != revision &&
              map_get_layer_emitter(4, 4, layer, &radius, &emitter_flags, &color) &&
              emitter_flags == 0;
    /* Entries of several layers share one allocation, ordered by layer. */
    int lower = GET_MAP_LAYER(LAYER_FLOOR, 0);
    map_set_layer_emitter(4, 4, lower, 2, 0, UINT32_C(0x0000ff));
    const map_cell_t *packed = MAP_CELL_GET_MIDDLE(4, 4);
    success = success && packed->emitters != NULL && packed->emitters->count == 2 &&
              packed->emitters->entries[0].layer == lower &&
              packed->emitters->entries[1].layer == layer;
    map_set_layer_emitter(4, 4, lower, 0, 0, 0);
    map_set_layer_emitter(4, 4, layer, -13, 0, 0);
    success = success && map_get_layer_emitter(4, 4, layer, &radius, &emitter_flags, &color) &&
              radius == -13 && color == 0;
    /* Removing the only emitter of a cell releases its sidecar and slot. */
    map_set_layer_emitter(4, 4, layer, 0, 0, 0);
    success = success && !map_get_layer_emitter(4, 4, layer, &radius, &emitter_flags, &color) &&
              map_cell_store_slot(cells,
                                  map_cache_physical_index(4 + MAP_STARTX, 4 + MAP_STARTY),
                                  false) == NULL;

    bool vision = true;
    int8_t signed_level = 1;
    map_set_local_light(5, 5, map_protocol_local_light_encode(0, false));
    success = success && map_get_local_light(5, 5, &signed_level, &vision) && signed_level == 0 &&
              !vision;
    map_set_local_light(5, 5, map_protocol_local_light_encode(-MAP2_LOCAL_LIGHT_LEVEL_MAX, true));
    map_set_occluder(5, 5, MAP2_OCCLUDER_BLOCKSVIEW | MAP2_OCCLUDER_ROOF, 0x3210, 4);
    success = success && map_get_local_light(5, 5, &signed_level, &vision) &&
              signed_level == -MAP2_LOCAL_LIGHT_LEVEL_MAX && vision &&
              map_get_occluder(5, 5, &bits, &horizontal, &vertical) &&
              bits == (MAP2_OCCLUDER_BLOCKSVIEW | MAP2_OCCLUDER_ROOF) && horizontal == 0x3210 &&
              vertical == 4;
    /* A vertical-only change is a change. */
    revision = level_lighting_revision[current_level_index];
    map_set_occluder(5, 5, bits, horizontal, 5);
    map_set_occluder(5, 5, bits, horizontal, 4);
    /* A single face change is a change. */
    map_set_occluder(5, 5, bits, 0x3211, 4);
    map_set_occluder(5, 5, bits, 0x3210, 4);
    success = success && level_lighting_revision[current_level_index] == revision + 4;
    /* Sub-layers from the level count on reuse its last level. */
    uint8_t layered[2] = {map_protocol_local_light_encode(1, false),
                          map_protocol_local_light_encode(-2, false)};
    map_set_local_light_layers(7, 7, 2, layered);
    success = success && map_get_local_light_layer(7, 7, 0, &signed_level, &vision, NULL) &&
              signed_level == 1 && map_get_local_light_layer(7, 7, 1, &signed_level, &vision, NULL) &&
              signed_level == -2 &&
              map_get_local_light_layer(7, 7, NUM_SUB_LAYERS - 1, &signed_level, &vision, NULL) &&
              signed_level == -2;
    /* The getter reports the tli bit with the decoded level. */
    uint8_t light_flags = 0xff;
    uint8_t getter_layers[2] = {
        map_protocol_local_light_encode(1, false) | MAP2_LOCAL_LIGHT_TLI,
        map_protocol_local_light_encode(-2, false)};
    map_set_local_light_layers(7, 7, 2, getter_layers);
    success = success &&
              map_get_local_light_layer(7, 7, 0, &signed_level, &vision, &light_flags) &&
              light_flags == MAP2_LOCAL_LIGHT_TLI &&
              map_get_local_light_layer(7, 7, 1, &signed_level, &vision, &light_flags) &&
              light_flags == 0 && signed_level == -2;
    map_set_local_light_layers(7, 7, 2, layered);

    /* An aborted update restores the previous client-lighting state, and
     * with it the emitter revisions, so a no-op abort relights nothing. */
    uint64_t emitter_revisions[MAP2_LEVELS];
    memcpy(emitter_revisions, level_emitter_revision, sizeof(emitter_revisions));
    map_state_transaction_begin(false);
    map_state_transaction_abort();
    success = success &&
              memcmp(emitter_revisions, level_emitter_revision, sizeof(emitter_revisions)) == 0;
    map_state_transaction_begin(false);
    map_set_local_light(5, 5, map_protocol_local_light_encode(3, false));
    map_set_occluder(5, 5, MAP2_OCCLUDER_FLOOR, 0, 0);
    map_set_layer_emitter(5, 5, layer, 4, 0, UINT32_C(0x00ff00));
    map_state_transaction_abort();
    success = success && map_get_local_light(5, 5, &signed_level, &vision) &&
              signed_level == -MAP2_LOCAL_LIGHT_LEVEL_MAX && vision &&
              map_get_occluder(5, 5, &bits, &horizontal, &vertical) &&
              bits == (MAP2_OCCLUDER_BLOCKSVIEW | MAP2_OCCLUDER_ROOF) && horizontal == 0x3210 &&
              vertical == 4 &&
              !map_get_layer_emitter(5, 5, layer, &radius, &emitter_flags, &color) &&
              memcmp(emitter_revisions, level_emitter_revision, sizeof(emitter_revisions)) == 0;

    /* A soft clear makes remembered fog, which keeps its occluders and the
     * coarse level the server keeps updating; a hard clear revokes both. */
    map_cell_snapshot_t before;
    map_clear_cell(5, 5, false);
    success = success && map_get_local_light(5, 5, &signed_level, &vision) &&
              signed_level == -MAP2_LOCAL_LIGHT_LEVEL_MAX &&
              map_get_occluder(5, 5, &bits, &horizontal, &vertical);
    map_set_local_light(5, 5, map_protocol_local_light_encode(2, false));
    success = success && map_get_local_light(5, 5, &signed_level, &vision) && signed_level == 2;
    map_cell_snapshot(5, 5, &before);
    map_clear_cell(5, 5, true);
    success = success && map_cell_changed(5, 5, &before) &&
              !map_get_occluder(5, 5, &bits, &horizontal, &vertical) &&
              !map_get_local_light(5, 5, &signed_level, &vision);
    /* Clearing an already empty cell does not relight the level. */
    map_clear_cell(9, 9, true);
    uint64_t emitter_revision = level_emitter_revision[current_level_index];
    map_clear_cell(9, 9, true);
    map_clear_cell(9, 9, false);
    success = success && level_emitter_revision[current_level_index] == emitter_revision;
    /* Only occluder inputs the emitter field evaluates rebuild it: the
     * vertical attenuation, the view blocker and roof bits and the up/down
     * faces do, since light crosses levels; the floor and door bits do not. */
    map_set_occluder(9, 9, MAP2_OCCLUDER_FLOOR, 0x1111, 1);
    emitter_revision = level_emitter_revision[current_level_index];
    map_set_occluder(9, 9, MAP2_OCCLUDER_FLOOR, 0x1111, 2);
    success = success && level_emitter_revision[current_level_index] != emitter_revision &&
              map_get_occluder(9, 9, &bits, &horizontal, &vertical) && vertical == 2;
    emitter_revision = level_emitter_revision[current_level_index];
    map_set_occluder(9, 9, MAP2_OCCLUDER_FLOOR | MAP2_OCCLUDER_DOOR_CLOSED, 0x1111, 2);
    success = success && level_emitter_revision[current_level_index] == emitter_revision;
    map_set_occluder(9, 9,
                     MAP2_OCCLUDER_BLOCKSVIEW | MAP2_OCCLUDER_ROOF |
                         (UINT16_C(0x30) << MAP2_OCCLUDER_FACE_SHIFT),
                     0x1111, 2);
    success = success && level_emitter_revision[current_level_index] != emitter_revision;
    map_set_occluder(9, 9, MAP2_OCCLUDER_FLOOR, 0x1111, 2);
    emitter_revision = level_emitter_revision[current_level_index];
    map_set_occluder(9, 9, MAP2_OCCLUDER_FLOOR, 0x1112, 2);
    success = success && level_emitter_revision[current_level_index] != emitter_revision;
    emitter_revision = level_emitter_revision[current_level_index];
    map_set_occluder(9, 9, MAP2_OCCLUDER_FLOOR | (UINT16_C(1) << MAP2_OCCLUDER_FACE_SHIFT),
                     0x1112, 2);
    success = success && level_emitter_revision[current_level_index] != emitter_revision;
    map_clear_cell(9, 9, true);
    /* FOW toggles of an emitter-free cell never rebuild the emitter field. */
    emitter_revision = level_emitter_revision[current_level_index];
    map_set_fow(9, 9, true);
    map_set_fow(9, 9, false);
    map_set_fow(9, 9, true);
    success = success && level_emitter_revision[current_level_index] == emitter_revision;
    map_clear_cell(9, 9, true);
    /* Unknown and known-zero occluders are the same evaluator input; a floor
     * bit without attenuation is not evaluated. */
    emitter_revision = level_emitter_revision[current_level_index];
    map_set_occluder(9, 9, MAP2_OCCLUDER_FLOOR, 0, 0);
    map_clear_cell(9, 9, true);
    map_set_occluder(9, 9, 0, 0, 0);
    map_clear_cell(9, 9, true);
    success = success && level_emitter_revision[current_level_index] == emitter_revision;
    /* Scrolling a lit tile into fog keeps its signed base, as a soft clear
     * does, so remembered geometry never borrows neighboring light. */
    map_set_light_radiance(11, 9, 0, (uint16_t)map_protocol_signed_radiance_encode(-160));
    map_cache_mark_fow(cells, current_level_index, 11 + MAP_STARTX, 12 + MAP_STARTX,
                       9 + MAP_STARTY, 10 + MAP_STARTY, map_width * MAP_FOW_SIZE,
                       map_height * MAP_FOW_SIZE);
    const map_cell_light_record_t *fog_light =
        map_cell_light_record_read(MAP_CELL_GET_MIDDLE(11, 9), 0);
    success = success && MAP_CELL_GET_MIDDLE(11, 9)->fow && fog_light->known &&
              (int16_t)fog_light->radiance == -256;
    map_clear_cell(11, 9, true);
    /* A header-only update is a visible change too. */
    map_cell_snapshot(6, 6, &before);
    map_set_local_light(6, 6, map_protocol_local_light_encode(2, false));
    success = success && map_cell_changed(6, 6, &before);
    /* An emitter that is the cell's only sparse record is a visible change
     * too, so the update requests a redraw. */
    map_cell_snapshot(2, 6, &before);
    map_set_layer_emitter(2, 6, layer, 2, 0, UINT32_C(0xffffff));
    success = success && map_cell_changed(2, 6, &before);
    map_set_layer_emitter(2, 6, layer, 0, 0, 0);

    /* Composition adds client emitter light to the received signed base. */
    uint16_t composed_scalar = 0, composed_rgb[3];
    map_set_light_radiance(8, 8, 0, 160);
    map_set_local_light(8, 8, map_protocol_local_light_encode(0, false));
    map_lighting_radiance(8 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(8, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == 160;
    map_set_layer_emitter(8, 8, layer, 1, 0, UINT32_C(0xffffff));
    map_lighting_radiance(8 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(8, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == 160 + light_profile_raw_to_radiance(40) &&
              composed_rgb[0] == composed_scalar && composed_rgb[2] == composed_scalar;
    /* Removing the emitter revokes the field that drew it, so a deferred
     * rebuild composes coarse light rather than the removed light. */
    success = success && map_client_lighting_fields[current_level_index].valid;
    map_set_layer_emitter(8, 8, layer, 0, 0, 0);
    success = success && !map_client_lighting_fields[current_level_index].valid;
    /* Every level within reach is revoked, by the radius magnitude: a removed
     * darkness emitter too, and a cleared cell's emitters on linked levels. */
    size_t above = current_level_index + 1;
    map_set_layer_emitter(8, 8, layer, -2, 0, 0);
    map_client_lighting_fields[above].valid = true;
    map_set_layer_emitter(8, 8, layer, 0, 0, 0);
    success = success && !map_client_lighting_fields[above].valid;
    map_set_layer_emitter(8, 8, layer, 2, 0, UINT32_C(0xffffff));
    /* Replacing one nonzero emitter with another revokes the reach too. */
    map_client_lighting_fields[above].valid = true;
    map_set_layer_emitter(8, 8, layer, -2, 0, 0);
    success = success && !map_client_lighting_fields[above].valid;
    /* An aborted MAP2 update restores the fields its changes revoked, as it
     * restores their cells and revisions. */
    map_client_lighting_fields[above].valid = true;
    map_client_lighting_fields[above].store = level_cells[above];
    map_state_transaction_begin(false);
    map_set_layer_emitter(8, 8, layer, 2, 0, UINT32_C(0xffffff));
    success = success && !map_client_lighting_fields[above].valid;
    map_state_transaction_abort();
    success = success && map_client_lighting_fields[above].valid;
    map_set_layer_emitter(8, 8, layer, -2, 0, 0);
    /* So does adding one beside it on another layer: the tile's summed
     * profile, perhaps its sign, changes. */
    int other_layer = GET_MAP_LAYER(LAYER_WALL, 0);
    map_client_lighting_fields[above].valid = true;
    map_set_layer_emitter(8, 8, other_layer, 3, 0, UINT32_C(0xffffff));
    success = success && !map_client_lighting_fields[above].valid;
    map_set_layer_emitter(8, 8, other_layer, 0, 0, 0);
    /* A changed occluder, such as a closing door, revokes them too. */
    map_client_lighting_fields[above].valid = true;
    map_set_occluder(7, 8, MAP2_OCCLUDER_BLOCKSVIEW, 0, 0);
    success = success && !map_client_lighting_fields[above].valid;
    /* So does a hard clear of an occluder-only cell, on every level within
     * reach, since their fields read this level's occluders too. */
    map_client_lighting_fields[above].valid = true;
    map_clear_cell(7, 8, true);
    success = success && !map_client_lighting_fields[above].valid;
    map_set_occluder(7, 8, 0, 0, 0);
    map_set_layer_emitter(8, 8, layer, 2, 0, UINT32_C(0xffffff));
    map_client_lighting_fields[above].valid = true;
    map_clear_cell(8, 8, false);
    success = success && !map_client_lighting_fields[above].valid;
    map_set_layer_emitter(8, 8, layer, 1, 0, UINT32_C(0xffffff));
    /* The client's celestial field composes onto the base as raw light, its
     * own color per channel; a hard clear forgets it. */
    map_set_light_radiance(10, 8, 0, 160);
    map_set_local_light(10, 8, map_protocol_local_light_encode(0, false));
    int32_t sky[4] = {500, 300, 400, 600};
    int celestial_depth = (int)current_level_index - MAP2_MAX_DEPTH;
    map_celestial_store(NULL, celestial_depth, 10, 8, sky, sky);
    map_lighting_radiance(10 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(10, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == 160 + map_lighting_raw_to_radiance_signed(500) &&
              composed_rgb[0] == 160 + map_lighting_raw_to_radiance_signed(300) &&
              composed_rgb[1] == 160 + map_lighting_raw_to_radiance_signed(400) &&
              composed_rgb[2] == 160 + map_lighting_raw_to_radiance_signed(600);
    int16_t stored[4];
    success = success && map_celestial_field(celestial_depth, 10, 8, false, stored) &&
              stored[0] == 500 && stored[3] == 600;
    map_clear_cell(10, 8, true);
    success = success && !map_celestial_field(celestial_depth, 10, 8, false, stored);
    /* The soft clears above took live cells out of sight, which started a
     * live-to-remembered fade: it relights every frame until its duration
     * has passed, then once more to present the final dimmed look. */
    const uint32_t fade_tick = LastTick;
    success = success && map_remembered_fade_active;
    /* Its first frame carries the next one forward without relighting the
     * unmoved clock; that frame relights once the tick moves. */
    bool saved_flicker_carry = map_flicker_carry;
    map_flicker_carry = false;
    map_redraw_consume();
    map_flicker_carry_forward();
    map_remembered_fade_update();
    success = success && map_animation_redraw_due() && !map_redraw_due();
    map_flicker_carry = saved_flicker_carry;
    LastTick = fade_tick + 1;
    map_redraw_consume();
    map_remembered_fade_update();
    success = success && map_remembered_fade_relit();
    LastTick = fade_tick + MAP_VISIBILITY_FADE_DURATION_MS - 1;
    map_redraw_consume();
    map_remembered_fade_update();
    success = success && map_remembered_fade_relit() && map_remembered_fade_active;
    LastTick = fade_tick + MAP_VISIBILITY_FADE_DURATION_MS;
    map_redraw_consume();
    map_remembered_fade_update();
    success = success && map_remembered_fade_relit() && !map_remembered_fade_active;
    map_redraw_consume();
    map_remembered_fade_update();
    success = success && !map_redraw_due() && !map_animation_redraw_due();
    LastTick = fade_tick;
    /* A frame drawn while a shown level flickers requests the next one,
     * although the draw consumed the request its own update raised. */
    map_client_lighting_field_t *flicker_field = &map_client_lighting_fields[current_level_index];
    bool flicker_valid = flicker_field->valid, flicker_had = flicker_field->has_flicker;
    flicker_field->valid = true;
    flicker_field->has_flicker = true;
    map_flicker_lighting_update();
    map_redraw_consume();
    map_flicker_carry_forward();
    success = success && map_redraw_due();
    flicker_field->has_flicker = false;
    map_flicker_lighting_update();
    map_redraw_consume();
    map_flicker_carry_forward();
    success = success && !map_redraw_due();
    flicker_field->valid = flicker_valid;
    flicker_field->has_flicker = flicker_had;
    /* A published closure that leaves the cell out retires its field. */
    map_celestial_store(NULL, celestial_depth, 10, 8, sky, sky);
    celestial_closure_t empty_closure;
    success = success && map_celestial_field(celestial_depth, 10, 8, false, stored) &&
              celestial_closure_build(&empty_closure, 1, map_width, map_height, NULL, 0);
    minimap_redraw_flag = 0;
    map_celestial_retire_outside(&empty_closure);
    celestial_closure_free(&empty_closure);
    success = success && !map_celestial_field(celestial_depth, 10, 8, false, stored) &&
              minimap_redraw_flag != 0;
    /* The hourly blend rounds half away from zero, in signed arithmetic. */
    map_cell_header_t blend = {0};
    blend.celestial[0][0] = 100;
    blend.celestial[1][0] = 201;
    blend.celestial[0][1] = 100;
    blend.celestial[1][1] = -1;
    int64_t blended[4];
    map_celestial_blend(&blend, 1800, blended);
    success = success && blended[0] == 151 && blended[1] == 49;
    map_celestial_blend(&blend, 3600, blended);
    success = success && blended[0] == 201 && blended[1] == -1;
    /* A store invalidates the dynamic minimap's retained target too, and the
     * minute relight runs only while some field still blends: equal
     * endpoints, or an hour past its end, present nothing new. */
    uint64_t store_hour = client_celestial_start_seconds() / 3600;
    minimap_redraw_flag = 0;
    map_celestial_store(NULL, celestial_depth, 10, 8, sky, sky);
    success = success && minimap_redraw_flag != 0 && !map_celestial_any_moving(store_hour * 3600);
    int32_t dusk[4] = {200, 100, 150, 250};
    map_celestial_store(NULL, celestial_depth, 10, 8, sky, dusk);
    success = success && map_celestial_moving && map_celestial_any_moving(store_hour * 3600) &&
              !map_celestial_any_moving((store_hour + 1) * 3600);
    /* Within a minute already relit nothing is redrawn, but a clock that
     * becomes valid or jumps relights at once. */
    map_celestial_temporal_update();
    minimap_redraw_flag = 0;
    map_celestial_temporal_update();
    success = success && minimap_redraw_flag == 0;
    map_celestial_clock_changed();
    map_celestial_temporal_update();
    success = success && minimap_redraw_flag != 0;
    map_clear_cell(10, 8, true);
    success = success && !map_celestial_any_moving(store_hour * 3600);
    /* A presented frame rebuilds at most its budget of out-of-date emitter
     * fields; the rest are deferred to a requested redraw, and rebuilds
     * outside a frame stay unbounded. */
    map_client_lighting_field_t *budget_field = &map_client_lighting_fields[current_level_index];
    uint16_t budget_scalar = 0, budget_rgb[3] = {0, 0, 0};
    map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    map_emitter_frame_begin();
    for (int rebuild = 0; rebuild <= MAP_EMITTER_REBUILDS_PER_FRAME; rebuild++) {
        map_emitter_revision_bump(current_level_index);
        map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    }
    success = success && budget_field->valid &&
              budget_field->revision != map_client_lighting_revision(current_level_index);
    /* Over budget, a scrolled window moves its previous field with it and
     * stays out of date, and a depth without a usable field composes only
     * its base and coarse level. */
    int saved_budget_origin = map_cache_origin_x;
    int64_t saved_budget_scroll = map_cache_scroll_x;
    map_cache_origin_x = (map_cache_origin_x + 1) % (map_width * MAP_FOW_SIZE);
    map_cache_scroll_x += 1;
    map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    success = success && budget_field->valid && budget_field->cache_origin_x == map_cache_origin_x &&
              budget_field->scroll_x == map_cache_scroll_x &&
              budget_field->revision == UINT64_MAX;
    /* A scroll larger than half the cache keeps its true direction: one that
     * moves every cell out of the field leaves it unusable, never translated
     * onto unrelated cells through the wrapped origins. */
    int cache_width = map_width * MAP_FOW_SIZE;
    int large = cache_width - 2;
    map_cache_origin_x = (map_cache_origin_x + large) % cache_width;
    map_cache_scroll_x += large;
    map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    success = success && !budget_field->valid;
    map_cache_origin_x = saved_budget_origin;
    map_cache_scroll_x = saved_budget_scroll;
    budget_field->valid = false;
    map_set_light_radiance(8, 8, 0, 160);
    budget_scalar = 160;
    map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    success = success && !budget_field->valid && budget_scalar == 160;
    map_redraw_consume();
    map_emitter_frame_end();
    success = success && (map_redraw_pending_reasons() & MAP_REDRAW_REASON_LIGHTING) != 0;
    map_redraw_consume();
    /* A revocation drops the field at once: over budget, the level composes
     * coarse light only rather than presenting the revoked emitters. */
    map_emitter_frame_begin();
    for (int rebuild = 0; rebuild <= MAP_EMITTER_REBUILDS_PER_FRAME; rebuild++) {
        map_emitter_revision_bump(current_level_index);
        map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    }
    map_set_layer_emitter(9, 8, layer, 1, 0, UINT32_C(0xffffff));
    map_set_fow(9, 8, true);
    map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    success = success && !budget_field->valid;
    map_redraw_consume();
    map_emitter_frame_end();
    map_redraw_consume();
    map_clear_cell(9, 8, true);
    map_set_fow(9, 8, false);
    /* A depth removed inside a transaction is revoked when the deferred
     * destruction commits. */
    success = success && map_select_level(1, true);
    map_select_level(0, true);
    map_client_lighting_fields[MAP2_DEPTH_INDEX(1)].valid = true;
    uint64_t removed_revision = level_emitter_revision[MAP2_DEPTH_INDEX(1)];
    uint16_t kept_mask = map_level_mask;
    map_state_transaction_begin(false);
    map_set_level_mask((uint16_t)(kept_mask & ~(UINT16_C(1) << MAP2_DEPTH_INDEX(1))));
    map_state_transaction_commit();
    success = success && level_cells[MAP2_DEPTH_INDEX(1)] == NULL &&
              !map_client_lighting_fields[MAP2_DEPTH_INDEX(1)].valid &&
              level_emitter_revision[MAP2_DEPTH_INDEX(1)] != removed_revision;
    map_set_level_mask(kept_mask);
    map_select_level(0, true);
    /* An auxiliary view after the frame shares its spent budget. */
    map_emitter_auxiliary_begin();
    map_emitter_revision_bump(current_level_index);
    map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    success = success && budget_field->revision != map_client_lighting_revision(current_level_index);
    map_emitter_frame_end();
    map_redraw_consume();
    map_client_lighting_apply(8 + MAP_STARTX, 8 + MAP_STARTY, 0, &budget_scalar, budget_rgb);
    success = success && budget_field->revision == map_client_lighting_revision(current_level_index);
    /* Flicker never modulates a coarse floor that dominates the emitter: a
     * radius-1 flickering emitter under a level-2 block stays at the floor. */
    uint32_t saved_tick = LastTick;
    uint32_t dim_tick = 0;
    while (client_lighting_flicker_gain(dim_tick) == 256) {
        dim_tick += 7;
    }
    map_set_light_radiance(16, 8, 0, 0);
    map_set_layer_emitter(16, 8, layer, 1, MAP2_EMITTER_FLICKER, UINT32_C(0xffffff));
    map_set_local_light(16, 8, map_protocol_local_light_encode(2, false));
    LastTick = dim_tick;
    map_lighting_radiance(16 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(16, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success &&
              composed_scalar == light_profile_raw_to_radiance(2 * MAP2_LOCAL_LIGHT_LEVEL_RAW);
    /* Nor one exactly equal to the floor: a radius-3 flickering emitter
     * (raw 160) on a level-1 block may be hidden steady light. */
    map_set_layer_emitter(16, 8, layer, 3, MAP2_EMITTER_FLICKER, UINT32_C(0xffffff));
    map_set_local_light(16, 8, map_protocol_local_light_encode(1, false));
    map_lighting_radiance(16 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(16, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success &&
              composed_scalar == light_profile_raw_to_radiance(MAP2_LOCAL_LIGHT_LEVEL_RAW);
    LastTick = saved_tick;
    map_clear_cell(16, 8, true);
    /* Visible again for the tests that reuse this cell. */
    map_set_fow(16, 8, false);
    /* An emitter left beside the live window, as a resize leaves copied
     * cells, never lights the window: only the live wire window is current. */
    map_set_light_radiance(0, 12, 0, 160);
    map_set_local_light(0, 12, map_protocol_local_light_encode(0, false));
    map_set_layer_emitter(-1, 12, layer, 9, 0, UINT32_C(0xffffff));
    map_lighting_radiance(0 + MAP_STARTX, 12 + MAP_STARTY, MAP_CELL_GET_MIDDLE(0, 12), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == 160;
    map_clear_cell(-1, 12, true);
    map_clear_cell(0, 12, true);
    map_set_fow(-1, 12, false);
    map_set_fow(0, 12, false);
    /* Remembered tiles are lifted on signed values before the clamp: raw
     * scalar -40 with a channel at raw -100 lifts to the floor and clamps
     * that channel to 0, not to the lift. */
    map_set_light_radiance(13, 9, 0, (uint16_t)map_protocol_signed_radiance_encode(-40));
    uint16_t fog_tint[NUM_SUB_LAYERS][3] = {
        {(uint16_t)map_protocol_signed_radiance_encode(-100),
         (uint16_t)map_protocol_signed_radiance_encode(-40),
         (uint16_t)map_protocol_signed_radiance_encode(-40)}};
    map_set_light_rgb_radiance(13, 9, 1, fog_tint);
    map_set_local_light(13, 9, map_protocol_local_light_encode(0, false));
    map_clear_cell(13, 9, false);
    map_lighting_radiance(13 + MAP_STARTX, 9 + MAP_STARTY, MAP_CELL_GET_MIDDLE(13, 9), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE &&
              composed_rgb[0] == 0 && composed_rgb[1] == MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE;
    map_clear_cell(13, 9, true);
    /* The tli bit adds daylight neutrally, on visible and remembered cells. */
    map_set_light_radiance(12, 9, 0, 0);
    map_set_local_light(12, 9, map_protocol_local_light_encode(0, false) | MAP2_LOCAL_LIGHT_TLI);
    map_lighting_radiance(12 + MAP_STARTX, 9 + MAP_STARTY, MAP_CELL_GET_MIDDLE(12, 9), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == light_profile_raw_to_radiance(MAP2_LOCAL_LIGHT_TLI_RAW) &&
              composed_rgb[0] == composed_scalar && composed_rgb[2] == composed_scalar;
    map_clear_cell(12, 9, true);
    /* The viewer's vision floor applies after composition. */
    map_set_light_radiance(10, 8, 0, 0);
    map_set_local_light(10, 8, map_protocol_local_light_encode(0, true));
    map_lighting_radiance(10 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(10, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success &&
              composed_scalar == light_profile_raw_to_radiance(MAP2_LOCAL_LIGHT_VISION_FLOOR_RAW);
    /* Each sub-layer composes its own coarse level. */
    map_set_light_radiance(20, 8, 0, 0);
    map_set_light_radiance(20, 8, 1, 0);
    uint8_t per_layer[2] = {map_protocol_local_light_encode(2, false),
                            map_protocol_local_light_encode(0, false)};
    map_set_local_light_layers(20, 8, 2, per_layer);
    uint16_t lower_scalar = 0, upper_scalar = 0, layer_rgb[3];
    map_lighting_radiance(20 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(20, 8), 0,
                          &lower_scalar, layer_rgb);
    map_lighting_radiance(20 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(20, 8), 1,
                          &upper_scalar, layer_rgb);
    success = success && lower_scalar == light_profile_raw_to_radiance(2 * MAP2_LOCAL_LIGHT_LEVEL_RAW) &&
              upper_scalar == 0;
    /* The floor lifts still-signed channels neutrally, keeping their hue. */
    map_set_light_radiance(18, 8, 0, (uint16_t)map_protocol_signed_radiance_encode(-320));
    uint16_t dark_tint[NUM_SUB_LAYERS][3] = {
        {(uint16_t)(int16_t)-512, (uint16_t)(int16_t)-256, (uint16_t)(int16_t)-512}};
    map_set_light_rgb_radiance(18, 8, 1, dark_tint);
    map_set_local_light(18, 8, map_protocol_local_light_encode(0, true));
    map_lighting_radiance(18 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(18, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == 160 && composed_rgb[0] == 160 &&
              composed_rgb[1] == 416 && composed_rgb[2] == 160;
    /* The common-vector conformance vector of the server rule. */
    int64_t overflow[3] = {81919, 40959, 20480};
    map_lighting_scale_overflow(overflow);
    success = success && overflow[0] == 65535 && overflow[1] == 32768 && overflow[2] == 16384;
    /* The local term is not saturated: with the environment in range the
     * sum keeps its residual (raw 20000 - 25000 = -5000), and dense local
     * light far beyond the base's bound keeps its full weight. */
    success = success &&
              (int64_t)map_protocol_signed_radiance_encode(20000) +
                      map_lighting_raw_to_radiance_signed(-25000) ==
                  map_lighting_raw_to_radiance_signed(-5000) &&
              map_lighting_raw_to_radiance_signed(-30000) == -48000;
    /* An overflowing colored sum scales its channels together. */
    map_set_light_radiance(14, 8, 0, 32000);
    uint16_t warm[NUM_SUB_LAYERS][3] = {{32700, 16000, 8000}};
    map_set_light_rgb_radiance(14, 8, 1, warm);
    map_set_local_light(14, 8, map_protocol_local_light_encode(MAP2_LOCAL_LIGHT_LEVEL_MAX, false));
    map_lighting_radiance(14 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(14, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_rgb[0] < UINT16_MAX && composed_rgb[1] < composed_rgb[0] &&
              composed_rgb[2] < composed_rgb[1] && composed_rgb[1] > 16000;
    /* Negative environment cancels equal composed light exactly, and darker
     * environment clamps at zero after composition. */
    map_set_light_radiance(16, 8, 0, (uint16_t)map_protocol_signed_radiance_encode(-320));
    map_set_local_light(16, 8, map_protocol_local_light_encode(2, false));
    map_lighting_radiance(16 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(16, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == 0 && composed_rgb[0] == 0;
    map_set_light_radiance(16, 8, 0, (uint16_t)map_protocol_signed_radiance_encode(-160));
    map_lighting_radiance(16 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(16, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success &&
              composed_scalar == (uint16_t)(light_profile_raw_to_radiance(320) -
                                            light_profile_raw_to_radiance(160));
    /* Remembered fog keeps composing its coarse level. */
    map_set_light_radiance(17, 8, 0, 0);
    map_set_local_light(17, 8, map_protocol_local_light_encode(1, false));
    map_clear_cell(17, 8, false);
    map_lighting_radiance(17 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(17, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == light_profile_raw_to_radiance(160);
    /* Signed keyframe endpoints interpolate through zero. */
    success = success &&
              (int16_t)map_lighting_interpolate_signed((uint16_t)(int16_t)-100, 100, 1, 2) == 0 &&
              (int16_t)map_lighting_interpolate_signed((uint16_t)(int16_t)-100, 100, 1, 4) == -50 &&
              (int16_t)map_lighting_interpolate_signed(100, (uint16_t)(int16_t)-101, 1, 2) == -1;
    /* Without a coarse level the server's radiance stays authoritative. */
    map_set_light_radiance(12, 8, 0, 300);
    map_lighting_radiance(12 + MAP_STARTX, 8 + MAP_STARTY, MAP_CELL_GET_MIDDLE(12, 8), 0,
                          &composed_scalar, composed_rgb);
    success = success && composed_scalar == 300;

    /* A store carries its emitter revision through level scrolls: changed
     * while at another depth, it never matches a field built before. */
    success = success && map_select_level(0, true);
    uint64_t unchanged = level_emitter_revision[MAP2_DEPTH_INDEX(0)];
    map_level_scroll(-1);
    success = success && level_emitter_revision[MAP2_DEPTH_INDEX(1)] == unchanged &&
              level_emitter_revision[MAP2_DEPTH_INDEX(0)] != unchanged &&
              map_select_level(1, false);
    map_set_layer_emitter(3, 3, layer, 5, 0, UINT32_C(0xffffff));
    uint64_t changed = level_emitter_revision[MAP2_DEPTH_INDEX(1)];
    map_level_scroll(1);
    success = success && changed != unchanged &&
              level_emitter_revision[MAP2_DEPTH_INDEX(0)] == changed;
    /* A shift that drops a depth rebuilds every field whose vertical reach
     * read it; fields beyond that reach move intact. */
    map_client_lighting_fields[MAP2_DEPTH_INDEX(-MAP2_MAX_DEPTH + 1)].valid = true;
    map_client_lighting_fields[MAP2_DEPTH_INDEX(MAP2_MAX_DEPTH - 1)].valid = true;
    map_level_scroll(1);
    success = success && !map_client_lighting_fields[MAP2_DEPTH_INDEX(-MAP2_MAX_DEPTH)].valid &&
              map_client_lighting_fields[MAP2_DEPTH_INDEX(MAP2_MAX_DEPTH - 2)].valid;
    map_level_scroll(-1);
    /* Removing a depth revokes the fields of every depth within reach, which
     * read its emitters too. */
    success = success && map_select_level(1, true) && map_select_level(0, true);
    uint16_t depth_mask = map_level_mask;
    map_client_lighting_fields[MAP2_DEPTH_INDEX(0)].valid = true;
    map_set_level_mask((uint16_t)(UINT16_C(1) << MAP2_DEPTH_INDEX(0)));
    success = success && level_cells[MAP2_DEPTH_INDEX(1)] == NULL &&
              !map_client_lighting_fields[MAP2_DEPTH_INDEX(0)].valid;
    map_level_mask = depth_mask;

    /* A committed scroll cancels fragments still to solve: they address the
     * window before it, so they would land on shifted cells, while solved
     * cells move with the cache. The server sends a pair for the new window.
     * An aborted update restores the window, so the solve goes on. */
    success = success && map_select_level(0, true);
    client_celestial_reset();
    packet_struct *celestial_packet = packet_new(0, 64, 0);
    success = success && celestial_protocol_write(celestial_packet, 1, 0, NULL, 0) &&
              client_celestial_apply(celestial_packet->data, celestial_packet->len);
    packet_free(celestial_packet);
    celestial_closure_fragment_t *scroll_fragments = xcalloc(3, sizeof(*scroll_fragments));
    for (size_t i = 0; i < 3; i++) {
        scroll_fragments[i] = (celestial_closure_fragment_t){
            .depth = 0, .x = (uint8_t)(12 + i), .y = 8, .width = 1, .height = 1,
            .slot = CELESTIAL_PROTOCOL_SLOT_NONE};
        scroll_fragments[i].values = xcalloc(1, sizeof(*scroll_fragments[i].values));
        scroll_fragments[i].values[0] = CELESTIAL_CLOSURE_IN;
    }
    celestial_closure_t scroll_closure;
    celestial_packet = packet_new(0, 64, 0);
    success = success &&
              celestial_closure_build(&scroll_closure, 1, map_width, map_height, scroll_fragments,
                                      3) &&
              celestial_closure_write(celestial_packet, &scroll_closure) &&
              client_celestial_apply_structure(celestial_packet->data, celestial_packet->len,
                                               map_width, map_height);
    celestial_closure_free(&scroll_closure);
    packet_free(celestial_packet);
    /* Two steps solve a fragment's two hours. */
    success = success && client_celestial_publish(map_celestial_store, NULL) &&
              !client_celestial_process(0) && !client_celestial_process(0);
    int64_t saved_scroll_x = map_cache_scroll_x, saved_scroll_y = map_cache_scroll_y;
    map_state_transaction_begin(false);
    display_mapscroll(1, 0, 0, 0);
    map_state_transaction_abort();
    success = success && !client_celestial_process(0) && !client_celestial_process(0) &&
              map_celestial_field(0, 12, 8, false, stored) &&
              map_celestial_field(0, 13, 8, false, stored);
    map_state_transaction_begin(false);
    display_mapscroll(1, 0, 0, 0);
    map_state_transaction_commit();
    success = success && client_celestial_process(UINT64_MAX) &&
              map_celestial_field(0, 11, 8, false, stored) &&
              map_celestial_field(0, 12, 8, false, stored) &&
              !map_celestial_field(0, 13, 8, false, stored) &&
              !map_celestial_field(0, 14, 8, false, stored);
    map_cache_scroll_x = saved_scroll_x;
    map_cache_scroll_y = saved_scroll_y;
    /* A depth remap cancels an unfinished solve too. */
    uint32_t generation = client_celestial_generation() + 1;
    celestial_packet = packet_new(0, 64, 0);
    success = success && celestial_protocol_write(celestial_packet, generation, 0, NULL, 0) &&
              client_celestial_apply(celestial_packet->data, celestial_packet->len);
    packet_free(celestial_packet);
    celestial_closure_fragment_t *pending = xcalloc(2, sizeof(*pending));
    for (size_t i = 0; i < 2; i++) {
        pending[i] = (celestial_closure_fragment_t){
            .depth = 0, .x = (uint8_t)(12 + i), .y = 9, .width = 1, .height = 1,
            .slot = CELESTIAL_PROTOCOL_SLOT_NONE};
        pending[i].values = xcalloc(1, sizeof(*pending[i].values));
        pending[i].values[0] = CELESTIAL_CLOSURE_IN;
    }
    celestial_packet = packet_new(0, 64, 0);
    success = success &&
              celestial_closure_build(&scroll_closure, generation, map_width, map_height,
                                      pending, 2) &&
              celestial_closure_write(celestial_packet, &scroll_closure) &&
              client_celestial_apply_structure(celestial_packet->data, celestial_packet->len,
                                               map_width, map_height);
    celestial_closure_free(&scroll_closure);
    packet_free(celestial_packet);
    success = success && client_celestial_publish(map_celestial_store, NULL) &&
              !client_celestial_process(0) && !client_celestial_solved();
    map_level_scroll(1);
    success = success && client_celestial_solved();
    map_level_scroll(-1);
    client_celestial_reset();

    for (size_t store = 0; store < arraysize(map_client_lighting_fields); store++) {
        map_client_lighting_fields[store].valid = false;
    }
    for (size_t store = 0; store < arraysize(level_cells); store++) {
        map_cell_store_destroy(level_cells[store]);
        level_cells[store] = NULL;
    }
    cells = saved_cells;
    current_level_index = saved_level_index;
    map_width = saved_width;
    map_height = saved_height;
    map_cache_origin_x = saved_origin_x;
    map_cache_origin_y = saved_origin_y;
    map_level_mask = saved_level_mask;
    memcpy(level_lighting_revision, saved_revisions, sizeof(level_lighting_revision));
    map_cell_next_painter_identity = saved_next_painter_identity;
    map_cell_allocation_count = saved_allocation_count;
    map_cell_allocation_bytes = saved_allocation_bytes;
    map_cell_retained_bytes = saved_retained_bytes;
    map_cell_peak_retained_bytes = saved_peak_retained_bytes;
    return success;
}

bool widget_map_lighting_diagnostic_test(void) {
    for (size_t level = 0; level < arraysize(level_cells); level++) {
        if (level_cells[level] != NULL) {
            return false;
        }
    }

    int saved_width = map_width;
    int saved_height = map_height;
    int saved_origin_x = map_cache_origin_x;
    int saved_origin_y = map_cache_origin_y;
    size_t saved_level_index = current_level_index;
    uint16_t saved_level_mask = map_level_mask;
    map_cell_store_t *saved_cells = cells;
    uint64_t saved_allocation_count = map_cell_allocation_count;
    uint64_t saved_allocation_bytes = map_cell_allocation_bytes;
    uint64_t saved_retained_bytes = map_cell_retained_bytes;
    uint64_t saved_peak_retained_bytes = map_cell_peak_retained_bytes;
    uint64_t saved_next_painter_identity = map_cell_next_painter_identity;
    uint64_t saved_revisions[MAP2_LEVELS];
    memcpy(saved_revisions, level_lighting_revision, sizeof(saved_revisions));
    uint64_t saved_temporal_bucket = map_temporal_lighting_bucket;

    map_width = 17;
    map_height = 17;
    map_cache_origin_x = 0;
    map_cache_origin_y = 0;
    current_level_index = MAP2_DEPTH_INDEX(0);
    map_level_mask = UINT16_C(1) << current_level_index;
    bool success = map_select_level(0, true);
    success = success && map_select_level(1, true);
    map_level_mask |= UINT16_C(1) << MAP2_DEPTH_INDEX(1);

    struct diagnostic_fixture {
        const char *name;
        int x;
        int y;
        uint16_t scalar;
        uint16_t rgb[3];
        bool fog;
    } fixtures[] = {
        {"day", 8, 8, 2048, {2048, 2048, 2048}, false},
        {"local-falloff", 9, 8, 256, {256, 256, 256}, false},
        {"dark-night", 0, 0, 0, {0, 0, 0}, false},
        {"moonlit", 8, 9, 128, {64, 96, 128}, false},
        {"moonless", 1, 0, 32, {32, 32, 32}, false},
        {"indoor", 2, 2, 768, {768, 768, 768}, false},
        {"peak", 7, 7, INT16_MAX, {INT16_MAX, INT16_MAX, INT16_MAX}, false},
        {"fog-boundary", 16, 16, 512, {512, 512, 512}, true},
    };
    uint16_t fixture_rgb[NUM_SUB_LAYERS][3] = {{0}};
    if (success) {
        map_select_level(0, true);
        for (size_t index = 0; index < arraysize(fixtures); index++) {
            map_set_light_radiance(fixtures[index].x, fixtures[index].y, 0, fixtures[index].scalar);
            memset(fixture_rgb, 0, sizeof(fixture_rgb));
            memcpy(fixture_rgb[0], fixtures[index].rgb, sizeof(fixtures[index].rgb));
            map_set_light_rgb_radiance(fixtures[index].x, fixtures[index].y, 1, fixture_rgb);
            if (fixtures[index].fog) {
                map_cell_t *fog_cell =
                    MAP_CELL_GET_MIDDLE_MUTABLE(fixtures[index].x, fixtures[index].y);
                map_cell_layer_record(fog_cell, GET_MAP_LAYER(LAYER_FLOOR, 0), true)->face = 1;
                map_set_fow(fixtures[index].x, fixtures[index].y, true);
            }
        }

        success = success &&
                  map_lighting_diagnostic_get(0, 8, 8, 0, false, &(map_lighting_diagnostic_t){0});
    }

    map_lighting_diagnostic_t diagnostic;
    for (size_t index = 0; success && index < arraysize(fixtures); index++) {
        if (fixtures[index].fog) {
            continue;
        }
        bool fixture_received = map_lighting_diagnostic_get(0,
                                                            fixtures[index].x,
                                                            fixtures[index].y,
                                                            0,
                                                            false,
                                                            &diagnostic);
        success = fixture_received && diagnostic.received &&
                  diagnostic.received_scalar == fixtures[index].scalar;
    }
    /* A negative signed base is reported as the value composition uses. */
    map_set_light_radiance(8, 8, 0, (uint16_t)map_protocol_signed_radiance_encode(-160));
    success = success && map_lighting_diagnostic_get(0, 8, 8, 0, false, &diagnostic) &&
              diagnostic.received_scalar == -256;
    map_set_light_radiance(8, 8, 0, 2048);
    bool got = success && map_lighting_diagnostic_get(0, 8, 8, 0, false, &diagnostic);
    success = success && got && diagnostic.visible && !diagnostic.fogged && diagnostic.received &&
              diagnostic.working_available && diagnostic.received_scalar == 2048 &&
              diagnostic.received_rgb_explicit && !diagnostic.interpolated &&
              !diagnostic.borrowed && diagnostic.presentation_available &&
              diagnostic.presentation_brightness ==
                  lighting_radiance_to_level(diagnostic.working_scalar) &&
              diagnostic.presentation_rgb[0] == diagnostic.presentation_brightness &&
              diagnostic.presentation_rgb[1] == diagnostic.presentation_brightness &&
              diagnostic.presentation_rgb[2] == diagnostic.presentation_brightness;

    got = success && map_lighting_diagnostic_get(0, 8, 9, 0, true, &diagnostic);
    success = success && got && diagnostic.smooth_lighting && diagnostic.working_available &&
              diagnostic.presentation_available &&
              diagnostic.presentation_rgb[0] < diagnostic.presentation_rgb[2];

    got = success && map_lighting_diagnostic_get(0, 0, 0, 0, false, &diagnostic);
    success = success && got && diagnostic.received && diagnostic.working_available &&
              (diagnostic.reasons & MAP_LIGHTING_DIAGNOSTIC_REASON_ZERO) != 0 &&
              diagnostic.presentation_brightness == 0;

    got = success && map_lighting_diagnostic_get(0, 0, 16, 0, false, &diagnostic);
    success = success && got && diagnostic.missing && !diagnostic.received &&
              !diagnostic.working_available &&
              (diagnostic.reasons & MAP_LIGHTING_DIAGNOSTIC_REASON_UNAVAILABLE) != 0;

    got = success && map_lighting_diagnostic_get(0, 7, 7, 0, false, &diagnostic);
    /* The brightest signed base is representable without clamping. */
    success = success && got && diagnostic.working_available &&
              (diagnostic.reasons & MAP_LIGHTING_DIAGNOSTIC_REASON_CLAMPED) == 0 &&
              diagnostic.working_scalar >= INT16_MAX;

    got = success && map_lighting_diagnostic_get(0, 16, 16, 0, false, &diagnostic);
    /* Fog no longer revokes light state, so a remembered cell is neither
     * stale nor cleared; with no sample received nothing is available. */
    success = success && got && !diagnostic.visible && diagnostic.fogged && diagnostic.remembered &&
              !diagnostic.stale && !diagnostic.received && !diagnostic.missing &&
              !diagnostic.cleared && !diagnostic.keyframe_valid && !diagnostic.working_available &&
              !diagnostic.presentation_available && diagnostic.received_scalar == 0 &&
              diagnostic.working_scalar == 0;

    success = success &&
              map_light_keyframe_transaction_begin(8, 100, 200, MAP2_LIGHT_KEYFRAME_CONTINUOUS) &&
              !map_lighting_diagnostic_get(0, 8, 8, 0, false, &diagnostic);
    map_light_keyframe_transaction_abort();

    map_select_level(1, true);
    map_set_light_radiance(8, 8, 0, 100);
    uint16_t next_scalar[NUM_SUB_LAYERS] = {300};
    uint16_t next_rgb[NUM_SUB_LAYERS][3] = {{300, 240, 200}};
    map_set_light_keyframe(8,
                           8,
                           7,
                           100,
                           200,
                           MAP2_LIGHT_KEYFRAME_CONTINUOUS,
                           1,
                           next_scalar,
                           1,
                           next_rgb);
    telemetry_game_time_sync(150, 60000);
    got = success && map_lighting_diagnostic_get(1, 8, 8, 0, true, &diagnostic);
    success = success && got && diagnostic.keyframe_valid && diagnostic.next_known &&
              diagnostic.interpolated && diagnostic.working_available &&
              diagnostic.working_scalar == 200 &&
              (diagnostic.reasons & MAP_LIGHTING_DIAGNOSTIC_REASON_REPLACED) != 0;

    const uint32_t all_reasons =
        MAP_LIGHTING_DIAGNOSTIC_REASON_ZERO | MAP_LIGHTING_DIAGNOSTIC_REASON_UNAVAILABLE |
        MAP_LIGHTING_DIAGNOSTIC_REASON_STALE | MAP_LIGHTING_DIAGNOSTIC_REASON_CLAMPED |
        MAP_LIGHTING_DIAGNOSTIC_REASON_REPLACED | MAP_LIGHTING_DIAGNOSTIC_REASON_BORROWED;
    char reason_text[96];
    map_lighting_diagnostic_reason_text(0, reason_text, sizeof(reason_text));
    success = success && strcmp(reason_text, "none") == 0;
    map_lighting_diagnostic_reason_text(all_reasons, reason_text, sizeof(reason_text));
    success =
        success && strstr(reason_text, "zero") != NULL && strstr(reason_text, "borrowed") != NULL;
    map_lighting_diagnostic_reason_text(all_reasons, reason_text, 1);
    map_lighting_diagnostic_reason_text(all_reasons, NULL, sizeof(reason_text));
    success = success &&
              strcmp(map_lighting_diagnostic_reason_name(MAP_LIGHTING_DIAGNOSTIC_REASON_ZERO),
                     "zero") == 0 &&
              strcmp(map_lighting_diagnostic_reason_name(UINT32_C(0)), "unknown") == 0;

    const char *cursor = "  -12 tail";
    int parsed = 0;
    success = success && map_lighting_diagnostic_parse_int(&cursor, -20, 20, &parsed) &&
              parsed == -12 && !map_lighting_diagnostic_at_end(cursor);
    cursor = "   ";
    success = success && !map_lighting_diagnostic_parse_int(&cursor, 0, 20, &parsed) &&
              map_lighting_diagnostic_at_end(cursor);
    cursor = "999999999999999999999999";
    success = success && !map_lighting_diagnostic_parse_int(&cursor, 0, 20, &parsed);
    cursor = "21";
    success = success && !map_lighting_diagnostic_parse_int(&cursor, 0, 20, &parsed);
    cursor = " 7 ";
    success = success && map_lighting_diagnostic_parse_int(&cursor, 0, 20, &parsed) &&
              parsed == 7 && map_lighting_diagnostic_at_end(cursor);

    map_lighting_diagnostic_t glyph = {0};
    glyph.fogged = true;
    glyph.cleared = true;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == 'c';
    glyph.cleared = false;
    glyph.stale = true;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == 's';
    glyph.stale = false;
    glyph.remembered = true;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == 'r';
    glyph.fogged = false;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == '?';
    glyph.working_available = true;
    glyph.presentation_brightness = 0;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == '0';
    glyph.presentation_brightness = 85;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == '1';
    glyph.presentation_brightness = 170;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == '2';
    glyph.presentation_brightness = 171;
    success = success && map_lighting_diagnostic_grid_glyph(&glyph) == '#';

    for (size_t level = 0; level < arraysize(level_cells); level++) {
        map_cell_store_destroy(level_cells[level]);
        level_cells[level] = NULL;
    }
    cells = saved_cells;
    current_level_index = saved_level_index;
    map_width = saved_width;
    map_height = saved_height;
    map_cache_origin_x = saved_origin_x;
    map_cache_origin_y = saved_origin_y;
    map_level_mask = saved_level_mask;
    memcpy(level_lighting_revision, saved_revisions, sizeof(level_lighting_revision));
    map_temporal_lighting_bucket = saved_temporal_bucket;
    map_cell_next_painter_identity = saved_next_painter_identity;
    map_cell_allocation_count = saved_allocation_count;
    map_cell_allocation_bytes = saved_allocation_bytes;
    map_cell_retained_bytes = saved_retained_bytes;
    map_cell_peak_retained_bytes = saved_peak_retained_bytes;
    return success;
}
#endif

/** Project one cell and resolve its light sample for the lighting grid. */
static lighting_vertex_t
map_lighting_vertex(SDL_Surface *surface, const map_render_data_t *data, int x, int y) {
    map_cell_t *cell = MAP_CELL_GET(x, y);
    uint8_t sub_layer = map_lighting_sub_layer(cell);
    int height =
        MAX(0, map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_FLOOR, sub_layer))->height);

    lighting_vertex_t vertex = {
        .x = surface->w / 2 + (x - data->midx) * MAP_TILE_YOFF - (y - data->midy) * MAP_TILE_YOFF,
        .y = surface->h / 2 + (x - data->midx) * MAP_TILE_XOFF + (y - data->midy) * MAP_TILE_XOFF -
             height + data->player_height_offset - data->depth * MAP_LEVEL_PIXEL_HEIGHT -
             map_level_support_height(x, y, data->depth),
    };
    uint16_t rgb[3];
    map_lighting_radiance(x, y, cell, sub_layer, &vertex.scalar, rgb);
    if (cell->fow && map_cell_has_remembered_geometry(cell)) {
        map_visibility_apply_remembered(&vertex.scalar, rgb, map_cell_remembered_progress(cell));
    } else if (data->primary_level && data->depth == 0 && !cell->fow) {
        uint16_t weight = map_visibility_field_weight(x - data->midx, y - data->midy);
        vertex.scalar = map_visibility_add_player_radiance(vertex.scalar, weight);
        for (size_t channel = 0; channel < 3; channel++) {
            rgb[channel] = map_visibility_add_player_radiance(rgb[channel], weight);
        }
    }
    /* Nearest-known light borrowing must not extend a bright field to the
     * clipped wire-window boundary. Feather the completed presentation sample,
     * including the local field and remembered floor, before interpolation. */
    map_visibility_apply_window_fade(x - (data->midx - map_width / 2),
                                     y - (data->midy - map_height / 2),
                                     map_width,
                                     map_height,
                                     &vertex.scalar,
                                     rgb);
    vertex.red = rgb[0];
    vertex.green = rgb[1];
    vertex.blue = rgb[2];
    return vertex;
}

/** Known ground is geometry authority, independent of light and image readiness. */
static bool map_ground_coverage_known(const map_cell_t *cell) {
    uint8_t sub_layer = map_lighting_sub_layer(cell);
    for (int layer = LAYER_FLOOR; layer <= LAYER_FMASK; layer++) {
        const map_cell_layer_record_t *record =
            map_cell_layer_record_read(cell, GET_MAP_LAYER(layer, sub_layer));
        if (record->face != 0 && !record->roof) {
            return true;
        }
    }
    return false;
}

/** Rasterize and composite the interpolated map light field. */
static void
map_draw_lighting(SDL_Surface *surface, map_render_data_t *data, int x, int y, int w, int h) {
    int cache_width = map_width * MAP_FOW_SIZE;
    int cache_height = map_height * MAP_FOW_SIZE;
    int start_x = MAX(0, x - 2);
    int start_y = MAX(0, y - 2);
    int end_x = MIN(cache_width - 1, w + 1);
    int end_y = MIN(cache_height - 1, h + 1);
    HARD_ASSERT(gpu_renderer_ready());
    int vertex_width = end_x - start_x + 1;
    int vertex_height = end_y - start_y + 1;
    lighting_vertex_t *vertices =
        xmalloc((size_t)vertex_width * (size_t)vertex_height * sizeof(*vertices));
    bool *known_ground =
        xmalloc((size_t)vertex_width * (size_t)vertex_height * sizeof(*known_ground));
    for (int vertex_x = start_x; vertex_x <= end_x; vertex_x++) {
        for (int vertex_y = start_y; vertex_y <= end_y; vertex_y++) {
            size_t index =
                (size_t)(vertex_x - start_x) * (size_t)vertex_height + (size_t)(vertex_y - start_y);
            vertices[index] = map_lighting_vertex(surface, data, vertex_x, vertex_y);
            known_ground[index] = map_ground_coverage_known(MAP_CELL_GET(vertex_x, vertex_y));
        }
    }

    for (int cell_x = start_x; cell_x < end_x; cell_x++) {
        for (int cell_y = start_y; cell_y < end_y; cell_y++) {
            int left = surface->w / 2 + (cell_x - data->midx) * MAP_TILE_YOFF -
                       (cell_y + 1 - data->midy) * MAP_TILE_YOFF;
            int right = surface->w / 2 + (cell_x + 1 - data->midx) * MAP_TILE_YOFF -
                        (cell_y - data->midy) * MAP_TILE_YOFF;
            if (right < 0 || left >= surface->w) {
                continue;
            }

            size_t vertex =
                (size_t)(cell_x - start_x) * (size_t)vertex_height + (size_t)(cell_y - start_y);
            lighting_vertex_t quad[4] = {
                vertices[vertex],
                vertices[vertex + (size_t)vertex_height],
                vertices[vertex + (size_t)vertex_height + 1],
                vertices[vertex + 1],
            };
            bool known[4] = {known_ground[vertex],
                             known_ground[vertex + (size_t)vertex_height],
                             known_ground[vertex + (size_t)vertex_height + 1],
                             known_ground[vertex + 1]};
            uint8_t coverage[9];
            map_visibility_ground_coverage(known, coverage);
            gpu_renderer_map_light_quad_coverage((uint8_t)MAP2_DEPTH_INDEX(data->depth),
                                                 quad,
                                                 coverage);
        }
    }
    free(known_ground);
    free(vertices);
}

/** Rebuild only the compact light grid consumed by retained painter commands. */
static void map_draw_retained_lighting(SDL_Surface *surface) {
    if (!map_lighting_is_smooth()) {
        return;
    }

    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        uint16_t bit = UINT16_C(1) << MAP2_DEPTH_INDEX(depth);
        if (!(map_level_mask & bit) || !map_select_level(depth, false) ||
            !lighting_select_level(depth)) {
            continue;
        }

        map_render_data_t data = {
            .world_surface = true,
            .primary_level = depth == 0,
            .depth = depth,
        };
        int x, y, w, h;
        map_setup_render_data(surface, &data, &x, &y, &w, &h);
        uint64_t profile_lighting_started = render_profiler_begin();
        map_draw_lighting(surface, &data, x, y, w, h);
        render_profiler_end(RENDER_PROFILE_LIGHTING, profile_lighting_started);
    }
}

static void map_render_cohort_append(map_render_context_t *context,
                                     const map_visible_tile_t *tile,
                                     int depth,
                                     size_t candidates_first,
                                     size_t commands_first,
                                     size_t annotations_first,
                                     size_t tiles_first) {
    if (!context->capture_candidates) {
        return;
    }
    if (context->cohorts_num == context->cohorts_capacity) {
        context->cohorts_capacity =
            context->cohorts_capacity == 0 ? 256 : context->cohorts_capacity * 2;
        context->cohorts =
            xreallocarray(context->cohorts, context->cohorts_capacity, sizeof(*context->cohorts));
    }
    const map_cell_header_t *header = &cells->headers[map_cache_physical_index(tile->x, tile->y)];
    context->cohorts[context->cohorts_num++] = (map_render_cohort_t){
        .candidates_first = candidates_first,
        .candidates_num = context->candidates_num - candidates_first,
        .commands_first = commands_first,
        .commands_num = context->commands_num - commands_first,
        .annotations_first = annotations_first,
        .annotations_num = context->annotations_num - annotations_first,
        .tiles_first = tiles_first,
        .tiles_num = context->tiles_num - tiles_first,
        .record_identity = tile->cell->painter_identity,
        .cell_generation = header->generation,
        .cell_revision = header->revision,
        .tile_x = tile->x,
        .tile_y = tile->y,
        .depth = (int8_t)depth,
    };
}

/**
 * Draw the map.
 *
 * @param surface
 * Surface to render on.
 */
static void map_draw_level(SDL_Surface *surface,
                           SDL_Surface *ground_surface,
                           int depth,
                           bool primary_level,
                           bool primary_surface,
                           bool objects_only,
                           map_render_context_t *render_context) {
    HARD_ASSERT(surface != NULL);
    HARD_ASSERT(gpu_renderer_ready());
    HARD_ASSERT(ground_surface == NULL);

    map_render_data_t data = {
        .world_surface = true,
        .primary_level = primary_level,
        .depth = depth,
        .render_context = render_context,
    };
    int x, y, w, h;
    map_setup_render_data(surface, &data, &x, &y, &w, &h);
    size_t visible_tiles_num = 0;
    map_visible_tile_t *visible_tiles =
        map_visible_tiles_create(surface, &data, x, y, w, h, &visible_tiles_num);
    data.smooth_lighting = primary_surface && map_lighting_is_smooth();
    if (data.smooth_lighting && !objects_only) {
        data.lightmap_pending = false;
    }

    if (!objects_only) {
        /* Draw floor and fmasks. */
        data.ground_pass = true;
        uint64_t profile_ground_started = render_profiler_begin();
        for (size_t tile_index = 0; tile_index < visible_tiles_num; tile_index++) {
            const map_visible_tile_t *tile = &visible_tiles[tile_index];
            size_t candidates_first = render_context->candidates_num;
            size_t commands_first = render_context->commands_num;
            size_t annotations_first = render_context->annotations_num;
            size_t tiles_first = render_context->tiles_num;
            data.x = tile->x;
            data.y = tile->y;
            data.xpos = tile->xpos;
            data.ypos = tile->ypos;
            data.level_support_height = tile->level_support_height;
            data.cell = tile->cell;
            for (data.layer = LAYER_FLOOR; data.layer <= LAYER_FMASK; data.layer++) {
                if (map_cell_sublayer_record_read(data.cell, 0)->priority &
                    (1 << (data.layer - 1))) {
                    continue;
                }

                data.defer_rendering = true;
                draw_map_object(surface, &data);
                data.defer_rendering = false;
            }
            map_render_cohort_append(render_context,
                                     tile,
                                     depth,
                                     candidates_first,
                                     commands_first,
                                     annotations_first,
                                     tiles_first);
        }
        render_profiler_end(RENDER_PROFILE_MAP_GROUND, profile_ground_started);

        /* The screen-space lightmap is correct for ground geometry. Elevated
         * sprites project over unrelated cells, so light those using the owning
         * tile's level instead of applying the ground field over them. */
        if (data.smooth_lighting) {
            uint64_t profile_lighting_started = render_profiler_begin();
            map_draw_lighting(surface, &data, x, y, w, h);
            render_profiler_end(RENDER_PROFILE_LIGHTING, profile_lighting_started);
            data.lightmap_pending = false;
        }
        data.ground_pass = false;
    }

    uint8_t floor_layer_pl = GET_MAP_LAYER(LAYER_FLOOR, MapData.player_sub_layer);

    /* Now draw everything else. */
    data.defer_rendering = true;
    uint64_t profile_objects_started = render_profiler_begin();
    for (size_t tile_index = 0; tile_index < visible_tiles_num; tile_index++) {
        const map_visible_tile_t *tile = &visible_tiles[tile_index];
        size_t candidates_first = render_context->candidates_num;
        size_t commands_first = render_context->commands_num;
        size_t annotations_first = render_context->annotations_num;
        size_t tiles_first = render_context->tiles_num;
        data.x = tile->x;
        data.y = tile->y;
        data.xpos = tile->xpos;
        data.ypos = tile->ypos;
        data.level_support_height = tile->level_support_height;
        data.cell = tile->cell;

        for (data.layer = LAYER_FLOOR; data.layer <= NUM_LAYERS; data.layer++) {
            for (data.sub_layer = 0; data.sub_layer < NUM_SUB_LAYERS; data.sub_layer++) {
                if (data.sub_layer == 0 &&
                    (data.layer == LAYER_FLOOR || data.layer == LAYER_FMASK)) {
                    continue;
                }

                /* Skip objects on the effect layer with non-zero sub-layer
                 * because they will be rendered later. */
                if (data.layer == LAYER_EFFECT && data.sub_layer != 0) {
                    uint8_t effect_layer = GET_MAP_LAYER(LAYER_EFFECT, data.sub_layer);
                    uint8_t floor_layer = GET_MAP_LAYER(LAYER_FLOOR, MapData.player_sub_layer);
                    if (map_cell_layer_record_read(data.cell, effect_layer)->height >=
                        map_cell_layer_record_read(data.cell, floor_layer)->height) {
                        continue;
                    }
                }

                if (map_cell_sublayer_record_read(data.cell, data.sub_layer)->priority &
                    (1 << (data.layer - 1))) {
                    continue;
                }

                draw_map_object(surface, &data);
            }
        }

        for (data.sub_layer = 0; data.sub_layer < NUM_SUB_LAYERS; data.sub_layer++) {
            uint8_t map_layer = GET_MAP_LAYER(LAYER_FLOOR, data.sub_layer);
            if (map_cell_layer_record_read(data.cell, map_layer)->height >
                map_cell_layer_record_read(data.cell, floor_layer_pl)->height) {
                continue;
            }

            for (data.layer = LAYER_FLOOR; data.layer <= NUM_LAYERS; data.layer++) {
                if (!(map_cell_sublayer_record_read(data.cell, data.sub_layer)->priority &
                      (1 << (data.layer - 1)))) {
                    continue;
                }

                if (data.layer == LAYER_EFFECT && data.sub_layer != 0) {
                    map_layer = GET_MAP_LAYER(LAYER_EFFECT, data.sub_layer);
                    if (map_cell_layer_record_read(data.cell, map_layer)->height >=
                        map_cell_layer_record_read(data.cell, floor_layer_pl)->height) {
                        continue;
                    }
                }

                draw_map_object(surface, &data);
            }
        }

        for (data.layer = LAYER_FLOOR; data.layer <= NUM_LAYERS; data.layer++) {
            if (!(map_cell_sublayer_record_read(data.cell, 0)->priority &
                  (1 << (data.layer - 1)))) {
                continue;
            }

            draw_map_object(surface, &data);
        }

        data.layer = LAYER_EFFECT;

        for (data.sub_layer = NUM_SUB_LAYERS - 1; data.sub_layer >= 1; data.sub_layer--) {
            if (map_cell_sublayer_record_read(data.cell, data.sub_layer)->priority &
                (1 << (LAYER_EFFECT - 1))) {
                continue;
            }

            uint8_t map_layer = GET_MAP_LAYER(LAYER_EFFECT, data.sub_layer);
            if (map_cell_layer_record_read(data.cell, map_layer)->height <
                map_cell_layer_record_read(data.cell, floor_layer_pl)->height) {
                continue;
            }

            if (data.world_surface && map_should_cull(surface, &data)) {
                continue;
            }

            draw_map_object(surface, &data);
        }

        for (data.sub_layer = 0; data.sub_layer < NUM_SUB_LAYERS; data.sub_layer++) {
            uint8_t map_layer = GET_MAP_LAYER(LAYER_FLOOR, data.sub_layer);
            if (map_cell_layer_record_read(data.cell, map_layer)->height <=
                map_cell_layer_record_read(data.cell, floor_layer_pl)->height) {
                continue;
            }

            for (data.layer = LAYER_FLOOR; data.layer <= NUM_LAYERS; data.layer++) {
                if (!(map_cell_sublayer_record_read(data.cell, data.sub_layer)->priority &
                      (1 << (data.layer - 1)))) {
                    continue;
                }

                draw_map_object(surface, &data);
            }
        }

        data.layer = LAYER_EFFECT;

        for (data.sub_layer = NUM_SUB_LAYERS - 1; data.sub_layer >= 1; data.sub_layer--) {
            uint8_t map_layer = GET_MAP_LAYER(LAYER_EFFECT, data.sub_layer);
            if (map_cell_layer_record_read(data.cell, map_layer)->height <
                map_cell_layer_record_read(data.cell, floor_layer_pl)->height) {
                continue;
            }

            uint8_t map_layer2 = GET_MAP_LAYER(LAYER_FLOOR, data.sub_layer - 1);
            if (map_cell_layer_record_read(data.cell, map_layer)->height <=
                map_cell_layer_record_read(data.cell, map_layer2)->height) {
                continue;
            }

            map_layer2 = GET_MAP_LAYER(LAYER_EFFECT, data.sub_layer - 1);
            if (map_cell_layer_record_read(data.cell, map_layer)->height <=
                map_cell_layer_record_read(data.cell, map_layer2)->height) {
                continue;
            }

            if (data.world_surface && map_should_cull(surface, &data)) {
                continue;
            }

            draw_map_object(surface, &data);
        }

        if (map_cell_sublayer_record_read(data.cell, 0)->priority & (1 << (LAYER_WALL - 1)) &&
            map_cell_layer_record_read(data.cell, GET_MAP_LAYER(LAYER_WALL, 0))->height > 0) {
            data.layer = LAYER_WALL;
            data.sub_layer = 0;
            draw_map_object(surface, &data);
        }
        map_render_cohort_append(render_context,
                                 tile,
                                 depth,
                                 candidates_first,
                                 commands_first,
                                 annotations_first,
                                 tiles_first);
    }

    /* Preserve the legacy living cue on secondary destinations such as the
     * dynamic minimap. The primary map uses the identity-specific final
     * outline instead. */
    if (primary_level && !primary_surface) {
        for (size_t tile_index = 0; tile_index < visible_tiles_num; tile_index++) {
            const map_visible_tile_t *tile = &visible_tiles[tile_index];
            data.x = tile->x;
            data.y = tile->y;
            data.xpos = tile->xpos;
            data.ypos = tile->ypos;
            data.level_support_height = tile->level_support_height;
            data.cell = tile->cell;

            for (data.sub_layer = NUM_SUB_LAYERS - 1; data.sub_layer >= 1; data.sub_layer--) {
                uint8_t map_layer = GET_MAP_LAYER(LAYER_EFFECT, data.sub_layer);
                if (map_cell_layer_record_read(data.cell, map_layer)->height != 0 &&
                    map_cell_layer_record_read(data.cell, map_layer)->face != 0) {
                    data.cell = NULL;
                    break;
                }
            }

            if (data.cell == NULL) {
                continue;
            }

            data.layer = LAYER_LIVING;
            data.alpha_forced = 100;

            for (data.sub_layer = 0; data.sub_layer < NUM_SUB_LAYERS; data.sub_layer++) {
                draw_map_object(surface, &data);
            }
        }
    }

    render_profiler_end(RENDER_PROFILE_MAP_OBJECTS, profile_objects_started);
    free(visible_tiles);

#undef CALCULATE_POSITIONS
}

/** Sort projected map sprites back-to-front across every physical level. */
static int map_render_command_compare(const void *left_ptr, const void *right_ptr) {
    const map_render_command_t *left = left_ptr;
    const map_render_command_t *right = right_ptr;

    if (left->sort_y != right->sort_y) {
        return left->sort_y < right->sort_y ? -1 : 1;
    }

    if (left->sort_x != right->sort_x) {
        return left->sort_x < right->sort_x ? -1 : 1;
    }

    if (left->sequence != right->sequence) {
        return left->sequence < right->sequence ? -1 : 1;
    }

    return 0;
}

/** Return whether two projected, non-empty sprite bounds overlap. */
static bool map_render_command_overlaps(const map_render_command_t *left,
                                        const map_render_command_t *right) {
    return left->bounds_x < right->bounds_x + right->bounds_w &&
           right->bounds_x < left->bounds_x + left->bounds_w &&
           left->bounds_y < right->bounds_y + right->bounds_h &&
           right->bounds_y < left->bounds_y + left->bounds_h;
}

/** Return whether a later sprite hides the requested share of another sprite. */
static bool map_render_command_covers(const map_render_command_t *covered_command,
                                      const map_render_command_t *occluder,
                                      bool substantial) {
    if (!map_render_command_overlaps(covered_command, occluder)) {
        return false;
    }

    /* Rotated/zoomed sprites are uncommon structural geometry. Their projected
     * bounds remain the safe fallback because mapping a transformed source
     * pixel back exactly would duplicate the rotozoom implementation. */
    if (covered_command->transformed || occluder->transformed) {
        return true;
    }

    bool covered_command_locked = false;
    bool occluder_locked = false;
    if (SDL_MUSTLOCK(covered_command->source)) {
        if (!SDL_LockSurface(covered_command->source)) {
            return false;
        }
        covered_command_locked = true;
    }
    if (occluder->source != covered_command->source && SDL_MUSTLOCK(occluder->source)) {
        if (!SDL_LockSurface(occluder->source)) {
            if (covered_command_locked) {
                SDL_UnlockSurface(covered_command->source);
            }
            return false;
        }
        occluder_locked = true;
    }

    size_t visible_pixels = 0;
    for (int y = 0; y < covered_command->source->h; y++) {
        for (int x = 0; x < covered_command->source->w; x++) {
            visible_pixels += surface_pixel_visible(covered_command->source, x, y);
        }
    }

    bool covered = false;
    int covered_copies = covered_command->draw_double ? 2 : 1;
    int occluder_copies = occluder->draw_double ? 2 : 1;
    for (int covered_copy = 0; covered_copy < covered_copies && !covered; covered_copy++) {
        int covered_y = covered_command->y - covered_copy * 22;
        for (int occluder_copy = 0; occluder_copy < occluder_copies && !covered; occluder_copy++) {
            int occluder_y = occluder->y - occluder_copy * 22;
            int x_start = MAX(covered_command->x, occluder->x);
            int x_end = MIN(covered_command->x + covered_command->source->w,
                            occluder->x + occluder->source->w);
            int y_start = MAX(covered_y, occluder_y);
            int y_end =
                MIN(covered_y + covered_command->source->h, occluder_y + occluder->source->h);
            size_t covered_pixels = 0;

            for (int y = y_start; y < y_end && !covered; y++) {
                for (int x = x_start; x < x_end; x++) {
                    if (!surface_pixel_visible(covered_command->source,
                                               x - covered_command->x,
                                               y - covered_y) ||
                        !surface_pixel_visible(occluder->source, x - occluder->x, y - occluder_y)) {
                        continue;
                    }

                    covered_pixels++;
                    if ((!substantial && covered_pixels != 0) ||
                        (substantial && covered_pixels * 2 >= visible_pixels)) {
                        covered = true;
                        break;
                    }
                }
            }
        }
    }

    if (occluder_locked) {
        SDL_UnlockSurface(occluder->source);
    }
    if (covered_command_locked) {
        SDL_UnlockSurface(covered_command->source);
    }
    return covered;
}

/** Mark nearby doors that are actually covered in the final painter order. */
static void map_render_commands_find_door_hints(map_render_context_t *context) {
    int player_x = map_width * MAP_FOW_SIZE / 2;
    int player_y = map_height * MAP_FOW_SIZE / 2;

    for (size_t door_index = 0; door_index < context->commands_num; door_index++) {
        map_render_command_t *door = &context->commands[door_index];
        if (!door->door || door->depth != 0) {
            continue;
        }

        int distance_x = door->tile_x - player_x;
        int distance_y = door->tile_y - player_y;
        if (distance_x * distance_x + distance_y * distance_y >
            DOOR_HINT_RADIUS * DOOR_HINT_RADIUS) {
            continue;
        }

        /* Only later commands can cover this door in the final painter order.
         * The queue contains every linked physical level, so upper walls and
         * roofs are handled without directional or per-level special cases. */
        for (size_t occluder_index = door_index + 1; occluder_index < context->commands_num;
             occluder_index++) {
            map_render_command_t *occluder = &context->commands[occluder_index];
            if (occluder->object_layer != LAYER_WALL || occluder->door ||
                (occluder->effects.alpha != 0 && occluder->effects.alpha < 128) ||
                !map_render_command_covers(door, occluder, true)) {
                continue;
            }

            door->door_hint = true;
            break;
        }
    }
}

/** Return the geometry-only transformed surface used by the final painter. */
static SDL_Surface *map_render_command_geometry(const map_render_command_t *command) {
    if (!command->transformed) {
        return command->source;
    }

    sprite_effects_t effects = {
        .zoom_x = command->effects.zoom_x,
        .zoom_y = command->effects.zoom_y,
        .rotate = command->effects.rotate,
    };
    return sprite_effects_create(command->source, &effects);
}

/** Add living pixels hidden by one structural sprite to its occlusion mask. */
static bool map_render_command_mask_occlusion(map_render_command_t *living,
                                              SDL_Surface *living_geometry,
                                              const map_render_command_t *occluder) {
    SDL_Surface *occluder_geometry = map_render_command_geometry(occluder);
    if (occluder_geometry == NULL) {
        return false;
    }

    bool living_locked = false;
    bool occluder_locked = false;
    bool mask_locked = false;
    bool added = false;
    if (SDL_MUSTLOCK(living_geometry)) {
        if (!SDL_LockSurface(living_geometry)) {
            goto done;
        }
        living_locked = true;
    }
    if (occluder_geometry != living_geometry && SDL_MUSTLOCK(occluder_geometry)) {
        if (!SDL_LockSurface(occluder_geometry)) {
            goto done;
        }
        occluder_locked = true;
    }
    if (SDL_MUSTLOCK(living->living_occlusion_mask)) {
        if (!SDL_LockSurface(living->living_occlusion_mask)) {
            goto done;
        }
        mask_locked = true;
    }

    Uint32 visible =
        pixel_format_map_rgba(living->living_occlusion_mask->format, 255, 255, 255, 255);
    int living_copies = living->draw_double ? 2 : 1;
    int occluder_copies = occluder->draw_double ? 2 : 1;
    int mask_y = living->y - (living_copies - 1) * 22;
    for (int living_copy = 0; living_copy < living_copies; living_copy++) {
        int living_y = living->y - living_copy * 22;
        for (int occluder_copy = 0; occluder_copy < occluder_copies; occluder_copy++) {
            int occluder_y = occluder->y - occluder_copy * 22;
            int x_start = MAX(living->x, occluder->x);
            int x_end = MIN(living->x + living_geometry->w, occluder->x + occluder_geometry->w);
            int y_start = MAX(living_y, occluder_y);
            int y_end = MIN(living_y + living_geometry->h, occluder_y + occluder_geometry->h);

            for (int y = y_start; y < y_end; y++) {
                for (int x = x_start; x < x_end; x++) {
                    int source_x = x - living->x;
                    int source_y = y - living_y;
                    if (!surface_pixel_visible(living_geometry, source_x, source_y) ||
                        !surface_pixel_visible(occluder_geometry,
                                               x - occluder->x,
                                               y - occluder_y)) {
                        continue;
                    }

                    putpixel(living->living_occlusion_mask, source_x, y - mask_y, visible);
                    added = true;
                }
            }
        }
    }

done:
    if (mask_locked) {
        SDL_UnlockSurface(living->living_occlusion_mask);
    }
    if (occluder_locked) {
        SDL_UnlockSurface(occluder_geometry);
    }
    if (living_locked) {
        SDL_UnlockSurface(living_geometry);
    }
    if (occluder_geometry != occluder->source) {
        SDL_DestroySurface(occluder_geometry);
    }
    return added;
}

/** Return whether structural geometry can hide pixels of a living actor. */
static bool map_render_command_is_living_occluder(const map_render_command_t *living,
                                                  const map_render_command_t *occluder) {
    return occluder->object_layer == LAYER_WALL &&
           !(BIT_QUERY(occluder->effects.flags, SPRITE_FLAG_DARK) &&
             occluder->effects.dark_level == DARK_LEVELS) &&
           (occluder->effects.alpha == 0 || occluder->effects.alpha >= 128) &&
           map_render_command_overlaps(living, occluder);
}

/** Record each living actor's pixels hidden by later structural geometry. */
static void map_render_commands_find_living_occlusion(map_render_context_t *context) {
    for (size_t living_index = 0; living_index < context->commands_num; living_index++) {
        map_render_command_t *living = &context->commands[living_index];
        if (living->object_layer != LAYER_LIVING || living->fogged ||
            (BIT_QUERY(living->effects.flags, SPRITE_FLAG_DARK) &&
             living->effects.dark_level == DARK_LEVELS)) {
            continue;
        }

        size_t occluder_index = living_index + 1;
        while (occluder_index < context->commands_num &&
               !map_render_command_is_living_occluder(living, &context->commands[occluder_index])) {
            occluder_index++;
        }
        if (occluder_index == context->commands_num) {
            continue;
        }

        SDL_Surface *living_geometry = map_render_command_geometry(living);
        if (living_geometry == NULL) {
            continue;
        }
        living->living_occlusion_mask =
            SDL_CreateSurface(living_geometry->w,
                              living_geometry->h + (living->draw_double ? 22 : 0),
                              FormatHolder->format);
        Uint32 transparent =
            living->living_occlusion_mask != NULL
                ? pixel_format_map_rgba(living->living_occlusion_mask->format, 0, 0, 0, 0)
                : 0;
        if (living->living_occlusion_mask == NULL ||
            !surface_fill_rect(living->living_occlusion_mask, NULL, transparent)) {
            SDL_DestroySurface(living->living_occlusion_mask);
            living->living_occlusion_mask = NULL;
            if (living_geometry != living->source) {
                SDL_DestroySurface(living_geometry);
            }
            continue;
        }

        bool living_occluded = false;
        for (; occluder_index < context->commands_num; occluder_index++) {
            const map_render_command_t *occluder = &context->commands[occluder_index];
            if (!map_render_command_is_living_occluder(living, occluder)) {
                continue;
            }

            living_occluded |= map_render_command_mask_occlusion(living, living_geometry, occluder);
        }

        if (living_geometry != living->source) {
            SDL_DestroySurface(living_geometry);
        }
        if (!living_occluded) {
            SDL_DestroySurface(living->living_occlusion_mask);
            living->living_occlusion_mask = NULL;
        }
    }
}

/** Return whether a command affects a living silhouette cache result. */
static bool map_living_outline_command(const map_render_command_t *command) {
    return command->object_layer == LAYER_LIVING || command->object_layer == LAYER_WALL;
}

/** Capture the exact command fields used by occlusion geometry and selection. */
static map_living_outline_key_t map_living_outline_key(const map_render_command_t *command) {
    return (map_living_outline_key_t){
        .source = command->source,
        .source_generation = gpu_renderer_surface_generation(command->source),
        .x = command->x,
        .y = command->y,
        .flags = command->effects.flags,
        .stretch = command->effects.stretch,
        .zoom_x = command->effects.zoom_x,
        .zoom_y = command->effects.zoom_y,
        .rotate = command->effects.rotate,
        .dark_level = command->effects.dark_level,
        .alpha = command->effects.alpha,
        .object_layer = command->object_layer,
        .draw_double = command->draw_double,
        .local_player = command->local_player,
        .fogged = command->fogged,
    };
}

/** Compare cache keys field-by-field without depending on structure padding. */
static bool map_living_outline_key_equal(const map_living_outline_key_t *left,
                                         const map_living_outline_key_t *right) {
    return left->source == right->source && left->source_generation == right->source_generation &&
           left->x == right->x && left->y == right->y && left->flags == right->flags &&
           left->stretch == right->stretch && left->zoom_x == right->zoom_x &&
           left->zoom_y == right->zoom_y && left->rotate == right->rotate &&
           left->dark_level == right->dark_level && left->alpha == right->alpha &&
           left->object_layer == right->object_layer && left->draw_double == right->draw_double &&
           left->local_player == right->local_player && left->fogged == right->fogged;
}

/** Release retained silhouettes and their complete geometry identity. */
static void map_living_outline_cache_clear(map_living_outline_cache_t *cache) {
    for (size_t i = 0; i < cache->outlines_num; i++) {
        SDL_DestroySurface(cache->outlines[i].surface);
    }
    free(cache->outlines);
    free(cache->keys);
    memset(cache, 0, sizeof(*cache));
}

/** Collect the ordered cohort whose geometry determines all living masks. */
static map_living_outline_key_t *map_living_outline_keys_create(const map_render_context_t *context,
                                                                size_t *keys_num) {
    size_t count = 0;
    for (size_t i = 0; i < context->commands_num; i++) {
        count += map_living_outline_command(&context->commands[i]);
    }
    map_living_outline_key_t *keys = count == 0 ? NULL : xmallocarray(count, sizeof(*keys));
    size_t output = 0;
    for (size_t i = 0; i < context->commands_num; i++) {
        if (map_living_outline_command(&context->commands[i])) {
            keys[output++] = map_living_outline_key(&context->commands[i]);
        }
    }
    *keys_num = count;
    return keys;
}

/** Return whether retained silhouettes describe this complete painter cohort. */
static bool map_living_outline_cache_matches(const map_living_outline_cache_t *cache,
                                             const map_render_context_t *context) {
    if (!cache->valid) {
        return false;
    }
    size_t keys_num;
    map_living_outline_key_t *keys = map_living_outline_keys_create(context, &keys_num);
    bool matches = keys_num == cache->keys_num;
    for (size_t i = 0; matches && i < keys_num; i++) {
        matches = map_living_outline_key_equal(&keys[i], &cache->keys[i]);
    }
    free(keys);
    return matches;
}

/** Consume newly computed masks into retained final outline surfaces. */
static void map_living_outline_cache_build(map_living_outline_cache_t *cache,
                                           map_render_context_t *context) {
    map_living_outline_cache_clear(cache);
    cache->keys = map_living_outline_keys_create(context, &cache->keys_num);
    for (size_t i = 0; i < context->commands_num; i++) {
        map_render_command_t *command = &context->commands[i];
        if (command->living_occlusion_mask == NULL) {
            continue;
        }
        SDL_Color color;
        const char *outline_color =
            command->local_player ? MAP_OUTLINE_COLOR : MAP_LIVING_OUTLINE_COLOR;
        SDL_Surface *outline = NULL;
        if (text_color_parse(outline_color, &color)) {
            outline = sprite_outline_create(command->living_occlusion_mask, &color);
        }
        SDL_DestroySurface(command->living_occlusion_mask);
        command->living_occlusion_mask = NULL;
        if (outline == NULL) {
            continue;
        }
        cache->outlines =
            xreallocarray(cache->outlines, cache->outlines_num + 1, sizeof(*cache->outlines));
        cache->outlines[cache->outlines_num++] = (map_living_outline_t){
            .surface = outline,
            .x = command->x - SPRITE_GLOW_SIZE,
            .y = command->y - (command->draw_double ? 22 : 0) - SPRITE_GLOW_SIZE,
        };
    }
    cache->valid = true;
}

/** Submit retained living silhouettes after the world painter pass. */
static void map_living_outline_cache_draw(SDL_Surface *surface,
                                          const map_living_outline_cache_t *cache) {
    for (size_t i = 0; i < cache->outlines_num; i++) {
        surface_show(surface,
                     cache->outlines[i].x,
                     cache->outlines[i].y,
                     NULL,
                     cache->outlines[i].surface);
    }
}

/** Return whether a command participates in the visible exit cue. */
static bool map_exit_cue_command(const map_render_command_t *command) {
    return command->exit && command->depth == 0;
}

/** Copy the geometry identity used to reuse grouped exit cues. */
static map_exit_cue_key_t map_exit_cue_key(const map_render_command_t *command) {
    return (map_exit_cue_key_t){
        .tile_x = command->tile_x,
        .tile_y = command->tile_y,
        .x = command->x,
        .y = command->y,
        .elevation = command->elevation,
        .depth = command->depth,
        .zoom_x = command->effects.zoom_x,
        .zoom_y = command->effects.zoom_y,
        .rotate = command->effects.rotate,
        .source = command->source,
        .source_generation = gpu_renderer_surface_generation(command->source),
        .draw_double = command->draw_double,
    };
}

/** Compare two exit cue keys without relying on pointer ordering. */
static int map_exit_cue_key_compare(const void *left_ptr, const void *right_ptr) {
    const map_exit_cue_key_t *left = left_ptr;
    const map_exit_cue_key_t *right = right_ptr;

#define COMPARE_KEY_FIELD(_field)                     \
    if (left->_field != right->_field) {              \
        return left->_field < right->_field ? -1 : 1; \
    }
    COMPARE_KEY_FIELD(tile_x);
    COMPARE_KEY_FIELD(tile_y);
    COMPARE_KEY_FIELD(elevation);
    COMPARE_KEY_FIELD(depth);
    COMPARE_KEY_FIELD(x);
    COMPARE_KEY_FIELD(y);
    COMPARE_KEY_FIELD(zoom_x);
    COMPARE_KEY_FIELD(zoom_y);
    COMPARE_KEY_FIELD(rotate);
    if (left->source != right->source) {
        uintptr_t left_source = (uintptr_t)left->source;
        uintptr_t right_source = (uintptr_t)right->source;
        return left_source < right_source ? -1 : 1;
    }
    COMPARE_KEY_FIELD(source_generation);
    COMPARE_KEY_FIELD(draw_double);
#undef COMPARE_KEY_FIELD
    return 0;
}

/** Compare two already canonicalized exit cue keys. */
static bool map_exit_cue_key_equal(const map_exit_cue_key_t *left,
                                   const map_exit_cue_key_t *right) {
    return map_exit_cue_key_compare(left, right) == 0;
}

/** Release cached grouped cue masks and their geometry identities. */
static void map_exit_cue_cache_clear(map_exit_cue_cache_t *cache) {
    for (size_t i = 0; i < cache->groups_num; i++) {
        SDL_DestroySurface(cache->groups[i].surface);
        free(cache->groups[i].keys);
    }
    free(cache->groups);
    free(cache->keys);
    memset(cache, 0, sizeof(*cache));
}

/** Return whether two visible exits belong to one cardinally connected group. */
static bool map_exit_cue_commands_linked(const map_render_command_t *left,
                                         const map_render_command_t *right) {
    if (!map_exit_cue_command(left) || !map_exit_cue_command(right) ||
        left->elevation != right->elevation || left->depth != right->depth) {
        return false;
    }

    int distance_x = abs(left->tile_x - right->tile_x);
    int distance_y = abs(left->tile_y - right->tile_y);
    return distance_x + distance_y <= 1;
}

/** Collect the sorted identities for all visible depth-zero exit commands. */
static map_exit_cue_key_t *map_exit_cue_keys_create(const map_render_context_t *context,
                                                    size_t *keys_num) {
    size_t count = 0;
    for (size_t i = 0; i < context->commands_num; i++) {
        count += map_exit_cue_command(&context->commands[i]);
    }

    map_exit_cue_key_t *keys = count == 0 ? NULL : xmallocarray(count, sizeof(*keys));
    size_t output = 0;
    for (size_t i = 0; i < context->commands_num; i++) {
        if (map_exit_cue_command(&context->commands[i])) {
            keys[output++] = map_exit_cue_key(&context->commands[i]);
        }
    }
    if (count > 1) {
        qsort(keys, count, sizeof(*keys), map_exit_cue_key_compare);
    }
    *keys_num = count;
    return keys;
}

/** Return whether the cached cue masks still describe this animation frame. */
static bool map_exit_cue_cache_matches(const map_exit_cue_cache_t *cache,
                                       const map_render_context_t *context) {
    if (!cache->valid) {
        return false;
    }

    size_t keys_num;
    map_exit_cue_key_t *keys = map_exit_cue_keys_create(context, &keys_num);
    bool matches = keys_num == cache->keys_num;
    for (size_t i = 0; matches && i < keys_num; i++) {
        matches = map_exit_cue_key_equal(&keys[i], &cache->keys[i]);
    }
    free(keys);
    return matches;
}

/** Copy one transformed sprite silhouette into a shared group mask. */
static bool map_exit_cue_copy_geometry(SDL_Surface *mask,
                                       int32_t mask_x,
                                       int32_t mask_y,
                                       const map_render_command_t *command,
                                       SDL_Surface *geometry) {
    bool geometry_locked = false;
    bool mask_locked = false;
    if (SDL_MUSTLOCK(geometry)) {
        if (!SDL_LockSurface(geometry)) {
            return false;
        }
        geometry_locked = true;
    }
    if (SDL_MUSTLOCK(mask)) {
        if (!SDL_LockSurface(mask)) {
            if (geometry_locked) {
                SDL_UnlockSurface(geometry);
            }
            return false;
        }
        mask_locked = true;
    }

    Uint32 visible = pixel_format_map_rgba(mask->format, 255, 255, 255, 255);
    int copies = command->draw_double ? 2 : 1;
    for (int copy = 0; copy < copies; copy++) {
        int32_t source_y = command->y - copy * 22;
        for (int y = 0; y < geometry->h; y++) {
            for (int x = 0; x < geometry->w; x++) {
                if (surface_pixel_visible(geometry, x, y)) {
                    putpixel(mask, command->x + x - mask_x, source_y + y - mask_y, visible);
                }
            }
        }
    }

    if (mask_locked) {
        SDL_UnlockSurface(mask);
    }
    if (geometry_locked) {
        SDL_UnlockSurface(geometry);
    }
    return true;
}

/** Build one shared alpha mask for a connected exit component. */
static bool map_exit_cue_group_build(map_exit_cue_t *group,
                                     const map_render_context_t *context,
                                     const size_t *indices,
                                     size_t indices_num) {
    SDL_Surface **geometries = xcalloc(indices_num, sizeof(*geometries));
    int32_t minimum_x = INT32_MAX;
    int32_t minimum_y = INT32_MAX;
    int32_t maximum_x = INT32_MIN;
    int32_t maximum_y = INT32_MIN;
    bool success = true;

    for (size_t i = 0; i < indices_num; i++) {
        const map_render_command_t *command = &context->commands[indices[i]];
        geometries[i] = map_render_command_geometry(command);
        if (geometries[i] == NULL) {
            success = false;
            break;
        }
        minimum_x = MIN(minimum_x, command->x);
        minimum_y = MIN(minimum_y, command->y - (command->draw_double ? 22 : 0));
        maximum_x = MAX(maximum_x, command->x + geometries[i]->w);
        maximum_y = MAX(maximum_y, command->y + geometries[i]->h);
    }
    if (!success || minimum_x == INT32_MAX || maximum_x <= minimum_x || maximum_y <= minimum_y) {
        for (size_t i = 0; i < indices_num; i++) {
            if (geometries[i] != NULL && geometries[i] != context->commands[indices[i]].source) {
                SDL_DestroySurface(geometries[i]);
            }
        }
        free(geometries);
        return false;
    }

    SDL_Surface *mask =
        SDL_CreateSurface(maximum_x - minimum_x, maximum_y - minimum_y, FormatHolder->format);
    if (mask == NULL || !surface_set_transparent_black_mutable(mask) ||
        !surface_clear_transparent_black(mask)) {
        SDL_DestroySurface(mask);
        for (size_t i = 0; i < indices_num; i++) {
            if (geometries[i] != NULL && geometries[i] != context->commands[indices[i]].source) {
                SDL_DestroySurface(geometries[i]);
            }
        }
        free(geometries);
        return false;
    }

    for (size_t i = 0; i < indices_num && success; i++) {
        success = map_exit_cue_copy_geometry(mask,
                                             minimum_x,
                                             minimum_y,
                                             &context->commands[indices[i]],
                                             geometries[i]);
    }
    for (size_t i = 0; i < indices_num; i++) {
        if (geometries[i] != context->commands[indices[i]].source) {
            SDL_DestroySurface(geometries[i]);
        }
    }
    free(geometries);
    if (!success) {
        SDL_DestroySurface(mask);
        return false;
    }

    SDL_Color color;
    if (!text_color_parse(MAP_OUTLINE_COLOR, &color)) {
        SDL_DestroySurface(mask);
        return false;
    }
    group->surface = sprite_outline_create(mask, &color);
    SDL_DestroySurface(mask);
    if (group->surface == NULL) {
        return false;
    }
    group->x = minimum_x;
    group->y = minimum_y;
    group->keys_num = indices_num;
    group->keys = xmallocarray(indices_num, sizeof(*group->keys));
    for (size_t i = 0; i < indices_num; i++) {
        group->keys[i] = map_exit_cue_key(&context->commands[indices[i]]);
    }
    if (indices_num > 1) {
        qsort(group->keys, indices_num, sizeof(*group->keys), map_exit_cue_key_compare);
    }
    return true;
}

/** Build grouped exit masks from the current sorted painter commands. */
static bool map_exit_cue_cache_build(map_exit_cue_cache_t *cache,
                                     const map_render_context_t *context) {
    map_exit_cue_cache_clear(cache);
    cache->keys = map_exit_cue_keys_create(context, &cache->keys_num);

    bool *assigned = xcalloc(context->commands_num, sizeof(*assigned));
    for (size_t start = 0; start < context->commands_num; start++) {
        if (assigned[start] || !map_exit_cue_command(&context->commands[start])) {
            continue;
        }

        size_t indices_num = 1;
        size_t indices_capacity = 8;
        size_t *indices = xmallocarray(indices_capacity, sizeof(*indices));
        indices[0] = start;
        assigned[start] = true;
        for (size_t member = 0; member < indices_num; member++) {
            for (size_t candidate = 0; candidate < context->commands_num; candidate++) {
                if (assigned[candidate] ||
                    !map_exit_cue_commands_linked(&context->commands[indices[member]],
                                                  &context->commands[candidate])) {
                    continue;
                }
                if (indices_num == indices_capacity) {
                    indices_capacity *= 2;
                    indices = xreallocarray(indices, indices_capacity, sizeof(*indices));
                }
                indices[indices_num++] = candidate;
                assigned[candidate] = true;
            }
        }

        map_exit_cue_t group = {0};
        bool success = map_exit_cue_group_build(&group, context, indices, indices_num);
        free(indices);
        if (!success) {
            free(assigned);
            map_exit_cue_cache_clear(cache);
            return false;
        }
        cache->groups = xreallocarray(cache->groups, cache->groups_num + 1, sizeof(*cache->groups));
        cache->groups[cache->groups_num++] = group;
    }
    free(assigned);
    cache->valid = true;
    return true;
}

/** Draw all cached grouped exit perimeters after the world painter pass. */
static void map_exit_cue_cache_draw(SDL_Surface *surface, const map_exit_cue_cache_t *cache) {
    for (size_t i = 0; i < cache->groups_num; i++) {
        surface_show(surface,
                     cache->groups[i].x - SPRITE_GLOW_SIZE,
                     cache->groups[i].y - SPRITE_GLOW_SIZE,
                     NULL,
                     cache->groups[i].surface);
    }
}

/** Preserve the old single-sprite cue as an allocation-failure fallback. */
static void map_render_command_draw_exit(SDL_Surface *surface,
                                         const map_render_command_t *command) {
    sprite_effects_t effects = {0};
    effects.zoom_x = command->effects.zoom_x;
    effects.zoom_y = command->effects.zoom_y;
    effects.rotate = command->effects.rotate;
    snprintf((effects.outline), sizeof((effects.outline)), "%s", MAP_OUTLINE_COLOR);
    surface_show_effects(surface, command->x, command->y, NULL, command->source, &effects);
    if (command->draw_double) {
        surface_show_effects(surface, command->x, command->y - 22, NULL, command->source, &effects);
    }
}

/** Paint all projected sprites in one isometric order. */
static void map_render_commands(SDL_Surface *surface,
                                map_render_context_t *context,
                                bool primary_surface,
                                map_exit_cue_cache_t *exit_cues) {
    HARD_ASSERT(surface == NULL);
    uint64_t profile_paint_started = render_profiler_begin();
    uint64_t profile_sort_started = render_profiler_begin();
    map_render_context_sort(context);
    render_profiler_end(RENDER_PROFILE_MAP_COMMAND_SORT, profile_sort_started);

    if (primary_surface) {
        uint64_t profile_hint_started = render_profiler_begin();
        map_render_commands_find_door_hints(context);
        render_profiler_end(RENDER_PROFILE_MAP_HINT_REPLAY, profile_hint_started);
        if (!map_living_outline_cache_matches(&map_animation_living_outlines, context)) {
            uint64_t profile_occlusion_started = render_profiler_begin();
            map_render_commands_find_living_occlusion(context);
            map_living_outline_cache_build(&map_animation_living_outlines, context);
            render_profiler_end(RENDER_PROFILE_MAP_LIVING_OCCLUSION, profile_occlusion_started);
        }
    }

    bool grouped_exit_cues = false;
    if (primary_surface && exit_cues != NULL) {
        if (!map_exit_cue_cache_matches(exit_cues, context)) {
            grouped_exit_cues = map_exit_cue_cache_build(exit_cues, context);
        } else {
            grouped_exit_cues = true;
        }
    }

    uint64_t profile_effects_started = render_profiler_begin();
    int selected_depth = MAP2_MAX_DEPTH + 1;
    for (size_t i = 0; i < context->commands_num; i++) {
        map_render_command_t *command = &context->commands[i];
        if (selected_depth != command->depth) {
            SOFT_ASSERT(lighting_select_level(command->depth),
                        "Could not select lighting context for depth %d",
                        command->depth);
            selected_depth = command->depth;
        }

        if (primary_surface && command->presentation_stale) {
            uint8_t alpha = command->effects.alpha != 0 ? command->effects.alpha : UINT8_MAX;
            for (uint32_t variant = 0; variant <= (uint32_t)command->draw_double; variant++) {
                if (!gpu_renderer_map_replay_presentation(command->record_identity,
                                                          ((uint32_t)command->record_layer << 2U) |
                                                              variant,
                                                          command->presentation_token,
                                                          command->presentation_x,
                                                          command->presentation_y,
                                                          alpha,
                                                          command->presentation_start_alpha)) {
                    return;
                }
            }
            continue;
        }

        bool scene_lit = BIT_QUERY(command->effects.flags, SPRITE_FLAG_SMOOTH_DARK) ||
                         BIT_QUERY(command->effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE);
        bool projected_light = BIT_QUERY(command->effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE);
        gpu_renderer_map_set_owner(scene_lit ? (uint8_t)MAP2_DEPTH_INDEX(command->depth)
                                             : GPU_RENDERER_OWNER_UNLIT,
                                   command->effects.smooth_dark_y,
                                   projected_light);
        gpu_renderer_map_set_ground_coverage(projected_light && command->ground_coverage);
        gpu_renderer_map_set_instance_identity(command->record_identity,
                                               (uint32_t)command->record_layer << 2U);
        gpu_renderer_map_set_presentation(primary_surface ? command->presentation_token : 0,
                                          command->source,
                                          command->presentation_x,
                                          command->presentation_y);
        surface_show_effects(surface,
                             command->x,
                             command->y,
                             NULL,
                             command->source,
                             &command->effects);
        if (command->draw_double) {
            gpu_renderer_map_set_instance_identity(command->record_identity,
                                                   ((uint32_t)command->record_layer << 2U) | 1U);
            gpu_renderer_map_set_presentation(primary_surface ? command->presentation_token : 0,
                                              command->source,
                                              command->presentation_x,
                                              command->presentation_y);
            surface_show_effects(surface,
                                 command->x,
                                 command->y - 22,
                                 NULL,
                                 command->source,
                                 &command->effects);
        }
    }
    render_profiler_end(RENDER_PROFILE_MAP_SPRITE_EFFECTS, profile_effects_started);

    gpu_renderer_map_set_owner(GPU_RENDERER_OWNER_UNLIT, 0, false);

    if (primary_surface) {
        /* Draw grouped cues after the world painter, matching the legacy
         * per-sprite cue phase so later sprites cannot erase the perimeter. */
        if (grouped_exit_cues) {
            map_exit_cue_cache_draw(surface, exit_cues);
        }
        map_living_outline_cache_draw(surface, &map_animation_living_outlines);

        for (size_t i = 0; i < context->commands_num; i++) {
            map_render_command_t *command = &context->commands[i];
            if (!command->door_hint) {
                continue;
            }

            sprite_effects_t effects = {0};
            if (command->door_hint) {
                effects.zoom_x = command->effects.zoom_x;
                effects.zoom_y = command->effects.zoom_y;
                effects.rotate = command->effects.rotate;
                snprintf((effects.outline), sizeof((effects.outline)), "%s", MAP_OUTLINE_COLOR);
                gpu_renderer_map_set_instance_identity(command->record_identity,
                                                       ((uint32_t)command->record_layer << 2U) |
                                                           2U);
                surface_show_effects(surface,
                                     command->x,
                                     command->y,
                                     NULL,
                                     command->source,
                                     &effects);
                if (command->draw_double) {
                    gpu_renderer_map_set_instance_identity(command->record_identity,
                                                           ((uint32_t)command->record_layer << 2U) |
                                                               3U);
                    surface_show_effects(surface,
                                         command->x,
                                         command->y - 22,
                                         NULL,
                                         command->source,
                                         &effects);
                }
            }
        }

        if (!grouped_exit_cues) {
            for (size_t i = 0; i < context->commands_num; i++) {
                if (map_exit_cue_command(&context->commands[i])) {
                    map_render_command_draw_exit(surface, &context->commands[i]);
                }
            }
        }
    }

    context->commands_num = 0;
    render_profiler_end(RENDER_PROFILE_MAP_PAINT, profile_paint_started);
}

/** Draw map annotations and target UI after the unified world pass. */
static void map_draw_ui(SDL_Surface *surface, map_render_context_t *context) {
    uint64_t profile_ui_started = render_profiler_begin();
    map_draw_annotations(surface, context);

    for (size_t i = 0; i < context->tiles_num; i++) {
        SDL_Rect box = {
            .x = context->tiles[i].x,
            .y = context->tiles[i].y,
            .w = MAP_TILE_POS_XOFF,
            .h = MAP_TILE_POS_YOFF,
        };
        if (surface != NULL) {
            text_show_format(surface,
                             FONT("arial", 9),
                             box.x,
                             box.y,
                             COLOR_WHITE,
                             TEXT_OUTLINE | TEXT_VALIGN_CENTER | TEXT_ALIGN_CENTER,
                             &box,
                             "%d,%d",
                             context->tiles[i].w,
                             context->tiles[i].h);
        } else {
            text_show_format_root(FONT("arial", 9),
                                  box.x,
                                  box.y,
                                  COLOR_WHITE,
                                  TEXT_OUTLINE | TEXT_VALIGN_CENTER | TEXT_ALIGN_CENTER,
                                  &box,
                                  "%d,%d",
                                  context->tiles[i].w,
                                  context->tiles[i].h);
        }
    }
    context->tiles_num = 0;

    if (context->target_cell != NULL && cpl.target_code != 0) {
#ifdef ATRINIK_WIDGET_TESTS
        if (map_ui_test_active) {
            map_ui_test_targets++;
        }
#endif
        const char *hp_color;

        if (cpl.target_hp > 90) {
            hp_color = COLOR_GREEN;
        } else if (cpl.target_hp > 75) {
            hp_color = COLOR_DGOLD;
        } else if (cpl.target_hp > 50) {
            hp_color = COLOR_HGOLD;
        } else if (cpl.target_hp > 25) {
            hp_color = COLOR_YELLOW;
        } else if (cpl.target_hp > 10) {
            hp_color = COLOR_ORANGE;
        } else {
            hp_color = COLOR_RED;
        }

        if (!(setting_get_int(OPT_CAT_MAP, OPT_PLAYER_NAMES) &&
              map_cell_actor_record_read(context->target_cell, context->target_sub_layer)
                      ->name[0] != '\0')) {
            int x = context->target_rect.x + context->target_rect.w / 2 -
                    text_get_width(FONT_SANS9, cpl.target_name, 0) / 2;
            if (surface != NULL) {
                text_show(surface,
                          FONT_SANS9,
                          cpl.target_name,
                          x,
                          context->target_rect.y - 15,
                          cpl.target_color,
                          TEXT_OUTLINE,
                          NULL);
            } else {
                text_show_root(FONT_SANS9,
                               cpl.target_name,
                               x,
                               context->target_rect.y - 15,
                               cpl.target_color,
                               TEXT_OUTLINE,
                               NULL);
            }
        }

        rectangle_create(surface,
                         context->target_rect.x - 2,
                         context->target_rect.y - 2,
                         1,
                         5,
                         hp_color);
        rectangle_create(surface,
                         context->target_rect.x - 2,
                         context->target_rect.y - 2,
                         3,
                         1,
                         hp_color);
        rectangle_create(surface,
                         context->target_rect.x - 2,
                         context->target_rect.y + 2,
                         3,
                         1,
                         hp_color);
        rectangle_create(surface,
                         context->target_rect.x + context->target_rect.w + 1,
                         context->target_rect.y - 2,
                         1,
                         5,
                         hp_color);
        rectangle_create(surface,
                         context->target_rect.x + context->target_rect.w - 1,
                         context->target_rect.y - 2,
                         3,
                         1,
                         hp_color);
        rectangle_create(surface,
                         context->target_rect.x + context->target_rect.w - 1,
                         context->target_rect.y + 2,
                         3,
                         1,
                         hp_color);

        context->target_rect.w =
            context->target_rect.w / 100.0 *
            map_cell_actor_record_read(context->target_cell, context->target_sub_layer)->probe;
        context->target_rect.w = MAX(1, MIN(100, context->target_rect.w));
        rectangle_create(surface,
                         context->target_rect.x,
                         context->target_rect.y,
                         context->target_rect.w,
                         context->target_rect.h,
                         hp_color);
    }

    render_profiler_end(RENDER_PROFILE_MAP_UI, profile_ui_started);
}

/** Projection invariants for one retained primary painter compilation. */
typedef struct map_retained_projection {
    int surface_width;
    int surface_height;
    int map_width;
    int map_height;
    int origin_x;
    int origin_y;
    uint16_t level_mask;
    uint8_t player_sub_layer;
    bool smooth_lighting;
    uint64_t face_content_generation;
    bool valid;
} map_retained_projection_t;

static void map_render_context_copy(map_render_context_t *destination,
                                    const map_render_context_t *source) {
    if (destination->commands_capacity < source->commands_num) {
        destination->commands_capacity = source->commands_num;
        destination->commands = xreallocarray(destination->commands,
                                              destination->commands_capacity,
                                              sizeof(*destination->commands));
    }
    if (destination->annotations_capacity < source->annotations_num) {
        destination->annotations_capacity = source->annotations_num;
        destination->annotations = xreallocarray(destination->annotations,
                                                 destination->annotations_capacity,
                                                 sizeof(*destination->annotations));
    }
    if (destination->tiles_capacity < source->tiles_num) {
        destination->tiles_capacity = source->tiles_num;
        destination->tiles = xreallocarray(destination->tiles,
                                           destination->tiles_capacity,
                                           sizeof(*destination->tiles));
    }
    if (destination->candidates_capacity < source->candidates_num) {
        destination->candidates_capacity = source->candidates_num;
        destination->candidates = xreallocarray(destination->candidates,
                                                destination->candidates_capacity,
                                                sizeof(*destination->candidates));
    }
    if (destination->cohorts_capacity < source->cohorts_num) {
        destination->cohorts_capacity = source->cohorts_num;
        destination->cohorts = xreallocarray(destination->cohorts,
                                             destination->cohorts_capacity,
                                             sizeof(*destination->cohorts));
    }
    if (source->commands_num != 0) {
        memcpy(destination->commands,
               source->commands,
               source->commands_num * sizeof(*destination->commands));
    }
    if (source->annotations_num != 0) {
        memcpy(destination->annotations,
               source->annotations,
               source->annotations_num * sizeof(*destination->annotations));
    }
    if (source->tiles_num != 0) {
        memcpy(destination->tiles, source->tiles, source->tiles_num * sizeof(*destination->tiles));
    }
    if (source->candidates_num != 0) {
        memcpy(destination->candidates,
               source->candidates,
               source->candidates_num * sizeof(*destination->candidates));
    }
    if (source->cohorts_num != 0) {
        memcpy(destination->cohorts,
               source->cohorts,
               source->cohorts_num * sizeof(*destination->cohorts));
    }
    destination->commands_num = source->commands_num;
    destination->annotations_num = source->annotations_num;
    destination->tiles_num = source->tiles_num;
    destination->candidates_num = source->candidates_num;
    destination->cohorts_num = source->cohorts_num;
    destination->next_sequence = source->next_sequence;
    destination->target_cell = source->target_cell;
    destination->target_rect = source->target_rect;
    destination->target_identity = source->target_identity;
    destination->target_generation = source->target_generation;
    destination->target_revision = source->target_revision;
    destination->target_tile_x = source->target_tile_x;
    destination->target_tile_y = source->target_tile_y;
    destination->target_depth = source->target_depth;
    destination->target_sub_layer = source->target_sub_layer;
    destination->commands_sorted = source->commands_sorted;
    destination->capture_candidates = source->capture_candidates;
    destination->benchmark_summary = source->benchmark_summary;
}

/** Resolve a retained cell only while both its sparse slot and revision match. */
static bool map_retained_cell_matches(int depth,
                                      int x,
                                      int y,
                                      uint64_t identity,
                                      uint32_t generation,
                                      uint16_t revision,
                                      map_cell_t **cell_out) {
    if (!map_select_level(depth, false)) {
        return false;
    }
    size_t physical_index = map_cache_physical_index(x, y);
    map_cell_t *cell = MAP_CELL_GET(x, y);
    const map_cell_header_t *header = &cells->headers[physical_index];
    if (cell->painter_identity != identity || header->generation != generation ||
        header->revision != revision) {
        return false;
    }
    if (cell_out != NULL) {
        *cell_out = cell;
    }
    return true;
}

static void map_render_context_ranges_reserve(map_render_context_t *context,
                                              size_t commands,
                                              size_t annotations,
                                              size_t tiles,
                                              size_t candidates,
                                              size_t cohorts) {
    if (context->commands_capacity < commands) {
        context->commands_capacity = commands;
        context->commands = xreallocarray(context->commands, commands, sizeof(*context->commands));
    }
    if (context->annotations_capacity < annotations) {
        context->annotations_capacity = annotations;
        context->annotations =
            xreallocarray(context->annotations, annotations, sizeof(*context->annotations));
    }
    if (context->tiles_capacity < tiles) {
        context->tiles_capacity = tiles;
        context->tiles = xreallocarray(context->tiles, tiles, sizeof(*context->tiles));
    }
    if (context->candidates_capacity < candidates) {
        context->candidates_capacity = candidates;
        context->candidates =
            xreallocarray(context->candidates, candidates, sizeof(*context->candidates));
    }
    if (context->cohorts_capacity < cohorts) {
        context->cohorts_capacity = cohorts;
        context->cohorts = xreallocarray(context->cohorts, cohorts, sizeof(*context->cohorts));
    }
}

static void map_retained_candidate_replay(map_render_context_t *context,
                                          const map_render_candidate_t *candidate,
                                          map_cell_t *cell) {
    map_render_data_t data = {
        .x = candidate->x,
        .y = candidate->y,
        .midx = candidate->midx,
        .midy = candidate->midy,
        .xpos = candidate->xpos,
        .ypos = candidate->ypos,
        .player_height_offset = candidate->player_height_offset,
        .level_support_height = candidate->level_support_height,
        .cell = cell,
        .render_context = context,
        .layer = candidate->layer,
        .sub_layer = candidate->sub_layer,
        .alpha_forced = candidate->alpha_forced,
        .smooth_lighting = candidate->smooth_lighting,
        .lightmap_pending = candidate->lightmap_pending,
        .defer_rendering = true,
        .ground_pass = candidate->ground_pass,
        .world_surface = true,
        .primary_level = candidate->primary_level,
        .depth = candidate->depth,
    };
    size_t before = context->commands_num;
    draw_map_object(cur_widget[MAP_ID]->surface, &data);
    if (context->commands_num != before) {
        context->commands[before].sequence = candidate->sequence;
    }
}

/** Materialize complete changed-cell cohorts, including insertions and deletions. */
static void map_retained_animation_prepare(map_render_context_t *context,
                                           const map_render_context_t *retained) {
    context->commands_num = 0;
    context->annotations_num = 0;
    context->tiles_num = 0;
    context->candidates_num = 0;
    context->cohorts_num = 0;
    context->next_sequence = retained->next_sequence;
    context->target_cell = NULL;
    context->capture_candidates = false;
    map_render_context_ranges_reserve(context,
                                      retained->commands_num,
                                      retained->annotations_num,
                                      retained->tiles_num,
                                      retained->candidates_num,
                                      retained->cohorts_num);

    map_cell_t *target_cell;
    if (retained->target_cell != NULL && map_retained_cell_matches(retained->target_depth,
                                                                   retained->target_tile_x,
                                                                   retained->target_tile_y,
                                                                   retained->target_identity,
                                                                   retained->target_generation,
                                                                   retained->target_revision,
                                                                   &target_cell)) {
        context->target_cell = target_cell;
        context->target_rect = retained->target_rect;
        context->target_identity = retained->target_identity;
        context->target_generation = retained->target_generation;
        context->target_revision = retained->target_revision;
        context->target_tile_x = retained->target_tile_x;
        context->target_tile_y = retained->target_tile_y;
        context->target_depth = retained->target_depth;
        context->target_sub_layer = retained->target_sub_layer;
    }

    for (size_t index = 0; index < retained->cohorts_num; index++) {
        const map_render_cohort_t *old = &retained->cohorts[index];
        size_t candidates_first = context->candidates_num;
        size_t commands_first = context->commands_num;
        size_t annotations_first = context->annotations_num;
        size_t tiles_first = context->tiles_num;
        if (old->candidates_num != 0) {
            memcpy(&context->candidates[context->candidates_num],
                   &retained->candidates[old->candidates_first],
                   old->candidates_num * sizeof(*context->candidates));
        }
        context->candidates_num += old->candidates_num;

        map_cell_t *cell = NULL;
        map_cell_header_t header = {0};
        bool level_available = map_select_level(old->depth, false);
        if (level_available) {
            header = cells->headers[map_cache_physical_index(old->tile_x, old->tile_y)];
        }
        bool stable = level_available && map_retained_cell_matches(old->depth,
                                                                   old->tile_x,
                                                                   old->tile_y,
                                                                   old->record_identity,
                                                                   old->cell_generation,
                                                                   old->cell_revision,
                                                                   &cell);
        if (stable) {
            if (old->commands_num != 0) {
                memcpy(&context->commands[context->commands_num],
                       &retained->commands[old->commands_first],
                       old->commands_num * sizeof(*context->commands));
            }
            context->commands_num += old->commands_num;
            for (size_t annotation = 0; annotation < old->annotations_num; annotation++) {
                map_annotation_t copy = retained->annotations[old->annotations_first + annotation];
                copy.cell = cell;
                context->annotations[context->annotations_num++] = copy;
            }
            if (old->tiles_num != 0) {
                memcpy(&context->tiles[context->tiles_num],
                       &retained->tiles[old->tiles_first],
                       old->tiles_num * sizeof(*context->tiles));
            }
            context->tiles_num += old->tiles_num;
            map_benchmark_statistics.reused_render_commands += old->commands_num;
        } else if (level_available) {
            cell = MAP_CELL_GET(old->tile_x, old->tile_y);
            for (size_t candidate = 0; candidate < old->candidates_num; candidate++) {
                map_retained_candidate_replay(
                    context,
                    &retained->candidates[old->candidates_first + candidate],
                    cell);
            }
            map_benchmark_statistics.compiled_render_commands += old->candidates_num;
        }

        context->cohorts[context->cohorts_num++] = (map_render_cohort_t){
            .candidates_first = candidates_first,
            .candidates_num = context->candidates_num - candidates_first,
            .commands_first = commands_first,
            .commands_num = context->commands_num - commands_first,
            .annotations_first = annotations_first,
            .annotations_num = context->annotations_num - annotations_first,
            .tiles_first = tiles_first,
            .tiles_num = context->tiles_num - tiles_first,
            .record_identity = cell != NULL ? cell->painter_identity : 0,
            .cell_generation = header.generation,
            .cell_revision = header.revision,
            .tile_x = old->tile_x,
            .tile_y = old->tile_y,
            .depth = old->depth,
        };
    }
    context->commands_sorted = false;
}

static void map_render_context_sort(map_render_context_t *context) {
    if (!context->commands_sorted && context->commands_num > 1) {
        qsort(context->commands,
              context->commands_num,
              sizeof(*context->commands),
              map_render_command_compare);
    }
    context->commands_sorted = true;
}

/** Force one auxiliary surface through the raw GPU map compositor. */
static bool map_gpu_auxiliary;
/** Persistent painter storage for the primary and auxiliary projections. */
static map_render_context_t map_render_contexts[2];
/** Immutable pre-paint primary compilation used by animation-only frames. */
static map_render_context_t map_retained_primary_context;
static map_retained_projection_t map_retained_primary_projection;

/** Translate the production map invalidation bitset into GPU diagnostics. */
static gpu_renderer_map_invalidation_reason_t map_gpu_invalidation_reason(uint32_t reasons,
                                                                          bool animation_only) {
    if (animation_only) {
        return GPU_RENDERER_MAP_INVALIDATION_ANIMATION;
    }
    if (reasons & MAP_REDRAW_REASON_RESIZE) {
        return GPU_RENDERER_MAP_INVALIDATION_RESIZE;
    }
    if (reasons & MAP_REDRAW_REASON_SCROLL) {
        return GPU_RENDERER_MAP_INVALIDATION_CAMERA_SCROLL;
    }
    if (reasons & MAP_REDRAW_REASON_LIGHTING) {
        return GPU_RENDERER_MAP_INVALIDATION_LIGHTING;
    }
    if (reasons & MAP_REDRAW_REASON_MAP_PACKET) {
        return GPU_RENDERER_MAP_INVALIDATION_MAP_PUBLICATION;
    }
    if (reasons & (MAP_REDRAW_REASON_EXTERNAL | MAP_REDRAW_REASON_UI)) {
        return GPU_RENDERER_MAP_INVALIDATION_ACTOR_EFFECT;
    }
    return GPU_RENDERER_MAP_INVALIDATION_MAP_PUBLICATION;
}

static bool map_retained_projection_matches(SDL_Surface *surface) {
    return map_retained_primary_projection.valid &&
           map_retained_primary_projection.surface_width == surface->w &&
           map_retained_primary_projection.surface_height == surface->h &&
           map_retained_primary_projection.map_width == map_width &&
           map_retained_primary_projection.map_height == map_height &&
           map_retained_primary_projection.origin_x == map_cache_origin_x &&
           map_retained_primary_projection.origin_y == map_cache_origin_y &&
           map_retained_primary_projection.level_mask == map_level_mask &&
           map_retained_primary_projection.player_sub_layer == MapData.player_sub_layer &&
           map_retained_primary_projection.smooth_lighting == map_lighting_is_smooth() &&
           map_retained_primary_projection.face_content_generation ==
               image_face_content_generation();
}

static void map_retained_projection_commit(SDL_Surface *surface) {
    map_retained_primary_projection = (map_retained_projection_t){
        .surface_width = surface->w,
        .surface_height = surface->h,
        .map_width = map_width,
        .map_height = map_height,
        .origin_x = map_cache_origin_x,
        .origin_y = map_cache_origin_y,
        .level_mask = map_level_mask,
        .player_sub_layer = MapData.player_sub_layer,
        .smooth_lighting = map_lighting_is_smooth(),
        .face_content_generation = image_face_content_generation(),
        .valid = true,
    };
}

/** Draw independently cached levels through one projected painter order. */
void map_draw_map(SDL_Surface *surface) {
    HARD_ASSERT(surface != NULL);

    uint64_t profile_map_started = render_profiler_begin();

    bool primary_surface = cur_widget[MAP_ID] != NULL && surface == cur_widget[MAP_ID]->surface;
    bool gpu_output = gpu_renderer_ready() && (primary_surface || map_gpu_auxiliary);
    if (primary_surface) {
        map_flicker_lighting_update();
        map_emitter_frame_begin();
    }
    uint32_t pending_redraw_reasons = primary_surface ? map_redraw_pending_reasons() : 0;
    bool animation_only = primary_surface && !map_redraw_due() && map_animation_redraw_due() &&
                          pending_redraw_reasons == MAP_REDRAW_REASON_ANIMATION;
    bool reuse_retained = animation_only && map_retained_projection_matches(surface);
    if (animation_only && !reuse_retained) {
        /* A missing/stale compilation is safe to recover with one full build;
         * never reinterpret it as an animation delta. */
        animation_only = false;
    }
    map_benchmark_statistics.map_draws++;
    if (primary_surface) {
        map_benchmark_statistics.primary_map_draws++;
    } else {
        map_benchmark_statistics.auxiliary_map_draws++;
    }
    map_render_context_t *render_context = &map_render_contexts[map_gpu_auxiliary ? 1 : 0];
    render_context->commands_num = 0;
    render_context->annotations_num = 0;
    render_context->tiles_num = 0;
    render_context->candidates_num = 0;
    render_context->cohorts_num = 0;
    render_context->next_sequence = 0;
    render_context->target_cell = NULL;
    render_context->commands_sorted = false;
    render_context->capture_candidates = primary_surface && !reuse_retained;

    if (!gpu_output) {
        map_benchmark_statistics.render_failures++;
        gpu_renderer_statistics_map_update(true, false);
        SDL_SetError("mandatory GPU map renderer is unavailable");
        LOG(ERROR, "%s", SDL_GetError());
        render_profiler_end(RENDER_PROFILE_MAP, profile_map_started);
        return;
    }
    if (primary_surface) {
        gpu_renderer_map_set_invalidation_hint(
            map_gpu_invalidation_reason(pending_redraw_reasons, animation_only));
    }
    if (primary_surface && pending_redraw_reasons == MAP_REDRAW_REASON_EXTERNAL &&
        map_retained_projection_matches(surface) &&
        gpu_renderer_map_retain(surface->w, surface->h)) {
        map_benchmark_commands_retain(&map_retained_primary_context);
        map_select_level(0, true);
        lighting_select_level(0);
        render_profiler_end(RENDER_PROFILE_MAP, profile_map_started);
        return;
    }
    bool began = map_gpu_auxiliary ? gpu_renderer_map_begin_auxiliary(surface->w, surface->h)
                                   : gpu_renderer_map_begin(surface->w, surface->h);
    if (!began) {
        map_benchmark_statistics.render_failures++;
        gpu_renderer_statistics_map_update(true, false);
        LOG(ERROR, "Could not begin retained GPU map target: %s", SDL_GetError());
        render_profiler_end(RENDER_PROFILE_MAP, profile_map_started);
        return;
    }

    uint64_t gpu_command_build_started = gpu_renderer_timing_begin();
    uint64_t active_levels = 0;
    if (reuse_retained) {
        /* GPU begin resets the frame-local row/span lookup. Re-emit only the
         * compact light field so unchanged records retain their owner keys and
         * are rejected by the GPU dirty-range uploader. */
        map_draw_retained_lighting(surface);
        map_retained_animation_prepare(render_context, &map_retained_primary_context);
        active_levels = map_active_level_count();
        map_benchmark_statistics.animation_level_draws += active_levels;
    } else {
        for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
            uint16_t bit = UINT16_C(1) << MAP2_DEPTH_INDEX(depth);
            if (!(map_level_mask & bit) || !map_select_level(depth, false) ||
                !lighting_select_level(depth)) {
                continue;
            }

            active_levels++;
            map_benchmark_statistics.level_draws++;
            map_draw_level(surface,
                           NULL,
                           depth,
                           depth == 0,
                           primary_surface,
                           false,
                           render_context);
        }
        map_benchmark_statistics.compiled_render_commands += render_context->commands_num;
    }

    map_benchmark_statistics.animation_draws += animation_only;

    if (primary_surface) {
        /* Cohort ranges address traversal-order output, so retain the
         * compilation before sorting the working painter list. */
        render_context->commands_sorted = false;
        map_render_context_copy(&map_retained_primary_context, render_context);
        map_retained_projection_commit(surface);
    }
    map_render_context_sort(render_context);

    map_benchmark_statistics.render_commands += render_context->commands_num;
    map_benchmark_commands_accumulate(render_context,
                                      render_context->commands_num,
                                      primary_surface,
                                      animation_only);
    if (primary_surface) {
        map_retained_primary_context.benchmark_summary = render_context->benchmark_summary;
    }
    map_benchmark_statistics.annotations += render_context->annotations_num;
    map_benchmark_statistics.ui_tiles += render_context->tiles_num;
    map_benchmark_statistics.peak_render_commands =
        MAX(map_benchmark_statistics.peak_render_commands, render_context->commands_num);
    map_benchmark_statistics.peak_active_levels =
        MAX(map_benchmark_statistics.peak_active_levels, active_levels);

    map_render_commands(NULL,
                        render_context,
                        primary_surface,
                        primary_surface ? &map_animation_exit_cues : NULL);
    map_draw_ui(NULL, render_context);
    gpu_renderer_timing_end(GPU_RENDERER_TIMING_COMMAND_BUILD, gpu_command_build_started);
    if (!gpu_renderer_map_end()) {
        map_benchmark_statistics.render_failures++;
        gpu_renderer_statistics_map_update(true, false);
        if (primary_surface) {
            map_retained_primary_projection.valid = false;
        }
        LOG(ERROR, "Could not finish retained GPU map target: %s", SDL_GetError());
    }
    map_select_level(0, true);
    lighting_select_level(0);
    render_profiler_end(RENDER_PROFILE_MAP, profile_map_started);
}

void map_draw_map_gpu_auxiliary(SDL_Surface *surface) {
    HARD_ASSERT(surface != NULL);
    HARD_ASSERT(!map_gpu_auxiliary);
    map_gpu_auxiliary = true;
    /* Auxiliary views such as the dynamic minimap share the presented
     * frame's emitter rebuild budget instead of rebuilding unbounded. */
    map_emitter_auxiliary_begin();
    map_draw_map(surface);
    /* The auxiliary view keeps its own retained target: when it deferred a
     * rebuild, re-arm its redraw so it is recomposed after the fields are. */
    if (map_emitter_rebuild_deferred) {
        minimap_redraw_force();
    }
    map_emitter_frame_end();
    map_gpu_auxiliary = false;
}

/**
 * Check whether the map pointer cue may occupy a screen point.
 * @param x
 * Screen X coordinate.
 * @param y
 * Screen Y coordinate.
 * @return
 * 1 if the point is not covered by a popup or higher-priority widget, 0
 * otherwise.
 */
bool map_pointer_overlay_visible_at(int x, int y) {
    /* The retained-frame path draws this cue after widgets and popups.  The
     * popup event path deliberately leaves the previous widget owner in
     * place, so refresh the hit-test here and explicitly reject popup-covered
     * points before drawing over the UI. A NULL widget owner is valid while
     * the widget tree is being rebuilt after renderer recovery. */
    if (popup_covers_point(x, y)) {
        return false;
    }
    widgetdata *owner = get_widget_owner(x, y, NULL, NULL);
    return owner == NULL || owner == cur_widget[MAP_ID];
}

/** Draw the tile cue after the completed screen frame has been retained. */
void map_draw_pointer_overlay(void) {
    if (!map_show_mouse || widget_mouse_event.owner != cur_widget[MAP_ID] ||
        !map_pointer_overlay_visible_at(cursor_x, cursor_y)) {
        return;
    }

    int tx, ty;
    if (!mouse_to_tile_coords(cursor_x, cursor_y, &tx, &ty)) {
        map_show_mouse = false;
        return;
    }

    map_draw_one(tx, ty, TEXTURE_CLIENT("square_highlight"));
}

/** Return the logical map surface used to derive GPU presentation geometry. */
static SDL_Surface *map_displayed_surface(widgetdata *widget) {
    return widget->surface;
}

/**
 * Draw one sprite on map.
 * @param x
 * X position.
 * @param y
 * Y position.
 * @param surface
 * What to draw.
 */
void map_draw_one(int x, int y, SDL_Surface *surface) {
    map_render_data_t data = {.world_surface = true};

    map_setup_render_data(cur_widget[MAP_ID]->surface, &data, NULL, NULL, NULL, NULL);

    data.x = x;
    data.y = y;
    SOFT_ASSERT(map_should_draw(cur_widget[MAP_ID]->surface, &data),
                "map_should_draw() returned false");

    if (surface->w > MAP_TILE_POS_XOFF) {
        data.xpos -= (surface->w - MAP_TILE_POS_XOFF) / 2;
    }

    if (map_cell_layer_record_read(data.cell, 0)->face != 0) {
        data.ypos -= get_top_floor_height(data.cell, MapData.player_sub_layer);
        data.ypos += data.player_height_offset;
    }

    SDL_Surface *displayed = map_displayed_surface(cur_widget[MAP_ID]);
    map_screen_point_t screen;
    SOFT_ASSERT(map_local_anchor_to_screen(widget_x(cur_widget[MAP_ID]),
                                           widget_y(cur_widget[MAP_ID]),
                                           cur_widget[MAP_ID]->surface->w,
                                           cur_widget[MAP_ID]->surface->h,
                                           displayed->w,
                                           displayed->h,
                                           data.xpos,
                                           data.ypos,
                                           &screen),
                "Map highlight coordinate overflow");

    sprite_effects_t effects = {0};
    effects.zoom_x = 100.0 * displayed->w / cur_widget[MAP_ID]->surface->w;
    effects.zoom_y = 100.0 * displayed->h / cur_widget[MAP_ID]->surface->h;

    /* Outside of the "visible" area; always render as fog of war
     * (grayscale). */
    if (x < map_width * (MAP_FOW_SIZE / 2) || x >= map_width * (MAP_FOW_SIZE / 2) + map_width ||
        y < map_height * (MAP_FOW_SIZE / 2) || y >= map_height * (MAP_FOW_SIZE / 2) + map_height) {
        BIT_SET(effects.flags, SPRITE_FLAG_FOW);
    }

    surface_show_effects(OfflineRenderSurface, screen.x, screen.y, NULL, surface, &effects);
}

/**
 * Send a command to move the player to the specified square.
 *
 * @param tx
 * Square X position.
 * @param ty
 * Square Y position.
 */
static void send_move_path(int tx, int ty) {
    packet_struct *packet;

    if (tx < 0 || ty < 0 || tx >= map_width || ty >= map_height) {
        return;
    }

#ifdef ATRINIK_WIDGET_TESTS
    if (map_interaction_test_active) {
        map_interaction_test_moves++;
    }
#endif

    packet = packet_new(SERVER_CMD_MOVE_PATH, 8, 0);
    packet_writer_write_uint8(packet, tx);
    packet_writer_write_uint8(packet, ty);
    socket_send_packet(packet);
}

/**
 * Send a command to target an NPC.
 * @param tx
 * NPC's X position.
 * @param ty
 * NPC's Y position.
 * @param count
 * NPC's UID.
 */
static void send_target(int x, int y, int8_t depth, uint32_t count) {
    packet_struct *packet;

    if ((x < 0 || y < 0 || x >= map_width || y >= map_height) && !(x == -1 && y == -1)) {
        return;
    }

    packet = packet_new(SERVER_CMD_TARGET, TARGET_SELECT_PAYLOAD_SIZE, 0);

    if (x == -1 && y == -1) {
        packet_writer_write_uint8(packet, CMD_TARGET_CLEAR);
    } else {
        packet_writer_write_uint8(packet, CMD_TARGET_MAPXY);
        packet_writer_write_uint8(packet, x);
        packet_writer_write_uint8(packet, y);
        packet_writer_write_int8(packet, depth);
        packet_writer_write_uint32(packet, count);
    }

#ifdef ATRINIK_WIDGET_TESTS
    if (map_interaction_test_active) {
        map_interaction_test_targets++;
        if (map_interaction_test_target_packet != NULL) {
            packet_free(map_interaction_test_target_packet);
        }
        map_interaction_test_target_packet = packet;
        return;
    }
#endif
    socket_send_packet(packet);
}

/**
 * Exact squared distance of a view cell from the player's cell
 * (map_player_view_x() and map_player_view_y()), counting each relative
 * level as one cell.
 */
static int map_target_distance_squared(int x, int y, int depth) {
    int dx = x - map_player_view_x();
    int dy = y - map_player_view_y();
    return dx * dx + dy * dy + depth * depth;
}

/**
 * Order targets nearest first. Equal distances prefer the player's own
 * level, then nearer levels, then lower levels, then the lower count, so
 * cycling is deterministic.
 * @param a
 * First target.
 * @param b
 * Second target.
 * @return
 * Comparison result.
 */
static int map_target_cmp(const void *a, const void *b) {
    const map_target_struct *left = a, *right = b;
    int left_distance = left->distance_squared;
    int right_distance = right->distance_squared;

    if (left_distance != right_distance) {
        return left_distance < right_distance ? -1 : 1;
    }
    if (abs(left->depth) != abs(right->depth)) {
        return abs(left->depth) < abs(right->depth) ? -1 : 1;
    }
    if (left->depth != right->depth) {
        return left->depth < right->depth ? -1 : 1;
    }
    return left->count < right->count ? -1 : left->count > right->count;
}

typedef struct map_target_seen {
    uint64_t key;
    /** The candidate's index in the collected array. */
    size_t index;
    UT_hash_handle hh;
} map_target_seen_t;

/** One actor on one relative level. */
static uint64_t map_target_key(uint32_t count, int depth) {
    return ((uint64_t)count << 8U) | (uint8_t)(depth + MAP2_MAX_DEPTH);
}

/** Collect exact identities from all current MAP2 levels without changing selection. */
static UT_array *map_target_collect(uint8_t is_friend) {
    /* UT_array retains this descriptor after the collected array is returned. */
    static const UT_icd icd = {sizeof(map_target_struct), NULL, NULL, NULL};
    UT_array *targets;
    utarray_new(targets, &icd);
    if (map_state_transaction_active()) {
        return targets;
    }
    int x, y, layer;
    map_cell_t *cell;
    map_target_seen_t *seen = NULL;
    size_t saved_level = current_level_index;

    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        if (!(map_level_mask & (UINT16_C(1) << MAP2_DEPTH_INDEX(depth))) ||
            !map_select_level(depth, false)) {
            continue;
        }

        for (x = 0; x < map_width; x++) {
            for (y = 0; y < map_height; y++) {
                cell = MAP_CELL_GET_MIDDLE(x, y);

                if (cell->fow) {
                    continue;
                }

                for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                    layer = GET_MAP_LAYER(LAYER_LIVING, sub_layer);
                    if (map_cell_layer_record_read(cell, layer)->face &&
                        map_visibility_fade_interactive(
                            &map_cell_layer_record_read(cell, layer)->visibility) &&
                        map_cell_actor_record_read(cell, sub_layer)->target_object_count &&
                        map_cell_actor_record_read(cell, sub_layer)->target_is_friend == is_friend) {
                        map_target_struct target = {0};

                        target.count =
                            map_cell_actor_record_read(cell, sub_layer)->target_object_count;
                        target.x = x;
                        target.y = y;
                        target.depth = depth;
                        target.distance_squared = map_target_distance_squared(x, y, depth);
                        uint64_t key = map_target_key(target.count, depth);
                        map_target_seen_t *entry;
                        HASH_FIND(hh, seen, &key, sizeof(key), entry);
                        if (entry == NULL) {
                            entry = xcalloc(1, sizeof(*entry));
                            entry->key = key;
                            entry->index = utarray_len(targets);
                            HASH_ADD(hh, seen, key, sizeof(entry->key), entry);
                            utarray_push_back(targets, &target);
                        }
                    }
                }
            }
        }

        /* The server sends a multipart actor's face on one part only, the
         * first its descending y/x loop reaches, and its other parts without
         * a face but with the same count. TARGET keeps naming the face-bearing
         * part, the one the server authorizes, but distance is measured from
         * the actor's nearest visible part on this level. Faceless parts never
         * fade in, so they are not gated on map_visibility_fade_interactive(). */
        for (x = 0; x < map_width; x++) {
            for (y = 0; y < map_height; y++) {
                cell = MAP_CELL_GET_MIDDLE(x, y);

                if (cell->fow) {
                    continue;
                }

                for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                    layer = GET_MAP_LAYER(LAYER_LIVING, sub_layer);
                    uint32_t count =
                        map_cell_actor_record_read(cell, sub_layer)->target_object_count;
                    if (map_cell_layer_record_read(cell, layer)->face != 0 || count == 0) {
                        continue;
                    }

                    uint64_t key = map_target_key(count, depth);
                    map_target_seen_t *entry;
                    HASH_FIND(hh, seen, &key, sizeof(key), entry);
                    if (entry == NULL) {
                        continue;
                    }

                    map_target_struct *target =
                        (map_target_struct *)utarray_eltptr(targets, entry->index);
                    target->distance_squared =
                        MIN(target->distance_squared, map_target_distance_squared(x, y, depth));
                }
            }
        }
    }
    current_level_index = saved_level;
    cells = level_cells[saved_level];

    map_target_seen_t *entry, *next;
    HASH_ITER(hh, seen, entry, next) {
        HASH_DEL(seen, entry);
        free(entry);
    }
    return targets;
}

/** Target the next current actor of the requested friend class. */
void map_target_handle(uint8_t is_friend) {
    UT_array *targets = map_target_collect(is_friend);
    size_t length = utarray_len(targets);
    /* Fresh empty UT_arrays have a null backing pointer. qsort's base must
     * remain nonnull even when its element count is zero. */
    if (length > 1) {
        utarray_sort(targets, map_target_cmp);
    }

    /* Only complete TARGET results advance the anchor. A SELECT may be
     * silently dropped by server pacing; repeated presses before its result
     * must retry the same next identity, rather than skip an unseen actor.
     * Manual selections, SELF and reconnect already publish this same state. */
    size_t next = 0;
    for (size_t index = 0; index < length; index++) {
        const map_target_struct *target = (const map_target_struct *)utarray_eltptr(targets, index);
        if (target->count == cpl.target_actor_count &&
            target->depth == cpl.target_relative_depth) {
            next = (index + 1) % length;
            break;
        }
    }

    const map_target_struct *p = (const map_target_struct *)utarray_eltptr(targets, next);

    if (p != NULL) {
        send_target(p->x, p->y, p->depth, p->count);
    } else if (cpl.target_actor_count != 0) {
        /* No live actor of the requested class remains. Clear the selected
         * identity even when TARGET's display class differs from MAP2's
         * candidate class, or the selected actor has left the viewport. */
        send_target(-1, -1, 0, 0);
    }

    utarray_free(targets);
}

/** Convert screen mouse coordinates to map-local coordinates. */
static void map_mouse_to_local_coords(int *mx, int *my) {
    *mx -= widget_x(cur_widget[MAP_ID]);
    *my -= widget_y(cur_widget[MAP_ID]);
}

/**
 * Transform mouse coordinates to tile coordinates on map.
 *
 * Both 'tx' and 'ty' can be NULL, which is useful if you only want to
 * check if the mouse is over a valid map tile.
 *
 * @param mx
 * Mouse X.
 * @param my
 * Mouse Y.
 * @param[out] tx Will contain tile X, unless function returns false.
 * @param[out] ty Will contain tile Y, unless function returns false.
 * @return
 * True on success, false on failure.
 */
bool mouse_to_tile_coords(int mx, int my, int *tx, int *ty) {
#ifdef ATRINIK_WIDGET_TESTS
    if (map_interaction_test_active) {
        if (tx != NULL) {
            *tx = map_width * (MAP_FOW_SIZE / 2) + 2;
        }
        if (ty != NULL) {
            *ty = map_height * (MAP_FOW_SIZE / 2) + 3;
        }
        return true;
    }
#endif

    map_render_data_t data = {.world_surface = true};
    int x, y, w, h;
    map_setup_render_data(cur_widget[MAP_ID]->surface, &data, &x, &y, &w, &h);

    double zoom = setting_get_int(OPT_CAT_MAP, OPT_MAP_ZOOM) / 100.0;

    map_mouse_to_local_coords(&mx, &my);

    for (data.x = w - 1; data.x >= x; data.x--) {
        for (data.y = h - 1; data.y >= y; data.y--) {
            if (!map_should_draw(cur_widget[MAP_ID]->surface, &data)) {
                continue;
            }

            if (MapData.height_diff &&
                abs(get_top_floor_height(data.cell, MapData.player_sub_layer) -
                    data.player_height_offset) > HEIGHT_MAX_RENDER) {
                continue;
            }

            data.xpos *= zoom;
            data.ypos *= zoom;

            if (map_cell_layer_record_read(data.cell, 0)->face != 0) {
                int height = get_top_floor_height(data.cell, MapData.player_sub_layer);
                data.ypos = (data.ypos - height * zoom) + data.player_height_offset * zoom;
            }

            uint32_t stretch = 0;
            int16_t max_height = 0;

            for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                int16_t height =
                    map_cell_layer_record_read(data.cell, sub_layer * NUM_LAYERS)->height;
                if (height > max_height) {
                    max_height = height;
                    stretch = map_cell_sublayer_record_read(data.cell, sub_layer)->stretch;
                }
            }

            int stretch_height = (stretch >> 24) & 0xff;

            /* See if this square matches our 48x24 box shape. */
            if (mx >= data.xpos && mx <= data.xpos + (MAP_TILE_POS_XOFF * zoom) &&
                my >= data.ypos && my <= data.ypos + (MAP_TILE_YOFF + stretch_height) * zoom) {
                if (tilestretcher_coords_in_tile(stretch,
                                                 (mx - data.xpos) / zoom,
                                                 (my - data.ypos) / zoom)) {
                    if (tx != NULL) {
                        *tx = data.x;
                    }

                    if (ty != NULL) {
                        *ty = data.y;
                    }

                    return true;
                }
            }
        }
    }

    return false;
}

/**
 * Handle the mouse firing gesture.
 *
 * @return
 * True if the gesture was handled, false otherwise.
 */
bool map_mouse_fire(void) {
    int x, y;
    SDL_MouseButtonFlags state = mouse_get_state(&x, &y);

    if ((state != (SDL_BUTTON_MASK(SDL_BUTTON_RIGHT) | SDL_BUTTON_MASK(SDL_BUTTON_LEFT)) &&
         state != SDL_BUTTON_MASK(SDL_BUTTON_MIDDLE))) {
        return false;
    }

    int tx, ty;
    if (!mouse_to_tile_coords(x, y, &tx, &ty)) {
        return false;
    }

    int rx = tx - map_width * (MAP_FOW_SIZE / 2);
    int ry = ty - map_height * (MAP_FOW_SIZE / 2);

    cpl.fire_on = 1;
    move_keys(dir_from_tile_coords(rx, ry));
    cpl.fire_on = 0;
    return true;
}

/**
 * Handle the "Walk Here" option in map widget menu.
 * @param widget
 * Map widget.
 * @param menuitem
 * Menu item.
 * @param event
 * Event.
 */
static void menu_map_walk_here(widgetdata *widget, widgetdata *menuitem, SDL_Event *event) {
    int tx, ty;

    if (mouse_to_tile_coords(cur_widget[MENU_ID]->x, cur_widget[MENU_ID]->y, &tx, &ty)) {
        int rx = tx - map_width * (MAP_FOW_SIZE / 2);
        int ry = ty - map_height * (MAP_FOW_SIZE / 2);
        send_move_path(rx, ry);
    }
}

/** Resolve the frontmost current living sprite at a screen coordinate. */
static bool map_mouse_target(int mx, int my, map_target_struct *target) {
#ifdef ATRINIK_WIDGET_TESTS
    if (map_interaction_test_active) {
        *target = map_interaction_test_mouse_target;
        return map_interaction_test_target_available;
    }
#endif
    if (map_state_transaction_active() || cur_widget[MAP_ID] == NULL ||
        cur_widget[MAP_ID]->surface == NULL ||
        !map_retained_projection_matches(cur_widget[MAP_ID]->surface)) {
        return false;
    }
    map_mouse_to_local_coords(&mx, &my);
    double zoom = setting_get_int(OPT_CAT_MAP, OPT_MAP_ZOOM) / 100.0;
    if (zoom <= 0) {
        return false;
    }
    mx /= zoom;
    my /= zoom;
    size_t saved_level = current_level_index;
    const map_render_command_t *owner = NULL;
    uint32_t count = 0;
    map_render_context_t *context = &map_retained_primary_context;
    for (size_t index = 0; index < context->commands_num; index++) {
        const map_render_command_t *command = &context->commands[index];
        if (command->object_layer != LAYER_LIVING || command->presentation_stale ||
            command->fogged || command->local_player || command->bounds_w <= 0 ||
            mx < command->bounds_x || mx >= command->bounds_x + command->bounds_w ||
            my < command->bounds_y || my >= command->bounds_y + command->bounds_h ||
            (owner != NULL && map_render_command_compare(owner, command) >= 0)) {
            continue;
        }
        map_cell_t *cell = NULL;
        if (!map_retained_cell_matches(command->depth,
                                        command->tile_x,
                                        command->tile_y,
                                        command->record_identity,
                                        command->cell_generation,
                                        command->cell_revision,
                                        &cell) || cell->fow ||
            !map_visibility_fade_interactive(
                &map_cell_layer_record_read(cell, command->record_layer)->visibility)) {
            continue;
        }
        uint32_t actor_count =
            map_cell_actor_record_read(cell, command->sub_layer)->target_object_count;
        if (actor_count == 0) {
            continue;
        }
        SDL_Surface *geometry = map_render_command_geometry(command);
        if (geometry == NULL) {
            continue;
        }
        bool locked = SDL_MUSTLOCK(geometry);
        bool hit = false;
        if (!locked || SDL_LockSurface(geometry)) {
            int local_x = mx - command->x, local_y = my - command->y;
            hit = surface_pixel_visible(geometry, local_x, local_y) ||
                  (command->draw_double &&
                   surface_pixel_visible(geometry, local_x, local_y + 22));
            if (locked) {
                SDL_UnlockSurface(geometry);
            }
        }
        if (geometry != command->source) {
            SDL_DestroySurface(geometry);
        }
        if (hit) {
            owner = command;
            count = actor_count;
        }
    }
    current_level_index = saved_level;
    cells = level_cells[saved_level];
    if (owner == NULL) {
        return false;
    }
    *target = (map_target_struct){.x = owner->tile_x - MAP_STARTX,
                                  .y = owner->tile_y - MAP_STARTY,
                                  .depth = owner->depth,
                                  .count = count};
    return true;
}

/** Target one exact sprite, or clear if the click has no current actor owner. */
static void map_send_mouse_target(int mx, int my) {
    map_target_struct target = {0};
    if (map_mouse_target(mx, my, &target)) {
        send_target(target.x, target.y, target.depth, target.count);
    } else {
        send_target(-1, -1, 0, 0);
    }
}

/**
 * Handle the "Talk To NPC" option in map widget menu.
 * @param widget
 * Map widget.
 * @param menuitem
 * Menu item.
 * @param event
 * Event.
 */
static void menu_map_talk_to(widgetdata *widget, widgetdata *menuitem, SDL_Event *event) {
    map_target_struct target = {0};
    if (!map_mouse_target(cur_widget[MENU_ID]->x, cur_widget[MENU_ID]->y, &target) ||
        target.count == 0) {
        return;
    }
    /* Bind the conversation to this exact live part in one server action.
     * Separate SELECT and generic Talk can be dropped/reordered by target
     * pacing or fall back to another NPC after the clicked actor moves. */
    packet_struct *packet = packet_new(SERVER_CMD_TALK, 32, 0);
    packet_writer_write_uint8(packet, CMD_TALK_NPC_TARGET);
    packet_writer_write_uint8(packet, target.x);
    packet_writer_write_uint8(packet, target.y);
    packet_writer_write_int8(packet, target.depth);
    packet_writer_write_uint32(packet, target.count);
    packet_writer_write_cstring(packet, "hello");
#ifdef ATRINIK_WIDGET_TESTS
    if (map_interaction_test_active) {
        map_interaction_test_talks++;
        if (map_interaction_test_talk_packet != NULL) {
            packet_free(map_interaction_test_talk_packet);
        }
        map_interaction_test_talk_packet = packet;
        return;
    }
#endif
    socket_send_packet(packet);
}

typedef struct map_menu_action {
    const char *name;
    void (*handler)(widgetdata *, widgetdata *, SDL_Event *);
} map_menu_action;

static const map_menu_action map_menu_actions[] = {
    {"Walk Here", menu_map_walk_here},
    {"Talk To NPC", menu_map_talk_to},
};

/** @copydoc widgetdata::draw_func */
static void widget_draw(widgetdata *widget) {
    static int gfx_toggle = 0;
    int mx, my;

    if (widget->surface == NULL || widget->surface->w != widget->w ||
        widget->surface->h != widget->h) {
        if (widget->surface != NULL) {
            SDL_DestroySurface(widget->surface);
            map_redraw_request(MAP_REDRAW_REASON_RESIZE);
        }

        widget->surface = surface_create_rgb(get_video_flags(),
                                             widget->w,
                                             widget->h,
                                             video_get_bpp(),
                                             0,
                                             0,
                                             0,
                                             0);
        if (widget->surface == NULL) {
            LOG(ERROR, "Could not create map widget surface: %s", SDL_GetError());
            return;
        }
    }

    /* Make sure the map widget is always the last to handle events for. */
    widget_enforce_map_priority();

    double zoom = setting_get_int(OPT_CAT_MAP, OPT_MAP_ZOOM) / 100.0;
    if (widget_set_zoom(widget, zoom)) {
        map_redraw_request(MAP_REDRAW_REASON_RESIZE);
    }

    /* A complete GPU redraw remains the sole map compositor. Animation-only
     * invalidation is retained as evidence about why this redraw occurred. */
    if (!map_state_transaction_active() && map_redraw_due()) {
        map_draw_map(widget->surface);
        map_redraw_consume();
        map_flicker_carry_forward();
        map_emitter_frame_end();
        effect_sprites_play();
    } else if (!map_state_transaction_active() && map_animation_redraw_due()) {
        map_draw_map(widget->surface);
        map_animation_redraw_consume();
        map_flicker_carry_forward();
        map_emitter_frame_end();
        effect_sprites_play();
    }

    SDL_Surface *displayed = map_displayed_surface(widget);
    if (gpu_renderer_map_available() && !gpu_renderer_draw_map((float)widget_x(widget),
                                                               (float)widget_y(widget),
                                                               (float)widget_w(widget),
                                                               (float)widget_h(widget))) {
        LOG(ERROR, "Could not submit retained GPU map target: %s", SDL_GetError());
    }

    /* The damage numbers */
    if (!map_state_transaction_active()) {
        map_anims_play();
    }

    map_render_data_t data = {0};
    map_setup_render_data(widget->surface, &data, NULL, NULL, NULL, NULL);

    /* Health and food warnings are widget-centered alerts. Their anchor,
     * texture size, and offset intentionally remain in screen pixels. */
    int xpos = widget_x(widget) + displayed->w / 2;
    int ypos = widget_y(widget) + displayed->h / 2;
    ypos -= MAP_TILE_POS_YOFF * 1.5 + 7;

    /* Draw warning icons above player */
    if ((gfx_toggle++ & 63) < 25) {
        int warn = setting_get_int(OPT_CAT_MAP, OPT_HEALTH_WARNING);
        double hp_percent = (double)cpl.stats.hp / cpl.stats.maxhp * 100.0;
        if (warn != 0 && warn >= hp_percent) {
            SDL_Surface *texture = TEXTURE_CLIENT("warn_hp");
            surface_show(OfflineRenderSurface,
                         xpos - texture->w / 2,
                         ypos - texture->h / 2,
                         NULL,
                         texture);
        }
    } else {
        int warn = setting_get_int(OPT_CAT_MAP, OPT_FOOD_WARNING);
        double food_percent = (double)cpl.stats.food / 1000.0 * 100.0;
        if (warn != 0 && warn >= food_percent) {
            SDL_Surface *texture = TEXTURE_CLIENT("warn_food");
            surface_show(OfflineRenderSurface,
                         xpos - texture->w / 2,
                         ypos - texture->h / 2,
                         NULL,
                         texture);
        }
    }

    /* MAPSTATS messages are screen-space UI. They are horizontally centered
     * on the exact displayed map surface, while their historical vertical
     * anchor follows its effective top edge at a fixed 300-pixel offset.
     * Font size and trajectory also remain fixed in screen pixels. */
    if (msg_anim.message[0] != '\0') {
        if ((LastTick - msg_anim.tick) < 3000) {
            int bmoff, y_offset;
            char *msg, *cp;

            bmoff = (int)((50.0f / 3.0f) * ((float)(LastTick - msg_anim.tick) / 1000.0f) *
                              ((float)(LastTick - msg_anim.tick) / 1000.0f) +
                          ((int)(150.0f * ((float)(LastTick - msg_anim.tick) / 3000.0f))));
            y_offset = 0;
            msg = xstrdup(msg_anim.message);

            cp = strtok(msg, "\n");

            while (cp) {
                text_show_root(FONT_SERIF16,
                               cp,
                               widget_x(widget) + displayed->w / 2 -
                                   text_get_width(FONT_SERIF16, cp, TEXT_OUTLINE) / 2,
                               widget_y(widget) + 300 - bmoff + y_offset,
                               msg_anim.color,
                               TEXT_OUTLINE | TEXT_MARKUP,
                               NULL);
                y_offset += FONT_HEIGHT(FONT_SERIF16);
                cp = strtok(NULL, "\n");
            }

            free(msg);
            widget->redraw++;
        } else {
            msg_anim.message[0] = '\0';
        }
    }

    /* Holding the right mouse button for some time, create a menu. */
    if (mouse_get_state(&mx, &my) == SDL_BUTTON_MASK(SDL_BUTTON_RIGHT) && right_click_ticks != -1 &&
        client_ui_ticks() - right_click_ticks > 500) {
        widgetdata *menu;

        menu = create_menu(mx, my, widget);
        for (size_t i = 0; i < arraysize(map_menu_actions); i++) {
            add_menuitem(menu,
                         map_menu_actions[i].name,
                         map_menu_actions[i].handler,
                         MENU_NORMAL,
                         0);
        }
        widget_menu_standard_items(widget, menu);
        menu_finalize(menu);
        right_click_ticks = -1;
    }
}

/** @copydoc widgetdata::event_func */
static int widget_event(widgetdata *widget, SDL_Event *event) {
    if (!EVENT_IS_MOUSE(event)) {
        return 0;
    }

    /* Check if the mouse is in play field. */
    int tx, ty;
    if (!mouse_to_tile_coords(event_mouse_x(event), event_mouse_y(event), &tx, &ty)) {
        map_target_struct target = {0};
        if ((event->type != SDL_EVENT_MOUSE_BUTTON_UP &&
             event->type != SDL_EVENT_MOUSE_BUTTON_DOWN) ||
            event->button.button != SDL_BUTTON_RIGHT ||
            !map_mouse_target(event_mouse_x(event), event_mouse_y(event), &target)) {
            return 0;
        }
        tx = target.x + MAP_STARTX;
        ty = target.y + MAP_STARTY;
    }

    int rx = tx - map_width * (MAP_FOW_SIZE / 2);
    int ry = ty - map_height * (MAP_FOW_SIZE / 2);

    if (event->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        /* Send target command if we released the right button in time;
         * otherwise the widget menu will be created. */
        if (event->button.button == SDL_BUTTON_RIGHT &&
            client_ui_ticks() - right_click_ticks < 500) {
            map_send_mouse_target(event_mouse_x(event), event_mouse_y(event));
        }

        right_click_ticks = -1;
        return 1;
    } else if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        if (event->button.button == SDL_BUTTON_RIGHT) {
            right_click_ticks = client_ui_ticks();
        } else if (mouse_get_state(NULL, NULL) == SDL_BUTTON_MASK(SDL_BUTTON_LEFT)) {
            /* Running */

            if (cpl.fire_on || cpl.run_on) {
                move_keys(dir_from_tile_coords(rx, ry));
            } else {
                send_move_path(rx, ry);
            }
        }

        return 1;
    } else if (event->type == SDL_EVENT_MOUSE_MOTION) {
        if (tx != old_map_mouse_x || ty != old_map_mouse_y) {
            old_map_mouse_x = tx;
            old_map_mouse_y = ty;
            map_show_mouse = true;

            return 1;
        }
    }

    return 0;
}

#ifdef ATRINIK_WIDGET_TESTS

void widget_map_draw_test(widgetdata *widget) {
    widget_draw(widget);
}

void widget_map_pointer_test_set(int x, int y, bool world_pointer) {
    cursor_x = x;
    cursor_y = y;
    widget_mouse_event.owner = world_pointer ? cur_widget[MAP_ID] : NULL;
    map_show_mouse = world_pointer;
}

void widget_map_ui_test_begin(void) {
    map_ui_test_names = 0;
    map_ui_test_targets = 0;
    map_ui_test_active = true;
}

bool widget_map_ui_test_end(void) {
    map_ui_test_active = false;
    if (map_ui_test_names == 0 || map_ui_test_targets == 0) {
        SDL_SetError("map UI fixture draws missing: names=%d targets=%d",
                     map_ui_test_names,
                     map_ui_test_targets);
        return false;
    }
    return true;
}

void widget_map_animation_test_begin(void) {
    map_animation_test_damage_draws = 0;
    map_animation_test_kill_draws = 0;
    map_animation_test_elevated_draws = 0;
    map_animation_test_source_floor_height = 0;
    map_animation_test_player_floor_height = 0;
    map_animation_test_layer_content_draws = 0;
    map_animation_test_active = true;
}

bool widget_map_animation_test_end(bool expect_damage,
                                   bool expect_kill,
                                   bool expect_elevated,
                                   bool expect_layer_content) {
    map_animation_test_active = false;
    bool success = (!expect_damage || map_animation_test_damage_draws > 0) &&
                   (!expect_kill || map_animation_test_kill_draws > 0) &&
                   (!expect_elevated || map_animation_test_elevated_draws > 0) &&
                   (!expect_layer_content || map_animation_test_layer_content_draws > 0);
    if (!success) {
        fprintf(stderr,
                "map animation test: damage=%d kill=%d elevated=%d source-floor=%d "
                "player-floor=%d layer-content=%d\n",
                map_animation_test_damage_draws,
                map_animation_test_kill_draws,
                map_animation_test_elevated_draws,
                map_animation_test_source_floor_height,
                map_animation_test_player_floor_height,
                map_animation_test_layer_content_draws);
    }
    return success;
}

void widget_map_animation_test_death_texture_set(SDL_Surface *texture) {
    map_animation_test_death_texture = texture;
}

/**
 * The local player's living record is the one at the server's player cell,
 * width / 2 and height / 2 (mapx_2, mapy_2), on odd, even and non-square
 * views. width - width / 2 - 1 named the cell west and north of it on even
 * views. Only the predicate's geometry is checked; no cell is read.
 */
static bool map_visibility_local_player_cell_test(void) {
    static const struct {
        int width, height, x, y;
    } views[] = {{13, 13, 6, 6}, {14, 14, 7, 7}, {20, 16, 10, 8}, {17, 14, 8, 7}, {14, 17, 7, 8}};
    const int saved_width = map_width, saved_height = map_height;
    const size_t saved_level = current_level_index;
    map_cell_store_t *saved_cells = cells;
    const int sub_layer = MIN(MapData.player_sub_layer, NUM_SUB_LAYERS - 1);
    bool success = map_select_level(0, false);
    for (size_t index = 0; success && index < arraysize(views); index++) {
        map_width = views[index].width;
        map_height = views[index].height;
        const int x = views[index].x, y = views[index].y;
        success = map_visibility_is_local_player(x, y, LAYER_LIVING, sub_layer) &&
                  !map_visibility_is_local_player(x - 1, y, LAYER_LIVING, sub_layer) &&
                  !map_visibility_is_local_player(x, y - 1, LAYER_LIVING, sub_layer) &&
                  !map_visibility_is_local_player(x - 1, y - 1, LAYER_LIVING, sub_layer);
        if (!success) {
            fprintf(stderr,
                    "map visibility test: the local player is not at %d,%d on a %dx%d view\n",
                    x,
                    y,
                    map_width,
                    map_height);
        }
    }
    map_width = saved_width;
    map_height = saved_height;
    current_level_index = saved_level;
    cells = saved_cells;
    return success;
}

bool widget_map_visibility_test(void) {
    const uint32_t initial_tick = LastTick;
    const int center_view_x = map_player_view_x();
    const int center_view_y = map_player_view_y();
    bool success = true;
    bool center_item = false;
    bool center_living = false;
    bool center_effect = false;

    map_cell_t *initial_center = MAP_CELL_GET_MIDDLE(center_view_x, center_view_y);
    int player_layer =
        GET_MAP_LAYER(LAYER_LIVING, MIN(MapData.player_sub_layer, NUM_SUB_LAYERS - 1));
    const map_cell_layer_record_t *initial_player =
        map_cell_layer_record_read(initial_center, player_layer);
    if (initial_player->face == 0 || !initial_player->visibility.initialized ||
        !initial_player->visibility.authorized || initial_player->visibility.alpha != UINT8_MAX) {
        fprintf(stderr,
                "map visibility test: local player was not opaque before first animation "
                "(face=%u initialized=%d authorized=%d alpha=%u)\n",
                initial_player->face,
                initial_player->visibility.initialized,
                initial_player->visibility.authorized,
                initial_player->visibility.alpha);
        success = false;
    }

    map_animate();

    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        if (!(map_level_mask & (UINT16_C(1) << MAP2_DEPTH_INDEX(depth))) ||
            !map_select_level(depth, false)) {
            continue;
        }

        for (int x = 0; x < map_width; x++) {
            for (int y = 0; y < map_height; y++) {
                map_cell_t *cell = MAP_CELL_GET_MIDDLE(x, y);
                for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                    for (int object_layer = LAYER_ITEM; object_layer <= LAYER_EFFECT;
                         object_layer++) {
                        if (!map_visibility_transient_layer(object_layer)) {
                            continue;
                        }
                        int layer = GET_MAP_LAYER(object_layer, sub_layer);
                        const map_visibility_fade_t *fade =
                            &map_cell_layer_record_read(cell, layer)->visibility;
                        if (!fade->initialized || !fade->authorized ||
                            map_cell_layer_record_read(cell, layer)->face == 0) {
                            continue;
                        }

                        uint8_t expected = UINT8_MAX;
                        if (fade->target_alpha != expected) {
                            fprintf(stderr,
                                    "map visibility test: target mismatch depth=%d x=%d y=%d "
                                    "layer=%d expected=%u got=%u\n",
                                    depth,
                                    x,
                                    y,
                                    object_layer,
                                    expected,
                                    fade->target_alpha);
                            success = false;
                        }

                        if (depth == 0 && x == center_view_x && y == center_view_y) {
                            center_item |= object_layer == LAYER_ITEM;
                            center_living |= object_layer == LAYER_LIVING;
                            center_effect |= object_layer == LAYER_EFFECT;
                        }
                    }
                }
            }
        }
    }

    if (!center_item || !center_living || !center_effect) {
        fprintf(stderr,
                "map visibility test: center records item=%d living=%d effect=%d\n",
                center_item,
                center_living,
                center_effect);
        success = false;
    }

    LastTick = initial_tick + MAP_VISIBILITY_FADE_DURATION_MS;
    map_animate();
    if (!map_select_level(0, true)) {
        return false;
    }

    map_cell_t *center = MAP_CELL_GET_MIDDLE(center_view_x, center_view_y);
    for (int object_layer = LAYER_ITEM; object_layer <= LAYER_EFFECT; object_layer++) {
        if (!map_visibility_transient_layer(object_layer)) {
            continue;
        }
        int layer = GET_MAP_LAYER(object_layer, MIN(MapData.player_sub_layer, NUM_SUB_LAYERS - 1));
        const map_visibility_fade_t *fade = &map_cell_layer_record_read(center, layer)->visibility;
        if (map_cell_layer_record_read(center, layer)->face == 0) {
            continue;
        }
        if (!fade->initialized || !fade->authorized || fade->alpha != UINT8_MAX) {
            fprintf(stderr,
                    "map visibility test: center layer %d did not remain opaque "
                    "after static interval (initialized=%d authorized=%d alpha=%u)\n",
                    object_layer,
                    fade->initialized,
                    fade->authorized,
                    fade->alpha);
            success = false;
        }
    }

    int item_sub_layer = 0;
    int item_layer = GET_MAP_LAYER(LAYER_ITEM, item_sub_layer);
    map_cell_layer_record_t *item = map_cell_layer_record(center, item_layer, false);
    while ((item == NULL || item->face == 0) && ++item_sub_layer < NUM_SUB_LAYERS) {
        item_layer = GET_MAP_LAYER(LAYER_ITEM, item_sub_layer);
        item = map_cell_layer_record(center, item_layer, false);
    }
    if (item == NULL || item->face == 0) {
        fprintf(stderr, "map visibility test: no center item for re-entry coverage\n");
        success = false;
    } else {
        uint16_t face = item->face;
        map_visibility_fade_revoke(&item->visibility, LastTick);
        LastTick += MAP_VISIBILITY_FADE_DURATION_MS;
        map_visibility_fade_advance(&item->visibility, LastTick);
        map_clear_expired_visibility_layer(center, item_sub_layer, LAYER_ITEM);
        item = map_cell_layer_record(center, item_layer, false);
        if (item == NULL || item->face != 0 || !item->visibility.initialized ||
            item->visibility.authorized || item->visibility.alpha != 0) {
            fprintf(stderr, "map visibility test: expired item tombstone was not retained\n");
            success = false;
        } else {
            item->face = face;
            map_visibility_authorize_record(item, false);
            if (item->visibility.alpha != 0 || item->visibility.target_alpha != UINT8_MAX) {
                fprintf(stderr, "map visibility test: re-entry did not begin at zero alpha\n");
                success = false;
            }
            LastTick += MAP_VISIBILITY_FADE_DURATION_MS / 2U;
            map_visibility_fade_advance(&item->visibility, LastTick);
            if (item->visibility.alpha != 128) {
                fprintf(stderr,
                        "map visibility test: half re-entry alpha expected 128 got %u\n",
                        item->visibility.alpha);
                success = false;
            }
            /* The retained deletion/restore comparison starts from a settled
             * opaque scene. Finish the real fade through the normal animator
             * after checking its midpoint; never force the endpoint alpha. */
            LastTick += MAP_VISIBILITY_FADE_DURATION_MS / 2U;
            map_animate();
            item = map_cell_layer_record(center, item_layer, false);
            if (item == NULL || item->face != face || !item->visibility.authorized ||
                item->visibility.alpha != UINT8_MAX || item->visibility.target_alpha != UINT8_MAX) {
                fprintf(stderr, "map visibility test: re-entry did not settle opaque at 250 ms\n");
                success = false;
            }
        }
    }

    success = map_visibility_local_player_cell_test() && success;

    /* Keep the simulated clock monotonic after advancing the fade interval. */
    return success;
}

/** Append one living-layer update to a production MAP2 test level. */
static const char *map_actor_relocation_test_case = "setup";

static void map_actor_relocation_test_actor(packet_struct *level,
                                            int x,
                                            int y,
                                            uint16_t face,
                                            uint8_t quick_pos,
                                            uint32_t actor_id,
                                            uint8_t probe) {
    uint8_t flags = 0;
    uint32_t flags2 = 0;
    if (quick_pos != 0) {
        flags |= MAP2_FLAG_MULTI;
    }
    if (actor_id != 0 || probe != 0) {
        flags |= MAP2_FLAG_MORE;
        flags2 |= MAP2_FLAG2_TARGET;
        if (probe != 0) {
            flags2 |= MAP2_FLAG2_PROBE;
        }
    }

    packet_writer_write_uint16(level, (uint16_t)(x << 11 | y << 6));
    packet_writer_write_uint8(level, 1);
    packet_writer_write_uint8(level, GET_MAP_LAYER(LAYER_LIVING, 0));
    packet_writer_write_uint16(level, face);
    packet_writer_write_uint8(level, 0);
    packet_writer_write_uint8(level, flags);
    if (quick_pos != 0) {
        packet_writer_write_uint8(level, quick_pos);
    }
    if (flags2 != 0) {
        packet_writer_write_uint32(level, flags2);
        packet_writer_write_uint32(level, actor_id);
        packet_writer_write_uint8(level, 0);
        if (probe != 0) {
            packet_writer_write_uint8(level, probe);
        }
    }
    packet_writer_write_uint8(level, 0);
}

/** Append one living-layer clear to a production MAP2 test level. */
static void map_actor_relocation_test_clear(packet_struct *level, int x, int y) {
    packet_writer_write_uint16(level, (uint16_t)(x << 11 | y << 6));
    packet_writer_write_uint8(level, 1);
    packet_writer_write_uint8(level, MAP2_LAYER_CLEAR);
    packet_writer_write_uint8(level, GET_MAP_LAYER(LAYER_LIVING, 0));
    packet_writer_write_uint8(level, 0);
}

/** Append one soft-FOW update to a production MAP2 test level. */
static void map_actor_relocation_test_fow(packet_struct *level, int x, int y) {
    packet_writer_write_uint16(level, (uint16_t)(x << 11 | y << 6 | MAP2_MASK_FOW));
    packet_writer_write_uint8(level, 1);
    packet_writer_write_uint8(level, 0);
    packet_writer_write_uint8(level, 0);
}

/** Frame one complete, same-map, or continuation MAP2 test packet. */
static packet_struct *map_actor_relocation_test_packet(uint8_t mapstat,
                                                       uint8_t posx,
                                                       uint8_t posy,
                                                       uint16_t continuation,
                                                       packet_struct *base,
                                                       packet_struct *upper) {
    packet_struct *packet = packet_new(0, 128, 128);
    packet_writer_write_uint8(packet, mapstat);
    if (mapstat != MAP_UPDATE_CMD_SAME && mapstat != MAP_UPDATE_CMD_PARTIAL) {
        packet_writer_write_cstring(packet, "actor relocation test");
        packet_writer_write_cstring(packet, "");
        packet_writer_write_cstring(packet, "none");
        packet_writer_write_uint8(packet, 0);
        packet_writer_write_uint8(packet, 0);
        packet_writer_write_cstring(packet, "");
        packet_writer_write_cstring(packet, "");
        packet_writer_write_cstring(packet, "");
        if (mapstat == MAP_UPDATE_CMD_NEW) {
            packet_writer_write_uint8(packet, (uint8_t)map_width);
            packet_writer_write_uint8(packet, (uint8_t)map_height);
        } else {
            packet_writer_write_uint8(packet, MAP_UPDATE_TILE_MIN);
            packet_writer_write_int8(packet, 0);
            packet_writer_write_int8(packet, 0);
            packet_writer_write_int8(packet, 0);
        }
    }
    packet_writer_write_uint8(packet, posx);
    packet_writer_write_uint8(packet, posy);
    packet_writer_write_uint8(packet, 0);
    packet_writer_write_uint16(packet, continuation);
    packet_writer_write_uint8(packet, upper != NULL ? 2 : 1);
    packet_writer_write_int8(packet, 0);
    packet_writer_write_uint32(packet, base != NULL ? base->len : 0);
    if (base != NULL) {
        packet_writer_write_packet(packet, base);
    }
    if (upper != NULL) {
        packet_writer_write_int8(packet, 1);
        packet_writer_write_uint32(packet, upper->len);
        packet_writer_write_packet(packet, upper);
    }
    return packet;
}

/** Send a generated packet through the normal decoder and release its writers. */
static bool map_actor_relocation_test_send(uint8_t mapstat,
                                           uint8_t posx,
                                           uint8_t posy,
                                           uint16_t continuation,
                                           packet_struct *base,
                                           packet_struct *upper) {
    packet_struct *packet =
        map_actor_relocation_test_packet(mapstat, posx, posy, continuation, base, upper);
    bool valid = packet_writer_finish(packet);
    if (valid) {
        socket_command_map_replay(packet->data, packet->len, 0);
    } else {
        fprintf(stderr,
                "map actor relocation test: %s packet writer failed "
                "(mapstat=%u continuation=%u)\n",
                map_actor_relocation_test_case,
                mapstat,
                continuation);
    }
    packet_free(packet);
    if (base != NULL) {
        packet_free(base);
    }
    if (upper != NULL) {
        packet_free(upper);
    }
    return valid;
}

/** Return one living record without creating test-only map state. */
static map_cell_layer_record_t *map_actor_relocation_test_record(int depth, int x, int y) {
    if (!map_select_level(depth, false)) {
        return NULL;
    }
    return map_cell_layer_record(MAP_CELL_GET_MIDDLE(x, y), GET_MAP_LAYER(LAYER_LIVING, 0), false);
}

/** Verify one actor pose and its interaction identity. */
static bool map_actor_relocation_test_pose(int depth,
                                           int x,
                                           int y,
                                           uint32_t actor_id,
                                           uint8_t alpha,
                                           bool authorized,
                                           uint8_t quick_pos) {
    map_cell_layer_record_t *record = map_actor_relocation_test_record(depth, x, y);
    if (record == NULL || record->face != 4 || record->visibility_actor_id != actor_id ||
        !record->visibility.initialized || record->visibility.alpha != alpha ||
        record->visibility.authorized != authorized || record->quick_pos != quick_pos) {
        fprintf(stderr,
                "map actor relocation test: %s pose mismatch depth=%d x=%d y=%d "
                "expected=(face=4 id=%" PRIu32 " alpha=%u authorized=%d quick=%u) "
                "got=(face=%d id=%" PRIu32 " initialized=%d alpha=%u authorized=%d quick=%u)\n",
                map_actor_relocation_test_case,
                depth,
                x,
                y,
                actor_id,
                alpha,
                authorized,
                quick_pos,
                record != NULL ? record->face : 0,
                record != NULL ? record->visibility_actor_id : 0,
                record != NULL && record->visibility.initialized,
                record != NULL ? record->visibility.alpha : 0,
                record != NULL && record->visibility.authorized,
                record != NULL ? record->quick_pos : 0);
        return false;
    }
    uint32_t interaction =
        map_cell_actor_record_read(MAP_CELL_GET_MIDDLE(x, y), 0)->target_object_count;
    if (interaction != actor_id) {
        fprintf(stderr,
                "map actor relocation test: %s interaction mismatch depth=%d x=%d y=%d "
                "expected=%" PRIu32 " got=%" PRIu32 "\n",
                map_actor_relocation_test_case,
                depth,
                x,
                y,
                actor_id,
                interaction);
        return false;
    }
    return true;
}

/** Verify no drawable or interactive living pose remains on one tile. */
static bool map_actor_relocation_test_absent(int depth, int x, int y) {
    map_cell_layer_record_t *record = map_actor_relocation_test_record(depth, x, y);
    map_cell_t *cell = MAP_CELL_GET_MIDDLE(x, y);
    uint32_t interaction = map_cell_actor_record_read(cell, 0)->target_object_count;
    uint8_t probe = map_cell_actor_record_read(cell, 0)->probe;
    bool absent = (record == NULL || record->face == 0) && interaction == 0 && probe == 0;
    if (!absent) {
        fprintf(stderr,
                "map actor relocation test: %s stale pose depth=%d x=%d y=%d "
                "face=%d interaction=%" PRIu32 " probe=%u\n",
                map_actor_relocation_test_case,
                depth,
                x,
                y,
                record != NULL ? record->face : 0,
                interaction,
                probe);
    }
    return absent;
}

/** Exercise the production painter and require its exact living-command count. */
static bool map_actor_relocation_test_draw(SDL_Surface *surface, uint64_t living) {
    map_benchmark_statistics_reset();
    map_draw_map(surface);
    map_benchmark_statistics_t statistics;
    map_benchmark_statistics_get(&statistics);
    bool success = statistics.map_draws == 1 && statistics.primary_map_draws == 1 &&
                   statistics.auxiliary_map_draws == 0 && statistics.living_commands == living &&
                   statistics.render_failures == 0;
    if (!success) {
        fprintf(stderr,
                "map actor relocation test: %s draw mismatch expected-living=%" PRIu64
                " got-living=%" PRIu64 " draws=%" PRIu64 " primary=%" PRIu64 " auxiliary=%" PRIu64
                " failures=%" PRIu64 "\n",
                map_actor_relocation_test_case,
                living,
                statistics.living_commands,
                statistics.map_draws,
                statistics.primary_map_draws,
                statistics.auxiliary_map_draws,
                statistics.render_failures);
    }
    return success;
}

/**
 * Switch the negotiated view to a look size. Like a SETUP reply, this leaves
 * the settings' pending map-size update set; applying it later only resends
 * the size the view already has.
 */
static void map_actor_relocation_test_view(int64_t look_width, int64_t look_height) {
    setting_set_int(OPT_CAT_MAP, OPT_MAP_WIDTH, look_width);
    setting_set_int(OPT_CAT_MAP, OPT_MAP_HEIGHT, look_height);
    map_update_size(MAP_LOOK_TO_WIRE_SIZE((int)look_width),
                    MAP_LOOK_TO_WIRE_SIZE((int)look_height));
}

/** Run the relocation suite on the current, square view. */
static bool map_actor_relocation_test_run(SDL_Surface *surface) {
#define MAP_ACTOR_RELOCATION_CHECKPOINT()                                     \
    do {                                                                      \
        if (!success) {                                                       \
            fprintf(stderr,                                                   \
                    "map actor relocation test: %s failed on a %dx%d view\n", \
                    map_actor_relocation_test_case,                           \
                    map_width,                                                \
                    map_height);                                              \
            goto done;                                                        \
        }                                                                     \
    } while (0)

    /* The server's player cell: mapx_2 and mapy_2, width / 2 and height / 2
     * on odd and even views alike. */
    const int center = map_width / 2;
    const uint8_t initial_position = (uint8_t)center;
    bool success = true;
    if (map_width != map_height) {
        fprintf(stderr,
                "map actor relocation test: needs a square view, not %dx%d\n",
                map_width,
                map_height);
        return false;
    }

    map_actor_relocation_test_case = "linked-depth locality";
    packet_struct *base = packet_new(0, 32, 32);
    packet_struct *upper = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, center, center, 4, 0, 0, 0);
    map_actor_relocation_test_actor(upper, center, center, 4, 0, 0, 0);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_NEW,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              upper);
    map_cell_layer_record_t *local = map_actor_relocation_test_record(0, center, center);
    map_cell_layer_record_t *linked = map_actor_relocation_test_record(1, center, center);
    success &= local != NULL && local->visibility_local_player &&
               local->visibility.alpha == UINT8_MAX && linked != NULL &&
               !linked->visibility_local_player && map_actor_relocation_test_draw(surface, 2);
    map_state_transaction_begin(false);
    map_clear_cell(center, center, false);
    success &= map_actor_relocation_test_absent(0, center, center);
    map_state_transaction_abort();
    local = map_actor_relocation_test_record(0, center, center);
    success &= local != NULL && local->face == 4 && local->visibility_local_player &&
               local->visibility.alpha == UINT8_MAX && local->visibility.authorized;
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    map_actor_relocation_test_case = "local SAME scroll";
    base = packet_new(0, 48, 48);
    map_actor_relocation_test_actor(base, center, center, 4, 0, 0, 0);
    map_actor_relocation_test_clear(base, center - 1, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position + 1,
                                              initial_position,
                                              0,
                                              base,
                                              NULL);
    local = map_actor_relocation_test_record(0, center, center);
    success &= local != NULL && local->visibility_local_player &&
               local->visibility.alpha == UINT8_MAX &&
               map_actor_relocation_test_absent(0, center - 1, center) &&
               map_actor_relocation_test_draw(surface, 1);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    map_actor_relocation_test_case = "local soft FOW";
    base = packet_new(0, 16, 16);
    map_actor_relocation_test_fow(base, center, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position + 1,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_absent(0, center, center) &&
               map_actor_relocation_test_draw(surface, 0);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    map_actor_relocation_test_case = "local explicit clear";
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, center, center, 4, 0, 0, 0);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_NEW,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL);
    base = packet_new(0, 16, 16);
    map_actor_relocation_test_clear(base, center, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_absent(0, center, center);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    const uint32_t actor_id = UINT32_C(0x10203040);
    int old_x = center - 2;
    int new_x = center - 1;
    map_actor_relocation_test_case = "CONNECTED actor relocation";
    base = packet_new(0, 1, 1);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_NEW,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL);
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, old_x, center, 4, 0, actor_id, 80);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL);
    LastTick += MAP_VISIBILITY_FADE_DURATION_MS / 2U;
    map_animate();
    success &= map_actor_relocation_test_pose(0, old_x, center, actor_id, 128, true, 0);
    base = packet_new(0, 48, 48);
    map_actor_relocation_test_clear(base, old_x, center);
    map_actor_relocation_test_actor(base, new_x, center, 4, 0, actor_id, 80);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_CONNECTED,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_absent(0, old_x, center) &&
               map_actor_relocation_test_pose(0, new_x, center, actor_id, 128, true, 0) &&
               map_actor_relocation_test_draw(surface, 1);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    map_actor_relocation_test_case = "stable actor clear-before-add";
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, old_x, center, 4, 0, actor_id, 80);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_NEW,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_pose(0, old_x, center, actor_id, UINT8_MAX, true, 0);
    base = packet_new(0, 48, 48);
    map_actor_relocation_test_clear(base, old_x, center);
    map_actor_relocation_test_actor(base, new_x, center, 4, 0, actor_id, 80);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_absent(0, old_x, center) &&
               map_actor_relocation_test_pose(0, new_x, center, actor_id, UINT8_MAX, true, 0) &&
               map_actor_relocation_test_draw(surface, 1);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    old_x = new_x;
    new_x = center + 1;
    map_actor_relocation_test_case = "stable actor add-before-clear multipart";
    base = packet_new(0, 48, 48);
    map_actor_relocation_test_actor(base, new_x, center, 4, 0x11, actor_id, 80);
    map_actor_relocation_test_clear(base, old_x, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_absent(0, old_x, center) &&
               map_actor_relocation_test_pose(0, new_x, center, actor_id, UINT8_MAX, true, 0x11);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    old_x = new_x;
    new_x = center + 2;
    map_actor_relocation_test_case = "stable actor multipart quick-pos change";
    base = packet_new(0, 48, 48);
    map_actor_relocation_test_clear(base, old_x, center);
    map_actor_relocation_test_actor(base, new_x, center, 4, 0x12, actor_id, 80);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_absent(0, old_x, center) &&
               map_actor_relocation_test_pose(0, new_x, center, actor_id, UINT8_MAX, true, 0x12);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    map_actor_relocation_test_case = "stable actor multipart reset";
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, new_x, center, 4, 0, actor_id, 80);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_pose(0, new_x, center, actor_id, UINT8_MAX, true, 0) &&
               map_actor_relocation_test_draw(surface, 1);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    const uint32_t replacement_id = UINT32_C(0x50607080);
    map_actor_relocation_test_case = "same-face different identity";
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, new_x, center, 4, 0, replacement_id, 75);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_pose(0, new_x, center, replacement_id, 0, true, 0) &&
               map_actor_relocation_test_draw(surface, 0);
    LastTick += MAP_VISIBILITY_FADE_DURATION_MS;
    map_animate();
    success &=
        map_actor_relocation_test_pose(0, new_x, center, replacement_id, UINT8_MAX, true, 0) &&
        map_actor_relocation_test_draw(surface, 1);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    map_actor_relocation_test_case = "authorized disappearance midpoint";
    base = packet_new(0, 16, 16);
    map_actor_relocation_test_clear(base, new_x, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL);
    map_cell_layer_record_t *departed = map_actor_relocation_test_record(0, new_x, center);
    success &=
        departed != NULL && departed->face == 4 && !departed->visibility.authorized &&
        departed->visibility.alpha == UINT8_MAX &&
        map_cell_actor_record_read(MAP_CELL_GET_MIDDLE(new_x, center), 0)->target_object_count ==
            0 &&
        map_cell_actor_record_read(MAP_CELL_GET_MIDDLE(new_x, center), 0)->probe == 0 &&
        map_actor_relocation_test_draw(surface, 1);
    LastTick += MAP_VISIBILITY_FADE_DURATION_MS / 2U;
    map_animate();
    departed = map_actor_relocation_test_record(0, new_x, center);
    success &= departed != NULL && departed->visibility.alpha == 127 &&
               map_actor_relocation_test_draw(surface, 1);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    int reentry_x = center + 3;
    map_actor_relocation_test_case = "delayed same-identity reentry";
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, reentry_x, center, 4, 0, replacement_id, 75);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_absent(0, new_x, center) &&
               map_actor_relocation_test_pose(0, reentry_x, center, replacement_id, 0, true, 0) &&
               map_actor_relocation_test_draw(surface, 0);
    LastTick += MAP_VISIBILITY_FADE_DURATION_MS;
    map_animate();
    success &=
        map_actor_relocation_test_pose(0, reentry_x, center, replacement_id, UINT8_MAX, true, 0);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    map_actor_relocation_test_case = "authorized disappearance expiry";
    base = packet_new(0, 16, 16);
    map_actor_relocation_test_clear(base, reentry_x, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL) &&
               map_actor_relocation_test_draw(surface, 1);
    LastTick += MAP_VISIBILITY_FADE_DURATION_MS / 2U;
    map_animate();
    departed = map_actor_relocation_test_record(0, reentry_x, center);
    success &= departed != NULL && departed->visibility.alpha == 127 &&
               map_actor_relocation_test_draw(surface, 1);
    LastTick += MAP_VISIBILITY_FADE_DURATION_MS / 2U;
    map_animate();
    success &= map_actor_relocation_test_absent(0, reentry_x, center) &&
               map_actor_relocation_test_draw(surface, 0);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

    const uint32_t continued_id = UINT32_C(0x90a0b0c0);
    old_x = center - 2;
    new_x = center + 2;
    map_actor_relocation_test_case = "buffered continuation abort";
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, old_x, center, 4, 0, continued_id, 60);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_NEW,
                                              initial_position,
                                              initial_position,
                                              0,
                                              base,
                                              NULL);
    base = packet_new(0, 16, 16);
    map_actor_relocation_test_clear(base, old_x, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              1,
                                              base,
                                              NULL) &&
               socket_command_map_buffered_generation_test_pending() &&
               map_actor_relocation_test_pose(0, old_x, center, continued_id, UINT8_MAX, true, 0);
    socket_command_map_abort_pending();
    success &= !socket_command_map_buffered_generation_test_pending() &&
               map_actor_relocation_test_pose(0, old_x, center, continued_id, UINT8_MAX, true, 0);
    MAP_ACTOR_RELOCATION_CHECKPOINT();
    map_actor_relocation_test_case = "buffered continuation publication";
    base = packet_new(0, 16, 16);
    map_actor_relocation_test_clear(base, old_x, center);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                              initial_position,
                                              initial_position,
                                              1,
                                              base,
                                              NULL);
    base = packet_new(0, 32, 32);
    map_actor_relocation_test_actor(base, new_x, center, 4, 0, continued_id, 60);
    success &= map_actor_relocation_test_send(MAP_UPDATE_CMD_PARTIAL,
                                              initial_position,
                                              initial_position,
                                              1,
                                              base,
                                              NULL) &&
               !socket_command_map_buffered_generation_test_pending() &&
               map_actor_relocation_test_absent(0, old_x, center) &&
               map_actor_relocation_test_pose(0, new_x, center, continued_id, UINT8_MAX, true, 0) &&
               map_actor_relocation_test_draw(surface, 1);
    MAP_ACTOR_RELOCATION_CHECKPOINT();

done:
    socket_command_map_abort_pending();
    map_select_level(0, true);
#undef MAP_ACTOR_RELOCATION_CHECKPOINT
    return success;
}

/** Verify decoder-to-painter actor relocation and disappearance semantics. */
bool widget_map_actor_relocation_test(void) {
    /* Exercise the primary world path. Auxiliary destinations deliberately
     * draw a second translucent living cue and have different command counts.
     * This surface belongs to the widget; the caller restores its fixture. */
    SDL_Surface *surface = cur_widget[MAP_ID] != NULL ? cur_widget[MAP_ID]->surface : NULL;
    if (surface == NULL) {
        return false;
    }

    /* Run on the fixture view and on the next larger look size, so odd and
     * even views are both covered; width - width / 2 - 1 missed the local
     * player only on even views. Switch sizes as a SETUP reply and the
     * settings change do: MAP2 is validated against the look size, and
     * clear_map() restores the view from it. */
    const int64_t look_width = setting_get_int(OPT_CAT_MAP, OPT_MAP_WIDTH);
    const int64_t look_height = setting_get_int(OPT_CAT_MAP, OPT_MAP_HEIGHT);
    bool success = map_actor_relocation_test_run(surface);
    map_actor_relocation_test_view(look_width + 1, look_height + 1);
    success = map_actor_relocation_test_run(surface) && success;
    map_actor_relocation_test_view(look_width, look_height);
    return success;
}

#ifdef ATRINIK_GPU_CONFORMANCE_TESTS
/** Find one closed-fixture command after the working painter list was consumed. */
static const map_render_command_t *map_floor_composition_command(int x, int layer) {
    const map_render_command_t *result = NULL;
    for (size_t index = 0; index < map_retained_primary_context.commands_num; index++) {
        const map_render_command_t *command = &map_retained_primary_context.commands[index];
        if (command->depth == 0 && command->sub_layer == 0 && command->tile_x - MAP_STARTX == x &&
            command->tile_y - MAP_STARTY == 10 && command->object_layer == layer) {
            if (result != NULL) {
                return NULL;
            }
            result = command;
        }
    }
    return result;
}

/** Capture final composed pixels, without attributing a mixed pixel to one owner. */
static bool map_floor_composition_capture(SDL_Surface *surface,
                                          bool retained,
                                          int marker_x,
                                          bool marker_present,
                                          int *pixel_x,
                                          int *pixel_y,
                                          uint8_t rgba[4]) {
    map_redraw_consume();
    map_redraw_request(retained ? MAP_REDRAW_REASON_ANIMATION : MAP_REDRAW_REASON_MAP_PACKET);
    map_benchmark_statistics_reset();
    if (!gpu_renderer_begin_frame()) {
        return false;
    }
    map_draw_map(surface);
    map_benchmark_statistics_t statistics;
    map_benchmark_statistics_get(&statistics);
    if (statistics.primary_map_draws != 1 || statistics.auxiliary_map_draws != 0 ||
        statistics.render_failures != 0 ||
        (retained && (statistics.animation_draws != 1 || statistics.reused_render_commands == 0 ||
                      statistics.compiled_render_commands != 0))) {
        return SDL_SetError("floor composition did not exercise its primary draw path");
    }
    const map_render_command_t *command = map_floor_composition_command(marker_x, LAYER_ITEM);
    if ((command != NULL) != marker_present) {
        return SDL_SetError("floor composition item command lifetime mismatch");
    }
    if (command != NULL) {
        *pixel_x = command->bounds_x + command->bounds_w / 2;
        *pixel_y = command->bounds_y + command->bounds_h / 3;
    }
    if (!gpu_renderer_draw_map(0.0f, 0.0f, (float)surface->w, (float)surface->h) ||
        !gpu_renderer_present()) {
        return false;
    }
    SDL_Surface *capture = gpu_renderer_readback(NULL);
    bool success =
        capture != NULL &&
        SDL_ReadSurfacePixel(capture, *pixel_x, *pixel_y, &rgba[0], &rgba[1], &rgba[2], &rgba[3]);
    SDL_DestroySurface(capture);
    if (success && !marker_present) {
        gpu_map_renderer_probe_t probe;
        success = gpu_map_renderer_probe(*pixel_x, *pixel_y, MAP2_DEPTH_INDEX(0), &probe) &&
                  probe.albedo[3] == UINT8_MAX && rgba[3] == UINT8_MAX;
        if (success) {
            uint16_t linear[3];
            lighting_tone_map_linear(probe.light[0], &probe.light[1], linear);
            for (size_t channel = 0; channel < 3; channel++) {
                unsigned tone = lighting_multiply_channel(probe.albedo[channel], linear[channel]);
                unsigned expected = (tone * probe.ground_coverage + 127U) / 255U;
                success &= rgba[channel] == expected;
            }
        }
        if (!success) {
            SDL_SetError("floor composition expired item did not reveal CPU-tone ground coverage");
        }
    }
    return success;
}

/** Exercise night decorations through sparse scroll, soft FOW, and retained draws. */
bool widget_map_floor_composition_test(void) {
    if (map_width != 17 || map_height != 17 || cur_widget[MAP_ID] == NULL ||
        cur_widget[MAP_ID]->surface == NULL || !map_select_level(0, false)) {
        return SDL_SetError("floor composition requires its closed primary fixture");
    }
    SDL_Surface *surface = cur_widget[MAP_ID]->surface;
    uint32_t initial_tick = LastTick;
    int initial_x = MapData.posx;
    int initial_y = MapData.posy;
    uint64_t item_identity = MAP_CELL_GET_MIDDLE(6, 10)->painter_identity;
    uint64_t mask_identity = MAP_CELL_GET_MIDDLE(10, 10)->painter_identity;
    const map_cell_actor_record_t *initial_actor =
        map_cell_actor_record_read(MAP_CELL_GET_MIDDLE(6, 10), 0);
    if (initial_actor->target_object_count != UINT32_C(0x11223344) || initial_actor->probe != 80) {
        return SDL_SetError("floor composition requires live interaction metadata before FOW");
    }
    uint8_t samples[4][4];
    bool success = true;
    int pixel_x = 0;
    int pixel_y = 0;

    /* Empty SAME payloads scroll cached records without resending their faces. */
    for (int step = 0; success && step < 3; step++) {
        int offset = step == 1 ? 1 : 0;
        int marker_x = 6 - offset;
        if (step != 0) {
            success = map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                                     (uint8_t)(initial_x + offset),
                                                     (uint8_t)initial_y,
                                                     0,
                                                     NULL,
                                                     NULL);
        }
        map_cell_t *item_cell = MAP_CELL_GET_MIDDLE(marker_x, 10);
        map_cell_t *mask_cell = MAP_CELL_GET_MIDDLE(10 - offset, 10);
        const map_cell_layer_record_t *item =
            map_cell_layer_record_read(item_cell, GET_MAP_LAYER(LAYER_ITEM, 0));
        success = success && item_cell->painter_identity == item_identity &&
                  mask_cell->painter_identity == mask_identity && item->face == 3 &&
                  item->visibility.authorized && item->visibility.alpha == UINT8_MAX &&
                  map_cell_layer_record_read(mask_cell, GET_MAP_LAYER(LAYER_FMASK, 0))->face == 2;
        uint8_t full[4];
        uint8_t retained[4];
        if (!success || !map_floor_composition_capture(surface,
                                                       false,
                                                       marker_x,
                                                       true,
                                                       &pixel_x,
                                                       &pixel_y,
                                                       full)) {
            success = false;
            break;
        }
        const map_render_command_t *item_command =
            map_floor_composition_command(marker_x, LAYER_ITEM);
        const map_render_command_t *mask_command =
            map_floor_composition_command(10 - offset, LAYER_FMASK);
        success = item_command != NULL && mask_command != NULL && !item_command->fogged &&
                  BIT_QUERY(item_command->effects.flags, SPRITE_FLAG_SMOOTH_DARK) &&
                  BIT_QUERY(mask_command->effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE) &&
                  map_floor_composition_capture(surface,
                                                true,
                                                marker_x,
                                                true,
                                                &pixel_x,
                                                &pixel_y,
                                                retained) &&
                  memcmp(full, retained, sizeof(full)) == 0;
    }
    if (!success) {
        SDL_SetError("floor composition sparse-scroll decoration retention failed");
        goto done;
    }

    packet_struct *base = packet_new(0, 16, 16);
    map_actor_relocation_test_fow(base, 6, 10);
    if (!map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                        (uint8_t)initial_x,
                                        (uint8_t)initial_y,
                                        0,
                                        base,
                                        NULL)) {
        success = false;
        goto done;
    }
    static const uint32_t elapsed[] = {0, 125, 249, 250};
    static const uint8_t alpha[] = {255, 127, 1, 0};
    for (size_t phase = 0; phase < arraysize(elapsed); phase++) {
        LastTick = initial_tick + elapsed[phase];
        map_animate();
        map_cell_t *cell = MAP_CELL_GET_MIDDLE(6, 10);
        const map_cell_layer_record_t *item =
            map_cell_layer_record_read(cell, GET_MAP_LAYER(LAYER_ITEM, 0));
        const map_cell_actor_record_t *actor = map_cell_actor_record_read(cell, 0);
        if (!cell->fow || item->visibility.authorized || actor->target_object_count != 0 ||
            actor->probe != 0 || actor->name[0] != '\0' ||
            (alpha[phase] != 0 && (item->face != 3 || item->visibility.alpha != alpha[phase])) ||
            (alpha[phase] == 0 && item->face != 0)) {
            success = SDL_SetError("floor composition FOW interaction/fade state failed at %u ms",
                                   elapsed[phase]);
            goto done;
        }
        uint8_t retained[4];
        if (!map_floor_composition_capture(surface,
                                           false,
                                           6,
                                           alpha[phase] != 0,
                                           &pixel_x,
                                           &pixel_y,
                                           samples[phase]) ||
            !map_floor_composition_capture(surface,
                                           true,
                                           6,
                                           alpha[phase] != 0,
                                           &pixel_x,
                                           &pixel_y,
                                           retained) ||
            memcmp(samples[phase], retained, sizeof(retained)) != 0) {
            success = SDL_SetError("floor composition full/retained pixels differ at %u ms",
                                   elapsed[phase]);
            goto done;
        }
        printf("{\"type\":\"floor-composition\",\"elapsed_ms\":%u,\"alpha\":%u,"
               "\"pixel\":[%d,%d],\"final_rgba\":[%u,%u,%u,%u]}\n",
               elapsed[phase],
               alpha[phase],
               pixel_x,
               pixel_y,
               samples[phase][0],
               samples[phase][1],
               samples[phase][2],
               samples[phase][3]);
    }
    bool distinct_contribution = false;
    for (size_t channel = 0; channel < 3; channel++) {
        distinct_contribution |= abs((int)samples[0][channel] - (int)samples[3][channel]) >= 16;
    }
    if (!distinct_contribution || samples[0][3] != UINT8_MAX || samples[1][3] != UINT8_MAX ||
        samples[2][3] != UINT8_MAX) {
        success =
            SDL_SetError("floor composition probe did not capture a distinct opaque fog item");
        goto done;
    }
    /* The tall item's upper pixel covers a still-visible neighboring floor.
     * Full FOW opacity and expired item provide independent contributor colors;
     * intermediate encoded-RGBA source-over must converge on that dark floor. */
    for (size_t phase = 1; phase < 3; phase++) {
        for (size_t channel = 0; channel < 3; channel++) {
            unsigned expected = ((unsigned)samples[0][channel] * alpha[phase] +
                                 (unsigned)samples[3][channel] * (255U - alpha[phase]) + 127U) /
                                255U;
            if (abs((int)samples[phase][channel] - (int)expected) > 2) {
                success = SDL_SetError(
                    "floor composition brightness pop at %u ms channel %zu: got %u expected %u",
                    elapsed[phase],
                    channel,
                    samples[phase][channel],
                    expected);
                goto done;
            }
        }
    }
    if (samples[3][3] != UINT8_MAX ||
        (samples[3][0] >= 150 && samples[3][1] >= 150 && samples[3][2] >= 150)) {
        success = SDL_SetError("floor composition background probe was not opaque night ground");
    }
done:
    LastTick = initial_tick;
    map_select_level(0, true);
    map_redraw_consume();
    return success;
}

typedef enum map_ground_coverage_draw {
    MAP_GROUND_COVERAGE_FULL,
    MAP_GROUND_COVERAGE_RETAINED_STABLE,
    MAP_GROUND_COVERAGE_RETAINED_CHANGED,
} map_ground_coverage_draw_t;

/** Draw the normal primary world and capture its complete composed target. */
static SDL_Surface *map_ground_coverage_capture(SDL_Surface *surface,
                                               map_ground_coverage_draw_t mode) {
    bool retained = mode != MAP_GROUND_COVERAGE_FULL;
    map_redraw_consume();
    map_redraw_request(retained ? MAP_REDRAW_REASON_ANIMATION : MAP_REDRAW_REASON_MAP_PACKET);
    map_benchmark_statistics_reset();
    if (!gpu_renderer_begin_frame()) {
        return NULL;
    }
    map_draw_map(surface);
    map_benchmark_statistics_t statistics;
    map_benchmark_statistics_get(&statistics);
    if (statistics.primary_map_draws != 1 || statistics.auxiliary_map_draws != 0 ||
        statistics.render_failures != 0 ||
        (retained && (statistics.animation_draws != 1 || statistics.reused_render_commands == 0 ||
                      (mode == MAP_GROUND_COVERAGE_RETAINED_STABLE &&
                       statistics.compiled_render_commands != 0)))) {
        SDL_SetError("ground coverage did not exercise the requested primary draw");
        return NULL;
    }
    if (!gpu_renderer_draw_map(0.0f, 0.0f, (float)surface->w, (float)surface->h) ||
        !gpu_renderer_present()) {
        return NULL;
    }
    SDL_Surface *readback = gpu_renderer_readback(NULL);
    SDL_Surface *rgba = readback != NULL ? SDL_ConvertSurface(readback, SDL_PIXELFORMAT_RGBA32) : NULL;
    SDL_DestroySurface(readback);
    return rgba;
}

/** Compare all actual framebuffer pixels, excluding allocator row padding. */
static bool map_ground_coverage_equal(const SDL_Surface *left, const SDL_Surface *right) {
    if (left == NULL || right == NULL || left->w != right->w || left->h != right->h) {
        return false;
    }
    for (int y = 0; y < left->h; y++) {
        if (memcmp((const uint8_t *)left->pixels + y * left->pitch,
                   (const uint8_t *)right->pixels + y * right->pitch,
                   (size_t)left->w * 4) != 0) {
            return false;
        }
    }
    return true;
}

/** Probe a known ground pixel and check post-tone coverage against the CPU oracle. */
static bool map_ground_coverage_sample(SDL_Surface *surface,
                                       int x, int y, int dx, int dy,
                                       gpu_map_renderer_probe_t *probe) {
    map_render_data_t data = {.world_surface = true, .primary_level = true, .depth = 0};
    map_setup_render_data(surface, &data, NULL, NULL, NULL, NULL);
    lighting_vertex_t vertex = map_lighting_vertex(surface, &data, MAP_STARTX + x, MAP_STARTY + y);
    if (!gpu_map_renderer_probe(vertex.x + dx, vertex.y + dy, MAP2_DEPTH_INDEX(0), probe) ||
        probe->albedo[0] != 192 || probe->albedo[1] != 192 || probe->albedo[2] != 192 ||
        probe->albedo[3] != UINT8_MAX || probe->final_color[3] != UINT8_MAX) {
        return SDL_SetError("ground coverage missing opaque floor at %d,%d offset %d,%d", x, y, dx, dy);
    }
    uint16_t linear[3];
    lighting_tone_map_linear(probe->light[0], &probe->light[1], linear);
    for (size_t channel = 0; channel < 3; channel++) {
        unsigned tone = lighting_multiply_channel(192, linear[channel]);
        unsigned expected = (tone * probe->ground_coverage + 127U) / 255U;
        if (probe->final_color[channel] != expected) {
            return SDL_SetError("ground coverage tone oracle at %d,%d channel %zu: got %u expected %u coverage %u",
                                x, y, channel, probe->final_color[channel], expected, probe->ground_coverage);
        }
    }
    return true;
}

/** One complete MAP2 update, deliberately independent of any light setter. */
static packet_struct *map_ground_coverage_floor(int x, int y) {
    packet_struct *level = packet_new(0, 32, 32);
    packet_writer_write_uint16(level, (uint16_t)(x << 11 | y << 6));
    packet_writer_write_uint8(level, 1);
    packet_writer_write_uint8(level, GET_MAP_LAYER(LAYER_FLOOR, 0));
    packet_writer_write_uint16(level, 1);
    packet_writer_write_uint8(level, 0);
    packet_writer_write_uint8(level, 0);
    packet_writer_write_uint8(level, 0);
    return level;
}

/** Light-only packets may create sample records, but must never invent ground. */
static packet_struct *map_ground_coverage_light(uint16_t red, uint16_t green, uint16_t blue) {
    packet_struct *level = packet_new(0, 128, 128);
    for (int x = 9; x <= 10; x++) {
        for (int y = 5; y <= 6; y++) {
            packet_writer_write_uint16(level, (uint16_t)(x << 11 | y << 6 | MAP2_MASK_LIGHT_LEVEL));
            packet_writer_write_uint16(level, 256);
            packet_writer_write_uint8(level, 0);
            packet_writer_write_uint8(level, MAP2_FLAG_EXT_LIGHT_RADIANCE_RGB16);
            packet_writer_write_uint8(level, 1);
            packet_writer_write_uint16(level, red);
            packet_writer_write_uint16(level, green);
            packet_writer_write_uint16(level, blue);
        }
    }
    return level;
}

/** Closed MAP2 fixture: ground topology, owner exclusions, and cache lifecycle. */
bool widget_map_ground_coverage_test(void) {
#define GROUND_CHECK(expression)                                                               \
    do {                                                                                        \
        if (!(expression)) {                                                                    \
            fprintf(stderr, "ground coverage checkpoint failed: %s: %s\n", #expression, SDL_GetError()); \
            success = false;                                                                    \
            goto done;                                                                          \
        }                                                                                       \
    } while (0)
    bool success = true;
    SDL_Surface *baseline = NULL;
    SDL_Surface *capture = NULL;
    SDL_Surface *other = NULL;
    SDL_Surface *surface = cur_widget[MAP_ID] != NULL ? cur_widget[MAP_ID]->surface : NULL;
    GROUND_CHECK(surface != NULL && map_width == 17 && map_height == 17 && map_select_level(0, false));
    const uint8_t posx = MapData.posx;
    const uint8_t posy = MapData.posy;
    gpu_map_renderer_probe_t boundary[3], sample, lit, explored;
    static const int offsets[3][2] = {{3, 2}, {6, 3}, {9, 5}};
    baseline = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
    GROUND_CHECK(baseline != NULL);
    for (size_t index = 0; index < arraysize(boundary); index++) {
        GROUND_CHECK(map_ground_coverage_sample(surface, 9, 5, offsets[index][0], offsets[index][1], &boundary[index]));
        /* Pixel centers on this half-cell quad have u=(dx/24+dy/12)/2.
         * Both right vertices are missing: coverage is 255*(1-2*u).
         * This analytic topology oracle is independent of uploaded coverage. */
        double u = ((offsets[index][0] + 0.5) / 24.0 + (offsets[index][1] + 0.5) / 12.0) / 2.0;
        int expected = (int)(255.0 * (1.0 - 2.0 * u) + 0.5);
        GROUND_CHECK(abs((int)boundary[index].ground_coverage - expected) <= 1);
    }
    GROUND_CHECK(boundary[0].ground_coverage > boundary[1].ground_coverage &&
                 boundary[1].ground_coverage > boundary[2].ground_coverage &&
                 boundary[2].ground_coverage > 0 && boundary[0].ground_coverage < UINT8_MAX &&
                 boundary[0].final_color[0] > boundary[2].final_color[0] + 32);
    GROUND_CHECK(map_ground_coverage_sample(surface, 7, 5, 0, 0, &sample) && sample.ground_coverage == UINT8_MAX);
    GROUND_CHECK(map_ground_coverage_sample(surface, 4, 4, 0, 0, &sample) && sample.ground_coverage > 210 && sample.final_color[0] > 100);
    GROUND_CHECK(map_ground_coverage_sample(surface, 4, 10, 0, 0, &sample) && sample.ground_coverage > 210 && sample.final_color[0] > 100);
    GROUND_CHECK(map_ground_coverage_sample(surface, 10, 11, 6, 3, &sample) && sample.ground_coverage > 0 && sample.ground_coverage < 200);

    /* Unknown geometry stays absent and the composed framebuffer stays black. */
    map_render_data_t data = {.world_surface = true, .primary_level = true, .depth = 0};
    map_setup_render_data(surface, &data, NULL, NULL, NULL, NULL);
    lighting_vertex_t unknown = map_lighting_vertex(surface, &data, MAP_STARTX + 10, MAP_STARTY + 5);
    uint8_t unknown_rgba[4];
    GROUND_CHECK(!map_cell_has_remembered_geometry(MAP_CELL_GET_MIDDLE(10, 5)) &&
                 SDL_ReadSurfacePixel(baseline, unknown.x, unknown.y, &unknown_rgba[0], &unknown_rgba[1], &unknown_rgba[2], &unknown_rgba[3]) &&
                 unknown_rgba[0] == 0 && unknown_rgba[1] == 0 && unknown_rgba[2] == 0);

    unsigned exclusions = 0, masks = 0;
    for (size_t index = 0; index < map_retained_primary_context.commands_num; index++) {
        const map_render_command_t *command = &map_retained_primary_context.commands[index];
        if (command->object_layer == LAYER_FMASK) {
            GROUND_CHECK(command->ground_coverage);
            masks++;
        }
        if (command->object_layer == LAYER_LIVING || command->object_layer == LAYER_WALL || command->roof) {
            GROUND_CHECK(!command->ground_coverage);
            int x = command->bounds_x + command->bounds_w / 2;
            int y = command->bounds_y + command->bounds_h / 3;
            GROUND_CHECK(gpu_map_renderer_probe(x, y, MAP2_DEPTH_INDEX(0), &sample) && sample.ground_coverage == UINT8_MAX);
            GROUND_CHECK(sample.albedo[0] == UINT8_MAX);
            exclusions |= command->object_layer == LAYER_LIVING ? 1U : (command->roof ? 4U : 2U);
        }
    }
    GROUND_CHECK(exclusions == 7 && masks == 1);
    capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_STABLE);
    GROUND_CHECK(map_ground_coverage_equal(baseline, capture));
    SDL_DestroySurface(capture);
    capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
    GROUND_CHECK(map_ground_coverage_equal(baseline, capture));
    SDL_DestroySurface(capture);
    capture = NULL;

    /* A scroll changes the projection origin and requires a full compilation.
     * Compare its next stable retained draw, then require exact scroll-back parity. */
    GROUND_CHECK(map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, (uint8_t)(posx + 1), posy, 0, NULL, NULL));
    capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
    other = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_STABLE);
    GROUND_CHECK(map_ground_coverage_equal(capture, other));
    SDL_DestroySurface(capture);
    SDL_DestroySurface(other);
    capture = other = NULL;
    GROUND_CHECK(map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0, NULL, NULL));
    capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
    GROUND_CHECK(map_ground_coverage_equal(baseline, capture));
    SDL_DestroySurface(capture);
    capture = NULL;

    /* Scalar/RGB and then hue-only updates preserve the independently known edge. */
    for (int hue = 0; hue < 2; hue++) {
        GROUND_CHECK(map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0,
                     map_ground_coverage_light(hue == 0 ? 256 : 32, hue == 0 ? 64 : 256, hue == 0 ? 32 : 64), NULL));
        capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_CHANGED);
        GROUND_CHECK(capture != NULL && map_ground_coverage_sample(surface, 9, 5, 6, 3, &lit));
        GROUND_CHECK(lit.ground_coverage == boundary[1].ground_coverage &&
                     memcmp(lit.light, boundary[1].light, sizeof(lit.light)) != 0 &&
                     memcmp(lit.final_color, boundary[1].final_color, sizeof(lit.final_color)) != 0 &&
                     !map_cell_has_remembered_geometry(MAP_CELL_GET_MIDDLE(10, 5)));
        if (hue == 1) {
            GROUND_CHECK(memcmp(lit.final_color, sample.final_color, sizeof(lit.final_color)) != 0);
        }
        sample = lit;
        other = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
        GROUND_CHECK(map_ground_coverage_equal(capture, other));
        SDL_DestroySurface(capture);
        SDL_DestroySurface(other);
        capture = other = NULL;
    }

    /* A layer-only exploration update must invalidate coverage even with no light update.
     * Probe retained state first so a full draw cannot prime its coverage cache. */
    GROUND_CHECK(map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0,
                                               map_ground_coverage_floor(10, 5), NULL));
    capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_CHANGED);
    GROUND_CHECK(capture != NULL && map_ground_coverage_sample(surface, 9, 5, 6, 3, &explored) &&
                 explored.ground_coverage > lit.ground_coverage + 32 &&
                 memcmp(explored.light, lit.light, sizeof(lit.light)) == 0);
    map_benchmark_statistics_t exploration_statistics;
    map_benchmark_statistics_get(&exploration_statistics);
    GROUND_CHECK(exploration_statistics.compiled_render_commands > 0);
    other = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
    GROUND_CHECK(map_ground_coverage_equal(capture, other));
    SDL_DestroySurface(capture);
    SDL_DestroySurface(other);
    capture = other = NULL;

    /* Soft FOW keeps remembered floor coverage; it does not make a new hole. */
    packet_struct *fow = packet_new(0, 32, 32);
    map_actor_relocation_test_fow(fow, 10, 5);
    GROUND_CHECK(map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0, fow, NULL));
    capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_CHANGED);
    GROUND_CHECK(capture != NULL && MAP_CELL_GET_MIDDLE(10, 5)->fow &&
                 map_cell_has_remembered_geometry(MAP_CELL_GET_MIDDLE(10, 5)) &&
                 map_ground_coverage_sample(surface, 9, 5, 6, 3, &sample) &&
                 sample.ground_coverage == explored.ground_coverage);
    other = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
    GROUND_CHECK(map_ground_coverage_equal(capture, other));
    printf("{\"type\":\"ground-coverage\",\"boundary\":[%u,%u,%u],\"explored\":%u,\"remembered\":%u,\"complete_frame_parity\":true}\n",
           boundary[0].ground_coverage, boundary[1].ground_coverage, boundary[2].ground_coverage,
           explored.ground_coverage, sample.ground_coverage);

done:
    SDL_DestroySurface(baseline);
    SDL_DestroySurface(capture);
    SDL_DestroySurface(other);
    map_select_level(0, true);
    map_redraw_consume();
#undef GROUND_CHECK
    return success;
}

/** Closed fixture markers use separate pixels over unobstructed neighboring ground. */
static const struct {
    int x, y, layer, face;
} map_soft_clear_markers[] = {
    {5, 10, LAYER_ITEM, 3},
    {12, 7, LAYER_ITEM2, 3},
    {10, 10, LAYER_LIVING, 2},
};

static const map_render_command_t *map_soft_clear_command(size_t marker, int scroll) {
    for (size_t index = 0; index < map_retained_primary_context.commands_num; index++) {
        const map_render_command_t *command = &map_retained_primary_context.commands[index];
        if (command->depth == 0 && command->sub_layer == 0 &&
            command->object_layer == map_soft_clear_markers[marker].layer &&
            command->tile_x - MAP_STARTX == map_soft_clear_markers[marker].x - scroll &&
            command->tile_y - MAP_STARTY == map_soft_clear_markers[marker].y) {
            return command;
        }
    }
    return NULL;
}

/** Reissue precisely the fixture's named actor, optionally with a new identity. */
static void map_soft_clear_actor(packet_struct *level, uint32_t identity) {
    packet_writer_write_uint16(level, (uint16_t)(10 << 11 | 10 << 6));
    packet_writer_write_uint8(level, 1);
    packet_writer_write_uint8(level, GET_MAP_LAYER(LAYER_LIVING, 0));
    packet_writer_write_uint16(level, 2);
    packet_writer_write_uint8(level, 0);
    packet_writer_write_uint8(level, MAP2_FLAG_NAME | MAP2_FLAG_MORE);
    packet_writer_write_cstring(level, "Soft clear actor");
    packet_writer_write_cstring(level, "ffffff");
    packet_writer_write_uint32(level, MAP2_FLAG2_TARGET | MAP2_FLAG2_PROBE);
    packet_writer_write_uint32(level, identity);
    packet_writer_write_uint8(level, 0);
    packet_writer_write_uint8(level, 80);
    packet_writer_write_uint8(level, 0);
}

/** Change only hidden scalar/RGB samples, never a face or visibility flag. */
static void map_soft_clear_recolor(packet_struct *level) {
    for (size_t marker = 0; marker < arraysize(map_soft_clear_markers); marker++) {
        int x = map_soft_clear_markers[marker].x;
        int y = map_soft_clear_markers[marker].y;
        packet_writer_write_uint16(level, (uint16_t)(x << 11 | y << 6 | MAP2_MASK_LIGHT_LEVEL));
        packet_writer_write_uint16(level, 4096);
        packet_writer_write_uint8(level, 0);
        packet_writer_write_uint8(level, MAP2_FLAG_EXT_LIGHT_RADIANCE_RGB16);
        packet_writer_write_uint8(level, 1);
        packet_writer_write_uint16(level, 32);
        packet_writer_write_uint16(level, 256);
        packet_writer_write_uint16(level, 4096);
    }
}

static bool map_soft_clear_pixels(SDL_Surface *capture, int pixels[3][2], uint8_t rgba[3][4]) {
    if (capture == NULL) {
        return false;
    }
    for (size_t marker = 0; marker < arraysize(map_soft_clear_markers); marker++) {
        if (!SDL_ReadSurfacePixel(capture,
                                  pixels[marker][0],
                                  pixels[marker][1],
                                  &rgba[marker][0],
                                  &rgba[marker][1],
                                  &rgba[marker][2],
                                  &rgba[marker][3])) {
            return false;
        }
    }
    return true;
}

/** Prove ordinary soft-clear continuity using pre-clear contributors, not FOW colors. */
bool widget_map_soft_clear_fade_test(uint8_t *snapshot, size_t snapshot_size) {
#define SOFT_CLEAR_CHECK(expression)                                  \
    do {                                                              \
        if (!(expression)) {                                          \
            fprintf(stderr,                                           \
                    "soft-clear fade variant %d checkpoint %s: %s\n", \
                    variant,                                          \
                    #expression,                                      \
                    SDL_GetError());                                  \
            success = false;                                          \
            goto done;                                                \
        }                                                             \
    } while (0)
    static const uint32_t elapsed[] = {0, 125, 249, 250};
    static const uint8_t opacity[] = {255, 127, 1, 0};
    static const uint8_t partial_opacity[] = {128, 64, 1, 0};
    const uint32_t saved_tick = LastTick;
    bool success = true;
    int variant = -1;
    SDL_Surface *capture = NULL, *full = NULL;
    SDL_Surface *surface = cur_widget[MAP_ID] != NULL ? cur_widget[MAP_ID]->surface : NULL;
    SOFT_CLEAR_CHECK(surface != NULL && snapshot != NULL && map_width == 17 && map_height == 17);

    /* Each replay starts from the same closed, fully authorized publication:
     * 0 baseline; 1 hidden recolor after clear; 2 clear+recolor in one packet;
     * 3 scroll; 4 partial entry; 5 authored alpha; 6 identical positive update. */
    for (variant = 0; variant < 7; variant++) {
        LastTick = saved_tick;
        socket_command_map_replay(snapshot, snapshot_size, 0);
        SOFT_CLEAR_CHECK(map_select_level(0, false));
        uint8_t posx = MapData.posx, posy = MapData.posy;
        int pixels[3][2];
        uint8_t authorized[3][4], before_clear[3][4], samples[4][3][4];
        capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
        SOFT_CLEAR_CHECK(capture != NULL);
        for (size_t marker = 0; marker < arraysize(map_soft_clear_markers); marker++) {
            const map_render_command_t *command = map_soft_clear_command(marker, 0);
            SOFT_CLEAR_CHECK(command != NULL && !command->fogged);
            pixels[marker][0] = command->bounds_x + command->bounds_w / 2;
            /* The short actor's upper interior pixel projects onto ground whose
             * light quad excludes its own cleared cell. This keeps partial-alpha
             * continuity independent of a legitimate background-light change. */
            pixels[marker][1] = command->bounds_y + (marker == 2 ? 2 : command->bounds_h / 3);
            gpu_map_renderer_probe_t probe;
            SOFT_CLEAR_CHECK(gpu_map_renderer_probe(pixels[marker][0],
                                                    pixels[marker][1],
                                                    MAP2_DEPTH_INDEX(0),
                                                    &probe) &&
                             probe.albedo[0] == 255 && probe.albedo[3] == 255 &&
                             probe.ground_coverage == 255 && probe.final_color[3] == 255);
            uint16_t linear[3];
            lighting_tone_map_linear(probe.light[0], &probe.light[1], linear);
            for (size_t channel = 0; channel < 3; channel++) {
                SOFT_CLEAR_CHECK(probe.final_color[channel] ==
                                 lighting_multiply_channel(probe.albedo[channel], linear[channel]));
            }
            SOFT_CLEAR_CHECK(probe.final_color[0] > 20 &&
                             probe.final_color[0] > probe.final_color[2] + 8);
        }
        SOFT_CLEAR_CHECK(map_soft_clear_pixels(capture, pixels, authorized));
        memcpy(before_clear, authorized, sizeof(before_clear));
        const map_cell_actor_record_t *actor =
            map_cell_actor_record_read(MAP_CELL_GET_MIDDLE(10, 10), 0);
        SOFT_CLEAR_CHECK(actor->target_object_count == UINT32_C(0x11223344) && actor->probe == 80 &&
                         strcmp(actor->name, "Soft clear actor") == 0);
        SDL_DestroySurface(capture);
        capture = NULL;

        if (variant >= 4) {
            packet_struct *level = packet_new(0, 64, 64);
            if (variant == 5) {
                packet_writer_write_uint16(level, (uint16_t)(5 << 11 | 10 << 6));
                packet_writer_write_uint8(level, 1);
                packet_writer_write_uint8(level, GET_MAP_LAYER(LAYER_ITEM, 0));
                packet_writer_write_uint16(level, 3);
                packet_writer_write_uint8(level, 0);
                packet_writer_write_uint8(level, MAP2_FLAG_MORE);
                packet_writer_write_uint32(level, MAP2_FLAG2_ALPHA);
                packet_writer_write_uint8(level, 80);
                packet_writer_write_uint8(level, 0);
            } else {
                map_soft_clear_actor(level,
                                     variant == 4 ? UINT32_C(0x55667788) : UINT32_C(0x11223344));
            }
            SOFT_CLEAR_CHECK(
                map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0, level, NULL));
            if (variant == 4) {
                LastTick += 125;
                map_animate();
                const map_cell_layer_record_t *record =
                    map_cell_layer_record_read(MAP_CELL_GET_MIDDLE(10, 10),
                                               GET_MAP_LAYER(LAYER_LIVING, 0));
                SOFT_CLEAR_CHECK(record->visibility.alpha == 128 && record->visibility.authorized);
            }
            capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_CHANGED);
            SOFT_CLEAR_CHECK(map_soft_clear_pixels(capture, pixels, before_clear));
            full = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
            SOFT_CLEAR_CHECK(map_ground_coverage_equal(capture, full));
            if (variant == 6) {
                SOFT_CLEAR_CHECK(memcmp(before_clear, authorized, sizeof(authorized)) == 0);
            }
            SDL_DestroySurface(capture);
            SDL_DestroySurface(full);
            capture = full = NULL;
        }

        if (variant == 6) {
            /* A truncated publication containing a clear must not alter the
             * published record or its last successful presentation. */
            packet_struct *invalid = packet_new(0, 16, 16);
            packet_writer_write_uint16(invalid, (uint16_t)(10 << 11 | 10 << 6 | MAP2_MASK_CLEAR));
            packet_writer_write_uint8(invalid, 0);
            SOFT_CLEAR_CHECK(
                map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0, invalid, NULL));
            actor = map_cell_actor_record_read(MAP_CELL_GET_MIDDLE(10, 10), 0);
            SOFT_CLEAR_CHECK(!MAP_CELL_GET_MIDDLE(10, 10)->fow &&
                             actor->target_object_count == UINT32_C(0x11223344));
            capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_STABLE);
            uint8_t after_invalid[3][4];
            SOFT_CLEAR_CHECK(map_soft_clear_pixels(capture, pixels, after_invalid) &&
                             memcmp(after_invalid, before_clear, sizeof(before_clear)) == 0);
            SDL_DestroySurface(capture);
            capture = NULL;
        }

        uint32_t revoked_at = LastTick;
        packet_struct *clear = packet_new(0, 128, 128);
        for (size_t marker = 0; marker < arraysize(map_soft_clear_markers); marker++) {
            packet_writer_write_uint16(clear,
                                       (uint16_t)(map_soft_clear_markers[marker].x << 11 |
                                                  map_soft_clear_markers[marker].y << 6 |
                                                  MAP2_MASK_CLEAR));
        }
        if (variant == 2) {
            map_soft_clear_recolor(clear);
        }
        SOFT_CLEAR_CHECK(
            map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0, clear, NULL));
        capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_CHANGED);
        SOFT_CLEAR_CHECK(map_soft_clear_pixels(capture, pixels, samples[0]) &&
                         memcmp(before_clear, samples[0], sizeof(before_clear)) == 0);
        full = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
        SOFT_CLEAR_CHECK(map_ground_coverage_equal(capture, full));
        SDL_DestroySurface(capture);
        SDL_DestroySurface(full);
        capture = full = NULL;

        int scroll = variant == 3 ? 1 : 0;
        if (variant == 1) {
            packet_struct *level = packet_new(0, 128, 128);
            map_soft_clear_recolor(level);
            SOFT_CLEAR_CHECK(
                map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0, level, NULL));
        } else if (scroll != 0) {
            SOFT_CLEAR_CHECK(map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME,
                                                            (uint8_t)(posx + 1),
                                                            posy,
                                                            0,
                                                            NULL,
                                                            NULL));
            for (size_t marker = 0; marker < arraysize(map_soft_clear_markers); marker++) {
                pixels[marker][0] -= MAP_TILE_YOFF;
                pixels[marker][1] -= MAP_TILE_XOFF;
            }
        }
        for (size_t phase = 0; phase < arraysize(elapsed); phase++) {
            LastTick = revoked_at + elapsed[phase];
            map_animate();
            /* A changed projection requires one full compilation; other changes
             * exercise retained invalidation before any full publication. */
            bool projection_changed = scroll != 0 && phase == 0;
            capture = map_ground_coverage_capture(surface,
                                                  projection_changed
                                                      ? MAP_GROUND_COVERAGE_FULL
                                                      : MAP_GROUND_COVERAGE_RETAINED_CHANGED);
            SOFT_CLEAR_CHECK(map_soft_clear_pixels(capture, pixels, samples[phase]));
            full =
                map_ground_coverage_capture(surface,
                                            projection_changed ? MAP_GROUND_COVERAGE_RETAINED_STABLE
                                                               : MAP_GROUND_COVERAGE_FULL);
            SOFT_CLEAR_CHECK(map_ground_coverage_equal(capture, full));
            for (size_t marker = 0; marker < arraysize(map_soft_clear_markers); marker++) {
                map_cell_t *cell = MAP_CELL_GET_MIDDLE(map_soft_clear_markers[marker].x - scroll,
                                                       map_soft_clear_markers[marker].y);
                const map_cell_layer_record_t *record = map_cell_layer_record_read(
                    cell,
                    GET_MAP_LAYER(map_soft_clear_markers[marker].layer, 0));
                uint8_t expected =
                    variant == 4 && marker == 2 ? partial_opacity[phase] : opacity[phase];
                SOFT_CLEAR_CHECK(cell->fow && !record->visibility.authorized &&
                                 (expected == 0
                                      ? record->face == 0
                                      : record->face == map_soft_clear_markers[marker].face &&
                                            record->visibility.alpha == expected));
                if (marker == 2) {
                    actor = map_cell_actor_record_read(cell, 0);
                    SOFT_CLEAR_CHECK(actor->target_object_count == 0 && actor->probe == 0 &&
                                     actor->name[0] == '\0');
                    map_lighting_diagnostic_t diagnostic;
                    SOFT_CLEAR_CHECK(
                        map_lighting_diagnostic_get(0, 10 - scroll, 10, 0, true, &diagnostic) &&
                        diagnostic.fogged && !diagnostic.received &&
                        !diagnostic.working_available && !diagnostic.presentation_available);
                }
                SOFT_CLEAR_CHECK(samples[phase][marker][3] == 255);
            }
            if (phase == 0) {
                SOFT_CLEAR_CHECK(memcmp(before_clear, samples[0], sizeof(before_clear)) == 0);
            }
            SDL_DestroySurface(capture);
            SDL_DestroySurface(full);
            capture = full = NULL;
        }
        for (size_t marker = 0; marker < arraysize(map_soft_clear_markers); marker++) {
            bool contrast = false;
            for (size_t channel = 0; channel < 3; channel++) {
                contrast |=
                    abs((int)authorized[marker][channel] - (int)samples[3][marker][channel]) >= 8;
            }
            SOFT_CLEAR_CHECK(contrast);
            for (size_t phase = 0; phase < 3; phase++) {
                unsigned alpha =
                    variant == 4 && marker == 2 ? partial_opacity[phase] : opacity[phase];
                if (variant == 5 && marker == 0) {
                    alpha = MIN(alpha, 80U);
                }
                for (size_t channel = 0; channel < 3; channel++) {
                    unsigned expected =
                        ((unsigned)authorized[marker][channel] * alpha +
                         (unsigned)samples[3][marker][channel] * (255U - alpha) + 127U) /
                        255U;
                    SOFT_CLEAR_CHECK(abs((int)samples[phase][marker][channel] - (int)expected) <=
                                     2);
                }
            }
        }
        if (variant == 1) {
            /* Re-entry under the new blue sample must discard the expired
             * warm receipt even when the stable image asset is unchanged. */
            packet_struct *level = packet_new(0, 128, 128);
            packet_writer_write_uint16(level, (uint16_t)(10 << 11 | 10 << 6 | MAP2_MASK_FOW));
            packet_writer_write_uint8(level, 0);
            packet_writer_write_uint8(level, 0);
            packet_writer_write_uint8(level, 0);
            map_soft_clear_actor(level, UINT32_C(0x55667788));
            SOFT_CLEAR_CHECK(
                map_actor_relocation_test_send(MAP_UPDATE_CMD_SAME, posx, posy, 0, level, NULL));
            LastTick += MAP_VISIBILITY_FADE_DURATION_MS;
            map_animate();
            capture = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_RETAINED_CHANGED);
            SOFT_CLEAR_CHECK(capture != NULL);
            gpu_map_renderer_probe_t probe;
            SOFT_CLEAR_CHECK(
                gpu_map_renderer_probe(pixels[2][0], pixels[2][1], MAP2_DEPTH_INDEX(0), &probe) &&
                probe.albedo[0] == 255 && probe.albedo[1] == 255 && probe.albedo[2] == 255 &&
                probe.final_color[2] > probe.final_color[0] + 16);
            uint16_t linear[3];
            lighting_tone_map_linear(probe.light[0], &probe.light[1], linear);
            for (size_t channel = 0; channel < 3; channel++) {
                SOFT_CLEAR_CHECK(probe.final_color[channel] ==
                                 lighting_multiply_channel(255, linear[channel]));
            }
            full = map_ground_coverage_capture(surface, MAP_GROUND_COVERAGE_FULL);
            SOFT_CLEAR_CHECK(map_ground_coverage_equal(capture, full));
            SDL_DestroySurface(capture);
            SDL_DestroySurface(full);
            capture = full = NULL;
        }
        printf("{\"type\":\"soft-clear-fade\",\"variant\":%d,\"markers\":3,\"preclear_continuity\":"
               "true,\"blend_oracle\":true,\"frame_parity\":true}\n",
               variant);
    }

done:
    SDL_DestroySurface(capture);
    SDL_DestroySurface(full);
    LastTick = saved_tick;
    map_select_level(0, true);
    map_redraw_consume();
#undef SOFT_CLEAR_CHECK
    return success;
}

/** Report only values allowed by the existing visibility-redacted diagnostic. */
static void map_edge_lighting_vertex(const char *phase, int marker, int x, int y) {
    map_lighting_diagnostic_t value;
    bool available = map_lighting_diagnostic_get(0, x, y, 0, true, &value);
    printf("{\"type\":\"edge-lighting-vertex\",\"phase\":\"%s\",\"marker\":%d,"
           "\"tile\":[%d,%d],\"available\":%s,\"weight\":%u",
           phase,
           marker,
           x,
           y,
           available ? "true" : "false",
           (unsigned)map_visibility_window_weight(x, y, map_width, map_height));
    if (available) {
        printf(",\"visible\":%s,\"fogged\":%s,\"remembered\":%s,\"reasons\":%u",
               value.visible ? "true" : "false",
               value.fogged ? "true" : "false",
               value.remembered ? "true" : "false",
               value.reasons);
        if (value.visible && !value.fogged) {
            printf(",\"received\":%s,\"received_scalar\":%d,\"received_rgb\":[%d,%d,%d],"
                   "\"working_available\":%s,\"working_scalar\":%u,\"working_rgb\":[%u,%u,%u],"
                   "\"presentation_available\":%s,\"presentation_rgb\":[%u,%u,%u]",
                   value.received ? "true" : "false",
                   value.received_scalar,
                   value.received_rgb[0],
                   value.received_rgb[1],
                   value.received_rgb[2],
                   value.working_available ? "true" : "false",
                   value.working_scalar,
                   value.working_rgb[0],
                   value.working_rgb[1],
                   value.working_rgb[2],
                   value.presentation_available ? "true" : "false",
                   value.presentation_rgb[0],
                   value.presentation_rgb[1],
                   value.presentation_rgb[2]);
        }
    }
    printf("}\n");
}

/** Closed fixture only: compare fixed sprite-foot and projected ground rows. */
bool widget_map_edge_lighting_test(void) {
    static const int markers[3][2] = {{3, 16}, {8, 15}, {13, 14}};
    static const int vertices[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    static const uint8_t marker_albedo[4] = {255, 192, 128, 255};
    static const uint8_t ground_albedo[4] = {192, 192, 192, 255};
    gpu_map_renderer_probe_t baseline[3][3];
    if (map_width != 17 || map_height != 17 || cur_widget[MAP_ID] == NULL ||
        cur_widget[MAP_ID]->surface == NULL || image_get_sprite(3) == NULL) {
        return SDL_SetError("edge lighting fixture requires its primary surface and marker face");
    }
    SDL_Surface *surface = cur_widget[MAP_ID]->surface;
    for (int phase = 0; phase < 2; phase++) {
        const char *phase_name = phase == 0 ? "full" : "retained";
        map_redraw_consume();
        map_redraw_request(phase == 0 ? MAP_REDRAW_REASON_MAP_PACKET : MAP_REDRAW_REASON_ANIMATION);
        map_benchmark_statistics_reset();
        map_draw_map(surface);
        map_benchmark_statistics_t statistics;
        map_benchmark_statistics_get(&statistics);
        if (statistics.primary_map_draws != 1 || statistics.auxiliary_map_draws != 0 ||
            statistics.render_failures != 0 ||
            (phase == 1 &&
             (statistics.animation_draws != 1 || statistics.reused_render_commands == 0 ||
              statistics.compiled_render_commands != 0))) {
            return SDL_SetError(
                "edge lighting fixture did not exercise the requested primary draw");
        }
        image_face_statistics_t assets;
        image_face_statistics_get(&assets);
        if (assets.pending != 0) {
            return SDL_SetError("edge lighting fixture has pending assets");
        }
        for (int marker = 0; marker < 3; marker++) {
            const map_render_command_t *command = NULL;
            size_t matches = 0;
            for (size_t index = 0; index < map_retained_primary_context.commands_num; index++) {
                const map_render_command_t *candidate =
                    &map_retained_primary_context.commands[index];
                if (candidate->depth == 0 && candidate->object_layer == LAYER_WALL &&
                    candidate->tile_x - MAP_STARTX == markers[marker][0] &&
                    candidate->tile_y - MAP_STARTY == markers[marker][1] &&
                    candidate->source == image_get_sprite(3)->bitmap) {
                    command = candidate;
                    matches++;
                }
            }
            if (matches != 1 || command->fogged || command->ground ||
                !BIT_QUERY(command->effects.flags, SPRITE_FLAG_SMOOTH_DARK) ||
                BIT_QUERY(command->effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE)) {
                return SDL_SetError(
                    "edge lighting marker %d has no unique visible fixed-row command",
                    marker);
            }
            for (size_t vertex = 0; vertex < arraysize(vertices); vertex++) {
                map_edge_lighting_vertex(phase_name,
                                         marker,
                                         markers[marker][0] + vertices[vertex][0],
                                         markers[marker][1] + vertices[vertex][1]);
            }
            gpu_map_renderer_probe_t samples[3];
            for (int sample = 0; sample < 3; sample++) {
                int x = command->bounds_x + command->bounds_w / 2;
                int y = command->bounds_y + command->bounds_h * (sample == 0 ? 1 : 2) / 3;
                if (sample == 2) {
                    x = command->bounds_x + command->bounds_w + 4;
                }
                gpu_map_renderer_probe_t *probe = &samples[sample];
                if (!gpu_map_renderer_probe(x, y, MAP2_DEPTH_INDEX(0), probe)) {
                    return SDL_SetError("edge lighting marker %d sample %d has no valid owner row",
                                        marker,
                                        sample);
                }
                printf("{\"type\":\"edge-lighting\",\"phase\":\"%s\",\"marker\":%d,"
                       "\"tile\":[%d,%d],\"sample\":%d,\"pixel\":[%d,%d],"
                       "\"record_identity\":%" PRIu64
                       ",\"cell_generation\":%u,\"cell_revision\":%u,"
                       "\"flags\":%u,\"submitted_foot_y\":%d,\"sample_y\":%d,\"lighting_key\":%u,"
                       "\"albedo\":[%u,%u,%u,%u],\"cpu_reconstructed_light\":[%u,%u,%u,%u],"
                       "\"final_rgba\":[%u,%u,%u,%u],\"installed\":%" PRIu64 ",\"pending\":%zu}\n",
                       phase_name,
                       marker,
                       markers[marker][0],
                       markers[marker][1],
                       sample,
                       x,
                       y,
                       command->record_identity,
                       command->cell_generation,
                       command->cell_revision,
                       (unsigned)command->effects.flags,
                       command->effects.smooth_dark_y,
                       probe->sample_y,
                       probe->lighting_key,
                       probe->albedo[0],
                       probe->albedo[1],
                       probe->albedo[2],
                       probe->albedo[3],
                       probe->light[0],
                       probe->light[1],
                       probe->light[2],
                       probe->light[3],
                       probe->final_color[0],
                       probe->final_color[1],
                       probe->final_color[2],
                       probe->final_color[3],
                       assets.installed_total,
                       assets.pending);
                const uint8_t *expected_albedo = sample == 2 ? ground_albedo : marker_albedo;
                int expected_y =
                    sample == 2 ? y : MAX(0, MIN(surface->h - 1, command->effects.smooth_dark_y));
                if (memcmp(probe->albedo, expected_albedo, sizeof(probe->albedo)) != 0 ||
                    probe->sample_y != expected_y) {
                    return SDL_SetError(
                        "edge lighting marker %d sample %d selected unexpected albedo or row",
                        marker,
                        sample);
                }
                if (phase == 0) {
                    baseline[marker][sample] = *probe;
                } else if (memcmp(&baseline[marker][sample], probe, sizeof(*probe)) != 0) {
                    return SDL_SetError(
                        "edge lighting marker %d sample %d changed on retained redraw",
                        marker,
                        sample);
                }
            }
            if (samples[0].lighting_key != samples[1].lighting_key ||
                memcmp(samples[0].light, samples[1].light, sizeof(samples[0].light)) != 0) {
                return SDL_SetError("edge lighting marker %d did not retain one vertical foot row",
                                    marker);
            }
        }
    }
    map_redraw_consume();
    return true;
}
#endif

bool widget_map_projection_contract_test(void) {
    int saved_width = map_width;
    int saved_height = map_height;
    size_t saved_level = current_level_index;
    uint16_t saved_mask = map_level_mask;
    map_cell_store_t *saved_cells = cells;
    map_cell_store_t *saved_base = level_cells[MAP2_DEPTH_INDEX(0)];

    map_render_data_t classification = {.ground_pass = true};
    map_cell_layer_record_t classification_record = {0};
    bool success = map_object_uses_projected_lighting(&classification, &classification_record);
    classification.ground_pass = false;
    success =
        success && !map_object_uses_projected_lighting(&classification, &classification_record);
    classification_record.roof = true;
    success =
        success && map_object_uses_projected_lighting(&classification, &classification_record);

    map_width = MAP_WIRE_SIZE_MAX;
    map_height = MAP_WIRE_SIZE_MAX;
    current_level_index = MAP2_DEPTH_INDEX(0);
    map_level_mask = UINT16_C(1) << current_level_index;
    level_cells[current_level_index] = NULL;
    success = success && map_select_level(0, true);
    SDL_Surface *surface = success ? SDL_CreateSurface(320, 240, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (surface == NULL) {
        success = false;
    } else {
        map_render_data_t data = {.world_surface = true};
        int x, y, w, h;
        map_setup_render_data(surface, &data, &x, &y, &w, &h);
        success = x == data.midx - map_width / 2 && y == data.midy - map_height / 2 &&
                  w - x == map_width && h - y == map_height;
        const int corners[4][2] = {{x, y}, {x, h - 1}, {w - 1, y}, {w - 1, h - 1}};
        for (size_t i = 0; i < arraysize(corners) && success; i++) {
            data.x = corners[i][0];
            data.y = corners[i][1];
            success = map_should_draw(surface, &data);
        }

        SDL_Surface *tile = SDL_CreateSurface(32, 32, SDL_PIXELFORMAT_RGBA32);
        sprite_struct sprite = {.bitmap = tile};
        sprite_struct *saved_sprite = FaceList[1].sprite;
        uint8_t saved_height_diff = MapData.height_diff;
        map_render_context_t context = {0};
        size_t physical_index =
            (size_t)MAP_STARTY * (map_width * MAP_FOW_SIZE) + (size_t)MAP_STARTX;
        map_cell_t *cell = map_cell_store_slot(cells, physical_index, true);
        map_cell_layer_record_t *floor =
            map_cell_layer_record(cell, GET_MAP_LAYER(LAYER_FLOOR, 0), true);
        map_cell_layer_record_t *wall =
            map_cell_layer_record(cell, GET_MAP_LAYER(LAYER_WALL, 0), true);
        map_cell_layer_record_t *roof =
            map_cell_layer_record(cell, GET_MAP_LAYER(LAYER_ITEM, 0), true);
        if (tile == NULL || cell == NULL || floor == NULL || wall == NULL || roof == NULL) {
            success = false;
        } else {
            FaceList[1].sprite = &sprite;
            MapData.height_diff = 0;
            floor->face = 1;
            wall->face = 1;
            roof->face = 1;
            roof->roof = 1;
            roof->visibility = (map_visibility_fade_t){
                .initialized = true,
                .authorized = true,
                .alpha = UINT8_MAX,
                .from_alpha = UINT8_MAX,
                .target_alpha = UINT8_MAX,
            };
            map_render_data_t production = {
                .cell = cell,
                .render_context = &context,
                .x = MAP_STARTX,
                .y = MAP_STARTY,
                .xpos = 64,
                .ypos = 64,
                .midx = MAP_STARTX,
                .midy = MAP_STARTY,
                .sub_layer = 0,
                .smooth_lighting = true,
                .defer_rendering = true,
                .world_surface = true,
                .primary_level = true,
            };
            production.layer = LAYER_FLOOR;
            production.ground_pass = true;
            draw_map_object(surface, &production);
            production.layer = LAYER_ITEM;
            production.ground_pass = false;
            draw_map_object(surface, &production);
            production.layer = LAYER_WALL;
            draw_map_object(surface, &production);
            success =
                success && context.commands_num == 3 &&
                BIT_QUERY(context.commands[0].effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE) &&
                BIT_QUERY(context.commands[1].effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE) &&
                BIT_QUERY(context.commands[2].effects.flags, SPRITE_FLAG_SMOOTH_DARK) &&
                !BIT_QUERY(context.commands[2].effects.flags, SPRITE_FLAG_SMOOTH_DARK_SURFACE);

            map_cell_light_record_t *light = map_cell_light_record(cell, 0, true);
            uint8_t saved_fow = cell->fow;
            uint16_t saved_radiance = light != NULL ? light->radiance : 0;
            if (light == NULL) {
                success = false;
            } else {
                cell->fow = true;
                light->radiance = 0;

                map_render_context_t remembered_context = {0};
                map_render_data_t remembered = production;
                remembered.render_context = &remembered_context;
                remembered.layer = LAYER_FLOOR;
                remembered.ground_pass = false;
                remembered.smooth_lighting = false;
                remembered.lightmap_pending = false;
                draw_map_object(surface, &remembered);
                uint8_t expected_dark_level =
                    (UINT8_MAX - lighting_radiance_to_level(MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE)) *
                    DARK_LEVELS / UINT8_MAX;
                success =
                    success && remembered_context.commands_num == 1 &&
                    BIT_QUERY(remembered_context.commands[0].effects.flags, SPRITE_FLAG_DARK) &&
                    remembered_context.commands[0].effects.dark_level == expected_dark_level;

                map_render_data_t lighting = {
                    .midx = MAP_STARTX,
                    .midy = MAP_STARTY,
                    .primary_level = true,
                    .depth = 0,
                };
                lighting_vertex_t remembered_vertex =
                    map_lighting_vertex(surface, &lighting, MAP_STARTX, MAP_STARTY);
                success = success &&
                          remembered_vertex.scalar == MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE &&
                          remembered_vertex.red == MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE &&
                          remembered_vertex.green == MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE &&
                          remembered_vertex.blue == MAP_VISIBILITY_MEMORY_FLOOR_RADIANCE;

                /* The normal discrete command path must ignore old daylight
                 * once a soft clear revoked the tile's light knowledge. */
                light->radiance = UINT16_MAX;
                light->known = 0;
                remembered_context.commands_num = 0;
                draw_map_object(surface, &remembered);
                success =
                    success && remembered_context.commands_num == 1 &&
                    remembered_context.commands[0].effects.dark_level == expected_dark_level &&
                    light->radiance == UINT16_MAX && !light->known;
                light->radiance = 0;

                cell->fow = false;
                remembered_context.commands_num = 0;
                draw_map_object(surface, &remembered);
                success = success && remembered_context.commands_num == 1 &&
                          remembered_context.commands[0].effects.dark_level ==
                              (UINT8_MAX - lighting_radiance_to_level(
                                               map_visibility_add_player_radiance(0, 256))) *
                                  DARK_LEVELS / UINT8_MAX;
                lighting_vertex_t visible_vertex =
                    map_lighting_vertex(surface, &lighting, MAP_STARTX, MAP_STARTY);
                success =
                    success &&
                    visible_vertex.scalar ==
                        map_visibility_add_player_radiance(0, map_visibility_field_weight(0, 0));

                /* Production light vertices must feather each side even when
                 * authoritative daylight or colored samples reach the window
                 * boundary. Neither the cache nor the interior is attenuated. */
                const int edge_offsets[4][2] = {
                    {-map_width / 2, 0},
                    {map_width / 2, 0},
                    {0, -map_height / 2},
                    {0, map_height / 2},
                };
                for (size_t side = 0; side < arraysize(edge_offsets); side++) {
                    for (int step = 0; step <= 2; step++) {
                        int dx = edge_offsets[side][0];
                        int dy = edge_offsets[side][1];
                        dx += dx < 0 ? step : dx > 0 ? -step : 0;
                        dy += dy < 0 ? step : dy > 0 ? -step : 0;
                        int sample_x = lighting.midx + dx;
                        int sample_y = lighting.midy + dy;
                        map_cell_t *edge_cell = MAP_CELL_GET_MUTABLE(sample_x, sample_y);
                        map_cell_light_record_t *edge_light =
                            map_cell_light_record(edge_cell, 0, true);
                        edge_light->known = 1;
                        edge_light->radiance = 2048;
                        edge_light->rgb_explicit = 1;
                        edge_light->rgb_radiance[0] = 2048;
                        edge_light->rgb_radiance[1] = 1024;
                        edge_light->rgb_radiance[2] = 512;
                        lighting_vertex_t edge =
                            map_lighting_vertex(surface, &lighting, sample_x, sample_y);
                        uint16_t weight = step == 0 ? 0 : step == 1 ? 16 : 256;
                        success = success && edge.scalar == 2048 * weight / 256 &&
                                  edge.red == 2048 * weight / 256 &&
                                  edge.green == 1024 * weight / 256 &&
                                  edge.blue == 512 * weight / 256 && edge_light->radiance == 2048 &&
                                  edge_light->rgb_radiance[0] == 2048;
                        /* The brightest signed base normalizes with its hue. */
                        edge_light->radiance = INT16_MAX;
                        edge_light->rgb_radiance[0] = INT16_MAX;
                        edge_light->rgb_radiance[1] = 16384;
                        edge_light->rgb_radiance[2] = 8192;
                        edge = map_lighting_vertex(surface, &lighting, sample_x, sample_y);
                        success =
                            success && edge.scalar == 2048 * weight / 256 &&
                            edge.red == 2048 * weight / 256 && edge.green == 1024 * weight / 256 &&
                            edge.blue == 512 * weight / 256 && edge_light->radiance == INT16_MAX &&
                            edge_light->rgb_radiance[0] == INT16_MAX;
                    }
                }

                cell->fow = saved_fow;
                light->radiance = saved_radiance;
                free(remembered_context.commands);
            }
        }
        FaceList[1].sprite = saved_sprite;
        MapData.height_diff = saved_height_diff;
        free(context.commands);
        map_cell_store_clear_slot(cells, physical_index);
        SDL_DestroySurface(tile);
        SDL_DestroySurface(surface);
    }

    map_cell_store_destroy(level_cells[current_level_index]);
    level_cells[current_level_index] = saved_base;
    cells = saved_cells;
    map_width = saved_width;
    map_height = saved_height;
    current_level_index = saved_level;
    map_level_mask = saved_mask;
    return success;
}

bool widget_map_retained_visibility_test_set(bool visible) {
    if (!map_select_level(0, false)) {
        return false;
    }

    int x = map_width * MAP_FOW_SIZE / 2;
    int y = map_height * MAP_FOW_SIZE / 2;
    map_cell_t *cell = MAP_CELL_GET(x, y);
    uint8_t expected_layers = 0;
    bool changed = false;
    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        for (int object_layer = LAYER_ITEM; object_layer <= LAYER_EFFECT; object_layer++) {
            if (!map_visibility_transient_layer(object_layer)) {
                continue;
            }
            int layer = GET_MAP_LAYER(object_layer, sub_layer);
            map_cell_layer_record_t *record = map_cell_layer_record(cell, layer, false);
            if (record == NULL || record->face == 0 || !record->visibility.initialized ||
                !record->visibility.authorized) {
                continue;
            }
            expected_layers |= UINT8_C(1) << (object_layer - LAYER_ITEM);
            uint8_t alpha = visible ? UINT8_MAX : 0;
            changed |= record->visibility.alpha != alpha;
            record->visibility.alpha = alpha;
        }
    }
    uint8_t required_layers = (UINT8_C(1) << (LAYER_ITEM - LAYER_ITEM)) |
                              (UINT8_C(1) << (LAYER_LIVING - LAYER_ITEM)) |
                              (UINT8_C(1) << (LAYER_EFFECT - LAYER_ITEM));
    if ((expected_layers & required_layers) != required_layers || !changed) {
        return false;
    }

    map_cell_presentation_changed(map_cache_physical_index(x, y));
    map_animation_redraw_request(LAYER_LIVING);
    return true;
}

void widget_map_animation_test_add(int type,
                                   int x_offset,
                                   int y_offset,
                                   int sub_layer,
                                   int depth,
                                   int value,
                                   uint32_t elapsed_ms) {
    HARD_ASSERT(type == ANIM_DAMAGE || type == ANIM_KILL);
    HARD_ASSERT(elapsed_ms <= 850 && elapsed_ms <= LastTick);
    HARD_ASSERT(sub_layer >= 0 && sub_layer < NUM_SUB_LAYERS);
    HARD_ASSERT(depth >= -MAP2_MAX_DEPTH && depth <= MAP2_MAX_DEPTH);
    map_animation_test_expected_depth = depth;
    map_animation_test_expected_sub_layer = sub_layer;

    map_anim_t *anim = map_anims_add(type,
                                     map_width / 2 + x_offset,
                                     map_height / 2 + y_offset,
                                     sub_layer,
                                     depth,
                                     value);
    anim->start_tick -= elapsed_ms;
    anim->last_tick -= elapsed_ms;
}

/** Find a screen point that the production hit-test resolves to one tile. */
static bool widget_map_click_test_find_point(widgetdata *widget, int target_x, int target_y) {
    if (widget == NULL || widget->surface == NULL || cur_widget[MAP_ID] == NULL) {
        return false;
    }

    map_render_data_t data = {.world_surface = true};
    int x, y, w, h;
    map_setup_render_data(widget->surface, &data, &x, &y, &w, &h);
    if (target_x < x || target_x >= w || target_y < y || target_y >= h) {
        return false;
    }

    data.x = target_x;
    data.y = target_y;
    if (!map_should_draw(widget->surface, &data)) {
        return false;
    }

    double zoom = setting_get_int(OPT_CAT_MAP, OPT_MAP_ZOOM) / 100.0;
    data.xpos *= zoom;
    data.ypos *= zoom;

    if (map_cell_layer_record_read(data.cell, 0)->face != 0) {
        int height = get_top_floor_height(data.cell, MapData.player_sub_layer);
        data.ypos = (data.ypos - height * zoom) + data.player_height_offset * zoom;
    }

    uint32_t stretch = 0;
    int16_t max_height = 0;
    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        int16_t height = map_cell_layer_record_read(data.cell, sub_layer * NUM_LAYERS)->height;
        if (height > max_height) {
            max_height = height;
            stretch = map_cell_sublayer_record_read(data.cell, sub_layer)->stretch;
        }
    }

    int stretch_height = (stretch >> 24) & 0xff;
    int displayed_width = MAX(1, (int)(widget->surface->w * zoom));
    int displayed_height = MAX(1, (int)(widget->surface->h * zoom));
    int left = MAX(0, data.xpos);
    int top = MAX(0, data.ypos);
    int right = MIN(displayed_width - 1, data.xpos + (int)(MAP_TILE_POS_XOFF * zoom));
    int bottom =
        MIN(displayed_height - 1, data.ypos + (int)((MAP_TILE_YOFF + stretch_height) * zoom));

    for (int local_x = left; local_x <= right; local_x++) {
        for (int local_y = top; local_y <= bottom; local_y++) {
            int found_x = -1;
            int found_y = -1;
            if (mouse_to_tile_coords(widget_x(widget) + local_x,
                                     widget_y(widget) + local_y,
                                     &found_x,
                                     &found_y) &&
                found_x == target_x && found_y == target_y) {
                return true;
            }
        }
    }

    return false;
}

typedef struct widget_map_click_test_case {
    const char *name;
    bool fow;
    bool structural_fow;
    bool face;
    bool black;
    int height;
    uint32_t stretch;
    bool height_diff;
    bool expected;
} widget_map_click_test_case_t;

/** Exercise click-to-move hit-testing against cached map presentation states. */
bool widget_map_fog_click_test(widgetdata *widget) {
    if (widget == NULL || widget->surface == NULL || map_width < 4 || map_height < 4) {
        return false;
    }

    size_t saved_level_index = current_level_index;
    map_cell_store_t *saved_cells_pointer = cells;
    map_cell_store_t *saved_base_cells = level_cells[MAP2_DEPTH_INDEX(0)];
    if (!map_select_level(0, false)) {
        return false;
    }

    const int target_x = map_width * (MAP_FOW_SIZE / 2) + 7;
    const int target_y = map_height * (MAP_FOW_SIZE / 2) + 7;
    size_t cell_count = (size_t)map_width * MAP_FOW_SIZE * (size_t)map_height * MAP_FOW_SIZE;
    map_cell_store_t *test_cells = map_cell_store_create(cell_count);
    level_cells[MAP2_DEPTH_INDEX(0)] = test_cells;
    cells = test_cells;
    map_cell_t *cell = MAP_CELL_GET_MUTABLE(target_x, target_y);
    bool saved_height_diff = MapData.height_diff;
    int64_t saved_zoom = setting_get_int(OPT_CAT_MAP, OPT_MAP_ZOOM);
    double saved_widget_zoom = widget->zoom;
    int saved_widget_zoom_x = widget->zoom_x;
    int saved_widget_zoom_y = widget->zoom_y;
    widgetdata *saved_map_widget = cur_widget[MAP_ID];
    cur_widget[MAP_ID] = widget;

    static const int zooms[] = {75, 100, 125};
    static const widget_map_click_test_case_t cases[] = {
        {"remembered-fog", true, true, true, false, 75, 0, false, true},
        {"blank-fog", true, false, false, false, 0, 0, false, true},
        {"black", false, false, true, true, 0, 0, false, true},
        {"stretched-fog", true, false, false, false, 1, UINT32_C(0x02030401), false, true},
        {"height-difference", true, true, true, false, 75, 0, true, false},
    };

    bool success = true;
    for (size_t case_index = 0; case_index < arraysize(cases) && success; case_index++) {
        const widget_map_click_test_case_t *test_case = &cases[case_index];
        for (size_t zoom_index = 0; zoom_index < arraysize(zooms); zoom_index++) {
            setting_set_int(OPT_CAT_MAP, OPT_MAP_ZOOM, zooms[zoom_index]);
            widget_set_zoom(widget, zooms[zoom_index] / 100.0);

            map_cell_release_contents(cell);
            memset(cell, 0, sizeof(*cell));
            cell->fow = test_case->fow;
            cell->structural_fow = test_case->structural_fow;
            map_cell_layer_record_t *floor =
                map_cell_layer_record(cell, GET_MAP_LAYER(LAYER_FLOOR, 0), true);
            floor->face = test_case->face ? 1 : 0;
            floor->height = test_case->height;
            cell->render_max_height = test_case->height;
            map_cell_sublayer_record(cell, 0, true)->stretch = test_case->stretch;
            if (test_case->black) {
                map_cell_light_record_t *light = map_cell_light_record(cell, 0, true);
                light->known = 1;
                light->radiance = 0;
            }
            MapData.height_diff = test_case->height_diff;

            bool hit = widget_map_click_test_find_point(widget, target_x, target_y);
            if (hit != test_case->expected) {
                fprintf(stderr,
                        "map click test: case=%s zoom=%d expected=%d got=%d\n",
                        test_case->name,
                        zooms[zoom_index],
                        test_case->expected,
                        hit);
                success = false;
            }
        }
    }

    if (success) {
        int outside = widget->surface->w + MAP_TILE_POS_XOFF;
        if (mouse_to_tile_coords(widget_x(widget) - outside,
                                 widget_y(widget) - outside,
                                 NULL,
                                 NULL) ||
            mouse_to_tile_coords(widget_x(widget) + outside,
                                 widget_y(widget) + outside,
                                 NULL,
                                 NULL)) {
            fprintf(stderr, "map click test: out-of-bounds point resolved to a tile\n");
            success = false;
        }
    }

    setting_set_int(OPT_CAT_MAP, OPT_MAP_ZOOM, saved_zoom);
    widget->zoom = saved_widget_zoom;
    widget->zoom_x = saved_widget_zoom_x;
    widget->zoom_y = saved_widget_zoom_y;
    MapData.height_diff = saved_height_diff;
    map_cell_store_destroy(test_cells);
    level_cells[MAP2_DEPTH_INDEX(0)] = saved_base_cells;
    cur_widget[MAP_ID] = saved_map_widget;
    current_level_index = saved_level_index;
    cells = saved_cells_pointer;

    return success;
}

/** Decode the actual production SELECT emitted by a cycle-key press. */
static bool map_target_cycle_test_packet(const map_target_struct *expected) {
    packet_struct *packet = map_interaction_test_target_packet;
    if (packet == NULL || packet->type != SERVER_CMD_TARGET) {
        return false;
    }
    packet_reader_t reader;
    packet_reader_init_at(&reader, packet->data, packet->len, 0);
    uint8_t subtype = packet_reader_read_uint8(&reader);
    if (expected == NULL) {
        return subtype == CMD_TARGET_CLEAR && packet_reader_finish(&reader);
    }
    uint8_t x = packet_reader_read_uint8(&reader), y = packet_reader_read_uint8(&reader);
    int8_t depth = packet_reader_read_int8(&reader);
    uint32_t count = packet_reader_read_uint32(&reader);
    return packet_reader_finish(&reader) && subtype == CMD_TARGET_MAPXY &&
           x == expected->x && y == expected->y && depth == expected->depth &&
           count == expected->count;
}

/** Publish an acknowledgement through the complete production TARGET decoder. */
static void map_target_cycle_test_reply_type(const map_target_struct *target,
                                             bool truncated,
                                             uint8_t code) {
    packet_struct *packet = packet_new(0, 32, 32);
    packet_writer_write_uint8(packet, code);
    packet_writer_write_cstring(packet, "ffffff");
    packet_writer_write_cstring(packet, "Cycle actor");
    packet_writer_write_uint8(packet, 1);
    packet_writer_write_uint32(packet, target != NULL ? target->count : 0);
    packet_writer_write_int8(packet, target != NULL ? target->depth : 0);
    packet_writer_write_uint8(packet, 0);
    packet_writer_write_uint8(packet, 0);
    socket_command_target(packet->data, packet->len - (truncated ? 1 : 0), 0);
    packet_free(packet);
}

static void map_target_cycle_test_reply(const map_target_struct *target, bool truncated) {
    map_target_cycle_test_reply_type(target, truncated,
                                    target != NULL ? CMD_TARGET_ENEMY : CMD_TARGET_SELF);
}

/** Every user press remains retryable even when no TARGET reply arrives. */
static bool map_target_cycle_test_press(uint8_t is_friend, const map_target_struct *expected) {
    int sent = map_interaction_test_targets;
    map_target_handle(is_friend);
    return map_interaction_test_targets == sent + 1 && map_target_cycle_test_packet(expected);
}

/** A dropped class switch cannot make an empty friend list retain an enemy. */
static bool map_target_cycle_class_test(const map_target_struct *enemy,
                                        const map_target_struct *friendly) {
    size_t saved_level = current_level_index;
    map_cell_store_t *saved_cells = cells;
    map_select_level(friendly->depth, false);
    map_cell_t *cell = MAP_CELL_GET_MUTABLE(MAP_STARTX + friendly->x,
                                          MAP_STARTY + friendly->y);
    map_cell_actor_record_t *actor = map_cell_actor_record(cell, 0, false);
    map_cell_layer_record_t *record = map_cell_layer_record(cell, GET_MAP_LAYER(LAYER_LIVING, 0), false);
    uint8_t saved_friend = actor->target_is_friend;
    bool saved_authorized = record->visibility.authorized;
    actor->target_is_friend = 1;

    map_target_cycle_test_reply(NULL, false);
    bool success = map_target_cycle_test_press(0, enemy);
    map_target_cycle_test_reply(enemy, false);
    success &= cpl.target_code == CMD_TARGET_ENEMY && cpl.target_is_friend == 0;
    /* No response for this friend SELECT: the same server tick drops it. */
    success &= map_target_cycle_test_press(1, friendly);
    success &= cpl.target_code == CMD_TARGET_ENEMY && cpl.target_is_friend == 0;
    Client_Player before = cpl;
    map_target_cycle_test_reply_type(friendly, true, CMD_TARGET_FRIEND);
    success &= memcmp(&cpl, &before, sizeof(cpl)) == 0;
    record->visibility.authorized = false;
    success &= map_target_cycle_test_press(1, NULL);
    /* CLEAR is retryable until the complete SELF result resets selection. */
    success &= map_target_cycle_test_press(1, NULL);
    map_target_cycle_test_reply(NULL, false);
    success &= cpl.target_actor_count == 0 && cpl.target_relative_depth == 0 &&
               cpl.target_code == CMD_TARGET_SELF && cpl.target_is_friend == 0;
    int sent = map_interaction_test_targets;
    map_target_handle(1);
    success &= map_interaction_test_targets == sent;

    /* Complete acknowledgements for either friendly wire code commit the
     * friend class. Issuing an enemy SELECT cannot change that class. */
    record->visibility.authorized = true;
    const uint8_t codes[] = {CMD_TARGET_NEUTRAL, CMD_TARGET_FRIEND};
    for (size_t index = 0; index < arraysize(codes); index++) {
        success &= map_target_cycle_test_press(1, friendly);
        map_target_cycle_test_reply_type(friendly, false, codes[index]);
        success &= cpl.target_code == codes[index] && cpl.target_is_friend == 1;
        success &= map_target_cycle_test_press(0, enemy);
        success &= cpl.target_is_friend == 1;
        map_target_cycle_test_reply(NULL, false);
        success &= cpl.target_is_friend == 0;
    }

    /* With combat force the wire display can remain NEUTRAL while MAP2
     * classifies that NPC as an enemy. An empty friend cycle must still clear
     * the actual selected identity; wire class equality is not an admission. */
    actor->target_is_friend = 0;
    map_target_cycle_test_reply_type(friendly, false, CMD_TARGET_NEUTRAL);
    success &= cpl.target_is_friend == 1;
    success &= map_target_cycle_test_press(1, NULL);
    map_target_cycle_test_reply(NULL, false);
    sent = map_interaction_test_targets;
    map_target_handle(1);
    success &= map_interaction_test_targets == sent;

    actor->target_is_friend = saved_friend;
    record->visibility.authorized = saved_authorized;
    current_level_index = saved_level;
    cells = saved_cells;
    return success;
}

/** Exercise rapid presses and missing replies without an optimistic cursor. */
static bool map_target_cycle_test(void) {
    Client_Player saved_player = cpl;
    bool saved_active = map_interaction_test_active;
    int saved_targets = map_interaction_test_targets;
    packet_struct *saved_packet = map_interaction_test_target_packet;
    map_interaction_test_target_packet = NULL;
    map_interaction_test_active = true;
    map_interaction_test_targets = 0;
    UT_array *targets = map_target_collect(0);
    size_t length = utarray_len(targets);
    if (length > 1) {
        utarray_sort(targets, map_target_cmp);
    }
    bool success = length >= 3;
    if (success) {
        const map_target_struct *first = (const map_target_struct *)utarray_eltptr(targets, 0);
        const map_target_struct *second = (const map_target_struct *)utarray_eltptr(targets, 1);
        const map_target_struct *third = (const map_target_struct *)utarray_eltptr(targets, 2);
        const map_target_struct *last = (const map_target_struct *)utarray_eltptr(targets, length - 1);
        map_target_cycle_test_reply(NULL, false);
        /* Even a stale optimistic index cannot move the acknowledged anchor. */
        cpl.target_object_index = length + 3;
        success &= map_target_cycle_test_press(0, first);
        success &= map_target_cycle_test_press(0, first);
        success &= cpl.target_actor_count == 0 && cpl.target_relative_depth == 0;

        map_target_cycle_test_reply(first, false);
        success &= map_target_cycle_test_press(0, second);
        /* The second selection is dropped; another press retries it, and a
         * truncated reply cannot publish an anchor or skip to the third. */
        success &= map_target_cycle_test_press(0, second);
        map_target_cycle_test_reply(second, true);
        success &= cpl.target_actor_count == first->count &&
                   cpl.target_relative_depth == first->depth;
        success &= map_target_cycle_test_press(0, second);
        map_target_cycle_test_reply(second, false);
        success &= map_target_cycle_test_press(0, third);

        /* Manual selection changes the next actor; end-of-list wraps directly. */
        map_target_cycle_test_reply(last, false);
        success &= map_target_cycle_test_press(0, first);
        map_target_cycle_test_reply(second, false);
        success &= map_target_cycle_test_press(0, third);

        /* SELF from rejection or CLEAR starts from the first current identity.
         * No absent reply can wedge subsequent user presses. */
        send_target(-1, -1, 0, 0);
        success &= map_target_cycle_test_packet(NULL);
        map_target_cycle_test_reply(NULL, false);
        success &= map_target_cycle_test_press(0, first);
        success &= map_target_cycle_class_test(first, last);
        map_target_cycle_test_reply(NULL, false);
        success &= map_target_cycle_test_press(0, first);

        /* Reconnect uses clear_player's connection-local zeroed state. */
        memset(&cpl, 0, sizeof(cpl));
        success &= map_target_cycle_test_press(0, first);

        /* Count alone must never match an actor at a different relative depth. */
        map_target_struct other_depth = *second;
        other_depth.depth = MAP2_MAX_DEPTH;
        map_target_cycle_test_reply(&other_depth, false);
        success &= map_target_cycle_test_press(0, first);

        /* Switching to an empty friend class clears instead of retaining an
         * enemy; another enemy-cycle press still starts from the live anchor. */
        success &= map_target_cycle_test_press(1, NULL);
        map_target_cycle_test_reply(NULL, false);
        success &= map_target_cycle_test_press(0, first);
    }
    if (!success) {
        fprintf(stderr, "map target cycle test: acknowledgement anchor regression\n");
    }
    utarray_free(targets);
    if (map_interaction_test_target_packet != NULL) {
        packet_free(map_interaction_test_target_packet);
    }
    map_interaction_test_target_packet = saved_packet;
    map_interaction_test_targets = saved_targets;
    map_interaction_test_active = saved_active;
    cpl = saved_player;
    return success;
}

/** One live enemy at a view offset from the player's own cell. */
typedef struct map_target_distance_case {
    /* The part that carries the face. */
    int dx, dy;
    int8_t depth;
    uint32_t count;
    /* The enemy's extent west and north of dx, dy, in cells. The server's
     * descending y/x loop gives a multipart enemy's face to its south-east
     * part and sends the others without one. */
    int width, height;
} map_target_distance_case_t;

/** The server's player cell is width / 2, height / 2 (mapx_2, mapy_2). */
static map_target_struct map_target_distance_case_target(const map_target_distance_case_t *entry) {
    return (map_target_struct){.count = entry->count,
                               .depth = entry->depth,
                               .x = map_width / 2 + entry->dx,
                               .y = map_height / 2 + entry->dy};
}

static void map_target_distance_case_place(const map_target_distance_case_t *entry) {
    map_target_struct target = map_target_distance_case_target(entry);
    map_select_level(target.depth, true);
    for (int part_x = 0; part_x < entry->width; part_x++) {
        for (int part_y = 0; part_y < entry->height; part_y++) {
            map_cell_t *cell = MAP_CELL_GET_MUTABLE(MAP_STARTX + target.x - part_x,
                                                    MAP_STARTY + target.y - part_y);
            map_cell_layer_record_t *record =
                map_cell_layer_record(cell, GET_MAP_LAYER(LAYER_LIVING, 0), true);
            /* Faceless parts never start a visibility fade. */
            if (part_x == 0 && part_y == 0) {
                record->face = 1;
                record->visibility = (map_visibility_fade_t){.initialized = true,
                                                             .authorized = true,
                                                             .alpha = UINT8_MAX};
            }
            map_cell_actor_record(cell, 0, true)->target_object_count = target.count;
        }
    }
}

/** Collect, sort and cycle one set of cases on the current view, in order. */
static bool map_target_distance_case_check(const map_target_distance_case_t *expected,
                                           size_t expected_num,
                                           const char **failed_step,
                                           size_t *failed_index,
                                           size_t *collected) {
    memset(level_cells, 0, sizeof(level_cells));
    map_cache_origin_x = map_cache_origin_y = 0;
    map_level_mask = (UINT16_C(1) << MAP2_LEVELS) - 1;
    for (size_t index = expected_num; index-- > 0;) {
        map_target_distance_case_place(&expected[index]);
    }

    UT_array *targets = map_target_collect(0);
    *collected = utarray_len(targets);
    bool success = *collected == expected_num;
    *failed_step = "collect";
    if (success) {
        utarray_sort(targets, map_target_cmp);
        *failed_step = "sort";
    }
    for (size_t index = 0; success && index < expected_num; index++) {
        const map_target_struct *target = (const map_target_struct *)utarray_eltptr(targets, index);
        map_target_struct want = map_target_distance_case_target(&expected[index]);
        success = target->x == want.x && target->y == want.y && target->depth == want.depth &&
                  target->count == want.count;
        *failed_index = index;
    }
    utarray_free(targets);

    /* The cycle key walks the same order from a fresh connection, and each
     * TARGET names the part that carries the face. */
    memset(&cpl, 0, sizeof(cpl));
    if (success) {
        *failed_step = "cycle";
    }
    for (size_t index = 0; success && index < expected_num; index++) {
        map_target_struct want = map_target_distance_case_target(&expected[index]);
        success = map_target_cycle_test_press(0, &want);
        map_target_cycle_test_reply(&want, false);
        *failed_index = index;
    }
    map_target_struct nearest = map_target_distance_case_target(&expected[0]);
    if (success) {
        /* The press after the last target wraps back to the nearest. */
        *failed_index = expected_num;
        success = map_target_cycle_test_press(0, &nearest);
    }

    for (size_t index = 0; index < MAP2_LEVELS; index++) {
        map_cell_store_destroy(level_cells[index]);
    }
    return success;
}

/** Cycling starts from the nearest enemy, measured from the player's cell. */
static bool map_target_distance_test(void) {
    if (map_state_transaction_active()) {
        return false;
    }
    /* Expected cycle order. Neither counts nor collection order follow
     * distance. Measured from map_width / 2.0 with a truncated square root
     * and without levels, an enemy stacked on another level of the player's
     * cell came first, and on a 17-wide view the adjacent north-west enemy
     * tied with enemies two and three cells away. */
    static const map_target_distance_case_t expected[] = {
        {0, 1, 0, 40, 1, 1}, /* adjacent south on the player's level */
        {0, -1, 0, 45, 1, 1}, /* the same distance and level: lower count first */
        {0, 0, -1, 60, 1, 1}, /* directly below: the same distance, another level */
        {-1, -1, 0, 50, 1, 1}, /* adjacent north-west */
        {-1, 0, -1, 15, 1, 1}, /* adjacent and one level away: lower level first */
        {1, 0, 1, 10, 1, 1},
        {0, 0, 2, 5, 1, 1}, /* two levels straight up */
        {2, 2, 0, 20, 1, 1},
        {3, 1, 0, 30, 1, 1},
    };
    /* A 2x2 enemy beside the player carries its face on its far corner. It
     * comes before a one-cell enemy two cells away: its nearest part is
     * adjacent, though its face is sqrt(5) away and its count is higher. */
    static const map_target_distance_case_t multipart[] = {
        {2, 1, 0, 70, 2, 2}, /* parts x + 1 .. x + 2, y .. y + 1 */
        {-2, 0, 0, 7, 1, 1},
    };
    static const struct {
        const char *name;
        const map_target_distance_case_t *cases;
        size_t cases_num;
    } suites[] = {{"single-cell", expected, arraysize(expected)},
                  {"multipart", multipart, arraysize(multipart)}};
    /* The player cell is width / 2, height / 2 on odd, even and non-square
     * views alike; the last two catch a swapped width and height. */
    static const struct {
        int width, height;
    } sizes[] = {{17, 17}, {16, 16}, {17, 14}, {14, 17}};

    map_cell_store_t *saved_levels[MAP2_LEVELS];
    memcpy(saved_levels, level_cells, sizeof(saved_levels));
    map_cell_store_t *saved_cells = cells;
    size_t saved_level = current_level_index;
    int saved_width = map_width, saved_height = map_height;
    int saved_origin_x = map_cache_origin_x, saved_origin_y = map_cache_origin_y;
    uint16_t saved_mask = map_level_mask;
    Client_Player saved_player = cpl;
    bool saved_active = map_interaction_test_active;
    int saved_targets = map_interaction_test_targets;
    packet_struct *saved_packet = map_interaction_test_target_packet;
    map_interaction_test_target_packet = NULL;
    map_interaction_test_active = true;
    map_interaction_test_targets = 0;

    bool success = true;
    const char *failed_step = NULL;
    size_t failed_suite = 0, failed_index = 0, collected = 0;
    for (size_t size = 0; success && size < arraysize(sizes); size++) {
        map_width = sizes[size].width;
        map_height = sizes[size].height;
        for (size_t suite = 0; success && suite < arraysize(suites); suite++) {
            failed_suite = suite;
            success = map_target_distance_case_check(suites[suite].cases,
                                                     suites[suite].cases_num,
                                                     &failed_step,
                                                     &failed_index,
                                                     &collected);
        }
    }
    if (!success && strcmp(failed_step, "collect") == 0) {
        fprintf(stderr,
                "map target distance test: collected %zu of %zu %s targets on a %dx%d view\n",
                collected,
                suites[failed_suite].cases_num,
                suites[failed_suite].name,
                map_width,
                map_height);
    } else if (!success) {
        fprintf(stderr,
                "map target distance test: %s %s is not nearest first at index %zu on a %dx%d "
                "view\n",
                suites[failed_suite].name,
                failed_step,
                failed_index,
                map_width,
                map_height);
    }

    if (map_interaction_test_target_packet != NULL) {
        packet_free(map_interaction_test_target_packet);
    }
    map_interaction_test_target_packet = saved_packet;
    map_interaction_test_targets = saved_targets;
    map_interaction_test_active = saved_active;
    cpl = saved_player;
    memcpy(level_cells, saved_levels, sizeof(level_cells));
    cells = saved_cells;
    current_level_index = saved_level;
    map_width = saved_width;
    map_height = saved_height;
    map_cache_origin_x = saved_origin_x;
    map_cache_origin_y = saved_origin_y;
    map_level_mask = saved_mask;
    return success;
}

/** Verify depth cycling and projected sprite ownership against live MAP2 records. */
static bool widget_map_target_depth_test(widgetdata *widget) {
    if (widget == NULL || map_state_transaction_active()) {
        return false;
    }
    /* The widget-priority fixture exercises input before its first draw, so
     * provide a task-owned projection surface without requiring a renderer. */
    SDL_Surface *saved_surface = widget->surface;
    SDL_Surface *test_surface = NULL;
    if (saved_surface == NULL) {
        test_surface = SDL_CreateSurface(64, 64, SDL_PIXELFORMAT_RGBA32);
        if (test_surface == NULL) {
            return false;
        }
        widget->surface = test_surface;
    }
    /* This input-only entry point also precedes normal settings startup.
     * Read authored defaults without touching the user's settings hierarchy. */
    bool owned_settings = setting_categories == NULL;
    if (owned_settings && !settings_init_read_only(FILE_SETTINGS_TXT)) {
        widget->surface = saved_surface;
        SDL_DestroySurface(test_surface);
        settings_deinit_read_only();
        return false;
    }
    int64_t saved_zoom = setting_get_int(OPT_CAT_MAP, OPT_MAP_ZOOM);
    setting_set_int(OPT_CAT_MAP, OPT_MAP_ZOOM, 100);
    map_cell_store_t *saved_levels[MAP2_LEVELS];
    memcpy(saved_levels, level_cells, sizeof(saved_levels));
    map_cell_store_t *saved_cells = cells;
    size_t saved_level = current_level_index;
    int saved_width = map_width, saved_height = map_height;
    int saved_origin_x = map_cache_origin_x, saved_origin_y = map_cache_origin_y;
    uint16_t saved_mask = map_level_mask;
    widgetdata *saved_widget = cur_widget[MAP_ID];
    map_render_context_t saved_context = map_retained_primary_context;
    map_retained_projection_t saved_projection = map_retained_primary_projection;
    memset(level_cells, 0, sizeof(level_cells));
    map_width = map_height = 4;
    map_cache_origin_x = map_cache_origin_y = 0;
    map_level_mask = (UINT16_C(1) << MAP2_LEVELS) - 1;
    cur_widget[MAP_ID] = widget;
    const int layer = GET_MAP_LAYER(LAYER_LIVING, 0);
    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        map_select_level(depth, true);
        map_cell_t *cell = MAP_CELL_GET_MUTABLE(MAP_STARTX + 1, MAP_STARTY + 1);
        map_cell_layer_record_t *record = map_cell_layer_record(cell, layer, true);
        record->face = 1;
        record->visibility = (map_visibility_fade_t){.initialized = true,
                                                    .authorized = true,
                                                    .alpha = UINT8_MAX};
        map_cell_actor_record(cell, 0, true)->target_object_count = 100 + depth;
    }
    bool success = true;
    UT_array *targets = map_target_collect(0);
    success = success && utarray_len(targets) == MAP2_LEVELS;
    uint16_t found_mask = 0;
    for (size_t index = 0; index < utarray_len(targets); index++) {
        const map_target_struct *target = (const map_target_struct *)utarray_eltptr(targets, index);
        found_mask |= UINT16_C(1) << MAP2_DEPTH_INDEX(target->depth);
        success = success && target->count == (uint32_t)(100 + target->depth);
    }
    success = success && found_mask == map_level_mask;
    utarray_free(targets);
    success &= map_target_cycle_test();
    /* A multipart identity in two physical cells appears only once per depth. */
    map_select_level(0, false);
    map_cell_t *duplicate = MAP_CELL_GET_MUTABLE(MAP_STARTX + 2, MAP_STARTY + 1);
    map_cell_layer_record_t *duplicate_record = map_cell_layer_record(duplicate, layer, true);
    duplicate_record->face = 1;
    duplicate_record->visibility = (map_visibility_fade_t){.initialized = true,
                                                          .authorized = true,
                                                          .alpha = UINT8_MAX};
    map_cell_actor_record(duplicate, 0, true)->target_object_count = 100;
    targets = map_target_collect(0);
    success = success && utarray_len(targets) == MAP2_LEVELS;
    utarray_free(targets);
    /* A fading revoked record and a remembered cell must never remain targets. */
    map_select_level(-MAP2_MAX_DEPTH, false);
    map_cell_t *revoked = MAP_CELL_GET_MUTABLE(MAP_STARTX + 1, MAP_STARTY + 1);
    map_cell_layer_record(revoked, layer, false)->visibility.authorized = false;
    map_select_level(MAP2_MAX_DEPTH, false);
    MAP_CELL_GET_MUTABLE(MAP_STARTX + 1, MAP_STARTY + 1)->fow = true;
    targets = map_target_collect(0);
    success = success && utarray_len(targets) == MAP2_LEVELS - 2;
    utarray_free(targets);

    SDL_Surface *bitmap = SDL_CreateSurface(4, 4, SDL_PIXELFORMAT_RGBA32);
    if (bitmap != NULL) {
        SDL_FillSurfaceRect(bitmap, NULL, UINT32_MAX);
        map_render_command_t commands[2] = {0};
        for (size_t index = 0; index < arraysize(commands); index++) {
            int depth = index == 0 ? -1 : 1;
            map_select_level(depth, false);
            map_cell_t *cell = MAP_CELL_GET_MUTABLE(MAP_STARTX + 1, MAP_STARTY + 1);
            size_t physical = map_cache_physical_index(MAP_STARTX + 1, MAP_STARTY + 1);
            commands[index] = (map_render_command_t){
                .source = bitmap, .x = 10, .y = 20,
                .bounds_x = 10, .bounds_y = 20, .bounds_w = 4, .bounds_h = 4,
                .sort_y = (int)index, .tile_x = MAP_STARTX + 1, .tile_y = MAP_STARTY + 1,
                .record_identity = cell->painter_identity,
                .cell_generation = cells->headers[physical].generation,
                .cell_revision = cells->headers[physical].revision,
                .record_layer = layer, .object_layer = LAYER_LIVING, .depth = depth,
            };
        }
        map_retained_primary_context = (map_render_context_t){.commands = commands,
                                                              .commands_num = 2};
        map_retained_projection_commit(widget->surface);
        double zoom = setting_get_int(OPT_CAT_MAP, OPT_MAP_ZOOM) / 100.0;
        int mx = widget_x(widget) + (int)(12 * zoom);
        int my = widget_y(widget) + (int)(22 * zoom);
        map_target_struct target = {0};
        success = success && map_mouse_target(mx, my, &target) &&
                  target.depth == 1 && target.count == 101 && target.x == 1 && target.y == 1;
        /* The projected top owner's revocation immediately exposes the lower
         * live owner; its stale sprite can still fade without being selected. */
        map_select_level(1, false);
        map_cell_layer_record(MAP_CELL_GET_MUTABLE(MAP_STARTX + 1, MAP_STARTY + 1),
                              layer, false)->visibility.authorized = false;
        success = success && map_mouse_target(mx, my, &target) &&
                  target.depth == -1 && target.count == 99;
        map_select_level(-1, false);
        map_cell_layer_record(MAP_CELL_GET_MUTABLE(MAP_STARTX + 1, MAP_STARTY + 1),
                              layer, false)->visibility.authorized = false;
        success = success && !map_mouse_target(mx, my, &target);
        SDL_DestroySurface(bitmap);
    } else {
        success = false;
    }
    for (size_t index = 0; index < MAP2_LEVELS; index++) {
        map_cell_store_destroy(level_cells[index]);
    }
    memcpy(level_cells, saved_levels, sizeof(level_cells));
    cells = saved_cells;
    current_level_index = saved_level;
    map_width = saved_width;
    map_height = saved_height;
    map_cache_origin_x = saved_origin_x;
    map_cache_origin_y = saved_origin_y;
    map_level_mask = saved_mask;
    cur_widget[MAP_ID] = saved_widget;
    map_retained_primary_context = saved_context;
    map_retained_primary_projection = saved_projection;
    setting_set_int(OPT_CAT_MAP, OPT_MAP_ZOOM, saved_zoom);
    if (owned_settings) {
        settings_deinit_read_only();
    }
    widget->surface = saved_surface;
    SDL_DestroySurface(test_surface);
    return success;
}

/** Check the production menu packet's complete wire identity and message. */
static bool map_interaction_talk_packet_matches(const map_target_struct *target) {
    packet_struct *packet = map_interaction_test_talk_packet;
    if (packet == NULL || packet->type != SERVER_CMD_TALK) {
        return false;
    }
    packet_reader_t reader;
    packet_reader_init_at(&reader, packet->data, packet->len, 0);
    uint8_t subtype = packet_reader_read_uint8(&reader);
    uint8_t x = packet_reader_read_uint8(&reader);
    uint8_t y = packet_reader_read_uint8(&reader);
    int8_t depth = packet_reader_read_int8(&reader);
    uint32_t count = packet_reader_read_uint32(&reader);
    char message[32];
    bool parsed = packet_reader_read_string(&reader, message, sizeof(message));
    return parsed && packet_reader_finish(&reader) && subtype == CMD_TALK_NPC_TARGET &&
           x == target->x && y == target->y && depth == target->depth &&
           count == target->count && strcmp(message, "hello") == 0;
}

bool widget_map_interaction_test(widgetdata *widget) {
    int old_map_width = map_width;
    int old_map_height = map_height;
    widgetdata *old_menu = cur_widget[MENU_ID];
    widgetdata menu = {0};
    SDL_Event event = {0};

    map_width = 10;
    map_height = 10;
    map_interaction_test_moves = 0;
    map_interaction_test_targets = 0;
    map_interaction_test_talks = 0;
    map_interaction_test_target_available = true;
    map_interaction_test_mouse_target =
        (map_target_struct){.x = 2, .y = 3, .depth = 0, .count = 1};
    map_interaction_test_active = true;
    cur_widget[MENU_ID] = &menu;

    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_RIGHT;
    bool success = widget_event(widget, &event) == 1;
    event.type = SDL_EVENT_MOUSE_BUTTON_UP;
    success = success && widget_event(widget, &event) == 1;
    success = success && arraysize(map_menu_actions) == 2;
    success = success && strcmp(map_menu_actions[0].name, "Walk Here") == 0;
    success = success && strcmp(map_menu_actions[1].name, "Talk To NPC") == 0;
    map_menu_actions[0].handler(widget, NULL, &event);
    map_menu_actions[1].handler(widget, NULL, &event);
    success = success && map_interaction_test_moves == 1;
    /* Talk emits one identity-bound command, independently of the earlier
     * right-click SELECT. It never emits SELECT followed by generic HELLO. */
    success = success && map_interaction_test_targets == 1;
    success = success && map_interaction_test_talks == 1;
    success = success && map_interaction_talk_packet_matches(&map_interaction_test_mouse_target);

    /* Preserve full actor counts and signed depths from the clicked pose. A
     * stale authoritative target or TARGET reply cannot redirect this packet. */
    uint32_t old_count = cpl.target_actor_count;
    int8_t old_depth = cpl.target_relative_depth;
    cpl.target_actor_count = 17;
    cpl.target_relative_depth = -1;
    map_interaction_test_mouse_target.count = UINT32_MAX;
    const int8_t depths[] = {-MAP2_MAX_DEPTH, MAP2_MAX_DEPTH};
    for (size_t index = 0; index < arraysize(depths); index++) {
        map_interaction_test_mouse_target.depth = depths[index];
        menu_map_talk_to(widget, NULL, &event);
        success = success && map_interaction_talk_packet_matches(&map_interaction_test_mouse_target);
    }
    success = success && map_interaction_test_targets == 1 && map_interaction_test_talks == 3 &&
              cpl.target_actor_count == 17 && cpl.target_relative_depth == -1;
    cpl.target_actor_count = old_count;
    cpl.target_relative_depth = old_depth;

    /* Missing/remembered geometry and zero-count poses cannot trigger Talk,
     * clear the current target, or fall back to any nearby NPC. */
    map_interaction_test_target_available = false;
    menu_map_talk_to(widget, NULL, &event);
    map_interaction_test_target_available = true;
    map_interaction_test_mouse_target.count = 0;
    menu_map_talk_to(widget, NULL, &event);
    success = success && map_interaction_test_targets == 1 && map_interaction_test_talks == 3;

    if (map_interaction_test_talk_packet != NULL) {
        packet_free(map_interaction_test_talk_packet);
        map_interaction_test_talk_packet = NULL;
    }
    if (map_interaction_test_target_packet != NULL) {
        packet_free(map_interaction_test_target_packet);
        map_interaction_test_target_packet = NULL;
    }
    cur_widget[MENU_ID] = old_menu;
    map_interaction_test_active = false;
    map_width = old_map_width;
    map_height = old_map_height;
    return success && widget_map_target_depth_test(widget) && map_target_distance_test();
}

bool widget_map_mouse_origin_test(int mx, int my, int expected_mx, int expected_my) {
    map_mouse_to_local_coords(&mx, &my);
    return mx == expected_mx && my == expected_my;
}

#endif

/** @copydoc widgetdata::background_func */
static void widget_background(widgetdata *widget, int draw) {
    if (!widget->redraw) {
        region_map_ready(MapData.region_map);
    }
}

/** @copydoc widgetdata::deinit_func */
void map_runtime_deinit(void) {
    map_state_transaction_abort();
    map_anims_clear();
    lighting_deinit();

    map_exit_cue_cache_clear(&map_animation_exit_cues);
    map_living_outline_cache_clear(&map_animation_living_outlines);
    for (size_t index = 0; index < arraysize(map_render_contexts); index++) {
        free(map_render_contexts[index].commands);
        free(map_render_contexts[index].annotations);
        free(map_render_contexts[index].tiles);
        free(map_render_contexts[index].candidates);
        free(map_render_contexts[index].cohorts);
        memset(&map_render_contexts[index], 0, sizeof(map_render_contexts[index]));
    }
    free(map_retained_primary_context.commands);
    free(map_retained_primary_context.annotations);
    free(map_retained_primary_context.tiles);
    free(map_retained_primary_context.candidates);
    free(map_retained_primary_context.cohorts);
    memset(&map_retained_primary_context, 0, sizeof(map_retained_primary_context));
    memset(&map_retained_primary_projection, 0, sizeof(map_retained_primary_projection));

    /* Emitter fields belong to this runtime's stores. */
    for (size_t i = 0; i < arraysize(map_client_lighting_fields); i++) {
        free(map_client_lighting_fields[i].cells);
        memset(&map_client_lighting_fields[i], 0, sizeof(map_client_lighting_fields[i]));
    }
    for (size_t i = 0; i < arraysize(level_cells); i++) {
        map_cell_store_destroy(level_cells[i]);
        level_cells[i] = NULL;
    }
    cells = NULL;
    memset(level_lighting_revision, 0, sizeof(level_lighting_revision));
    current_level_index = MAP2_DEPTH_INDEX(0);
    map_level_mask = 0;
    map_width = 0;
    map_height = 0;
    map_cache_origin_x = 0;
    map_cache_origin_y = 0;
    map_redraw_consume();
    map_benchmark_statistics_reset();

    if (MapData.region_map != NULL) {
        region_map_free(MapData.region_map);
        MapData.region_map = NULL;
    }
}

/** @copydoc widgetdata::deinit_func */
static void widget_deinit(widgetdata *widget) {
    map_runtime_deinit();
}

void map_runtime_init(void) {
    HARD_ASSERT(MapData.region_map == NULL);
    MapData.region_map = region_map_create();
    HARD_ASSERT(MapData.region_map != NULL);
}

/**
 * Initialize one map widget.
 */
void widget_map_init(widgetdata *widget) {
    map_runtime_init();

    widget->draw_func = widget_draw;
    widget->event_func = widget_event;
    widget->background_func = widget_background;
    widget->deinit_func = widget_deinit;
    widget->menu_handle_func = NULL;

    widget_enforce_map_priority();
}

/**
 * Add an animation.
 * @param type
 * Animation type, one of @ref ANIM_xxx.
 * @param mapx
 * Map X.
 * @param mapy
 * Map Y.
 * @param sub_layer
 * Sub-layer.
 * @param value
 * Value to display.
 * @return
 * Created animation.
 */
struct map_anim *map_anims_add(int type, int mapx, int mapy, int sub_layer, int depth, int value) {
    map_anim_t *anim;
    int num_ticks;

    anim = xcalloc(1, sizeof(*anim));

    DL_APPEND(first_anim, anim);

    /* Type */
    anim->type = type;

    /* Map coordinates */
    anim->mapx = mapx + MAP_STARTX;
    anim->mapy = mapy + MAP_STARTY;

    /* Sub-layer. */
    anim->sub_layer = sub_layer;
    anim->depth = depth;
    /* Amount of damage */
    anim->value = value;

    /* Current time in MilliSeconds */
    anim->start_tick = LastTick;

    switch (type) {
        case ANIM_DAMAGE:
            /* How many ticks to display */
            num_ticks = 850;
            anim->last_tick = anim->start_tick + num_ticks;
            /* 850 ticks 25 pixel move up */
            anim->yoff = -(25.0f / 850.0f);
            break;

        case ANIM_KILL:
            /* How many ticks to display */
            num_ticks = 850;
            anim->last_tick = anim->start_tick + num_ticks;
            /* 850 ticks 25 pixel move up */
            anim->yoff = -(25.0f / 850.0f);
            break;
    }

    return anim;
}

/**
 * Remove a map animation.
 * @param anim
 * The animation to remove.
 */
void maps_anims_remove(map_anim_t *anim) {
    HARD_ASSERT(anim != NULL);

    DL_DELETE(first_anim, anim);

    free(anim);
}

/**
 * Adjust the X/Y coordinates of map animations due to a map scroll.
 * @param xoff
 * X offset.
 * @param Yoff
 * Y offset.
 */
void map_anims_mapscroll(int xoff, int yoff) {
    map_anim_t *anim;
    DL_FOREACH(first_anim, anim) {
        anim->mapx -= xoff;
        anim->mapy -= yoff;
    }
}

/**
 * Clear map animations.
 */
void map_anims_clear(void) {
    map_anim_t *anim, *tmp;
    DL_FOREACH_SAFE(first_anim, anim, tmp) {
        maps_anims_remove(anim);
    }
}

/**
 * Play map animations.
 */
void map_anims_play(void) {
    map_render_data_t data = {.world_surface = true, .primary_level = true};
    map_select_level(0, true);
    map_setup_render_data(cur_widget[MAP_ID]->surface, &data, NULL, NULL, NULL, NULL);

    map_anim_t *anim, *tmp;
    DL_FOREACH_SAFE(first_anim, anim, tmp) {
        /* Have we passed the last tick */
        if (LastTick > anim->last_tick) {
            maps_anims_remove(anim);
            continue;
        }

        if (!map_select_level(anim->depth, false)) {
            continue;
        }

        data.depth = anim->depth;
        data.sub_layer = anim->sub_layer;
        data.x = anim->mapx;
        data.y = anim->mapy;
        if (!map_should_draw(cur_widget[MAP_ID]->surface, &data)) {
            continue;
        }

        int source_floor_height = get_top_floor_height(data.cell, data.sub_layer);
        data.ypos -= source_floor_height;
        data.ypos += data.player_height_offset;
#ifdef ATRINIK_WIDGET_TESTS
        if (map_animation_test_active && source_floor_height != 0 &&
            data.player_height_offset != 0) {
            map_animation_test_elevated_draws++;
        }
        if (map_animation_test_active) {
            map_animation_test_source_floor_height = source_floor_height;
            map_animation_test_player_floor_height = data.player_height_offset;
            if (anim->depth == map_animation_test_expected_depth &&
                data.sub_layer == map_animation_test_expected_sub_layer &&
                source_floor_height != 0 &&
                map_cell_layer_record_read(data.cell, GET_MAP_LAYER(LAYER_LIVING, data.sub_layer))
                        ->face != 0) {
                map_animation_test_layer_content_draws++;
            }
        }
#endif
        data.xpos += MAP_TILE_POS_XOFF / 2;
        data.ypos -= MAP_TILE_POS_YOFF;

        map_screen_point_t screen;
        SDL_Surface *displayed = map_displayed_surface(cur_widget[MAP_ID]);
        SOFT_ASSERT(map_local_anchor_to_screen(widget_x(cur_widget[MAP_ID]),
                                               widget_y(cur_widget[MAP_ID]),
                                               cur_widget[MAP_ID]->surface->w,
                                               cur_widget[MAP_ID]->surface->h,
                                               displayed->w,
                                               displayed->h,
                                               data.xpos,
                                               data.ypos,
                                               &screen),
                    "Map animation coordinate overflow");

        uint32_t num_ticks = LastTick - anim->start_tick;
        /* Font/icon dimensions and the historical 25-pixel rise over 850 ms
         * are screen-space presentation, so apply them after the anchor has
         * followed the map widget origin and zoom. */
        screen.y += map_screen_motion_offset(num_ticks, anim->yoff);
        screen.x += map_screen_motion_offset(num_ticks, anim->xoff);

        char buf[32];
        switch (anim->type) {
            case ANIM_DAMAGE: {
#ifdef ATRINIK_WIDGET_TESTS
                if (map_animation_test_active) {
                    map_animation_test_damage_draws++;
                }
#endif
                snprintf((buf), sizeof((buf)), "%d", abs(anim->value));
                int wd = text_get_width(FONT_MONO10, buf, TEXT_OUTLINE);
                const char *color = anim->value < 0 ? COLOR_GREEN : COLOR_ORANGE;

                text_show_root(FONT_MONO10,
                               buf,
                               screen.x - wd / 2,
                               screen.y,
                               color,
                               TEXT_OUTLINE,
                               NULL);
                break;
            }

            case ANIM_KILL: {
#ifdef ATRINIK_WIDGET_TESTS
                if (map_animation_test_active) {
                    map_animation_test_kill_draws++;
                }
#endif
                snprintf((buf), sizeof((buf)), "%d", anim->value);
                int wd = text_get_width(FONT_MONO10, buf, TEXT_OUTLINE);
                int ht = text_get_height(FONT_MONO10, buf, 0);
#ifdef ATRINIK_WIDGET_TESTS
                SDL_Surface *texture = map_animation_test_active ? map_animation_test_death_texture
                                                                 : TEXTURE_CLIENT("death");
#else
                SDL_Surface *texture = TEXTURE_CLIENT("death");
#endif
                HARD_ASSERT(texture != NULL);
                surface_show(OfflineRenderSurface,
                             screen.x - texture->w / 2,
                             screen.y - ht / 2 + 2,
                             NULL,
                             texture);

                text_show_root(FONT_MONO10,
                               buf,
                               screen.x - wd / 2,
                               screen.y,
                               COLOR_ORANGE,
                               TEXT_OUTLINE,
                               NULL);

                break;
            }

            default:
                LOG(ERROR, "Unknown animation type: %d", anim->type);
                break;
        }
    }

    map_select_level(0, true);
}

/**
 * Check whether the damage animations need redrawing.
 * @return
 * 1 if the damage animations need redrawing, 0 otherwise.
 */
int map_anims_need_redraw(void) {
    return first_anim != NULL;
}
