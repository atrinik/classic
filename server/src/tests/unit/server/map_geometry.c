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

#include <global.h>

#include <beacon.h>
#include <celestial_dependencies.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <initialization.h>
#include <los.h>
#include <map.h>
#include <map_geometry.h>
#include <object.h>
#include <plugin.h>
#include <server_main.h>
#include <swap.h>
#include <toolkit/celestial_closure.h>
#include <toolkit/path.h>

/** A directory of map files that stands in for the content's. */
static char root[] = "/tmp/atrinik-map-geometry-XXXXXX";

static void setup(void) {
    ck_assert_ptr_nonnull(mkdtemp(root));
    snprintf(VS(settings.mapspath), "%s", root);
}

static void teardown(void) {
    map_geometry_deinit();
    char command[HUGE_BUF];
    snprintf(VS(command), "rm -rf '%s'", root);
    ck_assert_int_eq(system(command), 0);
    snprintf(VS(root), "%s", "/tmp/atrinik-map-geometry-XXXXXX");
}

static void write_file(const char *path, const char *content) {
    char file[HUGE_BUF];
    snprintf(VS(file), "%s%s", root, path);
    path_ensure_directories(file);
    FILE *fp = fopen(file, "wb");
    ck_assert_ptr_nonnull(fp);
    ck_assert_int_ne(fputs(content, fp), EOF);
    ck_assert_int_eq(fclose(fp), 0);
}

static void write_map(const char *path, const char *header, const char *objects) {
    char content[HUGE_BUF * 4];
    int size = snprintf(VS(content),
                        "arch map\nname Fixture\ncelestial_schema 1\nwidth 4\nheight 4\n"
                        "difficulty 1\n%send\n%s", header, objects);
    ck_assert_int_lt(size, (int)sizeof(content));
    write_file(path, content);
}

/** The decoded piece of a map that must be offered. */
static map_geometry_piece_t decode(const char *path) {
    const map_geometry_t *geometry = map_geometry_get(path);
    ck_assert(geometry->offered);
    uint8_t *data = map_geometry_unpack(geometry);
    ck_assert_ptr_nonnull(data);
    map_geometry_piece_t piece;
    ck_assert(map_geometry_piece_decode(data, geometry->size, &piece));
    free(data);
    return piece;
}

static const map_geometry_cell_record_t *cell_at(const map_geometry_piece_t *piece, int x, int y) {
    return &piece->cells[piece->tiles[y * piece->width + x]];
}

/** The object record at a layer of sub-layer 0, or NULL. */
static const map_geometry_object_record_t *object_at(const map_geometry_piece_t *piece, int x,
                                                     int y, int layer) {
    const map_geometry_cell_record_t *cell = cell_at(piece, x, y);
    for (uint8_t i = 0; i < cell->count; i++) {
        if (cell->layers[i] == layer - 1) {
            return &piece->objects[cell->objects[i]];
        }
    }
    return NULL;
}

/** The piece must say what the loaded map does. */
static void check_against_loaded(const char *path, const map_geometry_piece_t *piece) {
    mapstruct *map = ready_map_name(path, NULL, MAP_NO_DYNAMIC);
    ck_assert_ptr_nonnull(map);
    ck_assert(map_geometry_compare(piece, map));
}

