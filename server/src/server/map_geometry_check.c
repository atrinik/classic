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
 * A strict decoder of map geometry, and the offline check that every map
 * file's piece says exactly what the freshly loaded map does (MAP_GEOMETRY.md).
 */

#include <global.h>
#include <server_main.h>

#include <initialization.h>
#include <light.h>
#include <map_area.h>
#include <map_geometry.h>
#include <object.h>
#include <plugin.h>
#include <spatial.h>
#include <toolkit/celestial_closure.h>
#include <toolkit/datetime.h>
#include <toolkit/map_protocol.h>
#include <toolkit/packet.h>

#include <dirent.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <zlib.h>

#define MAP_GEOMETRY_PREFIX "ATRINIK_MAP_GEOMETRY"
#define LAYER_ENTRIES (NUM_LAYERS * NUM_SUB_LAYERS)

typedef struct geometry_reader {
    const uint8_t *data;
    size_t size, position;
    bool failed;
} geometry_reader_t;

static uint8_t get_uint8(geometry_reader_t *reader) {
    if (reader->position >= reader->size) {
        reader->failed = true;
        return 0;
    }
    return reader->data[reader->position++];
}

static uint16_t get_uint16(geometry_reader_t *reader) {
    uint16_t high = get_uint8(reader);
    return (uint16_t)(high << 8 | get_uint8(reader));
}

static uint32_t get_uint32(geometry_reader_t *reader) {
    uint32_t high = get_uint16(reader);
    return high << 16 | get_uint16(reader);
}

static bool get_emitter(geometry_reader_t *reader, int8_t *radius, uint8_t *flags,
                        uint8_t color[3]) {
    *radius = (int8_t)get_uint8(reader);
    *flags = get_uint8(reader);
    for (size_t i = 0; i < 3; i++) {
        color[i] = get_uint8(reader);
    }
    return *radius != 0 && (*flags & MAP2_EMITTER_RESERVED) == 0 &&
           (*radius > 0 || (*flags == 0 && color[0] == 0 && color[1] == 0 && color[2] == 0));
}

static bool get_object(geometry_reader_t *reader, map_geometry_object_record_t *record) {
    record->flags = get_uint8(reader);
    record->kind = get_uint8(reader);
    if ((record->kind & ~MAP_GEOMETRY_KIND_MASK) != 0) {
        return false;
    }
    if (record->flags & MAP_GEOMETRY_ANIMATION) {
        record->animation = get_uint16(reader);
        record->anim_speed = get_uint8(reader);
        record->anim_facing = get_uint8(reader);
        record->anim_flags = get_uint8(reader);
    } else {
        record->face = get_uint16(reader);
    }
    if (record->flags & MAP_GEOMETRY_HEIGHT) {
        record->z = (int16_t)get_uint16(reader);
    }
    if (record->flags & MAP_GEOMETRY_ALIGN) {
        record->align = (int16_t)get_uint16(reader);
    }
    if (record->flags & MAP_GEOMETRY_PART) {
        /* Shape and tiles of it; zero where a shape is unused. */
        static const uint8_t parts[16] = {0, 2, 2, 4, 6, 6, 9, 0, 0, 0, 0, 0, 0, 0, 0, 16};
        record->part = get_uint8(reader);
        if ((record->part & 15U) >= parts[record->part >> 4]) {
            return false;
        }
    }
    if (record->flags & MAP_GEOMETRY_ALPHA) {
        record->alpha = get_uint8(reader);
    }
    if (record->flags & MAP_GEOMETRY_ROTATE) {
        record->rotate = (int16_t)get_uint16(reader);
    }
    if (record->flags & MAP_GEOMETRY_ZOOM) {
        record->zoom_x = get_uint16(reader);
        record->zoom_y = get_uint16(reader);
    }
    if ((record->flags & MAP_GEOMETRY_EMITTER) &&
        !get_emitter(reader, &record->radius, &record->emitter_flags, record->color)) {
        return false;
    }
    if (record->kind & MAP_GEOMETRY_KIND_DIRECTION) {
        record->direction = get_uint8(reader);
    }
    return !reader->failed;
}

