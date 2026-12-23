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
 * Offers clients the geometry of the maps around the player and sends the
 * pieces they ask for (MAP_GEOMETRY.md).
 */

#include <global.h>

#include <map_area.h>
#include <initialization.h>
#include <network_metrics.h>
#include <server.h>
#include <tod.h>
#include <toolkit/celestial_model.h>
#include <toolkit/datetime.h>
#include <toolkit/packet.h>
#include <toolkit/path.h>

/** Where a linked map lies, by TILED_xxx: -1 before, 0 level with, 1 behind. */
static const int8_t link_x[TILED_NUM] = {0, 1, 0, -1, 1, 1, -1, -1, 0, 0};
static const int8_t link_y[TILED_NUM] = {-1, 0, 1, 0, -1, 1, 1, -1, 0, 0};

/** The entry of a map, or NULL if it would be one read too many this tick. */
static const map_geometry_t *read_geometry(const char *path) {
    static long reads_tick;
    static unsigned int reads;
    const map_geometry_t *geometry = map_geometry_find(path);
    if (geometry != NULL) {
        return geometry;
    }
    if (reads_tick != pticks) {
        reads_tick = pticks;
        reads = 0;
    }
    if (reads == MAP_AREA_TICK_READS) {
        return NULL;
    }
    reads++;
    uint64_t started_us = datetime_monotonic_us();
    geometry = map_geometry_get(path);
    server_metrics_map_geometry_built(datetime_monotonic_us() - started_us);
    return geometry;
}

/** Tiles between two ranges on one axis, 0 if they touch or overlap. */
static int gap(int start, int size, int other_start, int other_size) {
    return MAX(0, MAX(other_start - (start + size), start - (other_start + other_size)));
}

/** Put a linked map in its place; the size counts only on the sides before. */
static bool place_link(const map_area_place_t *from,
                       int link,
                       int width,
                       int height,
                       int distance,
                       const map_geometry_t *origin,
                       map_area_place_t *place) {
    int x = from->x + (link_x[link] < 0 ? -width : link_x[link] > 0 ? from->geometry->width : 0);
    int y = from->y + (link_y[link] < 0 ? -height : link_y[link] > 0 ? from->geometry->height : 0);
    int level = from->level + (link == TILED_UP) - (link == TILED_DOWN);
    place->x = (int16_t)x;
    place->y = (int16_t)y;
    place->level = (int8_t)level;
    return abs(level) <= MAP_AREA_LEVELS && gap(0, origin->width, x, width) < distance &&
           gap(0, origin->height, y, height) < distance;
}

bool map_area_collect(const char *path, int distance, map_area_place_t *places, size_t *count) {
    *count = 0;
    const map_geometry_t *origin = read_geometry(path);
    if (origin == NULL) {
        return false;
    }
    if (!origin->offered) {
        return true;
    }
    places[(*count)++] = (map_area_place_t){.geometry = origin};
    for (size_t i = 0; i < *count; i++) {
        for (int link = 0; link < TILED_NUM; link++) {
            const char *linked = places[i].geometry->links[link];
            map_area_place_t place;
            /* Too far even with the largest size a map can have: not read. */
            if (linked == NULL ||
                !place_link(&places[i], link, UINT8_MAX, UINT8_MAX, distance, origin, &place)) {
                continue;
            }
            const map_geometry_t *geometry = read_geometry(linked);
            if (geometry == NULL) {
                return false;
            }
            if (!geometry->offered || !place_link(&places[i],
                                                  link,
                                                  geometry->width,
                                                  geometry->height,
                                                  distance,
                                                  origin,
                                                  &place)) {
                continue;
            }
            bool placed = false;
            for (size_t j = 0; j < *count && !placed; j++) {
                placed = places[j].geometry == geometry;
            }
            if (placed) {
                continue;
            }
            if (*count == MAP_AREA_MAPS_MAX) {
                return true;
            }
            place.geometry = geometry;
            places[(*count)++] = place;
        }
    }
    return true;
}

/** Whether a running map stands for a map file of the content. Checked before
 * its path reaches the store, which keeps every path it was asked for. */
