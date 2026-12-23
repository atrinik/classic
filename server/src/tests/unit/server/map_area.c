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

#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <initialization.h>
#include <map.h>
#include <map_area.h>
#include <network_metrics.h>
#include <object.h>
#include <player.h>
#include <server.h>
#include <spatial.h>
#include <tod.h>
#include <toolkit/celestial_model.h>
#include <toolkit/packet.h>
#include <toolkit/path.h>

/** A directory of map files that stands in for the content's. */
static char root[] = "/tmp/atrinik-map-area-XXXXXX";

static void setup(void) {
    ck_assert_ptr_nonnull(mkdtemp(root));
    snprintf(VS(settings.mapspath), "%s", root);
    settings.map_area = true;
    pticks++;
}

static void teardown(void) {
    map_geometry_deinit();
    char command[HUGE_BUF];
    snprintf(VS(command), "rm -rf '%s'", root);
    ck_assert_int_eq(system(command), 0);
    snprintf(VS(root), "%s", "/tmp/atrinik-map-area-XXXXXX");
}

/** Write a map file with a size, more header lines and objects. */
static void write_map(const char *path, int size, const char *header, const char *objects) {
    char file[HUGE_BUF];
    snprintf(VS(file), "%s%s", root, path);
    path_ensure_directories(file);
    FILE *fp = fopen(file, "wb");
    ck_assert_ptr_nonnull(fp);
    ck_assert_int_gt(fprintf(fp,
                             "arch map\nname Fixture\ncelestial_schema 1\nwidth %d\n"
                             "height %d\ndifficulty 1\nsky_above %s\n%send\n%s",
                             size,
                             size,
                             strstr(header, "tile_path_9") ? "linked" : "open",
                             header,
                             objects),
                     0);
    ck_assert_int_eq(fclose(fp), 0);
}

/** Write a square of maps named so that the loader links them. */
static void write_grid(int count, int size) {
    char path[MAX_BUF];
    for (int y = 1; y <= count; y++) {
        for (int x = 1; x <= count; x++) {
            snprintf(VS(path), "/grid/m_%d_%d", x, y);
            write_map(path, size, "", "");
        }
    }
}

/** A player on a map file, with what entering queued thrown away. */
static object *enter(const char *path) {
    mapstruct *map;
    object *pl;
    /* Where the dummy player starts. */
    write_map(EMERGENCY_MAPPATH, 24, "", "");
    check_setup_env_pl(&map, &pl);
    map = ready_map_name(path, NULL, 0);
    ck_assert_ptr_nonnull(map);
    ck_assert(object_enter_map(pl, NULL, map, 1, 1, true));
    draw_client_map(pl);
    socket_buffer_clear(CONTR(pl)->cs);
    return pl;
}

static void command(object *pl, const uint8_t *data, size_t len) {
    socket_command_map_area(CONTR(pl)->cs, CONTR(pl), (uint8_t *)data, len, 0);
}

static void set(object *pl, uint8_t distance) {
    command(pl, (const uint8_t[]){MAP_AREA_ACTION_SET, distance}, 2);
}

static void get(object *pl, const uint32_t *ids, size_t count) {
    packet_struct *packet = packet_new(SERVER_CMD_MAP_AREA, 256, 0);
    packet_writer_write_uint8(packet, MAP_AREA_ACTION_GET);
    packet_writer_write_uint8(packet, (uint8_t)count);
    for (size_t i = 0; i < count; i++) {
        packet_writer_write_uint32(packet, ids[i]);
    }
    command(pl, packet->data, packet->len);
    packet_free(packet);
}

/** Commands queued for the client, in order, without those not of interest. */
typedef struct sent {
    size_t count;
    uint8_t types[1024];
    const packet_struct *packets[1024];
} sent_t;

static sent_t sent_commands(object *pl) {
    sent_t sent = {0};
    for (packet_struct *packet = CONTR(pl)->cs->packets; packet != NULL; packet = packet->next) {
        if (packet->type != 0 || packet->len < 3) {
            continue;
        }
        uint8_t type = packet->data[packet->len - 1];
        if (type == CLIENT_CMD_MAP || type == CLIENT_CMD_MAP_AREA || type == CLIENT_CMD_MAP_PIECE ||
            type == CLIENT_CMD_CELESTIAL || type == CLIENT_CMD_CELESTIAL_STRUCTURE) {
            ck_assert_uint_lt(sent.count, arraysize(sent.types));
            sent.types[sent.count] = type;
            sent.packets[sent.count++] = packet->next;
            packet = packet->next;
        }
    }
    return sent;
}

