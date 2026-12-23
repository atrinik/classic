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
 * Socket API.
 */

#ifndef TOOLKIT_SOCKET_H
#define TOOLKIT_SOCKET_H

#include "toolkit.h"
#include "socket_dec.h"
#include "rendezvous.h"
#include <atrinik/protocol/game_commands.h>
#include <atrinik/protocol/talk.h>

struct metaserver_publisher_identity;

/**
 * Possible socket roles.
 */
typedef enum socket_role {
    SOCKET_ROLE_SERVER, ///< Client socket.
    SOCKET_ROLE_CLIENT, ///< Server socket.
} socket_role_t;

#define MAP_UPDATE_CMD_SAME 0
#define MAP_UPDATE_CMD_NEW 1
#define MAP_UPDATE_CMD_CONNECTED 2
/**
 * Continuation of the immediately preceding complete map update.
 *
 * Every full MAP2 header carries a uint16 continuation count after the player
 * sub-layer. A partial header carries its one-based uint16 sequence number in
 * the same position. Partials must match the preceding update's position,
 * sub-layer, declared depth mask, and next sequence number.
 */
#define MAP_UPDATE_CMD_PARTIAL 3

/** Retired in protocol 1085: reserved, never set. A continuation marker with
 * this bit (once a timed-light descriptor) is malformed and rejected by every
 * 1085 decoder; the name is kept so validators can reject it. */
#define MAP2_CONTINUATION_TIMED_LIGHT UINT16_C(0x8000)

/** First valid tiled-map identifier in a connected MAP update. */
#define MAP_UPDATE_TILE_MIN 1
/** Connected-map identifier for a TILED_UP transition. */
#define MAP_UPDATE_TILE_UP 9
/** Connected-map identifier for a TILED_DOWN transition. */
#define MAP_UPDATE_TILE_DOWN 10
/** Last valid tiled-map identifier in a connected MAP update. */
#define MAP_UPDATE_TILE_MAX MAP_UPDATE_TILE_DOWN

/**
 * Maximum linked-map depth carried by one map update.
 *
 * CLIENT_CMD_MAP sends the usual map metadata and player position followed by
 * a uint8 level count. Each level block contains an int8 depth relative to the
 * player's physical map, a uint32 payload size, and an independently cached
 * stream of MAP2 tile records. Depth zero is the player's map, negative depths
 * are TILED_DOWN links, and positive depths are TILED_UP links. Connected
 * updates additionally carry an int8 depth offset so both endpoints can shift
 * their caches when the player changes levels without forcing a full refresh.
 * A bounded partial continuation carries the same position prefix and a subset
 * of complete level blocks without replacing the declared level set.
 */
#define MAP2_MAX_DEPTH 6
/** Number of independently cached linked-map levels. */
#define MAP2_LEVELS (MAP2_MAX_DEPTH * 2 + 1)
#define MAP2_DEPTH_INDEX(_depth) ((_depth) + MAP2_MAX_DEPTH)
/** Number of object layers represented in each MAP sub-layer. */
#define MAP2_PROTOCOL_OBJECT_LAYERS 7
/** Number of vertical object sub-layers represented in each MAP cell. */
#define MAP2_PROTOCOL_SUB_LAYERS 7
/** Total number of addressable real layers in one MAP cell. */
#define MAP2_PROTOCOL_REAL_LAYERS (MAP2_PROTOCOL_OBJECT_LAYERS * MAP2_PROTOCOL_SUB_LAYERS)
/** Maximum continuation packets declared by one complete MAP update. */
#define MAP2_PROTOCOL_CONTINUATIONS_MAX 4096
/** Maximum byte length of a visible object's MAP display name. */
#define MAP2_PROTOCOL_NAME_MAX 63
/** Maximum byte length of a MAP color or glow notation. */
#define MAP2_PROTOCOL_COLOR_MAX 6
/** Maximum byte length of a MAP name, music identifier, or path. */
#define MAP2_PROTOCOL_METADATA_LONG_MAX 4095
/** Maximum byte length of MAP weather or region metadata. */
#define MAP2_PROTOCOL_METADATA_SHORT_MAX 255

/** Flags of the retired timed-light descriptor (MAP2_CONTINUATION_TIMED_LIGHT):
 * never on the protocol-1085 wire, kept only for the client's unreachable
 * keyframe internals. */
/** Continuous hourly rollover. */
#define MAP2_LIGHT_KEYFRAME_CONTINUOUS 1
/** Immediate local/profile snap or rebase. */
#define MAP2_LIGHT_KEYFRAME_SNAP 2

/**
 * @defgroup CMD_TARGET_xxx Target command types
 * Target command types; informs the client about whether the target is a
 * friend, enemy, etc.
 *@{*/
/** Self (the player). */
#define CMD_TARGET_SELF 0
/** Enemy. */
#define CMD_TARGET_ENEMY 1
/** Neutral. */
#define CMD_TARGET_NEUTRAL 2
/** Friend. */
#define CMD_TARGET_FRIEND 3
/*@}*/

/**
 * @defgroup CMD_INTERFACE_xxx Interface command types
 * Interface command types.
 *@{*/
/** Text; the NPC message contents. */
#define CMD_INTERFACE_TEXT 0
/**
 * Link, follows the actual text, but is a special command in order to
 * support link shortcuts.
 */
#define CMD_INTERFACE_LINK 1
/** Icon; the image in the upper left corner square. */
#define CMD_INTERFACE_ICON 2
/** Title; text next to the icon. */
#define CMD_INTERFACE_TITLE 3
/**
 * If found in the command, will open the console with any text followed
 * by this.
 */
#define CMD_INTERFACE_INPUT 4
/**
 * Hidden text to prepend to the final text input string, when sent to
 * the NPC.
 */
#define CMD_INTERFACE_INPUT_PREPEND 5
/** Allow tabs to be entered. */
#define CMD_INTERFACE_ALLOW_TAB 6
/** Disable cleaning up text input. */
#define CMD_INTERFACE_INPUT_CLEANUP_DISABLE 7
/** Allow empty text input to be sent. */
#define CMD_INTERFACE_INPUT_ALLOW_EMPTY 8
/** Scroll to the bottom when the interface is created. */
#define CMD_INTERFACE_SCROLL_BOTTOM 9
/** Text to prefix for autocompletion of text. */
#define CMD_INTERFACE_AUTOCOMPLETE 10
/** Restore previous interface data. */
#define CMD_INTERFACE_RESTORE 11
/** Text to append to the existing text. */
#define CMD_INTERFACE_APPEND_TEXT 12
/** Animation; animated image in the upper left corner square. */
#define CMD_INTERFACE_ANIM 13
/** Virtual object. */
#define CMD_INTERFACE_OBJECT 14
/*@}*/

/**
 * @defgroup CMD_NOTIFICATION_xxx Notification command types
 * Notification command types.
 *@{*/
/** The notification contents. */
#define CMD_NOTIFICATION_TEXT 0
/** What macro or command to execute. */
#define CMD_NOTIFICATION_ACTION 1
/** Macro temporarily assigned to this notification. */
#define CMD_NOTIFICATION_SHORTCUT 2
/**
 * How many milliseconds must pass before the notification is
 * dismissed.
 */