static bool map_is_authored(const mapstruct *map) {
    if (MAP_UNIQUE(map) || strncmp(map->path, "/random/", 8) == 0 ||
        strncmp(map->path, "/python-maps/", 13) == 0) {
        return false;
    }
    /* The server makes maps up beyond the last map file. */
    return map_geometry_find(map->path) != NULL || path_exists(create_pathname(map->path));
}

void map_area_prepare(socket_struct *cs, const mapstruct *map, bool map_changed) {
    map_area_t *area = cs->map_area;
    if (area == NULL) {
        return;
    }
    map_area_discard(cs);
    area->stale |= map_changed;
    if (!area->stale || !settings.map_area) {
        return;
    }
    static map_area_place_t places[MAP_AREA_MAPS_MAX];
    size_t count = 0;
    if (map_is_authored(map) && !map_area_collect(map->path, area->distance, places, &count)) {
        return;
    }
    area->next = xmalloc(sizeof(*area->next) + count * sizeof(*places));
    area->next->map = map;
    area->next->count = (uint16_t)count;
    memcpy(area->next->places, places, count * sizeof(*places));
}

void map_area_send(socket_struct *cs, const mapstruct *map, bool map_changed) {
    map_area_t *area = cs->map_area;
    if (area == NULL) {
        return;
    }
    if (area->next == NULL || area->next->map != map) {
        area->stale |= map_changed;
        return;
    }
    map_area_list_t *list = area->next;
    packet_struct *packet = packet_new(CLIENT_CMD_MAP_AREA, 3 + (size_t)list->count * 51, 0);
    packet_debug_data(packet, 0, "Distance");
    packet_writer_write_uint8(packet, area->distance);
    packet_debug_data(packet, 0, "Number of maps");
    packet_writer_write_uint16(packet, list->count);
    area->maps = xrealloc(area->maps, MAX(1, list->count) * sizeof(*area->maps));
    area->count = list->count;
    for (size_t i = 0; i < list->count; i++) {
        const map_area_place_t *place = &list->places[i];
        const map_geometry_t *geometry = place->geometry;
        area->maps[i] = geometry;
        packet_debug_data(packet, 1, "Piece ID");
        packet_writer_write_uint32(packet, geometry->id);
        packet_debug_data(packet, 1, "Position");
        packet_writer_write_int16(packet, place->x);
        packet_writer_write_int16(packet, place->y);
        packet_writer_write_int8(packet, place->level);
        packet_debug_data(packet, 1, "Sky, seams and celestial slot");
        packet_writer_write_uint8(packet, geometry->sky);
        packet_writer_write_uint32(packet, geometry->seams);
        packet_writer_write_uint8(packet, celestial_slot_find(cs, geometry->profile));
        packet_debug_data(packet, 1, "Size and digest");
        packet_writer_write_uint32(packet, geometry->size);
        packet_writer_write_bytes(packet, geometry->digest, sizeof(geometry->digest));
    }
    free(list);
    area->next = NULL;
    area->stale = false;
    server_metrics_map_area_sent(packet->len);
    socket_send_packet(cs, packet);
}

void map_area_discard(socket_struct *cs) {
    if (cs->map_area != NULL) {
        free(cs->map_area->next);
        cs->map_area->next = NULL;
    }
}

/** Answer one id; NULL refuses it. */
static void send_piece(socket_struct *cs, uint32_t id, const map_geometry_t *geometry) {
    size_t size = geometry != NULL ? geometry->data_size : 0;
    packet_struct *packet = packet_new(CLIENT_CMD_MAP_PIECE, MAP_GEOMETRY_PACKET_HEADER + size, 0);
    packet_debug_data(packet, 0, "Piece ID");
    packet_writer_write_uint32(packet, id);
    packet_debug_data(packet, 0, "Status");
    packet_writer_write_uint8(packet,
                              geometry != NULL ? MAP_PIECE_STATUS_PIECE
                                               : MAP_PIECE_STATUS_NOT_OFFERED);
    if (geometry != NULL) {
        packet_debug_data(packet, 0, "Compressed piece");
        packet_writer_write_bytes(packet, geometry->data, size);
    }
    server_metrics_map_piece(size, geometry == NULL);
    socket_send_packet(cs, packet);
}