/** One tick for one player: draw, then answer requests. */
static sent_t tick(object *pl) {
    pticks++;
    socket_buffer_clear(CONTR(pl)->cs);
    draw_client_map(pl);
    map_area_service(CONTR(pl)->cs);
    return sent_commands(pl);
}

static const packet_struct *find(const sent_t *sent, uint8_t type) {
    for (size_t i = 0; i < sent->count; i++) {
        if (sent->types[i] == type) {
            return sent->packets[i];
        }
    }
    return NULL;
}

typedef struct entry {
    uint32_t id;
    int16_t x, y;
    int8_t level;
    uint8_t sky, slot, digest[32];
    uint32_t seams, size;
} entry_t;

/** Decode a MAP_AREA packet as a client does. */
static size_t read_area(const packet_struct *packet, uint8_t *distance, entry_t *entries) {
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    *distance = packet_reader_read_uint8(&reader);
    size_t count = packet_reader_read_uint16(&reader);
    ck_assert_uint_le(count, MAP_AREA_MAPS_MAX);
    ck_assert_uint_eq(packet->len, 3 + 51 * count);
    for (size_t i = 0; i < count; i++) {
        entries[i].id = packet_reader_read_uint32(&reader);
        entries[i].x = packet_reader_read_int16(&reader);
        entries[i].y = packet_reader_read_int16(&reader);
        entries[i].level = packet_reader_read_int8(&reader);
        entries[i].sky = packet_reader_read_uint8(&reader);
        entries[i].seams = packet_reader_read_uint32(&reader);
        entries[i].slot = packet_reader_read_uint8(&reader);
        entries[i].size = packet_reader_read_uint32(&reader);
        memcpy(entries[i].digest, packet_reader_read_view(&reader, 32).data, 32);
    }
    ck_assert(packet_reader_finish(&reader));
    return count;
}

/** Check a MAP_PIECE packet; the bytes after the status must be the entry's. */
static void check_piece(const packet_struct *packet, uint32_t id, const map_geometry_t *geometry) {
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint32(&reader), id);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), geometry == NULL);
    size_t size = geometry != NULL ? geometry->data_size : 0;
    ck_assert_uint_eq(packet_reader_remaining(&reader), size);
    if (geometry != NULL) {
        ck_assert_mem_eq(packet_reader_read_view(&reader, size).data, geometry->data, size);
    }
}

START_TEST(test_area_follows_its_map_packet) {
    write_map("/a/m_5_5", 4, "tile_path_9 /a/top\ncelestial_boundary_9 continuous\n", "");
    write_map("/a/m_6_5", 6, "", "");
    write_map("/a/m_5_4", 5, "", "");
    write_map("/a/m_4_6", 3, "", "");
    write_map("/a/top", 4, "tile_path_10 /a/m_5_5\ncelestial_boundary_10 continuous\n", "");
    object *pl = enter("/a/m_5_5");

    /* Nothing is sent to a client that did not ask. */
    sent_t sent = tick(pl);
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));

    set(pl, 200);
    sent = tick(pl);
    ck_assert_uint_ge(sent.count, 2);
    ck_assert_uint_eq(sent.types[sent.count - 2], CLIENT_CMD_MAP);
    ck_assert_uint_eq(sent.types[sent.count - 1], CLIENT_CMD_MAP_AREA);
    uint8_t distance;
    entry_t entries[MAP_AREA_MAPS_MAX];
    const packet_struct *packet = sent.packets[sent.count - 1];
    ck_assert_uint_eq(read_area(packet, &distance, entries), 5);
    ck_assert_uint_eq(distance, MAP_AREA_DISTANCE_MAX);
    static const struct {
        const char *path;
        int16_t x, y;
        int8_t level;
    } expected[] = {
        {"/a/m_5_5", 0, 0, 0},
        {"/a/m_5_4", 0, -5, 0},
        {"/a/m_6_5", 4, 0, 0},
        {"/a/m_4_6", -3, 4, 0},
        {"/a/top", 0, 0, 1},
    };
    for (size_t i = 0; i < arraysize(expected); i++) {
        const map_geometry_t *geometry = map_geometry_find(expected[i].path);
        ck_assert_ptr_nonnull(geometry);
        ck_assert_uint_eq(entries[i].id, geometry->id);
        ck_assert_int_eq(entries[i].x, expected[i].x);
        ck_assert_int_eq(entries[i].y, expected[i].y);
        ck_assert_int_eq(entries[i].level, expected[i].level);
        ck_assert_uint_eq(entries[i].sky, geometry->sky);
        ck_assert_uint_eq(entries[i].seams, geometry->seams);
        ck_assert_uint_eq(entries[i].size, geometry->size);
        ck_assert_mem_eq(entries[i].digest, geometry->digest, 32);
        ck_assert_uint_eq(entries[i].slot, celestial_slot_find(CONTR(pl)->cs, geometry->profile));
        ck_assert_uint_ne(entries[i].slot, CELESTIAL_PROTOCOL_SLOT_NONE);
    }
    /* Exact bytes of the head and the third entry's position. */
    ck_assert_mem_eq(packet->data, ((const uint8_t[]){64, 0, 5}), 3);
    ck_assert_mem_eq(packet->data + 3 + 2 * 51 + 4, ((const uint8_t[]){0, 4, 0, 0, 0, 1}), 6);

    /* Once is enough, also while the player walks about the map. */
    sent = tick(pl);
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));
    object_remove(pl, 0);
    pl->x = 2;
    pl = object_insert_map(pl, pl->map, NULL, 0);
    sent = tick(pl);
    ck_assert_ptr_nonnull(find(&sent, CLIENT_CMD_MAP));
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));

    /* Asking again gets the list again. */
    set(pl, 1);
    sent = tick(pl);
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 5);
    ck_assert_uint_eq(distance, 1);
}
END_TEST

