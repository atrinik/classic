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
 * Spell related helper functions.
 */

#include <global.h>
#include <propagation.h>
#include <projectile3d.h>
#include <perception.h>
#include <spatial.h>
#include <server_main.h>
#include <server_item.h>
#include <server.h>
#include <monster.h>
#include <movement.h>
#include <spellist.h>
#include <toolkit/string.h>
#include <plugin.h>
#include <arch.h>
#include <player.h>
#include <object.h>
#include <object_methods.h>

/* Borrowed spell actors survive a visibility callback only with the same
 * object incarnation and, for players, the same live connection. */
typedef struct spell_actor_ref {
    object *ob;
    tag_t count;
    player *controller;
    socket_struct *socket;
    uint64_t reclamation;
} spell_actor_ref;

static spell_actor_ref spell_actor_capture(object *ob) {
    player *controller = ob->type == PLAYER ? CONTR(ob) : NULL;
    return (spell_actor_ref){ob, ob->count, controller,
                             controller != NULL ? controller->cs : NULL,
                             object_reclamation_epoch()};
}

static bool spell_actor_current(spell_actor_ref ref) {
    return object_reclamation_is_current(ref.reclamation) &&
           (ref.controller == NULL ||
            player_connection_is_current(ref.ob, ref.count, ref.controller, ref.socket)) &&
           OBJECT_VALID(ref.ob, ref.count);
}

/* A remembered target is not permission to aim at a hidden creature. */
static object *spell_aim_target(object *source) {
    object *target = source->type == PLAYER ? CONTR(source)->target_object : source->enemy;
    tag_t count = source->type == PLAYER ? CONTR(source)->target_object_count : source->enemy_count;
    if (target == source || !object_reference_is_current(target, count)) {
        return NULL;
    }
    return (source->type == PLAYER ? target_player_authorized(CONTR(source), target, NULL) :
            perception_object_visible(source, target)) ? target : NULL;
}

/* Planar NPC talk range: a scripted self-spell service reaches this far. */
#define SPELL_SERVICE_RANGE 2

static bool spell_target_authorized(object *op, object *target, int type) {
    /* Retained identity and camera authorization are fresh requirements for
     * targeted spatial spells. Xray can disclose a target but never lets magic
     * cross solid combat geometry. Self/inventory and party spells stay exempt. */
    if (target != NULL && target != op && !(spells[type].flags & SPELL_DESC_DIRECTION)) {
        int dx, dy, dz;
        if (!object_storage_is_owned(target)) {
            return false;
        }
        tag_t target_count = target->count, source_count = op->count;
        if (!(op->type == PLAYER ? target_player_authorized(CONTR(op), target, NULL) :
              perception_object_visible(op, target)) ||
            !OBJECT_VALID(op, source_count) || !OBJECT_VALID(target, target_count) ||
            !spatial_offset(op->map, target->map, &dx, &dy, &dz)) {
            return false;
        }
        dx += target->x - op->x;
        dy += target->y - op->y;
        /* Only a script service, such as a temple priest, aims a self-only
         * spell at another creature; on the same level it reaches at least
         * the planar NPC talk range (the SIZEOFFREE2 ring), so a served
         * player is never out of range. Other stories keep the spell's own. */
        int range = spells[type].range;
        if (dz == 0 && !(spells[type].flags & (SPELL_DESC_FRIENDLY | SPELL_DESC_ENEMY))) {
            range = MAX(range, SPELL_SERVICE_RANGE);
        }
        if (abs(dz) > 6 || MAX(abs(dx), MAX(abs(dy), abs(dz))) > range) {
            draw_info(COLOR_WHITE, op, "Your target is out of range!");
            return false;
        }
        if (!spatial_ray_clear(op->map, op->x, op->y, dx, dy, dz, SPATIAL_COMBAT, false)) {
            return false;
        }
    }

    return true;
}

/**
 * Array of pointers to archetypes used by the spells for quick
 * access.
 */
struct archetype *spellarch[NROFREALSPELLS];

/**
 * Bonus to spell damage. Based on power.
 */
static double spell_dam_bonus[MAX_STAT + 1] = {
    -2.5, // 0
    -2.0, -1.75, -1.5, -1.25, -1.0, // 1-5
    -0.5, -0.5,  -0.5, -0.25, -0.25, // 6-10
    0.0,  0.0,   0.0,  0.0,   0.0, // 11-15
    0.15, 0.25,  0.4,  0.5,   0.65, // 16-20
    0.75, 0.85,  0.95, 1.10,  1.30, // 21-25
    1.45, 1.55,  1.65, 1.80,  2.0, // 26-30
};

/**
 * Initialize spells.
 */
void init_spells(void) {
    int i;

    /* Archetypes may have been freed and reloaded since the previous call. */

    for (i = 0; i < NROFREALSPELLS; i++) {
        if (spell_index_from_id(spells[i].id) != i) {
            LOG(ERROR, "Stable spell ID %s is not unique.", spells[i].id);
            exit(1);
        }

        archetype_t *at;

        at = arch_find(spells[i].id);

        if (!at) {
            LOG(ERROR, "Could not find required archetype %s.", spells[i].id);
            exit(1);
        }

        if (at->clone.type != SPELL) {
            LOG(ERROR,
                "Stable spell ID %s resolves to archetype type %d instead of %d.",
                spells[i].id,
                at->clone.type,
                SPELL);
            exit(1);
        }

        spells[i].at = at;

        at->clone.stats.sp = i;

        spells[i].spell_use &= ~SPELL_USE_BOOK;
        if (at->clone.value != 0) {
            spells[i].spell_use |= SPELL_USE_BOOK;
        }

        if (spells[i].archname) {
            if ((spellarch[i] = arch_find(spells[i].archname)) == NULL) {
                LOG(ERROR,
                    "Spell %s needs arch %s, your archetypes file is out of date.",
                    spells[i].name,
                    spells[i].archname);
                exit(1);
            }
        } else {
            spellarch[i] = NULL;
        }
    }
}