#define CMD_NOTIFICATION_DELAY 3
/*@}*/

/**
 * @defgroup CMD_SETUP_xxx Setup command types
 * Setup command types
 *@{*/
/** Enable/disable sound. */
#define CMD_SETUP_SOUND 0
/**  Set the map size. */
#define CMD_SETUP_MAPSIZE 1
/** URL of the data files to use. */
#define CMD_SETUP_DATA_URL 2
/** Password used to join a private game server. */
/* Setup subtype 3 is retired; never reuse it. */
/** Whether in-band asset downloads are available on this connection. */
#define CMD_SETUP_ASSET_TRANSPORT 4
/** Direct connection mode selected by the client. */
#define CMD_SETUP_CONNECTION_MODE 5
/** First socket protocol version supporting in-band asset downloads. */
#define ASSET_TRANSPORT_SOCKET_VERSION 1067
/** Generic path-based asset stream support; also the legacy true value. */
#define ASSET_TRANSPORT_CAP_GENERIC 0x01U
/** Negotiated ordered face-batch stream support. */
#define ASSET_TRANSPORT_CAP_FACE_BATCH 0x02U
/** All currently defined asset-transport capability bits. */
#define ASSET_TRANSPORT_CAP_ALL (ASSET_TRANSPORT_CAP_GENERIC | ASSET_TRANSPORT_CAP_FACE_BATCH)
/** The server offers map geometry, format 1 (server/doc/MAP_GEOMETRY.md). Not an
 * asset stream and not part of ASSET_TRANSPORT_CAP_ALL: only a client that uses
 * it looks at this bit of the answer. */
#define ASSET_TRANSPORT_CAP_MAP_GEOMETRY 0x04U
/** First game protocol version supporting face-batch capability negotiation. */
#define ASSET_TRANSPORT_FACE_BATCH_VERSION 1074

/** Buffer size for a 128-bit hexadecimal connection ID and terminator. */
#define SOCKET_CONNECTION_ID_SIZE 33

/** Maximum time a silent QUIC peer may remain undetected. */
#define SOCKET_QUIC_IDLE_TIMEOUT_MS 5000
/** Client heartbeat interval kept comfortably below the QUIC idle timeout. */
#define SOCKET_QUIC_KEEPALIVE_INTERVAL_MS 2000

/** Transport route used by an established client connection. */
typedef enum socket_connection_mode {
    SOCKET_CONNECTION_MODE_QUIC,
    SOCKET_CONNECTION_MODE_QUIC_LAN,
    SOCKET_CONNECTION_MODE_QUIC_IPV6,
    SOCKET_CONNECTION_MODE_QUIC_MAPPED,
    SOCKET_CONNECTION_MODE_QUIC_SRFLX,
    SOCKET_CONNECTION_MODE_QUIC_DIRECTORY,
    SOCKET_CONNECTION_MODE_NUM,
    /** Non-game toolkit control connection; never transmitted on the wire. */
    SOCKET_CONNECTION_MODE_INTERNAL = UINT8_MAX
} socket_connection_mode_t;

/** Preferred ordering for direct QUIC candidate checks. */
typedef enum socket_connection_preference {
    SOCKET_CONNECTION_PREFERENCE_AUTO,
    SOCKET_CONNECTION_PREFERENCE_LAN,
    SOCKET_CONNECTION_PREFERENCE_IPV6,
    SOCKET_CONNECTION_PREFERENCE_MAPPED,
    SOCKET_CONNECTION_PREFERENCE_SRFLX,
    SOCKET_CONNECTION_PREFERENCE_DIRECTORY,
    SOCKET_CONNECTION_PREFERENCE_NUM
} socket_connection_preference_t;

/** QUIC application-stream contract version carried by every stream preface. */
#define SOCKET_STREAM_PROTOCOL_VERSION 1
/** Fixed typed-stream preface size. */
#define SOCKET_STREAM_PREFACE_SIZE 8U
/** Reset codes used by the typed-stream protocol. */
#define SOCKET_STREAM_ERROR_PREFACE 1U
#define SOCKET_STREAM_ERROR_CANCELLED 2U
#define SOCKET_STREAM_ERROR_CLIENT_PROTOCOL 3U
#define SOCKET_STREAM_ERROR_LIMIT 4U
#define SOCKET_STREAM_ERROR_SERVER_PROTOCOL 5U
/** Maximum simultaneous in-band asset streams opened by one client. */
#define ASSET_STREAM_ACTIVE_MAX 3U
/** Maximum queued in-band asset requests retained by one client connection. */
#define ASSET_REQUEST_PENDING_MAX 64U
/** Per-stream bytes serviced before yielding to another asset stream. */
#define ASSET_STREAM_QUANTUM (16U * 1024U)

/** Explicit role of a QUIC application stream. */
typedef enum socket_stream_kind {
    SOCKET_STREAM_UNKNOWN = 0,
    SOCKET_STREAM_GAME = 1,
    SOCKET_STREAM_ASSET = 2,
    SOCKET_STREAM_FACE_BATCH = 3,
} socket_stream_kind_t;

/** Result of one nonblocking explicit-stream operation. */
typedef enum socket_stream_result {
    SOCKET_STREAM_RESULT_OK,
    SOCKET_STREAM_RESULT_WOULD_BLOCK,
    SOCKET_STREAM_RESULT_FINISHED,
    SOCKET_STREAM_RESULT_ERROR,
} socket_stream_result_t;

typedef struct socket_stream socket_stream_t;

/** Asset body was returned successfully. */
#define ASSET_STATUS_OK 0
/** The requested asset does not exist or cannot be served. */
#define ASSET_STATUS_NOT_FOUND 1
/** The client's cached size and SHA-256 digest match the server asset. */
#define ASSET_STATUS_NOT_MODIFIED 2
/** Authenticated size and digest metadata without an asset body. */
#define ASSET_STATUS_METADATA 3
/** Metadata was requested for an asset that does not exist. */
#define ASSET_STATUS_METADATA_NOT_FOUND 4
/** Request only authenticated size and digest metadata. */
#define ASSET_REQUEST_METADATA 0x01
/** Maximum complete asset size accepted by the client. */
#define ASSET_MAX_SIZE (128U * 1024U * 1024U)
/** Maximum encoded size of an on-demand face graphic. */
#define ASSET_FACE_MAX_SIZE 50000U
/** Maximum number of ordered faces carried by one batch stream. */
#define ASSET_FACE_BATCH_MAX 8U
/** Maximum aggregate response-body bytes carried by one batch stream. */
#define ASSET_FACE_BATCH_MAX_SIZE (ASSET_FACE_BATCH_MAX * ASSET_FACE_MAX_SIZE)
/** Prefix used by immutable on-demand face asset paths. */
#define ASSET_FACE_PATH_PREFIX "faces/"
/** SHA-256 digest size used by the asset cache protocol. */
#define ASSET_DIGEST_SIZE 32
/** Fixed response header: status, total size, and SHA-256 digest. */
#define SOCKET_ASSET_RESPONSE_HEADER_SIZE (1U + 4U + ASSET_DIGEST_SIZE)
/** Maximum encoded request: bounded path, cached size/digest, and flags. */
#define SOCKET_ASSET_REQUEST_MAX_SIZE (MAX_BUF + 4U + ASSET_DIGEST_SIZE + 1U)
/** Maximum encoded face-batch request: count followed by ordered face IDs. */
#define SOCKET_FACE_BATCH_REQUEST_MAX_SIZE (1U + 2U * ASSET_FACE_BATCH_MAX)
/** Fixed face-batch response header before its immediately following body. */
#define SOCKET_FACE_BATCH_RESPONSE_HEADER_SIZE (2U + 1U + 4U + ASSET_DIGEST_SIZE)