START_TEST(test_distance_and_levels_bound_the_area) {
    write_grid(9, 24);
    map_area_place_t places[MAP_AREA_MAPS_MAX];
    size_t count;
    for (int i = 0; i < 20; i++) {
        pticks++;
        (void)map_area_collect("/grid/m_5_5", 64, places, &count);
    }
    static const struct {
        int distance;
        size_t count;
    } cases[] = {{1, 9}, {24, 9}, {25, 25}, {48, 25}, {49, 49}, {64, 49}};
    for (size_t i = 0; i < arraysize(cases); i++) {
        ck_assert(map_area_collect("/grid/m_5_5", cases[i].distance, places, &count));
        ck_assert_msg(count == cases[i].count, "distance %d: %zu maps", cases[i].distance, count);
    }
    /* What lies outside in any case is not even read. */
    ck_assert_ptr_null(map_geometry_find("/grid/m_1_5"));

    char path[MAX_BUF], header[MAX_BUF];
    for (int level = 0; level < 9; level++) {
        snprintf(VS(path), "/tower/%d", level);
        snprintf(VS(header), "tile_path_9 /tower/%d\ncelestial_boundary_9 continuous\n", level + 1);
        write_map(path, 4, header, "");
    }
    pticks++;
    ck_assert(map_area_collect("/tower/0", 64, places, &count));
    ck_assert_uint_eq(count, 1 + MAP_AREA_LEVELS);
    ck_assert_int_eq(places[count - 1].level, MAP_AREA_LEVELS);
}
END_TEST

/** The area says where a tile is as MAP2's own search does. */
START_TEST(test_places_agree_with_the_view) {
    write_grid(3, 5);
    object *pl = enter("/grid/m_2_2");
    pticks += 2;
    map_area_place_t places[MAP_AREA_MAPS_MAX];
    size_t count;
    ck_assert(map_area_collect("/grid/m_2_2", 64, places, &count) ||
              (pticks++, map_area_collect("/grid/m_2_2", 64, places, &count)));
    ck_assert_uint_eq(count, 9);
    for (size_t i = 0; i < count; i++) {
        spatial_cell cell = {0};
        for (int tries = 0; tries < 20 && cell.map == NULL; tries++) {
            pticks++;
            draw_client_map(pl);
            (void)spatial_resolve(pl->map, places[i].x + 2, places[i].y + 3, 0, &cell);
        }
        ck_assert_ptr_nonnull(cell.map);
        ck_assert_str_eq(cell.map->path, places[i].geometry->path);
        ck_assert_int_eq(cell.x, 2);
        ck_assert_int_eq(cell.y, 3);
    }
}
END_TEST

