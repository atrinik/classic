/*************************************************************************
 *           Atrinik, a Multiplayer Online Role Playing Game             *
 *                                                                       *
 *   Copyright 2026 The Atrinik Project                                  *
 *                                                                       *
 * This program is free software; you can redistribute it and/or modify  *
 * it under the terms of the GNU General Public License as published by  *
 * the Free Software Foundation; either version 2 of the License, or     *
 * (at your option) any later version.                                   *
 ************************************************************************/

/**
 * @file
 * Map geometry: which authored objects belong to it, its encoding, and the
 * store of encoded pieces (MAP_GEOMETRY.md).
 */

#include <global.h>
#include <server_main.h>

#include <celestial_structure.h>
#include <light.h>
#include <map_geometry.h>
#include <object.h>
#include <plugin.h>
#include <region.h>
#include <toolkit/map_protocol.h>
#include <toolkit/packet.h>

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <zlib.h>

static map_geometry_t *geometries;
static map_geometry_t *geometries_by_id;

map_geometry_choice_t map_geometry_choose(const object *op) {
    HARD_ASSERT(op != NULL);
    const object *head = HEAD(op);
    if (QUERY_FLAG(op, FLAG_IS_INVISIBLE) || IS_LIVE(head) || !QUERY_FLAG(head, FLAG_NO_PICK)) {
        return MAP_GEOMETRY_PASS_OVER;
    }
    /* On the wall layer a hidden object is a roof; elsewhere, a secret. Parts
     * do not inherit the flag, so ask the head as well. A script that decides
     * per viewer is asked by MAP2 only. */
    if ((op->layer != LAYER_WALL &&
         (QUERY_FLAG(op, FLAG_HIDDEN) || QUERY_FLAG(head, FLAG_HIDDEN))) ||
        HAS_EVENT(head, EVENT_ASK_SHOW)) {
        return MAP_GEOMETRY_LEAVE_OUT;
    }
    switch (head->type) {
        case FLOOR:
        case SHOP_FLOOR:
        case WALL:
        case MISC_OBJECT:
        case LIGHT_APPLY:
        case LIGHT_SOURCE:
        case DOOR:
        case GATE:
        case EXIT:
        case SIGN:
        case HOLY_ALTAR:
        case SAVEBED:
            return MAP_GEOMETRY_INCLUDE;
        default:
            return MAP_GEOMETRY_LEAVE_OUT;
    }
}

object *map_geometry_object(MapSpace *msp, int layer, int sub_layer) {
    if (layer == LAYER_LIVING) {
        return NULL;
    }
    for (object *op = GET_MAP_SPACE_LAYER(msp, layer, sub_layer);
         op != NULL && op->layer == layer && op->sub_layer == sub_layer; op = op->above) {
        map_geometry_choice_t choice = map_geometry_choose(op);
        if (choice != MAP_GEOMETRY_PASS_OVER) {
            return choice == MAP_GEOMETRY_INCLUDE ? op : NULL;
        }
    }
    return NULL;
}

bool map_geometry_room_light(const object *op) {
    return op->layer == LAYER_SYS && op->type == LIGHT_SOURCE && op->glow_radius != 0;
}

typedef struct geometry_buffer {
    uint8_t *data;
    size_t size, capacity;
} geometry_buffer_t;

static void put_bytes(geometry_buffer_t *buffer, const void *data, size_t size) {
    if (size > buffer->capacity - buffer->size) {
        buffer->capacity = (buffer->size + size) * 2 + 256;
        buffer->data = xrealloc(buffer->data, buffer->capacity);
    }
    if (size != 0) {
        memcpy(buffer->data + buffer->size, data, size);
        buffer->size += size;
    }
}

static void put_uint8(geometry_buffer_t *buffer, uint8_t value) {
    put_bytes(buffer, &value, 1);
}

static void put_uint16(geometry_buffer_t *buffer, uint16_t value) {
    put_uint8(buffer, (uint8_t)(value >> 8));
    put_uint8(buffer, (uint8_t)value);
}

static void put_uint32(geometry_buffer_t *buffer, uint32_t value) {
    put_uint16(buffer, (uint16_t)(value >> 16));
    put_uint16(buffer, (uint16_t)value);
}

/** Distinct records in the order of their first use. */
typedef struct geometry_palette {
    geometry_buffer_t bytes;
    /** Start of each record, and the end of the last. */
    size_t *offsets;
    size_t count, capacity;
} geometry_palette_t;

