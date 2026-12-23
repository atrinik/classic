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
 * Connection system handling.
 */

#include <global.h>
#include <server_main.h>
#include <links.h>
#include <connection.h>
#include <plugin.h>
#include <object.h>
#include <object_methods.h>

/**
 * Creates a new connection.
 * @param op
 * Object to connect.
 * @param map
 * Map to create the connection on.
 * @param connected
 * Connection ID of the object.
 */
void connection_object_add(object *op, mapstruct *map, int connected) {
    objectlink *ol2, *ol;

    if (!op || !map) {
        return;
    }

    /* Remove previous connection if any. */
    connection_object_remove(op);

    SET_FLAG(op, FLAG_IS_LINKED);
    op->path_attuned = connected;

    for (ol = map->buttons; ol; ol = ol->next) {
        if (ol->value == connected) {
            break;
        }
    }

    ol2 = get_objectlink();
    ol2->objlink.ob = op;
    ol2->id = op->count;

    /* Link to the existing one. */
    if (ol) {
        ol2->next = ol->objlink.link;
        ol->objlink.link = ol2;
    } else {
        /* Create new. */

        ol = get_objectlink();
        ol->value = connected;

        ol->next = map->buttons;
        map->buttons = ol;
        ol->objlink.link = ol2;
    }

    op->connection = ol;
}

/**
 * Remove an object from its connection, if it has one, wherever the object is
 * now.
 * @param op
 * Object to remove.
 */
void connection_object_remove(object *op) {
    /* A copy of a connected object has the flag without being listed. */
    CLEAR_FLAG(op, FLAG_IS_LINKED);

    if (op->connection == NULL) {
        return;
    }

    objectlink *tmp;
    for (objectlink **ol = &op->connection->objlink.link; (tmp = *ol) != NULL; ol = &tmp->next) {
        if (tmp->objlink.ob == op) {
            *ol = tmp->next;
            free_objectlink_simple(tmp);
            break;
        }
    }

    op->connection = NULL;
}

/**
 * Acquire the connection ID of the specified object.
 *
 * @param op
 * Object to get the connection ID of.
 * @return
 * Connection ID, or 0 if not connected.
 */
int connection_object_get_value(const object *op) {
    HARD_ASSERT(op != NULL);

    if (op->map == NULL || !QUERY_FLAG(op, FLAG_IS_LINKED)) {
        return 0;
    }

    return op->path_attuned;
}

/**
 * Return the connection of the objects linked to this one.
 * @param op
 * Object to get the link for.
 * @param map
 * Map to look at.
 * @return
 * The connection, or NULL.
 */
static objectlink *connection_find(object *op, mapstruct *map) {
    objectlink *ol, *ol2;

    HARD_ASSERT(op != NULL);
    HARD_ASSERT(map != NULL);

    for (ol = map->buttons; ol != NULL; ol = ol->next) {
        for (ol2 = ol->objlink.link; ol2 != NULL; ol2 = ol2->next) {
            if (OBJECT_VALID(ol2->objlink.ob, ol2->id) &&
                ol2->objlink.ob->path_attuned == op->path_attuned) {
                return ol;
            }
        }
    }

    return NULL;
}

/** An object to trigger. */
typedef struct connection_member {
    object *ob;
    tag_t count;
} connection_member_t;

/**
 * List the objects of a connection.
 *
 * Triggering an object can run scripts and other objects, which may destroy,
 * move or reconnect any object of the connection, or remove its map. The links
 * are therefore not safe to follow while triggering; walk this list and check
 * each object with connection_member_is_current() instead.
 * @param connection
 * The connection.
 * @param[out] num
 * Number of objects.
 * @return
 * The objects, to be freed by the caller.
 */
static connection_member_t *connection_members(const objectlink *connection, size_t *num) {
    *num = 0;
    for (const objectlink *ol = connection->objlink.link; ol != NULL; ol = ol->next) {
        (*num)++;
    }

    connection_member_t *members = xcalloc(MAX(1, *num), sizeof(*members));
    size_t i = 0;
    for (const objectlink *ol = connection->objlink.link; ol != NULL; ol = ol->next) {
        members[i].ob = ol->objlink.ob;
        members[i].count = ol->objlink.ob->count;
        i++;
    }

    return members;
}

