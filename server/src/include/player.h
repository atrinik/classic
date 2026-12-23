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
 * Handles player related structures, enums and defines.
 */

#ifndef PLAYER_H
#define PLAYER_H

#include <decls.h>
#include <attack.h>
#include <metrics.h>
#include <server_clock.h>

/** Level color structure. */
typedef struct _level_color {
    /** Green level. */
    int green;

    /** Blue level. */
    int blue;

    /** Yellow level. */
    int yellow;

    /** Orange level. */
    int orange;

    /** Red level. */
    int red;

    /** Purple level. */
    int purple;
} _level_color;

/** Fire modes submitted from client. */
enum {
    /** No fire mode. */
    FIRE_MODE_NONE = -1,
    /** Bow. */
    FIRE_MODE_BOW,
    /** Spell. */
    FIRE_MODE_SPELL,
    /** Wand. */
    FIRE_MODE_WAND,
    /** Skill. */
    FIRE_MODE_SKILL,
    /** Throwing. */
    FIRE_MODE_THROW
};

/**
 * @defgroup PLAYER_AFLAG_xxx Player animation flags
 *@{*/
/** If set, show fighting animation. */
#define PLAYER_AFLAG_FIGHT 1
/**
 * If set at the end of an animation, set fighting flag and clear this
 * flag. It is set in attack_ob_simple() when the player swings at an
 * enemy.
 */
#define PLAYER_AFLAG_ENEMY 2
/** Whether to add an extra frame to do one more swing animation. */
#define PLAYER_AFLAG_ADDFRAME 4
/*@}*/

/** Maximum quickslots allowed. */
#define MAX_QUICKSLOT 32

#define PLAYER_TESTING_NAME1 "Tester"
#define PLAYER_TESTING_NAME2 "Tester Testington"

#define ACCOUNT_TESTING_NAME "tester"

#define PLAYER_REGEN_HP_RATE 2000.0
#define PLAYER_REGEN_SP_RATE 1200.0

#define PLAYER_REGEN_MODIFIER 10.0
#define PLAYER_REGEN_MODIFIER_MAX 10.0

/** One path player is attempting to reach. */
typedef struct player_path {
    /** Next path in linked list. */
    struct player_path *next;

    /** Destination map. */
    mapstruct *map;

    /** Destination X. */
    int16_t x;

    /** Destination Y. */
    int16_t y;
} player_path;

#define SKILL_LEVEL(_pl, _skill) \
    ((_pl)->skill_ptr[(_skill)] ? (_pl)->skill_ptr[(_skill)]->level : 1)

/**
 * Player faction structure. Holds information about the player's affiliation
 * with a particular faction.
 */
struct player_faction {
    shstr *name; ///< Name of the faction.
    double reputation; ///< Reputation.
    UT_hash_handle hh; ///< Hash handle.
};

/** The player structure. */
struct pl_player {
    /** Pointer to previous player, NULL if this is first. */
    struct pl_player *prev;

    /** Pointer to next player, NULL if this is last. */
    struct pl_player *next;

    /** Socket information for this player. */
    socket_struct *cs;

    /* Everything below will be cleared by memset() in get_player(). */

    /** Name of the map the player is on. */
    char maplevel[MAX_BUF];

    /** This session has queued its initial inventory snapshot; never persisted. */
    bool initial_inventory_sent;

    /** Rank + name +" the xxxx" */
    char quick_name[MAX_BUF];

    /** Map where player will respawn after death. */
    char savebed_map[MAX_BUF];

    /** Who killed this player. */
    char *killer;

    /** Player the operation is following. */
    shstr *followed_player;

    /** DM command permissions. */
    char **cmd_permissions;

    /** Last map info name sent. */
    char map_info_name[HUGE_BUF];

    /** Last map info music sent. */
    char map_info_music[HUGE_BUF];

    /** Last map info weather sent. */
    char map_info_weather[MAX_BUF];

    /**
     * Last sent map.
     */
    struct mapdef *last_update;

    /** The object representing the player. */
    object *ob;

    /** Target object. */
    object *target_object;

    /** Pointers to applied items in the player's inventory. */
    object *equipment[PLAYER_EQUIP_MAX];

    /** Quick jump table to skill objects in the player's inventory. */
    object *skill_ptr[NROFSKILLS];