/** Return the index of a record, adding it if it is new. */
static size_t palette_index(geometry_palette_t *palette, const geometry_buffer_t *record) {
    for (size_t i = 0; i < palette->count; i++) {
        if (palette->offsets[i + 1] - palette->offsets[i] == record->size &&
            memcmp(palette->bytes.data + palette->offsets[i], record->data, record->size) == 0) {
            return i;
        }
    }
    if (palette->count + 2 > palette->capacity) {
        palette->capacity = palette->capacity * 2 + 64;
        palette->offsets = xrealloc(palette->offsets,
                                    palette->capacity * sizeof(*palette->offsets));
        palette->offsets[0] = 0;
    }
    put_bytes(&palette->bytes, record->data, record->size);
    palette->offsets[++palette->count] = palette->bytes.size;
    return palette->count - 1;
}

static void palette_free(geometry_palette_t *palette) {
    free(palette->bytes.data);
    free(palette->offsets);
}

/** An emitter as MAP2 sends one. */
static void put_emitter(geometry_buffer_t *buffer, const object *op) {
    /* Darkness has neither colour nor flicker. */
    bool positive = op->glow_radius > 0;
    uint32_t color = positive ? op->light_color : 0;
    put_uint8(buffer, (uint8_t)op->glow_radius);
    put_uint8(buffer, positive && light_emitter_flickers(op) ? MAP2_EMITTER_FLICKER : 0);
    put_uint8(buffer, (uint8_t)(color >> 16));
    put_uint8(buffer, (uint8_t)(color >> 8));
    put_uint8(buffer, (uint8_t)color);
}

/** The object record of one part; each value is chosen as MAP2 chooses it. */
static void put_object(geometry_buffer_t *buffer, const object *op) {
    const object *head = HEAD(op);
    /* The head alone carries the picture. */
    bool drawn = op == head || op->quick_pos == 0;
    bool zoom = (head->zoom_x != 0 && head->zoom_x != 100) ||
                (head->zoom_y != 0 && head->zoom_y != 100);
    uint8_t flags = 0;
    flags |= drawn && QUERY_FLAG(op, FLAG_ANIMATE) ? MAP_GEOMETRY_ANIMATION : 0;
    flags |= head->z != 0 ? MAP_GEOMETRY_HEIGHT : 0;
    flags |= head->align != 0 ? MAP_GEOMETRY_ALIGN : 0;
    flags |= op->quick_pos != 0 ? MAP_GEOMETRY_PART : 0;
    flags |= head->alpha != 0 ? MAP_GEOMETRY_ALPHA : 0;
    flags |= head->rotate != 0 ? MAP_GEOMETRY_ROTATE : 0;
    flags |= zoom ? MAP_GEOMETRY_ZOOM : 0;
    flags |= op->glow_radius != 0 ? MAP_GEOMETRY_EMITTER : 0;
    uint8_t kind = 0;
    kind |= head->type == DOOR || head->type == GATE ? MAP_GEOMETRY_KIND_DOOR : 0;
    kind |= object_is_roof_surface(head) ? MAP_GEOMETRY_KIND_ROOF : 0;
    kind |= QUERY_FLAG(op, FLAG_DRAW_DOUBLE) || QUERY_FLAG(op, FLAG_DRAW_DOUBLE_ALWAYS)
                ? MAP_GEOMETRY_KIND_DOUBLE : 0;
    kind |= QUERY_FLAG(op, FLAG_DRAW_DIRECTION) ? MAP_GEOMETRY_KIND_DIRECTION : 0;
    kind |= head->type == EXIT ? MAP_GEOMETRY_KIND_EXIT : 0;

    put_uint8(buffer, flags);
    put_uint8(buffer, kind);
    if (flags & MAP_GEOMETRY_ANIMATION) {
        put_uint16(buffer, op->animation_id);
        put_uint8(buffer, op->anim_speed);
        put_uint8(buffer, (uint8_t)(op->direction + 1));
        put_uint8(buffer, op->anim_flags & (uint8_t)~ANIM_FLAG_STOP_MOVING);
    } else {
        put_uint16(buffer, drawn ? op->face->number : 0);
    }
    if (flags & MAP_GEOMETRY_HEIGHT) {
        put_uint16(buffer, (uint16_t)head->z);
    }
    if (flags & MAP_GEOMETRY_ALIGN) {
        put_uint16(buffer, (uint16_t)head->align);
    }
    if (flags & MAP_GEOMETRY_PART) {
        put_uint8(buffer, op->quick_pos);
    }
    if (flags & MAP_GEOMETRY_ALPHA) {
        put_uint8(buffer, head->alpha);
    }
    if (flags & MAP_GEOMETRY_ROTATE) {
        put_uint16(buffer, (uint16_t)head->rotate);
    }
    if (flags & MAP_GEOMETRY_ZOOM) {
        put_uint16(buffer, (uint16_t)head->zoom_x);
        put_uint16(buffer, (uint16_t)head->zoom_y);
    }
    if (flags & MAP_GEOMETRY_EMITTER) {
        put_emitter(buffer, op);
    }
    if (kind & MAP_GEOMETRY_KIND_DIRECTION) {
        put_uint8(buffer, (uint8_t)op->direction);
    }
}