/**
 * Check whether a listed object still exists, is on a map and belongs to the
 * connection.
 * @param member
 * The listed object.
 * @param connection
 * The connection. Only compared, so it may have been freed.
 * @return
 * Whether the object can be triggered.
 */
static bool connection_member_is_current(const connection_member_t *member,
                                         const objectlink *connection) {
    return object_reference_is_current(member->ob, member->count) && member->ob->map != NULL &&
           member->ob->connection == connection;
}

/**
 * Actually does the logic behind triggering a connection.
 * @param op
 * The object.
 * @param state
 * Trigger state.
 * @param button
 * If true, we're triggering a button (called from
 * connection_trigger_button())
 * @return
 * If @p button is true, returns new state of the button, otherwise 0
 * is returned.
 * @warning @p op may have been destroyed when this returns.
 */
static int64_t connection_trigger_do(object *op, int state, bool button) {
    if (op->map == NULL) {
        return 0;
    }

    int64_t down = 0;
    tag_t count = op->count;

    for (int i = -1; i < TILED_NUM; i++) {
        /* The objects on the previous map may have destroyed it or taken it off
         * its map, which may then be gone although op->map is still set. */
        if (i != -1 && (!object_reference_is_current(op, count) || op->map == NULL)) {
            break;
        }

        if (i != -1 && (op->map->tile_path[i] == NULL || !(op->path_repelled & (1 << i)))) {
            continue;
        }

        mapstruct *map = op->map;

        if (i != -1) {
            if (op->map->in_memory == MAP_SAVING) {
                map = has_been_loaded_sh(map->tile_path[i]);
            } else {
                map = ready_map_name(map->tile_path[i], NULL, MAP_NAME_SHARED);
            }

            if (map == NULL) {
                LOG(ERROR, "Could not load map: %s", op->map->tile_path[i]);
                continue;
            }
        }

        objectlink *connection = connection_find(op, map);
        if (connection == NULL) {
            continue;
        }

        size_t num;
        connection_member_t *members = connection_members(connection, &num);
        for (size_t j = 0; j < num && object_reference_matches(op, count); j++) {
            if (!connection_member_is_current(&members[j], connection)) {
                continue;
            }

            object *tmp = members[j].ob;

            if (button) {
                if (object_trigger_button(tmp, op, state) == OBJECT_METHOD_OK &&
                    object_reference_matches(tmp, members[j].count)) {
                    if (tmp->value) {
                        down = 1;

                        if (QUERY_FLAG(tmp, FLAG_CONNECT_RESET)) {
                            tmp->value = 0;
                        }
                    }
                }
            } else {
                /* If the criteria isn't appropriate, don't do anything. */
                if (state && QUERY_FLAG(tmp, FLAG_CONNECT_NO_PUSH)) {
                    continue;
                }

                if (!state && QUERY_FLAG(tmp, FLAG_CONNECT_NO_RELEASE)) {
                    continue;
                }

                if (HAS_EVENT(tmp, EVENT_TRIGGER) &&
                    (trigger_event(EVENT_TRIGGER, tmp, op, NULL, NULL, 0, 0, 0, 0) != 0 ||
                     !connection_member_is_current(&members[j], connection) ||
                     !object_reference_matches(op, count))) {
                    continue;
                }

                object_trigger(tmp, op, state);
            }
        }
        free(members);
    }

    return down;
}

/**
 * Trigger an object.
 * @param op
 * The object.
 * @param state
 * The trigger state.
 * @warning @p op may have been destroyed when this returns.
 */
void connection_trigger(object *op, int state) {
    HARD_ASSERT(op != NULL);

    connection_trigger_do(op, state, false);
}

/**
 * Trigger a button-like object.
 * @param op
 * The button-like object.
 * @param state
 * The trigger state.
 * @warning @p op may have been destroyed when this returns.
 */
void connection_trigger_button(object *op, int state) {
    int64_t old_state, down;

    HARD_ASSERT(op != NULL);

    tag_t count = op->count;
    old_state = op->value;
    down = connection_trigger_do(op, state, true);
    if (!object_reference_is_current(op, count)) {
        return;
    }

    if (down) {
        op->value = down;
    }

    if (op->value != old_state) {
        connection_trigger(op, op->value);
        if (!object_reference_matches(op, count)) {
            return;
        }
    }

    if (op->value && QUERY_FLAG(op, FLAG_CONNECT_RESET)) {
        op->value = 0;
    }
}