    /** Marked object. */
    object *mark;

    /** Pointer used from local map player chain. */
    object *map_below;

    /** Pointer used from local map player chain. */
    object *map_above;

    /** Current container being used. */
    object *container;

    /** First player accessing player::container. */
    object *container_above;

    /** Last player accessing player::container. */
    object *container_below;

    /** Player's quest container. */
    object *quest_container;

    /** For the client target HP marker. */
    char target_hp;

    /** X coordinate of respawn (savebed). */
    int bed_x;

    /** Y coordinate of respawn (savebed). */
    int bed_y;

    /**
     * Array showing what spaces the player can see. For maps smaller
     * than MAP_CLIENT_.., the upper left is used.
     */
    int blocked_los[MAP_CLIENT_X][MAP_CLIENT_Y];

    /** Physical sight for each transmitted depth; depth zero is mirrored above. */
    uint8_t blocked_los_depth[MAP2_LEVELS][MAP_CLIENT_X][MAP_CLIENT_Y];
    /** Camera eligibility built before any physical rays, never action authority. */
    uint8_t camera_visibility[MAP2_LEVELS][MAP_CLIENT_X][MAP_CLIENT_Y];

    /** This is initialized from init_player_exp(). */
    int last_skill_index;

    /** Map update command. */
    int map_update_cmd;
    int8_t map_off_z; ///< Linked-level cache offset for a connected map transition.

    /** Tile for map update. */
    int map_update_tile;

    /** Last X position we sent to client. */
    int map_tile_x;

    /** Last Y position we sent to client. */
    int map_tile_y;

    /** Queue position while this view waits for tiled map loads; see
     * spatial_autoload_view(). */
    unsigned long view_autoload_wait;

    /** Scroll X offset between 2 map updates. */
    int map_off_x;

    /** Scroll Y offset between 2 map updates. */
    int map_off_y;

    /** Number of player::cmd_permissions. */
    int num_cmd_permissions;

    /** Fame rating in the world. */
    int64_t fame;

    uint32_t action_attack;

    /**
     * Round tag before which a dropped FIRE is refused without another
     * message (socket_command_fire_refuse).
     */
    uint32_t fire_refused_until;

    /** weapon_speed_left * 1000 and cast from float to int for client. */
    float action_timer;

    /** Previous value of action timer sent to the client. */
    float last_action_timer;

    /** Last speed value sent to client. */
    double last_speed;

    /** Last weapon speed value sent to client. */
    double last_weapon_speed;

    /** Last overall level sent to the client. */
    unsigned char last_level;

    /** Any bonuses/penalties to digestion. */
    signed char digestion;

    /** Bonuses to regeneration speed of hp. */
    signed char gen_hp;

    /** Bonuses to regeneration speed of sp. */
    signed char gen_sp;

    /** Player should keep moving in dir until run is off. */
    unsigned int run_on : 1;

    /** Direction (minus one) the player should keep running in. */
    unsigned int run_on_dir : 3;

#ifdef AUTOSAVE
    /** Last tick the player was saved. */
    long last_save_tick;
#endif

    /** Last weight sent to the player. */
    long last_weight;

#ifdef SAVE_INTERVAL
    /** Last time the player was saved. */
    time_t last_save_time;
#endif

    /** Last tick the player was in combat. */
    long last_combat;

    /** The count of the container. */
    uint32_t container_count;

    /** Count of marked object. */
    uint32_t mark_count;

    /** Skill experience for all skills. */
    int64_t skill_exp[NROFSKILLS];

    /** Durable, authoritative per-character gameplay metrics. */
    metric_store_t metrics;

    /** Monotonic beginning of the current successfully started session. */
    server_monotonic_t metrics_session_started;

    /** Monotonic beginning of the current active/AFK timing segment. */
    server_monotonic_t metrics_segment_started;

    /** Whole active seconds accumulated in the current session. */
    uint64_t metrics_session_active_seconds;

    /** Duration of the most recently ended session. */
    uint64_t metrics_completed_session_seconds;

    /** Whole session seconds already added at a persistence checkpoint. */
    uint64_t metrics_session_accounted_seconds;

    /** Subsecond remainder retained across active timing checkpoints. */
    uint64_t metrics_active_remainder_us;