static bool get_cell(geometry_reader_t *reader, uint16_t object_count,
                     map_geometry_cell_record_t *record) {
    record->count = get_uint8(reader);
    record->structure = get_uint32(reader);
    record->occluder_flags = get_uint16(reader);
    record->occluder_horizontal = get_uint16(reader);
    record->occluder_vertical = get_uint8(reader);
    record->base_light = (int16_t)get_uint16(reader);
    record->support_height = (int16_t)get_uint16(reader);
    if (record->count > LAYER_ENTRIES ||
        (record->structure & ~MAP_GEOMETRY_STRUCTURE_MASK) != 0 ||
        (record->structure & CELESTIAL_CLOSURE_IN) == 0 ||
        (record->occluder_flags & ~UINT16_C(15)) != 0 ||
        (record->occluder_vertical & MAP2_OCCLUDER_VERTICAL_RESERVED) != 0) {
        return false;
    }
    for (uint8_t i = 0; i < record->count; i++) {
        record->layers[i] = get_uint8(reader);
        record->objects[i] = get_uint16(reader);
        if (record->layers[i] >= LAYER_ENTRIES || record->objects[i] >= object_count ||
            (i != 0 && record->layers[i] <= record->layers[i - 1])) {
            return false;
        }
    }
    return !reader->failed;
}

