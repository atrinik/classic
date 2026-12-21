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
 * Handles code used for @ref FOOD "food", @ref DRINK "drinks" and
 * @ref FLESH "flesh".
 *
 * Hunger is disabled, so food matters for its magic. Magical food and
 * drink put a timed @ref FORCE "force" on the eater, with stat, combat,
 * speed, protection, attack and sight effects. Eating the same kind of
 * food again refreshes that force rather than stacking a second one,
 * unless the earlier meal was more strongly enchanted. Good food never
 * replaces the effect of cursed food of the same kind.
 *
 * Attack values on food mean different things by attack type:
 * - Confusion, blindness, slowness, paralysis and drain afflict the eater
 *   (ale makes you dizzy).
 * - Other attack types are added to the eater's own attacks for the
 *   duration, unless the food is cursed or damned.
 * - Cursed or damned food with a poison attack poisons the eater.
 *
 * Positive poison, confusion, blindness and slowness protection on food
 * that is not cursed or damned cures that condition, then wards against it
 * for the duration.
 *
 * The food's magic is its enchantment (+1 to +3, or -1 to -3 when cursed
 * or damned). Its level and enchantment set how long the effect lasts.
 */

#include <global.h>
#include <server_main.h>
#include <server.h>
#include <server_item.h>
#include <initialization.h>
#include <arch.h>
#include <attack.h>
#include <player.h>
#include <object.h>
#include <object_methods.h>
#include <artifact.h>
#include <player_status.h>
#include <spells.h>
#include <food.h>

#include "common/process_treasure.h"

/** Maximum allowed food value. */
#define FOOD_MAX 999

/**
 * Chance for generated food to turn into artifacts - 1/x.
 */
#define FOOD_CHANCE_ARTIFACT 12

/**
 * Chance for generated food to become cursed - 1/x.
 */
#define FOOD_CHANCE_CURSED 25

/**
 * Chance for cursed food to be damned instead, once the difficulty is at
 * least @ref FOOD_DAMNED_MIN_DIFFICULTY - 1/x.
 */
#define FOOD_CHANCE_DAMNED 3

/**
 * Chance to curse a unique attribute.
 */
#define FOOD_CHANCE_CURSE_ATTR 4

/** Most confusion hits one meal can stack on the eater. */
#define FOOD_CONFUSION_HITS_MAX 6

/** Most slowness hits one meal can stack on the eater. */
#define FOOD_SLOW_HITS_MAX 5

/** Most stats one meal can drain. */
#define FOOD_DRAIN_MAX 3

/** Attack types that afflict the eater instead of buffing their attacks. */
static const int food_affliction_attacks[] = {
    ATNR_CONFUSION,
    ATNR_BLIND,
    ATNR_SLOW,
    ATNR_PARALYZE,
    ATNR_DRAIN,
};

/** Flags a good food effect may grant for its duration. */
static const int food_effect_flags[] = {
    FLAG_SEE_INVISIBLE,
    FLAG_XRAYS,
    FLAG_SEE_IN_DARK,
    FLAG_STEALTH,
};

/**
 * Check whether food is cursed or damned.
 *
 * @param food
 * The food.
 * @return
 * Whether eating it reverses its good effects.
 */
static bool food_is_bad(const object *food) {
    return QUERY_FLAG(food, FLAG_CURSED) || QUERY_FLAG(food, FLAG_DAMNED);
}

/**
 * Multiplier for the reversed effects of cursed or damned food.
 *
 * @param food
 * The food.
 * @return
 * 3 for damned, 2 for cursed, 1 otherwise.
 */
static int food_curse_multiplier(const object *food) {
    if (QUERY_FLAG(food, FLAG_DAMNED)) {
        return 3;
    }

    if (QUERY_FLAG(food, FLAG_CURSED)) {
        return 2;
    }

    return 1;
}

/**
 * Check whether an attack type on food afflicts the eater.
 *
 * @param atnr
 * Attack type.
 * @param bad
 * Whether the food is cursed or damned.
 * @return
 * True for conditions such as confusion; poison only for bad food.
 */