    /** Subsecond remainder retained across AFK timing checkpoints. */
    uint64_t metrics_afk_remainder_us;

    /** Subsecond remainder retained across party timing checkpoints. */
    uint64_t metrics_party_remainder_us;

    /** Whether authoritative progression occurred in the current session. */
    bool metrics_session_progressed;

    /** Whether the current timing segment is AFK time. */
    bool metrics_segment_afk;

    /** A malformed sidecar is preserved and never overwritten this session. */
    bool metrics_load_failed;

    /** Count of target. */
    uint32_t target_object_count;

    /** Last weight limit sent to client. */
    uint32_t last_weight_limit;

    /** Cached viewport masks only; never actor, light or action authority. */
    mapstruct *los_view_map;
    uint64_t los_view_epoch;
    uint32_t los_view_map_count;
    int los_view_x, los_view_y;
    int los_view_width, los_view_height, los_view_half_x, los_view_half_y;
    bool los_view_tls, los_view_blind, los_view_xrays, los_view_valid;
    bool map2_serializing;

    /** If true, update line of sight with update_los(). */
    uint32_t update_los : 1;

    /** Is the player AFK? */
    uint32_t afk : 1;

    /** Any numbers typed before a command. */
    uint32_t count;

    /** Last ranged weapon speed sent. */
    float last_ranged_ws;

    /**
     * Last attuned spell path sent to client.
     */
    uint32_t last_path_attuned;

    /**
     * Last repelled spell path sent to client.
     */
    uint32_t last_path_repelled;

    /**
     * Last denied spell path sent to client.
     */
    uint32_t last_path_denied;

    /** Wizardry level used for the last spell-cost update. */
    int16_t last_spell_cost_level;

    /** Target and viewer levels used for the last target update. */
    int16_t last_target_level;
    int16_t last_target_viewer_level;

    /**
     * Last sent UIDs of player's equipment.
     */
    uint32_t last_equipment[PLAYER_EQUIP_MAX];

    /** Last fire/run on flags sent to client. */
    uint16_t last_flags;

    /** Remainder for HP regen. */
    uint16_t gen_hp_remainder;

    /** Remainder for mana regen. */
    uint16_t gen_sp_remainder;

    /** Regeneration speed of HP. */
    uint16_t gen_client_hp;

    /** Regeneration speed of mana. */
    uint16_t gen_client_sp;

    /** Last regeneration of HP sent to client. */
    uint16_t last_gen_hp;

    /** Last regeneration of mana sent to client. */
    uint16_t last_gen_sp;

    /** Table of last skill levels sent to client. */
    int16_t skill_level[NROFSKILLS];

    /** Some anim flags for special player animation handling. */
    uint16_t anim_flags;

    /** Total item power of objects equipped. */
    int16_t item_power;

    /** Last ranged damage sent. */
    int16_t last_ranged_dam;

    /** Last ranged wc sent. */
    int16_t last_ranged_wc;

    int16_t dam_bonus; ///< Damage bonuses from equipment (not melee weapon).

    /** Table of protections last sent to the client. */
    int8_t last_protection[NROFATTACKS];

    /** Last gender sent to the client. */
    uint8_t last_gender;

    /** If 1, the player is not able to chat. */
    uint8_t no_chat;

    /** Last HP sent to party members. */
    uint8_t last_party_hp;

    /** Last SP sent to party members. */
    uint8_t last_party_sp;

    /** If 1, collision is disabled for this player. */
    uint8_t tcl;

    /** Whether god mode is on or off. */
    uint8_t tgm;

    /** If 1, disable lighting. */
    uint8_t tli;

    /** If 1, LoS is disabled and player can see through walls. */
    uint8_t tls;

    /** If 1, normally invisible items can be seen. */
    uint8_t tsi;

    /**
     * If 1, the player is ready to engage in combat and will swing their
     * weapon at targeted enemies.
     */
    uint8_t combat;

    /**
     * If 1, the player will swing their weapon at their target, be it friend
     * or foe.
     */
    uint8_t combat_force;

    /** Last stats sent to the client. */
    living last_stats;

    /** Pointer to the party this player is member of. */
    party_struct *party;

    /** Start of the movement path queue. */
    player_path *move_path;