START_TEST(test_only_eight_maps_are_read_in_a_tick) {
    write_grid(5, 16);
    object *pl = enter("/grid/m_3_3");
    map_geometry_deinit();
    set(pl, 64);
    for (int round = 0; round < 3; round++) {
        sent_t sent = tick(pl);
        ck_assert_ptr_nonnull(find(&sent, CLIENT_CMD_MAP));
        ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));
        size_t known = 0;
        char path[MAX_BUF];
        for (int i = 0; i < 25; i++) {
            snprintf(VS(path), "/grid/m_%d_%d", i % 5 + 1, i / 5 + 1);
            known += map_geometry_find(path) != NULL;
        }
        ck_assert_uint_eq(known, MAP_AREA_TICK_READS * (round + 1));
    }
    uint8_t distance;
    entry_t entries[MAP_AREA_MAPS_MAX];
    sent_t sent;
    size_t ticks = 0;
    do {
        sent = tick(pl);
        ck_assert_uint_lt(ticks++, 10);
    } while (find(&sent, CLIENT_CMD_MAP_AREA) == NULL);
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 25);
}
END_TEST

START_TEST(test_each_request_gets_one_answer) {
    write_grid(2, 4);
    write_map("/elsewhere", 4, "", "");
    object *pl = enter("/grid/m_1_1");
    socket_struct *cs = CONTR(pl)->cs;
    const map_geometry_t *here = map_geometry_get("/grid/m_1_1");
    const map_geometry_t *next = map_geometry_get("/grid/m_2_1");
    const map_geometry_t *other = map_geometry_get("/elsewhere");
    ck_assert(here->offered && next->offered && other->offered);

    /* While the feature is off nothing is given out. */
    get(pl, &here->id, 1);
    sent_t sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, 1);
    check_piece(sent.packets[0], here->id, NULL);
    ck_assert_ptr_null(cs->map_area);

    set(pl, 64);
    (void)tick(pl);
    socket_buffer_clear(cs);
    /* Known to the server, but never offered to this client. */
    uint32_t ids[] = {next->id, other->id, here->id, next->id};
    get(pl, ids, 4);
    get(pl, ids, 1);
    map_area_service(cs);
    sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, 3);
    check_piece(sent.packets[0], next->id, next);
    check_piece(sent.packets[1], other->id, NULL);
    check_piece(sent.packets[2], here->id, here);
    /* Answered, so it may be asked for again. */
    socket_buffer_clear(cs);
    get(pl, ids, 1);
    map_area_service(cs);
    sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, 1);
    check_piece(sent.packets[0], next->id, next);

    /* More than can wait: refused at once, the rest when their turn comes. */
    socket_buffer_clear(cs);
    for (uint32_t i = 0; i < 9; i++) {
        uint32_t many[MAP_AREA_REQUEST_MAX];
        for (uint32_t j = 0; j < MAP_AREA_REQUEST_MAX; j++) {
            many[j] = i * MAP_AREA_REQUEST_MAX + j + 1;
        }
        get(pl, many, MAP_AREA_REQUEST_MAX);
    }
    sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, MAP_AREA_REQUEST_MAX);
    check_piece(sent.packets[0], MAP_AREA_WAITING_MAX + 1, NULL);
    ck_assert_uint_eq(cs->map_area->waiting_count, MAP_AREA_WAITING_MAX);

    /* Turning it off answers all that wait, and forgets the list. */
    socket_buffer_clear(cs);
    set(pl, 0);
    sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, MAP_AREA_WAITING_MAX);
    check_piece(sent.packets[0], 1, NULL);
    ck_assert_ptr_null(cs->map_area);
    sent = tick(pl);
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));
    set(pl, 64);
    get(pl, ids, 1);
    socket_buffer_clear(cs);
    map_area_service(cs);
    sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, 1);
    check_piece(sent.packets[0], next->id, NULL);
    sent = tick(pl);
    ck_assert_ptr_nonnull(find(&sent, CLIENT_CMD_MAP_AREA));
}
END_TEST