static bool food_attack_afflicts(int atnr, bool bad) {
    if (atnr == ATNR_POISON) {
        return bad;
    }

    for (size_t i = 0; i < arraysize(food_affliction_attacks); i++) {
        if (food_affliction_attacks[i] == atnr) {
            return true;
        }
    }

    return false;
}

/**
 * Calculate the largest enchantment food generated at a difficulty can
 * roll.
 *
 * @param difficulty
 * Treasure difficulty.
 * @return
 * 1 below difficulty 25, 2 below 50, otherwise @ref FOOD_MAGIC_MAX.
 */
int food_magic_limit(int difficulty) {
    int limit = 1 + MAX(0, difficulty) / FOOD_MAGIC_DIFFICULTY_STEP;
    return MIN(limit, FOOD_MAGIC_MAX);
}

/**
 * Calculate how long a food effect lasts.
 *
 * Higher level food lasts longer, and every point of enchantment adds a
 * quarter to the duration. The reversed effects of cursed or damned food
 * linger twice as long. No effect lasts longer than
 * @ref FOOD_EFFECT_MAX_SECONDS.
 *
 * @param food
 * The food.
 * @return
 * Duration in seconds.
 */
int food_effect_seconds(const object *food) {
    HARD_ASSERT(food != NULL);

    int seconds = FOOD_EFFECT_BASE_SECONDS + MAX(0, food->level) * FOOD_EFFECT_SECONDS_PER_LEVEL;
    seconds = seconds * (4 + ABS(food->magic)) / 4;

    if (food_is_bad(food)) {
        seconds *= 2;
    }

    return MIN(seconds, FOOD_EFFECT_MAX_SECONDS);
}

/**
 * Calculate the value one effect of food has once its curse and
 * enchantment are taken into account.
 *
 * Good food adds its enchantment to positive values, scaled by @p step.
 * Cursed or damned food turns every value negative, multiplies it by the
 * curse multiplier and deepens it by the enchantment.
 *
 * @param food
 * The food.
 * @param value
 * Authored value.
 * @param step
 * How much one point of enchantment is worth for this value.
 * @return
 * The effect's value.
 */
static int food_effect_value(const object *food, int value, int step) {
    if (value == 0) {
        return 0;
    }

    if (food_is_bad(food)) {
        return -ABS(value) * food_curse_multiplier(food) - ABS(food->magic) * step;
    }

    if (value > 0) {
        return MAX(0, value + food->magic * step);
    }

    return value;
}

/**
 * Get the name that identifies a kind of food for its effect.
 *
 * @param food
 * The food.
 * @return
 * Its title, else its artifact name, else its archetype name.
 */
static const char *food_effect_key(const object *food) {
    if (food->title != NULL) {
        return food->title;
    }

    if (food->artifact != NULL) {
        return food->artifact;
    }

    return food->arch != NULL ? food->arch->name : NULL;
}

/**
 * Find the force left by an earlier meal of the same kind of food.
 *
 * The force must also match the food's curse state (good, cursed or
 * damned), so good food never washes away the effect of cursed food of the
 * same kind, nor cursed food that of damned food.
 *
 * @param who
 * The eater.
 * @param food
 * The food.
 * @return
 * The force, or NULL.
 */
static object *food_find_effect(object *who, const object *food) {
    const char *key = food_effect_key(food);
    int curse = food_curse_multiplier(food) - 1;

    for (object *tmp = who->inv; tmp != NULL; tmp = tmp->below) {
        if (tmp->type != FORCE || tmp->name == NULL || strcmp(tmp->name, FOOD_EFFECT_NAME) != 0) {
            continue;
        }

        if (tmp->last_heal != curse) {
            continue;
        }

        if (tmp->title == key ||
            (tmp->title != NULL && key != NULL && strcmp(tmp->title, key) == 0)) {
            return tmp;
        }
    }

    return NULL;
}

/**
 * Fill a force with the timed effects of food.
 *
 * @param force
 * The force.
 * @param food
 * The food.
 * @return
 * Whether the food has any timed effect.
 */