/**
 * Inserts a spell effect on map.
 * @param archname
 * Spell effect arch.
 * @param m
 * Map.
 * @param x
 * X position on map.
 * @param y
 * Y position on map.
 * @return
 * 1 on failure, 0 otherwise.
 */
int insert_spell_effect(const char *archname, mapstruct *m, int x, int y) {
    archetype_t *effect_arch;
    object *effect_ob;

    if (!archname || !m) {
        LOG(BUG, "archname or map NULL.");
        return 1;
    }

    if (!(effect_arch = arch_find(archname))) {
        LOG(BUG, "Couldn't find effect arch (%s).", archname);
        return 1;
    }

    /* Prepare effect */
    effect_ob = arch_to_object(effect_arch);
    effect_ob->map = m;
    effect_ob->x = x;
    effect_ob->y = y;

    if (!object_insert_map(effect_ob, m, NULL, 0)) {
        LOG(BUG,
            "effect arch (%s) out of map (%s) (%d,%d) or failed insertion.",
            archname,
            effect_ob->map->name,
            x,
            y);

        /* Something is wrong - kill object */
        if (!QUERY_FLAG(effect_ob, FLAG_REMOVED)) {
            object_remove(effect_ob, 0);
        }

        return 1;
    }

    return 0;
}

/**
 * Find a spell in the ::spells array.
 * @param spelltype
 * ID of the spell to find.
 * @return
 * The spell from the ::spells array, NULL if not found.
 */
spell_struct *find_spell(int spelltype) {
    if (spelltype < 0 || spelltype >= NROFREALSPELLS) {
        return NULL;
    }

    return &spells[spelltype];
}

/**
 * Resolve a stable spell ID to its process-local table index.
 *
 * @param id Stable spell archetype key.
 * @return Spell index, or ::SP_NO_SPELL when the ID is unknown.
 */
int spell_index_from_id(const char *id) {
    if (id == NULL) {
        return SP_NO_SPELL;
    }

    for (int i = 0; i < NROFREALSPELLS; i++) {
        if (strcmp(spells[i].id, id) == 0) {
            return i;
        }
    }

    return SP_NO_SPELL;
}

/**
 * Get the stable ID for a process-local spell table index.
 *
 * @param spelltype Spell index.
 * @return Stable spell ID, or NULL when the index is invalid.
 */
const char *spell_id_from_index(int spelltype) {
    spell_struct *spell = find_spell(spelltype);
    return spell != NULL ? spell->id : NULL;
}

/**
 * Check that a player's wizardry spells skill reaches a spell's level.
 *
 * Readying a spell and casting it share this requirement. A player can hold a
 * spell object below its level, for example one bought from a merchant, so
 * every player cast of a spell object checks it, not only readying.
 *
 * @param op Player object.
 * @param spell The ::SPELL object.
 * @return True if the player may use the spell. Otherwise false, after telling
 * the player why.
 */
bool spell_player_level_sufficient(object *op, object *spell) {
    HARD_ASSERT(op != NULL);
    HARD_ASSERT(spell != NULL);
    HARD_ASSERT(op->type == PLAYER);

    if (SKILL_LEVEL(CONTR(op), SK_WIZARDRY_SPELLS) >= spell->level) {
        return true;
    }

    /* Leave out status such as "(applied)": a readied spell is checked too. */
    char *name = object_get_short_name_s(spell, op);
    draw_info_format(COLOR_WHITE, op, "Your wizardry spells skill is too low to use %s.", name);
    free(name);
    return false;
}

/**
 * Cast a spell.
 * @param op
 * The creature that is owner of the object that is casting the
 * spell.
 * @param caster
 * The actual object (wand, potion) casting the spell. Can
 * be same as op.
 * @param dir
 * Direction to cast in.
 * @param type
 * Spell ID.
 * @param ability
 * If true, the spell is the innate ability of a monster
 * (ie, don't check for blocks_magic(), and don't add AT_MAGIC to attacktype).
 * @param item
 * The type of object that is casting the spell.
 * @param stringarg
 * Any options that are being used.
 * @return
 * 0 on failure, non-zero on success and is used by caller to
 * drain mana.
 */
