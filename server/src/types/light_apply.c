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
 * Handles code related to @ref LIGHT_APPLY "applyable lights".
 *
 * @author Zoey Rose
 */

#include <global.h>
#include <server_main.h>
#include <server_item.h>
#include <server.h>
#include <light.h>
#include <arch.h>
#include <object_methods.h>
#include <toolkit/light_profile.h>

/**
 * Get the strength a light glows with while lit.
 *
 * The light's magic bonus ("+N") raises its authored strength by N, up to the
 * strongest light profile, and a curse dims it, but never to nothing.
 * Darkness sources and lights already at or beyond those bounds keep their
 * authored strength.
 * @param op
 * The light.
 * @return
 * Glow radius to use while lit.
 */
static int8_t light_apply_lit_glow(const object *op) {
    int glow = op->last_sp;

    if (glow > 0 && op->magic > 0 && glow < LIGHT_PROFILE_SOURCE_MAX) {
        glow = MIN(glow + op->magic, LIGHT_PROFILE_SOURCE_MAX);
    } else if (glow > 1 && op->magic < 0) {
        glow = MAX(glow + op->magic, 1);
    }

    return (int8_t)glow;
}

/** @copydoc object_methods_t::apply_func */
static int apply_func(object *op, object *applier, int aflags) {
    HARD_ASSERT(op != NULL);
    HARD_ASSERT(applier != NULL);

    char *name = object_get_name_s(op, applier);

    if (op->glow_radius != 0 && op->env != NULL && op->env->type == PLAYER &&
        !QUERY_FLAG(op, FLAG_APPLIED)) {
        /* The object is lit and in player's inventory but it's not yet applied,
         * so we just fall through and let the player equip the object. */
    } else if (op->glow_radius != 0) {
        op = object_stack_get_reinsert(op, 1);

        draw_info_format(COLOR_WHITE, applier, "You extinguish the %s.", name);

        CLEAR_FLAG(op, FLAG_CHANGING);

        if (op->other_arch && op->other_arch->clone.sub_type & 1) {
            op->animation_id = op->other_arch->clone.animation_id;
            esrv_update_item(UPD_FACE | UPD_ANIM, op);
        } else {
            CLEAR_FLAG(op, FLAG_ANIMATE);
            esrv_update_item(UPD_FACE | UPD_ANIMSPEED, op);
        }

        if (op->map != NULL) {
            adjust_light_source_color(op->map, op->x, op->y, op->glow_radius, op->light_color, -1);
            object_update(op, UP_OBJ_FACE);
        }

        op->glow_radius = 0;

        /* It's not applied, nothing else to do. */
        if (!QUERY_FLAG(op, FLAG_APPLIED)) {
            free(name);
            return OBJECT_METHOD_OK;
        }
    } else if (op->last_sp != 0) {
        if (op->last_eat != 0 && op->stats.food <= 0) {
            draw_info_format(COLOR_WHITE, applier, "The %s is empty and needs a refill.", name);
            free(name);
            /* One that burned out in the player's hand can still be put away. */
            if (QUERY_FLAG(op, FLAG_APPLIED) && op->env != NULL && op->env->type == PLAYER) {
                return object_apply_item(op, applier, aflags);
            }
            return OBJECT_METHOD_OK;
        }

        op = object_stack_get_reinsert(op, 1);

        draw_info_format(COLOR_WHITE, applier, "You light the %s.", name);

        /* Light source that burns out... */
        if (op->last_eat != 0) {
            SET_FLAG(op, FLAG_CHANGING);
        }

        if (op->anim_speed != 0) {
            SET_FLAG(op, FLAG_ANIMATE);
            op->animation_id = op->arch->clone.animation_id;
            esrv_update_item(UPD_FACE | UPD_ANIM | UPD_ANIMSPEED, op);
        }

        if (op->map != NULL) {
            light_source_prepare_change();
        }
        op->glow_radius = light_apply_lit_glow(op);

        if (op->map != NULL) {
            adjust_light_source_color(op->map, op->x, op->y, op->glow_radius, op->light_color, 1);
            object_update(op, UP_OBJ_FACE);
        }

        /* It's already applied, nothing else to do. */
        if (QUERY_FLAG(op, FLAG_APPLIED)) {
            free(name);
            return OBJECT_METHOD_OK;
        }
    } else {
        draw_info_format(COLOR_WHITE, applier, "The %s can't be lit.", name);
        free(name);
        return OBJECT_METHOD_OK;
    }

    free(name);

    if (op->env != NULL && op->env->type == PLAYER) {
        /* Handle applying/unapplying the light.  */
        return object_apply_item(op, applier, aflags);
    }

    return OBJECT_METHOD_OK;
}

/**
 * Initialize the applyable light type object methods.
 */
OBJECT_TYPE_INIT_DEFINE(light_apply) {
    OBJECT_METHODS(LIGHT_APPLY)->apply_func = apply_func;
}