static bool food_fill_force(object *force, const object *food) {
    bool bad = food_is_bad(food);
    bool any = false;

    for (int i = 0; i < NUM_STATS; i++) {
        int value = food_effect_value(food, get_attr_value(&food->stats, i), 1);
        set_attr_value(&force->stats, i, (int8_t)MIN(INT8_MAX, MAX(INT8_MIN, value)));
        any |= value != 0;
    }

    for (int i = 0; i < NROFATTACKS; i++) {
        int value = food_effect_value(food, food->protection[i], FOOD_MAGIC_PERCENT_STEP);
        force->protection[i] = (int8_t)MIN(100, MAX(-100, value));
        any |= value != 0;

        force->attack[i] = 0;
        if (!bad && food->attack[i] != 0 && !food_attack_afflicts(i, bad)) {
            value = food_effect_value(food, food->attack[i], FOOD_MAGIC_PERCENT_STEP);
            force->attack[i] = (uint8_t)MIN(100, MAX(0, value));
            any |= force->attack[i] != 0;
        }
    }

    force->stats.wc = food_effect_value(food, food->stats.wc, 1);
    force->stats.dam = food_effect_value(food, food->stats.dam, 1);
    force->stats.ac = food_effect_value(food, food->stats.ac, 1);
    force->stats.maxhp = food_effect_value(food, food->stats.maxhp, 5);
    force->stats.maxsp = food_effect_value(food, food->stats.maxsp, 2);
    any |= force->stats.wc != 0 || force->stats.dam != 0 || force->stats.ac != 0 ||
           force->stats.maxhp != 0 || force->stats.maxsp != 0;

    /* Speed is strong, so enchantment only adds half a step per point and
     * curses never multiply it. */
    if (food->stats.exp > 0 && !bad) {
        force->stats.exp = food->stats.exp + MAX(0, food->magic) / 2;
    } else if (food->stats.exp != 0) {
        force->stats.exp = -ABS(food->stats.exp);
    }
    any |= force->stats.exp != 0;

    if (!bad) {
        for (size_t i = 0; i < arraysize(food_effect_flags); i++) {
            if (QUERY_FLAG(food, food_effect_flags[i])) {
                SET_FLAG(force, food_effect_flags[i]);
                any = true;
            }
        }
    }

    return any;
}

/**
 * Create a food force to include buff/debuff effects of stats and
 * protections to the player.
 *
 * @param who
 * The player object.
 * @param food
 * The food.
 */
static void food_create_force(object *who, object *food) {
    HARD_ASSERT(who != NULL);
    HARD_ASSERT(food != NULL);

    object *force = arch_get("force");
    if (!food_fill_force(force, food)) {
        object_destroy(force);
        return;
    }

    int seconds = food_effect_seconds(food);

    /* A stronger earlier meal of the same kind keeps its effect, and only
     * lasts longer if this meal would have. */
    object *old = food_find_effect(who, food);
    if (old != NULL && ABS(old->last_eat) > ABS(food->magic)) {
        object_destroy(force);
        if (old->stats.food < seconds) {
            old->stats.food = seconds;
            esrv_update_item(UPD_EXTRA, old);
        }

        draw_info(COLOR_WHITE, who, "The effect of your earlier, stronger meal lingers.");
        return;
    }

    FREE_AND_COPY_HASH(force->name, FOOD_EFFECT_NAME);
    const char *key = food_effect_key(food);
    if (key != NULL) {
        FREE_AND_COPY_HASH(force->title, key);
    }

    /* Remember the enchantment and curse state, to compare and match
     * later meals of the same kind. */
    force->last_eat = food->magic;
    force->last_heal = food_curse_multiplier(food) - 1;

    /* Tick once a second, counting down the effect's duration. */
    force->speed = 1.0 / MAX_TICKS;
    force->speed_left = -1.0;
    force->stats.food = old != NULL ? MAX(seconds, old->stats.food) : seconds;

    SET_FLAG(force, FLAG_APPLIED);
    SET_FLAG(force, FLAG_IS_USED_UP);
    if (!player_status_set_from_source(force, food, "food")) {
        log_error("Failed to publish food status for %s", object_get_str(food));
        object_destroy(force);
        return;
    }

    if (old != NULL) {
        object_remove(old, 0);
        object_destroy(old);
        draw_info(COLOR_WHITE, who, "The effect of your earlier meal is renewed.");
    }

    force = object_insert_into(force, who, 0);
    SOFT_ASSERT(force != NULL,
                "Failed to insert force from food %s into %s.",
                object_get_str(food),
                object_get_str(who));

    if (food_is_bad(food)) {
        draw_info(COLOR_WHITE, who, "A foul magic takes hold of you!");
    } else {
        draw_info(COLOR_WHITE, who, "You feel the food's magic course through you.");
    }
}