START_TEST(test_drawn_things_are_included) {
    write_map("/drawn", "sky_above open\nlight 80\n",
              "arch floor_black1a\nx 1\ny 1\nz 12\nlast_sp 40\nend\n"
              "arch celestial_grate_open\nx 1\ny 1\ncelestial_aperture_id 0000000000000001\nend\n"
              "arch roof_brick\nx 2\ny 1\nend\n"
              "arch hole\nx 3\ny 1\nend\n"
              "arch wmask_bflag_brown_1\nx 1\ny 2\ndirection 3\nend\n"
              "arch torch_wall_1_unlit\nx 2\ny 2\nglow_radius 5\nend\n");
    map_geometry_piece_t piece = decode("/drawn");
    ck_assert_uint_eq(piece.width, 4);
    ck_assert_uint_eq(piece.height, 4);

    const map_geometry_object_record_t *record = object_at(&piece, 1, 1, LAYER_FLOOR);
    ck_assert_ptr_nonnull(record);
    ck_assert_int_eq(record->z, 12);
    ck_assert_uint_eq(record->kind, 0);
    record = object_at(&piece, 1, 1, LAYER_WALL);
    ck_assert_ptr_nonnull(record);
    ck_assert_uint_eq(record->kind, MAP_GEOMETRY_KIND_DOOR);
    record = object_at(&piece, 2, 1, LAYER_WALL);
    ck_assert_ptr_nonnull(record);
    ck_assert_uint_eq(record->kind, MAP_GEOMETRY_KIND_ROOF);
    record = object_at(&piece, 3, 1, LAYER_WALL);
    ck_assert_ptr_nonnull(record);
    ck_assert_uint_eq(record->kind, MAP_GEOMETRY_KIND_EXIT);
    record = object_at(&piece, 1, 2, LAYER_EFFECT);
    ck_assert_ptr_nonnull(record);
    ck_assert_uint_eq(record->kind, MAP_GEOMETRY_KIND_DIRECTION);
    ck_assert_uint_eq(record->direction, 3);
    record = object_at(&piece, 2, 2, LAYER_WALL);
    ck_assert_ptr_nonnull(record);
    ck_assert_uint_eq(record->flags & (MAP_GEOMETRY_ANIMATION | MAP_GEOMETRY_EMITTER),
                      MAP_GEOMETRY_ANIMATION | MAP_GEOMETRY_EMITTER);
    ck_assert_int_eq(record->radius, 5);
    ck_assert_uint_eq(record->color[0], 0xff);
    ck_assert_uint_eq(record->color[1], 0xc0);
    ck_assert_uint_eq(record->color[2], 0x80);

    /* Raw light 80 + 40 in Q4.11 with full light 1280, as MAP2 encodes it. */
    ck_assert_int_eq(cell_at(&piece, 1, 1)->base_light, 192);
    ck_assert_int_eq(cell_at(&piece, 0, 0)->base_light, 128);
    ck_assert_int_eq(cell_at(&piece, 1, 1)->support_height, 12);
    /* An empty tile under an open sky: every face open. */
    ck_assert_uint_eq(cell_at(&piece, 0, 0)->count, 0);
    ck_assert_uint_eq(cell_at(&piece, 0, 0)->structure,
                      UINT32_C(0x3ff) | CELESTIAL_CLOSURE_IN | CELESTIAL_CLOSURE_COVER_OPEN |
                          CELESTIAL_CLOSURE_SKY_EXIT);
    check_against_loaded("/drawn", &piece);
    map_geometry_piece_free(&piece);
}
END_TEST