START_TEST(test_malformed_requests_change_nothing) {
    write_grid(2, 4);
    object *pl = enter("/grid/m_1_1");
    socket_struct *cs = CONTR(pl)->cs;
    set(pl, 64);
    (void)tick(pl);
    get(pl, &cs->map_area->maps[0]->id, 1);
    socket_buffer_clear(cs);
    map_area_t before = *cs->map_area;

    uint8_t long_get[2 + 4 * 256];
    memset(long_get, 0, sizeof(long_get));
    long_get[0] = MAP_AREA_ACTION_GET;
    static const struct {
        uint8_t head[6];
        size_t len;
        uint8_t count;
    } cases[] = {
        {{0}, 0, 0}, /* empty */
        {{MAP_AREA_ACTION_SET}, 1, 0}, /* no distance */
        {{MAP_AREA_ACTION_SET, 9, 1}, 3, 0}, /* a byte too many */
        {{MAP_AREA_ACTION_GET}, 1, 0}, /* no count */
        {{MAP_AREA_ACTION_GET, 0}, 2, 0}, /* asks for nothing */
        {{MAP_AREA_ACTION_GET, 1}, 2, 0}, /* no id */
        {{MAP_AREA_ACTION_GET, 1, 0, 0, 1}, 5, 0}, /* part of an id */
        {{2, 1}, 2, 0}, /* unknown action */
        {{255, 255}, 2, 0},
        {{0}, 2 + 4 * 1 + 1, 1}, /* trailing byte after the last id */
        {{0}, 2 + 4 * 31, 32}, /* one id short */
        {{0}, 2 + 4 * 33, 33}, /* one more than allowed */
        {{0}, 2 + 4 * 255, 255},
    };
    for (size_t i = 0; i < arraysize(cases); i++) {
        packet_reader_scope_t scope;
        packet_reader_scope_begin(&scope);
        if (cases[i].count != 0) {
            long_get[1] = cases[i].count;
            command(pl, long_get, cases[i].len);
        } else {
            /* Its own allocation, so that reading past the end is noticed. */
            uint8_t *data = xmalloc(MAX(cases[i].len, 1));
            memcpy(data, cases[i].head, cases[i].len);
            command(pl, data, cases[i].len);
            free(data);
        }
        ck_assert_msg(packet_reader_scope_finish(&scope) != PACKET_ERROR_NONE, "case %zu", i);
        ck_assert_mem_eq(cs->map_area, &before, sizeof(before));
        ck_assert_uint_eq(sent_commands(pl).count, 0);
        ck_assert_int_eq(cs->state, ST_PLAYING);
    }
}
END_TEST

START_TEST(test_pieces_are_spread_over_ticks) {
    /* Maps with many different floors, so that a piece takes several kilobytes. */
    size_t capacity = 64 * 64 * 64, used = 0;
    char *objects = xmalloc(capacity);
    unsigned int seed = 1;
    for (int y = 0; y < 48; y++) {
        for (int x = 0; x < 48; x++) {
            seed = seed * 1103515245U + 12345U;
            used += (size_t)snprintf(objects + used,
                                     capacity - used,
                                     "arch floor_black1a\nx %d\ny %d\nz %u\nalign %u\nend\n",
                                     x,
                                     y,
                                     seed >> 16 & 63,
                                     seed >> 22 & 63);
        }
    }
    char path[MAX_BUF];
    for (int i = 1; i <= 5; i++) {
        snprintf(VS(path), "/big/m_%d_1", i);
        write_map(path, 48, "", objects);
    }
    free(objects);
    object *pl = enter("/big/m_3_1");
    socket_struct *cs = CONTR(pl)->cs;
    set(pl, 64);
    (void)tick(pl);
    ck_assert_uint_eq(cs->map_area->count, 5);
    uint32_t ids[5];
    size_t total = 0;
    for (size_t i = 0; i < 5; i++) {
        ids[i] = cs->map_area->maps[i]->id;
        total += cs->map_area->maps[i]->data_size;
    }
    ck_assert_uint_gt(total, MAP_AREA_TICK_BYTES);
    get(pl, ids, 5);
    size_t received = 0, ticks = 0;
    while (received < 5) {
        socket_buffer_clear(cs);
        map_area_service(cs);
        sent_t sent = sent_commands(pl);
        ck_assert_uint_gt(sent.count, 0);
        size_t bytes = 0;
        for (size_t i = 0; i < sent.count; i++) {
            check_piece(sent.packets[i], ids[received], cs->map_area->maps[received]);
            received++;
            bytes += sent.packets[i]->len;
        }
        ck_assert(bytes <= MAP_AREA_TICK_BYTES || sent.count == 1);
        ticks++;
    }
    ck_assert_uint_ge(ticks, total / MAP_AREA_TICK_BYTES + 1);

    /* A connection that is behind gets no pieces on top. */
    get(pl, ids, 1);
    socket_buffer_clear(cs);
    packet_struct *backlog = packet_new(CLIENT_CMD_DRAWINFO, MAP_AREA_TICK_BYTES, 0);
    static const uint8_t zeros[MAP_AREA_TICK_BYTES];
    packet_writer_write_bytes(backlog, zeros, sizeof(zeros));
    socket_send_packet(cs, backlog);
    map_area_service(cs);
    ck_assert_uint_eq(sent_commands(pl).count, 0);
    socket_buffer_clear(cs);
    map_area_service(cs);
    ck_assert_uint_eq(sent_commands(pl).count, 1);
}
END_TEST

