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
 * Map geometry: the floors, walls and fixed things of a map as its author drew
 * them, encoded once per map file for clients that keep it (MAP_GEOMETRY.md).
 */

#ifndef MAP_GEOMETRY_H
#define MAP_GEOMETRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <decls.h>
#include <map.h>

/** Version of the piece's encoding, its first byte. */
#define MAP_GEOMETRY_FORMAT 1
/** Largest piece before compression. */
#define MAP_GEOMETRY_SIZE_MAX 262144U
/** Bytes a MAP_PIECE packet has before the compressed piece: id and status. */
#define MAP_GEOMETRY_PACKET_HEADER 5U
/** Bits of the closure value a cell record carries. */
#define MAP_GEOMETRY_STRUCTURE_MASK UINT32_C(0x3ffff)

/** Flags of an object record: which optional fields follow. */
enum {
    MAP_GEOMETRY_ANIMATION = 0x01,
    MAP_GEOMETRY_HEIGHT = 0x02,
    MAP_GEOMETRY_ALIGN = 0x04,
    MAP_GEOMETRY_PART = 0x08,
    MAP_GEOMETRY_ALPHA = 0x10,
    MAP_GEOMETRY_ROTATE = 0x20,
    MAP_GEOMETRY_ZOOM = 0x40,
    MAP_GEOMETRY_EMITTER = 0x80,
};

/** Kind bits of an object record. */
enum {
    MAP_GEOMETRY_KIND_DOOR = 0x01,
    MAP_GEOMETRY_KIND_ROOF = 0x02,
    MAP_GEOMETRY_KIND_DOUBLE = 0x04,
    MAP_GEOMETRY_KIND_DIRECTION = 0x08,
    MAP_GEOMETRY_KIND_EXIT = 0x10,
    MAP_GEOMETRY_KIND_MASK = 0x1f,
};

/** What lies across a link, two bits for each of the ten. */
enum {
    MAP_GEOMETRY_SEAM_NONE = 0,
    MAP_GEOMETRY_SEAM_CLOSED = 1,
    MAP_GEOMETRY_SEAM_LIGHT = 2,
};

/** One map file's geometry. It never changes while the server runs. */
typedef struct map_geometry {
    /** Logical map ID. */
    char *path;
    /** False if no piece exists: the file is missing or refused, is not
     * celestial schema 1, or its piece is too large. Nothing below is set. */
    bool offered;
    uint8_t width, height;
    /** CELESTIAL_SKY_xxx of the map's header. */
    uint8_t sky;
    /** Logical IDs of the linked maps by TILED_xxx, NULL without a link. The
     * file of an authored link may be missing. */
    char *links[TILED_NUM];
    /** MAP_GEOMETRY_SEAM_xxx of link i at bits 2i and 2i + 1. */
    uint32_t seams;
    /** Bytes of the piece before compression, and their SHA-256. */
    uint32_t size;
    uint8_t digest[32];
    /** Light and sky of the map's region. */
    const region_celestial_profile_t *profile;
    /** Names the piece to clients. Random, so that it says nothing about which
     * maps were needed before. */
    uint32_t id;
    /** The zlib stream of the piece. */
    uint8_t *data;
    size_t data_size;
    UT_hash_handle hh;
    UT_hash_handle hh_id;
} map_geometry_t;

/** How the choice of a place's object treats one candidate. */
typedef enum map_geometry_choice {
    /** Not looked at: the next object below decides. */
    MAP_GEOMETRY_PASS_OVER,
    /** Decides, and is not geometry: the place stays empty. */
    MAP_GEOMETRY_LEAVE_OUT,
    /** Decides, and is part of the piece. */
    MAP_GEOMETRY_INCLUDE,
} map_geometry_choice_t;

/** Whether an object on a drawn layer is geometry; the only place that says so. */
map_geometry_choice_t map_geometry_choose(const object *op);
/** The object of the piece at a layer and sub-layer of a space, or NULL. */
object *map_geometry_object(MapSpace *msp, int layer, int sub_layer);
/** Whether an object is an unseen fixed room light, listed apart. */
bool map_geometry_room_light(const object *op);

/** The entry of a map, or NULL while none was made. */
const map_geometry_t *map_geometry_find(const char *path);
/**
 * The entry of a map, made on first use by reading its file, which takes a
 * fraction of a millisecond. Never NULL; see offered. Nothing about the
 * running game changes. Server-thread only.
 */
const map_geometry_t *map_geometry_get(const char *path);
/** Forget every entry. */
void map_geometry_deinit(void);

/** A decoded object record; fields that were absent are zero. */
typedef struct map_geometry_object_record {
    uint8_t flags, kind;
    uint16_t face, animation;
    uint8_t anim_speed, anim_facing, anim_flags;
    int16_t z, align;
    uint8_t part, alpha;
    int16_t rotate;
    uint16_t zoom_x, zoom_y;
    int8_t radius;
    uint8_t emitter_flags, color[3];
    uint8_t direction;
} map_geometry_object_record_t;

typedef struct map_geometry_light_record {
    uint8_t x, y;
    int8_t radius;
    uint8_t flags, color[3];
} map_geometry_light_record_t;

typedef struct map_geometry_cell_record {
    uint8_t count;
    uint32_t structure;
    /** Flag bits 0 to 15 as the first two bytes, then the horizontal faces,
     * then the vertical one, as MAP2 sends them. */
    uint16_t occluder_flags;
    uint16_t occluder_horizontal;
    uint8_t occluder_vertical;
    int16_t base_light, support_height;
    uint8_t layers[NUM_LAYERS * NUM_SUB_LAYERS];
    uint16_t objects[NUM_LAYERS * NUM_SUB_LAYERS];
} map_geometry_cell_record_t;

typedef struct map_geometry_piece {
    uint8_t width, height;
    uint16_t object_count, light_count, cell_count;
    map_geometry_object_record_t *objects;
    map_geometry_light_record_t *lights;
    map_geometry_cell_record_t *cells;
    /** width x height indexes into cells. */
    uint16_t *tiles;
} map_geometry_piece_t;

/** Decode a piece as a strict client does, rejecting anything out of range and
 * trailing bytes. For the offline check and the tests. */
bool map_geometry_piece_decode(const uint8_t *data, size_t size, map_geometry_piece_t *piece);
/** Free a decoded piece; also after a failed decode. */
void map_geometry_piece_free(map_geometry_piece_t *piece);
/** Unpack an entry's piece, checking size and digest; NULL on failure. */
uint8_t *map_geometry_unpack(const map_geometry_t *geometry);
/** Compare a piece with its freshly loaded map, logging the first difference. */
bool map_geometry_compare(const map_geometry_piece_t *piece, mapstruct *map);
/** Offline mode: check the piece of every map file and print sizes and times. */
int map_geometry_check_run(void);

#endif