START_TEST(test_secrets_items_and_creatures_stay_out) {
    write_map("/secret", "sky_above sealed\n",
              "arch floor_black1a\nx 0\ny 0\nend\n"
              /* On top of the floor, an invisible and a hidden one. */
              "arch floor_black1a\nx 0\ny 0\nz 5\nis_invisible 1\nend\n"
              "arch floor_black1a\nx 1\ny 0\nend\n"
              "arch floor_black1a\nx 1\ny 0\nhidden 1\nend\n"
              "arch flagwall_short_brick1.111\nx 2\ny 0\nis_invisible 1\nend\n"
              /* An item over a sign is passed over, a chest over one is not. */
              "arch sign\nx 0\ny 1\nmsg\nSecret text\nendmsg\nend\n"
              "arch sword\nx 0\ny 1\nlayer 4\nend\n"
              "arch sign\nx 1\ny 1\nend\n"
              "arch chest\nx 1\ny 1\nend\n"
              "arch kobold\nx 2\ny 1\nend\n"
              "arch kobold\nx 3\ny 1\nlayer 4\nend\n"
              /* Only the head of a hidden object says so. */
              "arch bed_double\nx 1\ny 2\nhidden 1\nend\n"
              "arch spawn_point\nx 3\ny 2\narch kobold\nend\nend\n"
              "arch beacon\nx 3\ny 3\nname geometry beacon\nend\n");
    map_geometry_piece_t piece = decode("/secret");
    const map_geometry_object_record_t *floor = object_at(&piece, 0, 0, LAYER_FLOOR);
    ck_assert_ptr_nonnull(floor);
    ck_assert_int_eq(floor->z, 0);
    ck_assert_ptr_null(object_at(&piece, 1, 0, LAYER_FLOOR));
    ck_assert_uint_eq(cell_at(&piece, 2, 0)->count, 0);
    ck_assert_uint_eq(cell_at(&piece, 2, 0)->occluder_flags, 0);
    ck_assert_ptr_nonnull(object_at(&piece, 0, 1, LAYER_ITEM2));
    ck_assert_uint_eq(cell_at(&piece, 1, 1)->count, 0);
    ck_assert_uint_eq(cell_at(&piece, 2, 1)->count, 0);
    ck_assert_uint_eq(cell_at(&piece, 3, 1)->count, 0);
    ck_assert_uint_eq(cell_at(&piece, 3, 2)->count, 0);
    ck_assert_uint_eq(cell_at(&piece, 3, 3)->count, 0);
    ck_assert_uint_eq(piece.object_count, 2);
    ck_assert_uint_eq(piece.light_count, 0);
    check_against_loaded("/secret", &piece);
    map_geometry_piece_free(&piece);
}
END_TEST

START_TEST(test_reading_sets_no_creature_up) {
    write_map("/creature", "sky_above open\n",
              "arch kobold\nx 0\ny 3\narch sword\nend\nend\n");
    mapstruct *map = map_read_authored("/creature");
    ck_assert_ptr_nonnull(map);
    const object *kobold = GET_MAP_OB(map, 0, 3);
    ck_assert_ptr_nonnull(kobold);
    ck_assert_ptr_nonnull(kobold->inv);
    ck_assert_ptr_null(kobold->custom_attrset);
    map_free_authored(map);
}
END_TEST

START_TEST(test_scripted_visibility_stays_out) {
    write_map("/scripted", "sky_above open\n", "arch sign\nx 0\ny 0\nend\n");
    mapstruct *map = map_read_authored("/scripted");
    ck_assert_ptr_nonnull(map);
    object *sign = GET_MAP_OB(map, 0, 0);
    ck_assert_ptr_nonnull(sign);
    ck_assert_int_eq(map_geometry_choose(sign), MAP_GEOMETRY_INCLUDE);
    sign->event_flags |= EVENT_FLAG(EVENT_ASK_SHOW);
    ck_assert_int_eq(map_geometry_choose(sign), MAP_GEOMETRY_LEAVE_OUT);
    ck_assert_ptr_null(map_geometry_object(GET_MAP_SPACE_PTR(map, 0, 0), sign->layer, 0));
    map_free_authored(map);
}
END_TEST

START_TEST(test_secret_passage_looks_like_any_wall) {
    write_map("/passage", "sky_above open\n",
              "arch wall_wood1_1\nx 0\ny 0\nend\n"
              "arch wall_wood1_1\nx 1\ny 0\nno_pass 0\nend\n");
    map_geometry_piece_t piece = decode("/passage");
    ck_assert_uint_eq(cell_at(&piece, 0, 0)->occluder_flags, 1);
    ck_assert_uint_eq(piece.tiles[0], piece.tiles[1]);
    map_geometry_piece_free(&piece);
}
END_TEST