START_TEST(test_area_changes_with_the_map) {
    write_grid(4, 64);
    write_map("/far", 4, "", "");
    object *pl = enter("/grid/m_1_1");
    socket_struct *cs = CONTR(pl)->cs;
    set(pl, 1);
    sent_t sent = tick(pl);
    uint8_t distance;
    entry_t entries[MAP_AREA_MAPS_MAX];
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 4);
    uint32_t both = map_geometry_find("/grid/m_2_1")->id;
    uint32_t only_before = map_geometry_find("/grid/m_1_1")->id;

    /* Two maps on, a waiting request is answered by the list then in force. */
    get(pl, (const uint32_t[]){only_before, both}, 2);
    mapstruct *map = ready_map_name("/grid/m_3_1", NULL, 0);
    ck_assert(object_enter_map(pl, NULL, map, 1, 1, true));
    pticks++;
    do {
        socket_buffer_clear(cs);
        draw_client_map(pl);
        sent = sent_commands(pl);
        pticks++;
    } while (find(&sent, CLIENT_CMD_MAP_AREA) == NULL);
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 6);
    ck_assert_uint_eq(entries[0].id, map_geometry_find("/grid/m_3_1")->id);
    socket_buffer_clear(cs);
    map_area_service(cs);
    sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, 2);
    check_piece(sent.packets[0], only_before, NULL);
    check_piece(sent.packets[1], both, map_geometry_find("/grid/m_2_1"));

    /* A map that stands for no file has an empty area, and is not remembered. */
    static const char *const unlisted[] = {"/random/7", "/python-maps/x"};
    for (size_t i = 0; i < arraysize(unlisted); i++) {
        mapstruct *generated = get_empty_map(8, 8);
        FREE_AND_COPY_HASH(generated->name, "Generated");
        FREE_AND_COPY_HASH(generated->path, unlisted[i]);
        ck_assert(object_enter_map(pl, NULL, generated, 1, 1, true));
        sent = tick(pl);
        ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 0);
        ck_assert_ptr_null(map_geometry_find(unlisted[i]));
    }
    /* Nor has a private copy of a map file. */
    map = ready_map_name("/far", NULL, 0);
    map->map_flags |= MAP_FLAG_UNIQUE;
    ck_assert(object_enter_map(pl, NULL, map, 1, 1, true));
    sent = tick(pl);
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 0);
    ck_assert_ptr_null(map_geometry_find("/far"));
    map->map_flags &= ~MAP_FLAG_UNIQUE;

    /* Nor a map the server makes up beyond the last map file. */
    mapstruct *last = ready_map_name("/grid/m_1_1", NULL, 0);
    map = ready_map_name("/grid/m_1_9", last, 0);
    ck_assert_ptr_nonnull(map);
    ck_assert(object_enter_map(pl, NULL, map, 1, 1, true));
    sent = tick(pl);
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 0);
    ck_assert_ptr_null(map_geometry_find("/grid/m_1_9"));
}
END_TEST

/** A second player, with a connection of its own. */
static object *enter_another(const char *path) {
    object *pl = player_get_dummy(NULL, NULL);
    ck_assert(object_enter_map(pl, NULL, ready_map_name(path, NULL, 0), 2, 2, true));
    draw_client_map(pl);
    socket_buffer_clear(CONTR(pl)->cs);
    return pl;
}

START_TEST(test_connections_are_separate) {
    write_grid(1, 8);
    object *pl = enter("/grid/m_1_1");
    set(pl, 64);
    tick(pl);
    uint32_t id = map_geometry_find("/grid/m_1_1")->id;
    /* A new connection starts without the feature and its list. */
    object *other = enter_another("/grid/m_1_1");
    ck_assert_ptr_null(CONTR(other)->cs->map_area);
    get(other, &id, 1);
    sent_t sent = sent_commands(other);
    ck_assert_uint_eq(sent.count, 1);
    check_piece(sent.packets[0], id, NULL);
    sent = tick(other);
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));
}
END_TEST

/** The map files read so far of the n x n grid. */
static size_t grid_read(int n) {
    size_t known = 0;
    char path[MAX_BUF];
    for (int i = 0; i < n * n; i++) {
        snprintf(VS(path), "/grid/m_%d_%d", i % n + 1, i / n + 1);
        known += map_geometry_find(path) != NULL;
    }
    return known;
}