bool map_geometry_piece_decode(const uint8_t *data, size_t size, map_geometry_piece_t *piece) {
    memset(piece, 0, sizeof(*piece));
    geometry_reader_t reader = {.data = data, .size = size};
    if (size > MAP_GEOMETRY_SIZE_MAX || get_uint8(&reader) != MAP_GEOMETRY_FORMAT) {
        return false;
    }
    piece->width = get_uint8(&reader);
    piece->height = get_uint8(&reader);
    piece->object_count = get_uint16(&reader);
    piece->light_count = get_uint16(&reader);
    piece->cell_count = get_uint16(&reader);
    if (reader.failed || piece->width == 0 || piece->height == 0 || piece->cell_count == 0) {
        return false;
    }
    /* Every record takes several bytes, so no count can ask for more memory
     * than a small multiple of the piece. */
    if ((size_t)piece->object_count + piece->light_count + piece->cell_count > size) {
        return false;
    }
    piece->objects = xcalloc(MAX(piece->object_count, 1), sizeof(*piece->objects));
    piece->lights = xcalloc(MAX(piece->light_count, 1), sizeof(*piece->lights));
    piece->cells = xcalloc(piece->cell_count, sizeof(*piece->cells));
    for (size_t i = 0; i < piece->object_count; i++) {
        if (!get_object(&reader, &piece->objects[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < piece->light_count; i++) {
        map_geometry_light_record_t *light = &piece->lights[i];
        light->x = get_uint8(&reader);
        light->y = get_uint8(&reader);
        if (!get_emitter(&reader, &light->radius, &light->flags, light->color) ||
            light->x >= piece->width || light->y >= piece->height) {
            return false;
        }
    }
    for (size_t i = 0; i < piece->cell_count; i++) {
        if (!get_cell(&reader, piece->object_count, &piece->cells[i])) {
            return false;
        }
    }
    size_t tile_count = (size_t)piece->width * piece->height;
    piece->tiles = xcalloc(tile_count, sizeof(*piece->tiles));
    for (size_t i = 0; i < tile_count; i++) {
        piece->tiles[i] = piece->cell_count <= 256 ? get_uint8(&reader) : get_uint16(&reader);
        if (piece->tiles[i] >= piece->cell_count) {
            return false;
        }
    }
    return !reader.failed && reader.position == reader.size;
}

void map_geometry_piece_free(map_geometry_piece_t *piece) {
    free(piece->objects);
    free(piece->lights);
    free(piece->cells);
    free(piece->tiles);
    memset(piece, 0, sizeof(*piece));
}

uint8_t *map_geometry_unpack(const map_geometry_t *geometry) {
    if (!geometry->offered || geometry->size > MAP_GEOMETRY_SIZE_MAX) {
        return NULL;
    }
    uint8_t *data = xmalloc(geometry->size), digest[32];
    uLongf size = geometry->size;
    if (uncompress(data, &size, geometry->data, (uLong)geometry->data_size) != Z_OK ||
        size != geometry->size ||
        EVP_Digest(data, size, digest, NULL, EVP_sha256(), NULL) != 1 ||
        memcmp(digest, geometry->digest, sizeof(digest)) != 0) {
        free(data);
        return NULL;
    }
    return data;
}

/**
 * The object a piece must show at a layer and sub-layer, or NULL. States the
 * rules of MAP_GEOMETRY.md apart from map_geometry_choose(), so that the
 * check notices both a secret let in and scenery left out.
 */
static const object *expected_object(MapSpace *msp, int layer, int sub_layer) {
    static const uint8_t types[] = {FLOOR, SHOP_FLOOR, WALL, MISC_OBJECT, LIGHT_APPLY,
                                    LIGHT_SOURCE, DOOR, GATE, EXIT, SIGN, HOLY_ALTAR, SAVEBED};
    for (const object *op = GET_MAP_SPACE_FIRST(msp); op != NULL; op = op->above) {
        const object *head = HEAD(op);
        if (op->layer != layer || op->sub_layer != sub_layer ||
            QUERY_FLAG(op, FLAG_IS_INVISIBLE) || IS_LIVE(head) || !QUERY_FLAG(head, FLAG_NO_PICK)) {
            continue;
        }
        bool hidden = QUERY_FLAG(op, FLAG_HIDDEN) || QUERY_FLAG(head, FLAG_HIDDEN);
        if (layer == LAYER_LIVING || (hidden && layer != LAYER_WALL) ||
            HAS_EVENT(head, EVENT_ASK_SHOW)) {
            return NULL;
        }
        return memchr(types, head->type, sizeof(types)) != NULL ? op : NULL;
    }
    return NULL;
}

static bool emitter_equal(const object *op, int8_t radius, uint8_t flags, const uint8_t color[3]) {
    uint32_t sent = (uint32_t)color[0] << 16 | (uint32_t)color[1] << 8 | color[2];
    return radius == op->glow_radius &&
           flags == (radius > 0 && light_emitter_flickers(op) ? MAP2_EMITTER_FLICKER : 0) &&
           sent == (radius > 0 ? op->light_color & UINT32_C(0xffffff) : 0);
}

/** Whether a record says what MAP2 would of an object, apart from its state. */
static bool object_equal(const map_geometry_object_record_t *record, const object *op) {
    const object *head = HEAD(op);
    bool drawn = op->head == NULL || op->quick_pos == 0;
    bool animated = drawn && QUERY_FLAG(op, FLAG_ANIMATE);
    bool zoomed = (record->flags & MAP_GEOMETRY_ZOOM) != 0;
    return ((record->flags & MAP_GEOMETRY_ANIMATION) != 0) == animated &&
           record->face == (drawn && !animated ? op->face->number : 0) &&
           (!animated ||
            (record->animation == op->animation_id && record->anim_speed == op->anim_speed &&
             record->anim_facing == op->direction + 1 &&
             record->anim_flags == (op->anim_flags & ~ANIM_FLAG_STOP_MOVING))) &&
           record->z == head->z && record->align == head->align && record->part == op->quick_pos &&
           record->alpha == head->alpha && record->rotate == head->rotate &&
           (zoomed ? record->zoom_x == head->zoom_x && record->zoom_y == head->zoom_y
                   : (head->zoom_x == 0 || head->zoom_x == 100) &&
                         (head->zoom_y == 0 || head->zoom_y == 100)) &&
           ((record->flags & MAP_GEOMETRY_EMITTER) != 0) == (op->glow_radius != 0) &&
           (op->glow_radius == 0 ||
            emitter_equal(op, record->radius, record->emitter_flags, record->color)) &&
           ((record->kind & MAP_GEOMETRY_KIND_DOOR) != 0) ==
               (head->type == DOOR || head->type == GATE) &&
           ((record->kind & MAP_GEOMETRY_KIND_ROOF) != 0) == object_is_roof_surface(head) &&
           ((record->kind & MAP_GEOMETRY_KIND_DOUBLE) != 0) ==
               (QUERY_FLAG(op, FLAG_DRAW_DOUBLE) || QUERY_FLAG(op, FLAG_DRAW_DOUBLE_ALWAYS)) &&
           ((record->kind & MAP_GEOMETRY_KIND_EXIT) != 0) == (head->type == EXIT) &&
           ((record->kind & MAP_GEOMETRY_KIND_DIRECTION) != 0) ==
               (QUERY_FLAG(op, FLAG_DRAW_DIRECTION) != 0) &&
           (!QUERY_FLAG(op, FLAG_DRAW_DIRECTION) || record->direction == op->direction);
}

static bool cell_compare(const map_geometry_piece_t *piece, mapstruct *map, int x, int y,
                         const char **difference) {
    const map_geometry_cell_record_t *cell = &piece->cells[piece->tiles[y * piece->width + x]];
    MapSpace *msp = GET_MAP_SPACE_PTR(map, x, y);
    celestial_closure_accumulator_t closure;
    celestial_closure_begin(&closure);
    uint64_t occluder = 0;
    uint8_t entry = 0;
    for (int index = 0; index < LAYER_ENTRIES; index++) {
        const object *op = expected_object(msp, index % NUM_LAYERS + 1, index / NUM_LAYERS);
        bool listed = entry < cell->count && cell->layers[entry] == index;
        if (listed != (op != NULL)) {
            *difference = listed ? "an object that must not be there" : "a missing object";
            return false;
        }
        if (op == NULL) {
            continue;
        }
        if (!object_equal(&piece->objects[cell->objects[entry++]], op)) {
            *difference = "an object's values";
            return false;
        }
        occluder = light_occluder_combine(occluder, light_occluder_object_bits(op));
        celestial_closure_accumulate(&closure, op);
    }
    occluder = light_occluder_finish(occluder);
    *difference = cell->occluder_flags != (uint16_t)occluder ||
                          cell->occluder_horizontal !=
                              (uint16_t)(occluder >> LIGHT_OCCLUDER_HORIZONTAL_SHIFT) ||
                          cell->occluder_vertical !=
                              (uint8_t)(occluder >> LIGHT_OCCLUDER_VERTICAL_SHIFT)
                      ? "occluder"
                  : cell->structure != celestial_closure_authored_value(&closure, map, x, y)
                      ? "structure"
                  : cell->base_light != map_protocol_signed_radiance_encode(
                                            (int64_t)map->light_value + msp->light_value)
                      ? "base light"
                  : cell->support_height != map_space_support_height(msp) ? "support height"
                                                                          : NULL;
    return *difference == NULL;
}

bool map_geometry_compare(const map_geometry_piece_t *piece, mapstruct *map) {
    if (piece->width != MAP_WIDTH(map) || piece->height != MAP_HEIGHT(map)) {
        LOG(ERROR, "Geometry of %s differs from the map in its size.", map->path);
        return false;
    }
    size_t light = 0;
    for (int y = 0; y < MAP_HEIGHT(map); y++) {
        for (int x = 0; x < MAP_WIDTH(map); x++) {
            const char *difference;
            bool equal = cell_compare(piece, map, x, y, &difference);
            for (const object *op = GET_MAP_OB(map, x, y); equal && op != NULL; op = op->above) {
                if (op->layer != LAYER_SYS || op->type != LIGHT_SOURCE || op->glow_radius == 0) {
                    continue;
                }
                const map_geometry_light_record_t *record = &piece->lights[light];
                equal = light < piece->light_count && record->x == x && record->y == y &&
                        emitter_equal(op, record->radius, record->flags, record->color);
                difference = "a room light";
                light++;
            }
            if (!equal) {
                LOG(ERROR, "Geometry of %s differs from the map at (%d,%d): %s.", map->path, x, y,
                    difference);
                return false;
            }
        }
    }
    if (light != piece->light_count) {
        LOG(ERROR, "Geometry of %s has room lights the map does not.", map->path);
        return false;
    }
    return true;
}

typedef struct geometry_paths {
    char **paths;
    size_t count, capacity;
} geometry_paths_t;

/** Collect the logical ID of every map file below a directory of maps. */
static bool collect_paths(geometry_paths_t *paths, const char *relative, unsigned int depth) {
    char directory[HUGE_BUF];
    snprintf(VS(directory), "%s%s", settings.mapspath, relative);
    DIR *handle = depth > 32 ? NULL : opendir(directory);
    if (handle == NULL) {
        LOG(ERROR, "Cannot read the map directory %s.", directory);
        return false;
    }
    bool success = true;
    struct dirent *entry;
    while (success && (entry = readdir(handle)) != NULL) {
        /* Style maps are parts for the generator, never places. */
        if (entry->d_name[0] == '.' || (depth == 0 && (strcmp(entry->d_name, "python") == 0 ||
                                                       strcmp(entry->d_name, "schemas") == 0 ||
                                                       strcmp(entry->d_name, "styles") == 0))) {
            continue;
        }
        char child[HUGE_BUF], file[HUGE_BUF];
        int child_size = snprintf(VS(child), "%s/%s", relative, entry->d_name);
        int file_size = snprintf(VS(file), "%s%s", settings.mapspath, child);
        struct stat statbuf;
        if (child_size < 0 || (size_t)child_size >= sizeof(child) || file_size < 0 ||
            (size_t)file_size >= sizeof(file) || stat(file, &statbuf) != 0) {
            LOG(ERROR, "Cannot inspect the map file %s.", file);
            success = false;
        } else if (S_ISDIR(statbuf.st_mode)) {
            success = collect_paths(paths, child, depth + 1);
        } else if (S_ISREG(statbuf.st_mode)) {
            char line[MAX_BUF] = "";
            FILE *fp = fopen(file, "rb");
            bool map = fp != NULL && fgets(VS(line), fp) != NULL &&
                       strcmp(line, "arch map\n") == 0;
            if (fp != NULL) {
                fclose(fp);
            }
            if (map) {
                if (paths->count == paths->capacity) {
                    paths->capacity = paths->capacity * 2 + 64;
                    paths->paths = xrealloc(paths->paths,
                                            paths->capacity * sizeof(*paths->paths));
                }
                paths->paths[paths->count++] = xstrdup(child);
            }
        }
    }
    closedir(handle);
    return success;
}

static int compare_paths(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

static int compare_samples(const void *left, const void *right) {
    uint64_t a = *(const uint64_t *)left, b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

static void report_samples(const char *name, uint64_t *samples, size_t count) {
    if (count == 0) {
        return;
    }
    qsort(samples, count, sizeof(*samples), compare_samples);
    uint64_t total = 0;
    for (size_t i = 0; i < count; i++) {
        total += samples[i];
    }
    printf(MAP_GEOMETRY_PREFIX "\t%s\ttotal\t%" PRIu64 "\tp50\t%" PRIu64 "\tp95\t%" PRIu64
                               "\tmax\t%" PRIu64 "\n",
           name, total, samples[count / 2], samples[count * 95 / 100], samples[count - 1]);
}

/** Check that the links and header values of an entry are the loaded map's. */
static bool compare_header(const map_geometry_t *geometry, const mapstruct *map) {
    bool equal = geometry->sky == map->celestial_sky_above;
    for (size_t i = 0; i < TILED_NUM && equal; i++) {
        unsigned int seam = map->tile_path[i] == NULL ? MAP_GEOMETRY_SEAM_NONE
                            : map->celestial_boundary[i] == CELESTIAL_BOUNDARY_CONTINUOUS
                                ? MAP_GEOMETRY_SEAM_LIGHT
                                : MAP_GEOMETRY_SEAM_CLOSED;
        equal = (geometry->seams >> (2 * i) & 3U) == seam &&
                (geometry->links[i] == NULL) == (map->tile_path[i] == NULL) &&
                (geometry->links[i] == NULL || strcmp(geometry->links[i], map->tile_path[i]) == 0);
    }
    if (!equal) {
        LOG(ERROR, "Geometry of %s differs from the map in its sky or links.", map->path);
    }
    return equal;
}

/** Check one map file; timings and sizes are recorded only if it is offered. */
static bool check_map(const char *path, uint64_t *read_us, uint64_t *build_us, bool *offered) {
    /* Reading alone, and then again as part of making the entry. */
    uint64_t started = datetime_monotonic_us();
    map_free_authored(map_read_authored(path));
    *read_us = datetime_monotonic_us() - started;
    started = datetime_monotonic_us();
    const map_geometry_t *geometry = map_geometry_get(path);
    *build_us = datetime_monotonic_us() - started;
    *offered = geometry->offered;

    mapstruct *map = ready_map_name(path, NULL, MAP_FLUSH | MAP_NO_DYNAMIC);
    bool expected = map != NULL && map->celestial_schema == 1;
    bool success = expected == geometry->offered;
    if (!success) {
        LOG(ERROR, "Geometry of %s is %s, unlike the map.", path,
            geometry->offered ? "offered" : "not offered");
    } else if (geometry->offered) {
        map_geometry_piece_t piece = {0};
        uint8_t *data = map_geometry_unpack(geometry);
        success = data != NULL && map_geometry_piece_decode(data, geometry->size, &piece);
        if (!success) {
            LOG(ERROR, "Geometry of %s cannot be decoded.", path);
        }
        success = success && compare_header(geometry, map) && map_geometry_compare(&piece, map);
        printf(MAP_GEOMETRY_PREFIX "\tmap\t%s\t%u\t%u\t%u\t%u\t%u\t%u\t%zu", path,
               geometry->width, geometry->height, piece.object_count, piece.light_count,
               piece.cell_count, geometry->size, geometry->data_size);
        for (size_t i = 0; i < TILED_NUM; i++) {
            printf("\t%s", geometry->links[i] != NULL ? geometry->links[i] : "-");
        }
        printf("\n");
        map_geometry_piece_free(&piece);
        free(data);
    }
    if (map != NULL) {
        clean_tmp_map(map);
        delete_map(map);
    }
    return success;
}

/** Tiles between the places compared; nearly every map is 24 tiles wide. */
#define PLACEMENT_STEP 8

/** A map without content for every offered entry, linked as the loader links
 * loaded maps, for spatial_resolve() to walk. */
static mapstruct *link_bare_maps(const geometry_paths_t *paths) {
    static MapSpace space;
    mapstruct *maps = xcalloc(MAX(paths->count, 1), sizeof(*maps));
    for (size_t i = 0; i < paths->count; i++) {
        const map_geometry_t *geometry = map_geometry_find(paths->paths[i]);
        if (geometry == NULL || !geometry->offered) {
            continue;
        }
        MAP_WIDTH(&maps[i]) = geometry->width;
        MAP_HEIGHT(&maps[i]) = geometry->height;
        maps[i].in_memory = MAP_IN_MEMORY;
        maps[i].spaces = &space;
        for (size_t link = 0; link < TILED_NUM; link++) {
            char **found = geometry->links[link] == NULL
                ? NULL
                : bsearch(&geometry->links[link], paths->paths, paths->count,
                          sizeof(*paths->paths), compare_paths);
            const map_geometry_t *linked = found != NULL ? map_geometry_find(*found) : NULL;
            if (linked != NULL && linked->offered) {
                maps[i].tile_map[link] = &maps[found - paths->paths];
            }
        }
    }
    return maps;
}

/**
 * Compare an area with where MAP2 finds the same tiles, over the largest view
 * from every tile of the player's map.
 */
static bool check_placement(const geometry_paths_t *paths, mapstruct *maps, size_t origin,
                            const map_area_place_t *places, size_t count, size_t *compared) {
    const int before_x = MAP_CLIENT_X / 2, before_y = MAP_CLIENT_Y / 2;
    int end_x = MAP_WIDTH(&maps[origin]) + MAP_CLIENT_X - before_x;
    int end_y = MAP_HEIGHT(&maps[origin]) + MAP_CLIENT_Y - before_y;
    for (int z = -MAP_AREA_LEVELS; z <= MAP_AREA_LEVELS; z++) {
        for (int y = -before_y; y < end_y; y += PLACEMENT_STEP) {
            for (int x = -before_x; x < end_x; x += PLACEMENT_STEP) {
                spatial_cell cell;
                if (!spatial_resolve(&maps[origin], x, y, z, &cell)) {
                    continue;
                }
                const map_geometry_t *geometry = map_geometry_find(paths->paths[cell.map - maps]);
                bool same = false;
                for (size_t i = 0; i < count && !same; i++) {
                    same = places[i].geometry == geometry && places[i].level == z &&
                           places[i].x == x - cell.x && places[i].y == y - cell.y;
                }
                if (!same) {
                    LOG(ERROR, "The area of %s lacks %s at %d, %d, level %d.",
                        paths->paths[origin], geometry->path, x - cell.x, y - cell.y, z);
                    return false;
                }
                (*compared)++;
            }
        }
    }
    return true;
}

/** Collect and check the largest area of every map. */
static size_t check_areas(const geometry_paths_t *paths) {
    static map_area_place_t places[MAP_AREA_MAPS_MAX];
    uint64_t *collect_us = xcalloc(MAX(paths->count, 1), sizeof(*collect_us));
    uint64_t *area_maps = xcalloc(MAX(paths->count, 1), sizeof(*area_maps));
    uint64_t *area_packed = xcalloc(MAX(paths->count, 1), sizeof(*area_packed));
    mapstruct *maps = link_bare_maps(paths);
    size_t areas = 0, failures = 0, compared = 0;
    for (size_t i = 0; i < paths->count; i++) {
        if (maps[i].in_memory != MAP_IN_MEMORY) {
            continue;
        }
        size_t count;
        uint64_t started_us = datetime_monotonic_us();
        bool complete = map_area_collect(paths->paths[i], MAP_AREA_DISTANCE_MAX, places, &count);
        collect_us[areas] = datetime_monotonic_us() - started_us;
        area_maps[areas] = count;
        for (size_t j = 0; j < count; j++) {
            area_packed[areas] += places[j].geometry->data_size;
        }
        areas++;
        if (!complete || !check_placement(paths, maps, i, places, count, &compared)) {
            failures++;
        }
    }
    printf(MAP_GEOMETRY_PREFIX "\tareas\t%zu\ttiles\t%zu\tfailed\t%zu\n", areas, compared,
           failures);
    report_samples("area_collect_us", collect_us, areas);
    report_samples("area_maps", area_maps, areas);
    report_samples("area_packed_size", area_packed, areas);
    free(maps);
    free(collect_us);
    free(area_maps);
    free(area_packed);
    return failures;
}

int map_geometry_check_run(void) {
    geometry_paths_t paths = {0};
    bool success = collect_paths(&paths, "", 0);
    if (success && paths.count == 0) {
        LOG(ERROR, "There are no map files to check.");
        success = false;
    }
    if (paths.count != 0) {
        qsort(paths.paths, paths.count, sizeof(*paths.paths), compare_paths);
    }
    size_t offered_count = 0, failures = 0, slots = MAX(paths.count, 1);
    uint64_t *read_us = xcalloc(slots, sizeof(*read_us));
    uint64_t *build_us = xcalloc(slots, sizeof(*build_us));
    uint64_t *sizes = xcalloc(slots, sizeof(*sizes));
    uint64_t *packed = xcalloc(slots, sizeof(*packed));
    printf(MAP_GEOMETRY_PREFIX "\tformat\t%u\n", MAP_GEOMETRY_FORMAT);
    for (size_t i = 0; success && i < paths.count; i++) {
        bool offered;
        if (!check_map(paths.paths[i], &read_us[offered_count], &build_us[offered_count],
                       &offered)) {
            failures++;
        }
        if (offered) {
            const map_geometry_t *geometry = map_geometry_find(paths.paths[i]);
            sizes[offered_count] = geometry->size;
            packed[offered_count++] = geometry->data_size;
        }
    }
    printf(MAP_GEOMETRY_PREFIX "\tmaps\t%zu\toffered\t%zu\tfailed\t%zu\n", paths.count,
           offered_count, failures);
    report_samples("read_us", read_us, offered_count);
    report_samples("build_us", build_us, offered_count);
    report_samples("size", sizes, offered_count);
    report_samples("packed_size", packed, offered_count);
    /* Every map is in the store now, so no area has to wait for a file. */
    failures += success ? check_areas(&paths) : 0;
    fflush(stdout);
    for (size_t i = 0; i < paths.count; i++) {
        free(paths.paths[i]);
    }
    free(paths.paths);
    free(read_us);
    free(build_us);
    free(sizes);
    free(packed);
    return success && failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