/** Decoded client-to-server asset request. */
typedef struct socket_asset_request {
    char path[MAX_BUF];
    uint32_t cached_size;
    uint8_t cached_digest[ASSET_DIGEST_SIZE];
    uint8_t flags;
} socket_asset_request_t;

/** Decoded server-to-client asset response. */
typedef struct socket_asset_response {
    uint8_t status;
    uint32_t total_size;
    uint8_t digest[ASSET_DIGEST_SIZE];
} socket_asset_response_t;

/**
 * Decoded exact client-to-server face-batch request.
 *
 * Face IDs retain their wire order and are guaranteed to be unique and
 * nonzero. The structure owns all decoded values and has no external lifetime
 * or thread-safety requirements.
 */
typedef struct socket_face_batch_request {
    uint8_t count;
    uint16_t faces[ASSET_FACE_BATCH_MAX];
} socket_face_batch_request_t;

/**
 * Decoded exact server-to-client face-batch response header.
 *
 * The body is not owned or referenced by this structure. When `status` is
 * `ASSET_STATUS_OK`, exactly `body_size` bytes immediately follow the header.
 */
typedef struct socket_face_batch_response {
    uint16_t face;
    uint8_t status;
    uint32_t body_size;
    uint8_t digest[ASSET_DIGEST_SIZE];
} socket_face_batch_response_t;
/*@}*/

/**
 * @defgroup CMD_QUERY_xxx Query command types
 * Query command types.
 *@{*/
/** Get character name. */
#define CMD_QUERY_GET_NAME 1
/** Get character password. */
#define CMD_QUERY_GET_PASSWORD 2
/** Confirm password for character creation. */
#define CMD_QUERY_CONFIRM_PASSWORD 3
/*@}*/

/**
 * @defgroup MAP2_FLAG_xxx Map2 layer flags
 * Flags used to mark what kind of data there is on layers
 * in map2 protocol.
 *@{*/
/** Multi-arch object. */
#define MAP2_FLAG_MULTI 1
/** Player name. */
#define MAP2_FLAG_NAME 2
/** Animation instead of a face. */
#define MAP2_FLAG_ANIMATION 4
/** Tile's Z position. */
#define MAP2_FLAG_HEIGHT 8
/** The object should be highlighted in red. */
#define MAP2_FLAG_INFRAVISION 16
/** X align. */
#define MAP2_FLAG_ALIGN 32
/** Draw the object twice. */
#define MAP2_FLAG_DOUBLE 64
/** More flags from @ref MAP2_FLAG2_xxx. */
#define MAP2_FLAG_MORE 128
/*@}*/

/**
 * @defgroup MAP2_FLAG2_xxx Extended map2 layer flags
 * Extended flags used to mark what kind of data there is on layers
 * in map2 protocol.
 *@{*/
/** Custom alpha value. */
#define MAP2_FLAG2_ALPHA 1
/** Custom rotate value in degrees. */
#define MAP2_FLAG2_ROTATE 2
/** Zoom. */
#define MAP2_FLAG2_ZOOM 4
/** Possible target. */
#define MAP2_FLAG2_TARGET 8
/** Target's HP bar. */
#define MAP2_FLAG2_PROBE 16
/** Priority rendering. */
#define MAP2_FLAG2_PRIORITY 32
/** Second alpha pass rendering. */
#define MAP2_FLAG2_SECONDPASS 64
/** The object glows. */
#define MAP2_FLAG2_GLOW 128
/** The wall-layer object is a roof/camera surface. */
#define MAP2_FLAG2_ROOF 256
/** The object is a door and may need a local camera reveal. */
#define MAP2_FLAG2_DOOR 512
/** The object is a visible map transition. */
#define MAP2_FLAG2_EXIT 1024
/** The sent object emits light: int8 glow radius, flags, then sRGB R, G, B (1085). */
#define MAP2_FLAG2_EMITTER 2048
/*@}*/

/**
 * @defgroup MAP2_FLAG_EXT_xxx Map2 tile flags
 * Flags used to mark what kind of data there is on different
 * tiles in map2 protocol.
 *@{*/
/** An animation. */
#define MAP2_FLAG_EXT_ANIM 1
/** Complete per-tile set of RGB base radiance follows: a sub-layer bitmap,
 * then three signed Q4.11 words (map_protocol_signed_radiance_encode()) per
 * set sub-layer. Valid in 1085, though a 1085 server never sends it: its base
 * is achromatic. */
#define MAP2_FLAG_EXT_LIGHT_RADIANCE_RGB16 2
/** Retired in protocol 1085: reserved, never set. A level record with this
 * flag (once a timed-light endpoint) is malformed and rejected by every 1085
 * decoder. */
#define MAP2_FLAG_EXT_LIGHT_KEYFRAME 4
/** Coarse, source-anonymous local light levels follow (1085): a count n of
 * 1..MAP2_PROTOCOL_SUB_LAYERS, then n level bytes. Level i applies to sub-layer i, and
 * sub-layers from n on use level n - 1. */
#define MAP2_FLAG_EXT_LOCAL_LIGHT 8
/** Occluder of the cell follows (1085): uint16 geometry and face bits, uint16
 * horizontal face attenuation nibbles (north, east, south, west from the low
 * nibble), then the vertical byte. */
#define MAP2_FLAG_EXT_OCCLUDER 16
/*@}*/

/** Emitter flag: the client may animate this emitter's light (1085). */
#define MAP2_EMITTER_FLICKER 0x01U
/** Emitter flag bits a 1085 peer must leave zero. */
#define MAP2_EMITTER_RESERVED 0xfeU

/** Largest coarse local light magnitude; each level is 1/8 daylight. */
#define MAP2_LOCAL_LIGHT_LEVEL_MAX 15
/** Raw light covered by one coarse local light level. */
#define MAP2_LOCAL_LIGHT_LEVEL_RAW 160
/** Signed five-bit level of the local light byte. */
#define MAP2_LOCAL_LIGHT_LEVEL_MASK 0x1f
/** Bits a 1085 peer must leave zero in the local light byte. */
#define MAP2_LOCAL_LIGHT_RESERVED 0x40
/** The viewer's tli override: add raw MAP2_LOCAL_LIGHT_TLI_RAW, neutrally, in
 * composition. A viewer property, refreshed on remembered tiles too. */
#define MAP2_LOCAL_LIGHT_TLI 0x20
/** Raw light the tli override adds (daylight). */
#define MAP2_LOCAL_LIGHT_TLI_RAW 1280
/** Apply the viewer's vision floor after composing local light. */
#define MAP2_LOCAL_LIGHT_VISION_FLOOR 0x80
/** Raw light of the XRAY vision floor. */
#define MAP2_LOCAL_LIGHT_VISION_FLOOR_RAW 100