START_TEST(test_players_share_the_reads_and_may_leave) {
    write_grid(8, 16);
    write_map("/alone", 8, "", "");
    object *pl = enter("/grid/m_1_1");
    object *other = enter_another("/grid/m_8_8");
    map_geometry_deinit();
    set(pl, 64);
    set(other, 64);
    for (size_t round = 1; round <= 2; round++) {
        pticks++;
        draw_client_map(pl);
        draw_client_map(other);
        ck_assert_uint_eq(grid_read(8), MAP_AREA_TICK_READS * round);
    }
    sent_t sent = sent_commands(pl);
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));

    /* Gone before its area was read: only the new map's list comes. */
    ck_assert(object_enter_map(pl, NULL, ready_map_name("/alone", NULL, 0), 1, 1, true));
    uint8_t distance;
    entry_t entries[MAP_AREA_MAPS_MAX];
    sent = tick(pl);
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, entries), 1);
    ck_assert_uint_eq(entries[0].id, map_geometry_find("/alone")->id);
    for (int i = 0; i < 8; i++) {
        sent = tick(pl);
        ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));
    }
}
END_TEST

/** Entering a map again voids the client's list, although nothing in it changed. */
START_TEST(test_new_map_packet_always_brings_a_list) {
    write_grid(1, 8);
    object *pl = enter("/grid/m_1_1");
    set(pl, 64);
    (void)tick(pl);
    CONTR(pl)->last_update = NULL;
    sent_t sent = tick(pl);
    ck_assert_uint_eq(find(&sent, CLIENT_CMD_MAP)->data[0], MAP_UPDATE_CMD_NEW);
    ck_assert_ptr_nonnull(find(&sent, CLIENT_CMD_MAP_AREA));
}
END_TEST

/** The slots of a CELESTIAL packet, as a bit set of the first 64. */
static uint64_t celestial_slots(const packet_struct *packet) {
    ck_assert_ptr_nonnull(packet);
    static celestial_protocol_slot_t slots[CELESTIAL_PROTOCOL_SLOTS_MAX];
    uint32_t generation;
    uint64_t start_seconds, found = 0;
    size_t count;
    ck_assert(celestial_protocol_read(packet->data,
                                      packet->len,
                                      &generation,
                                      &start_seconds,
                                      slots,
                                      &count));
    for (size_t i = 0; i < count; i++) {
        ck_assert_uint_lt(slots[i].slot, 64);
        found |= UINT64_C(1) << slots[i].slot;
    }
    return found;
}

/** A region with other light that the area reaches and the view does not. */
START_TEST(test_light_of_the_area_comes_first) {
    write_map("/two/m_1_1", 64, "", "");
    write_map("/two/m_2_1", 64, "region celestial_fixtures_scaled\n", "");
    object *pl = enter("/two/m_1_1");
    socket_struct *cs = CONTR(pl)->cs;
    cs->celestial_sent = false;
    sent_t sent = tick(pl);
    uint64_t before = celestial_slots(find(&sent, CLIENT_CMD_CELESTIAL));
    ck_assert_int_eq(__builtin_popcountll(before), 1);

    set(pl, 64);
    sent = tick(pl);
    static const uint8_t order[] = {CLIENT_CMD_CELESTIAL,
                                    CLIENT_CMD_CELESTIAL_STRUCTURE,
                                    CLIENT_CMD_MAP,
                                    CLIENT_CMD_MAP_AREA};
    ck_assert_uint_eq(sent.count, arraysize(order));
    ck_assert_mem_eq(sent.types, order, sizeof(order));
    uint8_t distance;
    entry_t entries[MAP_AREA_MAPS_MAX];
    ck_assert_uint_eq(read_area(sent.packets[3], &distance, entries), 2);
    uint64_t both = UINT64_C(1) << entries[0].slot | UINT64_C(1) << entries[1].slot;
    ck_assert_uint_ne(entries[0].slot, entries[1].slot);
    ck_assert_uint_eq(celestial_slots(sent.packets[0]), both);
    ck_assert_uint_eq(both & before, before);
    sent = tick(pl);
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_CELESTIAL));

    /* Seen from the other map, both keep their slots. */
    ck_assert(object_enter_map(pl, NULL, ready_map_name("/two/m_2_1", NULL, 0), 32, 32, true));
    sent = tick(pl);
    ck_assert_uint_eq(celestial_slots(find(&sent, CLIENT_CMD_CELESTIAL)), both);
    entry_t after[MAP_AREA_MAPS_MAX];
    ck_assert_uint_eq(read_area(find(&sent, CLIENT_CMD_MAP_AREA), &distance, after), 2);
    ck_assert_uint_eq(after[0].slot, entries[1].slot);
    ck_assert_uint_eq(after[1].slot, entries[0].slot);

    /* Without the area only what the view shows is sent, as to anyone else. */
    set(pl, 0);
    sent = tick(pl);
    ck_assert_uint_eq(celestial_slots(find(&sent, CLIENT_CMD_CELESTIAL)),
                      UINT64_C(1) << after[0].slot);
}
END_TEST