/**
 * Remove every object of an archetype from the eater.
 *
 * @param who
 * The eater.
 * @param name
 * Archetype name.
 * @return
 * Whether anything was removed.
 */
static bool food_remove_condition(object *who, const char *name) {
    archetype_t *at = arch_find(name);
    if (at == NULL) {
        return false;
    }

    bool removed = false;
    object *next;
    for (object *tmp = who->inv; tmp != NULL; tmp = next) {
        next = tmp->below;
        if (tmp->arch == at) {
            object_remove(tmp, 0);
            object_destroy(tmp);
            removed = true;
        }
    }

    return removed;
}

/**
 * Cure the conditions that good food protects against.
 *
 * @param who
 * The eater.
 * @param food
 * The food.
 */
static void food_cure(object *who, object *food) {
    if (food_is_bad(food)) {
        return;
    }

    if (food->protection[ATNR_POISON] > 0 &&
        object_find_arch(who, arch_find("poisoning")) != NULL) {
        cast_heal(who, who, MAX(1, food->level), who, SP_CURE_POISON);
    }

    if (food->protection[ATNR_CONFUSION] > 0 &&
        object_find_arch(who, arch_find("confusion")) != NULL) {
        cast_heal(who, who, MAX(1, food->level), who, SP_CURE_CONFUSION);
    }

    if (food->protection[ATNR_BLIND] > 0 && food_remove_condition(who, "blindness")) {
        draw_info(COLOR_WHITE, who, "Your vision clears.");
    }

    if (food->protection[ATNR_SLOW] > 0 && food_remove_condition(who, "slowness")) {
        draw_info(COLOR_WHITE, who, "The world slows back down to normal.");
    }
}

/**
 * Afflict the eater with the conditions carried by food.
 *
 * Each 10 points of the food's attack value adds to the condition. Cursed
 * and damned food multiplies the value and deepens it by its enchantment.
 *
 * @param who
 * The eater.
 * @param food
 * The food.
 */
static void food_afflict(object *who, object *food) {
    bool bad = food_is_bad(food);

    for (int atnr = 0; atnr < NROFATTACKS; atnr++) {
        if (food->attack[atnr] == 0 || !food_attack_afflicts(atnr, bad)) {
            continue;
        }

        int value = food->attack[atnr];
        if (bad) {
            value =
                value * food_curse_multiplier(food) + ABS(food->magic) * FOOD_MAGIC_PERCENT_STEP;
        }

        int strength = MAX(1, value / 10);
        bool immune = who->protection[atnr] >= 100;

        switch (atnr) {
            case ATNR_CONFUSION:
                for (int i = 0; i < MIN(strength, FOOD_CONFUSION_HITS_MAX); i++) {
                    attack_perform_confusion(who);
                }

                if (!immune) {
                    draw_info(COLOR_WHITE, who, "Your head starts to spin!");
                }

                break;

            case ATNR_BLIND:
                attack_perform_blind(who, who, strength);
                if (!immune) {
                    draw_info(COLOR_WHITE, who, "Your vision blurs!");
                }

                break;

            case ATNR_SLOW:
                for (int i = 0; i < MIN(strength, FOOD_SLOW_HITS_MAX); i++) {
                    attack_perform_slow(who);
                }

                break;

            case ATNR_PARALYZE:
                attack_peform_paralyze(who, strength);
                if (!immune) {
                    draw_info(COLOR_WHITE, who, "Your muscles seize up!");
                }

                break;

            case ATNR_DRAIN: {
                /* Each drain is resisted with a chance of the drain protection. */
                int drains = MIN(MAX(1, value / 25), FOOD_DRAIN_MAX);
                for (int i = 0; i < drains; i++) {
                    if (rndm(1, 100) > who->protection[ATNR_DRAIN]) {
                        drain_stat(who);
                    }
                }

                break;
            }

            case ATNR_POISON:
                attack_perform_poison(who, food, MAX(1, value / 5));
                break;

            default:
                break;
        }
    }
}