int cast_spell(object *op,
               object *caster,
               int dir,
               int type,
               int ability,
               int item,
               const char *stringarg) {
    spell_struct *s;
    object *target = NULL;
    int success = 0, duration, spell_cost = 0;

    if (op == NULL && caster != NULL) {
        op = caster;
    } else if (caster == NULL && op != NULL) {
        caster = op;
    } else if (op == NULL && caster == NULL) {
        LOG(BUG, "Both 'op' and 'caster' are NULL.");
        return 0;
    }

    if (!movement_direction_valid(caster, dir, true)) {
        return 0;
    }

    s = find_spell(type);

    if (s == NULL) {
        LOG(BUG, "Unknown spell: %d", type);
        return 0;
    }

    /* Get the base duration */
    duration = spells[type].bdur;

    /* Script NPCs can ALWAYS cast - even in no spell areas! */
    if (item == CAST_NPC) {
        /* If CAST_NPC, this usually comes from a script,
         * and caster is the NPC and op the target. */
        target = op;
        op = caster;
    } else {
        /* It looks like the only properties we ever care about from the casting
         * object (caster) is spell paths and level. */
        object *cast_op = op;
        MapSpace *msp;

        /* Caster has a map? Then we use caster */
        if (caster->map) {
            cast_op = caster;
        }

        /* No magic. */
        if (MAP_NOMAGIC(cast_op->map)) {
            draw_info(COLOR_WHITE, op, "Powerful countermagic cancels all spellcasting here!");
            return 0;
        }

        msp = GET_MAP_SPACE_PTR(cast_op->map, cast_op->x, cast_op->y);

        /* No harm spell and not town safe. */
        if ((MAP_NOHARM(cast_op->map) || (msp->extra_flags & MSP_EXTRA_NO_HARM)) &&
            !(MAP_NOHARM(cast_op->map) && (msp->extra_flags & MSP_EXTRA_NO_HARM)) &&
            !(spells[type].flags & SPELL_DESC_TOWN)) {
            draw_info(COLOR_WHITE, op, "Powerful countermagic cancels all harmful magic here!");
            return 0;
        }

        if (op->type == PLAYER) {
            /* Cancel player spells which are denied, but only real spells (not
             * potions, wands, etc). */
            if (item == CAST_NORMAL) {
                if (caster->path_denied & s->path) {
                    draw_info(COLOR_WHITE, op, "It is denied for you to cast that spell.");
                    return 0;
                }

                if (op->type != PLAYER || !CONTR(op)->tgm) {
                    if (op->stats.sp < SP_level_spellpoint_cost(caster, type, -1)) {
                        draw_info(COLOR_WHITE, op, "You don't have enough mana.");
                        return 0;
                    }
                }
            }
        }

        if (item == CAST_POTION) {
            /* If the potion casts a self spell, don't use the facing
             * direction. */
            if (spells[type].flags & SPELL_DESC_SELF) {
                target = op;
                dir = 0;
            }
        } else if (find_target_for_spell(op, &target, spells[type].flags) == 0) {
            draw_info_format(COLOR_WHITE,
                             op,
                             "You can't cast that spell on %s!",
                             target ? target->name : "yourself");
            return 0;
        }

        if (op->type == PLAYER && target == op && CONTR(op)->target_object != op) {
            draw_info(COLOR_WHITE, op, "You auto-target yourself with this spell!");
        }

        if (!ability && blocks_magic(op->map, op->x, op->y)) {
            if (op->type != PLAYER) {
                return 0;
            }

            if (caster == op) {
                draw_info(COLOR_WHITE, op, "Something blocks your spellcasting.");
            } else {
                char *name = object_get_name_s(caster, op);
                draw_info_format(COLOR_WHITE,
                                 op,
                                 "Something blocks the magic "
                                 "of your %s.",
                                 name);
                free(name);
            }

            return 0;
        }
    }

    /* A last sanity check: are caster and target *really* valid? */
    if (!OBJECT_ACTIVE(caster) || (target && !OBJECT_ACTIVE(target))) {
        return 0;
    }

    spell_actor_ref source_ref = spell_actor_capture(op);
    spell_actor_ref caster_ref = spell_actor_capture(caster);
    if (!spell_target_authorized(op, target, type) ||
        !spell_actor_current(source_ref) || !spell_actor_current(caster_ref)) {
        return 0;
    }

    /* Reject an over-bound area before map events, combat marking or costs. */
    int propagation_radius = -1;
    unsigned propagation_copies = 1;
    bool propagation_swarm = false;
    switch ((enum spellnrs)type) {
        case SP_ICESTORM:
        case SP_FIRESTORM:
        case SP_HOLYWORD:
            propagation_radius = (dir == 0 && spell_aim_target(op) == NULL ? duration / 2 : duration) + 1;
            break;
        case SP_DESTRUCTION:
            propagation_radius = MAX(SP_level_strength_adjust(caster, type), spells[type].bdur);
            break;
        case SP_RAIN_HEAL:
            propagation_radius = 1;
            break;
        case SP_BULLET:
        case SP_CAUSE_LIGHT:
        case SP_MAGIC_MISSILE:
        case SP_POISON_FOG:
        case SP_METEOR:
        case SP_ASTEROID:
            if (spellarch[type] != NULL && spellarch[type]->clone.other_arch != NULL) {
                propagation_radius = spells[type].bdur / 2 + 1;
            }
            break;
        case SP_METEOR_SWARM:
        case SP_FROST_NOVA:
        case SP_BULLET_SWARM:
        case SP_BULLET_STORM: {
            int child_type = type == SP_METEOR_SWARM ? SP_METEOR :
                type == SP_FROST_NOVA ? SP_ASTEROID : SP_BULLET;
            propagation_radius = spells[child_type].bdur / 2 + 1;
            propagation_copies = type == SP_BULLET_SWARM ? 5 : 3;
            propagation_swarm = true;
            break;
        }
        default:
            break;
    }
    if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref)) {
        return 0;
    }
    propagation_admission admission;
    if (!propagation_admission_begin(&admission, propagation_radius, propagation_copies,
                                      propagation_swarm)) {
        draw_info(COLOR_WHITE, op, "There is too much magic in motion to cast that spell.");
        return 0;
    }

    tag_t admitted_source = op->count, admitted_caster = caster->count;
    tag_t admitted_target = target != NULL ? target->count : 0;
    /* Trigger the map-wide spell event only after reserving capacity. */
    bool triggered_spell_event = op->map != NULL && op->map->events != NULL;
    if (triggered_spell_event) {
        int retval =
            trigger_map_event(MEVENT_SPELL_CAST, op->map, op, caster, NULL, stringarg, type);

        /* So the plugin's return value can affect the returned value. */
        if (retval) {
            propagation_admission_end(&admission);
            return retval - 1;
        }
    }
    if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref) ||
        !OBJECT_VALID(op, admitted_source) || !OBJECT_VALID(caster, admitted_caster) ||
        (target != NULL && !OBJECT_VALID(target, admitted_target))) {
        propagation_admission_end(&admission);
        return 0;
    }
    if (triggered_spell_event &&
        (!spell_target_authorized(op, target, type) || !spell_actor_current(caster_ref))) {
        propagation_admission_end(&admission);
        return 0;
    }
    propagation_admission_activate(&admission);

    if (caster->type == PLAYER &&
        ((spells[type].flags & SPELL_DESC_ENEMY) != 0 ||
         ((spells[type].flags & SPELL_DESC_DIRECTION) != 0 &&
          (spells[type].flags & SPELL_DESC_TOWN) == 0))) {
        player_mark_combat(CONTR(caster));
    }

    /* We need to calculate the spell point cost before the spell actually
     * does something, otherwise the following can happen (example):
     * Player has 7 mana left, kills a monster with magic bullet (which costs 7
     * mana) while standing right next to it, magic bullet kills the monster
     * before
     * we reach the return here, player levels up, cost of magic bullet
     * increases
     * from 7 to 8. So the function would return 8 instead of 7, resulting in
     * the
     * player's mana being -1. */
    if (item != CAST_NPC) {
        spell_cost = SP_level_spellpoint_cost(caster, type, -1);
    }

    switch ((enum spellnrs)type) {
        case SP_RESTORATION:
        case SP_CURE_CONFUSION:
        case SP_MINOR_HEAL:
        case SP_GREATER_HEAL:
        case SP_CURE_POISON:
        case SP_CURE_DISEASE:
            success = cast_heal(op, caster, SK_level(caster), target, type);
            break;

        case SP_REMOVE_DEPLETION:
            success = cast_remove_depletion(op, target);
            break;

        case SP_REMOVE_CURSE:
        case SP_REMOVE_DAMNATION:
            success = remove_curse(op, target, type, item);
            break;

        case SP_STRENGTH:
        case SP_PROT_COLD:
        case SP_PROT_FIRE:
        case SP_PROT_ELEC:
        case SP_PROT_POISON:
            success = cast_change_attr(op, caster, target, type);
            break;

        case SP_IDENTIFY:
            success = cast_identify(target, SK_level(caster), NULL, IDENTIFY_NORMAL);
            break;

            /* Spells after this use direction and not a target */
        case SP_ICESTORM:
        case SP_FIRESTORM:
        case SP_HOLYWORD:
            success = cast_cone(op, caster, dir, duration, type, spellarch[type]);
            break;

        case SP_PROBE:

            if (!dir) {
                examine(op, op, NULL);
                success = 1;
            } else {
                success = fire_arch_from_position(op,
                                                  caster,
                                                  op->x,
                                                  op->y,
                                                  dir,
                                                  spellarch[type],
                                                  type,
                                                  NULL);
            }

            break;

        case SP_BULLET:
        case SP_CAUSE_LIGHT:
        case SP_MAGIC_MISSILE:
            success = fire_arch_from_position(op,
                                              caster,
                                              op->x,
                                              op->y,
                                              dir,
                                              spellarch[type],
                                              type,
                                              target);
            break;

        case SP_WOR:
            success = cast_wor(op, caster);
            break;

        case SP_CREATE_FOOD:
            success = cast_create_food(op, caster, dir, stringarg);
            break;

        case SP_CHARGING:
            success = recharge(op);
            break;

        case SP_CONSECRATE:
            success = cast_consecrate(op);
            break;

        case SP_CAUSE_COLD:
        case SP_CAUSE_FLU:
        case SP_CAUSE_LEPROSY:
        case SP_CAUSE_SMALLPOX:
        case SP_CAUSE_PNEUMONIC_PLAGUE:
            success = cast_cause_disease(op, caster, dir, spellarch[type], type);
            break;

        case SP_FINGER_DEATH:
            success = finger_of_death(op, target);
            break;

        case SP_POISON_FOG:
        case SP_METEOR:
        case SP_ASTEROID:
            success =
                fire_arch_from_position(op, caster, op->x, op->y, dir, spellarch[type], type, NULL);
            break;

        case SP_METEOR_SWARM:
            success = fire_swarm(op, caster, dir, spellarch[type], SP_METEOR, 3, 0);
            break;

        case SP_FROST_NOVA:
            success = fire_swarm(op, caster, dir, spellarch[type], SP_ASTEROID, 3, 0);
            break;

        case SP_BULLET_SWARM:
            success = fire_swarm(op, caster, dir, spellarch[type], SP_BULLET, 5, 0);
            break;

        case SP_BULLET_STORM:
            success = fire_swarm(op, caster, dir, spellarch[type], SP_BULLET, 3, 0);
            break;

        case SP_DESTRUCTION:
            success = cast_destruction(op, caster, 5 + op->stats.Int);
            break;

        case SP_TRANSFORM_WEALTH:
            success = cast_transform_wealth(op);
            break;

        case SP_RAIN_HEAL:
        case SP_PARTY_HEAL:
            success = cast_heal_around(op, SK_level(caster), type);
            break;

        case SP_FROSTBOLT:
        case SP_FIREBOLT:
        case SP_LIGHTNING:
        case SP_FORKED_LIGHTNING:
        case SP_NEGABOLT:
            success = fire_bolt(op, caster, dir, type);
            break;

        default:
            LOG(BUG, "Invalid spell: %d", type);
            break;
    }

    propagation_admission_end(&admission);
    if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref)) {
        return 0;
    }
    play_sound_map(op->map, CMD_SOUND_EFFECT, spells[type].sound, op->x, op->y, 0, 0);

    if (item == CAST_NPC) {
        return success;
    }

    return success ? spell_cost : 0;
}