/**
 * @defgroup MAP2_OCCLUDER_xxx Map2 occluder bits
 * Geometry of a sent cell that the client uses to occlude emitter light:
 * bits 0-3 geometry, bits 4-7 reserved (zero), bits 8-13 closed faces. The
 * per-face attenuation is not in this word: it follows as a separate uint16
 * of north, east, south and west nibbles, then the vertical byte.
 *@{*/
#define MAP2_OCCLUDER_BLOCKSVIEW 1
#define MAP2_OCCLUDER_FLOOR 2
#define MAP2_OCCLUDER_ROOF 4
#define MAP2_OCCLUDER_DOOR_CLOSED 8
/** Attenuation step of one face nibble a: a crossing transmits 256 - 16 a for
 * a of 0..14, and nothing for a == 15, the opaque sentinel. */
#define MAP2_OCCLUDER_ATTENUATION_STEP 16
/** Bits per horizontal face attenuation nibble. */
#define MAP2_OCCLUDER_FACE_ATTENUATION_BITS 4
/** First of six face bits (north, east, south, west, up, down) local light cannot cross. */
#define MAP2_OCCLUDER_FACE_SHIFT 8
/** Occluder bits a 1085 peer must leave zero. */
#define MAP2_OCCLUDER_RESERVED 0xc0f0U
/** Vertical attenuation v of the downward face, low nibble of the occluder byte. */
#define MAP2_OCCLUDER_VERTICAL_MASK 0x0fU
/** Occluder byte bits a 1085 peer must leave zero. */
#define MAP2_OCCLUDER_VERTICAL_RESERVED 0xf0U
/*@}*/

/**
 * @defgroup ANIM_xxx Animation types
 * Animation types.
 *@{*/
/** Damage animation. */
#define ANIM_DAMAGE 1
/** Kill animation. */
#define ANIM_KILL 2
/*@}*/

/**
 * @defgroup MAP2_MASK_xxx Map2 mask flags
 * Flags used for masks in map2 protocol.
 *@{*/
/** Base-map structural support height follows the mask. */
#define MAP2_MASK_SUPPORT_HEIGHT 0x1
/** Clear cell, with all layers. */
#define MAP2_MASK_CLEAR 0x2
/** Clear cell and discard cached fog-of-war geometry. */
#define MAP2_MASK_HARD_CLEAR 0x10
/** Tile light level for sub-layer zero follows the mask. */
#define MAP2_MASK_LIGHT_LEVEL 0x4
/** Tile light levels for sub-layers one through six follow the mask. */
#define MAP2_MASK_LIGHT_LEVEL_MORE 0x8
/** Tile fog-of-war state follows the mask. */
#define MAP2_MASK_FOW 0x20
/*@}*/

/**
 * @defgroup MAP2_LAYER_xxx Map2 layer types
 *@{*/
/** Clear this layer. */
#define MAP2_LAYER_CLEAR 255
/*@}*/

/**
 * @defgroup CMD_MAPSTATS_xxx Mapstats command types
 * Mapstats command types.
 *@{*/
/** Change map name. */
#define CMD_MAPSTATS_NAME 1
/** Change map music. */
#define CMD_MAPSTATS_MUSIC 2
/** Change map weather. */
#define CMD_MAPSTATS_WEATHER 3
/** Text animation. */
#define CMD_MAPSTATS_TEXT_ANIM 4
/** Synchronize the in-game clock and its real-time rate. */
#define CMD_MAPSTATS_TIME 5
/*@}*/

/**
 * @defgroup CMD_SOUND_xxx Sound command types
 * The sound command types.
 *@{*/
/** A sound effect, like poison, melee/range hit, spell sound, etc. */
#define CMD_SOUND_EFFECT 1
/** Background music. */
#define CMD_SOUND_BACKGROUND 2
/** Path to sound effect with an absolute filename. MIDI is not supported. */
#define CMD_SOUND_ABSOLUTE 3
/*@}*/

/**
 * @defgroup CMD_TARGET_xxx Target command types
 * Target command types.
 *@{*/
/**
 * Target something at the specified X/Y position on the map.
 */
#define CMD_TARGET_MAPXY 1
/**
 * Clear target.
 */
#define CMD_TARGET_CLEAR 2
/*@}*/

/**
 * @defgroup CMD_ACCOUNT_xxx Account command types
 * Account command types.
 *@{*/
/**
 * Login as the specified account.
 */
#define CMD_ACCOUNT_LOGIN 1
/**
 * Create the specified account.
 */
#define CMD_ACCOUNT_REGISTER 2
/**
 * Login with a character.
 */
#define CMD_ACCOUNT_LOGIN_CHAR 3
/**
 * Create a new character.
 */
#define CMD_ACCOUNT_NEW_CHAR 4
/**
 * Change the current account's password.
 */
#define CMD_ACCOUNT_PSWD 5
/*@}*/

/**
 * @defgroup COLOR_xxx Color HTML notations
 * HTML notations of various common collors.
 *@{*/
/** White. */
#define COLOR_WHITE "ffffff"
/** Orange. */
#define COLOR_ORANGE "ff9900"
/** Navy (most used for NPC messages). */
#define COLOR_NAVY "00ffff"
/** Red. */
#define COLOR_RED "ff3030"
/** Green. */
#define COLOR_GREEN "00ff00"
/** Blue. */
#define COLOR_BLUE "0080ff"
/** Gray. */
#define COLOR_GRAY "999999"
/** Brown. */
#define COLOR_BROWN "c07f40"
/** Purple. */
#define COLOR_PURPLE "cc66ff"
/** Pink. */
#define COLOR_PINK "ff9999"
/** Yellow. */
#define COLOR_YELLOW "ffff33"
/** Dark navy. */
#define COLOR_DK_NAVY "00c4c2"
/** Dark green. */
#define COLOR_DK_GREEN "006600"
/** Dark orange. */
#define COLOR_DK_ORANGE "ff6600"
/** Bright purple. */
#define COLOR_BRIGHT_PURPLE "ff66ff"
/** Gold. */
#define COLOR_HGOLD "d4d553"
/** Dark gold. */
#define COLOR_DGOLD "999900"
/** Black. */
#define COLOR_BLACK "000000"
/*@}*/

/**
 * @defgroup NDI_xxx New draw info flags
 * Various flags for draw_info().
 *@{*/
/** Say command. */
#define NDI_SAY 0x0100
/** The message is a shout. */
#define NDI_SHOUT 0x0200
/** The message is a tell. */
#define NDI_TELL 0x0400
/** This message comes from a player. */
#define NDI_PLAYER 0x0800
/** Message is an emote command. */
#define NDI_EMOTE 0x01000
/**
 * Message will be played as animation in the middle of the client
 * screen.
 */
#define NDI_ANIM 0x02000
/** Inform all players of this message. */
#define NDI_ALL 0x20000
/*@}*/

/**
 * @defgroup CS_FLAG_xxx Client/server item flags
 * Flags for the item command. Used in query_flags().
 *@{*/
/**
 * The item is applied.
 */
#define CS_FLAG_APPLIED 1
/**
 * The item is unpaid.
 */
#define CS_FLAG_UNPAID 2
/**
 * The item is magical.
 */