START_TEST(test_room_lights_are_listed_apart) {
    write_map("/lights", "sky_above sealed\n",
              "arch light1\nx 1\ny 2\nglow_radius 6\nlight_color 102030\nend\n"
              "arch light1\nx 2\ny 2\nglow_radius -3\nlight_color 102030\nend\n"
              /* Not that type on that layer: neither listed nor drawn. */
              "arch light1\nx 3\ny 2\nlayer 5\nis_invisible 1\nend\n"
              "arch beacon\nx 3\ny 3\nglow_radius 4\nend\n");
    map_geometry_piece_t piece = decode("/lights");
    ck_assert_uint_eq(piece.light_count, 2);
    ck_assert_uint_eq(piece.lights[0].x, 1);
    ck_assert_uint_eq(piece.lights[0].y, 2);
    ck_assert_int_eq(piece.lights[0].radius, 6);
    ck_assert_uint_eq(piece.lights[0].color[0], 0x10);
    ck_assert_uint_eq(piece.lights[0].color[2], 0x30);
    /* Darkness has no colour. */
    ck_assert_int_eq(piece.lights[1].radius, -3);
    ck_assert_uint_eq(piece.lights[1].color[0], 0);
    ck_assert_uint_eq(piece.object_count, 0);
    check_against_loaded("/lights", &piece);
    map_geometry_piece_free(&piece);
}
END_TEST

/* The game refuses the second bed, as nothing lies beyond the edge; the file
 * alone cannot tell. So this piece is not compared with the loaded map. */
START_TEST(test_multipart_object_at_an_edge) {
    write_map("/edge", "sky_above open\n",
              "arch bed_double\nx 0\ny 0\nend\narch bed_double\nx 3\ny 2\nend\n");
    map_geometry_piece_t piece = decode("/edge");
    static const int8_t parts[][3] = {{0, 0, 0}, {1, 0, 1}, {0, 1, 2}, {1, 1, 3}, {3, 2, 0},
                                      {3, 3, 2}};
    size_t present = 0;
    for (int i = 0; i < 16; i++) {
        present += cell_at(&piece, i % 4, i / 4)->count;
    }
    ck_assert_uint_eq(present, arraysize(parts));
    for (size_t i = 0; i < arraysize(parts); i++) {
        const map_geometry_object_record_t *record =
            object_at(&piece, parts[i][0], parts[i][1], LAYER_ITEM2);
        ck_assert_ptr_nonnull(record);
        ck_assert_uint_eq(record->part, 3 << 4 | parts[i][2]);
        ck_assert_int_eq(record->face != 0, parts[i][2] == 0);
    }
    map_geometry_piece_free(&piece);
}
END_TEST

START_TEST(test_exit_under_a_roof_on_another_sub_layer) {
    write_map("/covered", "sky_above open\n",
              "arch hole\nx 1\ny 1\nend\narch roof_brick\nx 1\ny 1\nsub_layer 3\nend\n");
    map_geometry_piece_t piece = decode("/covered");
    const map_geometry_cell_record_t *cell = cell_at(&piece, 1, 1);
    ck_assert_uint_eq(cell->count, 2);
    ck_assert_uint_eq(cell->layers[0], LAYER_WALL - 1);
    ck_assert_uint_eq(piece.objects[cell->objects[0]].kind, MAP_GEOMETRY_KIND_EXIT);
    ck_assert_uint_eq(cell->layers[1], 3 * NUM_LAYERS + LAYER_WALL - 1);
    ck_assert_uint_eq(piece.objects[cell->objects[1]].kind, MAP_GEOMETRY_KIND_ROOF);
    check_against_loaded("/covered", &piece);
    map_geometry_piece_free(&piece);
}
END_TEST

/** A 15-bit number that does not compress. */
static int noise(void) {
    static uint32_t state = 1;
    state = state * UINT32_C(1664525) + UINT32_C(1013904223);
    return (int)(state >> 17);
}

