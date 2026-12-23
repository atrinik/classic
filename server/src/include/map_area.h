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
 * The maps around a player whose geometry the client may ask for, and the
 * requests it has waiting (MAP_GEOMETRY.md).
 */

#ifndef MAP_AREA_H
#define MAP_AREA_H

#include <map_geometry.h>

/** Farthest a map may be from the edge of the player's map, in tiles. */
#define MAP_AREA_DISTANCE_MAX 64
/** Levels above and below the player's map; the range MAP2 has. */
#define MAP_AREA_LEVELS 6
/** Most maps in an area. The largest in the world has 145. */
#define MAP_AREA_MAPS_MAX 256
/** Most ids in one request, and most that wait for one player. */
#define MAP_AREA_REQUEST_MAX 32
#define MAP_AREA_WAITING_MAX 256
/** Bytes of pieces, and answers of any size, one player gets in a tick. */
#define MAP_AREA_TICK_BYTES 16384U
#define MAP_AREA_TICK_ANSWERS 32
/** Map files read in a tick for all players together. */
#define MAP_AREA_TICK_READS 8

/** Actions of a client's MAP_AREA command. */
enum {
    MAP_AREA_ACTION_SET = 0,
    MAP_AREA_ACTION_GET = 1,
};

/** Status of a MAP_PIECE packet. */
enum {
    MAP_PIECE_STATUS_PIECE = 0,
    MAP_PIECE_STATUS_NOT_OFFERED = 1,
};

/** One map of an area and where it lies from the player's map. */
typedef struct map_area_place {
    const map_geometry_t *geometry;
    /** Its tile (0, 0) in tiles of the player's map. */
    int16_t x, y;
    int8_t level;
} map_area_place_t;

/** A complete area. */
typedef struct map_area_list {
    /** The player's map; only compared, never followed. */
    const mapstruct *map;
    uint16_t count;
    map_area_place_t places[];
} map_area_list_t;

/** What a connection that turned the feature on holds. */
typedef struct map_area {
    /** Distance in use, 1..MAP_AREA_DISTANCE_MAX. */
    uint8_t distance;
    /** The client's list is out of date: a new one goes out with a MAP packet. */
    bool stale;
    /** Maps of the last list sent; only their pieces are given out. */
    uint16_t count;
    const map_geometry_t **maps;
    /** The next list, between its making and the MAP packet it follows. */
    map_area_list_t *next;
    /** Ring of the ids that wait, in the order asked. */
    uint16_t waiting_first, waiting_count;
    uint32_t waiting[MAP_AREA_WAITING_MAX];
} map_area_t;

/**
 * Collect the area around a map.
 * @param path Logical ID of the player's map.
 * @param distance Tiles, 1..MAP_AREA_DISTANCE_MAX.
 * @param[out] places Room for MAP_AREA_MAPS_MAX.
 * @param[out] count Places filled in.
 * @return False if maps are still to be read and this tick has read enough.
 */
bool map_area_collect(const char *path, int distance, map_area_place_t *places, size_t *count);
/** Make the area ready before a MAP packet for a map is built. No effect while
 * the feature is off. */
void map_area_prepare(socket_struct *cs, const mapstruct *map, bool map_changed);
/** Send a prepared area right after the MAP packet for its map. Without one, a
 * packet that changed the map leaves the client's list out of date. */
void map_area_send(socket_struct *cs, const mapstruct *map, bool map_changed);
/** Forget a prepared area whose MAP packet was not sent. */
void map_area_discard(socket_struct *cs);
/** Answer waiting requests within the tick's limit. */
void map_area_service(socket_struct *cs);
/** Turn the feature off and forget everything, without telling the client. */
void map_area_off(socket_struct *cs);

void socket_command_map_area(socket_struct *ns, player *pl, uint8_t *data, size_t len, size_t pos);

#endif