#define CS_FLAG_IS_MAGICAL 4
/**
 * The item is cursed.
 */
#define CS_FLAG_CURSED 8
/**
 * The item is damned.
 */
#define CS_FLAG_DAMNED 16
/**
 * The item is an opened container.
 */
#define CS_FLAG_CONTAINER_OPEN 32
/**
 * The item is locked.
 */
#define CS_FLAG_LOCKED 64
/**
 * The item is trapped.
 */
#define CS_FLAG_IS_TRAPPED 128
/**
 * The item is a two-handed weapon.
 */
#define CS_FLAG_WEAPON_2H 256
/**
 * The lore book has already granted its one-time reading experience.
 */
#define CS_FLAG_NO_SKILL_IDENT 512
/*@}*/

/**
 * @defgroup UPD_XXX Item update flags
 * Client/server item update flags.
 *@{*/
/** Update ID location where this object is. */
#define UPD_LOCATION 1
/** Update object's flags. */
#define UPD_FLAGS 2
/** Update object's weight. */
#define UPD_WEIGHT 4
/** Update object's face. */
#define UPD_FACE 8
/** Update object's name. */
#define UPD_NAME 16
/** Update object's animation. */
#define UPD_ANIM 32
/** Update object's animation speed. */
#define UPD_ANIMSPEED 64
/** Update object's nrof. */
#define UPD_NROF 128
/** Update object's facing direction. */
#define UPD_DIRECTION 256
/** Update object's type, subtype, qua/con, level and skill. */
#define UPD_TYPE 512
/** Extra data, such as spell/skill data. */
#define UPD_EXTRA 1024
/** Item glow. */
#define UPD_GLOW 2048
/*@}*/

/**
 * @defgroup CS_STAT_xx Client/server stats
 * IDs for the various stats that get sent across.
 *@{*/
#define CS_STAT_HP 1
#define CS_STAT_MAXHP 2
#define CS_STAT_SP 3
#define CS_STAT_MAXSP 4
#define CS_STAT_STR 5
#define CS_STAT_DEX 6
#define CS_STAT_CON 7
#define CS_STAT_INT 8
#define CS_STAT_POW 9
#define CS_STAT_EXP 11
#define CS_STAT_LEVEL 12
#define CS_STAT_WC 13
#define CS_STAT_AC 14
#define CS_STAT_DAM 15
#define CS_STAT_ARMOUR 16
#define CS_STAT_SPEED 17
#define CS_STAT_FOOD 18
#define CS_STAT_WEAPON_SPEED 19
#define CS_STAT_RANGE 20
#define CS_STAT_TITLE 21
#define CS_STAT_FLAGS 25
#define CS_STAT_WEIGHT_LIM 26
#define CS_STAT_REG_HP 28
#define CS_STAT_REG_MANA 29
#define CS_STAT_TARGET_HP 31

#define CS_STAT_GENDER 35
#define CS_STAT_ACTION_TIME 36
#define CS_STAT_RANGED_DAM 37
#define CS_STAT_RANGED_WC 38
#define CS_STAT_RANGED_WS 39
#define CS_STAT_PATH_ATTUNED 40
#define CS_STAT_PATH_REPELLED 41
#define CS_STAT_PATH_DENIED 42

#define CS_STAT_RESIST_START 100
#define CS_STAT_RESIST_END 117
#define CS_STAT_RES_PHYS 100
#define CS_STAT_RES_MAG 101
#define CS_STAT_RES_FIRE 102
#define CS_STAT_RES_ELEC 103
#define CS_STAT_RES_COLD 104
#define CS_STAT_RES_CONF 105
#define CS_STAT_RES_ACID 106
#define CS_STAT_RES_DRAIN 107
#define CS_STAT_RES_GHOSTHIT 108
#define CS_STAT_RES_POISON 109
#define CS_STAT_RES_SLOW 110
#define CS_STAT_RES_PARA 111
#define CS_STAT_TIME 112
#define CS_STAT_RES_FEAR 113
#define CS_STAT_RES_DEPLETE 114
#define CS_STAT_RES_DEATH 115
#define CS_STAT_RES_HOLYWORD 116
#define CS_STAT_RES_BLIND 117

#define CS_STAT_EQUIP_START 100
#define CS_STAT_EQUIP_END 116

#define CS_STAT_PROT_START 130
#define CS_STAT_PROT_END 149
/*@}*/

/**
 * @defgroup cs_state_flags Client/server state flags
 * These are used with @ref CS_STAT_FLAGS to determine the
 * server thinks the fire-on and run-on states are.
 *@{*/
#define SF_FIREON 1
#define SF_RUNON 2
#define SF_BLIND 4
#define SF_XRAYS 8
#define SF_INFRAVISION 16
/*@}*/

/**
 * @defgroup map_face_flags Map face flags
 * These are the 'face flags' we grab out of the flags object structure
 * 1:1.
 *
 * We use a macro to get them from the object, doing it fast AND to mask the
 * bigger
 * object flags to uint8.
 *@{*/

/** Object is sleeping */
#define FFLAG_SLEEP 0x01
/** Object is confused */
#define FFLAG_CONFUSED 0x02
/** Object is paralyzed */
#define FFLAG_PARALYZED 0x04
/** Object is scared - it will run away */
#define FFLAG_SCARED 0x08
/** Object is blinded */
#define FFLAG_BLINDED 0x10
/** Object is invisible (can be seen with "see invisible" on) */
#define FFLAG_INVISIBLE 0x20
/** Object is ethereal */
#define FFLAG_ETHEREAL 0x40
/** Object is probed */
#define FFLAG_PROBE 0x80
/*@}*/

/**
 * @defgroup anim_flags Animation flags
 * Used to indicate what stage the animation is in.
 *@{*/
#define ANIM_FLAG_MOVING 0x01 ///< Moving.
#define ANIM_FLAG_ATTACKING 0x02 ///< Attacking.
#define ANIM_FLAG_STOP_MOVING 0x04 ///< Stop moving.
#define ANIM_FLAG_STOP_ATTACKING 0x08 ///< Stop attacking.
/*@}*/

/**
 * @defgroup CHAT_TYPE_xxx Chat types
 * Chat types.
 *@{*/
#define CHAT_TYPE_ALL 1 ///< Goes to the 'all' tab window.
#define CHAT_TYPE_GAME 2 ///< Game-related messages (eg, examine output)
#define CHAT_TYPE_CHAT 3 ///< Player chat.
#define CHAT_TYPE_LOCAL 4 ///< Local map chat.
#define CHAT_TYPE_PRIVATE 5 ///< Private chat (/tell)
#define CHAT_TYPE_GUILD 6 ///< Guild chat.
#define CHAT_TYPE_PARTY 7 ///< Party chat.
#define CHAT_TYPE_OPERATOR 8 ///< Operator-only chat.
/*@}*/


/**
 * @defgroup CMD_CONTROL_xxx Control command types
 *@{*/
/**
 * Control command concerning a map.
 */
#define CMD_CONTROL_MAP 1
/**
 * Control command concerning a player.
 */
#define CMD_CONTROL_PLAYER 2
/*@}*/

/**
 * @defgroup CMD_CONTROL_MAP_xxx Map control command types
 *@{*/
/**
 * Reset the specified map.
 */