/**
 * Creates object new_op in direction dir or if that is blocked, beneath
 * the player (op).
 * @param op
 * Who is casting.
 * @param new_op
 * Object to insert.
 * @param dir
 * Direction to insert into. Can be 0.
 * @return
 * Direction that the object was actually placed in.
 */
int cast_create_obj(object *op, object *new_op, int dir) {
    mapstruct *mt;
    int xt, yt;

    xt = op->x + freearr_x[dir];
    yt = op->y + freearr_y[dir];

    if (!(mt = get_map_from_coord(op->map, &xt, &yt))) {
        return 0;
    }

    if (dir && blocked(op, mt, xt, yt, op->terrain_flag)) {
        draw_info(COLOR_WHITE, op, "Something is in the way.\nYou cast it at your feet.");
        dir = 0;
    }

    xt = op->x + freearr_x[dir];
    yt = op->y + freearr_y[dir];

    if (!(mt = get_map_from_coord(op->map, &xt, &yt))) {
        return 0;
    }

    new_op->x = xt;
    new_op->y = yt;
    new_op->map = mt;
    object_insert_map(new_op, mt, op, 0);
    return dir;
}

/**
 * Cast a bolt-like spell.
 * @param op
 * Who is casting the spell.
 * @param caster
 * What object is casting the spell (rod, ...).
 * @param dir
 * Firing direction.
 * @param type
 * Spell ID.
 * @retval 0 No bolt could be fired.
 * @retval 1 Bolt was fired (but may have been destroyed already).
 */