/** The cell record of one tile, adding its objects to their palette. */
static void put_cell(geometry_buffer_t *buffer, geometry_palette_t *objects,
                     geometry_buffer_t *scratch, mapstruct *map, int x, int y) {
    MapSpace *msp = GET_MAP_SPACE_PTR(map, x, y);
    uint8_t layers[NUM_LAYERS * NUM_SUB_LAYERS];
    uint16_t records[NUM_LAYERS * NUM_SUB_LAYERS];
    uint8_t count = 0;
    uint64_t occluder = 0;
    celestial_closure_accumulator_t closure;
    celestial_closure_begin(&closure);
    for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
        for (int layer = LAYER_FLOOR; layer <= NUM_LAYERS; layer++) {
            const object *op = map_geometry_object(msp, layer, sub_layer);
            if (op == NULL) {
                continue;
            }
            scratch->size = 0;
            put_object(scratch, op);
            layers[count] = (uint8_t)(NUM_LAYERS * sub_layer + layer - 1);
            /* At most 64 x 64 x 49 objects, but the caller refuses more
             * distinct ones than the index can name. */
            records[count++] = (uint16_t)palette_index(objects, scratch);
            occluder = light_occluder_combine(occluder, light_occluder_object_bits(op));
            celestial_closure_accumulate(&closure, op);
        }
    }
    occluder = light_occluder_finish(occluder);

    put_uint8(buffer, count);
    put_uint32(buffer, celestial_closure_authored_value(&closure, map, x, y));
    put_uint16(buffer, (uint16_t)occluder);
    put_uint16(buffer, (uint16_t)(occluder >> LIGHT_OCCLUDER_HORIZONTAL_SHIFT));
    put_uint8(buffer, (uint8_t)(occluder >> LIGHT_OCCLUDER_VERTICAL_SHIFT));
    int64_t base_light = map->light_value;
    for (const object *op = msp->first; op != NULL; op = op->above) {
        base_light += object_floor_light(op);
    }
    put_uint16(buffer, (uint16_t)map_protocol_signed_radiance_encode(base_light));
    put_uint16(buffer, (uint16_t)map_space_support_height(msp));
    for (uint8_t i = 0; i < count; i++) {
        put_uint8(buffer, layers[i]);
        put_uint16(buffer, records[i]);
    }
}

/** Encode a map; false if it exceeds what the format can hold. */
static bool encode_piece(mapstruct *map, geometry_buffer_t *piece) {
    geometry_palette_t objects = {0}, cells = {0};
    geometry_buffer_t record = {0}, scratch = {0}, lights = {0};
    size_t tile_count = (size_t)MAP_WIDTH(map) * (size_t)MAP_HEIGHT(map), light_count = 0;
    size_t *tiles = xcalloc(tile_count, sizeof(*tiles));
    size_t tile = 0;
    for (int y = 0; y < MAP_HEIGHT(map); y++) {
        for (int x = 0; x < MAP_WIDTH(map); x++) {
            record.size = 0;
            put_cell(&record, &objects, &scratch, map, x, y);
            tiles[tile++] = palette_index(&cells, &record);
            for (const object *op = GET_MAP_OB(map, x, y); op != NULL && op->layer == LAYER_SYS;
                 op = op->above) {
                if (map_geometry_room_light(op)) {
                    put_uint8(&lights, (uint8_t)x);
                    put_uint8(&lights, (uint8_t)y);
                    put_emitter(&lights, op);
                    light_count++;
                }
            }
        }
    }

    put_uint8(piece, MAP_GEOMETRY_FORMAT);
    put_uint8(piece, (uint8_t)MAP_WIDTH(map));
    put_uint8(piece, (uint8_t)MAP_HEIGHT(map));
    put_uint16(piece, (uint16_t)objects.count);
    put_uint16(piece, (uint16_t)light_count);
    put_uint16(piece, (uint16_t)cells.count);
    put_bytes(piece, objects.bytes.data, objects.bytes.size);
    put_bytes(piece, lights.data, lights.size);
    put_bytes(piece, cells.bytes.data, cells.bytes.size);
    for (size_t i = 0; i < tile_count; i++) {
        if (cells.count <= 256) {
            put_uint8(piece, (uint8_t)tiles[i]);
        } else {
            put_uint16(piece, (uint16_t)tiles[i]);
        }
    }
    bool fits = objects.count <= UINT16_MAX && light_count <= UINT16_MAX &&
                cells.count <= UINT16_MAX && piece->size <= MAP_GEOMETRY_SIZE_MAX;
    palette_free(&objects);
    palette_free(&cells);
    free(record.data);
    free(scratch.data);
    free(lights.data);
    free(tiles);
    return fits;
}