#define CMD_CONTROL_MAP_RESET 1
/*@}*/

/**
 * @defgroup CMD_CONTROL_PLAYER_xxx Player control command types
 *@{*/
/**
 * Teleport player to the specified map.
 */
#define CMD_CONTROL_PLAYER_TELEPORT 1
/*@}*/

/**
 * @defgroup CMD_APPLY_ACTION_xxx Apply action types
 * Used for special handling of the apply command.
 *@{*/
#define CMD_APPLY_ACTION_NORMAL 0 ///< Normal apply. Not transmitted.
#define CMD_APPLY_ACTION_NONE 1 ///< No action.
#define CMD_APPLY_ACTION_BELOW_NEXT 2 ///< Next group of items.
#define CMD_APPLY_ACTION_BELOW_PREV 3 ///< Previous group of items.
/*@}*/

/**
 * Player equipment.
 * @anchor PLAYER_EQUIP_xxx
 */
enum {
    /**
     * Ammunition.
     */
    PLAYER_EQUIP_AMMO,
    /**
     * Amulet.
     */
    PLAYER_EQUIP_AMULET,
    /**
     * Weapon.
     */
    PLAYER_EQUIP_WEAPON,
    /**
     * Shield.
     */
    PLAYER_EQUIP_SHIELD,
    /**
     * Gauntlets.
     */
    PLAYER_EQUIP_GAUNTLETS,
    /**
     * Right ring.
     */
    PLAYER_EQUIP_RING_RIGHT,
    /**
     * Helm.
     */
    PLAYER_EQUIP_HELM,
    /**
     * Armor.
     */
    PLAYER_EQUIP_ARMOUR,
    /**
     * Belt.
     */
    PLAYER_EQUIP_BELT,
    /**
     * Pants.
     */
    PLAYER_EQUIP_PANTS,
    /**
     * Boots.
     */
    PLAYER_EQUIP_BOOTS,
    /**
     * Cloak.
     */
    PLAYER_EQUIP_CLOAK,
    /**
     * Bracers.
     */
    PLAYER_EQUIP_BRACERS,
    /**
     * Ranged weapon.
     */
    PLAYER_EQUIP_WEAPON_RANGED,
    /**
     * Light (lantern, torch).
     */
    PLAYER_EQUIP_LIGHT,
    /**
     * Left ring.
     */
    PLAYER_EQUIP_RING_LEFT,
    /**
     * Skill item.
     */
    PLAYER_EQUIP_SKILL_ITEM,

    /**
     * Maximum number of equipment.
     */
    PLAYER_EQUIP_MAX
};

/**
 * Timeout when attempting a connection in seconds.
 */
#define SOCKET_TIMEOUT_MS 30.0

/** Maximum number of direct connection candidates exchanged in rendezvous. */
#define SOCKET_DIRECT_MAX_CANDIDATES 12

/** Number and spacing of UDP hole-punch probes on both peers. */
#define SOCKET_PUNCH_COUNT 10U
#define SOCKET_PUNCH_INTERVAL_MS 100U
/** Maximum probe datagrams consumed in one rendezvous iteration. */
#define SOCKET_PUNCH_DRAIN_MAX 32U

typedef enum socket_punch_action {
    SOCKET_PUNCH_WAIT,
    SOCKET_PUNCH_SEND,
    SOCKET_PUNCH_COMPLETE
} socket_punch_action_t;

typedef struct socket_punch_pacer {
    uint64_t next_action_ms;
    unsigned int attempts;
    unsigned int grace_ms;
    bool active;
} socket_punch_pacer_t;

/** Direct-route candidate kind shared by gathering, signaling, and selection. */
typedef enum socket_candidate_kind {
    SOCKET_CANDIDATE_LAN,
    SOCKET_CANDIDATE_IPV6,
    SOCKET_CANDIDATE_PRFLX,
    SOCKET_CANDIDATE_MAPPED,
    SOCKET_CANDIDATE_SRFLX,
    SOCKET_CANDIDATE_DIRECTORY,
    SOCKET_CANDIDATE_NUM
} socket_candidate_kind_t;

/** A directly reachable UDP endpoint advertised during rendezvous. */
typedef struct socket_direct_candidate {
    char host[65];
    uint16_t port;
    socket_candidate_kind_t kind;
} socket_direct_candidate_t;

/** One protected or passwordless client rendezvous transaction. */
typedef struct socket_rendezvous_attempt socket_rendezvous_attempt_t;

/** Result of consuming one server-to-client rendezvous frame. */
typedef enum socket_rendezvous_frame_result {
    SOCKET_RENDEZVOUS_FRAME_INVALID,
    SOCKET_RENDEZVOUS_FRAME_AUTHORIZED,
    SOCKET_RENDEZVOUS_FRAME_DENIED,
    SOCKET_RENDEZVOUS_FRAME_CANDIDATE,
    SOCKET_RENDEZVOUS_FRAME_COMPLETE
} socket_rendezvous_frame_result_t;

/** Bounded diagnostic counters for a client rendezvous transaction. */
typedef struct socket_rendezvous_stats {
    size_t client_frames;
    size_t server_frames;
    size_t server_candidates;
    size_t signal_bytes;
} socket_rendezvous_stats_t;

/** Typed reason why a client connection could not be established. */
typedef enum socket_connect_failure_code {
    SOCKET_CONNECT_FAILURE_NONE,
    SOCKET_CONNECT_FAILURE_UNAVAILABLE,
    SOCKET_CONNECT_FAILURE_AUTHORIZATION,
    SOCKET_CONNECT_FAILURE_ACCESS_UNAVAILABLE,
    SOCKET_CONNECT_FAILURE_RATE_LIMITED,
    SOCKET_CONNECT_FAILURE_SERVER_OFFLINE,
    SOCKET_CONNECT_FAILURE_TIMEOUT,
    SOCKET_CONNECT_FAILURE_PROTOCOL_REVISION,
    /** The rendezvous transport is temporarily unavailable. */
    SOCKET_CONNECT_FAILURE_RENDEZVOUS_UNAVAILABLE,
    /** The rendezvous WebSocket protocol or signaling frame is incompatible. */
    SOCKET_CONNECT_FAILURE_RENDEZVOUS_PROTOCOL
} socket_connect_failure_code_t;

/**
 * Bounded failure detail returned by ::socket_quic_client_create.
 *
 * `retry_after_seconds` is nonzero only for RATE_LIMITED and never exceeds one
 * day. The structure contains no endpoint, ticket, grant, or credential.
 */
typedef struct socket_connect_failure {
    socket_connect_failure_code_t code;
    uint32_t retry_after_seconds;
} socket_connect_failure_t;

typedef enum socket_websocket_receive_state {
    SOCKET_WEBSOCKET_EMPTY,
    SOCKET_WEBSOCKET_PARTIAL,
    SOCKET_WEBSOCKET_MESSAGE,
    SOCKET_WEBSOCKET_CLOSED,
    /** The peer sent a frame that is not valid for the text signaling stream. */
    SOCKET_WEBSOCKET_PROTOCOL
} socket_websocket_receive_state_t;