int fire_bolt(object *op, object *caster, int dir, int type) {
    object *tmp;
    spell_actor_ref source_ref = spell_actor_capture(op);
    spell_actor_ref caster_ref = spell_actor_capture(caster);
    object *aim = spell_aim_target(op);
    if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref)) {
        return 0;
    }

    if (!spellarch[type]) {
        return 0;
    }

    if (!dir && aim == NULL) {
        draw_info(COLOR_WHITE, op, "You can't fire that at yourself!");
        return 0;
    }

    tmp = arch_to_object(spellarch[type]);

    if (!tmp) {
        return 0;
    }

    int dam = SP_level_dam_adjust(caster, type, false);
    dam = MIN(dam, INT16_MAX);
    tmp->stats.dam = (int16_t)dam;
    tmp->last_sp = spells[type].bdur + SP_level_strength_adjust(caster, type);

    SET_FLAG(tmp, FLAG_NO_SAVE);
    tmp->direction = dir;
    tmp->x = op->x;
    tmp->y = op->y;

    object_owner_set(tmp, op);
    tmp->level = SK_level(caster);

    if (QUERY_FLAG(tmp, FLAG_IS_TURNABLE)) {
        SET_ANIMATION(tmp, (NUM_ANIMATIONS(tmp) / NUM_FACINGS(tmp)) * tmp->direction);
    }

    tmp = object_insert_map(tmp, op->map, op, 0);

    if (!tmp) {
        return 0;
    }

    projectile3d_launch(tmp, op, aim, dir);
    object_process(tmp);

    return 1;
}

/**
 * Fires an archetype.
 * @param op
 * Person firing the object.
 * @param caster
 * Object casting the spell.
 * @param x
 * X position where to fire the spell.
 * @param y
 * Y position where to fire the spell.
 * @param dir
 * Direction to fire in.
 * @param at
 * The archetype to fire.
 * @param type
 * Spell ID.
 * @return
 * 0 on failure, 1 on success.
 */
int fire_arch_from_position(object *op,
                            object *caster,
                            int16_t x,
                            int16_t y,
                            int dir,
                            struct archetype *at,
                            int type,
                            object *target) {
    object *tmp, *env;

    if (at == NULL) {
        return 0;
    }

    for (env = op; env->env != NULL; env = env->env) {}

    if (env->map == NULL) {
        return 0;
    }

    spatial_cell cell;
    if (!spatial_resolve(env->map, x, y, 0, &cell)) {
        return 0;
    }

    tmp = arch_to_object(at);

    if (tmp == NULL) {
        return 0;
    }

    tmp->stats.sp = type;
    int dam = SP_level_dam_adjust(caster, type, false);
    dam = MIN(dam, INT16_MAX);
    tmp->stats.dam = (int16_t)dam;
    tmp->stats.hp = spells[type].bdur + SP_level_strength_adjust(caster, type);
    SET_FLAG(tmp, FLAG_NO_SAVE);
    tmp->x = cell.x, tmp->y = cell.y;
    tmp->direction = dir;

    spell_actor_ref source_ref = spell_actor_capture(op);
    spell_actor_ref caster_ref = spell_actor_capture(caster);
    spell_actor_ref env_ref = spell_actor_capture(env);
    mapstruct *origin_map = env->map;
    tag_t origin_map_count = origin_map->count;
    int16_t origin_x = env->x, origin_y = env->y;
    object *source_env = op->env;
    mapstruct *source_map = op->map;
    int16_t source_x = op->x, source_y = op->y;
    object *observer = object_owner(op);
    if (observer == NULL) {
        observer = env;
    }
    spell_actor_ref observer_ref = spell_actor_capture(observer);
    if (target == NULL) {
        target = spell_aim_target(op);
        if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref) ||
            !spell_actor_current(env_ref) || !spell_actor_current(observer_ref)) {
            object_destroy(tmp);
            return 0;
        }
    }
    if (target != NULL && target != observer &&
        !(observer->type == PLAYER ? target_player_authorized(CONTR(observer), target, NULL) :
          perception_object_visible(observer, target))) {
        target = NULL;
    }
    if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref) ||
        !spell_actor_current(env_ref) || !spell_actor_current(observer_ref)) {
        object_destroy(tmp);
        return 0;
    }
    object *current_env = op;
    while (current_env->env != NULL) {
        current_env = current_env->env;
    }
    /* x/y belongs to the captured origin. A live actor may have teleported
     * during authorization, which must not rebase those coordinates silently. */
    if (current_env != env || env->map != origin_map || env->map->count != origin_map_count ||
        env->x != origin_x || env->y != origin_y || op->env != source_env ||
        op->map != source_map || op->x != source_x || op->y != source_y ||
        !spatial_resolve(env->map, x, y, 0, &cell)) {
        object_destroy(tmp);
        return 0;
    }
    tmp->x = cell.x;
    tmp->y = cell.y;
    if (target) {
        tmp->enemy = target;
        tmp->enemy_count = target->count;
    }

    if (object_owner(op) != NULL) {
        object_owner_copy(tmp, op);
    } else {
        object_owner_set(tmp, op);
    }

    tmp->level = SK_level(caster);

    if (QUERY_FLAG(tmp, FLAG_IS_TURNABLE)) {
        SET_ANIMATION(tmp, (NUM_ANIMATIONS(tmp) / NUM_FACINGS(tmp)) * dir);
    }

    /* Reserve explosion capacity while rejection still precedes casting costs. */
    tmp->map = cell.map;
    if ((tmp->other_arch != NULL || (op->type == SWARM_SPELL && op->propagation != NULL)) &&
        tmp->type != SWARM_SPELL &&
        !propagation_reserve_explosion_from(tmp, op, spells[type].bdur / 2)) {
        tmp->map = NULL;
        object_destroy(tmp);
        return 0;
    }

    if ((tmp = object_insert_map(tmp, cell.map, op, 0)) == NULL) {
        return 1;
    }

    projectile3d_launch(tmp, env, target, dir);
    object_process(tmp);

    return 1;
}