/** Write a map whose every tile holds some floors like no other. */
static void write_varied_map(const char *path, int side, int floors) {
    char file[HUGE_BUF];
    snprintf(VS(file), "%s%s", root, path);
    FILE *fp = fopen(file, "wb");
    ck_assert_ptr_nonnull(fp);
    fprintf(fp, "arch map\nname Fixture\ncelestial_schema 1\nsky_above open\nwidth %d\n"
                "height %d\ndifficulty 1\nend\n", side, side);
    for (int i = 0; i < side * side * floors; i++) {
        int tile = i / floors;
        fprintf(fp, "arch floor_black1a\nx %d\ny %d\nsub_layer %d\nz %d\nalign %d\nrotate %d\n"
                    "zoom_x %d\nzoom_y %d\nlast_sp %d\nend\n",
                tile % side, tile / side, i % floors, noise(), noise(), noise(), noise(),
                noise(), i % floors == 0 ? tile + 1 : 0);
    }
    ck_assert_int_eq(fclose(fp), 0);
}

START_TEST(test_many_records_and_the_packet_limit) {
    write_varied_map("/varied", 20, 1);
    map_geometry_piece_t piece = decode("/varied");
    /* More than a byte can name. */
    ck_assert_uint_eq(piece.cell_count, 400);
    ck_assert_uint_eq(piece.tiles[399], 399);
    check_against_loaded("/varied", &piece);
    map_geometry_piece_free(&piece);

    write_varied_map("/huge", 48, 4);
    ck_assert(!map_geometry_get("/huge")->offered);
}
END_TEST

START_TEST(test_sky_cover_and_links) {
    write_map("/deep/cave_5_5", "sky_above linked\ntile_path_9 /deep/top\n"
              "celestial_boundary_9 continuous\ntile_path_1 /deep/missing\n"
              "celestial_boundary_1 discontinuous\n", "");
    write_map("/deep/cave_6_5", "sky_above sealed\n",
              "arch empty_archetype\nlayer 0\ncelestial_metadata_kind sky_exposure\n"
              "sky_state open\nx 1\ny 1\nend\n");
    write_map("/deep/top", "sky_above open\n", "");
    const map_geometry_t *geometry = map_geometry_get("/deep/cave_5_5");
    ck_assert(geometry->offered);
    ck_assert_uint_eq(geometry->sky, CELESTIAL_SKY_LINKED);
    ck_assert_str_eq(geometry->links[TILED_UP], "/deep/top");
    ck_assert_str_eq(geometry->links[TILED_NORTH], "/deep/missing");
    /* Derived from the file name, so light does not cross. */
    ck_assert_str_eq(geometry->links[TILED_EAST], "/deep/cave_6_5");
    ck_assert_ptr_null(geometry->links[TILED_SOUTH]);
    ck_assert_uint_eq(geometry->seams, MAP_GEOMETRY_SEAM_CLOSED << (2 * TILED_NORTH) |
                                           MAP_GEOMETRY_SEAM_CLOSED << (2 * TILED_EAST) |
                                           MAP_GEOMETRY_SEAM_LIGHT << (2 * TILED_UP));
    ck_assert(!map_geometry_get("/deep/missing")->offered);

    map_geometry_piece_t piece = decode("/deep/cave_5_5");
    ck_assert_uint_eq(cell_at(&piece, 0, 0)->structure,
                      UINT32_C(0x3ff) | CELESTIAL_CLOSURE_IN | CELESTIAL_CLOSURE_COVER_OPEN);
    map_geometry_piece_free(&piece);
}
END_TEST