/** Bounded diagnostics for the most recent WebSocket receive operation. */
typedef struct socket_websocket_receive_info {
    /** libcurl CURLcode, or -1 when no libcurl call was made. */
    int curl_result;
    /** libcurl WebSocket frame flags, when frame_present is true. */
    unsigned int frame_flags;
    /** Whether libcurl returned frame metadata. */
    bool frame_present;
    /** Payload bytes returned by the most recent libcurl call. */
    size_t bytes_received;
    /** Payload bytes remaining in the current libcurl frame. */
    uint64_t bytes_left;
    /** Close reason code, in host byte order, when present in a close frame. */
    uint16_t close_code;
    /** Whether close_code was present and decoded. */
    bool has_close_code;
    /**
     * Complete PONG frames consumed and discarded during this call, saturating
     * at UINT32_MAX. Counted whatever state the call returns, including EMPTY.
     */
    uint32_t pongs_received;
} socket_websocket_receive_info_t;

#ifdef WIN32
static inline const char *s_strerror(int val) {
    wchar_t *s = NULL;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL,
                   val,
                   MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                   (LPWSTR)&s,
                   0,
                   NULL);
    static char buf[4096];
    int end = snprintf(buf, sizeof(buf), "%S", s);
    if (end > 0) {
        for (int i = end - 1; i >= 0; i--) {
            if (buf[i] != '\n' && buf[i] != '\r') {
                break;
            }

            buf[i] = '\0';
        }
    }
    LocalFree(s);
    return buf;
}
#define s_errno WSAGetLastError()
#else
#define s_strerror(_val) strerror(_val)
#define s_errno errno
#endif

/* Prototypes */

TOOLKIT_FUNCS_DECLARE(socket);

struct packet_struct;
void socket_asset_request_append(struct packet_struct *packet,
                                 const char *path,
                                 uint32_t cached_size,
                                 const uint8_t cached_digest[ASSET_DIGEST_SIZE],
                                 uint8_t flags);
bool socket_asset_request_parse(const uint8_t *data,
                                size_t len,
                                size_t pos,
                                socket_asset_request_t *request);
bool socket_asset_face_path_format(char *path, size_t size, uint16_t face);
bool socket_asset_face_path_parse(const char *path, uint16_t *face);
void socket_asset_response_append_status(struct packet_struct *packet,
                                         uint8_t status,
                                         uint32_t total_size,
                                         const uint8_t digest[ASSET_DIGEST_SIZE]);
void socket_asset_response_append_ok(struct packet_struct *packet,
                                     uint32_t total_size,
                                     const uint8_t digest[ASSET_DIGEST_SIZE]);
void socket_asset_response_append_metadata(struct packet_struct *packet,
                                           uint32_t total_size,
                                           const uint8_t digest[ASSET_DIGEST_SIZE]);
bool socket_asset_response_parse(const uint8_t *data,
                                 size_t len,
                                 size_t pos,
                                 socket_asset_response_t *response);
/**
 * Append one exact ordered face-batch request.
 *
 * Returns false without appending bytes when the count or face IDs are invalid
 * or the packet writer has or encounters an error. Packet-writer errors remain
 * sticky even though a partial frame is rolled back.
 */
bool socket_face_batch_request_append(struct packet_struct *packet,
                                      const uint16_t *faces,
                                      size_t count);
/** Decode one exact request, leaving `request` unchanged on failure. */
bool socket_face_batch_request_parse(const uint8_t *data,
                                     size_t len,
                                     size_t pos,
                                     socket_face_batch_request_t *request);
/**
 * Append one fixed response header atomically; the caller immediately appends
 * `body_size` body bytes for an OK response. Packet-writer errors remain sticky
 * even though a partial header is rolled back.
 */
bool socket_face_batch_response_append(struct packet_struct *packet,
                                       uint16_t face,
                                       uint8_t status,
                                       uint32_t body_size,
                                       const uint8_t digest[ASSET_DIGEST_SIZE]);
/** Decode one exact fixed response header, leaving `response` unchanged on failure. */
bool socket_face_batch_response_parse(const uint8_t *data,
                                      size_t len,
                                      size_t pos,
                                      socket_face_batch_response_t *response);

socket_t *socket_create(const char *host, uint16_t port, socket_role_t role, bool dual_stack);
socket_t *socket_quic_server_create(const char *host,
                                    uint16_t port,
                                    bool dual_stack,
                                    const char *identity_path);
socket_t *socket_quic_client_create(const char *host,
                                    uint16_t port,
                                    const char *certificate_sha256,
                                    const char *rendezvous_url,
                                    const char *stun_endpoint,
                                    const rendezvous_access_grant_t *grant,
                                    socket_connection_preference_t preference,
                                    socket_connect_failure_t *failure);
const char *socket_connection_preference_name(socket_connection_preference_t preference);
const char *socket_candidate_kind_name(socket_candidate_kind_t kind);
bool socket_candidate_kind_parse(const char *name, socket_candidate_kind_t *kind);
socket_connection_mode_t socket_candidate_kind_mode(socket_candidate_kind_t kind);
bool socket_rendezvous_client_candidate_parse(const char *message,
                                              const char *expected_ticket,
                                              bool authorization_required,
                                              rendezvous_server_auth_state_t authorization,
                                              char *host,
                                              size_t host_size,
                                              uint16_t *port,
                                              char ticket[RENDEZVOUS_TICKET_HEX_SIZE + 1U]);
bool socket_rendezvous_server_candidate_render(char *buffer,
                                               size_t size,
                                               const socket_direct_candidate_t *candidate,
                                               const char *ticket,
                                               bool authorization_required,
                                               rendezvous_server_auth_state_t authorization);
bool socket_rendezvous_complete_render(char *buffer, size_t size, const char *ticket);
bool socket_rendezvous_complete_parse(const char *message, const char *expected_ticket);

/**
 * Allocate one client rendezvous attempt.
 *
 * The returned object copies and owns the server ID, ticket, optional grant,
 * absolute monotonic deadline, protocol-selection state, authorization state,
 * and all signaling counters. `grant` remains caller-owned. The object is
 * mutable, must be destroyed with ::socket_rendezvous_attempt_destroy, and is
 * not safe for concurrent calls; independent objects may be used concurrently.
 * A protected attempt rejects a grant for a different `server_id`.
 */
socket_rendezvous_attempt_t *
socket_rendezvous_attempt_create(const char *server_id,
                                 const char *ticket,
                                 const rendezvous_access_grant_t *grant,
                                 uint64_t deadline_ms);
/** Cleanse and free an attempt. Accepts NULL. */
void socket_rendezvous_attempt_destroy(socket_rendezvous_attempt_t *attempt);
/** True once the single absolute monotonic deadline has elapsed. */
bool socket_rendezvous_attempt_expired(const socket_rendezvous_attempt_t *attempt, uint64_t now_ms);
/** libcurl header callback that records the final selected subprotocol. */
size_t socket_rendezvous_attempt_header(char *data, size_t size, size_t count, void *user_data);
/** True when a protected upgrade echoed exactly the required subprotocol. */
bool socket_rendezvous_attempt_protocol_valid(const socket_rendezvous_attempt_t *attempt);
/** Return the bounded numeric Retry-After value parsed from the latest response. */
uint32_t socket_rendezvous_attempt_retry_after(const socket_rendezvous_attempt_t *attempt);
/** True only when directory probing cannot bypass protected authorization. */
bool socket_rendezvous_attempt_directory_probe_allowed(const socket_rendezvous_attempt_t *attempt);
/** True only after the attempt has consumed its one authorized client candidate. */
bool socket_rendezvous_attempt_peer_traffic_allowed(const socket_rendezvous_attempt_t *attempt);
/** Render and consume the one access_init transition. */
bool socket_rendezvous_attempt_auth_init(socket_rendezvous_attempt_t *attempt,
                                         char *frame,
                                         size_t frame_size);