/**
 * Casts a cone spell.
 * @param op
 * Person firing the object.
 * @param caster
 * Object casting the spell.
 * @param dir
 * Direction to fire in.
 * @param strength
 * Strength of the spell.
 * @param spell_type
 * ID of the spell.
 * @param spell_arch
 * Spell's arch.
 * @retval 0 Couldn't cast.
 * @retval 1 Successful cast.
 */
int cast_cone(object *op,
              object *caster,
              int dir,
              int strength,
              int spell_type,
              struct archetype *spell_arch) {
    int dx = 0, dy = 0, dz = 0;
    spell_actor_ref source_ref = spell_actor_capture(op);
    spell_actor_ref caster_ref = spell_actor_capture(caster);
    object *target = (dir != 0 || op->type == PLAYER) ? spell_aim_target(op) : NULL;
    if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref)) {
        return 0;
    }
    if (dir != 0 || (op->type == PLAYER && target != NULL)) {
        dx = freearr_x[absdir(dir)];
        dy = freearr_y[absdir(dir)];
        int ox, oy, oz;
        if (target != NULL && spatial_offset(op->map, target->map, &ox, &oy, &oz)) {
            dx = target->x + ox - op->x;
            dy = target->y + oy - op->y;
            dz = oz;
        }
    } else {
        strength /= 2;
    }
    return propagation_cone(op, caster, spell_arch, strength,
                            MIN(SP_level_dam_adjust(caster, spell_type, false), INT16_MAX),
                            dx, dy, dz);
}

/**
 * Drops an object based on what is in the cone's "other_arch".
 * @param op
 * The object.
 */
void cone_drop(object *op) {
    object *new_ob = arch_to_object(op->other_arch);

    new_ob->x = op->x;
    new_ob->y = op->y;
    new_ob->stats.food = op->stats.hp;
    new_ob->level = op->level;
    object_owner_copy(new_ob, op);

    /* Track before insertion: movement callbacks can save/unload a member map. */
    propagation_track_drop(op, new_ob);
    object_insert_map(new_ob, op->map, op, INS_NO_MERGE);
}

/**
 * Causes an object to explode, eg, a firebullet, poison cloud ball, etc.
 * @param op
 * The object to explode.
 */
void explode_object(object *op) {
    HARD_ASSERT(op != NULL);

    play_sound_map(op->map, CMD_SOUND_EFFECT, "explosion.ogg", op->x, op->y, 0, 0);

    if (op->other_arch == NULL) {
        log_error("Object without other_arch: %s", object_get_str(op));
        object_remove(op, 0);
        object_destroy(op);
        return;
    }

    object *caster = object_owner(op);
    if (caster == NULL) {
        caster = op;
    }

    spell_actor_ref source_ref = spell_actor_capture(op);
    cast_cone(op, caster, 0, spells[op->stats.sp].bdur, op->stats.sp, op->other_arch);
    if (!spell_actor_current(source_ref)) {
        return;
    }

    OBJECTS_DESTROYED_BEGIN(op) {
        attack_hit_map(op, 0, false);
        if (!spell_actor_current(source_ref) || OBJECTS_DESTROYED(op)) {
            return;
        }
    }
    OBJECTS_DESTROYED_END();

    object_remove(op, 0);
    object_destroy(op);
}

/**
 * If we are here, the arch (spell) we check was able to move to this
 * place. wall() has failed, including reflection checking.
 *
 * Look for a target.
 * @param op
 * The spell object.
 */
void check_fired_arch(object *op) {
    HARD_ASSERT(op != NULL);

    if (!blocked(op, op->map, op->x, op->y, op->terrain_flag)) {
        return;
    }

    if (op->other_arch != NULL) {
        explode_object(op);
        return;
    }

    object *hitter = OWNER(op);
    hitter = HEAD(hitter);

    FOR_MAP_PREPARE(op->map, op->x, op->y, tmp) {
        tmp = HEAD(tmp);
        if (!IS_LIVE(tmp)) {
            continue;
        }

        if (hitter == tmp || is_friend_of(hitter, tmp)) {
            continue;
        }

        uint64_t reclamation = object_reclamation_epoch();
        OBJECTS_DESTROYED_BEGIN(op) {
            int dam = attack_hit_situational(tmp, op, op->stats.dam);
            if (!object_reclamation_is_current(reclamation) || OBJECTS_DESTROYED(op)) {
                return;
            }

            int64_t residual_damage = (int64_t)op->stats.dam - dam;
            op->stats.dam = (int16_t)MAX(residual_damage, INT16_MIN);
            if (op->stats.dam < 0) {
                object_remove(op, 0);
                object_destroy(op);
                return;
            }
        }
        OBJECTS_DESTROYED_END();
    }
    FOR_MAP_FINISH();
}