/**
 * Check whether food does anything beyond filling the stomach.
 *
 * @param food
 * The food.
 * @return
 * Whether it is magical, cursed or damned, or carries any effect.
 */
static bool food_is_special(const object *food) {
    if (food->title != NULL || food->artifact != NULL || food_is_bad(food) || food->magic != 0 ||
        food->stats.hp != 0 || food->stats.sp != 0 || food->stats.exp != 0 || food->stats.wc != 0 ||
        food->stats.dam != 0 || food->stats.ac != 0 || food->stats.maxhp != 0 ||
        food->stats.maxsp != 0) {
        return true;
    }

    for (int i = 0; i < NUM_STATS; i++) {
        if (get_attr_value(&food->stats, i) != 0) {
            return true;
        }
    }

    for (int i = 0; i < NROFATTACKS; i++) {
        if (food->protection[i] != 0 || food->attack[i] != 0) {
            return true;
        }
    }

    for (size_t i = 0; i < arraysize(food_effect_flags); i++) {
        if (QUERY_FLAG(food, food_effect_flags[i])) {
            return true;
        }
    }

    return false;
}

/**
 * The food gives specials, like +/- hp or sp, protections and stats.
 *
 * Food can be good or bad (good effect or bad effect), and cursed or
 * not. If food is "good" (for example, Str +1 and Dex +1), then it puts
 * those effects as force in the player for some time.
 *
 * If good food is cursed, all positive values are turned to negative
 * values.
 *
 * If bad food (Str -1, Dex -1) is uncursed, it gives just those values.
 *
 * If bad food is cursed, all negative values are doubled (tripled when
 * damned).
 *
 * @param who
 * Object eating the food.
 * @param food
 * The food object.
 */
static void food_eat_special(object *who, object *food) {
    HARD_ASSERT(who != NULL);
    HARD_ASSERT(food != NULL);

    food_cure(who, food);
    food_create_force(who, food);

    int scale = 4 + ABS(food->magic);

    /* Check for HP change */
    if (food->stats.hp) {
        if (food_is_bad(food)) {
            int tmp = -ABS(food->stats.hp) * food_curse_multiplier(food) * scale / 4;

            player_set_killer(CONTR(who), food->name);
            who->stats.hp += tmp;

            draw_info(COLOR_WHITE, who, "Eck!... that was rotten food!");
        } else if (food->stats.hp > 0) {
            draw_info(COLOR_WHITE, who, "You begin to feel better.");
            who->stats.hp += food->stats.hp * scale / 4;
            if (who->stats.hp > who->stats.maxhp) {
                who->stats.hp = who->stats.maxhp;
            }
        } else {
            /* Food that is bad by nature hurts as written. */
            player_set_killer(CONTR(who), food->name);
            who->stats.hp += food->stats.hp;
            draw_info(COLOR_WHITE, who, "That did not agree with you.");
        }
    }

    /* Check for SP change */
    if (food->stats.sp) {
        if (food_is_bad(food)) {
            int tmp = -ABS(food->stats.sp) * food_curse_multiplier(food) * scale / 4;

            draw_info(COLOR_WHITE, who, "Your mana is drained!");
            who->stats.sp += tmp;
            if (who->stats.sp < 0) {
                who->stats.sp = 0;
            }
        } else if (food->stats.sp > 0) {
            draw_info(COLOR_WHITE, who, "You feel a rush of magical energy!");
            who->stats.sp += food->stats.sp * scale / 4;
            if (who->stats.sp > who->stats.maxsp) {
                who->stats.sp = who->stats.maxsp;
            }
        } else {
            draw_info(COLOR_WHITE, who, "Your mana is drained!");
            who->stats.sp = MAX(0, who->stats.sp + food->stats.sp);
        }
    }

    food_afflict(who, food);
}