/** Read, encode and compress the entry's map; false leaves nothing behind. */
static bool geometry_build(map_geometry_t *geometry) {
    mapstruct *map = map_read_authored(geometry->path);
    if (map == NULL) {
        return false;
    }
    geometry_buffer_t piece = {0};
    uint8_t *data = NULL;
    uLongf data_size = 0;
    bool built = false;
    if (map->celestial_schema == 1) {
        built = encode_piece(map, &piece);
        if (built) {
            data_size = compressBound((uLong)piece.size);
            data = xmalloc(data_size);
            built = compress2(data, &data_size, piece.data, (uLong)piece.size,
                              Z_DEFAULT_COMPRESSION) == Z_OK &&
                    data_size <= PACKET_PAYLOAD_MAX - MAP_GEOMETRY_PACKET_HEADER &&
                    EVP_Digest(piece.data, piece.size, geometry->digest, NULL, EVP_sha256(),
                               NULL) == 1;
        }
        if (!built) {
            LOG(ERROR, "The geometry of map %s is too large to send.", geometry->path);
        }
    }
    if (built) {
        geometry->width = (uint8_t)MAP_WIDTH(map);
        geometry->height = (uint8_t)MAP_HEIGHT(map);
        geometry->sky = map->celestial_sky_above;
        geometry->profile = region_celestial_for_map(map);
        geometry->size = (uint32_t)piece.size;
        geometry->data = xrealloc(data, data_size);
        geometry->data_size = data_size;
        for (size_t i = 0; i < TILED_NUM; i++) {
            if (map->tile_path[i] == NULL) {
                continue;
            }
            geometry->links[i] = xstrdup(map->tile_path[i]);
            geometry->seams |=
                (uint32_t)(map->celestial_boundary[i] == CELESTIAL_BOUNDARY_CONTINUOUS
                               ? MAP_GEOMETRY_SEAM_LIGHT
                               : MAP_GEOMETRY_SEAM_CLOSED) << (2 * i);
        }
    } else {
        free(data);
    }
    free(piece.data);
    map_free_authored(map);
    return built;
}

const map_geometry_t *map_geometry_find(const char *path) {
    HARD_ASSERT(path != NULL);
    map_geometry_t *geometry;
    HASH_FIND_STR(geometries, path, geometry);
    return geometry;
}

const map_geometry_t *map_geometry_get(const char *path) {
    const map_geometry_t *found = map_geometry_find(path);
    if (found != NULL) {
        return found;
    }
    map_geometry_t *geometry = xcalloc(1, sizeof(*geometry));
    geometry->path = xstrdup(path);
    geometry->offered = geometry_build(geometry);
    HASH_ADD_KEYPTR(hh, geometries, geometry->path, strlen(geometry->path), geometry);
    if (geometry->offered) {
        map_geometry_t *other;
        do {
            if (RAND_bytes((unsigned char *)&geometry->id, sizeof(geometry->id)) != 1) {
                LOG(ERROR, "No random ID for the geometry of map %s; not offered.", path);
                geometry->offered = false;
                return geometry;
            }
            HASH_FIND(hh_id, geometries_by_id, &geometry->id, sizeof(geometry->id), other);
        } while (other != NULL);
        HASH_ADD(hh_id, geometries_by_id, id, sizeof(geometry->id), geometry);
    }
    return geometry;
}

void map_geometry_deinit(void) {
    map_geometry_t *geometry, *tmp;
    HASH_CLEAR(hh_id, geometries_by_id);
    HASH_ITER(hh, geometries, geometry, tmp) {
        HASH_DEL(geometries, geometry);
        for (size_t i = 0; i < TILED_NUM; i++) {
            free(geometry->links[i]);
        }
        free(geometry->path);
        free(geometry->data);
        free(geometry);
    }
}