/**
 * Detect target for casting a spell.
 * @param op
 * Caster.
 * @param[out] target Will contain target for the spell we're casting.
 * @param flags
 * Spell flags.
 * @return
 * 1 if the object can cast the spell on the target, 0
 * otherwise.
 */
int find_target_for_spell(object *op, object **target, uint32_t flags) {
    object *tmp;

    /* Default target is nothing. */
    *target = NULL;

    /* We cast something on the map... No target */
    if (flags & SPELL_DESC_DIRECTION) {
        return 1;
    }

    /* A player has invoked this spell. */
    if (op->type == PLAYER) {
        /* Try to cast on self but only when really no friendly or enemy is set.
         * */
        if ((flags & SPELL_DESC_SELF) && !(flags & (SPELL_DESC_ENEMY | SPELL_DESC_FRIENDLY))) {
            /* Self... and no other tests */
            *target = op;
            return 1;
        }

        tmp = CONTR(op)->target_object;

        /* Let's check our target - we have one? friend or enemy? */
        if (!player_target_is_in_map_neighborhood(CONTR(op)) || tmp == CONTR(op)->ob) {
            /* Can we cast this on self? */
            if (flags & SPELL_DESC_SELF) {
                /* Right, we are target */
                *target = op;
                return 1;
            }
        } else {
            /* We have a target and it's not self */

            if (is_friend_of(op, tmp)) {
                if (flags & SPELL_DESC_FRIENDLY) {
                    *target = tmp;
                    return 1;
                }

                if (flags & SPELL_DESC_SELF) {
                    *target = op;
                    return 1;
                }

                /* Can't cast unfriendly spells on friendly creatures, but we
                 * set target
                 * so the message player gets is accurate. */
                if (flags & SPELL_DESC_ENEMY) {
                    *target = tmp;
                    return 0;
                }
            } else {
                if (flags & SPELL_DESC_ENEMY) {
                    *target = tmp;
                    return 1;
                }

                if (flags & SPELL_DESC_SELF) {
                    *target = op;
                    return 1;
                }
            }
        }
    } else {
        /* A monster or rune/firewall/etc */

        if ((flags & SPELL_DESC_SELF) && !(flags & (SPELL_DESC_ENEMY | SPELL_DESC_FRIENDLY))) {
            *target = op;
            return 1;
        } else if ((flags & SPELL_DESC_ENEMY) &&
                   object_reference_is_current(op->enemy, op->enemy_count)) {
            *target = op->enemy;
            return 1;
        } else {
            *target = op;
            return 1;
        }
    }

    /* Invalid target/spell or whatever */
    return 0;
}

/**
 * Returns adjusted damage based on the caster.
 * @param caster
 * Who is casting.
 * @param spell_type
 * Spell ID we're adjusting.
 * @param exact
 * Return exact damage, unadjusted by random percentage.
 * @return
 * Adjusted damage.
 */
int SP_level_dam_adjust(object *caster, int spell_type, bool exact) {
    HARD_ASSERT(caster != NULL);
    SOFT_ASSERT_RC(spell_type >= 0 && spell_type < NROFREALSPELLS,
                   0,
                   "Invalid spell ID: %d",
                   spell_type);

    int level = SK_level(caster);

    /* Sanity check */
    if (unlikely(level <= 0 || level > MAXLEVEL)) {
        log_error("Object %s has invalid level %d", object_get_str(caster), level);
        level = MAX(1, MIN(MAXLEVEL, level));
    }

    if (spells[spell_type].bdam == 0) {
        return 0;
    }

    double dam = spells[spell_type].bdam;
    dam *= LEVEL_DAMAGE(level);
    dam *= PATH_DMG_MULT(caster, find_spell(spell_type));

    if (caster->type == PLAYER) {
        dam += dam * spell_dam_bonus[caster->stats.Pow];
    }

    if (dam < 1.0) {
        dam = 1.0;
    }

    if (exact) {
        return (int)dam;
    }

    return rndm(dam * 0.8 + 0.5, dam);
}

/**
 * Adjust the strength of the spell based on level.
 * @param caster
 * Who is casting.
 * @param spell_type
 * Spell ID we're adjusting.
 * @return
 * Adjusted strength.
 */
int SP_level_strength_adjust(object *caster, int spell_type) {
    int level = SK_level(caster);
    int adj = (level);

    if (adj < 0) {
        adj = 0;
    }

    if (spells[spell_type].ldur) {
        adj /= spells[spell_type].ldur;
    } else {
        adj = 0;
    }

    return adj;
}

/**
 * Scales the spellpoint cost of a spell by it's increased effectiveness.
 * Some of the lower level spells become incredibly vicious at high
 * levels. Very cheap mass destruction. This function is intended to keep
 * the sp cost related to the effectiveness.
 * @param caster
 * What is casting the spell.
 * @param spell_type
 * Spell ID.
 * @param caster_level
 * Level of caster. If -1, will use SK_level() to
 * determine caster's level. Will also avoid affecting the cost with paths.
 * @return
 * Spell points cost.
 */