/** @copydoc object_methods_t::apply_func */
static int apply_func(object *op, object *applier, int aflags) {
    HARD_ASSERT(op != NULL);
    HARD_ASSERT(applier != NULL);

    if (applier->type != PLAYER) {
        return OBJECT_METHOD_UNHANDLED;
    }

    /* Hunger is disabled, so the stomach never empties: a full stomach
     * must not stop anyone from eating. */
    if (!food_is_bad(op)) {
        int capacity_remaining = FOOD_MAX - applier->stats.food;
        if (op->type == DRINK) {
            draw_info_format(COLOR_WHITE, applier, "Ahhh... that %s tasted good.", op->name);
        } else {
            draw_info_format(COLOR_WHITE,
                             applier,
                             "The %s tasted %s",
                             op->name,
                             op->type == FLESH ? "terrible!" : "good.");
        }

        applier->stats.food = MAX(0, MIN(FOOD_MAX, applier->stats.food + ABS(op->stats.food)));
        metrics_add(&CONTR(applier)->metrics,
                    METRIC_CHARACTER_FOOD_POINTS_CONSUMED,
                    MAX(0, op->stats.food));

        /* Heal for a bit */
        applier->stats.hp += MAX(0, MIN(capacity_remaining, op->stats.food)) / 50;
        if (applier->stats.hp > applier->stats.maxhp) {
            applier->stats.hp = applier->stats.maxhp;
        }
    } else {
        draw_info_format(COLOR_WHITE, applier, "The %s tasted terrible!", op->name);
        applier->stats.food = MAX(0, MIN(FOOD_MAX, applier->stats.food - ABS(op->stats.food)));
    }

    metrics_add(&CONTR(applier)->metrics, METRIC_CHARACTER_FOOD_ITEMS_CONSUMED, 1);
    if (op->arch != NULL) {
        char id[METRICS_UNIQUE_ID_MAX + 1];
        if (metrics_format_content_id(VS(id), "archetype", op->arch->name)) {
            metrics_mark_unique(&CONTR(applier)->metrics,
                                METRIC_COLLECTION_CHARACTER_FOOD_ARCHETYPES_USED,
                                id);
        }
    }

    if (food_is_special(op)) {
        /* Eating magical food reveals what it is, as drinking a potion
         * does. */
        if ((op->title != NULL || op->artifact != NULL || op->magic != 0 || food_is_bad(op)) &&
            !QUERY_FLAG(op, FLAG_IDENTIFIED) && need_identify(op)) {
            identify(op);
        }

        food_eat_special(applier, op);
    }

    decrease_ob(op);
    return OBJECT_METHOD_OK;
}

/**
 * Give cursed food a condition that afflicts its eater.
 *
 * Drinks make the eater confused; other food picks a random condition.
 *
 * @param op
 * The food.
 */
static void food_curse_affliction(object *op) {
    static const int food_curse_attacks[] = {
        ATNR_POISON,
        ATNR_CONFUSION,
        ATNR_BLIND,
        ATNR_SLOW,
        ATNR_PARALYZE,
    };

    int atnr = ATNR_CONFUSION;
    if (op->type != DRINK) {
        atnr = food_curse_attacks[rndm(0, arraysize(food_curse_attacks) - 1)];
    }

    op->attack[atnr] = (uint8_t)rndm(10, 30);
}