static void set_distance(socket_struct *cs, uint8_t distance) {
    map_area_t *area = cs->map_area;
    if (distance == 0) {
        for (size_t i = 0; area != NULL && i < area->waiting_count; i++) {
            send_piece(cs, area->waiting[(area->waiting_first + i) % MAP_AREA_WAITING_MAX], NULL);
        }
        map_area_off(cs);
        return;
    }
    if (area == NULL) {
        area = cs->map_area = xcalloc(1, sizeof(*area));
    }
    area->distance = MIN(distance, MAP_AREA_DISTANCE_MAX);
    area->stale = true;
}

void map_area_service(socket_struct *cs) {
    if (!settings.map_area) {
        /* The operator withdrew it while the server runs. */
        set_distance(cs, 0);
    }
    map_area_t *area = cs->map_area;
    /* Play goes first: while the connection is behind, pieces wait. */
    if (area == NULL || cs->packet_queue_bytes >= MAP_AREA_TICK_BYTES) {
        return;
    }
    size_t sent = 0;
    for (int answers = 0; answers < MAP_AREA_TICK_ANSWERS && area->waiting_count != 0; answers++) {
        uint32_t id = area->waiting[area->waiting_first];
        const map_geometry_t *geometry = NULL;
        for (size_t i = 0; i < area->count && geometry == NULL; i++) {
            if (area->maps[i]->id == id) {
                geometry = area->maps[i];
            }
        }
        size_t size = MAP_GEOMETRY_PACKET_HEADER + (geometry != NULL ? geometry->data_size : 0);
        /* A piece larger than the limit has a tick of its own. */
        if (sent != 0 && sent + size > MAP_AREA_TICK_BYTES) {
            break;
        }
        area->waiting_first = (area->waiting_first + 1) % MAP_AREA_WAITING_MAX;
        area->waiting_count--;
        sent += size;
        send_piece(cs, id, geometry);
    }
}

void map_area_off(socket_struct *cs) {
    if (cs->map_area != NULL) {
        free(cs->map_area->maps);
        free(cs->map_area->next);
        free(cs->map_area);
        cs->map_area = NULL;
    }
}

/** Let an id wait, or refuse it at once if none can. */
static void request_piece(socket_struct *cs, uint32_t id) {
    map_area_t *area = cs->map_area;
    if (area == NULL || area->waiting_count == MAP_AREA_WAITING_MAX) {
        send_piece(cs, id, NULL);
        return;
    }
    area->waiting[(area->waiting_first + area->waiting_count++) % MAP_AREA_WAITING_MAX] = id;
}

static bool request_waits(const map_area_t *area, uint32_t id) {
    for (size_t i = 0; area != NULL && i < area->waiting_count; i++) {
        if (area->waiting[(area->waiting_first + i) % MAP_AREA_WAITING_MAX] == id) {
            return true;
        }
    }
    return false;
}

void socket_command_map_area(socket_struct *ns, player *pl, uint8_t *data, size_t len, size_t pos) {
    (void)pl;
    packet_reader_t reader;
    packet_reader_init_at(&reader, data, len, pos);
    uint8_t action = packet_reader_read_uint8(&reader);
    uint8_t value = packet_reader_read_uint8(&reader);
    if (action > MAP_AREA_ACTION_GET ||
        (action == MAP_AREA_ACTION_GET && (value == 0 || value > MAP_AREA_REQUEST_MAX))) {
        packet_reader_set_error(&reader, PACKET_ERROR_INVALID_ENCODING);
        return;
    }
    uint32_t ids[MAP_AREA_REQUEST_MAX];
    size_t count = action == MAP_AREA_ACTION_GET ? value : 0;
    for (size_t i = 0; i < count; i++) {
        ids[i] = packet_reader_read_uint32(&reader);
    }
    if (!packet_reader_finish(&reader)) {
        return;
    }
    if (action == MAP_AREA_ACTION_SET) {
        set_distance(ns, settings.map_area ? value : 0);
        return;
    }
    for (size_t i = 0; i < count; i++) {
        if (!request_waits(ns->map_area, ids[i])) {
            request_piece(ns, ids[i]);
        }
    }
}