int SP_level_spellpoint_cost(object *caster, int spell_type, int caster_level) {
    spell_struct *s = find_spell(spell_type);
    int level = (caster_level == -1 ? SK_level(caster) : caster_level), sp;

    if (spells[spell_type].spl) {
        sp = (int)(spells[spell_type].sp *
                   (1.0 + (MAX(0, (float)(level) / (float)spells[spell_type].spl))));
    } else {
        sp = spells[spell_type].sp;
    }

    if (caster_level == -1) {
        sp = (int)((float)sp * (float)PATH_SP_MULT(caster, s));
    }

    return sp;
}

/**
 * The following routine creates a swarm of objects. It actually sets up
 * a specific swarm object, which then fires off all the parts of the
 * swarm.
 * @param op
 * Who is casting.
 * @param caster
 * What object is casting.
 * @param dir
 * Cast direction.
 * @param swarm_type
 * Archetype of the swarm.
 * @param spell_type
 * ID of the spell.
 * @param n
 * The number to be fired.
 * @param magic
 * Magic.
 */
int fire_swarm(object *op,
                object *caster,
                int dir,
                struct archetype *swarm_type,
                int spell_type,
                int n,
                int magic) {
    object *tmp = arch_get("swarm_spell");

    tmp->x = op->x;
    tmp->y = op->y;
    /* Needed so that if swarm elements kill, caster gets xp. */
    object_owner_set(tmp, op);
    /* Needed later, to get level dep. right.*/
    tmp->level = SK_level(caster);
    /* Needed later, see move_swarm_spell */
    tmp->stats.sp = spell_type;

    tmp->magic = magic;
    /* n in swarm */
    tmp->stats.hp = n;
    /* The archetype of the things to be fired */
    tmp->other_arch = swarm_type;
    tmp->direction = dir;

    spell_actor_ref source_ref = spell_actor_capture(op);
    spell_actor_ref caster_ref = spell_actor_capture(caster);
    object *target = spell_aim_target(op);
    if (!spell_actor_current(source_ref) || !spell_actor_current(caster_ref)) {
        object_destroy(tmp);
        return 0;
    }
    if (target != NULL) {
        tmp->enemy = target;
        tmp->enemy_count = target->count;
    }
    SET_FLAG(tmp, FLAG_NO_SAVE);
    tmp->map = op->map;
    if (!propagation_reserve_swarm(tmp, spells[spell_type].bdur / 2, (unsigned)n)) {
        tmp->map = NULL;
        object_destroy(tmp);
        return 0;
    }
    return object_insert_map(tmp, op->map, op, INS_NO_MERGE) != NULL;
}

/**
 * Punish player for failure in casting a spell by summoning a blast of
 * uncontrollable raw mana.
 * @param caster
 * The caster.
 * @param level
 * Level of the spell.
 */
void spell_failure_raw_mana(object *caster, int level) {
    object *tmp;
    tag_t count_ref;

    tmp = arch_get("raw_mana");
    count_ref = tmp->count;

    for (int i = 0; i <= SIZEOFFREE1; i++) {
        if (tmp == NULL) {
            tmp = arch_get("raw_mana");
        }

        tmp->weight_limit = count_ref;
        tmp->level = caster->level;
        tmp->stats.sp = i;
        tmp->stats.hp = MIN(10, 3 + level / 5);
        tmp->stats.maxhp = tmp->count;
        tmp->stats.dam = level;

        tmp->x = caster->x + freearr_x[i];
        tmp->y = caster->y + freearr_y[i];

        if (!object_insert_map(tmp, caster->map, caster, 0)) {
            continue;
        }

        tmp = NULL;
    }
}

/**
 * Punish player for failure in casting a spell.
 * @param caster
 * The caster.
 * @param level
 * Level of the spell.
 */
void spell_failure(object *caster, int level) {
    bool punished = false;

    if (level >= 15) {
        if (rndm_chance(MAX(1, (MAXLEVEL - level * 1.05) / 2))) {
            draw_info(COLOR_RED, caster, "The wild magic confuses you!");
            attack_perform_confusion(caster);
            punished = true;
        }

        if (rndm_chance(MAX(1, (MAXLEVEL - level * 1.10) / 3))) {
            draw_info(COLOR_RED, caster, "The wild magic paralyzes you!");
            attack_peform_paralyze(caster, level * 2);
            punished = true;
        }

        if (rndm_chance(MAX(1, (MAXLEVEL - level * 1.15) / 4))) {
            draw_info(COLOR_RED, caster, "The wild magic blinds you!");
            attack_perform_blind(caster, caster, level * 2);
            punished = true;
        }

        if (rndm_chance(MAX(1, (MAXLEVEL - level * 1.2) / 5))) {
            draw_info(COLOR_RED, caster, "You unleash an uncontrolled blast of raw mana!");
            spell_failure_raw_mana(caster, level * 2);
            punished = true;
        }
    }

    if (!punished) {
        draw_info(COLOR_RED, caster, "The wild magic drains your mana!");
        caster->stats.sp -= rndm(1, level) * 1.75;

        if (caster->stats.sp < 0) {
            caster->stats.sp = 0;
        }
    }
}

/**
 * Get a random spell from the spell list.
 *
 * @param level
 * Minimum level of the spell.
 * @param flags
 * @ref SPELL_USE_xxx "Spell flags" to check for.
 * @return
 * SP_NO_SPELL if no valid spell matches, ID of the spell otherwise.
 */
int spell_get_random(int level, int flags) {
    int spell_choices[NROFREALSPELLS];
    int num_spells = 0;

    /* Collect the list of spells we can choose from. */
    for (int i = 0; i < NROFREALSPELLS; i++) {
        if (level < spells[i].at->clone.level) {
            continue;
        }

        if (!(spells[i].spell_use & flags)) {
            continue;
        }

        spell_choices[num_spells++] = i;
    }

    if (num_spells == 0) {
        return SP_NO_SPELL;
    }

    /* Select a random spell from the list of choices. */
    return spell_choices[rndm(0, num_spells - 1)];
}