/** @copydoc object_methods_t::process_treasure_func */
static int process_treasure_func(object *op,
                                 object **ret,
                                 int difficulty,
                                 treasure_affinity_t *affinity,
                                 int flags) {
    HARD_ASSERT(op != NULL);
    HARD_ASSERT(difficulty > 0);

    /* Avoid processing if the item is already special. */
    if (process_treasure_is_special(op)) {
        return OBJECT_METHOD_UNHANDLED;
    }

    int limit = food_magic_limit(difficulty);
    bool special = false;

    if (rndm_chance(FOOD_CHANCE_ARTIFACT) && artifact_generate(op, difficulty, affinity)) {
        special = true;

        /* Food that became an artifact rolls an enchantment, better at
         * higher difficulties. */
        if (op->title != NULL) {
            SET_FLAG(op, FLAG_IS_MAGICAL);
            if (op->magic == 0) {
                op->magic = rndm(0, limit);
            }
        }
    }

    /* Chance for the food to become cursed. */
    if (!(flags & GT_ONLY_GOOD) && rndm_chance(FOOD_CHANCE_CURSED)) {
        special = true;

        /* Food from strong monsters can be damned instead: its curses are
         * worse and its enchantment is the lowest it can roll. */
        bool damned = difficulty >= FOOD_DAMNED_MIN_DIFFICULTY && rndm_chance(FOOD_CHANCE_DAMNED);
        if (damned) {
            SET_FLAG(op, FLAG_DAMNED);
            SET_FLAG(op, FLAG_PERM_DAMNED);
            op->magic = -limit;
        } else {
            SET_FLAG(op, FLAG_CURSED);
            SET_FLAG(op, FLAG_PERM_CURSED);
            op->magic = -rndm(1, limit);
        }

        int curses = 0;

        if (rndm_chance(FOOD_CHANCE_CURSE_ATTR)) {
            op->stats.food = -((rndm(50, FOOD_MAX) / 10 + 0.5) * 10);
            curses++;
        } else {
            op->stats.food = -op->stats.food;
        }

        if (rndm_chance(FOOD_CHANCE_CURSE_ATTR)) {
            op->stats.hp = -(rndm(1, 5) * difficulty);
            curses++;
        }

        if (rndm_chance(FOOD_CHANCE_CURSE_ATTR)) {
            op->stats.sp = -(rndm(1, 5) * difficulty);
            curses++;
        }

        if (rndm_chance(FOOD_CHANCE_CURSE_ATTR)) {
            food_curse_affliction(op);
            curses++;
        }

        for (int i = 0; i < NUM_STATS; i++) {
            if (!rndm_chance(FOOD_CHANCE_CURSE_ATTR)) {
                break;
            }

            set_attr_value(&op->stats, i, -rndm(1, 5));
            curses++;
        }

        for (int i = 0; i < NROFATTACKS; i++) {
            if (!rndm_chance(FOOD_CHANCE_CURSE_ATTR)) {
                break;
            }

            op->protection[i] = -rndm(5, 30);
            curses++;
        }

        if (op->title == NULL) {
            if (curses >= 10) {
                op->title = add_refcount(shstr_cons.of_vile_poison);
            } else if (curses >= 5) {
                op->title = add_refcount(shstr_cons.of_hideous_poison);
            } else {
                op->title = add_refcount(shstr_cons.of_poison);
            }
        }
    }

    /* Enchanted food is worth more; a curse rolled above voids that. */
    if (!food_is_bad(op) && op->magic > 0) {
        op->value += op->value * op->magic / 2;
    }

    /* Only magical food gets a level: plain food keeps stacking. The level
     * is up to 20 below or 15 above the difficulty, as for potions. */
    if (special) {
        int level = difficulty - 20 + rndm(0, 35);
        op->level = MIN(MAX(level, 1), MAXLEVEL);
    }

    return OBJECT_METHOD_OK;
}

/**
 * Initialize the food type object methods.
 */
OBJECT_TYPE_INIT_DEFINE(food) {
    OBJECT_METHODS(FOOD)->apply_func = apply_func;
    OBJECT_METHODS(FOOD)->process_treasure_func = process_treasure_func;
    OBJECT_METHODS(FOOD)->override_treasure_processing = true;
}