START_TEST(test_unusable_maps_are_not_offered) {
    write_file("/legacy", "arch map\nwidth 4\nheight 4\nend\n");
    write_file("/truncated", "arch map\nname x\ncelestial_schema 1\nsky_above open\n");
    write_file("/oversized", "arch map\ncelestial_schema 1\nsky_above open\nwidth 65\n"
                             "height 4\nend\n");
    write_map("/broken", "sky_above open\n", "arch floor_black1a\nx 4\ny 0\nend\n");
    write_map("/half", "sky_above open\n", "arch floor_black1a\nx 1\n");
    write_map("/random/1", "sky_above open\n", "");
    static const char *const paths[] = {"/legacy", "/truncated", "/oversized", "/broken", "/half",
                                        "/random/1", "/none", "relative", "/../etc/passwd",
                                        "/player$map"};
    for (size_t i = 0; i < arraysize(paths); i++) {
        const map_geometry_t *geometry = map_geometry_get(paths[i]);
        ck_assert_msg(!geometry->offered, "%s", paths[i]);
        ck_assert_ptr_null(geometry->data);
        /* Remembered, not tried again. */
        ck_assert_ptr_eq(map_geometry_get(paths[i]), geometry);
    }
}
END_TEST

START_TEST(test_piece_ignores_the_running_map) {
    write_map("/live", "sky_above open\n",
              "arch floor_black1a\nx 1\ny 1\nend\narch celestial_door1_locked\nx 1\ny 1\n"
              "celestial_aperture_id 0000000000000001\nend\n"
              "arch wall_wood1_1\nx 2\ny 1\nend\n"
              "arch torch_wall_1_unlit\nx 3\ny 1\nglow_radius 5\nend\n"
              "arch beacon\nx 0\ny 0\nname geometry beacon\nend\n"
              "arch sound_ambient\nx 0\ny 1\nrace rain1.ogg\nmatch hour >= 6\nend\n");
    mapstruct *map = ready_map_name("/live", NULL, MAP_NO_DYNAMIC);
    ck_assert_ptr_nonnull(map);
    shstr *name = add_string("geometry beacon");
    object *beacon = beacon_locate(name);
    ck_assert_ptr_nonnull(beacon);
    uint8_t before[32];
    size_t maps = 0;
    for (mapstruct *known = first_map; known != NULL; known = known->next) {
        maps++;
    }
    object *active = active_objects;
    uint64_t geometry_epoch = los_geometry_epoch(), publication_epoch = los_publication_epoch();

    const map_geometry_t *geometry = map_geometry_get("/live");
    ck_assert(geometry->offered);
    memcpy(before, geometry->digest, sizeof(before));

    for (mapstruct *known = first_map; known != NULL; known = known->next) {
        maps--;
    }
    ck_assert_uint_eq(maps, 0);
    ck_assert_ptr_eq(active_objects, active);
    ck_assert_uint_eq(los_geometry_epoch(), geometry_epoch);
    ck_assert_uint_eq(los_publication_epoch(), publication_epoch);
    ck_assert_ptr_eq(beacon_locate(name), beacon);

    /* Open the door, tear down the wall, put out the lamp. */
    object *door = GET_MAP_OB_LAYER(map, 1, 1, LAYER_WALL, 0);
    CLEAR_FLAG(door, FLAG_DOOR_CLOSED);
    CLEAR_FLAG(door, FLAG_BLOCKSVIEW);
    object_update(door, UP_OBJ_ALL);
    object *wall = GET_MAP_OB_LAYER(map, 2, 1, LAYER_WALL, 0);
    object_remove(wall, 0);
    object_destroy(wall);
    object *lamp = GET_MAP_OB_LAYER(map, 3, 1, LAYER_WALL, 0);
    object_remove(lamp, 0);
    object_destroy(lamp);
    map_geometry_deinit();
    geometry = map_geometry_get("/live");
    ck_assert(geometry->offered);
    ck_assert_mem_eq(geometry->digest, before, sizeof(before));
    ck_assert_ptr_eq(beacon_locate(name), beacon);

    swap_map(map, 1);
    map_geometry_deinit();
    geometry = map_geometry_get("/live");
    ck_assert(geometry->offered);
    ck_assert_mem_eq(geometry->digest, before, sizeof(before));
    free_string_shared(name);
}
END_TEST