    /** End of the movement path queue. */
    player_path *move_path_end;

    /**
     * Player name to reply to.
     */
    char player_reply[64];

    /** Auto-reply message when AFK */
    char afk_auto_reply[MAX_BUF];

    struct book_edit_session *book_editor; ///< Connection-local writing snapshots.

    object *talking_to; ///< Object the player is talking to.
    tag_t talking_to_count; ///< ID of ::talking_to.

    player_faction_t *factions;

    long item_power_effects; ///< Next time of item power effects.

    /** Latest gameplay-journal commit included by a later player checkpoint. */
    char journal_run_id[33];
    uint64_t journal_sequence;

    /** UTC deadline for the durable /stuck cooldown. */
    server_wall_utc_t stuck_cooldown;
};

/* Prototypes */

extern mempool_struct *pool_player;

void player_init(void);
void player_deinit(void);
void player_disconnect_all(void);
/** Disconnect each player once, reporting every failed or deferred save. */
bool player_disconnect_all_checked(void);
player *find_player(const char *plname);
player *find_player_sh(shstr *plname);
void display_motd(object *op);
/** Validate a borrowed connection against the live list, even while its actor
 * is temporarily removed/unmapped. Spatial callers separately require activity. */
bool player_connection_is_current(const object *observer, tag_t count,
                                  const player *controller, const socket_struct *socket);

void free_player(player *pl);
void give_initial_items(object *pl, treasure_list_t *items);
int handle_newcs_player(player *pl);
void kill_player(object *op, bool pvp, bool environmental);
void player_do_some_living(object *op);
void cast_dust(object *op, object *throw_ob, int dir);
int pvp_area(object *attacker, object *victim);
object *find_skill(object *op, int skillnr);
int player_can_carry(object *pl, uint32_t weight);
void player_path_add(player *pl, mapstruct *map, int16_t x, int16_t y);
void player_path_clear(player *pl);
void player_path_handle(player *pl);
player_faction_t *player_faction_create(player *pl, shstr *name);
void player_faction_free(player *pl, player_faction_t *faction);
player_faction_t *player_faction_find(player *pl, shstr *name);
void player_faction_update(player *pl, shstr *name, double reputation);
double player_faction_reputation(player *pl, shstr *name);
char *player_sanitize_input(char *str);
void player_cleanup_name(char *str);
object *find_marked_object(object *op);
void examine(object *op, object *tmp, StringBuffer *sb_capture);
int sack_can_hold(object *pl, object *sack, object *op, int nrof);
void pick_up(object *op, object *alt, int no_mevent);
void player_catch_missile(object *op, object *missile, int nrof);
void put_object_in_sack(object *op, object *sack, object *tmp, long nrof);
void drop_object(object *op, object *tmp, long nrof, int no_mevent);
#ifdef ATRINIK_TESTING
void player_event_veto_for_test(bool pickup, bool drop, bool map_pickup, bool map_drop);
void player_save_fail_for_test(bool fail);
#endif
void drop(object *op, object *tmp, int no_mevent);
char *player_make_path(const char *name, const char *ext);
int player_exists(const char *name);
/** Record a combat event for a player. */
void player_mark_combat(player *pl);
/** Save a player, preserving the legacy fire-and-forget API. */
void player_save(object *op);
/** Save a player and report whether the player record and metrics were committed. */
bool player_save_checked(object *op);
bool player_load_stream(player *pl, FILE *fp);
object *player_get_dummy(const char *name, const char *host);
bool player_target_is_in_map_neighborhood(const player *pl);
bool player_provision_scenario(const char *name,
                               const char *archname,
                               const char *map_path,
                               int x,
                               int y,
                               const char *item_archname,
                               char *error,
                               size_t error_size);
object *player_find_spell(object *op, spell_struct *spell);
void player_set_talking_to(player *pl, object *npc);
const char *player_get_killer(player *pl);
void player_set_killer(player *pl, const char *killer);
void player_clear_killer(player *pl);
void player_login(socket_struct *ns, const char *name, struct archetype *at);
void player_logout(player *pl);
/** Logout with the usual cleanup, returning false for failed or deferred saves. */
bool player_logout_checked(player *pl);
void object_type_init_player(void);

#endif