/**
 * Consume exactly one access_ready frame. Failure is terminal.
 */
socket_rendezvous_frame_result_t
socket_rendezvous_attempt_auth_result(socket_rendezvous_attempt_t *attempt,
                                      const char *frame,
                                      size_t frame_size);
/** Render the only client candidate and consume the authorized transition. */
bool socket_rendezvous_attempt_client_candidate(socket_rendezvous_attempt_t *attempt,
                                                const char *host,
                                                uint16_t port,
                                                char *frame,
                                                size_t frame_size);
/**
 * Transactionally consume one candidate-or-complete server frame.
 *
 * `candidate` is cleared unless CANDIDATE is returned. Malformed, wrong-ticket,
 * over-budget, extra, or out-of-order frames make the attempt terminal.
 */
socket_rendezvous_frame_result_t
socket_rendezvous_attempt_server_frame(socket_rendezvous_attempt_t *attempt,
                                       const char *frame,
                                       size_t frame_size,
                                       socket_direct_candidate_t *candidate);
/** Copy non-sensitive bounded counters from an attempt. */
bool socket_rendezvous_attempt_stats(const socket_rendezvous_attempt_t *attempt,
                                     socket_rendezvous_stats_t *stats);
socket_websocket_receive_state_t
socket_websocket_receive(void *handle, char *buffer, size_t capacity, size_t *used);
/**
 * Receive one complete text message, consuming WebSocket control frames.
 *
 * PING and PONG frames are discarded while fragmented text is accumulated in
 * `buffer`. When the function returns CLOSED, `info` describes the last
 * libcurl result or WebSocket frame when available. `info->pongs_received`
 * counts the PONG frames discarded by this call so a caller can observe
 * replies to its own pings.
 */
socket_websocket_receive_state_t
socket_websocket_receive_ex(void *handle,
                            char *buffer,
                            size_t capacity,
                            size_t *used,
                            socket_websocket_receive_info_t *info);
bool socket_is_quic(socket_t *sc);
socket_connection_mode_t socket_connection_mode_get(socket_t *sc);
const char *socket_connection_mode_name(socket_connection_mode_t mode);
bool socket_certificate_sha256(socket_t *sc, char fingerprint[65]);
/** Retain the exact immutable P-256 identity installed on a QUIC listener. */
struct metaserver_publisher_identity *socket_quic_publisher_identity(socket_t *sc,
                                                                     const char *server_id);
bool socket_stun_discover(socket_t *sc,
                          const char *endpoint,
                          char *host,
                          size_t host_size,
                          uint16_t *port);
bool socket_udp_punch(socket_t *sc, const char *host, uint16_t port);
bool socket_udp_punch_receive(socket_t *sc, char *host, size_t host_size, uint16_t *port);
void socket_punch_pacer_start(socket_punch_pacer_t *pacer, uint64_t now_ms, unsigned int grace_ms);
socket_punch_action_t socket_punch_pacer_poll(const socket_punch_pacer_t *pacer, uint64_t now_ms);
void socket_punch_pacer_advance(socket_punch_pacer_t *pacer,
                                uint64_t now_ms,
                                socket_punch_action_t action);
bool socket_host_is_global(const char *host);
size_t
socket_local_candidates(uint16_t port, socket_direct_candidate_t *candidates, size_t capacity);
char *socket_get_addr(socket_t *sc);
const char *socket_get_id(socket_t *sc);
int socket_cmp_addr(socket_t *sc, const struct sockaddr_storage *addr, unsigned short plen);
bool socket_connect(socket_t *sc);
int socket_fd(socket_t *sc);
bool socket_local_port(socket_t *sc, uint16_t *port);
bool socket_bind(socket_t *sc);
socket_t *socket_accept(socket_t *sc);
bool socket_read(socket_t *sc, void *buf, size_t len, size_t *amt);
bool socket_write(socket_t *sc, const void *buf, size_t len, size_t *amt);
void socket_stream_preface_encode(uint8_t preface[SOCKET_STREAM_PREFACE_SIZE],
                                  socket_stream_kind_t kind);
bool socket_stream_preface_decode(const uint8_t *preface, size_t size, socket_stream_kind_t *kind);
socket_stream_t *socket_stream_open(socket_t *sc, socket_stream_kind_t kind);
/**
 * Poll and classify incoming typed streams without removing them from the
 * connection's bounded pending queue. The connection retains each successfully
 * classified stream; callers acquire ownership only through
 * `socket_stream_accept`. This may mutate the connection and must run on its
 * I/O thread. Returns the number of fully classified streams currently pending.
 */
size_t socket_stream_poll_pending(socket_t *sc);
socket_stream_t *socket_stream_accept(socket_t *sc, socket_stream_kind_t kind);
socket_stream_result_t
socket_stream_read(socket_stream_t *stream, void *buf, size_t len, size_t *amt);
socket_stream_result_t
socket_stream_write(socket_stream_t *stream, const void *buf, size_t len, size_t *amt);
bool socket_stream_conclude(socket_stream_t *stream);
void socket_stream_reset(socket_stream_t *stream, uint64_t error_code);
void socket_stream_destroy(socket_stream_t *stream);
bool socket_wait(socket_t *sc, bool readable, bool writable, unsigned int timeout_ms);
/**
 * Return whether the connection needs an I/O pass because its UDP handle,
 * buffered QUIC data, application queue, or timer is ready.
 */
bool socket_quic_service(socket_t *sc, bool network_ready, bool app_write_pending);
/**
 * Return the earliest QUIC service timeout, capped at maximum_ms. A zero
 * result means that a timer or buffered application data is ready now.
 */
unsigned int socket_quic_timeout(socket_t *sc, unsigned int maximum_ms);
/** Return whether a QUIC timer, rather than socket readiness, is due now. */
bool socket_quic_timer_due(socket_t *sc);
bool socket_is_fd_valid(socket_t *sc);
bool socket_opt_reuse_addr(socket_t *sc, bool enable);
bool socket_opt_non_blocking(socket_t *sc, bool enable);
bool socket_opt_send_buffer(socket_t *sc, int bufsize);
bool socket_opt_recv_buffer(socket_t *sc, int bufsize);
void socket_destroy(socket_t *sc);
void socket_close(socket_t *sc);
bool socket_host2addr(const char *host, struct sockaddr_storage *addr);
const char *socket_addr2host(const struct sockaddr_storage *addr, char *buf, size_t bufsize);
unsigned short socket_addr_plen(const struct sockaddr_storage *addr);
int socket_addr_cmp(const struct sockaddr_storage *a,
                    const struct sockaddr_storage *b,
                    unsigned short plen);
const char *socket_get_host(socket_t *sc);
socket_role_t socket_get_role(socket_t *sc);

#endif