/** Reading a copy must leave cached celestial fields valid. */
START_TEST(test_reading_keeps_cached_dependencies) {
    write_map("/kept", "sky_above open\n", "arch floor_black1a\nx 1\ny 1\nend\n");
    write_map("/other_5_5", "sky_above open\ntile_path_2 /kept\n"
              "celestial_boundary_2 continuous\n", "arch floor_black1a\nx 1\ny 1\nend\n");
    mapstruct *map = ready_map_name("/kept", NULL, MAP_NO_DYNAMIC);
    ck_assert_ptr_nonnull(map);
    ck_assert(map_get_darkness(map, 1, 1, NULL) >= 0);
    ck_assert(celestial_dependencies_field_fresh(map, false));
    ck_assert(map_geometry_get("/other_5_5")->offered);
    ck_assert(map_geometry_get("/kept")->offered);
    ck_assert(celestial_dependencies_field_fresh(map, false));
    ck_assert_ptr_null(map->tile_map[TILED_WEST]);
}
END_TEST

START_TEST(test_decoder_rejects_damage) {
    write_map("/damage", "sky_above open\n",
              "arch floor_black1a\nx 1\ny 1\nend\narch light1\nx 0\ny 0\nend\n"
              "arch bed_double\nx 0\ny 0\nend\n");
    const map_geometry_t *geometry = map_geometry_get("/damage");
    uint8_t *data = map_geometry_unpack(geometry);
    ck_assert_ptr_nonnull(data);
    map_geometry_piece_t piece;
    /* Exact buffers, so that a sanitizer sees any read past the end. */
    for (size_t size = 0; size <= (size_t)geometry->size + 1; size++) {
        uint8_t *copy = xcalloc(1, MAX(size, 1));
        memcpy(copy, data, MIN(size, geometry->size));
        ck_assert_int_eq(map_geometry_piece_decode(copy, size, &piece), size == geometry->size);
        map_geometry_piece_free(&piece);
        free(copy);
    }
    static const struct {
        size_t offset;
        uint8_t value;
    } damages[] = {
        {0, 2},     /* format */
        {1, 0},     /* width */
        {8, 0},     /* no cells */
        {10, 0x20}, /* reserved kind bit of the first object */
    };
    for (size_t i = 0; i < arraysize(damages); i++) {
        uint8_t kept = data[damages[i].offset];
        data[damages[i].offset] = damages[i].value;
        ck_assert_msg(!map_geometry_piece_decode(data, geometry->size, &piece), "damage %zu", i);
        map_geometry_piece_free(&piece);
        data[damages[i].offset] = kept;
    }
    /* The last tile names a cell record that does not exist. */
    data[geometry->size - 1] = 0xff;
    ck_assert(!map_geometry_piece_decode(data, geometry->size, &piece));
    map_geometry_piece_free(&piece);
    free(data);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("map_geometry");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    tcase_add_checked_fixture(tc_core, setup, teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_drawn_things_are_included);
    tcase_add_test(tc_core, test_secrets_items_and_creatures_stay_out);
    tcase_add_test(tc_core, test_reading_sets_no_creature_up);
    tcase_add_test(tc_core, test_scripted_visibility_stays_out);
    tcase_add_test(tc_core, test_secret_passage_looks_like_any_wall);
    tcase_add_test(tc_core, test_room_lights_are_listed_apart);
    tcase_add_test(tc_core, test_multipart_object_at_an_edge);
    tcase_add_test(tc_core, test_exit_under_a_roof_on_another_sub_layer);
    tcase_add_test(tc_core, test_many_records_and_the_packet_limit);
    tcase_add_test(tc_core, test_sky_cover_and_links);
    tcase_add_test(tc_core, test_unusable_maps_are_not_offered);
    tcase_add_test(tc_core, test_piece_ignores_the_running_map);
    tcase_add_test(tc_core, test_reading_keeps_cached_dependencies);
    tcase_add_test(tc_core, test_decoder_rejects_damage);
    return s;
}

void check_server_map_geometry(void) {
    check_run_suite(suite(), __FILE__);
}