START_TEST(test_answers_in_a_tick_are_counted) {
    write_grid(1, 8);
    object *pl = enter("/grid/m_1_1");
    socket_struct *cs = CONTR(pl)->cs;
    set(pl, 64);
    tick(pl);
    socket_buffer_clear(cs);
    uint32_t ids[MAP_AREA_REQUEST_MAX];
    for (uint32_t round = 0; round < 2; round++) {
        for (uint32_t i = 0; i < arraysize(ids); i++) {
            ids[i] = round * 100 + i;
        }
        get(pl, ids, round == 0 ? arraysize(ids) : 8);
    }
    map_area_service(cs);
    ck_assert_uint_eq(sent_commands(pl).count, MAP_AREA_TICK_ANSWERS);
    socket_buffer_clear(cs);
    map_area_service(cs);
    ck_assert_uint_eq(sent_commands(pl).count, 8);
}
END_TEST

/** MAP2 may go out without an area made ready, after a celestial command. */
START_TEST(test_unprepared_map_packet_is_made_up_for) {
    write_grid(2, 8);
    object *pl = enter("/grid/m_1_1");
    set(pl, 64);
    ck_assert(object_enter_map(pl, NULL, ready_map_name("/grid/m_2_1", NULL, 0), 1, 1, true));
    sent_t sent = tick(pl);
    ck_assert_ptr_nonnull(find(&sent, CLIENT_CMD_MAP_AREA));
    ck_assert_uint_ne(CONTR(pl)->map_update_cmd, MAP_UPDATE_CMD_SAME);
    socket_buffer_clear(CONTR(pl)->cs);
    draw_client_map2(pl);
    sent = sent_commands(pl);
    ck_assert_ptr_nonnull(find(&sent, CLIENT_CMD_MAP));
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));
    sent = tick(pl);
    ck_assert_ptr_nonnull(find(&sent, CLIENT_CMD_MAP_AREA));
}
END_TEST

START_TEST(test_operator_can_withdraw_it) {
    write_grid(1, 8);
    object *pl = enter("/grid/m_1_1");
    settings.map_area = false;
    set(pl, 64);
    ck_assert_ptr_null(CONTR(pl)->cs->map_area);
    get(pl, (const uint32_t[]){1}, 1);
    sent_t sent = sent_commands(pl);
    ck_assert_uint_eq(sent.count, 1);
    check_piece(sent.packets[0], 1, NULL);

    /* While in use, what waits is refused and no list comes any more. */
    settings.map_area = true;
    set(pl, 64);
    tick(pl);
    uint32_t id = map_geometry_find("/grid/m_1_1")->id;
    socket_buffer_clear(CONTR(pl)->cs);
    get(pl, &id, 1);
    set(pl, 32);
    settings.map_area = false;
    sent = tick(pl);
    ck_assert_ptr_null(find(&sent, CLIENT_CMD_MAP_AREA));
    check_piece(find(&sent, CLIENT_CMD_MAP_PIECE), id, NULL);
    ck_assert_ptr_null(CONTR(pl)->cs->map_area);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("map_area");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    tcase_add_checked_fixture(tc_core, setup, teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_area_follows_its_map_packet);
    tcase_add_test(tc_core, test_distance_and_levels_bound_the_area);
    tcase_add_test(tc_core, test_places_agree_with_the_view);
    tcase_add_test(tc_core, test_only_eight_maps_are_read_in_a_tick);
    tcase_add_test(tc_core, test_each_request_gets_one_answer);
    tcase_add_test(tc_core, test_malformed_requests_change_nothing);
    tcase_add_test(tc_core, test_pieces_are_spread_over_ticks);
    tcase_add_test(tc_core, test_area_changes_with_the_map);
    tcase_add_test(tc_core, test_new_map_packet_always_brings_a_list);
    tcase_add_test(tc_core, test_light_of_the_area_comes_first);
    tcase_add_test(tc_core, test_connections_are_separate);
    tcase_add_test(tc_core, test_players_share_the_reads_and_may_leave);
    tcase_add_test(tc_core, test_answers_in_a_tick_are_counted);
    tcase_add_test(tc_core, test_unprepared_map_packet_is_made_up_for);
    tcase_add_test(tc_core, test_operator_can_withdraw_it);
    return s;
}

void check_server_map_area(void) {
    check_run_suite(suite(), __FILE__);
}
