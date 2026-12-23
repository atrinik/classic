/*************************************************************************
 * Atrinik server presentation synchronization regression tests.
 ************************************************************************/

#include <global.h>
#include <server_main.h>
#include <server.h>
#include <server_clock_fake.h>
#include <access_server.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <toolkit/clioptions.h>
#include <toolkit/map_protocol.h>
#include <toolkit/math.h>
#include <toolkit/packet.h>
#include <arch.h>
#include <initialization.h>
#include <light.h>
#include <los.h>
#include <movement.h>
#include <monster_data.h>
#include <object.h>
#include <player.h>
#include <plugin.h>
#include <toolkit/mempool.h>
#include <tod.h>
#include <commands.h>
#include <door.h>
#include <object_methods.h>
#include <exit.h>
#include <exploration.h>
#include <account.h>
#include <toolkit/path.h>
#include <toolkit/datetime.h>
#include <toolkit/celestial_closure.h>
#include <celestial_override.h>
#include <celestial_structure.h>
#include <region.h>
#include <spatial.h>

static size_t queued_command_count(socket_struct *cs, uint8_t type) {
    size_t count = 0;

    for (packet_struct *packet = cs->packets; packet != NULL; packet = packet->next) {
        if (packet->type == type) {
            count++;
        }
    }

    return count;
}

static packet_struct *queued_command_find(socket_struct *cs, uint8_t type) {
    for (packet_struct *packet = cs->packets; packet != NULL; packet = packet->next) {
        if (packet->type == type) {
            return packet;
        }
    }

    return NULL;
}

static packet_struct *queued_command_payload_find(socket_struct *cs, uint8_t type) {
    for (packet_struct *packet = cs->packets; packet != NULL && packet->next != NULL;
         packet = packet->next) {
        if (packet->type == 0 && packet->len >= 3 && packet->data[packet->len - 1] == type) {
            return packet->next;
        }
    }

    return NULL;
}

#ifdef __linux__
static access_outcome_t request_access_route(void *context, const access_route_t *route) {
    (void)context;
    (void)route;
    return ACCESS_COMMITTED;
}

/* Exercise dispatch, canonical validation, the real worker and socket completion
 * on a fresh connection each time. No budget reset or simulated clock advance. */
static void request_access_attempt(const char code[16], size_t payload_size, bool accepted) {
    socket_struct cs = {
        .state = ST_LOGIN,
        .socket_version = SOCKET_VERSION,
        .access_policy_sent = true,
        .access_transport_authenticated = true,
    };
    uint8_t frame[18] = {SERVER_CMD_ACCESS_AUTH, 1};
    memcpy(frame + 2, code, 16);
    ck_assert_int_eq(socket_server_handle_command(&cs, NULL, frame, payload_size + 1),
                     SOCKET_COMMAND_HANDLED);
    ck_assert(cs.access_attempted);
    if (payload_size == 17 && code[0] != '!') {
        ck_assert_uint_ne(cs.access_auth_job, 0);
    } else {
        ck_assert_uint_eq(cs.access_auth_job, 0);
    }
    uint64_t deadline = datetime_monotonic_ms() + 3000;
    while (cs.access_auth_job != 0 && datetime_monotonic_ms() < deadline) {
        socket_access_poll_for_test(&cs, NULL);
        if (cs.access_auth_job != 0) {
            struct timespec delay = {.tv_nsec = 1000000};
            nanosleep(&delay, NULL);
        }
    }
    ck_assert_uint_eq(cs.access_auth_job, 0);
    ck_assert_int_eq(cs.access_authenticated, accepted);
    ck_assert_int_eq(cs.state, accepted ? ST_LOGIN : ST_ZOMBIE);
    if (accepted) {
        packet_struct *result = queued_command_payload_find(&cs, CLIENT_CMD_ACCESS_RESULT);
        ck_assert_ptr_nonnull(result);
        ck_assert_uint_eq(result->len, 2);
        ck_assert_uint_eq(result->data[0], 1);
        ck_assert_uint_eq(result->data[1], 0);
        /* A second AUTH is forbidden even with the same valid code. */
        uint8_t again[18] = {SERVER_CMD_ACCESS_AUTH, 1};
        memcpy(again + 2, code, 16);
        socket_command_result_t handled;
        deadline = datetime_monotonic_ms() + 3000;
        do {
            handled = socket_server_handle_command(&cs, NULL, again, sizeof(again));
            if (handled == SOCKET_COMMAND_DEFER) {
                struct timespec delay = {.tv_nsec = 1000000};
                nanosleep(&delay, NULL);
            }
        } while (handled == SOCKET_COMMAND_DEFER && datetime_monotonic_ms() < deadline);
        ck_assert_int_eq(handled, SOCKET_COMMAND_HANDLED);
        ck_assert_int_eq(cs.state, ST_ZOMBIE);
        ck_assert_uint_eq(cs.access_auth_job, 0);
    }
    socket_buffer_clear(&cs);
}

START_TEST(test_invalid_access_attempts_do_not_lock_out_valid_codes) {
    char directory[] = "/tmp/atrinik-access-admission-XXXXXX";
    ck_assert_ptr_nonnull(mkdtemp(directory));
    uint8_t identity[32];
    memset(identity, 0x11, sizeof(identity));
    char identity_hex[65];
    memset(identity_hex, '1', 64);
    identity_hex[64] = 0;
    access_store_t *store = NULL;
    ck_assert_int_eq(access_store_open(&store, directory, identity, true, true), ACCESS_COMMITTED);
    access_result_t issue = access_store_issue(store,
                                              "11111111111111111111111111111111",
                                              1,
                                              "Admission regression",
                                              false,
                                              0,
                                              time(NULL),
                                              request_access_route,
                                              NULL);
    ck_assert_int_eq(issue.outcome, ACCESS_COMMITTED);
    /* Canonical but unissued code must reach the worker and be denied there. */
    const char missing[] = "0000000000000000";
    ck_assert(memcmp(issue.code, missing, 16) != 0);
    access_store_close(store);
    char previous_store[sizeof(settings.access_store)];
    memcpy(previous_store, settings.access_store, sizeof(previous_store));
    bool previous_required = settings.access_required;
    bool previous_initialize = settings.access_initialize;
    snprintf((settings.access_store), sizeof((settings.access_store)), "%s", directory);
    settings.access_required = true;
    settings.access_initialize = false;
    access_server_route_for_test(request_access_route);
    ck_assert(access_server_init(identity_hex));
    for (unsigned int phase = 0; phase < 3; phase++) {
        for (unsigned int i = 0; i < 300; i++) {
            request_access_attempt(phase == 1 ? "!!!!!!!!!!!!!!!!" : missing,
                                   phase == 0 ? 16 : 17, false);
        }
        request_access_attempt(issue.code, 17, true);
    }
    access_result_cleanse(&issue);
    ck_assert(access_server_shutdown());
    access_server_deinit();
    access_server_route_for_test(NULL);
    memcpy(settings.access_store, previous_store, sizeof(previous_store));
    settings.access_required = previous_required;
    settings.access_initialize = previous_initialize;
    char snapshot[256];
    snprintf((snapshot), sizeof((snapshot)), "%s/%s", directory, ACCESS_STORE_FILENAME);
    ck_assert_int_eq(unlink(snapshot), 0);
    ck_assert_int_eq(rmdir(directory), 0);
}
END_TEST
#endif


#ifdef __linux__
START_TEST(test_access_completed_auth_waits_for_session_authority) {
    const access_token_ref_t expected = {
        .token_id = "11111111111111111111111111111111", .revision = 7,
    };
    const access_token_ref_t untouched = {
        .token_id = "22222222222222222222222222222222", .revision = 9,
    };
    const access_session_state_t resolutions[] = {ACCESS_SESSION_VALID, ACCESS_SESSION_DENIED};
    for (size_t i = 0; i < arraysize(resolutions); i++) {
        uint64_t job = access_server_auth_result_for_test(ACCESS_COMMITTED, &expected);
        ck_assert_uint_ne(job, 0);
        access_session_state_t states[] = {ACCESS_SESSION_BUSY, ACCESS_SESSION_BUSY, resolutions[i]};
        access_server_session_sequence_for_test(states, arraysize(states));
        access_outcome_t outcome = ACCESS_INVALID;
        access_token_ref_t ref = untouched;
        for (unsigned int retry = 0; retry < 2; retry++) {
            ck_assert(!access_server_auth_poll(job, &outcome, &ref));
            ck_assert_int_eq(outcome, ACCESS_INVALID);
            ck_assert_str_eq(ref.token_id, untouched.token_id);
            ck_assert_uint_eq(ref.revision, untouched.revision);
        }
        ck_assert(access_server_auth_poll(job, &outcome, &ref));
        ck_assert_int_eq(outcome, i == 0 ? ACCESS_COMMITTED : ACCESS_DENIED);
        ck_assert_str_eq(ref.token_id, expected.token_id);
        ck_assert_uint_eq(ref.revision, expected.revision);
        ck_assert(!access_server_auth_poll(job, &outcome, &ref));
    }
    /* An already-failed authorization does not wait for store availability. */
    uint64_t job = access_server_auth_result_for_test(ACCESS_UNAVAILABLE, &expected);
    const access_session_state_t busy[] = {ACCESS_SESSION_BUSY};
    access_server_session_sequence_for_test(busy, arraysize(busy));
    access_outcome_t outcome;
    access_token_ref_t ref;
    ck_assert(access_server_auth_poll(job, &outcome, &ref));
    ck_assert_int_eq(outcome, ACCESS_UNAVAILABLE);
    access_server_session_sequence_for_test(NULL, 0);
}
END_TEST

START_TEST(test_access_completed_auth_socket_defers_busy_result) {
    server_clock_fake_install(UINT64_C(125000),
                              (server_tick_t){10},
                              (server_monotonic_t){UINT64_C(1000000)},
                              (server_wall_utc_t){INT64_C(1700000000)});
    bool saved_required = settings.access_required;
    settings.access_required = true;
    const access_token_ref_t expected = {
        .token_id = "11111111111111111111111111111111", .revision = 7,
    };
    for (unsigned int denied = 0; denied < 2; denied++) {
        socket_struct cs = {
            .state = ST_LOGIN,
            .socket_version = SOCKET_VERSION,
            .access_policy_sent = true,
            .access_transport_authenticated = true,
            .access_attempted = true,
        };
        socket_login_deadline_refresh(&cs);
        server_monotonic_t deadline = cs.login_deadline;
        uint64_t job = access_server_auth_result_for_test(ACCESS_COMMITTED, &expected);
        ck_assert_uint_ne(job, 0);
        cs.access_auth_job = job;
        const access_session_state_t states[] = {
            ACCESS_SESSION_BUSY,
            denied ? ACCESS_SESSION_DENIED : ACCESS_SESSION_VALID,
            /* The final check also validates an already-admitted socket. */
            ACCESS_SESSION_VALID,
        };
        access_server_session_sequence_for_test(states, arraysize(states));
        socket_access_poll_for_test(&cs, NULL);
        ck_assert_uint_eq(cs.access_auth_job, job);
        ck_assert(!cs.access_authenticated);
        ck_assert_int_eq(cs.state, ST_LOGIN);
        ck_assert_uint_eq(cs.login_deadline.microseconds, deadline.microseconds);
        ck_assert_ptr_null(cs.packets);
        ck_assert_uint_eq(cs.access_token.revision, 0);
        server_clock_fake_advance_monotonic(server_duration_from_seconds(1));
        socket_access_poll_for_test(&cs, NULL);
        ck_assert_uint_eq(cs.access_auth_job, 0);
        ck_assert_int_eq(cs.access_authenticated, !denied);
        ck_assert_int_eq(cs.state, denied ? ST_ZOMBIE : ST_LOGIN);
        packet_struct *result = queued_command_payload_find(&cs, CLIENT_CMD_ACCESS_RESULT);
        ck_assert_ptr_nonnull(result);
        ck_assert_uint_eq(result->len, 2);
        ck_assert_uint_eq(result->data[0], 1);
        ck_assert_uint_eq(result->data[1], denied);
        if (!denied) {
            ck_assert_str_eq(cs.access_token.token_id, expected.token_id);
            ck_assert_uint_eq(cs.access_token.revision, expected.revision);
            ck_assert_uint_gt(cs.login_deadline.microseconds, deadline.microseconds);
        } else {
            ck_assert_uint_eq(cs.login_deadline.microseconds, deadline.microseconds);
        }
        access_outcome_t outcome;
        access_token_ref_t ref;
        ck_assert(!access_server_auth_poll(job, &outcome, &ref));
        socket_buffer_clear(&cs);
        access_server_session_sequence_for_test(NULL, 0);
    }
    settings.access_required = saved_required;
    server_clock_fake_uninstall();
}
END_TEST

START_TEST(test_access_completed_auth_cannot_revive_expired_login) {
    server_clock_fake_install(UINT64_C(125000),
                              (server_tick_t){10},
                              (server_monotonic_t){UINT64_C(1000000)},
                              (server_wall_utc_t){INT64_C(1700000000)});
    bool saved_required = settings.access_required;
    settings.access_required = true;
    socket_struct cs = {.state = ST_LOGIN};
    socket_login_deadline_refresh(&cs);
    server_monotonic_t deadline = cs.login_deadline;
    const access_token_ref_t expected = {
        .token_id = "11111111111111111111111111111111", .revision = 7,
    };
    uint64_t job = access_server_auth_result_for_test(ACCESS_COMMITTED, &expected);
    ck_assert_uint_ne(job, 0);
    cs.access_auth_job = job;
    const access_session_state_t states[] = {ACCESS_SESSION_BUSY, ACCESS_SESSION_VALID};
    access_server_session_sequence_for_test(states, arraysize(states));
    socket_access_poll_for_test(&cs, NULL);
    ck_assert_uint_eq(cs.access_auth_job, job);
    ck_assert(!cs.access_authenticated);
    ck_assert_ptr_null(cs.packets);
    server_clock_fake_advance_monotonic(server_duration_from_seconds(SOCKET_SETUP_TIMEOUT));
    ck_assert(socket_login_expired(&cs));
    socket_access_poll_for_test(&cs, NULL);
    ck_assert_uint_eq(cs.access_auth_job, 0);
    ck_assert_int_eq(cs.state, ST_DEAD);
    ck_assert(!cs.access_authenticated);
    ck_assert_ptr_null(cs.packets);
    ck_assert_uint_eq(cs.login_deadline.microseconds, deadline.microseconds);
    access_outcome_t outcome;
    access_token_ref_t ref;
    ck_assert(!access_server_auth_poll(job, &outcome, &ref));
    access_server_session_sequence_for_test(NULL, 0);
    settings.access_required = saved_required;
    server_clock_fake_uninstall();
}
END_TEST

START_TEST(test_access_completed_auth_reservations_cancel_and_shutdown) {
    const access_token_ref_t expected = {
        .token_id = "11111111111111111111111111111111", .revision = 7,
    };
    const access_session_state_t busy[] = {ACCESS_SESSION_BUSY};
    uint64_t jobs[ACCESS_OUTBOX_LIMIT];
    access_outcome_t outcome;
    access_token_ref_t ref;
    for (size_t i = 0; i < arraysize(jobs); i++) {
        jobs[i] = access_server_auth_result_for_test(ACCESS_COMMITTED, &expected);
        ck_assert_uint_ne(jobs[i], 0);
        access_server_session_sequence_for_test(busy, arraysize(busy));
        ck_assert(!access_server_auth_poll(jobs[i], &outcome, &ref));
    }
    ck_assert_uint_eq(access_server_auth_result_for_test(ACCESS_COMMITTED, &expected), 0);
    /* Disconnect/timeout cancellation releases the retained reservation. */
    uint64_t cancelled = jobs[0];
    access_server_cancel(cancelled);
    ck_assert(!access_server_auth_poll(cancelled, &outcome, &ref));
    jobs[0] = access_server_auth_result_for_test(ACCESS_COMMITTED, &expected);
    ck_assert_uint_gt(jobs[0], cancelled);
    ck_assert_uint_eq(access_server_auth_result_for_test(ACCESS_COMMITTED, &expected), 0);
    access_server_session_sequence_for_test(busy, arraysize(busy));
    ck_assert(!access_server_auth_poll(jobs[0], &outcome, &ref));
    access_server_session_sequence_for_test(NULL, 0);

    /* Start a real worker with only completed jobs, so shutdown must join and
     * clear every retained slot without depending on scheduling or store IO. */
    char directory[] = "/tmp/atrinik-access-completion-XXXXXX";
    ck_assert_ptr_nonnull(mkdtemp(directory));
    uint8_t identity[32];
    memset(identity, 0x11, sizeof(identity));
    char identity_hex[65];
    memset(identity_hex, '1', 64);
    identity_hex[64] = 0;
    access_store_t *store = NULL;
    ck_assert_int_eq(access_store_open(&store, directory, identity, true, true), ACCESS_COMMITTED);
    access_store_close(store);
    char previous_store[sizeof(settings.access_store)];
    memcpy(previous_store, settings.access_store, sizeof(previous_store));
    bool previous_required = settings.access_required;
    bool previous_initialize = settings.access_initialize;
    snprintf((settings.access_store), sizeof((settings.access_store)), "%s", directory);
    settings.access_required = true;
    settings.access_initialize = false;
    ck_assert(access_server_init(identity_hex));
    ck_assert_uint_eq(access_server_auth_submit("0123456789ABCDEF"), 0);
    ck_assert(access_server_shutdown());
    for (size_t i = 0; i < arraysize(jobs); i++) {
        ck_assert(!access_server_auth_poll(jobs[i], &outcome, &ref));
        jobs[i] = access_server_auth_result_for_test(ACCESS_COMMITTED, &expected);
        ck_assert_uint_ne(jobs[i], 0);
    }
    for (size_t i = 0; i < arraysize(jobs); i++)
        access_server_cancel(jobs[i]);
    access_server_deinit();
    memcpy(settings.access_store, previous_store, sizeof(previous_store));
    settings.access_required = previous_required;
    settings.access_initialize = previous_initialize;
    char snapshot[256];
    snprintf((snapshot), sizeof((snapshot)), "%s/%s", directory, ACCESS_STORE_FILENAME);
    ck_assert_int_eq(unlink(snapshot), 0);
    ck_assert_int_eq(rmdir(directory), 0);
}
END_TEST
#endif

static void command_frame_append(packet_struct *queue,
                                 uint8_t command,
                                 const uint8_t *payload,
                                 size_t payload_len) {
    packet_writer_write_uint16(queue, payload_len + 1);
    packet_writer_write_uint8(queue, command);
    packet_writer_write_bytes(queue, payload, payload_len);
    ck_assert(packet_writer_finish(queue));
}

static void command_queue_append(socket_struct *cs,
                                 uint8_t command,
                                 const uint8_t *payload,
                                 size_t payload_len) {
    uint8_t data[32];
    ck_assert_uint_lt(payload_len, sizeof(data));
    data[0] = command;
    memcpy(data + 1, payload, payload_len);
    ck_assert(socket_server_command_queue_append(cs, data, payload_len + 1));
}

static size_t validate_queued_map_payloads(socket_struct *cs) {
    size_t count = 0;
    for (packet_struct *packet = cs->packets; packet != NULL && packet->next != NULL;
         packet = packet->next) {
        if (packet->type != 0 || packet->len < 3 ||
            packet->data[packet->len - 1] != CLIENT_CMD_MAP) {
            continue;
        }
        packet_struct *payload = packet->next;
        ck_assert_uint_le(payload->len, PACKET_PAYLOAD_MAX);
        ck_assert_msg(map_protocol_validate(payload->data, payload->len, 0, cs->mapx, cs->mapy),
                      "invalid queued MAP payload %zu: command=%" PRIu8 " length=%zu",
                      count,
                      payload->data[0],
                      payload->len);
        count++;
        packet = payload;
    }
    return count;
}

static bool map_packet_level_size(const packet_struct *packet, int expected_depth, uint32_t *size) {
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);

    if (packet_reader_read_uint8(&reader) != MAP_UPDATE_CMD_SAME) {
        return false;
    }

    (void)packet_reader_read_uint8(&reader);
    (void)packet_reader_read_uint8(&reader);
    (void)packet_reader_read_uint8(&reader);
    uint16_t continuation_marker = packet_reader_read_uint16(&reader);
    if ((continuation_marker & MAP2_CONTINUATION_TIMED_LIGHT) != 0) {
        /* The celestial field may prepend its generation, hourly interval,
         * and transition flags before the framed level count. */
        (void)packet_reader_read_uint64(&reader);
        (void)packet_reader_read_uint64(&reader);
        (void)packet_reader_read_uint64(&reader);
        (void)packet_reader_read_uint8(&reader);
    }
    uint8_t level_count = packet_reader_read_uint8(&reader);

    for (uint8_t level = 0; level < level_count; level++) {
        int depth = packet_reader_read_int8(&reader);
        uint32_t level_size = packet_reader_read_uint32(&reader);
        if (level_size > packet_reader_remaining(&reader)) {
            return false;
        }

        if (depth == expected_depth) {
            *size = level_size;
            return true;
        }

        if (!packet_reader_skip(&reader, level_size)) {
            return false;
        }
    }

    return false;
}

static bool map_cache_cell_has_roof(socket_struct *cs, int depth, int x, int y) {
    MapCell *cell = map_client_cache_cell(&cs->lastmap, depth, x, y, false);
    if (cell == NULL || cell->cleared) {
        return false;
    }

    for (size_t layer = 0; layer < NUM_REAL_LAYERS; layer++) {
        if (cell->roof[layer]) {
            return true;
        }
    }

    return false;
}

/* Roofs retained over the viewer's own map; tiled neighbors loaded for the
 * view may show their own buildings' roofs. */
static bool map_cache_has_roof_on_map(socket_struct *cs, int depth, object *pl) {
    for (int x = 0; x < cs->mapx; x++) {
        for (int y = 0; y < cs->mapy; y++) {
            int map_x = pl->x - cs->mapx_2 + x, map_y = pl->y - cs->mapy_2 + y;
            if (map_x >= 0 && map_y >= 0 && map_x < MAP_WIDTH(pl->map) &&
                map_y < MAP_HEIGHT(pl->map) && map_cache_cell_has_roof(cs, depth, x, y)) {
                return true;
            }
        }
    }

    return false;
}

static size_t map_cache_semantic_count(socket_struct *cs, bool exit_semantic) {
    size_t count = 0;

    for (int x = 0; x < cs->mapx; x++) {
        for (int y = 0; y < cs->mapy; y++) {
            MapCell *cell = map_client_cache_cell(&cs->lastmap, 0, x, y, false);
            if (cell == NULL || cell->cleared) {
                continue;
            }

            for (size_t layer = 0; layer < NUM_REAL_LAYERS; layer++) {
                count += (exit_semantic ? cell->exit[layer] : cell->door[layer]) != 0;
            }
        }
    }

    return count;
}

static void request_move_player(object **pl, mapstruct *map, int x, int y) {
    object_remove(*pl, 0);
    (*pl)->x = x;
    (*pl)->y = y;
    *pl = object_insert_map(*pl, map, NULL, 0);
    ck_assert_ptr_nonnull(*pl);
    CONTR(*pl)->update_los = 1;
}

static void request_move_path(player *pl, int x, int y) {
    uint8_t request[] = {
        (uint8_t)(pl->cs->mapx_2 + x - pl->ob->x),
        (uint8_t)(pl->cs->mapy_2 + y - pl->ob->y),
    };
    socket_command_move_path(pl->cs, pl, request, sizeof(request), 0);
}

static player_path *request_path_last(player *pl) {
    player_path *path = pl->move_path;
    while (path != NULL && path->next != NULL) {
        path = path->next;
    }
    return path;
}

static void request_run_path(player *pl) {
    pl->ob->speed_left = 100.0f;
    player_path_handle(pl);
}

static void request_set_path_node_budget(size_t budget) {
    char option[64];
    snprintf(option, sizeof(option), "pathfinder_max_nodes = %zu", budget);
    char *errmsg = NULL;
    ck_assert_msg(clioptions_load_str(option, &errmsg), "%s", errmsg != NULL ? errmsg : "");
    free(errmsg);
}

START_TEST(test_move_path_walkable_target_reaches_exact_coordinate) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);

    request_move_path(CONTR(pl), 8, 4);

    player_path *last = request_path_last(CONTR(pl));
    ck_assert_ptr_nonnull(last);
    ck_assert_ptr_eq(last->map, map);
    ck_assert_int_eq(last->x, 8);
    ck_assert_int_eq(last->y, 4);
    request_run_path(CONTR(pl));
    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
    ck_assert_int_eq(pl->x, 8);
    ck_assert_int_eq(pl->y, 4);
}
END_TEST

START_TEST(test_move_path_blocked_target_stops_at_deterministic_adjacent_tile) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    SET_MAP_FLAGS(map, 8, 4, P_NO_PASS);

    request_move_path(CONTR(pl), 8, 4);

    player_path *last = request_path_last(CONTR(pl));
    ck_assert_ptr_nonnull(last);
    ck_assert(!(last->map == map && last->x == 8 && last->y == 4));
    int16_t expected_x = last->x;
    int16_t expected_y = last->y;
    request_run_path(CONTR(pl));
    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
    ck_assert_int_eq(pl->x, expected_x);
    ck_assert_int_eq(pl->y, expected_y);

    request_move_player(&pl, map, 4, 4);
    request_move_path(CONTR(pl), 8, 4);
    last = request_path_last(CONTR(pl));
    ck_assert_ptr_nonnull(last);
    ck_assert_int_eq(last->x, expected_x);
    ck_assert_int_eq(last->y, expected_y);
}
END_TEST

START_TEST(test_move_path_blocks_opaque_passable_target) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    SET_MAP_FLAGS(map, 8, 4, P_BLOCKSVIEW);

    request_move_path(CONTR(pl), 8, 4);

    player_path *last = request_path_last(CONTR(pl));
    ck_assert_ptr_nonnull(last);
    ck_assert(!(last->map == map && last->x == 8 && last->y == 4));
    request_run_path(CONTR(pl));
    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
    ck_assert(!(pl->x == 8 && pl->y == 4));
}
END_TEST

START_TEST(test_move_path_adjacent_opaque_target_matches_direct_movement) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    object *shortcut = arch_get("fwall_rock1");
    ck_assert_ptr_nonnull(shortcut);
    CLEAR_FLAG(shortcut, FLAG_NO_PASS);
    shortcut->x = 5;
    shortcut->y = 4;
    shortcut = object_insert_map(shortcut, map, NULL, 0);
    ck_assert_ptr_nonnull(shortcut);

    ck_assert_int_eq(object_blocked(pl, map, 5, 4), 0);
    ck_assert_int_ne(path_tile_blocked(pl, map, 5, 4), 0);
    ck_assert_int_eq(move_object(pl, 3), 3);
    ck_assert_int_eq(pl->x, 5);
    ck_assert_int_eq(pl->y, 4);

    request_move_player(&pl, map, 4, 4);
    request_move_path(CONTR(pl), 5, 4);

    player_path *last = request_path_last(CONTR(pl));
    ck_assert_ptr_nonnull(last);
    ck_assert_ptr_eq(last->map, map);
    ck_assert_int_eq(last->x, 5);
    ck_assert_int_eq(last->y, 4);
    request_run_path(CONTR(pl));
    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
    ck_assert_int_eq(pl->x, 5);
    ck_assert_int_eq(pl->y, 4);
}
END_TEST

START_TEST(test_move_path_occupied_target_stops_at_adjacent_tile) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    object *npc = arch_get("kobold");
    npc->x = 8;
    npc->y = 4;
    npc = object_insert_map(npc, map, NULL, 0);
    ck_assert_ptr_nonnull(npc);

    request_move_path(CONTR(pl), 8, 4);

    player_path *last = request_path_last(CONTR(pl));
    ck_assert_ptr_nonnull(last);
    ck_assert(!(last->map == map && last->x == 8 && last->y == 4));
    request_run_path(CONTR(pl));
    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert(!(pl->x == 8 && pl->y == 4));
}
END_TEST

START_TEST(test_move_path_unreachable_request_clears_existing_queue) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 12, 12);
    player_path_add(CONTR(pl), map, 13, 12);
    for (int direction = 1; direction <= SIZEOFFREE1; direction++) {
        SET_MAP_FLAGS(map, pl->x + freearr_x[direction], pl->y + freearr_y[direction], P_NO_PASS);
    }

    request_move_path(CONTR(pl), 18, 18);

    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
}
END_TEST

START_TEST(test_move_path_center_request_clears_existing_queue) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 12, 12);
    player_path_add(CONTR(pl), map, 13, 12);

    request_move_path(CONTR(pl), pl->x, pl->y);

    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
}
END_TEST

START_TEST(test_move_path_unmapped_request_clears_existing_queue) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 0, 0);
    player_path_add(CONTR(pl), map, 1, 0);
    uint8_t request[] = {0, CONTR(pl)->cs->mapy_2};

    socket_command_move_path(CONTR(pl)->cs, CONTR(pl), request, sizeof(request), 0);

    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
}
END_TEST

START_TEST(test_move_path_does_not_queue_partial_search_result) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    request_set_path_node_budget(2);

    request_move_path(CONTR(pl), 18, 18);

    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
    request_set_path_node_budget(10000);
}
END_TEST

START_TEST(test_move_path_opening_door_retains_queue_for_retry) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    object *door = arch_get("door_wood1");
    ck_assert_ptr_nonnull(door);
    door->x = 5;
    door->y = 4;
    door = object_insert_map(door, map, NULL, 0);
    ck_assert_ptr_nonnull(door);

    request_move_path(CONTR(pl), 5, 4);
    player_path *queued = CONTR(pl)->move_path;
    ck_assert_ptr_nonnull(queued);

    pl->speed_left = 0.0f;
    player_path_handle(CONTR(pl));

    ck_assert_ptr_eq(CONTR(pl)->move_path, queued);
    ck_assert_ptr_eq(CONTR(pl)->move_path_end, queued);
    ck_assert_int_eq(pl->x, 4);
    ck_assert_int_eq(pl->y, 4);

    request_run_path(CONTR(pl));
    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
    ck_assert_int_eq(pl->x, 5);
    ck_assert_int_eq(pl->y, 4);
}
END_TEST

START_TEST(test_move_path_invalid_request_preserves_existing_queue) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 12, 12);
    player_path_add(CONTR(pl), map, 13, 12);
    player_path *queued = CONTR(pl)->move_path;
    uint8_t truncated[] = {CONTR(pl)->cs->mapx_2};

    socket_command_move_path(CONTR(pl)->cs, CONTR(pl), truncated, sizeof(truncated), 0);
    ck_assert_ptr_eq(CONTR(pl)->move_path, queued);

    uint8_t out_of_range[] = {CONTR(pl)->cs->mapx, CONTR(pl)->cs->mapy};
    socket_command_move_path(CONTR(pl)->cs, CONTR(pl), out_of_range, sizeof(out_of_range), 0);
    ck_assert_ptr_eq(CONTR(pl)->move_path, queued);
}
END_TEST

START_TEST(test_move_path_new_blockage_stops_without_displacement) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    request_move_path(CONTR(pl), 8, 4);
    ck_assert_ptr_nonnull(CONTR(pl)->move_path);
    SET_MAP_FLAGS(map, 5, 4, P_NO_PASS);

    request_run_path(CONTR(pl));

    ck_assert_ptr_null(CONTR(pl)->move_path);
    ck_assert_ptr_null(CONTR(pl)->move_path_end);
    ck_assert_int_eq(pl->x, 4);
    ck_assert_int_eq(pl->y, 4);
}
END_TEST

static void request_version(socket_struct *cs, player *pl, uint32_t version) {
    packet_struct *request = packet_new(0, 4, 0);
    packet_writer_write_uint32(request, version);
    socket_command_version(cs, pl, request->data, request->len, 0);
    packet_free(request);
}

enum command_phase_mask {
    COMMAND_PHASE_CONNECTED = 1U << 0,
    COMMAND_PHASE_VERSIONED = 1U << 1,
    COMMAND_PHASE_SETUP_UNAUTHENTICATED = 1U << 2,
    COMMAND_PHASE_ADMITTED_LOGIN = 1U << 3,
    COMMAND_PHASE_PLAYING = 1U << 4,
    COMMAND_PHASE_PLAYING_UNAUTHENTICATED = 1U << 5,
};

#define COMMAND_PHASE_LOGIN_MASK                                                               \
    (COMMAND_PHASE_CONNECTED | COMMAND_PHASE_VERSIONED | COMMAND_PHASE_SETUP_UNAUTHENTICATED | \
     COMMAND_PHASE_ADMITTED_LOGIN)
#define COMMAND_PHASE_PLAYING_MASK (COMMAND_PHASE_PLAYING | COMMAND_PHASE_PLAYING_UNAUTHENTICATED)
#define COMMAND_PHASE_ALL_MASK (COMMAND_PHASE_LOGIN_MASK | COMMAND_PHASE_PLAYING_MASK)

typedef struct command_phase {
    const char *name;
    unsigned int mask;
    int state;
    uint32_t socket_version;
    bool setup_completed;
    bool access_authenticated;
} command_phase_t;

static const command_phase_t command_phases[] = {
    {"connected", COMMAND_PHASE_CONNECTED, ST_LOGIN, 0, false, false},
    {"versioned", COMMAND_PHASE_VERSIONED, ST_LOGIN, SOCKET_VERSION, false, false},
    {"setup-unauthenticated",
     COMMAND_PHASE_SETUP_UNAUTHENTICATED,
     ST_LOGIN,
     SOCKET_VERSION,
     true,
     false},
    {"admitted-login", COMMAND_PHASE_ADMITTED_LOGIN, ST_LOGIN, SOCKET_VERSION, true, true},
    {"playing", COMMAND_PHASE_PLAYING, ST_PLAYING, SOCKET_VERSION, true, true},
    {"playing-unauthenticated",
     COMMAND_PHASE_PLAYING_UNAUTHENTICATED,
     ST_PLAYING,
     SOCKET_VERSION,
     true,
     false},
};

typedef struct command_policy_expectation {
    const char *name;
    unsigned int without_access_code;
    unsigned int with_access_code;
} command_policy_expectation_t;

#define COMMAND_POLICY(_symbol, _without, _with) \
    [SERVER_CMD_##_symbol] = {SERVER_CMD_NAME_##_symbol, (_without), (_with)}

static const command_policy_expectation_t command_policy_expectations[] = {
    COMMAND_POLICY(CONTROL, 0, 0),
    COMMAND_POLICY(ASK_FACE,
                   COMMAND_PHASE_SETUP_UNAUTHENTICATED | COMMAND_PHASE_ADMITTED_LOGIN |
                       COMMAND_PHASE_PLAYING_MASK,
                   COMMAND_PHASE_ADMITTED_LOGIN | COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(SETUP,
                   COMMAND_PHASE_VERSIONED | COMMAND_PHASE_PLAYING_MASK,
                   COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(VERSION, COMMAND_PHASE_CONNECTED, COMMAND_PHASE_CONNECTED),
    COMMAND_POLICY(CLEAR, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(REQUEST_UPDATE,
                   COMMAND_PHASE_SETUP_UNAUTHENTICATED | COMMAND_PHASE_ADMITTED_LOGIN,
                   COMMAND_PHASE_ADMITTED_LOGIN),
    COMMAND_POLICY(KEEPALIVE, COMMAND_PHASE_ALL_MASK, COMMAND_PHASE_ALL_MASK),
    COMMAND_POLICY(ACCOUNT,
                   COMMAND_PHASE_SETUP_UNAUTHENTICATED | COMMAND_PHASE_ADMITTED_LOGIN,
                   COMMAND_PHASE_ADMITTED_LOGIN),
    COMMAND_POLICY(ITEM_EXAMINE, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(ITEM_APPLY, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(ITEM_MOVE, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(ASK_RESOURCE, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(PLAYER_CMD, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(ITEM_LOCK, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(ITEM_MARK, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(FIRE, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(QUICKSLOT, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(QUESTLIST, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(MOVE_PATH, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(COMBAT, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(TALK, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(MOVE, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(TARGET, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(REGION_EXPLORATION, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(ACCESS_AUTH, 0, COMMAND_PHASE_VERSIONED),
    COMMAND_POLICY(ACCESS_ADMIN, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(BOOK_EDIT, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
    COMMAND_POLICY(MAP_AREA, COMMAND_PHASE_PLAYING_MASK, COMMAND_PHASE_PLAYING),
};

#undef COMMAND_POLICY
CASSERT_ARRAY(command_policy_expectations, SERVER_CMD_NROF);

START_TEST(test_target_packet_includes_current_level_and_plain_name) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    pl->level = 42;
    CONTR(pl)->tgm = 1;
    socket_buffer_clear(CONTR(pl)->cs);

    send_target_command(CONTR(pl));

    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_TARGET);
    ck_assert_ptr_nonnull(packet);

    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    char color[MAX_BUF];
    char name[MAX_BUF];
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), CMD_TARGET_SELF);
    ck_assert(packet_reader_read_string(&reader, VS(color)));
    ck_assert(packet_reader_read_string(&reader, VS(name)));
    ck_assert_str_eq(name, pl->name);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), 42);
    ck_assert_uint_eq(packet_reader_read_uint32(&reader), 0);
    ck_assert_int_eq(packet_reader_read_int8(&reader), 0);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), CONTR(pl)->combat);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), CONTR(pl)->combat_force);
    ck_assert(packet_reader_finish(&reader));
}
END_TEST

START_TEST(test_target_select_requires_exact_packet_before_mutation) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    const uint32_t previous_count = 0x12345678;
    uint8_t select[] = {CMD_TARGET_MAPXY, pl->cs->mapx_2, pl->cs->mapy_2,
                        0, 0x12, 0x34, 0x56, 0x78, 0};
    for (size_t len = 0; len < sizeof(select); len++) {
        if (len == 8) {
            continue;
        }
        pl->target_object = op;
        pl->target_object_count = previous_count;
        socket_buffer_clear(pl->cs);
        socket_command_target(pl->cs, pl, select, len, 0);
        ck_assert_ptr_eq(pl->target_object, op);
        ck_assert_uint_eq(pl->target_object_count, previous_count);
        ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_TARGET));
    }
    const uint8_t invalid[][8] = {
        {CMD_TARGET_MAPXY, 255, 0, 0, 0, 0, 0, 1},
        {CMD_TARGET_MAPXY, 0, 255, 0, 0, 0, 0, 1},
        {CMD_TARGET_MAPXY, 0, 0, MAP2_MAX_DEPTH + 1, 0, 0, 0, 1},
        {CMD_TARGET_MAPXY, 0, 0, (uint8_t)(-MAP2_MAX_DEPTH - 1), 0, 0, 0, 1},
        {255, 0, 0, 0, 0, 0, 0, 1},
        {CMD_TARGET_CLEAR, 0, 0, 0, 0, 0, 0, 0},
    };
    for (size_t i = 0; i < arraysize(invalid); i++) {
        socket_command_target(pl->cs, pl, (uint8_t *)invalid[i], sizeof(invalid[i]), 0);
        ck_assert_ptr_eq(pl->target_object, op);
        ck_assert_uint_eq(pl->target_object_count, previous_count);
    }
}
END_TEST

START_TEST(test_target_stale_forged_and_unavailable_depth_resolve_self) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    for (int depth = -MAP2_MAX_DEPTH; depth <= MAP2_MAX_DEPTH; depth++) {
        uint8_t select[] = {CMD_TARGET_MAPXY, pl->cs->mapx_2, pl->cs->mapy_2,
                            (uint8_t)depth, 0xff, 0xff, 0xff, 0xff};
        pl->target_object = op;
        pl->target_object_count = op->count;
        socket_buffer_clear(pl->cs);
        pticks++;
        socket_command_target(pl->cs, pl, select, sizeof(select), 0);
        ck_assert_ptr_eq(pl->target_object, op);
        ck_assert_uint_eq(pl->target_object_count, 0);
        ck_assert_ptr_null(op->enemy);
        packet_struct *packet = queued_command_find(pl->cs, CLIENT_CMD_TARGET);
        ck_assert_ptr_nonnull(packet);
        ck_assert_uint_eq(packet->data[0], CMD_TARGET_SELF);
    }
    uint8_t clear = CMD_TARGET_CLEAR;
    pticks++;
    socket_command_target(pl->cs, pl, &clear, sizeof(clear), 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
}
END_TEST

START_TEST(test_target_exact_depth_and_count_authorize_upper_actor) {
    mapstruct *base;
    object *op;
    check_setup_env_pl(&base, &op);
    request_move_player(&op, base, 12, 12);
    player *pl = CONTR(op);
    pl->tli = 1;
    mapstruct *upper = get_empty_map(24, 24);
    base->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = base;
    base->coords[2] = 0;
    upper->coords[2] = 1;
    base->level_min = upper->level_min = 0;
    base->level_max = upper->level_max = 1;
    object *actor = arch_get("kobold");
    actor->x = op->x + 1;
    actor->y = op->y;
    actor = object_insert_map(actor, upper, NULL, 0);
    ck_assert_ptr_nonnull(actor);
    packet_struct *select = packet_new(SERVER_CMD_TARGET, 8, 0);
    packet_writer_write_uint8(select, CMD_TARGET_MAPXY);
    packet_writer_write_uint8(select, pl->cs->mapx_2 + 1);
    packet_writer_write_uint8(select, pl->cs->mapy_2);
    packet_writer_write_int8(select, 1);
    packet_writer_write_uint32(select, actor->count);
    map_client_cache_clear(&pl->cs->lastmap);
    pl->cs->target_map_published_map = NULL;
    socket_buffer_clear(pl->cs);
    pticks++;
    socket_command_target(pl->cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
    /* Fresh geometry alone cannot disclose an actor before MAP2 publication. */
    pl->target_object = actor;
    pl->target_object_count = actor->count;
    send_target_command(pl);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    socket_buffer_clear(pl->cs);
    pticks++;
    socket_command_target(pl->cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, actor);
    ck_assert_uint_eq(pl->target_object_count, actor->count);
    packet_struct *reply = queued_command_find(pl->cs, CLIENT_CMD_TARGET);
    ck_assert_ptr_nonnull(reply);
    packet_reader_t reader;
    packet_reader_init(&reader, reply->data, reply->len);
    ck_assert_uint_ne(packet_reader_read_uint8(&reader), CMD_TARGET_SELF);
    char value[MAX_BUF];
    ck_assert(packet_reader_read_string(&reader, VS(value)));
    ck_assert(packet_reader_read_string(&reader, VS(value)));
    packet_reader_read_uint8(&reader);
    ck_assert_uint_eq(packet_reader_read_uint32(&reader), actor->count);
    ck_assert_int_eq(packet_reader_read_int8(&reader), 1);
    packet_reader_read_uint8(&reader);
    packet_reader_read_uint8(&reader);
    ck_assert(packet_reader_finish(&reader));
    /* The identity alone cannot select the actor at another physical depth. */
    select->data[3] = 0;
    pticks++;
    socket_command_target(pl->cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
    select->data[3] = 1;
    select->data[select->len - 1] ^= 1;
    pticks++;
    socket_command_target(pl->cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
    select->data[select->len - 1] ^= 1;
    /* A movement before the next draw does not reinterpret the last queued
     * viewport's coordinates around the unpublished new player center. */
    request_move_player(&op, base, 13, 12);
    pticks++;
    socket_command_target(pl->cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, actor);
    ck_assert_uint_eq(pl->target_object_count, actor->count);
    pl->cs->target_map_publication_pending = true;
    pticks++;
    socket_command_target(pl->cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
    pl->cs->target_map_publication_pending = false;
    object_remove(actor, 0);
    object_destroy(actor);
    pticks++;
    socket_command_target(pl->cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
    packet_free(select);
}
END_TEST

START_TEST(test_target_publication_tracks_each_living_sub_layer) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    pl->tli = 1;
    object *actors[2];
    for (size_t i = 0; i < arraysize(actors); i++) {
        actors[i] = arch_get("kobold");
        actors[i]->x = op->x + 1;
        actors[i]->y = op->y;
        actors[i]->sub_layer = i;
        actors[i] = object_insert_map(actors[i], map, NULL, INS_NO_MERGE);
        ck_assert_ptr_nonnull(actors[i]);
    }
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    MapCell *cell = map_client_cache_cell(&pl->cs->lastmap, 0,
                                         pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    for (size_t i = 0; i < arraysize(actors); i++) {
        ck_assert_uint_eq(cell->target_object_count[i], actors[i]->count);
        packet_struct *select = packet_new(SERVER_CMD_TARGET, 8, 0);
        packet_writer_write_uint8(select, CMD_TARGET_MAPXY);
        packet_writer_write_uint8(select, pl->cs->mapx_2 + 1);
        packet_writer_write_uint8(select, pl->cs->mapy_2);
        packet_writer_write_int8(select, 0);
        packet_writer_write_uint32(select, actors[i]->count);
        pticks++;
        socket_command_target(pl->cs, pl, select->data, select->len, 0);
        ck_assert_ptr_eq(pl->target_object, actors[i]);
        ck_assert_uint_eq(pl->target_object_count, actors[i]->count);
        packet_free(select);
    }
    /* Clearing one live layer revokes only that layer's publication identity. */
    object_remove(actors[0], 0);
    object_destroy(actors[0]);
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0,
                                 pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->target_object_count[0], 0);
    ck_assert_uint_eq(cell->target_object_count[1], actors[1]->count);
    ck_assert(target_player_authorized(pl, actors[1], NULL));
    tag_t published_count = pl->cs->target_map_published_count;
    pl->cs->target_map_published_count++;
    ck_assert(!target_player_authorized(pl, actors[1], NULL));
    pl->cs->target_map_published_count = published_count;
    int resident_state = map->in_memory;
    map->in_memory = MAP_SWAPPED;
    ck_assert(!target_player_authorized(pl, actors[1], NULL));
    map->in_memory = resident_state;
    /* A soft-cleared or remembered cell cannot authorize a retained target. */
    cell->cleared = 1;
    ck_assert(!target_player_authorized(pl, actors[1], NULL));
    cell->cleared = 0;
    cell->fow = 1;
    ck_assert(!target_player_authorized(pl, actors[1], NULL));
    cell->fow = 0;
    cell->target_object_count[1] = 0;
    ck_assert(!target_player_authorized(pl, actors[1], NULL));
    target_map_publication_forget(map);
    ck_assert_ptr_null(pl->cs->target_map_published_map);
    ck_assert_uint_eq(pl->cs->target_map_published_count, 0);
    ck_assert_uint_eq(pl->cs->target_map_published_depths, 0);
    ck_assert(!target_player_authorized(pl, actors[1], NULL));
    object_remove(actors[1], 0);
    object_destroy(actors[1]);
}
END_TEST

/* A layer iterator caches its successor before ASK_SHOW. Destroying a
 * same-cell multipart actor invalidates both that successor and the current
 * part, then releases their actual backing allocation before SELECT resumes. */
START_TEST(test_target_reclamation_skips_borrowed_layer_iterator_epilogue) {
    mapstruct *map;
    object *observer;
    check_setup_env_pl(&map, &observer);
    request_move_player(&observer, map, 12, 12);
    FREE_AND_COPY_HASH(map->path, "/python/target-iterator-fixture");
    player *pl = CONTR(observer);
    socket_struct *cs = pl->cs;
    pl->tli = 1;
    pl->tls = 0;
    pl->cmd_permissions = xcalloc(1, sizeof(char *));
    pl->cmd_permissions[0] = xstrdup("memfree");
    pl->num_cmd_permissions = 1;
    init_plugins();

    mempool_struct *pool = mempool_find("objects");
    ck_assert_ptr_nonnull(pool);
    size_t num_held = pool->nrof_free[0];
    object **held = xcalloc(MAX(num_held, 1), sizeof(*held));
    for (size_t i = 0; i < num_held; i++) {
        held[i] = object_get();
    }
    ck_assert_uint_eq(pool->nrof_free[0], 0);
    object *head = arch_get("raas");
    object *tail = arch_get("raas");
    mempool_chunk_struct *storage = pool->puddlelist[0]->first_chunk;
    uintptr_t first = (uintptr_t)storage;
    uintptr_t end = first + pool->expand_size * (sizeof(mempool_chunk_struct) + pool->chunksize);
    ck_assert((uintptr_t)MEM_POOLDATA(head) >= first && (uintptr_t)MEM_POOLDATA(head) < end);
    ck_assert((uintptr_t)MEM_POOLDATA(tail) >= first && (uintptr_t)MEM_POOLDATA(tail) < end);
    head->more = tail;
    tail->head = head;
    head->x = 13;
    head->y = 12;
    head = object_insert_map(head, map, NULL, INS_NO_MERGE);
    ck_assert_ptr_nonnull(head);
    ck_assert_int_eq(tail->x, head->x);
    ck_assert_int_eq(tail->y, head->y);
    object *current = GET_MAP_OB_LAYER(map, 13, 12, LAYER_LIVING, head->sub_layer);
    ck_assert(current == head || current == tail);
    ck_assert(current->above == head || current->above == tail);
    ck_assert_ptr_ne(current, current->above);
    tag_t head_count = head->count;
    for (size_t i = 0; i < num_held; i++) {
        object_destroy(held[i]);
    }
    xfree(held);
    draw_client_map(observer);
    ck_assert(target_player_authorized(pl, head, NULL));
    object *event = object_get();
    event->type = EVENT_OBJECT;
    event->sub_type = EVENT_ASK_SHOW;
    FREE_AND_COPY_HASH(event->name, "Python");
    FREE_AND_COPY_HASH(event->race, "events/python_unit_actor_callbacks.py");
    FREE_AND_COPY_HASH(event->slaying, "destroy_target_reclaim");
    object_insert_into(event, head, INS_NO_MERGE);
    packet_struct *select = packet_new(SERVER_CMD_TARGET, 8, 0);
    packet_writer_write_uint8(select, CMD_TARGET_MAPXY);
    packet_writer_write_uint8(select, cs->mapx_2 + 1);
    packet_writer_write_uint8(select, cs->mapy_2);
    packet_writer_write_int8(select, 0);
    packet_writer_write_uint32(select, head_count);
    socket_buffer_clear(cs);
    uint64_t reclamation = object_reclamation_epoch();
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert(!object_reclamation_is_current(reclamation));
    for (mempool_puddle_struct *puddle = pool->puddlelist[0]; puddle != NULL; puddle = puddle->next) {
        ck_assert_ptr_ne(puddle->first_chunk, storage);
    }
    ck_assert_ptr_eq(pl->target_object, observer);
    ck_assert_uint_eq(pl->target_object_count, 0);
    ck_assert(cs->target_select_admitted);
    ck_assert_int_eq(cs->target_select_tick, pticks);
    packet_struct *reply = queued_command_find(cs, CLIENT_CMD_TARGET);
    ck_assert_ptr_nonnull(reply);
    packet_reader_t reader;
    packet_reader_init(&reader, reply->data, reply->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), CMD_TARGET_SELF);
    socket_buffer_clear(cs);
    uint64_t queries = los_action_camera_queries_for_test();
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert_uint_eq(los_action_camera_queries_for_test(), queries);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_TARGET));
    packet_free(select);
}
END_TEST

/* A published nonzero actor exercises actual perception and reply work. */
START_TEST(test_target_replays_are_bounded_per_connection_tick) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    pl->tli = 1;
    object *actor = arch_get("kobold");
    actor->x = 13;
    actor->y = 12;
    actor = object_insert_map(actor, map, NULL, 0);
    ck_assert_ptr_nonnull(actor);
    ck_assert_uint_ne(actor->count, 0);
    draw_client_map(op);
    socket_buffer_clear(cs);
    packet_struct *select = packet_new(SERVER_CMD_TARGET, 8, 0);
    packet_writer_write_uint8(select, CMD_TARGET_MAPXY);
    packet_writer_write_uint8(select, cs->mapx_2 + 1);
    packet_writer_write_uint8(select, cs->mapy_2);
    packet_writer_write_int8(select, 0);
    packet_writer_write_uint32(select, actor->count);
    /* Tick zero and malformed input must not accidentally exhaust admission. */
    pticks = 0;
    socket_command_target(cs, pl, select->data, select->len - 1, 0);
    ck_assert(!cs->target_select_admitted);
    uint64_t queries = los_action_camera_queries_for_test();
    uint64_t cells = los_action_camera_cells_for_test();
    uint64_t floods = los_action_camera_flood_cells_for_test();
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, actor);
    ck_assert_uint_eq(pl->target_object_count, actor->count);
    ck_assert_uint_eq(los_action_camera_queries_for_test() - queries, 2);
    /* Two independent fresh authorizations inspect only an empty column. */
    ck_assert_uint_le(los_action_camera_cells_for_test() - cells, 50);
    ck_assert_uint_eq(los_action_camera_flood_cells_for_test(), floods);
    queries = los_action_camera_queries_for_test();
    cells = los_action_camera_cells_for_test();
    socket_buffer_clear(cs);
    for (int i = 0; i < 1000; i++) {
        socket_command_target(cs, pl, select->data, select->len, 0);
    }
    ck_assert_uint_eq(los_action_camera_queries_for_test(), queries);
    ck_assert_uint_eq(los_action_camera_cells_for_test(), cells);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_TARGET));
    ck_assert_ptr_eq(pl->target_object, actor);
    /* CLEAR never waits and cannot replenish SELECT's allowance. */
    uint8_t clear = CMD_TARGET_CLEAR;
    socket_command_target(cs, pl, &clear, 1, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_uint_eq(pl->target_object_count, 0);
    socket_buffer_clear(cs);
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_TARGET));
    ck_assert_uint_eq(los_action_camera_queries_for_test(), queries);
    /* A normal next-tick selection still obtains fresh authority. */
    pticks++;
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, actor);
    ck_assert_uint_eq(los_action_camera_queries_for_test(), queries + 2);
    /* A zero actor count consumes admission and never acts as a wildcard. */
    pticks++;
    uint8_t zero[8];
    memcpy(zero, select->data, sizeof(zero));
    memset(zero + 4, 0, 4);
    socket_command_target(cs, pl, zero, sizeof(zero), 0);
    ck_assert_ptr_eq(pl->target_object, op);
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    /* Another connection has its own allowance in the same simulation tick. */
    object *other;
    mapstruct *other_map;
    check_setup_env_pl(&other_map, &other);
    player *other_pl = CONTR(other);
    ck_assert(!other_pl->cs->target_select_admitted);
    socket_buffer_clear(other_pl->cs);
    socket_command_target(other_pl->cs, other_pl, zero, sizeof(zero), 0);
    ck_assert(other_pl->cs->target_select_admitted);
    ck_assert_ptr_nonnull(queued_command_find(other_pl->cs, CLIENT_CMD_TARGET));
    /* Revoking the publication cannot reset connection admission. */
    target_map_publication_forget_socket(cs, map);
    ck_assert(cs->target_select_admitted);
    ck_assert_int_eq(cs->target_select_tick, pticks);
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    /* No dropped request is pending when its actor is torn down. */
    object_remove(actor, 0);
    object_destroy(actor);
    pticks++;
    socket_command_target(cs, pl, select->data, select->len, 0);
    ck_assert_ptr_eq(pl->target_object, op);
    packet_free(select);
}
END_TEST

static object *request_talk_npc(mapstruct *map, int x, int y) {
    object *npc = arch_get("kobold");
    npc->x = x;
    npc->y = y;
    FREE_AND_COPY_HASH(npc->msg, "Talk fixture");
    monster_data_init(npc);
    npc = object_insert_map(npc, map, NULL, 0);
    ck_assert_ptr_nonnull(npc);
    return npc;
}

static packet_struct *request_talk_packet(socket_struct *cs, uint32_t count) {
    packet_struct *packet = packet_new(SERVER_CMD_TALK, 32, 32);
    packet_writer_write_uint8(packet, CMD_TALK_NPC_TARGET);
    packet_writer_write_uint8(packet, cs->mapx_2 + 1);
    packet_writer_write_uint8(packet, cs->mapy_2);
    packet_writer_write_int8(packet, 0);
    packet_writer_write_uint32(packet, count);
    packet_writer_write_cstring(packet, "hello");
    return packet;
}

START_TEST(test_talk_target_binds_actor_without_selection_acknowledgement) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    pl->tli = 1;
    object *old = request_talk_npc(map, 12, 13);
    object *npc = request_talk_npc(map, 13, 12);
    draw_client_map(op);
    pl->target_object = old;
    pl->target_object_count = old->count;
    cs->target_select_admitted = true;
    cs->target_select_tick = pticks;
    packet_struct *packet = request_talk_packet(cs, npc->count);
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_eq(pl->talking_to, npc);
    ck_assert_uint_eq(pl->talking_to_count, npc->count);
    ck_assert_ptr_eq(pl->target_object, npc);
    /* Typed talk keeps its existing selected-NPC behavior and old layout. */
    pl->target_object = old;
    pl->target_object_count = old->count;
    uint8_t legacy[] = {CMD_TALK_NPC, 'h', 'e', 'l', 'l', 'o', 0};
    socket_command_talk(cs, pl, legacy, sizeof(legacy), 0);
    ck_assert_ptr_eq(pl->talking_to, old);
    packet_free(packet);
}
END_TEST

START_TEST(test_talk_target_rejects_stale_identity_without_nearby_fallback) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    pl->tli = 1;
    object *nearby = request_talk_npc(map, 12, 13);
    object *npc = request_talk_npc(map, 13, 12);
    draw_client_map(op);
    pl->target_object = nearby;
    pl->target_object_count = nearby->count;
    packet_struct *packet = request_talk_packet(cs, npc->count);
    /* Even if the same actor remains nearby, its stale clicked cell is rejected. */
    object_remove(npc, 0);
    npc->y = 13;
    npc = object_insert_map(npc, map, NULL, 0);
    ck_assert_ptr_nonnull(npc);
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_null(pl->talking_to);
    ck_assert_ptr_eq(pl->target_object, nearby);
    object_remove(npc, 0);
    object_destroy(npc);
    /* A replacement at the old clicked coordinate must not inherit its count. */
    request_talk_npc(map, 13, 12);
    draw_client_map(op);
    pticks++;
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_null(pl->talking_to);
    ck_assert_ptr_eq(pl->target_object, nearby);
    packet_free(packet);
}
END_TEST

START_TEST(test_talk_target_requires_complete_frame_before_admission) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    packet_struct *packet = request_talk_packet(cs, UINT32_MAX);
    float speed = op->speed_left;
    uint64_t queries = los_action_camera_queries_for_test();
    for (size_t len = 1; len < packet->len; len++) {
        socket_command_talk(cs, pl, packet->data, len, 0);
        ck_assert(!cs->talk_target_admitted);
        ck_assert(op->speed_left == speed);
    }
    packet_writer_write_uint8(packet, 0);
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert(!cs->talk_target_admitted);
    packet->len--;
    const uint8_t invalid[][8] = {
        {CMD_TALK_NPC_TARGET, 255, 0, 0, 0, 0, 0, 1},
        {CMD_TALK_NPC_TARGET, 0, 255, 0, 0, 0, 0, 1},
        {CMD_TALK_NPC_TARGET, 0, 0, MAP2_MAX_DEPTH + 1, 0, 0, 0, 1},
        {CMD_TALK_NPC_TARGET, 0, 0, (uint8_t)(-MAP2_MAX_DEPTH - 1), 0, 0, 0, 1},
        {CMD_TALK_NPC_TARGET, 0, 0, 0, 0, 0, 0, 0},
    };
    for (size_t i = 0; i < arraysize(invalid); i++) {
        memcpy(packet->data, invalid[i], sizeof(invalid[i]));
        socket_command_talk(cs, pl, packet->data, packet->len, 0);
        ck_assert(!cs->talk_target_admitted);
    }
    ck_assert(op->speed_left == speed);
    ck_assert_uint_eq(los_action_camera_queries_for_test(), queries);
    packet_free(packet);
}
END_TEST

START_TEST(test_talk_target_message_bounds_are_transactional) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    packet_struct *packet = request_talk_packet(cs, UINT32_MAX);
    packet->len = TALK_NPC_TARGET_FIXED_SIZE;
    packet_writer_write_uint8(packet, 0);
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert(!cs->talk_target_admitted);
    packet->len = TALK_NPC_TARGET_FIXED_SIZE;
    packet_writer_write_cstring(packet, " \t ");
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert(!cs->talk_target_admitted);
    packet->len = TALK_NPC_TARGET_FIXED_SIZE;
    for (size_t i = 0; i <= TALK_NPC_TARGET_MESSAGE_MAX; i++) {
        packet_writer_write_uint8(packet, 'a');
    }
    packet_writer_write_uint8(packet, 0);
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert(!cs->talk_target_admitted);
    packet->len--;
    packet->data[packet->len - 1] = 0;
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert(cs->talk_target_admitted);
    ck_assert_ptr_null(pl->talking_to);
    packet_free(packet);
}
END_TEST

START_TEST(test_talk_target_publication_range_and_replay_budget) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    pl->tli = 1;
    object *npc = request_talk_npc(map, 13, 12);
    packet_struct *packet = request_talk_packet(cs, npc->count);
    /* A valid unpublished request consumes admission without acquiring an actor. */
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert(cs->talk_target_admitted);
    ck_assert_ptr_null(pl->talking_to);
    draw_client_map(op);
    uint64_t queries = los_action_camera_queries_for_test();
    float speed = op->speed_left;
    for (int i = 0; i < 1000; i++) {
        socket_command_talk(cs, pl, packet->data, packet->len, 0);
    }
    ck_assert_uint_eq(los_action_camera_queries_for_test(), queries);
    ck_assert(op->speed_left == speed);
    ck_assert_ptr_null(pl->talking_to);
    pticks++;
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_eq(pl->talking_to, npc);
    ck_assert_uint_gt(los_action_camera_queries_for_test(), queries);
    pl->talking_to = NULL;
    pl->talking_to_count = 0;
    /* A published actor must still pass fresh visibility when the action runs. */
    SET_FLAG(npc, FLAG_HIDDEN);
    pticks++;
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_null(pl->talking_to);
    CLEAR_FLAG(npc, FLAG_HIDDEN);
    /* A valid count cannot authorize another depth or a withdrawn publication. */
    pticks++;
    packet->data[3] = 1;
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_null(pl->talking_to);
    packet->data[3] = 0;
    target_map_publication_forget_socket(cs, map);
    pticks++;
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_null(pl->talking_to);
    /* Publication of a distant same-level NPC grants visibility, not talk range. */
    object_remove(npc, 0);
    npc->x = 20;
    npc = object_insert_map(npc, map, NULL, 0);
    ck_assert_ptr_nonnull(npc);
    draw_client_map(op);
    packet->data[1] = cs->mapx_2 + 8;
    pticks++;
    socket_command_talk(cs, pl, packet->data, packet->len, 0);
    ck_assert_ptr_null(pl->talking_to);
    packet_free(packet);
}
END_TEST

START_TEST(test_target_admission_is_reset_on_connection_initialization) {
    socket_struct *cs = xcalloc(1, sizeof(*cs));
    cs->sc = socket_create("127.0.0.1", 13327, SOCKET_ROLE_SERVER, false);
    ck_assert_ptr_nonnull(cs->sc);
    cs->target_select_admitted = true;
    cs->target_select_tick = pticks;
    cs->talk_target_admitted = true;
    cs->talk_target_tick = pticks;
    ck_assert(init_connection(cs));
    ck_assert(!cs->target_select_admitted);
    ck_assert(!cs->talk_target_admitted);
    ck_assert_ptr_null(cs->target_map_published_map);
    free_newsocket(cs);
}
END_TEST

START_TEST(test_wizardry_level_change_refreshes_spell_cost_once) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    object *spell = object_insert_into(arch_get("spell_frostbolt"), pl, 0);
    ck_assert_ptr_nonnull(spell);
    ck_assert_int_eq(spell->type, SPELL);

    CONTR(pl)->last_spell_cost_level = CONTR(pl)->skill_ptr[SK_WIZARDRY_SPELLS]->level;
    socket_buffer_clear(CONTR(pl)->cs);
    CONTR(pl)->skill_ptr[SK_WIZARDRY_SPELLS]->level++;

    esrv_update_stats(CONTR(pl));
    ck_assert_uint_eq(queued_command_count(CONTR(pl)->cs, CLIENT_CMD_ITEM_UPDATE), 1);

    socket_buffer_clear(CONTR(pl)->cs);
    esrv_update_stats(CONTR(pl));
    ck_assert_uint_eq(queued_command_count(CONTR(pl)->cs, CLIENT_CMD_ITEM_UPDATE), 0);
}
END_TEST

START_TEST(test_setup_round_trip_uses_current_option_ids) {
    mapstruct *map;
    object *pl;

    ck_assert_uint_eq(CMD_SETUP_SOUND, 0);
    ck_assert_uint_eq(CMD_SETUP_MAPSIZE, 1);
    ck_assert_uint_eq(CMD_SETUP_DATA_URL, 2);
    /* Setup subtype 3 is permanently reserved after access-code migration. */
    ck_assert_uint_eq(CMD_SETUP_ASSET_TRANSPORT, 4);
    ck_assert_uint_eq(CMD_SETUP_CONNECTION_MODE, 5);
    ck_assert_uint_ge(SOCKET_VERSION, ASSET_TRANSPORT_FACE_BATCH_VERSION);
    ck_assert_uint_eq(ASSET_TRANSPORT_CAP_ALL,
                      ASSET_TRANSPORT_CAP_GENERIC | ASSET_TRANSPORT_CAP_FACE_BATCH);

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;
    cs->asset_transport_capabilities = ASSET_TRANSPORT_CAP_ALL;
    uint8_t request[] = {CMD_SETUP_SOUND, 1, CMD_SETUP_MAPSIZE, 13, 15, CMD_SETUP_ASSET_TRANSPORT};
    socket_buffer_clear(cs);

    socket_command_setup(cs, CONTR(pl), request, sizeof(request), 0);

    packet_struct *response = queued_command_find(cs, CLIENT_CMD_SETUP);
    ck_assert_ptr_nonnull(response);

    packet_reader_t reader;
    packet_reader_init(&reader, response->data, response->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), CMD_SETUP_SOUND);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), 1);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), CMD_SETUP_MAPSIZE);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), 13);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), 15);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), CMD_SETUP_ASSET_TRANSPORT);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader),
                      ASSET_TRANSPORT_CAP_ALL | ASSET_TRANSPORT_CAP_MAP_GEOMETRY);
    ck_assert(packet_reader_finish(&reader));
    ck_assert_uint_eq(cs->sound, 1);
    ck_assert_int_eq(cs->mapx, 13);
    ck_assert_int_eq(cs->mapy, 15);

    settings.map_area = false;
    socket_buffer_clear(cs);
    socket_command_setup(cs, CONTR(pl), &request[5], 1, 0);
    response = queued_command_find(cs, CLIENT_CMD_SETUP);
    ck_assert_ptr_nonnull(response);
    ck_assert_uint_eq(response->data[1], ASSET_TRANSPORT_CAP_ALL);
    settings.map_area = true;
}
END_TEST

START_TEST(test_setup_rejects_unknown_option) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;
    uint8_t request[] = {UINT8_MAX};
    socket_buffer_clear(cs);

    socket_command_setup(cs, CONTR(pl), request, sizeof(request), 0);

    ck_assert_int_eq(cs->state, ST_ZOMBIE);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_SETUP));
}
END_TEST

START_TEST(test_initial_setup_completion_is_transactional) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;
    cs->state = ST_LOGIN;
    cs->socket_version = SOCKET_VERSION;
    cs->setup_completed = false;
    settings.access_required = false;
    socket_buffer_clear(cs);

    uint8_t truncated[] = {CMD_SETUP_MAPSIZE, 13};
    socket_command_setup(cs, CONTR(pl), truncated, sizeof(truncated), 0);
    ck_assert(!cs->setup_completed);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_SETUP));

    uint8_t valid[] = {CMD_SETUP_MAPSIZE, 13, 15};
    socket_command_setup(cs, CONTR(pl), valid, sizeof(valid), 0);
    ck_assert(cs->setup_completed);
    ck_assert_ptr_nonnull(queued_command_find(cs, CLIENT_CMD_SETUP));
}
END_TEST

START_TEST(test_retired_join_password_setup_is_rejected) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;
    cs->state = ST_LOGIN;
    cs->socket_version = SOCKET_VERSION;
    cs->setup_completed = false;
    cs->access_authenticated = false;
    settings.access_required = true;
    socket_buffer_clear(cs);
    uint8_t retired[] = {3, 'o', 'l', 'd', 0};
    socket_command_setup(cs, CONTR(pl), retired, sizeof(retired), 0);
    ck_assert_int_eq(cs->state, ST_ZOMBIE);
    ck_assert(!cs->setup_completed);
    ck_assert(!cs->access_authenticated);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_SETUP));
    settings.access_required = false;
}
END_TEST

START_TEST(test_command_policy_covers_every_connection_phase) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;

    for (size_t join_required = 0; join_required < 2; join_required++) {
        settings.access_required = join_required != 0;

        for (size_t phase_index = 0; phase_index < arraysize(command_phases); phase_index++) {
            const command_phase_t *phase = &command_phases[phase_index];
            cs->state = phase->state;
            cs->socket_version = phase->socket_version;
            cs->setup_completed = phase->setup_completed;
            cs->access_authenticated = phase->access_authenticated;

            for (size_t command = 0; command < arraysize(command_policy_expectations); command++) {
                const command_policy_expectation_t *expectation =
                    &command_policy_expectations[command];
                unsigned int allowed = join_required ? expectation->with_access_code
                                                     : expectation->without_access_code;
                bool expected = (allowed & phase->mask) != 0;
                bool actual = socket_server_command_phase_allowed(cs, (uint8_t)command);
                ck_assert_msg(actual == expected,
                              "%s was unexpectedly %s in phase %s with access code %s",
                              expectation->name,
                              actual ? "allowed" : "rejected",
                              phase->name,
                              join_required ? "enabled" : "disabled");
            }
        }
    }
}
END_TEST

START_TEST(test_out_of_order_player_command_is_not_queued) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;
    settings.access_required = false;
    uint8_t request[] = {SERVER_CMD_MOVE};

    cs->state = ST_LOGIN;
    cs->socket_version = 0;
    cs->setup_completed = false;
    ck_assert(socket_server_handle_command(cs, NULL, request, sizeof(request)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);

    cs->state = ST_PLAYING;
    cs->socket_version = SOCKET_VERSION;
    cs->setup_completed = true;
    ck_assert(!socket_server_handle_command(cs, NULL, request, sizeof(request)));
}
END_TEST

START_TEST(test_clear_immediately_discards_queued_commands_and_stops_run) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    pl->run_on = 1;

    const uint8_t move[] = {6, 1, 0, 0, 0, 1};
    const uint8_t apply[] = {0xaa, 0xbb};
    command_queue_append(cs, SERVER_CMD_MOVE, move, sizeof(move));
    command_queue_append(cs, SERVER_CMD_ITEM_APPLY, apply, sizeof(apply));
    ck_assert_uint_gt(cs->packet_recv_cmd->len, 0);

    uint8_t request[] = {SERVER_CMD_CLEAR};
    ck_assert(socket_server_handle_command(cs, NULL, request, sizeof(request)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);
    ck_assert_uint_eq(pl->run_on, 0);
}
END_TEST

START_TEST(test_scoped_clear_replaces_only_queued_movement_stream) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    const uint8_t direct_move[] = {6, 0, 0, 0, 0, 0};
    const uint8_t ordered_move[] = {8, 0, 0, 0, 0, 1};
    const uint8_t move_west[] = {4, 1, 0, 0, 0, 2};
    const uint8_t move_south[] = {2, 1, 0, 0, 0, 2};
    const uint8_t apply[] = {0xaa, 0xbb};
    const uint8_t fire[] = {8, 0, 0, 0, 0, 0, 0, 0, 2};
    const uint8_t combat[] = {1};
    command_queue_append(cs, SERVER_CMD_MOVE, direct_move, sizeof(direct_move));
    command_queue_append(cs, SERVER_CMD_MOVE, ordered_move, sizeof(ordered_move));
    command_queue_append(cs, SERVER_CMD_MOVE, move_west, sizeof(move_west));
    command_queue_append(cs, SERVER_CMD_ITEM_APPLY, apply, sizeof(apply));
    command_queue_append(cs, SERVER_CMD_FIRE, fire, sizeof(fire));
    command_queue_append(cs, SERVER_CMD_MOVE, move_south, sizeof(move_south));
    command_queue_append(cs, SERVER_CMD_COMBAT, combat, sizeof(combat));

    packet_struct *expected = packet_new(0, 64, 64);
    command_frame_append(expected, SERVER_CMD_MOVE, direct_move, sizeof(direct_move));
    command_frame_append(expected, SERVER_CMD_MOVE, ordered_move, sizeof(ordered_move));
    command_frame_append(expected, UINT8_MAX, move_west, sizeof(move_west));
    command_frame_append(expected, SERVER_CMD_ITEM_APPLY, apply, sizeof(apply));
    command_frame_append(expected, SERVER_CMD_FIRE, fire, sizeof(fire));
    command_frame_append(expected, UINT8_MAX, move_south, sizeof(move_south));
    command_frame_append(expected, SERVER_CMD_COMBAT, combat, sizeof(combat));

    player_path_add(pl, op->map, op->x, op->y);
    ck_assert_ptr_nonnull(pl->move_path);
    pl->run_on = 1;
    uint8_t request[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 2};
    ck_assert(socket_server_handle_command(cs, NULL, request, sizeof(request)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, expected->len);
    ck_assert_mem_eq(cs->packet_recv_cmd->data, expected->data, expected->len);
    ck_assert_ptr_null(pl->move_path);
    ck_assert_uint_eq(pl->run_on, 0);
    packet_free(expected);
}
END_TEST

START_TEST(test_scoped_clear_replaces_only_untagged_directional_fire) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    const uint8_t direct_fire[] = {8, 0, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t older_fire[] = {7, 0, 0, 0, 0, 0, 0, 0, 2};
    const uint8_t current_fire[] = {6, 0, 0, 0, 0, 0, 0, 0, 3};
    const uint8_t tagged_fire[] = {5, 0, 0, 0, 42, 0, 0, 0, 0};
    const uint8_t move[] = {6, 1, 0, 0, 0, 3};
    const uint8_t apply[] = {0xaa};
    command_queue_append(cs, SERVER_CMD_FIRE, direct_fire, sizeof(direct_fire));
    command_queue_append(cs, SERVER_CMD_FIRE, older_fire, sizeof(older_fire));
    command_queue_append(cs, SERVER_CMD_FIRE, current_fire, sizeof(current_fire));
    command_queue_append(cs, SERVER_CMD_MOVE, move, sizeof(move));
    command_queue_append(cs, SERVER_CMD_FIRE, tagged_fire, sizeof(tagged_fire));
    command_queue_append(cs, SERVER_CMD_ITEM_APPLY, apply, sizeof(apply));

    packet_struct *expected = packet_new(0, 64, 64);
    command_frame_append(expected, SERVER_CMD_FIRE, direct_fire, sizeof(direct_fire));
    command_frame_append(expected, SERVER_CMD_FIRE, older_fire, sizeof(older_fire));
    command_frame_append(expected, UINT8_MAX, current_fire, sizeof(current_fire));
    command_frame_append(expected, SERVER_CMD_MOVE, move, sizeof(move));
    command_frame_append(expected, SERVER_CMD_FIRE, tagged_fire, sizeof(tagged_fire));
    command_frame_append(expected, SERVER_CMD_ITEM_APPLY, apply, sizeof(apply));

    pl->run_on = 1;
    uint8_t request[] = {SERVER_CMD_CLEAR, SERVER_CMD_FIRE, 0, 0, 0, 3};
    ck_assert(socket_server_handle_command(cs, NULL, request, sizeof(request)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, expected->len);
    ck_assert_mem_eq(cs->packet_recv_cmd->data, expected->data, expected->len);
    ck_assert_uint_eq(pl->run_on, 1);
    packet_free(expected);
}
END_TEST

START_TEST(test_zero_and_stale_scoped_clears_preserve_movement_state) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    const uint8_t move[] = {6, 1, 0, 0, 0, 2};
    command_queue_append(cs, SERVER_CMD_MOVE, move, sizeof(move));
    packet_struct *expected = packet_dup(cs->packet_recv_cmd);
    player_path_add(pl, op->map, op->x, op->y);
    ck_assert_ptr_nonnull(pl->move_path);
    pl->run_on = 1;

    uint8_t zero[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 0};
    ck_assert(socket_server_handle_command(cs, NULL, zero, sizeof(zero)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, expected->len);
    ck_assert_mem_eq(cs->packet_recv_cmd->data, expected->data, expected->len);
    ck_assert_ptr_nonnull(pl->move_path);
    ck_assert_uint_eq(pl->run_on, 1);

    uint8_t stale[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 1};
    ck_assert(socket_server_handle_command(cs, NULL, stale, sizeof(stale)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, expected->len);
    ck_assert_mem_eq(cs->packet_recv_cmd->data, expected->data, expected->len);
    ck_assert_ptr_nonnull(pl->move_path);
    ck_assert_uint_eq(pl->run_on, 1);
    packet_free(expected);
}
END_TEST

START_TEST(test_invalid_scoped_clear_preserves_queued_commands) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    socket_struct *cs = CONTR(op)->cs;
    const uint8_t move[] = {6, 1, 0, 0, 0, 2};
    command_queue_append(cs, SERVER_CMD_MOVE, move, sizeof(move));
    packet_struct *expected = packet_dup(cs->packet_recv_cmd);

    uint8_t unsupported[] = {SERVER_CMD_CLEAR, SERVER_CMD_ITEM_APPLY, 0, 0, 0, 2};
    ck_assert(socket_server_handle_command(cs, NULL, unsupported, sizeof(unsupported)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, expected->len);
    ck_assert_mem_eq(cs->packet_recv_cmd->data, expected->data, expected->len);

    uint8_t trailing[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 2, 0};
    ck_assert(socket_server_handle_command(cs, NULL, trailing, sizeof(trailing)));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, expected->len);
    ck_assert_mem_eq(cs->packet_recv_cmd->data, expected->data, expected->len);

    ck_assert_uint_eq(cs->movement_stream_move.entries_num, 1);
    cs->movement_stream_move.entries[0].offset += cs->packet_recv_cmd->len;
    ck_assert(!socket_server_command_queue_clear_stream(cs, SERVER_CMD_MOVE, 2));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, expected->len);
    ck_assert_mem_eq(cs->packet_recv_cmd->data, expected->data, expected->len);
    packet_free(expected);
}
END_TEST

START_TEST(test_direction_zero_move_clears_deferred_path) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    player_path_add(pl, op->map, op->x, op->y);
    ck_assert_ptr_nonnull(pl->move_path);
    pl->run_on = 1;

    uint8_t request[] = {SERVER_CMD_MOVE, 0, 0, 0, 0, 0, 0};
    ck_assert(socket_server_handle_command(pl->cs, pl, request, sizeof(request)));
    ck_assert_ptr_null(pl->move_path);
    ck_assert_uint_eq(pl->run_on, 0);
}
END_TEST

START_TEST(test_replacement_tombstones_do_not_delay_latest_direction) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    const uint8_t old_move[] = {4, 0, 0, 0, 0, 7};
    const uint8_t new_move[] = {3, 0, 0, 0, 0, 7};
    /* More tombstones than one tick's normal player-command budget. */
    for (size_t i = 0; i < 32; i++) {
        command_queue_append(cs, SERVER_CMD_MOVE, old_move, sizeof(old_move));
    }
    uint8_t clear[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 7};
    ck_assert(socket_server_handle_command(cs, NULL, clear, sizeof(clear)));
    command_queue_append(cs, SERVER_CMD_MOVE, new_move, sizeof(new_move));

    int old_x = op->x;
    pl->ob->speed_left = -1.0f;
    socket_server_handle_client(pl);
    ck_assert_int_eq(op->x, old_x);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, sizeof(new_move) + 3);

    pl->ob->speed_left = 100.0f;
    socket_server_handle_client(pl);
    ck_assert_int_eq(op->x, old_x + 1);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);
}
END_TEST

START_TEST(test_quick_running_tap_executes_before_ordered_stop) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    const uint8_t move[] = {3, 1, 0, 0, 0, 12};
    const uint8_t stop[] = {0, 0, 0, 0, 0, 0};
    command_queue_append(cs, SERVER_CMD_MOVE, move, sizeof(move));
    command_queue_append(cs, SERVER_CMD_MOVE, stop, sizeof(stop));

    int old_x = op->x;
    op->speed_left = 0.0f;
    socket_server_handle_client(pl);
    ck_assert_int_eq(op->x, old_x + 1);
    ck_assert_uint_eq(pl->run_on, 1);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, sizeof(stop) + 3);

    op->speed_left = 100.0f;
    socket_server_handle_client(pl);
    ck_assert_int_eq(op->x, old_x + 1);
    ck_assert_uint_eq(pl->run_on, 0);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);
}
END_TEST

START_TEST(test_canceled_movement_bytes_do_not_exhaust_live_queue_limit) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    socket_struct *cs = CONTR(op)->cs;
    const uint8_t old_move[] = {4, 0, 0, 0, 0, 9};
    const uint8_t new_move[] = {3, 0, 0, 0, 0, 9};
    uint8_t *item = xcalloc(UINT16_MAX, sizeof(*item));
    item[0] = SERVER_CMD_ITEM_APPLY;

    for (size_t i = 0; i < 32; i++) {
        command_queue_append(cs, SERVER_CMD_MOVE, old_move, sizeof(old_move));
    }
    uint8_t clear[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 9};
    ck_assert(socket_server_handle_command(cs, NULL, clear, sizeof(clear)));
    size_t tombstone_bytes = 32 * (sizeof(old_move) + 3);
    ck_assert_uint_eq(cs->movement_stream_tombstone_bytes, tombstone_bytes);

    size_t live_target = SOCKET_COMMAND_QUEUE_MAX - sizeof(new_move) - 3;
    size_t max_frame = UINT16_MAX + 2U;
    size_t full_frames = live_target / max_frame;
    for (size_t i = 0; i < full_frames; i++) {
        ck_assert(socket_server_command_queue_append(cs, item, UINT16_MAX));
    }
    size_t remainder = live_target - full_frames * max_frame;
    ck_assert_uint_ge(remainder, 3);
    ck_assert(socket_server_command_queue_append(cs, item, remainder - 2));
    ck_assert_uint_eq(cs->packet_recv_cmd->len, live_target + tombstone_bytes);
    ck_assert_uint_gt(cs->packet_recv_cmd->len, SOCKET_COMMAND_QUEUE_MAX);

    command_queue_append(cs, SERVER_CMD_MOVE, new_move, sizeof(new_move));
    ck_assert_uint_eq(cs->movement_stream_tombstone_bytes, tombstone_bytes);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, SOCKET_COMMAND_QUEUE_MAX + tombstone_bytes);
    ck_assert_uint_eq(cs->movement_stream_move.entries_num, 1);

    const uint8_t rejected[] = {SERVER_CMD_ITEM_APPLY};
    ck_assert(!socket_server_command_queue_append(cs, rejected, sizeof(rejected)));
    ck_assert_int_eq(cs->packet_recv_cmd->error, PACKET_ERROR_LIMIT_EXCEEDED);
    socket_server_command_queue_reset(cs);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);
    ck_assert_int_eq(cs->packet_recv_cmd->error, PACKET_ERROR_NONE);
    command_queue_append(cs, SERVER_CMD_MOVE, new_move, sizeof(new_move));
    ck_assert_uint_eq(cs->movement_stream_move.entries_num, 1);
    free(item);
}
END_TEST

START_TEST(test_opposite_scoped_clear_does_not_scan_near_limit_fire_index) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    socket_struct *cs = CONTR(op)->cs;
    const uint8_t fire[] = {8, 0, 0, 0, 0, 0, 0, 0, 11};
    const size_t frame_len = sizeof(fire) + 3;
    const size_t entries = SOCKET_COMMAND_QUEUE_MAX / frame_len;

    packet_free(cs->packet_recv_cmd);
    cs->packet_recv_cmd = packet_new(0, entries * frame_len, 0);
    cs->packet_recv_cmd->len = entries * frame_len;
    cs->movement_stream_epoch = 11;
    cs->movement_stream_fire.entries = xcalloc(entries, sizeof(*cs->movement_stream_fire.entries));
    cs->movement_stream_fire.entries_num = entries;
    cs->movement_stream_fire.entries_size = entries;
    for (size_t i = 0; i < entries; i++) {
        size_t offset = i * frame_len;
        cs->packet_recv_cmd->data[offset] = 0;
        cs->packet_recv_cmd->data[offset + 1] = sizeof(fire) + 1;
        cs->packet_recv_cmd->data[offset + 2] = SERVER_CMD_FIRE;
        memcpy(cs->packet_recv_cmd->data + offset + 3, fire, sizeof(fire));
        cs->movement_stream_fire.entries[i].offset = offset + 2;
    }
    ck_assert_uint_eq(cs->movement_stream_move.entries_num, 0);
    ck_assert_uint_eq(cs->movement_stream_fire.entries_num, entries);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, entries * frame_len);

    uint8_t clear[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 11};
    for (size_t i = 0; i < 384; i++) {
        ck_assert(socket_server_handle_command(cs, NULL, clear, sizeof(clear)));
    }
    ck_assert_uint_eq(cs->movement_stream_move.entries_num, 0);
    ck_assert_uint_eq(cs->movement_stream_fire.entries_num, entries);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, entries * frame_len);
    ck_assert_uint_eq(cs->movement_stream_tombstone_bytes, 0);
}
END_TEST

START_TEST(test_move_and_fire_require_exact_v1078_payloads) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    pl->run_on = 0;
    uint32_t action_attack = pl->action_attack;

    uint8_t move_short[] = {SERVER_CMD_MOVE, 6, 1, 0, 0, 0};
    uint8_t move_trailing[] = {SERVER_CMD_MOVE, 6, 1, 0, 0, 0, 4, 0};
    uint8_t fire_short[] = {SERVER_CMD_FIRE, 6, 0, 0, 0, 0, 0, 0, 0};
    uint8_t fire_trailing[] = {SERVER_CMD_FIRE, 6, 0, 0, 0, 0, 0, 0, 0, 4, 0};
    ck_assert(socket_server_handle_command(cs, pl, move_short, sizeof(move_short)));
    ck_assert(socket_server_handle_command(cs, pl, move_trailing, sizeof(move_trailing)));
    ck_assert(socket_server_handle_command(cs, pl, fire_short, sizeof(fire_short)));
    ck_assert(socket_server_handle_command(cs, pl, fire_trailing, sizeof(fire_trailing)));
    ck_assert_uint_eq(pl->run_on, 0);
    ck_assert_uint_eq(pl->action_attack, action_attack);

    ck_assert(socket_server_command_queue_append(cs, move_trailing, sizeof(move_trailing)));
    ck_assert(socket_server_command_queue_append(cs, fire_trailing, sizeof(fire_trailing)));
    ck_assert_uint_eq(cs->movement_stream_move.entries_num, 0);
    ck_assert_uint_eq(cs->movement_stream_fire.entries_num, 0);
    op->speed_left = 100.0f;
    socket_server_handle_client(pl);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);
    ck_assert_uint_eq(pl->run_on, 0);
    ck_assert_uint_eq(pl->action_attack, action_attack);
}
END_TEST

START_TEST(test_malformed_tombstone_queue_is_discarded_safely) {
    mapstruct *map;
    object *op;

    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    const uint8_t move[] = {4, 0, 0, 0, 0, 7};
    command_queue_append(cs, SERVER_CMD_MOVE, move, sizeof(move));
    uint8_t clear[] = {SERVER_CMD_CLEAR, SERVER_CMD_MOVE, 0, 0, 0, 7};
    ck_assert(socket_server_handle_command(cs, NULL, clear, sizeof(clear)));
    ck_assert_uint_gt(cs->movement_stream_tombstone_bytes, 0);

    cs->packet_recv_cmd->data[0] = 0;
    cs->packet_recv_cmd->data[1] = 0;
    socket_server_handle_client(pl);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);
    ck_assert_uint_eq(cs->movement_stream_tombstone_bytes, 0);
}
END_TEST

START_TEST(test_only_valid_post_setup_activity_refreshes_login_deadline) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;
    settings.access_required = false;
    uint8_t keepalive[] = {SERVER_CMD_KEEPALIVE};

    cs->state = ST_LOGIN;
    cs->socket_version = SOCKET_VERSION;
    cs->setup_completed = true;
    cs->login_deadline = (server_monotonic_t){1};
    ck_assert(socket_server_handle_command(cs, NULL, keepalive, sizeof(keepalive)));
    ck_assert_uint_gt(cs->login_deadline.microseconds, 1);

    cs->setup_completed = false;
    cs->login_deadline = (server_monotonic_t){1};
    ck_assert(socket_server_handle_command(cs, NULL, keepalive, sizeof(keepalive)));
    ck_assert_uint_eq(cs->login_deadline.microseconds, 1);

    uint8_t player_command[] = {SERVER_CMD_MOVE};
    ck_assert(socket_server_handle_command(cs, NULL, player_command, sizeof(player_command)));
    ck_assert_uint_eq(cs->login_deadline.microseconds, 1);
}
END_TEST

START_TEST(test_access_busy_retains_received_and_queued_frames) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    bool saved_required = settings.access_required;
    settings.access_required = true;
    cs->access_authenticated = true;
    cs->access_policy_sent = true;
    cs->access_transport_authenticated = true;
    cs->socket_version = SOCKET_VERSION;
    cs->setup_completed = true;
    cs->state = ST_PLAYING;
    op->speed_left = 1;
    const uint8_t frame[] = {0, 5, SERVER_CMD_KEEPALIVE, 0, 0, 0, 7};
    ck_assert_uint_ge(cs->packet_recv->size, sizeof(frame));
    memcpy(cs->packet_recv->data, frame, sizeof(frame));
    cs->packet_recv->len = sizeof(frame);
    socket_buffer_clear(cs);
    access_session_state_t received[] = {ACCESS_SESSION_BUSY, ACCESS_SESSION_VALID};
    access_server_session_sequence_for_test(received, arraysize(received));
    socket_server_process_received_for_test(cs);
    ck_assert_uint_eq(cs->packet_recv->len, sizeof(frame));
    ck_assert_uint_eq(queued_command_count(cs, CLIENT_CMD_KEEPALIVE), 0);
    socket_server_process_received_for_test(cs);
    ck_assert_uint_eq(cs->packet_recv->len, 0);
    ck_assert_uint_eq(queued_command_count(cs, CLIENT_CMD_KEEPALIVE), 1);

    socket_buffer_clear(cs);
    ck_assert(socket_server_command_queue_append(cs, frame + 2, sizeof(frame) - 2));
    /* Authority becomes busy after the loop's preliminary valid check. */
    access_session_state_t queued[] = {ACCESS_SESSION_VALID,
                                       ACCESS_SESSION_BUSY,
                                       ACCESS_SESSION_VALID,
                                       ACCESS_SESSION_VALID};
    access_server_session_sequence_for_test(queued, arraysize(queued));
    socket_server_handle_client(pl);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, sizeof(frame));
    ck_assert_uint_eq(queued_command_count(cs, CLIENT_CMD_KEEPALIVE), 0);
    socket_server_handle_client(pl);
    ck_assert_uint_eq(cs->packet_recv_cmd->len, 0);
    ck_assert_uint_eq(queued_command_count(cs, CLIENT_CMD_KEEPALIVE), 1);
    access_server_session_sequence_for_test(NULL, 0);
    settings.access_required = saved_required;
}
END_TEST

START_TEST(test_access_permissions_follow_the_active_character) {
    char saved[sizeof(settings.default_permission_groups)];
    memcpy(saved, settings.default_permission_groups, sizeof(saved));
    settings.default_permission_groups[0] = '\0';
    socket_struct first = {0}, second = {0};
    player allowed = {0}, denied = {0};
    object allowed_object = {0}, denied_object = {0};
    allowed.ob = &allowed_object;
    denied.ob = &denied_object;
    char *permissions[] = {"access"};
    allowed.cs = &first;
    denied.cs = &second;
    first.state = second.state = ST_PLAYING;
    first.account = second.account = "same-account";
    allowed.cmd_permissions = permissions;
    allowed.num_cmd_permissions = 1;
    ck_assert(socket_access_admin_permitted(&first, &allowed));
    ck_assert(!socket_access_admin_permitted(&second, &denied));
    permissions[0] = "/access";
    ck_assert(socket_access_admin_permitted(&first, &allowed));
    permissions[0] = "[OP]";
    ck_assert(socket_access_admin_permitted(&first, &allowed));
    allowed.num_cmd_permissions = 0;
    ck_assert(!socket_access_admin_permitted(&first, &allowed));
    allowed.num_cmd_permissions = 1;
    ck_assert(socket_access_admin_permitted(&first, &allowed));
    ck_assert(!socket_access_admin_permitted(&first, &denied));
    ck_assert(!socket_access_admin_permitted(&first, NULL));
    first.state = ST_LOGIN;
    ck_assert(!socket_access_admin_permitted(&first, &allowed));
    memcpy(settings.default_permission_groups, saved, sizeof(saved));
}
END_TEST

START_TEST(test_access_revocation_denies_queued_private_result) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    player *pl = CONTR(op);
    socket_struct *cs = pl->cs;
    cs->state = ST_PLAYING;
    bool saved_required = settings.access_required;
    settings.access_required = false;
    char saved[sizeof(settings.default_permission_groups)];
    memcpy(saved, settings.default_permission_groups, sizeof(saved));
    settings.default_permission_groups[0] = '\0';
    const char *request = "{\"schema\":\"atrinik-access-admin-v1\",\"operation\":\"issue\","
                          "\"requestId\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
                          "\"expectedRevision\":\"1\",\"label\":\"fixture\"}";
    const char *secret = "fixture-private-result";
    uint64_t job = access_server_admin_result_for_test(true, request, secret);
    cs->access_admin_job = job;
    cs->access_admin_actor_tag = pl->ob->count;
    socket_buffer_clear(cs);
    socket_access_poll_for_test(cs, pl);
    ck_assert_uint_eq(cs->access_admin_job, 0);
    packet_struct *packet = queued_command_find(cs, CLIENT_CMD_ACCESS_ADMIN_RESULT);
    ck_assert_ptr_nonnull(packet);
    ck_assert_ptr_null(memmem(packet->data, packet->len, secret, strlen(secret)));
    ck_assert_ptr_nonnull(memmem(packet->data, packet->len, "unavailable", 11));
    ck_assert_ptr_nonnull(memmem(packet->data, packet->len,
                                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 32));
    char response[512];
    size_t length = 0;
    ck_assert(!access_server_admin_poll(job, response, sizeof(response), &length));
    /* A root-local callback has its independent peer-credential authority. */
    job = access_server_admin_result_for_test(true, request, secret);
    ck_assert(access_server_admin_poll(job, response, sizeof(response), &length));
    ck_assert_str_eq(response, secret);
    /* A denial at admission cannot become authority merely because a grant was
     * added while that denied operation was queued. */
    job = access_server_admin_result_for_test(false, request, secret);
    ck_assert(access_server_admin_poll_permitted(job, true, response, sizeof(response), &length));
    ck_assert_ptr_null(strstr(response, secret));
    ck_assert_ptr_nonnull(strstr(response, "unavailable"));
    /* Losing the character cancels delivery rather than migrating the response
     * onto the account-selection connection or a different character. */
    object replacement = {0};
    replacement.count = op->count + 1;
    for (unsigned int i = 0; i < 3; i++) {
        cs->access_admin_job = access_server_admin_result_for_test(true, request, secret);
        job = cs->access_admin_job;
        cs->access_admin_actor_tag = op->count;
        pl->ob = i == 2 ? &replacement : op;
        socket_buffer_clear(cs);
        cs->state = i == 0 ? ST_LOGIN : ST_PLAYING;
        socket_access_poll_for_test(cs, i == 1 ? NULL : pl);
        pl->ob = op;
        ck_assert_uint_eq(cs->access_admin_job, 0);
        ck_assert_uint_eq(queued_command_count(cs, CLIENT_CMD_ACCESS_ADMIN_RESULT), 0);
        ck_assert(!access_server_admin_poll(job, response, sizeof(response), &length));
    }
    memcpy(settings.default_permission_groups, saved, sizeof(saved));
    settings.access_required = saved_required;
}
END_TEST

START_TEST(test_keepalive_echoes_identifier) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;
    settings.access_required = false;
    const uint32_t expected_id = UINT32_C(0x12345678);
    uint8_t keepalive[] = {
        SERVER_CMD_KEEPALIVE,
        (uint8_t)(expected_id >> 24),
        (uint8_t)(expected_id >> 16),
        (uint8_t)(expected_id >> 8),
        (uint8_t)expected_id,
    };

    cs->state = ST_LOGIN;
    cs->socket_version = SOCKET_VERSION;
    cs->setup_completed = true;
    socket_buffer_clear(cs);
    ck_assert(socket_server_handle_command(cs, NULL, keepalive, sizeof(keepalive)));
    ck_assert_uint_eq(cs->keepalive, 0);

    packet_struct *response = queued_command_find(cs, CLIENT_CMD_KEEPALIVE);
    ck_assert_ptr_nonnull(response);
    packet_reader_t reader;
    packet_reader_init(&reader, response->data, response->len);
    ck_assert_uint_eq(packet_reader_read_uint32(&reader), expected_id);
    ck_assert(packet_reader_finish(&reader));
}
END_TEST

START_TEST(test_version_requires_exact_match) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    socket_struct *cs = CONTR(pl)->cs;

    socket_buffer_clear(cs);
    cs->state = ST_LOGIN;
    cs->socket_version = 0;
    request_version(cs, CONTR(pl), SOCKET_VERSION - 1);
    ck_assert_int_eq(cs->state, ST_ZOMBIE);
    ck_assert_uint_eq(cs->socket_version, 0);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_VERSION));

    socket_buffer_clear(cs);
    cs->state = ST_LOGIN;
    cs->socket_version = 0;
    request_version(cs, CONTR(pl), SOCKET_VERSION + 1);
    ck_assert_int_eq(cs->state, ST_ZOMBIE);
    ck_assert_uint_eq(cs->socket_version, 0);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_VERSION));

    socket_buffer_clear(cs);
    cs->state = ST_LOGIN;
    cs->socket_version = 0;
    request_version(cs, CONTR(pl), SOCKET_VERSION);
    ck_assert_int_eq(cs->state, ST_ZOMBIE);
    ck_assert_uint_eq(cs->socket_version, 0);
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_VERSION));
    ck_assert_ptr_null(queued_command_find(cs, CLIENT_CMD_ACCESS_POLICY));
}
END_TEST

START_TEST(test_new_and_connected_map_updates_synchronize_world_clock) {
    mapstruct *map = ready_map_name("/shattered_islands/world_0_70", NULL, MAP_NO_DYNAMIC);
    ck_assert_ptr_nonnull(map);
    object *pl = player_get_dummy(NULL, NULL);
    request_move_player(&pl, map, 20, 8);
    socket_struct *cs = CONTR(pl)->cs;
    update_los(pl);
    static const uint8_t updates[] = {
        MAP_UPDATE_CMD_NEW,
        MAP_UPDATE_CMD_SAME,
        MAP_UPDATE_CMD_CONNECTED,
        MAP_UPDATE_CMD_NEW,
    };
    for (size_t i = 0; i < arraysize(updates); i++) {
        socket_buffer_clear(cs);
        CONTR(pl)->map_update_cmd = updates[i];
        CONTR(pl)->map_update_tile = TILED_SOUTH + 1;
        draw_client_map2(pl);
        ck_assert_uint_gt(validate_queued_map_payloads(cs), 0);
        packet_struct *map_packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
        ck_assert_ptr_nonnull(map_packet);
        ck_assert_uint_eq(map_packet->data[0], updates[i]);
        packet_struct *clock_packet = queued_command_payload_find(cs, CLIENT_CMD_MAPSTATS);
        if (updates[i] == MAP_UPDATE_CMD_SAME) {
            ck_assert_ptr_null(clock_packet);
            continue;
        }
        ck_assert_ptr_nonnull(clock_packet);
        packet_reader_t reader;
        packet_reader_init(&reader, clock_packet->data, clock_packet->len);
        ck_assert_uint_eq(packet_reader_read_uint8(&reader), CMD_MAPSTATS_TIME);
        uint64_t expected_seconds = (uint64_t)todtick * 3600 +
                                    (uint64_t)(pticks % PTICKS_PER_CLOCK) * 3600 / PTICKS_PER_CLOCK;
        ck_assert_uint_eq(packet_reader_read_uint64(&reader), expected_seconds);
        ck_assert_uint_gt(packet_reader_read_uint32(&reader), 0);
        ck_assert(packet_reader_finish(&reader));
    }
}
END_TEST

START_TEST(test_brynknot_east_seam_emits_valid_connected_map) {
    mapstruct *west = ready_map_name("/shattered_islands/world_0_68", NULL, 0);
    ck_assert_ptr_nonnull(west);
    mapstruct *east = get_map_from_tiled(west, TILED_EAST);
    ck_assert_ptr_nonnull(east);
    ck_assert_str_eq(east->path, "/shattered_islands/world_1_68");
    object *pl = player_get_dummy(NULL, NULL);
    request_move_player(&pl, west, 23, 18);
    socket_struct *cs = CONTR(pl)->cs;
    char afternoon[] = "15";
    command_settime(NULL, "settime", afternoon);
    socket_buffer_clear(cs);
    draw_client_map(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(cs), 0);
    packet_struct *packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert_uint_eq(packet->data[0], MAP_UPDATE_CMD_NEW);

    request_move_player(&pl, east, 0, 18);
    socket_buffer_clear(cs);
    draw_client_map(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(cs), 0);
    packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert_uint_eq(packet->data[0], MAP_UPDATE_CMD_CONNECTED);
    ck_assert_ptr_eq(CONTR(pl)->last_update, east);

    socket_buffer_clear(cs);
    draw_client_map(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(cs), 0);
    packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert_uint_eq(packet->data[0], MAP_UPDATE_CMD_SAME);
}
END_TEST

/* A ground level whose sky is linked through the map above it must receive
 * daylight once a player views it: the view keeps that upper level resident,
 * as the pre-3D map view's tiled-map loading did. Without it the Brynknot
 * streets stayed black at noon outside lamp light. */
START_TEST(test_view_loads_upper_level_for_linked_sky_light) {
    unsigned long saved_todtick = todtick;
    todtick = (todtick / HOURS_PER_DAY) * HOURS_PER_DAY + 12;

    mapstruct *map = ready_map_name("/shattered_islands/world_1_69", NULL, 0);
    ck_assert_ptr_nonnull(map);
    ck_assert_int_eq(map->celestial_sky_above, CELESTIAL_SKY_LINKED);
    ck_assert_ptr_eq(map->tile_map[TILED_UP], NULL);
    ck_assert_int_lt(map_get_darkness(map, 20, 22, NULL), 100);

    object *pl = player_get_dummy(NULL, NULL);
    ck_assert_ptr_nonnull(pl);
    object_remove(pl, 0);
    pl->x = 12;
    pl->y = 12;
    pl = object_insert_map(pl, map, NULL, 0);
    ck_assert_ptr_nonnull(pl);

    for (size_t update = 0; update < 4 && map->tile_map[TILED_UP] == NULL; update++) {
        socket_buffer_clear(CONTR(pl)->cs);
        draw_client_map(pl);
    }
    ck_assert_ptr_nonnull(map->tile_map[TILED_UP]);
    ck_assert_str_eq(map->tile_map[TILED_UP]->path, "/shattered_islands/world_1_69_1");
    ck_assert_int_gt(map_get_darkness(map, 20, 22, NULL), 900);

    todtick = saved_todtick;
}
END_TEST

START_TEST(test_incuna_unchanged_roof_level_remains_present) {
    mapstruct *map = ready_map_name("/shattered_islands/world_4_85", NULL, 0);
    ck_assert_ptr_nonnull(map);

    mapstruct *roof_map = get_map_from_tiled(map, TILED_UP);
    ck_assert_ptr_nonnull(roof_map);
    ck_assert_str_eq(roof_map->path, "/shattered_islands/world_4_85_1");

    object *pl = player_get_dummy(NULL, NULL);
    ck_assert_ptr_nonnull(pl);
    object_remove(pl, 0);
    pl->x = 7;
    pl->y = 6;
    pl = object_insert_map(pl, map, NULL, 0);
    ck_assert_ptr_nonnull(pl);

    socket_struct *cs = CONTR(pl)->cs;
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    update_los(pl);
    socket_buffer_clear(cs);

    draw_client_map2(pl);

    packet_struct *packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert(map_protocol_validate(packet->data, packet->len, 0, cs->mapx, cs->mapy));
    uint16_t continuation_marker = ((uint16_t)packet->data[4] << 8) | packet->data[5];
    /* The base carries no celestial light, so no hourly keyframe either. */
    ck_assert_uint_eq(continuation_marker & MAP2_CONTINUATION_TIMED_LIGHT, 0);
    uint32_t roof_delta_size = 0;
    ck_assert(map_packet_level_size(packet, 1, &roof_delta_size));
    ck_assert_uint_gt(roof_delta_size, 0);

    bool stable_roof_level_found = false;
    for (size_t update = 0; update < 8; update++) {
        socket_buffer_clear(cs);
        draw_client_map2(pl);

        packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
        ck_assert_ptr_nonnull(packet);
        ck_assert(map_protocol_validate(packet->data, packet->len, 0, cs->mapx, cs->mapy));
        roof_delta_size = UINT32_MAX;
        ck_assert(map_packet_level_size(packet, 1, &roof_delta_size));
        if (roof_delta_size == 0) {
            stable_roof_level_found = true;
            break;
        }
    }

    ck_assert_msg(stable_roof_level_found, "Incuna roof level did not reach a stable empty delta");
    ck_assert(map_cache_cell_has_roof(cs, 1, cs->mapx_2, cs->mapy_2 - 3));

    CONTR(pl)->last_update = map;
    CONTR(pl)->map_tile_x = pl->x;
    CONTR(pl)->map_tile_y = pl->y;
    request_move_player(&pl, map, 8, 6);
    socket_buffer_clear(cs);
    draw_client_map(pl);
    ck_assert(map_cache_cell_has_roof(cs, 1, cs->mapx_2 - 1, cs->mapy_2 - 3));

    request_move_player(&pl, map, 7, 3);
    socket_buffer_clear(cs);
    draw_client_map(pl);

    MapCell *interior_roof = map_client_cache_cell(&cs->lastmap, 1, cs->mapx_2, cs->mapy_2, false);
    ck_assert_ptr_nonnull(interior_roof);
    ck_assert_uint_eq(interior_roof->cleared, 1);
    /* Every authored Incuna roof cell belongs to this connected cutaway. */
    ck_assert(!map_cache_has_roof_on_map(cs, 1, pl));

    request_move_player(&pl, map, 7, 6);
    socket_buffer_clear(cs);
    draw_client_map(pl);
    ck_assert(map_cache_cell_has_roof(cs, 1, cs->mapx_2, cs->mapy_2 - 3));

    map_client_cache_clear(&cs->lastmap);
    cs->lastmap_player_level_known = false;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert(map_cache_cell_has_roof(cs, 1, cs->mapx_2, cs->mapy_2 - 3));

    mapstruct *dock_map = ready_map_name("/shattered_islands/world_5_84", NULL, 0);
    ck_assert_ptr_nonnull(dock_map);
    /* MAP2 observes loaded topology only. Explicitly load the real authored
     * upper map whose exposed roof geometry this fixture intends to verify. */
    mapstruct *dock_roof = get_map_from_tiled(dock_map, TILED_UP);
    ck_assert_ptr_nonnull(dock_roof);
    ck_assert_str_eq(dock_roof->path, "/shattered_islands/world_5_84_1");
    object_remove(pl, 0);
    pl->x = 9;
    pl->y = 15;
    pl->sub_layer = 1;
    pl = object_insert_map(pl, dock_map, NULL, 0);
    ck_assert_ptr_nonnull(pl);
    map_client_cache_clear(&cs->lastmap);
    cs->lastmap_player_level_known = false;
    CONTR(pl)->last_update = NULL;
    CONTR(pl)->update_los = 1;
    socket_buffer_clear(cs);
    draw_client_map(pl);
    /* The authored (7,18) dock roof is outside the player's cutaway component
     * and lies in the published viewport at offset (-2,+3). */
    ck_assert_msg(map_cache_cell_has_roof(cs, 1, cs->mapx_2 - 2, cs->mapy_2 + 3),
                  "Loaded Incuna dock roof is absent from its published physical cell");
    packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert(map_protocol_validate(packet->data, packet->len, 0, cs->mapx, cs->mapy));

    bool dock_stable_roof_level_found = false;
    for (size_t update = 0; update < 8; update++) {
        socket_buffer_clear(cs);
        draw_client_map(pl);

        packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
        ck_assert_ptr_nonnull(packet);
        ck_assert(map_protocol_validate(packet->data, packet->len, 0, cs->mapx, cs->mapy));
        roof_delta_size = UINT32_MAX;
        ck_assert_msg(map_packet_level_size(packet, 1, &roof_delta_size),
                      "Incuna dock roof level was omitted after login");
        dock_stable_roof_level_found |= roof_delta_size == 0;
        ck_assert_msg(map_cache_cell_has_roof(cs, 1, cs->mapx_2 - 2, cs->mapy_2 + 3),
                      "Loaded Incuna dock roof disappeared from its unchanged physical cell");
    }
    ck_assert_msg(dock_stable_roof_level_found,
                  "Incuna dock roof level did not reach a stable empty delta");
}
END_TEST

START_TEST(test_local_player_remains_visible_without_disclosing_dark_actors) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 12, 12);
    CONTR(pl)->tli = 0;
    CLEAR_FLAG(pl, FLAG_XRAYS);
    CLEAR_FLAG(pl, FLAG_SEE_IN_DARK);
    object *monster = arch_get("kobold");
    ck_assert_ptr_nonnull(monster);
    monster->x = pl->x + 1;
    monster->y = pl->y;
    monster = object_insert_map(monster, map, NULL, 0);
    ck_assert_ptr_nonnull(monster);
    socket_struct *cs = CONTR(pl)->cs;
    size_t player_layer = NUM_LAYERS * pl->sub_layer + pl->layer - 1;
    size_t monster_layer = NUM_LAYERS * monster->sub_layer + monster->layer - 1;
    update_los(pl);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;

    for (int darkness = 0; darkness >= -80; darkness -= 80) {
        map->light_value = darkness;
        ck_assert_int_le(map_get_darkness(map, pl->x, pl->y, NULL), 0);
        map_client_cache_clear(&cs->lastmap);
        socket_buffer_clear(cs);
        draw_client_map2(pl);
        ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
        MapCell *self = map_client_cache_cell(&cs->lastmap, 0, cs->mapx_2, cs->mapy_2, false);
        MapCell *other = map_client_cache_cell(&cs->lastmap, 0, cs->mapx_2 + 1, cs->mapy_2, false);
        ck_assert_ptr_nonnull(self);
        ck_assert_ptr_nonnull(other);
        ck_assert_uint_ne(self->faces[player_layer], 0);
        /* Signed base carries the negative environment, never positive light. */
        ck_assert_int_le((int16_t)self->light_radiance[pl->sub_layer], 0);
        ck_assert_uint_eq(other->faces[monster_layer], 0);
    }
}
END_TEST

START_TEST(test_zero_lit_roof_is_serialized_and_xray_vision_remains_authorized) {
    mapstruct *base;
    object *pl;
    check_setup_env_pl(&base, &pl);
    request_move_player(&pl, base, 12, 12);

    mapstruct *upper = get_empty_map(24, 24);
    base->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = base;
    base->coords[2] = 0;
    upper->coords[2] = 1;
    base->level_min = upper->level_min = 0;
    base->level_max = upper->level_max = 1;

    object *roof = arch_get("roof_thatch");
    ck_assert_ptr_nonnull(roof);
    roof->x = pl->x + 1;
    roof->y = pl->y;
    roof = object_insert_map(roof, upper, NULL, 0);
    ck_assert_ptr_nonnull(roof);
    ck_assert(object_is_roof_surface(roof));

    object *floor = arch_get("water_still");
    ck_assert_ptr_nonnull(floor);
    floor->x = roof->x;
    floor->y = roof->y;
    floor = object_insert_map(floor, upper, NULL, 0);
    ck_assert_ptr_nonnull(floor);

    object *item = arch_get("sword");
    ck_assert_ptr_nonnull(item);
    item->x = roof->x;
    item->y = roof->y;
    item = object_insert_map(item, upper, NULL, 0);
    ck_assert_ptr_nonnull(item);

    socket_struct *cs = CONTR(pl)->cs;
    int ax = cs->mapx_2 + 1;
    int ay = cs->mapy_2;
    size_t socket_layer = NUM_LAYERS * roof->sub_layer + LAYER_WALL - 1;
    size_t floor_socket_layer = NUM_LAYERS * floor->sub_layer + LAYER_FLOOR - 1;
    size_t item_socket_layer = NUM_LAYERS * item->sub_layer + LAYER_ITEM - 1;

    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);

    MapCell *cell = map_client_cache_cell(&cs->lastmap, 1, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->roof[socket_layer], 1);
    ck_assert_uint_ne(cell->faces[floor_socket_layer], 0);
    ck_assert_uint_eq(cell->faces[item_socket_layer], 0);
    ck_assert_uint_eq(cell->light_known[roof->sub_layer], 1);
    ck_assert_uint_eq(cell->light_radiance[roof->sub_layer], 0);

    SET_FLAG(pl, FLAG_XRAYS);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    draw_client_map2(pl);

    cell = map_client_cache_cell(&cs->lastmap, 1, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->roof[socket_layer], 1);
    /* The client applies the XRAY floor after composing local light. */
    ck_assert_uint_eq(cell->light_radiance[roof->sub_layer], 0);
    ck_assert_uint_ne(cell->local_light[0] & MAP2_LOCAL_LIGHT_VISION_FLOOR, 0);
}
END_TEST

static size_t map_cache_depth_faces(socket_struct *cs, int depth) {
    size_t count = 0;
    for (int x = 0; x < cs->mapx; x++) {
        for (int y = 0; y < cs->mapy; y++) {
            MapCell *cell = map_client_cache_cell(&cs->lastmap, depth, x, y, false);
            for (size_t layer = 0; cell != NULL && layer < NUM_REAL_LAYERS; layer++) {
                count += cell->faces[layer] != 0;
            }
        }
    }
    return count;
}

START_TEST(test_sealed_stack_sends_no_upper_story_through_floor_gaps) {
    static const uint8_t tops[] = {CELESTIAL_SKY_SEALED, CELESTIAL_SKY_OPEN};
    for (size_t i = 0; i < arraysize(tops); i++) {
        mapstruct *base;
        object *pl;
        check_setup_env_pl(&base, &pl);
        request_move_player(&pl, base, 12, 12);

        /* A dungeon story below another: no floor above the player, but
         * floor patches and a wall nearby on the story above. */
        mapstruct *upper = get_empty_map(24, 24);
        base->tile_map[TILED_UP] = upper;
        upper->tile_map[TILED_DOWN] = base;
        base->coords[2] = 0;
        upper->coords[2] = 1;
        base->level_min = upper->level_min = 0;
        base->level_max = upper->level_max = 1;
        base->celestial_sky_above = CELESTIAL_SKY_LINKED;
        upper->celestial_sky_above = tops[i];
        static const char *const archs[] = {"water_still", "water_still", "wall_wood_1"};
        static const int xs[] = {14, 15, 13}, ys[] = {12, 15, 14};
        for (size_t n = 0; n < arraysize(archs); n++) {
            object *op = arch_get(archs[n]);
            ck_assert_ptr_nonnull(op);
            op->x = xs[n];
            op->y = ys[n];
            ck_assert_ptr_nonnull(object_insert_map(op, upper, NULL, 0));
        }

        socket_struct *cs = CONTR(pl)->cs;
        update_los(pl);
        map_client_cache_clear(&cs->lastmap);
        socket_buffer_clear(cs);
        CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
        draw_client_map2(pl);

        if (tops[i] == CELESTIAL_SKY_SEALED) {
            ck_assert_uint_eq(map_cache_depth_faces(cs, 1), 0);
        } else {
            /* Under open sky the unconnected upper structure stays visible. */
            ck_assert_uint_ne(map_cache_depth_faces(cs, 1), 0);
        }
        /* The player's own story is drawn either way. */
        ck_assert_uint_ne(map_cache_depth_faces(cs, 0), 0);
    }
}
END_TEST

/* Underground City II lies below the sealed Underground City, which has no
 * floor above this cell: none of that level may show through the gap. */
START_TEST(test_underground_city_ii_hides_level_above) {
    mapstruct *map = ready_map_name(
        "/shattered_islands/strakewood_island/underground_city/underground_city_3_4_-1", NULL, 0);
    ck_assert_ptr_nonnull(map);
    ck_assert_int_eq(map->celestial_sky_above, CELESTIAL_SKY_LINKED);

    object *pl = player_get_dummy(NULL, NULL);
    ck_assert_ptr_nonnull(pl);
    object_remove(pl, 0);
    pl->x = 9;
    pl->y = 5;
    pl = object_insert_map(pl, map, NULL, 0);
    ck_assert_ptr_nonnull(pl);

    socket_struct *cs = CONTR(pl)->cs;
    for (size_t update = 0; update < 4 && map->tile_map[TILED_UP] == NULL; update++) {
        socket_buffer_clear(cs);
        draw_client_map(pl);
    }
    mapstruct *upper = map->tile_map[TILED_UP];
    ck_assert_ptr_nonnull(upper);
    ck_assert_int_eq(upper->celestial_sky_above, CELESTIAL_SKY_SEALED);
    ck_assert_ptr_null(GET_MAP_OB(upper, 9, 5));

    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    ck_assert_uint_eq(map_cache_depth_faces(cs, 1), 0);
    ck_assert_uint_ne(map_cache_depth_faces(cs, 0), 0);
}
END_TEST

START_TEST(test_retained_fow_reentry_resends_zero_light_state) {
    mapstruct *base;
    object *pl;
    check_setup_env_pl(&base, &pl);
    request_move_player(&pl, base, 12, 12);
    mapstruct *upper = get_empty_map(24, 24);
    base->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = base;
    base->coords[2] = 0;
    upper->coords[2] = 1;
    base->level_min = upper->level_min = 0;
    base->level_max = upper->level_max = 1;
    object *portal = arch_get("stairs_down");
    portal->x = 13;
    portal->y = 12;
    portal = object_insert_map(portal, base, NULL, 0);
    ck_assert_ptr_nonnull(portal);
    socket_struct *cs = CONTR(pl)->cs;
    int ax = cs->mapx_2 + 1, ay = cs->mapy_2;
    size_t layer = NUM_LAYERS * portal->sub_layer + portal->layer - 1;
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    MapCell *cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->faces[layer], 0);
    ck_assert_uint_eq(cell->light_radiance[portal->sub_layer], 0);

    /* Cover is a new geometry fact, independent of mutable cached LOS. A
     * wall-layer portal must be explicitly removed, including its face. */
    object *roof = arch_get("roof_thatch");
    roof->x = 13;
    roof->y = 12;
    roof = object_insert_map(roof, upper, NULL, 0);
    ck_assert_ptr_nonnull(roof);
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_uint_eq(cell->faces[layer], 0);
    ck_assert_uint_eq(cell->exit[layer], 0);
    ck_assert_uint_eq(cell->fow, 1);
    ck_assert_uint_eq(cell->light_known[portal->sub_layer], 0);
    ck_assert_uint_eq(cell->light_rgb_known[portal->sub_layer], 0);
    /* A remembered tile on the same map keeps receiving light-level
     * updates while the per-socket cache is valid (maintainer decision). */
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_uint_eq(cell->fow, 1);
    ck_assert_uint_eq(cell->light_known[portal->sub_layer], 1);

    object_remove(roof, 0);
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_uint_ne(cell->faces[layer], 0);
    ck_assert_uint_eq(cell->fow, 0);
    ck_assert_uint_eq(cell->light_known[portal->sub_layer], 1);
    ck_assert_uint_eq(cell->light_radiance[portal->sub_layer], 0);
    ck_assert_uint_eq(cell->light_rgb_known[portal->sub_layer], 1);
}
END_TEST

START_TEST(test_map_exit_semantic_not_disclosed_by_boundary_geometry) {
    mapstruct *base;
    object *pl;
    check_setup_env_pl(&base, &pl);
    request_move_player(&pl, base, 12, 12);

    mapstruct *upper = get_empty_map(24, 24);
    base->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = base;
    base->coords[2] = 0;
    base->level_min = upper->level_min = 0;
    base->level_max = upper->level_max = 1;
    upper->coords[2] = 1;

    int target_x = pl->x + 1;
    int target_y = pl->y;

    object *exit = arch_get("stairs_down");
    ck_assert_ptr_nonnull(exit);
    exit->x = target_x;
    exit->y = target_y;
    exit = object_insert_map(exit, base, NULL, 0);
    ck_assert_ptr_nonnull(exit);

    object *roof = arch_get("roof_thatch");
    ck_assert_ptr_nonnull(roof);
    roof->x = target_x;
    roof->y = target_y;
    roof = object_insert_map(roof, upper, NULL, 0);
    ck_assert_ptr_nonnull(roof);

    socket_struct *cs = CONTR(pl)->cs;
    int ax = cs->mapx_2 + 1;
    int ay = cs->mapy_2;

    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);

    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    ck_assert(map_cache_cell_has_roof(cs, 1, ax, ay));

    MapCell *cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->cleared, 0);
    ck_assert_uint_eq(cell->fow, 1);

    size_t socket_layer = NUM_LAYERS * exit->sub_layer + LAYER_WALL - 1;
    ck_assert_uint_eq(cell->exit[socket_layer], 0);
    ck_assert_uint_eq(cell->faces[socket_layer], 0);
}
END_TEST

START_TEST(test_greyton_roof_only_cover_hides_city_portal_face) {
    mapstruct *base = ready_map_name("/shattered_islands/world_10_69", NULL, MAP_NO_DYNAMIC);
    ck_assert_ptr_nonnull(base);
    mapstruct *upper = get_map_from_tiled(base, TILED_UP);
    ck_assert_ptr_nonnull(upper);
    /* Resolve the canonical stack before the loaded-only visibility check. */
    (void)get_map_from_tiled(upper, TILED_UP);
    object *portal = NULL;
    for (object *tmp = GET_MAP_OB(base, 12, 15); tmp != NULL; tmp = tmp->above) {
        if (tmp->type == EXIT && tmp->layer == LAYER_WALL) {
            portal = tmp;
            break;
        }
    }
    ck_assert_ptr_nonnull(portal);
    object *pl = player_get_dummy(NULL, NULL);
    request_move_player(&pl, base, 6, 15);
    CONTR(pl)->tls = 0;
    socket_struct *cs = CONTR(pl)->cs;
    draw_client_map2(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(cs), 0);
    int ax = cs->mapx_2 + 6, ay = cs->mapy_2;
    MapCell *cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    if (cell != NULL) {
        size_t layer = NUM_LAYERS * portal->sub_layer + portal->layer - 1;
        ck_assert_uint_eq(cell->faces[layer], 0);
        ck_assert_uint_eq(cell->exit[layer], 0);
    }
    ck_assert_int_eq(los_player_cell_camera(pl, base, 12, 15), LOS_CAMERA_WALL_BOUNDARY);
    ck_assert(!los_player_can_see_cell(pl, base, 12, 15));
    ck_assert(map_cache_cell_has_roof(cs, 1, ax, ay));
}
END_TEST

START_TEST(test_celestial_inputs_precede_map_and_resend_only_on_change) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    map->celestial_schema = 1;
    map->celestial_schema_seen = true;
    map->celestial_sky_above = CELESTIAL_SKY_OPEN;
    map->celestial_sky_seen = true;
    map->celestial_v1_header_seen = true;
    map->celestial_width_seen = true;
    map->celestial_height_seen = true;
    request_move_player(&pl, map, 4, 4);
    unsigned long saved_hour = todtick;
    todtick = 3 * HOURS_PER_MONTH + 11;
    socket_struct *cs = CONTR(pl)->cs;
    update_los(pl);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    socket_buffer_clear(cs);
    draw_client_map2(pl);

    /* Always sent, and queued before the MAP2 update that shows the profile. */
    packet_struct *celestial = queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL);
    packet_struct *map_packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(celestial);
    ck_assert_ptr_nonnull(map_packet);
    bool celestial_first = false;
    for (packet_struct *packet = cs->packets; packet != NULL; packet = packet->next) {
        if (packet == celestial) {
            celestial_first = true;
            break;
        }
        if (packet == map_packet) {
            break;
        }
    }
    ck_assert(celestial_first);
    static celestial_protocol_slot_t slots[CELESTIAL_PROTOCOL_SLOTS_MAX];
    uint32_t generation;
    uint64_t start;
    size_t count;
    ck_assert(celestial_protocol_read(celestial->data, celestial->len, &generation, &start, slots,
                                      &count));
    ck_assert_uint_eq(generation, 1);
    ck_assert_uint_eq(start, (uint64_t)todtick * 3600);
    ck_assert_uint_eq(count, 1);
    ck_assert_uint_eq(slots[0].slot, 0);
    celestial_model_inputs_t current, next;
    celestial_light_model_inputs(region_celestial_for_map(map), (uint64_t)todtick, &current);
    celestial_light_model_inputs(region_celestial_for_map(map), (uint64_t)todtick + 1, &next);
    ck_assert(memcmp(&slots[0].current, &current, sizeof(current)) == 0);
    ck_assert(memcmp(&slots[0].next, &next, sizeof(next)) == 0);

    /* An unchanged encoding is not resent. */
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    ck_assert_ptr_null(queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL));

    /* A new hour advances the generation and keeps the profile's slot. */
    todtick++;
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    celestial = queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL);
    ck_assert_ptr_nonnull(celestial);
    ck_assert(celestial_protocol_read(celestial->data, celestial->len, &generation, &start, slots,
                                      &count));
    ck_assert_uint_eq(generation, 2);
    ck_assert_uint_eq(count, 1);
    ck_assert_uint_eq(slots[0].slot, 0);

    /* A lunar override changes the inputs within the hour: the cached input
     * identity notices, and they are sent again. */
    celestial_model_inputs_t before;
    celestial_light_model_inputs(region_celestial_for_map(map), (uint64_t)todtick, &before);
    ck_assert(celestial_override_set_phase(CELESTIAL_LUNAR_FULL));
    celestial_light_model_inputs(region_celestial_for_map(map), (uint64_t)todtick, &current);
    if (current.lunar_age == before.lunar_age) {
        ck_assert(celestial_override_set_phase(CELESTIAL_LUNAR_NEW));
        celestial_light_model_inputs(region_celestial_for_map(map), (uint64_t)todtick, &current);
    }
    ck_assert_uint_ne(current.lunar_age, before.lunar_age);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    celestial = queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL);
    ck_assert_ptr_nonnull(celestial);
    ck_assert(celestial_protocol_read(celestial->data, celestial->len, &generation, &start, slots,
                                      &count));
    ck_assert_uint_eq(generation, 3);
    ck_assert(memcmp(&slots[0].current, &current, sizeof(current)) == 0);
    ck_assert(celestial_override_clear());
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_ptr_nonnull(queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL));
    /* Unchanged again: nothing is sent. */
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_ptr_null(queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL));
    todtick = saved_hour;
}
END_TEST

START_TEST(test_remembered_fog_is_bound_to_its_map_cell) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    mapstruct *east = get_empty_map(24, 24);
    mapstruct *unseen = get_empty_map(24, 24);
    map->tile_map[TILED_EAST] = east;
    east->tile_map[TILED_WEST] = map;
    for (int y = 0; y < 24; y++) {
        object *floor = arch_get("water_still");
        floor->x = 0;
        floor->y = y;
        ck_assert_ptr_nonnull(object_insert_map(floor, east, NULL, 0));
        floor = arch_get("water_still");
        floor->x = 0;
        floor->y = y;
        ck_assert_ptr_nonnull(object_insert_map(floor, unseen, NULL, 0));
    }
    request_move_player(&pl, map, 20, 12);
    socket_struct *cs = CONTR(pl)->cs;
    int ax = cs->mapx_2 + 4, ay = cs->mapy_2;
    /* Seen, then walled off: the neighbor cell becomes remembered fog. */
    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    object *walls[24];
    for (int y = 0; y < map->height; y++) {
        walls[y] = arch_get("wall_wood_1");
        walls[y]->x = 21;
        walls[y]->y = y;
        walls[y] = object_insert_map(walls[y], map, NULL, 0);
        ck_assert_ptr_nonnull(walls[y]);
    }
    update_los(pl);
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    MapCell *cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->source_map, east->count);
    ck_assert_uint_ne(cell->client_light_known & 8U, 0);
    /* The link is replaced: the coordinate now resolves to a map the viewer
     * never saw, so the remembered cell is revoked, not relit from it. */
    map->tile_map[TILED_EAST] = unseen;
    unseen->tile_map[TILED_WEST] = map;
    east->tile_map[TILED_WEST] = NULL;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->client_light_known & 8U, 0);
    ck_assert_uint_eq(cell->source_map, 0);
    socket_buffer_clear(cs);
    map->tile_map[TILED_EAST] = NULL;
    unseen->tile_map[TILED_WEST] = NULL;
}
END_TEST

START_TEST(test_view_skips_preparation_of_stacks_it_renders_nothing_of) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    mapstruct *east = get_empty_map(24, 24);
    map->tile_map[TILED_EAST] = east;
    east->tile_map[TILED_WEST] = map;
    mapstruct *maps[] = {map, east};
    for (size_t i = 0; i < arraysize(maps); i++) {
        maps[i]->celestial_schema = 1;
        maps[i]->celestial_schema_seen = true;
        maps[i]->celestial_sky_above = CELESTIAL_SKY_OPEN;
        maps[i]->celestial_sky_seen = true;
        maps[i]->celestial_v1_header_seen = true;
        maps[i]->celestial_width_seen = true;
        maps[i]->celestial_height_seen = true;
    }
    /* The neighbor is in view but holds nothing: its cells are sent only as
     * clears, so its stack is neither solved nor queued. */
    request_move_player(&pl, map, 20, 12);
    socket_struct *cs = CONTR(pl)->cs;
    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    ck_assert(!east->celestial_light_valid);
    ck_assert(!east->celestial_light_keyframe_valid);
    socket_buffer_clear(cs);
    map->tile_map[TILED_EAST] = NULL;
    east->tile_map[TILED_WEST] = NULL;
}
END_TEST

START_TEST(test_celestial_profiles_skip_maps_without_closure_records) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    mapstruct *east = get_empty_map(24, 24);
    map->tile_map[TILED_EAST] = east;
    east->tile_map[TILED_WEST] = map;
    mapstruct *maps[] = {map, east};
    for (size_t i = 0; i < arraysize(maps); i++) {
        maps[i]->celestial_schema = 1;
        maps[i]->celestial_schema_seen = true;
        maps[i]->celestial_sky_above = CELESTIAL_SKY_OPEN;
        maps[i]->celestial_sky_seen = true;
        maps[i]->celestial_v1_header_seen = true;
        maps[i]->celestial_width_seen = true;
        maps[i]->celestial_height_seen = true;
    }
    /* A visible neighbor holding nothing has a profile of its own, but no
     * closure record, so it takes no slot: it neither discloses its profile
     * nor crowds out a rendered map's. */
    region_struct region = {.name = "empty", .map_first = "/world/empty"};
    region.celestial = *region_celestial_for_map(map);
    region.celestial.digest[0] ^= 0xff;
    east->region = &region;
    east->celestial_region_seen = true;
    request_move_player(&pl, map, 20, 12);
    socket_struct *cs = CONTR(pl)->cs;
    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    packet_struct *celestial = queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL);
    ck_assert_ptr_nonnull(celestial);
    static celestial_protocol_slot_t slots[CELESTIAL_PROTOCOL_SLOTS_MAX];
    uint32_t generation;
    uint64_t start;
    size_t count;
    ck_assert(celestial_protocol_read(celestial->data, celestial->len, &generation, &start, slots,
                                      &count));
    ck_assert_uint_eq(count, 1);
    socket_buffer_clear(cs);
    east->region = NULL;
    map->tile_map[TILED_EAST] = NULL;
    east->tile_map[TILED_WEST] = NULL;
}
END_TEST

START_TEST(test_celestial_generation_exhaustion_closes_the_connection) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    map->celestial_schema = 1;
    map->celestial_schema_seen = true;
    map->celestial_sky_above = CELESTIAL_SKY_OPEN;
    map->celestial_sky_seen = true;
    map->celestial_v1_header_seen = true;
    map->celestial_width_seen = true;
    map->celestial_height_seen = true;
    request_move_player(&pl, map, 4, 4);
    socket_struct *cs = CONTR(pl)->cs;
    /* A wrapped generation would be ignored by the client for the rest of
     * the connection, so the connection ends instead of sending it. */
    cs->celestial_generation = UINT32_MAX;
    cs->celestial_sent = false;
    update_los(pl);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_ptr_null(queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL));
    /* Nor is the MAP update the pair belonged to. */
    ck_assert_ptr_null(queued_command_payload_find(cs, CLIENT_CMD_MAP));
    ck_assert_int_eq(cs->state, ST_DEAD);
    ck_assert_uint_eq(cs->celestial_generation, UINT32_MAX);
    cs->state = ST_PLAYING;
    socket_buffer_clear(cs);
}
END_TEST

START_TEST(test_aborted_celestial_publication_commits_no_exploration) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    map->celestial_schema = 1;
    map->celestial_schema_seen = true;
    map->celestial_sky_above = CELESTIAL_SKY_OPEN;
    map->celestial_sky_seen = true;
    map->celestial_v1_header_seen = true;
    map->celestial_width_seen = true;
    map->celestial_height_seen = true;
    /* Keeps the region set below rather than the world's. */
    map->celestial_region_seen = true;
    request_move_player(&pl, map, 12, 12);
    socket_struct *cs = CONTR(pl)->cs;
    free(cs->account);
    cs->account = xstrdup("explorecelestial");
    char *account_path = account_make_path(cs->account);
    char path[HUGE_BUF];
    snprintf((path), sizeof((path)), "%s.exploration", account_path);
    free(account_path);
    unlink(path);
    exploration_begin(cs);
    /* Exploration needs a mapped region; it keeps the world's celestial
     * profile. */
    region_struct *original_region = map->region;
    ck_assert_ptr_nonnull(region_world());
    region_struct region = {.name = "test", .map_first = "/world/test",
                            .celestial = region_world()->celestial};
    map->region = &region;
    FREE_AND_COPY_HASH(map->path, "/world/celestial");
    object *exit = arch_get("stairs_down");
    exit->x = 13;
    exit->y = 12;
    ck_assert_ptr_nonnull(object_insert_map(exit, map, NULL, 0));

    /* The MAP update is abandoned when its celestial pair cannot be
     * prepared, so the cells it would have shown stay unexplored. */
    cs->celestial_generation = UINT32_MAX;
    cs->celestial_sent = false;
    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_ptr_null(queued_command_payload_find(cs, CLIENT_CMD_MAP));
    ck_assert_int_eq(cs->state, ST_DEAD);
    ck_assert(!exploration_visited(cs, "/world/celestial", 13, 12));

    /* A published update commits them. */
    cs->state = ST_PLAYING;
    cs->celestial_generation = 0;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_ptr_nonnull(queued_command_payload_find(cs, CLIENT_CMD_MAP));
    ck_assert(exploration_visited(cs, "/world/celestial", 13, 12));

    exploration_end(cs);
    socket_buffer_clear(cs);
    map->region = original_region;
    unlink(path);
}
END_TEST

START_TEST(test_celestial_profiles_come_only_from_authorized_cells) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    mapstruct *east = get_empty_map(24, 24);
    map->tile_map[TILED_EAST] = east;
    east->tile_map[TILED_WEST] = map;
    mapstruct *maps[] = {map, east};
    for (size_t i = 0; i < arraysize(maps); i++) {
        maps[i]->celestial_schema = 1;
        maps[i]->celestial_schema_seen = true;
        maps[i]->celestial_sky_above = CELESTIAL_SKY_OPEN;
        maps[i]->celestial_sky_seen = true;
        maps[i]->celestial_v1_header_seen = true;
        maps[i]->celestial_width_seen = true;
        maps[i]->celestial_height_seen = true;
    }
    /* The neighbor behind the wall has a profile of its own, and a floor, so
     * its cells contribute closure records once shown. */
    for (int y = 0; y < east->height; y++) {
        for (int x = 0; x < 6; x++) {
            object *floor = arch_get("water_still");
            floor->x = x;
            floor->y = y;
            ck_assert_ptr_nonnull(object_insert_map(floor, east, NULL, 0));
        }
    }
    /* A steady lamp keeps the floors lit, so MAP2 sends them once shown. */
    object *lamp = arch_get("letter");
    lamp->glow_radius = 13;
    lamp->light_color = UINT32_C(0xffffff);
    lamp->x = 1;
    lamp->y = 12;
    ck_assert_ptr_nonnull(object_insert_map(lamp, east, NULL, INS_NO_MERGE));
    /* At noon, so the open-sky floors are lit and sent. */
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    region_struct region = {.name = "hidden", .map_first = "/world/hidden"};
    region.celestial = *region_celestial_for_map(map);
    region.celestial.digest[0] ^= 0xff;
    east->region = &region;
    /* Authored, so validation keeps it instead of assigning the world's. */
    east->celestial_region_seen = true;
    request_move_player(&pl, map, 20, 12);
    object *walls[24];
    for (int y = 0; y < map->height; y++) {
        walls[y] = arch_get("wall_wood_1");
        walls[y]->x = 21;
        walls[y]->y = y;
        walls[y] = object_insert_map(walls[y], map, NULL, 0);
        ck_assert_ptr_nonnull(walls[y]);
    }
    socket_struct *cs = CONTR(pl)->cs;
    static celestial_protocol_slot_t slots[CELESTIAL_PROTOCOL_SLOTS_MAX];
    uint32_t generation;
    uint64_t start;
    size_t count;

    /* Every neighbor cell is behind the wall and was never sent: its profile
     * stays off the payload. */
    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    packet_struct *celestial = queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL);
    ck_assert_ptr_nonnull(celestial);
    ck_assert(celestial_protocol_read(celestial->data, celestial->len, &generation, &start, slots,
                                      &count));
    ck_assert_uint_eq(count, 1);

    /* Once the wall goes, the neighbor is shown and its profile is sent. */
    for (int y = 0; y < map->height; y++) {
        object_remove(walls[y], 0);
        object_destroy(walls[y]);
    }
    update_los(pl);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    celestial = queued_command_payload_find(cs, CLIENT_CMD_CELESTIAL);
    ck_assert_ptr_nonnull(celestial);
    ck_assert(celestial_protocol_read(celestial->data, celestial->len, &generation, &start, slots,
                                      &count));
    ck_assert_uint_eq(count, 2);
    todtick = saved_hour;
    socket_buffer_clear(cs);
    east->region = NULL;
}
END_TEST

START_TEST(test_local_light_color_stays_out_of_base_radiance) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 4, 4);
    object *source = arch_get("letter");
    source->x = pl->x;
    source->y = pl->y;
    source->glow_radius = 1;
    source->light_color = UINT32_C(0xff0000);
    source = object_insert_map(source, map, NULL, 0);
    ck_assert_ptr_nonnull(source);

    update_los(pl);
    map_client_cache_clear(&CONTR(pl)->cs->lastmap);
    socket_buffer_clear(CONTR(pl)->cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(CONTR(pl)->cs), 1);
    MapCell *cell = map_client_cache_cell(&CONTR(pl)->cs->lastmap,
                                          0,
                                          CONTR(pl)->cs->mapx_2,
                                          CONTR(pl)->cs->mapy_2,
                                          false);
    ck_assert_ptr_nonnull(cell);
    /* Local color travels only as the emitter; the base stays neutral. */
    for (int hue = 0; hue < 3; hue++) {
        static const uint32_t colors[] = {UINT32_C(0x0000ff), LIGHT_COLOR_WHITE, UINT32_C(0xff0000)};
        for (size_t channel = 0; channel < 3; channel++) {
            ck_assert_uint_eq(cell->light_rgb_radiance[pl->sub_layer][channel],
                              cell->light_radiance[pl->sub_layer]);
        }
        adjust_light_source_color(map, source->x, source->y, 1, source->light_color, -1);
        source->light_color = colors[hue];
        adjust_light_source_color(map, source->x, source->y, 1, source->light_color, 1);
        socket_buffer_clear(CONTR(pl)->cs);
        draw_client_map2(pl);
        (void)validate_queued_map_payloads(CONTR(pl)->cs);
    }
}
END_TEST

START_TEST(test_map_exit_semantic_tracks_visible_layer_and_cache_changes) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    request_move_player(&pl, map, 12, 12);
    SET_FLAG(pl, FLAG_XRAYS);
    FREE_AND_COPY_HASH(map->path, "/maps/request-exit-destination-forms");

    object *exit = arch_get("stairs_down");
    ck_assert_ptr_nonnull(exit);
    exit->x = pl->x + 1;
    exit->y = pl->y;
    FREE_AND_COPY_HASH(EXIT_PATH(exit), "/maps/not-resident-exit-destination");
    EXIT_X(exit) = 1;
    EXIT_Y(exit) = 1;
    exit = object_insert_map(exit, map, NULL, 0);
    ck_assert_ptr_nonnull(exit);

    object *decoration = arch_get("hole2");
    ck_assert_ptr_nonnull(decoration);
    decoration->x = pl->x + 2;
    decoration->y = pl->y;
    decoration = object_insert_map(decoration, map, NULL, 0);
    ck_assert_ptr_nonnull(decoration);

    object *door = arch_get("door_wood1");
    ck_assert_ptr_nonnull(door);
    door->x = pl->x - 1;
    door->y = pl->y;
    door = object_insert_map(door, map, NULL, 0);
    ck_assert_ptr_nonnull(door);

    object *invisible_exit = arch_get("invis_exit");
    ck_assert_ptr_nonnull(invisible_exit);
    invisible_exit->x = pl->x;
    invisible_exit->y = pl->y + 1;
    invisible_exit = object_insert_map(invisible_exit, map, NULL, 0);
    ck_assert_ptr_nonnull(invisible_exit);

    socket_struct *cs = CONTR(pl)->cs;
    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);

    ck_assert_uint_eq(map_cache_semantic_count(cs, true), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, false), 1);

    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, true), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, false), 1);
    packet_struct *packet;
    uint32_t level_size;

    FREE_AND_ADD_REF_HASH(EXIT_PATH(decoration), map->path);
    EXIT_X(decoration) = decoration->x;
    EXIT_Y(decoration) = decoration->y;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, true), 2);
    packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert(map_packet_level_size(packet, 0, &level_size));
    ck_assert_uint_gt(level_size, 0);

    FREE_AND_CLEAR_HASH(EXIT_PATH(decoration));
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, true), 1);
    packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert(map_packet_level_size(packet, 0, &level_size));
    ck_assert_uint_gt(level_size, 0);

    exit->type = DOOR;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, true), 0);
    ck_assert_uint_eq(map_cache_semantic_count(cs, false), 2);
    packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert(map_packet_level_size(packet, 0, &level_size));
    ck_assert_uint_gt(level_size, 0);

    object_remove(exit, 0);
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, true), 0);
    ck_assert_uint_eq(map_cache_semantic_count(cs, false), 1);
    packet = queued_command_payload_find(cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(packet);
    ck_assert(map_packet_level_size(packet, 0, &level_size));
    ck_assert_uint_gt(level_size, 0);
    object_destroy(exit);
}
END_TEST

START_TEST(test_map_exit_semantic_accepts_usable_destination_forms_without_loading) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    map = get_empty_map(MAP_CLIENT_X + 8, MAP_CLIENT_Y + 8);
    ck_assert_ptr_nonnull(map);
    request_move_player(&pl, map, map->width / 2, map->height / 2);
    SET_FLAG(pl, FLAG_XRAYS);
    FREE_AND_COPY_HASH(map->path, "/maps/request-exit-destination-forms");

    object *explicit_exit = arch_get("stairs_down");
    ck_assert_ptr_nonnull(explicit_exit);
    explicit_exit->x = pl->x + 1;
    explicit_exit->y = pl->y;
    FREE_AND_COPY_HASH(EXIT_PATH(explicit_exit), "/maps/not-resident-exit-destination");
    EXIT_X(explicit_exit) = 1;
    EXIT_Y(explicit_exit) = 1;
    explicit_exit = object_insert_map(explicit_exit, map, NULL, 0);
    ck_assert_ptr_nonnull(explicit_exit);
    ck_assert_ptr_eq(has_been_loaded_sh(EXIT_PATH(explicit_exit)), NULL);

    object *same_map_exit = arch_get("stairs_down");
    ck_assert_ptr_nonnull(same_map_exit);
    same_map_exit->x = pl->x - 1;
    same_map_exit->y = pl->y;
    same_map_exit->last_heal = 0;
    EXIT_X(same_map_exit) = pl->x;
    EXIT_Y(same_map_exit) = pl->y;
    same_map_exit = object_insert_map(same_map_exit, map, NULL, 0);
    ck_assert_ptr_nonnull(same_map_exit);
    ck_assert_ptr_eq(EXIT_PATH(same_map_exit), map->path);

    FREE_AND_COPY_HASH(map->tile_path[TILED_EAST], "/maps/not-resident-tiled-destination");
    object *tiled_exit = arch_get("stairs_down");
    ck_assert_ptr_nonnull(tiled_exit);
    tiled_exit->x = pl->x;
    tiled_exit->y = pl->y + 1;
    tiled_exit->last_heal = TILED_EAST + 1;
    tiled_exit = object_insert_map(tiled_exit, map, NULL, 0);
    ck_assert_ptr_nonnull(tiled_exit);
    ck_assert_ptr_eq(EXIT_PATH(tiled_exit), map->tile_path[TILED_EAST]);

    object *shop_mat = arch_get("shop_mat");
    ck_assert_ptr_nonnull(shop_mat);
    ck_assert_uint_ne(shop_mat->sub_type, 0);
    shop_mat->x = pl->x;
    shop_mat->y = pl->y - 1;
    shop_mat = object_insert_map(shop_mat, map, NULL, 0);
    ck_assert_ptr_nonnull(shop_mat);

    object *decoration = arch_get("hole2");
    ck_assert_ptr_nonnull(decoration);
    decoration->x = pl->x - 2;
    decoration->y = pl->y;
    decoration = object_insert_map(decoration, map, NULL, 0);
    ck_assert_ptr_nonnull(decoration);

    socket_struct *cs = CONTR(pl)->cs;
    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    rndm_seed(UINT64_C(260));
    uint64_t expected_random = rndm_u64();
    rndm_seed(UINT64_C(260));
    draw_client_map2(pl);
    ck_assert_uint_eq(validate_queued_map_payloads(cs), 1);
    ck_assert_uint_eq(map_cache_semantic_count(cs, true), 4);
    ck_assert_ptr_eq(has_been_loaded_sh(EXIT_PATH(explicit_exit)), NULL);
    ck_assert_uint_eq(rndm_u64(), expected_random);
}
END_TEST

START_TEST(test_dense_colored_level_splits_at_tile_boundaries) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    mapstruct *map = get_empty_map(MAP_CLIENT_X, MAP_CLIENT_Y);
    request_move_player(&pl, map, MAP_CLIENT_X / 2, MAP_CLIENT_Y / 2);

    char name[MAP2_PROTOCOL_NAME_MAX + 1];
    memset(name, 'a', sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    for (int y = 0; y < MAP_CLIENT_Y; y++) {
        for (int x = 0; x < MAP_CLIENT_X; x++) {
            for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                object *marker = arch_get("kobold");
                marker->x = x;
                marker->y = y;
                marker->sub_layer = sub_layer;
                FREE_AND_COPY_HASH(marker->name, name);
                FREE_AND_COPY_HASH(marker->glow, "ffffff");
                marker->glow_speed = 1;
                ck_assert_ptr_nonnull(object_insert_map(marker, map, NULL, 0));
            }
            MapSpace *space = GET_MAP_SPACE_PTR(map, x, y);
            space->light_source_value = 40;
            space->light_source_positive_value = 40;
            space->light_source_color[0] = INT64_C(40) * UINT16_MAX;
            space->light_source_color_weight = INT64_C(40) * UINT16_MAX;
        }
    }

    update_los(pl);
    map_client_cache_clear(&CONTR(pl)->cs->lastmap);
    socket_buffer_clear(CONTR(pl)->cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(CONTR(pl)->cs), 1);

    packet_struct *first = queued_command_payload_find(CONTR(pl)->cs, CLIENT_CMD_MAP);
    ck_assert_ptr_nonnull(first);
    ck_assert_uint_eq(first->data[0], MAP_UPDATE_CMD_SAME);
    ck_assert_uint_ge(first->len, 7);
    uint16_t expected_continuations = ((uint16_t)first->data[4] << 8) | first->data[5];
    ck_assert_uint_gt(expected_continuations, 0);
    ck_assert_uint_le(expected_continuations, MAP2_PROTOCOL_CONTINUATIONS_MAX);
    bool continuation_found = false;
    uint16_t continuation_sequence = 0;
    for (packet_struct *packet = CONTR(pl)->cs->packets; packet != NULL && packet->next != NULL;
         packet = packet->next) {
        if (packet->type == 0 && packet->len >= 3 &&
            packet->data[packet->len - 1] == CLIENT_CMD_MAP &&
            packet->next->data[0] == MAP_UPDATE_CMD_PARTIAL) {
            continuation_found = true;
            continuation_sequence++;
            ck_assert_uint_le(packet->next->len, PACKET_PAYLOAD_MAX);
            ck_assert_uint_ge(packet->next->len, 7);
            ck_assert_uint_eq(((uint16_t)packet->next->data[4] << 8) | packet->next->data[5],
                              continuation_sequence);
            packet = packet->next;
        }
    }
    ck_assert(continuation_found);
    ck_assert_uint_eq(continuation_sequence, expected_continuations);
}
END_TEST

START_TEST(test_odd_view_los_matches_emitted_map_coordinates) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    mapstruct *map = get_empty_map(MAP_CLIENT_X + 8, MAP_CLIENT_Y + 8);
    request_move_player(&pl, map, map->width / 2, map->height / 2);

    socket_struct *cs = CONTR(pl)->cs;
    cs->mapx = 21;
    cs->mapy = 21;
    cs->mapx_2 = cs->mapx / 2;
    cs->mapy_2 = cs->mapy / 2;

    object *wall = arch_get("wall_wood_1");
    ck_assert_ptr_nonnull(wall);
    wall->x = pl->x + 1;
    wall->y = pl->y;
    wall = object_insert_map(wall, map, NULL, 0);
    ck_assert_ptr_nonnull(wall);
    ck_assert(QUERY_FLAG(wall, FLAG_BLOCKSVIEW));

    update_los(pl);

    ck_assert_uint_ne(CONTR(pl)->blocked_los[cs->mapx_2 + 1][cs->mapy_2] & BLOCKED_LOS_BLOCKSVIEW,
                      0);
    ck_assert_uint_eq(CONTR(pl)->blocked_los[cs->mapx_2 + 2][cs->mapy_2] & BLOCKED_LOS_BLOCKSVIEW,
                      0);
}
END_TEST

START_TEST(test_region_exploration_grants_only_visible_public_base_cells) {
    mapstruct *base;
    object *pl;
    check_setup_env_pl(&base, &pl);
    request_move_player(&pl, base, 12, 12);
    socket_struct *cs = CONTR(pl)->cs;
    free(cs->account);
    cs->account = xstrdup("exploregrant");
    char *account_path = account_make_path(cs->account);
    char path[HUGE_BUF];
    snprintf((path), sizeof((path)), "%s.exploration", account_path);
    free(account_path);
    unlink(path);
    exploration_begin(cs);

    region_struct region = {.name = "test", .map_first = "/world/test"};
    region_struct *original_region = base->region;
    base->region = &region;
    FREE_AND_COPY_HASH(base->path, "/world/grant");
    mapstruct *upper = get_empty_map(24, 24);
    base->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = base;
    base->coords[2] = 0;
    upper->coords[2] = 1;
    base->level_min = upper->level_min = 0;
    base->level_max = upper->level_max = 1;
    upper->region = &region;
    FREE_AND_COPY_HASH(upper->path, "/world/upper");
    object *exit = arch_get("stairs_down");
    exit->x = 13;
    exit->y = 12;
    ck_assert_ptr_nonnull(object_insert_map(exit, base, NULL, 0));
    object *roof = arch_get("roof_thatch");
    roof->x = 13;
    roof->y = 12;
    roof = object_insert_map(roof, upper, NULL, 0);
    ck_assert_ptr_nonnull(roof);

    update_los(pl);
    map_client_cache_clear(&cs->lastmap);
    socket_buffer_clear(cs);
    CONTR(pl)->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(pl);
    ck_assert(!exploration_visited(cs, "/world/grant", 13, 12));
    ck_assert(!exploration_visited(cs, "/world/upper", 13, 12));
    ck_assert(!exploration_visited(cs, "/world/grant", 0, 0));

    object_remove(roof, 0);
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert(exploration_visited(cs, "/world/grant", 13, 12));
    ck_assert(!exploration_visited(cs, "/world/upper", 13, 12));

    FREE_AND_COPY_HASH(base->path, "/world/private");
    base->map_flags |= MAP_FLAG_UNIQUE;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert(!exploration_visited(cs, "/world/private", 13, 12));
    base->map_flags &= ~MAP_FLAG_UNIQUE;
    FREE_AND_COPY_HASH(base->path, "/world/unmapped");
    base->region = NULL;
    socket_buffer_clear(cs);
    draw_client_map2(pl);
    ck_assert(!exploration_visited(cs, "/world/unmapped", 13, 12));

    exploration_end(cs);
    socket_buffer_clear(cs);
    base->region = original_region;
    upper->region = NULL;
    unlink(path);
}
END_TEST

START_TEST(test_map_name_metadata_handles_transient_unnamed_maps) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    FREE_AND_CLEAR_HASH(map->name);
    FREE_AND_COPY_HASH(map->path, "/tests/unnamed-map");
    packet_struct *packet = packet_new(0, 0, 64);
    packet_writer_write_map_name(packet, pl, NULL);
    packet_reader_t reader;
    char name[MAX_BUF];
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert(packet_reader_read_string(&reader, VS(name)));
    ck_assert_str_eq(name, "[b][o=#000000]Unnamed map[/o][/b]");
    packet_free(packet);

    FREE_AND_CLEAR_HASH(map->path);
    packet = packet_new(0, 0, 64);
    packet_writer_write_map_name(packet, pl, NULL);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert(packet_reader_read_string(&reader, VS(name)));
    ck_assert_str_eq(name, "[b][o=#000000]Unnamed map[/o][/b]");
    packet_free(packet);
}
END_TEST

START_TEST(test_removed_player_connection_keeps_servicing_queued_output) {
    mapstruct *map;
    object *observer;
    check_setup_env_pl(&map, &observer);
    player *controller = CONTR(observer);
    socket_struct *cs = controller->cs;
    tag_t count = observer->count;
    object_remove(observer, 0);
    ck_assert(QUERY_FLAG(observer, FLAG_REMOVED));
    ck_assert(player_connection_is_current(observer, count, controller, cs));
    ck_assert(!player_connection_is_current(observer, 0, controller, cs));
    ck_assert(!player_connection_is_current(observer, count + 1, controller, cs));

    /* A real loopback pair proves that a linked, unmapped connection still
     * flushes queued authorization output during its zombie grace period. */
    socket_t *listener = socket_create("127.0.0.1", 0, SOCKET_ROLE_SERVER, false);
    ck_assert_ptr_nonnull(listener);
    ck_assert(socket_bind(listener));
    uint16_t port = 0;
    ck_assert(socket_local_port(listener, &port));
    socket_t *peer = socket_create("127.0.0.1", port, SOCKET_ROLE_CLIENT, false);
    ck_assert_ptr_nonnull(peer);
    ck_assert(socket_connect(peer));
    socket_t *connection = socket_accept(listener);
    ck_assert_ptr_nonnull(connection);
    socket_destroy(listener);
    socket_destroy(cs->sc);
    cs->sc = connection;
    socket_buffer_clear(cs);
    packet_struct *packet = packet_new(CLIENT_CMD_ACCESS_RESULT, 2, 0);
    packet_writer_write_uint8(packet, 1);
    packet_writer_write_uint8(packet, 0);
    socket_send_packet(cs, packet);
    ck_assert_uint_gt(cs->packet_queue_count, 0);
    cs->state = ST_ZOMBIE;
    cs->login_count = 0;
    socket_server_post_process();
    ck_assert_uint_eq(cs->login_count, 1);
    ck_assert_uint_eq(cs->packet_queue_count, 0);
    ck_assert_uint_eq(cs->packet_queue_bytes, 0);
    ck_assert(socket_wait(peer, true, false, 1000));
    uint8_t received[32];
    size_t amount = 0;
    ck_assert(socket_read(peer, received, sizeof(received), &amount));
    ck_assert_uint_gt(amount, 0);

    cs->state = ST_PLAYING;
    cs->keepalive = 0;
    socket_server_post_process();
    ck_assert_uint_eq(cs->keepalive, 1);
    ck_assert_ptr_null(cs->target_map_published_map);
    ck_assert(player_connection_is_current(observer, count, controller, cs));
    socket_destroy(peer);
}
END_TEST

START_TEST(test_client_lighting_fields_follow_sent_objects_only) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    pl->tli = 1;
    /* Without the negotiated compositor the connection keeps full radiance. */
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    MapCell *plain = map_client_cache_cell(&pl->cs->lastmap, 0,
                                          pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert(plain == NULL || plain->client_light_known == 0);

    object *blocker = arch_get("letter");
    SET_FLAG(blocker, FLAG_BLOCKSVIEW);
    blocker->glow_radius = 5;
    blocker->light_color = UINT32_C(0xff8040);
    blocker->x = op->x + 1;
    blocker->y = op->y;
    blocker = object_insert_map(blocker, map, NULL, INS_NO_MERGE);
    ck_assert_ptr_nonnull(blocker);

    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    MapCell *cell = map_client_cache_cell(&pl->cs->lastmap, 0,
                                         pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->client_light_known & 3U, 3U);
    ck_assert_uint_eq(cell->occluder & MAP2_OCCLUDER_BLOCKSVIEW, MAP2_OCCLUDER_BLOCKSVIEW);
    /* tli is a viewer bit, not part of the base, and follows a toggle. */
    ck_assert_uint_eq(cell->local_light[0] & MAP2_LOCAL_LIGHT_TLI, MAP2_LOCAL_LIGHT_TLI);
    pl->tli = 0;
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->local_light[0] & MAP2_LOCAL_LIGHT_TLI, 0);
    pl->tli = 1;
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->emitter_layers, 0);
    ck_assert_uint_eq(cell->emitter_stale, 0);
    uint64_t digest = cell->emitter_digest;

    /* A color-only change reuses the cached layer once, marks it stale and
     * resends it on the next update. */
    blocker->light_color = UINT32_C(0x40ff80);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->emitter_digest, digest);
    ck_assert_uint_eq(cell->emitter_stale, cell->emitter_layers);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->emitter_stale, 0);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);

    /* A flicker opt-in is part of the emitter: toggling it resends the layer. */
    digest = cell->emitter_digest;
    ck_assert(object_set_value(blocker, "light_flicker", "1", true));
    ck_assert(light_emitter_flickers(blocker));
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->emitter_digest, digest);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);

    /* A black positive emitter is valid content; it is sent as it is and
     * every queued payload still validates. */
    digest = cell->emitter_digest;
    blocker->light_color = 0;
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->emitter_digest, digest);
    /* The black emitter is still sent, not dropped. */
    ck_assert_uint_ne(cell->emitter_layers, 0);

    /* A hidden object is not sent, so neither its geometry nor its light is
     * disclosed, although the space still blocks view server-side. */
    SET_FLAG(blocker, FLAG_HIDDEN);
    object_update(blocker, UP_OBJ_FLAGS);
    ck_assert(GET_MAP_FLAGS(map, blocker->x, blocker->y) & P_BLOCKSVIEW);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + 1, pl->cs->mapy_2, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->occluder & MAP2_OCCLUDER_BLOCKSVIEW, 0);
    ck_assert_uint_eq(cell->emitter_layers, 0);

}
END_TEST

START_TEST(test_client_lighting_cache_fields_add_no_padding) {
    /* The 64-bit protocol-1085 fields open the cleared part right after the
     * retained words (ambient sound, closure value and the authorized cell
     * identity, 16 bytes) and pack without alignment padding, as the
     * per-socket budget counts them. */
    ck_assert_uint_eq(offsetof(MapCell, source_map),
                      offsetof(MapCell, celestial_structure) + sizeof(uint32_t));
    ck_assert_uint_eq(offsetof(MapCell, occluder),
                      offsetof(MapCell, source_y) + sizeof(int16_t));
    ck_assert_uint_eq(MAP_CELL_CLEAR_START, offsetof(MapCell, occluder));
    ck_assert_uint_eq(offsetof(MapCell, emitter_layers), offsetof(MapCell, occluder) + 8);
    ck_assert_uint_eq(offsetof(MapCell, emitter_stale), offsetof(MapCell, emitter_layers) + 8);
    ck_assert_uint_eq(offsetof(MapCell, emitter_digest), offsetof(MapCell, emitter_stale) + 8);
    ck_assert_uint_eq(offsetof(MapCell, cleared),
                      offsetof(MapCell, emitter_digest) + sizeof(uint64_t));
}
END_TEST

/** The coarse level MAP2 last sent for the cell at (dx, dy) from the viewer. */
static int request_sent_local_level(player *pl, int dx, int dy) {
    MapCell *cell =
        map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2 + dx, pl->cs->mapy_2 + dy, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->client_light_known & 1U, 0);
    int8_t level;
    bool vision_floor;
    ck_assert(map_protocol_local_light_decode(cell->local_light[0], &level, &vision_floor));
    return level;
}

START_TEST(test_client_lighting_coarse_level_leaves_out_own_light) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    /* A carried torch: the viewer's glow, in the block 12..14. */
    object_remove(op, 0);
    op->glow_radius = 3;
    op->x = 13;
    op->y = 12;
    op = object_insert_map(op, map, NULL, 0);
    ck_assert_ptr_nonnull(op);
    player *pl = CONTR(op);
    pl->update_los = 1;
    ck_assert_int_gt(light_local_level(map, 13, 12), 0);
    /* Shown content on the row, so its cells are sent. */
    for (int x = 11; x <= 16; x++) {
        object *content = arch_get("letter");
        content->x = x;
        content->y = 12;
        ck_assert_ptr_nonnull(object_insert_map(content, map, NULL, INS_NO_MERGE));
    }

    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    /* The client traces the torch itself; the block shared with it gets no
     * floor from it. */
    for (int dx = -1; dx <= 1; dx++) {
        ck_assert_int_eq(request_sent_local_level(pl, dx, 0), 0);
    }
    MapCell *own = map_client_cache_cell(&pl->cs->lastmap, 0, pl->cs->mapx_2, pl->cs->mapy_2,
                                         false);
    ck_assert_ptr_nonnull(own);
    ck_assert_uint_ne(own->emitter_layers, 0);

    /* One step inside the block leaves nothing lit behind. */
    request_move_player(&op, map, 14, 12);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    for (int dx = -2; dx <= 2; dx++) {
        ck_assert_int_eq(request_sent_local_level(pl, dx, 0), 0);
    }

    /* Another light in the block is sent at once, without the viewer moving. */
    object *lamp = arch_get("letter");
    lamp->glow_radius = 3;
    lamp->light_color = UINT32_C(0xffffff);
    lamp->x = 12;
    lamp->y = 12;
    ck_assert_ptr_nonnull(object_insert_map(lamp, map, NULL, INS_NO_MERGE));
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    ck_assert_int_eq(request_sent_local_level(pl, -2, 0), light_local_level(map, 12, 12));
    ck_assert_int_gt(request_sent_local_level(pl, 0, 0), 0);
}
END_TEST

START_TEST(test_client_lighting_remembered_tiles_keep_coarse_light) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    int ax = pl->cs->mapx_2 + 2, ay = pl->cs->mapy_2;
    object *content = arch_get("letter");
    content->x = op->x + 2;
    content->y = op->y;
    ck_assert_ptr_nonnull(object_insert_map(content, map, NULL, INS_NO_MERGE));

    /* A lamp beside the tile gives it a nonzero level while it is visible. */
    object *steady = arch_get("letter");
    steady->glow_radius = 13;
    steady->light_color = UINT32_C(0xffffff);
    steady->x = op->x + 2;
    steady->y = op->y;
    ck_assert_ptr_nonnull(object_insert_map(steady, map, NULL, INS_NO_MERGE));

    /* The tile two cells east is sent while it is in view. */
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    MapCell *cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->fow_known, 0);
    uint8_t visible_level = cell->local_light[0];
    int8_t decoded;
    bool decoded_floor;
    ck_assert(map_protocol_local_light_decode(visible_level, &decoded, &decoded_floor));
    ck_assert_int_gt(decoded, 0);

    /* A wall between the viewer and that tile turns it into remembered fog. */
    object *wall = arch_get("letter");
    SET_FLAG(wall, FLAG_BLOCKSVIEW);
    wall->x = op->x + 1;
    wall->y = op->y;
    wall = object_insert_map(wall, map, NULL, INS_NO_MERGE);
    ck_assert_ptr_nonnull(wall);
    pl->update_los = 1;
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->cleared, 1);
    ck_assert_uint_ne(cell->client_light_known & 8U, 0);
    ck_assert_uint_ne(cell->client_light_known & 1U, 0);
    /* Entering fog keeps the level last sent while visible, not zero. */
    ck_assert_uint_eq(cell->local_light[0], visible_level);
    uint8_t before = cell->local_light[0];

    /* A previously sent tile keeps receiving light-level updates while the
     * per-socket cache is valid (maintainer decision): a light change behind
     * the wall updates its coarse level. No object, emitter or
     * occluder is sent there. */
    int steady_x = steady->x, steady_y = steady->y;
    object_remove(steady, 0);
    object_destroy(steady);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->local_light[0], before);
    ck_assert(map_protocol_local_light_decode(cell->local_light[0], &decoded, &decoded_floor));
    ck_assert_int_eq(decoded, light_local_level(map, steady_x, steady_y));
    ck_assert_uint_eq(cell->emitter_layers, 0);
    ck_assert_uint_eq(cell->client_light_known & 2U, 0);
    for (size_t layer = 0; layer < NUM_REAL_LAYERS; layer++) {
        ck_assert_int_eq(cell->faces[layer], 0);
    }

    /* The remembered tile's base radiance keeps updating as well. */
    ck_assert_uint_ne(cell->light_known[0], 0);
    uint16_t base_before = cell->light_radiance[0];
    set_map_darkness(map, MAP_DARKNESS(map) > 0 ? 0 : MAX_DARKNESS);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->light_radiance[0], base_before);
    ck_assert_uint_eq(cell->emitter_layers, 0);

    /* Current empty geometry hard-clears the soft-cleared remembered tile,
     * which revokes its remembered light. */
    object_remove(wall, 0);
    object_destroy(wall);
    object_remove(content, 0);
    object_destroy(content);
    pl->update_los = 1;
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->cleared, 1);
    ck_assert_uint_eq(cell->client_light_known & 8U, 0);
    ck_assert_uint_eq(cell->light_known[0], 0);
}
END_TEST

START_TEST(test_closing_door_turns_lit_corridor_into_remembered_fog) {
    mapstruct *map;
    object *op;
    check_setup_env_pl(&map, &op);
    request_move_player(&op, map, 12, 12);
    player *pl = CONTR(op);
    int ax = pl->cs->mapx_2 + 2, ay = pl->cs->mapy_2;

    object *door = arch_get("door_wood1");
    ck_assert_ptr_nonnull(door);
    ck_assert(QUERY_FLAG(door, FLAG_BLOCKSVIEW));
    door->x = op->x + 1;
    door->y = op->y;
    door = object_insert_map(door, map, NULL, 0);
    ck_assert_ptr_nonnull(door);

    /* A lit corridor tile behind the door. */
    object *lamp = arch_get("letter");
    lamp->glow_radius = 13;
    lamp->light_color = UINT32_C(0xffffff);
    lamp->x = op->x + 2;
    lamp->y = op->y;
    ck_assert_ptr_nonnull(object_insert_map(lamp, map, NULL, INS_NO_MERGE));

    /* Opening the door shows the corridor with its object and emitter. */
    op->behavior |= BEHAVIOR_OPEN_DOORS;
    ck_assert(door_try_open(op, map, door->x, door->y, false));
    ck_assert(!QUERY_FLAG(door, FLAG_BLOCKSVIEW));
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    MapCell *cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->cleared, 0);
    ck_assert_uint_ne(cell->emitter_layers, 0);

    /* The door closes on its own timer. Nothing but the door's process step
     * invalidates sight: no manual update_los. */
    uint64_t epoch = los_geometry_epoch();
    door->last_sp = 0;
    object_process(door);
    ck_assert(QUERY_FLAG(door, FLAG_BLOCKSVIEW));
    ck_assert_uint_gt(los_geometry_epoch(), epoch);

    /* The next MAP2 soft-clears the corridor tile: only its remembered light
     * record remains, with no object or emitter. */
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);
    cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_eq(cell->cleared, 1);
    ck_assert_uint_ne(cell->client_light_known & 8U, 0);
    ck_assert_uint_eq(cell->emitter_layers, 0);
    ck_assert_uint_eq(cell->client_light_known & 2U, 0);
    for (size_t layer = 0; layer < NUM_REAL_LAYERS; layer++) {
        ck_assert_int_eq(cell->faces[layer], 0);
    }
}
END_TEST

START_TEST(test_remembered_light_records_split_at_tile_boundaries) {
    mapstruct *old_map;
    object *op;
    check_setup_env_pl(&old_map, &op);
    mapstruct *map = get_empty_map(MAP_CLIENT_X, MAP_CLIENT_Y);
    request_move_player(&op, map, MAP_CLIENT_X / 2, MAP_CLIENT_Y / 2);
    player *pl = CONTR(op);

    /* Remembered records are small; a small chunk boundary makes a view of
     * them span many chunks, so each one must split at a record boundary. */
    size_t chunk_max = map2_level_chunk_max_exchange_for_test(2048);
    /* Every cell is sent. */
    for (int y = 0; y < MAP_CLIENT_Y; y++) {
        for (int x = 0; x < MAP_CLIENT_X; x++) {
            if (abs(x - op->x) <= 1 && abs(y - op->y) <= 1) {
                continue;
            }
            object *content = arch_get("letter");
            content->x = x;
            content->y = y;
            ck_assert_ptr_nonnull(object_insert_map(content, map, NULL, INS_NO_MERGE));
        }
    }
    update_los(op);
    map_client_cache_clear(&pl->cs->lastmap);
    socket_buffer_clear(pl->cs);
    pl->map_update_cmd = MAP_UPDATE_CMD_SAME;
    draw_client_map2(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 0);

    /* Walls around the viewer turn the whole view into remembered fog at
     * once; the resent light records exceed one level chunk. */
    for (int y = 0; y < MAP_CLIENT_Y; y++) {
        for (int x = 0; x < MAP_CLIENT_X; x++) {
            GET_MAP_SPACE_PTR(map, x, y)->light_value = 40;
        }
    }
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) {
                continue;
            }
            object *wall = arch_get("letter");
            SET_FLAG(wall, FLAG_BLOCKSVIEW);
            wall->x = op->x + dx;
            wall->y = op->y + dy;
            ck_assert_ptr_nonnull(object_insert_map(wall, map, NULL, INS_NO_MERGE));
        }
    }
    pl->update_los = 1;
    update_los(op);
    pticks++;
    socket_buffer_clear(pl->cs);
    draw_client_map2(op);
    ck_assert_uint_gt(validate_queued_map_payloads(pl->cs), 1);

    size_t remembered = 0;
    for (int ay = 0; ay < pl->cs->mapy; ay++) {
        for (int ax = 0; ax < pl->cs->mapx; ax++) {
            MapCell *cell = map_client_cache_cell(&pl->cs->lastmap, 0, ax, ay, false);
            if (cell != NULL && (cell->client_light_known & 8U) != 0) {
                ck_assert_uint_ne(cell->light_known[0], 0);
                remembered++;
            }
        }
    }
    ck_assert_uint_gt(remembered, 900);
    (void)map2_level_chunk_max_exchange_for_test(chunk_max);
}
END_TEST

/* Celestial closure conformance (CLIENT_CELESTIAL.md). The client's solve of
 * the received closure must match the server solver on the disclosed
 * closure bit for bit. */
#define CLOSURE_MEMBER_SLOTS 32768

typedef struct closure_member_table {
    struct {
        mapstruct *map;
        int x, y;
        uint32_t record;
        bool used;
    } slots[CLOSURE_MEMBER_SLOTS];
} closure_member_table;

static size_t closure_member_hash(const mapstruct *map, int x, int y) {
    uint64_t hash = (uint64_t)(uintptr_t)map * UINT64_C(0x9e3779b97f4a7c15);
    hash ^= ((uint64_t)(uint32_t)x << 32) ^ (uint32_t)y;
    hash ^= hash >> 29;
    hash *= UINT64_C(0xbf58476d1ce4e5b9);
    hash ^= hash >> 32;
    return (size_t)(hash % CLOSURE_MEMBER_SLOTS);
}

static void closure_member_add(closure_member_table *table, mapstruct *map, int x, int y,
                               uint32_t record) {
    size_t slot = closure_member_hash(map, x, y);
    while (table->slots[slot].used) {
        if (table->slots[slot].map == map && table->slots[slot].x == x &&
            table->slots[slot].y == y) {
            ck_assert_uint_eq(table->slots[slot].record, record);
            return;
        }
        slot = (slot + 1) % CLOSURE_MEMBER_SLOTS;
    }
    table->slots[slot].map = map;
    table->slots[slot].x = x;
    table->slots[slot].y = y;
    table->slots[slot].record = record;
    table->slots[slot].used = true;
}

static uint32_t closure_member_test(void *context, mapstruct *map, int x, int y) {
    closure_member_table *table = context;
    size_t slot = closure_member_hash(map, x, y);
    while (table->slots[slot].used) {
        if (table->slots[slot].map == map && table->slots[slot].x == x &&
            table->slots[slot].y == y) {
            return table->slots[slot].record;
        }
        slot = (slot + 1) % CLOSURE_MEMBER_SLOTS;
    }
    return 0;
}

/** Last queued payload of one server command. */
static packet_struct *queued_command_payload_last(socket_struct *cs, uint8_t type) {
    packet_struct *found = NULL;
    for (packet_struct *packet = cs->packets; packet != NULL && packet->next != NULL;
         packet = packet->next) {
        if (packet->type == 0 && packet->len >= 3 && packet->data[packet->len - 1] == type) {
            found = packet->next;
        }
    }
    return found;
}

typedef struct closure_result {
    size_t compared, gameplay_compared, gameplay_equal;
    size_t fragments, depths;
} closure_result;

/** Decode the pair MAP2 just queued and compare the client's solve of every
 * closure cell with the server reference and the gameplay field. */
static closure_result closure_conformance(object *pl) {
    socket_struct *cs = CONTR(pl)->cs;
    packet_struct *celestial = queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL);
    packet_struct *structure = queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL_STRUCTURE);
    ck_assert_ptr_nonnull(celestial);
    ck_assert_ptr_nonnull(structure);
    static celestial_protocol_slot_t slots[CELESTIAL_PROTOCOL_SLOTS_MAX];
    uint32_t generation;
    uint64_t start;
    size_t slot_count;
    ck_assert(celestial_protocol_read(celestial->data, celestial->len, &generation, &start, slots,
                                      &slot_count));
    celestial_closure_t closure;
    ck_assert(celestial_closure_read(structure->data, structure->len, cs->mapx, cs->mapy,
                                     &closure));
    ck_assert_uint_eq(closure.generation, generation);

    int x0 = pl->x + (cs->mapx + 1) / 2 - cs->mapx;
    int y0 = pl->y + (cs->mapy + 1) / 2 - cs->mapy;
    closure_member_table *members = xcalloc(1, sizeof(*members));
    uint16_t depths = 0;
    for (size_t i = 0; i < closure.count; i++) {
        const celestial_closure_fragment_t *fragment = &closure.fragments[i];
        depths |= (uint16_t)(1U << MAP2_DEPTH_INDEX(fragment->depth));
        for (int y = 0; y < fragment->height; y++) {
            for (int x = 0; x < fragment->width; x++) {
                if (fragment->values[(size_t)x + (size_t)fragment->width * y] == 0) {
                    continue;
                }
                spatial_cell cell;
                ck_assert(spatial_resolve(pl->map, x0 + fragment->x + x, y0 + fragment->y + y,
                                          fragment->depth, &cell));
                closure_member_add(members, cell.map, cell.x, cell.y,
                                   fragment->values[(size_t)x + (size_t)fragment->width * y]);
            }
        }
    }

    closure_result result = {.fragments = closure.count};
    for (int i = 0; i < MAP2_LEVELS; i++) {
        result.depths += (depths >> i) & 1U;
    }
    for (size_t i = 0; i < closure.count; i++) {
        const celestial_closure_fragment_t *fragment = &closure.fragments[i];
        if (fragment->slot == CELESTIAL_PROTOCOL_SLOT_NONE) {
            continue;
        }
        const celestial_protocol_slot_t *slot = NULL;
        for (size_t s = 0; s < slot_count; s++) {
            if (slots[s].slot == fragment->slot) {
                slot = &slots[s];
            }
        }
        ck_assert_ptr_nonnull(slot);
        celestial_model_t model;
        celestial_model_evaluate(&slot->current, &model);
        size_t cells = (size_t)fragment->width * fragment->height;
        int32_t *values = xcalloc(cells, sizeof(*values));
        int32_t (*rgb)[3] = xcalloc(cells, sizeof(*rgb));
        ck_assert(celestial_closure_solve(&closure, i, &model, values, rgb));

        mapstruct *map = NULL;
        int32_t *reference = NULL;
        int32_t (*reference_rgb)[3] = NULL;
        for (int y = 0; y < fragment->height; y++) {
            for (int x = 0; x < fragment->width; x++) {
                size_t index = (size_t)x + (size_t)fragment->width * y;
                if (fragment->values[index] == 0) {
                    continue;
                }
                spatial_cell cell;
                ck_assert(spatial_resolve(pl->map, x0 + fragment->x + x, y0 + fragment->y + y,
                                          fragment->depth, &cell));
                if (map == NULL) {
                    map = cell.map;
                    size_t map_cells = (size_t)map->width * map->height;
                    reference = xcalloc(map_cells, sizeof(*reference));
                    reference_rgb = xcalloc(map_cells, sizeof(*reference_rgb));
                    ck_assert(celestial_light_closure_reference_for_test(
                        map, (uint64_t)todtick, closure_member_test, members, reference,
                        reference_rgb));
                }
                /* One fragment is one map. */
                ck_assert_ptr_eq(cell.map, map);
                size_t real = (size_t)cell.x + (size_t)map->width * cell.y;
                ck_assert_msg(values[index] == reference[real] &&
                                  memcmp(rgb[index], reference_rgb[real], sizeof(rgb[index])) == 0,
                              "%s %d,%d depth %d: client %d (%d %d %d) reference %d (%d %d %d)",
                              map->path, cell.x, cell.y, fragment->depth, values[index],
                              rgb[index][0], rgb[index][1], rgb[index][2], reference[real],
                              reference_rgb[real][0], reference_rgb[real][1],
                              reference_rgb[real][2]);
                result.compared++;
                const MapSpace *space = GET_MAP_SPACE_PTR(map, cell.x, cell.y);
                if (map->celestial_light_valid) {
                    result.gameplay_compared++;
                    result.gameplay_equal +=
                        space->celestial_light_value == values[index] &&
                        memcmp(space->celestial_light_rgb, rgb[index], sizeof(rgb[index])) == 0;
                }
            }
        }
        free(reference_rgb);
        free(reference);
        free(rgb);
        free(values);
    }
    free(members);
    celestial_closure_free(&closure);
    return result;
}

static void closure_fixture_schema(mapstruct *map) {
    map->celestial_schema = 1;
    map->celestial_schema_seen = true;
    map->celestial_sky_above = CELESTIAL_SKY_OPEN;
    map->celestial_sky_seen = true;
    map->celestial_v1_header_seen = true;
    map->celestial_width_seen = true;
    map->celestial_height_seen = true;
    map->region = region_world();
}

static object *closure_structure(mapstruct *map, int x, int y, uint8_t type, int flag,
                                 const char *key, const char *value) {
    object *op = arch_get("letter");
    op->type = type;
    op->x = x;
    op->y = y;
    if (flag >= 0) {
        SET_FLAG(op, flag);
    }
    if (key != NULL) {
        ck_assert(object_set_value(op, key, value, true));
    }
    op = object_insert_map(op, map, NULL, INS_NO_MERGE);
    ck_assert_ptr_nonnull(op);
    return op;
}

/** An open-sky map with every kind of horizontal structure in view, none of
 * it blocking sight, so the closure holds every structured cell. */
static mapstruct *closure_open_world(const char *path) {
    mapstruct *map = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(map->path, path);
    closure_fixture_schema(map);
    for (int y = 16; y < 48; y++) {
        for (int x = 16; x < 48; x++) {
            closure_structure(map, x, y, MISC_OBJECT, -1, NULL, NULL);
        }
    }
    for (int x = 34; x <= 37; x++) {
        closure_structure(map, x, 29, DOOR, FLAG_DOOR_CLOSED, "celestial_transmission_closed",
                          "opaque");
    }
    for (int y = 29; y <= 32; y++) {
        closure_structure(map, 37, y, DOOR, FLAG_DOOR_CLOSED, "celestial_transmission_closed",
                          "opaque");
    }
    closure_structure(map, 35, 32, DOOR, -1, "celestial_transmission_open", "glass");
    closure_structure(map, 30, 34, MISC_OBJECT, -1, "celestial_transmission", "glass");
    closure_structure(map, 31, 34, MISC_OBJECT, -1, "celestial_transmission", "glass");
    closure_structure(map, 28, 30, MISC_OBJECT, -1, "celestial_transmission", "grate");
    closure_structure(map, 26, 26, GATE, FLAG_NO_PASS, "celestial_transmission_closed", "grate");
    closure_structure(map, 27, 26, GATE, -1, "celestial_transmission_open", "open");
    object *partial = closure_structure(map, 29, 36, MISC_OBJECT, -1, "celestial_transmission",
                                        "glass");
    ck_assert(object_set_value(partial, "celestial_faces", "N,E", true));
    return map;
}

static const uint64_t closure_hours[] = {
    5 * HOURS_PER_MONTH + 7,  5 * HOURS_PER_MONTH + 10, 5 * HOURS_PER_MONTH + 12,
    5 * HOURS_PER_MONTH + 16, 5 * HOURS_PER_MONTH + 21, 5 * HOURS_PER_MONTH + 2,
};

static closure_result closure_draw(object *pl, uint64_t hour) {
    todtick = (unsigned long)hour;
    for (mapstruct *map = first_map; map != NULL; map = map->next) {
        if (map->celestial_schema == 1 && map->spaces != NULL) {
            (void)celestial_light_rebuild(map, hour);
        }
    }
    CONTR(pl)->update_los = 1;
    socket_buffer_clear(CONTR(pl)->cs);
    draw_client_map(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(CONTR(pl)->cs), 0);
    return closure_conformance(pl);
}

START_TEST(test_celestial_closure_matches_server_solver_and_gameplay) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    (void)celestial_override_clear();
    mapstruct *map = closure_open_world("/closure/open");
    request_move_player(&pl, map, 32, 32);
    for (size_t h = 0; h < arraysize(closure_hours); h++) {
        closure_result result = closure_draw(pl, closure_hours[h]);
        ck_assert_uint_gt(result.compared, 500);
        /* Nothing the solver reads is hidden here, so the disclosed closure
         * reproduces the gameplay field exactly. */
        ck_assert_uint_eq(result.gameplay_compared, result.compared);
        ck_assert_uint_eq(result.gameplay_equal, result.compared);
    }
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_matches_server_solver_under_roofs) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    (void)celestial_override_clear();
    mapstruct *lower = closure_open_world("/closure/lower");
    mapstruct *upper = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(upper->path, "/closure/upper");
    closure_fixture_schema(upper);
    FREE_AND_COPY_HASH(lower->tile_path[TILED_UP], upper->path);
    FREE_AND_COPY_HASH(upper->tile_path[TILED_DOWN], lower->path);
    lower->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = lower;
    lower->celestial_sky_above = CELESTIAL_SKY_LINKED;
    lower->celestial_boundary[TILED_UP] = CELESTIAL_BOUNDARY_CONTINUOUS;
    upper->celestial_boundary[TILED_DOWN] = CELESTIAL_BOUNDARY_CONTINUOUS;
    for (int y = 27; y <= 33; y++) {
        for (int x = 33; x <= 39; x++) {
            object *roof = arch_get("roof_thatch");
            ck_assert_ptr_nonnull(roof);
            roof->x = x;
            roof->y = y;
            ck_assert_ptr_nonnull(object_insert_map(roof, upper, NULL, 0));
        }
    }
    request_move_player(&pl, lower, 35, 30);
    for (size_t h = 0; h < arraysize(closure_hours); h++) {
        closure_result result = closure_draw(pl, closure_hours[h]);
        ck_assert_uint_gt(result.compared, 500);
    }
    todtick = saved_hour;
}
END_TEST

/** A cell of an authored map with a given kind of celestial structure. */
typedef enum closure_site {
    CLOSURE_SITE_OUTDOOR,
    CLOSURE_SITE_INDOOR,
    CLOSURE_SITE_UPPER,
    CLOSURE_SITE_DOOR,
    CLOSURE_SITE_GATE,
    CLOSURE_SITE_APERTURE,
    CLOSURE_SITES
} closure_site;

static bool closure_site_matches(mapstruct *map, int x, int y, closure_site site) {
    if (site == CLOSURE_SITE_OUTDOOR) {
        return celestial_structure_cell_exposed(map, x, y);
    }
    if (site == CLOSURE_SITE_INDOOR) {
        return !celestial_structure_cell_exposed(map, x, y) &&
               !(GET_MAP_FLAGS(map, x, y) & P_BLOCKSVIEW) && GET_MAP_OB(map, x, y) != NULL;
    }
    if (site == CLOSURE_SITE_UPPER) {
        return map->tile_map[TILED_UP] != NULL && !(GET_MAP_FLAGS(map, x, y) & P_BLOCKSVIEW) &&
               GET_MAP_OB(map, x, y) != NULL;
    }
    for (object *op = GET_MAP_OB(map, x, y); op != NULL; op = op->above) {
        bool gate = op->type == GATE || strstr(op->arch->name, "gate") != NULL;
        if ((site == CLOSURE_SITE_DOOR && op->type == DOOR && !gate) ||
            (site == CLOSURE_SITE_GATE && gate) ||
            (site == CLOSURE_SITE_APERTURE && op->type != DOOR && op->type != GATE &&
             celestial_structure_transmission(object_get_value(op, "celestial_transmission")) !=
                 CELESTIAL_TRANSMISSION_INVALID)) {
            return true;
        }
    }
    return false;
}

/* A covered wall boundary stands on its own floor: the Inn in the Mountains'
 * ground-floor front wall, covered by two storeys and a roof, is sent with
 * its z50 floor, and no covered cell without a wall discloses its floor. */
START_TEST(test_covered_wall_boundary_sends_its_floor) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    mapstruct *map = ready_map_name("/shattered_islands/world_7_64", NULL, MAP_NO_DYNAMIC);
    ck_assert_ptr_nonnull(map);
    for (mapstruct *upper = map; upper->tile_path[TILED_UP] != NULL;) {
        upper = get_map_from_tiled(upper, TILED_UP);
        ck_assert_ptr_nonnull(upper);
    }
    request_move_player(&pl, map, 17, 19);
    socket_struct *cs = CONTR(pl)->cs;
    socket_buffer_clear(cs);
    draw_client_map(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(cs), 0);

    for (int x = 6; x <= 23; x++) {
        int ax = x - pl->x + cs->mapx_2, ay = 16 - pl->y + cs->mapy_2;
        ck_assert_int_eq(CONTR(pl)->camera_visibility[MAP2_DEPTH_INDEX(0)][ax][ay],
                         LOS_CAMERA_WALL_BOUNDARY);
        object *floor = GET_MAP_SPACE_LAYER(GET_MAP_SPACE_PTR(map, x, 16), LAYER_FLOOR, 0);
        ck_assert_ptr_nonnull(floor);
        ck_assert_int_eq(floor->z, 50);
        MapCell *cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
        ck_assert_ptr_nonnull(cell);
        ck_assert_msg(cell->faces[LAYER_FLOOR - 1] != 0, "no floor sent at %d,16", x);
        ck_assert_msg(cell->faces[LAYER_WALL - 1] != 0, "no wall sent at %d,16", x);
    }

    size_t covered = 0;
    for (int depth = 0; depth <= MAP2_MAX_DEPTH; depth++) {
        for (int ax = 0; ax < cs->mapx; ax++) {
            for (int ay = 0; ay < cs->mapy; ay++) {
                if (CONTR(pl)->camera_visibility[MAP2_DEPTH_INDEX(depth)][ax][ay] !=
                    LOS_CAMERA_WALL_BOUNDARY) {
                    continue;
                }
                spatial_cell resolved;
                if (!spatial_resolve(pl->map,
                                     pl->x + ax - cs->mapx_2,
                                     pl->y + ay - cs->mapy_2,
                                     depth,
                                     &resolved)) {
                    continue;
                }
                MapSpace *space = GET_MAP_SPACE_PTR(resolved.map, resolved.x, resolved.y);
                bool wall = false;
                for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                    wall |= GET_MAP_SPACE_LAYER(space, LAYER_WALL, sub_layer) != NULL;
                }
                MapCell *cell = map_client_cache_cell(&cs->lastmap, depth, ax, ay, false);
                if (wall || cell == NULL) {
                    continue;
                }
                covered++;
                for (int sub_layer = 0; sub_layer < NUM_SUB_LAYERS; sub_layer++) {
                    ck_assert_int_eq(cell->faces[NUM_LAYERS * sub_layer + LAYER_FLOOR - 1], 0);
                    ck_assert_int_eq(cell->faces[NUM_LAYERS * sub_layer + LAYER_FMASK - 1], 0);
                }
            }
        }
    }
    fprintf(stderr, "covered wall-less boundary cells checked: %zu\n", covered);

    /* Only a wall this viewer is shown authorizes its floor: an invisible
     * wall withdraws both, so the floor is no oracle for hidden structure. */
    object *wall = GET_MAP_SPACE_LAYER(GET_MAP_SPACE_PTR(map, 10, 16), LAYER_WALL, 0);
    ck_assert_ptr_nonnull(wall);
    ck_assert(!QUERY_FLAG(pl, FLAG_SEE_INVISIBLE));
    SET_FLAG(wall, FLAG_IS_INVISIBLE);
    CONTR(pl)->update_los = 1;
    socket_buffer_clear(cs);
    draw_client_map(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(cs), 0);
    int ax = 10 - pl->x + cs->mapx_2, ay = 16 - pl->y + cs->mapy_2;
    MapCell *hidden = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert(hidden == NULL ||
              (hidden->faces[LAYER_WALL - 1] == 0 && hidden->faces[LAYER_FLOOR - 1] == 0));
    CLEAR_FLAG(wall, FLAG_IS_INVISIBLE);
}
END_TEST

START_TEST(test_celestial_closure_matches_server_solver_in_brynknot) {
    static const char *const paths[] = {
        "/shattered_islands/world_0_67", "/shattered_islands/world_1_67",
        "/shattered_islands/world_2_67", "/shattered_islands/world_0_68",
        "/shattered_islands/world_1_68", "/shattered_islands/world_2_68",
        "/shattered_islands/world_0_69", "/shattered_islands/world_1_69",
        "/shattered_islands/world_2_69", "/shattered_islands/world_0_70",
        "/shattered_islands/world_1_70", "/shattered_islands/world_2_70",
        "/shattered_islands/world_2_68_-1", "/shattered_islands/world_1_68_-1",
    };
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    (void)celestial_override_clear();
    mapstruct *found_map[CLOSURE_SITES] = {0};
    int found_x[CLOSURE_SITES], found_y[CLOSURE_SITES];
    for (size_t i = 0; i < arraysize(paths); i++) {
        mapstruct *map = ready_map_name(paths[i], NULL, MAP_NO_DYNAMIC);
        ck_assert_msg(map != NULL, "Could not load %s", paths[i]);
        for (mapstruct *upper = map; upper->tile_path[TILED_UP] != NULL;) {
            upper = get_map_from_tiled(upper, TILED_UP);
            ck_assert_ptr_nonnull(upper);
        }
    }
    for (mapstruct *map = first_map; map != NULL; map = map->next) {
        if (map->spaces == NULL || strstr(map->path, "/shattered_islands/world_") == NULL) {
            continue;
        }
        for (int y = 0; y < map->height; y++) {
            for (int x = 0; x < map->width; x++) {
                for (int site = 0; site < CLOSURE_SITES; site++) {
                    if (found_map[site] == NULL && closure_site_matches(map, x, y, site)) {
                        found_map[site] = map;
                        found_x[site] = x;
                        found_y[site] = y;
                    }
                }
            }
        }
    }
    for (int site = 0; site < CLOSURE_SITES; site++) {
        /* Brynknot authors its apertures on doors and gates; standalone glass
         * and grates are covered by the synthetic fixtures. */
        if (site == CLOSURE_SITE_APERTURE && found_map[site] == NULL) {
            continue;
        }
        ck_assert_msg(found_map[site] != NULL, "Brynknot has no site of kind %d", site);
        request_move_player(&pl, found_map[site], found_x[site], found_y[site]);
        for (size_t h = 0; h < arraysize(closure_hours); h += 2) {
            closure_result result = closure_draw(pl, closure_hours[h]);
            ck_assert_uint_gt(result.compared, 0);
            fprintf(stderr,
                    "closure %s %d,%d kind %d hour %zu: %zu cells, %zu fragments, %zu depths, "
                    "%zu/%zu equal to gameplay\n",
                    found_map[site]->path, found_x[site], found_y[site], site, h,
                    result.compared, result.fragments, result.depths, result.gameplay_equal,
                    result.gameplay_compared);
        }
    }
    todtick = saved_hour;
}
END_TEST

/** Decode the last queued closure, or return false when none was queued. */
static bool closure_last(object *pl, celestial_closure_t *closure) {
    socket_struct *cs = CONTR(pl)->cs;
    packet_struct *structure = queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL_STRUCTURE);
    if (structure == NULL) {
        return false;
    }
    ck_assert(celestial_closure_read(structure->data, structure->len, cs->mapx, cs->mapy,
                                     closure));
    return true;
}

static uint32_t closure_cell(object *pl, const celestial_closure_t *closure, int x, int y) {
    socket_struct *cs = CONTR(pl)->cs;
    int x0 = pl->x + (cs->mapx + 1) / 2 - cs->mapx;
    int y0 = pl->y + (cs->mapy + 1) / 2 - cs->mapy;
    return celestial_closure_value(closure, 0, x - x0, y - y0);
}

static void closure_redraw(object *pl) {
    CONTR(pl)->update_los = 1;
    socket_buffer_clear(CONTR(pl)->cs);
    draw_client_map(pl);
    ck_assert_uint_gt(validate_queued_map_payloads(CONTR(pl)->cs), 0);
}

START_TEST(test_celestial_closure_discloses_only_sent_structure) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *map = closure_open_world("/closure/disclosure");
    object *door = closure_structure(map, 30, 32, DOOR, -1, "celestial_transmission_open",
                                     "glass");
    ck_assert(object_set_value(door, "celestial_transmission_closed", "opaque", true));
    object *far_door = closure_structure(map, 40, 32, DOOR, -1, "celestial_transmission_open",
                                         "glass");
    ck_assert(object_set_value(far_door, "celestial_transmission_closed", "opaque", true));
    object *pane = closure_structure(map, 32, 30, MISC_OBJECT, FLAG_IS_INVISIBLE,
                                     "celestial_transmission", "glass");
    ck_assert_ptr_nonnull(pane);
    request_move_player(&pl, map, 32, 32);
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    uint32_t generation = closure.generation;
    uint32_t open_door = closure_cell(pl, &closure, 30, 32);
    ck_assert_uint_ne(open_door, 0);
    /* The open glass door: glass faces with an aperture. */
    ck_assert_uint_eq((open_door >> CELESTIAL_CLOSURE_CLASS_SHIFT(1)) & 3U, 1);
    ck_assert_uint_ne(open_door & CELESTIAL_CLOSURE_APERTURE(1), 0);
    /* An invisible pane is not sent, so it discloses nothing. */
    uint32_t pane_cell = closure_cell(pl, &closure, 32, 30);
    ck_assert_uint_ne(pane_cell, 0);
    for (int face = 1; face < 5; face++) {
        ck_assert_uint_eq((pane_cell >> CELESTIAL_CLOSURE_CLASS_SHIFT(face)) & 3U, 3);
        ck_assert_uint_eq(pane_cell & CELESTIAL_CLOSURE_APERTURE(face), 0);
    }
    uint32_t far_open = closure_cell(pl, &closure, 40, 32);
    ck_assert_uint_ne(far_open, 0);
    celestial_closure_free(&closure);

    /* An unchanged view sends no new pair. */
    closure_redraw(pl);
    ck_assert_ptr_null(queued_command_payload_last(CONTR(pl)->cs, CLIENT_CMD_CELESTIAL_STRUCTURE));
    ck_assert_ptr_null(queued_command_payload_last(CONTR(pl)->cs, CLIENT_CMD_CELESTIAL));

    /* Closing a visible door sends both payloads with the next generation. */
    SET_FLAG(door, FLAG_DOOR_CLOSED);
    closure_redraw(pl);
    ck_assert(closure_last(pl, &closure));
    ck_assert_uint_eq(closure.generation, generation + 1);
    ck_assert_ptr_nonnull(queued_command_payload_last(CONTR(pl)->cs, CLIENT_CMD_CELESTIAL));
    uint32_t closed_door = closure_cell(pl, &closure, 30, 32);
    ck_assert_uint_eq((closed_door >> CELESTIAL_CLOSURE_CLASS_SHIFT(1)) & 3U, 0);
    generation = closure.generation;
    celestial_closure_free(&closure);

    /* A wall hides the far door, which stays as it was when last seen while
     * its real state changes out of sight. */
    for (int y = 30; y <= 34; y++) {
        closure_structure(map, 38, y, MISC_OBJECT, FLAG_BLOCKSVIEW, NULL, NULL);
    }
    closure_redraw(pl);
    if (closure_last(pl, &closure)) {
        ck_assert_uint_eq(closure_cell(pl, &closure, 40, 32), far_open);
        generation = closure.generation;
        celestial_closure_free(&closure);
    }
    SET_FLAG(far_door, FLAG_DOOR_CLOSED);
    closure_redraw(pl);
    /* Nothing visible changed: no pair at all, so neither the state nor its
     * timing reaches the client. */
    ck_assert_ptr_null(queued_command_payload_last(CONTR(pl)->cs, CLIENT_CMD_CELESTIAL_STRUCTURE));
    MapCell *remembered = map_client_cache_cell(&CONTR(pl)->cs->lastmap, 0,
                                                40 - (pl->x + (CONTR(pl)->cs->mapx + 1) / 2 -
                                                      CONTR(pl)->cs->mapx),
                                                32 - (pl->y + (CONTR(pl)->cs->mapy + 1) / 2 -
                                                      CONTR(pl)->cs->mapy),
                                                false);
    ck_assert_ptr_nonnull(remembered);
    ck_assert_uint_eq(remembered->celestial_structure, far_open);
    (void)generation;
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_omits_plugin_controlled_static_faces) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *lower = closure_open_world("/closure/ask-lower");
    mapstruct *upper = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(upper->path, "/closure/ask-upper");
    closure_fixture_schema(upper);
    FREE_AND_COPY_HASH(lower->tile_path[TILED_UP], upper->path);
    FREE_AND_COPY_HASH(upper->tile_path[TILED_DOWN], lower->path);
    lower->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = lower;
    lower->celestial_sky_above = CELESTIAL_SKY_LINKED;
    lower->celestial_boundary[TILED_UP] = CELESTIAL_BOUNDARY_CONTINUOUS;
    upper->celestial_boundary[TILED_DOWN] = CELESTIAL_BOUNDARY_CONTINUOUS;
    /* The viewer stands under a roof, which the camera cuts away. */
    object *scripted = NULL;
    for (int y = 29; y <= 33; y++) {
        for (int x = 29; x <= 33; x++) {
            object *roof = arch_get("roof_thatch");
            roof->x = x;
            roof->y = y;
            roof = object_insert_map(roof, upper, NULL, 0);
            ck_assert_ptr_nonnull(roof);
            if (x == 32 && y == 31) {
                scripted = roof;
            }
        }
    }
    /* A plugin decides per viewer whether this roof cell is shown. */
    scripted->event_flags |= EVENT_FLAG(EVENT_ASK_SHOW);
    request_move_player(&pl, lower, 31, 31);
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    uint32_t under_plain = closure_cell(pl, &closure, 30, 31);
    uint32_t under_scripted = closure_cell(pl, &closure, 32, 31);
    ck_assert_uint_ne(under_plain, 0);
    ck_assert_uint_ne(under_scripted, 0);
    ck_assert_uint_eq((under_plain >> CELESTIAL_CLOSURE_OVERHEAD_SHIFT) & 3U, 0);
    ck_assert_uint_eq((under_scripted >> CELESTIAL_CLOSURE_OVERHEAD_SHIFT) & 3U, 3);
    celestial_closure_free(&closure);
    todtick = saved_hour;
}
END_TEST

/** An indoor viewer under a cut-away roof whose one sky opening, above the
 * viewer, is reached only through a door on the hidden upper level. */
typedef struct closure_hidden_door {
    mapstruct *lower, *upper;
    object *door;
} closure_hidden_door;

static closure_hidden_door closure_hidden_door_fixture(void) {
    closure_hidden_door fixture;
    fixture.lower = closure_open_world("/closure/door-lower");
    fixture.upper = get_empty_map(64, 64);
    mapstruct *lower = fixture.lower, *upper = fixture.upper;
    FREE_AND_COPY_HASH(upper->path, "/closure/door-upper");
    closure_fixture_schema(upper);
    FREE_AND_COPY_HASH(lower->tile_path[TILED_UP], upper->path);
    FREE_AND_COPY_HASH(upper->tile_path[TILED_DOWN], lower->path);
    lower->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = lower;
    lower->celestial_sky_above = CELESTIAL_SKY_LINKED;
    lower->celestial_boundary[TILED_UP] = CELESTIAL_BOUNDARY_CONTINUOUS;
    upper->celestial_boundary[TILED_DOWN] = CELESTIAL_BOUNDARY_CONTINUOUS;
    /* A roof over the room except above the viewer's cell (32, 30). */
    for (int y = 26; y <= 36; y++) {
        for (int x = 26; x <= 38; x++) {
            if (x == 32 && y == 30) {
                continue;
            }
            object *roof = arch_get("roof_thatch");
            roof->x = x;
            roof->y = y;
            ck_assert_ptr_nonnull(object_insert_map(roof, upper, NULL, 0));
        }
    }
    /* The opening is covered above and walled on three sides; its fourth
     * side is a door to the open upper level. */
    upper->celestial_rectangles = xcalloc(1, sizeof(celestial_rectangle_t));
    upper->celestial_rectangle_count = 1;
    upper->celestial_rectangles[0] = (celestial_rectangle_t){
        .type = CELESTIAL_RECT_SKY_COVERED, .x = 32, .y = 30, .width = 1, .height = 1};
    closure_structure(upper, 31, 30, MISC_OBJECT, FLAG_BLOCKSVIEW, NULL, NULL);
    closure_structure(upper, 33, 30, MISC_OBJECT, FLAG_BLOCKSVIEW, NULL, NULL);
    closure_structure(upper, 32, 29, MISC_OBJECT, FLAG_BLOCKSVIEW, NULL, NULL);
    fixture.door = closure_structure(upper, 32, 31, DOOR, -1, "celestial_transmission_open",
                                     "open");
    ck_assert(object_set_value(fixture.door, "celestial_transmission_closed", "opaque", true));
    return fixture;
}

static void closure_hidden_door_set(closure_hidden_door *fixture, bool closed) {
    if (closed) {
        SET_FLAG(fixture->door, FLAG_DOOR_CLOSED);
    } else {
        CLEAR_FLAG(fixture->door, FLAG_DOOR_CLOSED);
    }
    celestial_light_invalidate(fixture->upper);
}

START_TEST(test_hidden_door_state_does_not_reach_base_radiance) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    (void)celestial_override_clear();
    closure_hidden_door fixture = closure_hidden_door_fixture();
    /* The viewer stands under the roof, which the camera cuts away; the room
     * cell under the opening is in view. */
    request_move_player(&pl, fixture.lower, 34, 32);
    MapSpace *room = GET_MAP_SPACE_PTR(fixture.lower, 32, 30);

    /* Find an hour when the hidden door decides the room's gameplay light,
     * which is what the base used to carry. */
    int found = -1;
    int32_t open_value = 0, closed_value = 0;
    for (int hour = 5; hour <= 19 && found < 0; hour++) {
        todtick = 5 * HOURS_PER_MONTH + hour;
        closure_hidden_door_set(&fixture, false);
        celestial_light_ensure(fixture.lower);
        open_value = room->celestial_light_value;
        closure_hidden_door_set(&fixture, true);
        celestial_light_ensure(fixture.lower);
        closed_value = room->celestial_light_value;
        if (open_value != closed_value) {
            found = hour;
        }
    }
    ck_assert_msg(found >= 0, "the hidden door never changes the room's light");
    ck_assert_int_gt(open_value, closed_value);

    todtick = 5 * HOURS_PER_MONTH + found;
    /* A steady lamp keeps the room's objects visible in both door states:
     * MAP2 already shows nothing in a room too dark to see, which is
     * gameplay visibility; this test isolates what the door alone sends. */
    object *lamp = arch_get("letter");
    lamp->glow_radius = 13;
    lamp->light_color = UINT32_C(0xffffff);
    lamp->x = 33;
    lamp->y = 31;
    ck_assert_ptr_nonnull(object_insert_map(lamp, fixture.lower, NULL, INS_NO_MERGE));
    closure_hidden_door_set(&fixture, false);
    closure_redraw(pl);
    socket_struct *cs = CONTR(pl)->cs;
    int ax = 32 - (pl->x + (cs->mapx + 1) / 2 - cs->mapx);
    int ay = 30 - (pl->y + (cs->mapy + 1) / 2 - cs->mapy);
    MapCell *cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert_uint_ne(cell->light_known[0], 0);
    uint16_t base[NUM_SUB_LAYERS], base_rgb[NUM_SUB_LAYERS][3];
    memcpy(base, cell->light_radiance, sizeof(base));
    memcpy(base_rgb, cell->light_rgb_radiance, sizeof(base_rgb));
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    /* Neither the opening nor the door is in the viewer's closure. */
    ck_assert_uint_ne(closure_cell(pl, &closure, 32, 30), 0);
    int x0 = pl->x + (cs->mapx + 1) / 2 - cs->mapx, y0 = pl->y + (cs->mapy + 1) / 2 - cs->mapy;
    ck_assert_uint_eq(celestial_closure_value(&closure, 1, 32 - x0, 30 - y0), 0);
    ck_assert_uint_eq(celestial_closure_value(&closure, 1, 32 - x0, 31 - y0), 0);
    celestial_closure_free(&closure);

    /* Closing the door out of sight changes the gameplay field, but not one
     * byte the viewer receives: the base and the closure stay as they were. */
    closure_hidden_door_set(&fixture, true);
    closure_redraw(pl);
    ck_assert_int_eq(room->celestial_light_value, closed_value);
    cell = map_client_cache_cell(&cs->lastmap, 0, ax, ay, false);
    ck_assert_ptr_nonnull(cell);
    ck_assert(memcmp(cell->light_radiance, base, sizeof(base)) == 0);
    ck_assert(memcmp(cell->light_rgb_radiance, base_rgb, sizeof(base_rgb)) == 0);
    ck_assert_ptr_null(queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL_STRUCTURE));
    ck_assert_ptr_null(queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL));
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_applies_map2_direction_filtering) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *lower = closure_open_world("/closure/direction-lower");
    mapstruct *upper = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(upper->path, "/closure/direction-upper");
    closure_fixture_schema(upper);
    FREE_AND_COPY_HASH(lower->tile_path[TILED_UP], upper->path);
    FREE_AND_COPY_HASH(upper->tile_path[TILED_DOWN], lower->path);
    lower->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = lower;
    lower->celestial_sky_above = CELESTIAL_SKY_LINKED;
    lower->celestial_boundary[TILED_UP] = CELESTIAL_BOUNDARY_CONTINUOUS;
    upper->celestial_boundary[TILED_DOWN] = CELESTIAL_BOUNDARY_CONTINUOUS;
    /* The viewer stands under a roof, which the camera cuts away. The roofs
     * west and east of the viewer are drawn by direction: MAP2 shows a
     * direction-0 object west of the center, never east of it. */
    object *roofs[2] = {NULL, NULL};
    for (int y = 29; y <= 33; y++) {
        for (int x = 29; x <= 33; x++) {
            object *roof = arch_get("roof_thatch");
            roof->x = x;
            roof->y = y;
            if (y == 31 && (x == 30 || x == 32)) {
                SET_FLAG(roof, FLAG_DRAW_DIRECTION);
                roof->direction = 0;
            }
            roof = object_insert_map(roof, upper, NULL, 0);
            ck_assert_ptr_nonnull(roof);
            if (y == 31 && (x == 30 || x == 32)) {
                roofs[x == 30 ? 0 : 1] = roof;
            }
        }
    }
    request_move_player(&pl, lower, 31, 31);
    socket_struct *cs = CONTR(pl)->cs;
    ck_assert(map2_direction_shown(roofs[0], pl, cs->mapx_2 - 1, cs->mapy_2));
    ck_assert(!map2_direction_shown(roofs[1], pl, cs->mapx_2 + 1, cs->mapy_2));
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    uint32_t under_shown = closure_cell(pl, &closure, 30, 31);
    uint32_t under_omitted = closure_cell(pl, &closure, 32, 31);
    ck_assert_uint_ne(under_shown, 0);
    ck_assert_uint_ne(under_omitted, 0);
    /* The shown roof shades; the omitted one is never disclosed. */
    ck_assert_uint_eq((under_shown >> CELESTIAL_CLOSURE_OVERHEAD_SHIFT) & 3U, 0);
    ck_assert_uint_eq((under_omitted >> CELESTIAL_CLOSURE_OVERHEAD_SHIFT) & 3U, 3);
    celestial_closure_free(&closure);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_omits_cells_whose_objects_are_all_filtered) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *map = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(map->path, "/closure/filtered");
    closure_fixture_schema(map);
    /* One cell shows its object; the other holds only an invisible one, so
     * MAP2 presents it empty and its structure is never disclosed. */
    closure_structure(map, 30, 32, MISC_OBJECT, -1, NULL, NULL);
    closure_structure(map, 34, 32, MISC_OBJECT, FLAG_IS_INVISIBLE, NULL, NULL);
    request_move_player(&pl, map, 32, 32);
    ck_assert(!QUERY_FLAG(pl, FLAG_SEE_INVISIBLE));
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    ck_assert_uint_ne(closure_cell(pl, &closure, 30, 32), 0);
    ck_assert_uint_eq(closure_cell(pl, &closure, 34, 32), 0);
    celestial_closure_free(&closure);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_static_faces_read_only_selected_objects) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *lower = closure_open_world("/closure/selected-lower");
    mapstruct *upper = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(upper->path, "/closure/selected-upper");
    closure_fixture_schema(upper);
    FREE_AND_COPY_HASH(lower->tile_path[TILED_UP], upper->path);
    FREE_AND_COPY_HASH(upper->tile_path[TILED_DOWN], lower->path);
    lower->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = lower;
    lower->celestial_sky_above = CELESTIAL_SKY_LINKED;
    lower->celestial_boundary[TILED_UP] = CELESTIAL_BOUNDARY_CONTINUOUS;
    upper->celestial_boundary[TILED_DOWN] = CELESTIAL_BOUNDARY_CONTINUOUS;
    /* The viewer stands under a roof the camera cuts away. Above (32, 31) an
     * opaque roof lies beneath a glass one on the same layer: MAP2 selects
     * the glass, so the one beneath is never disclosed. */
    for (int y = 29; y <= 33; y++) {
        for (int x = 29; x <= 33; x++) {
            object *roof = arch_get("roof_thatch");
            roof->x = x;
            roof->y = y;
            ck_assert_ptr_nonnull(object_insert_map(roof, upper, NULL, 0));
        }
    }
    object *glass = arch_get("roof_thatch");
    glass->x = 32;
    glass->y = 31;
    ck_assert(object_set_value(glass, "celestial_transmission", "glass", true));
    glass = object_insert_map(glass, upper, NULL, 0);
    ck_assert_ptr_nonnull(glass);
    MapSpace *msp = GET_MAP_SPACE_PTR(upper, 32, 31);
    ck_assert_ptr_eq(GET_MAP_SPACE_LAYER(msp, glass->layer, glass->sub_layer), glass);
    request_move_player(&pl, lower, 31, 31);
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    uint32_t under_glass = closure_cell(pl, &closure, 32, 31);
    ck_assert_uint_ne(under_glass, 0);
    ck_assert_uint_eq((under_glass >> CELESTIAL_CLOSURE_OVERHEAD_SHIFT) & 3U, 1);
    ck_assert_uint_ne(under_glass & CELESTIAL_CLOSURE_OVERHEAD_APERTURE, 0);
    celestial_closure_free(&closure);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_static_faces_skip_camera_hidden_exits) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *lower = closure_open_world("/closure/exit-lower");
    mapstruct *upper = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(upper->path, "/closure/exit-upper");
    closure_fixture_schema(upper);
    FREE_AND_COPY_HASH(lower->tile_path[TILED_UP], upper->path);
    FREE_AND_COPY_HASH(upper->tile_path[TILED_DOWN], lower->path);
    lower->tile_map[TILED_UP] = upper;
    upper->tile_map[TILED_DOWN] = lower;
    lower->celestial_sky_above = CELESTIAL_SKY_LINKED;
    lower->celestial_boundary[TILED_UP] = CELESTIAL_BOUNDARY_CONTINUOUS;
    upper->celestial_boundary[TILED_DOWN] = CELESTIAL_BOUNDARY_CONTINUOUS;
    /* The viewer stands under a roof the camera cuts away; above (32, 31) is
     * no roof but an exit that also counts as a floor. MAP2 withholds the
     * exit there, so it must not shade the cell below either. */
    for (int y = 29; y <= 33; y++) {
        for (int x = 29; x <= 33; x++) {
            if (x == 32 && y == 31) {
                continue;
            }
            object *roof = arch_get("roof_thatch");
            roof->x = x;
            roof->y = y;
            ck_assert_ptr_nonnull(object_insert_map(roof, upper, NULL, 0));
        }
    }
    object *exit = arch_get("stairs_down");
    exit->x = 32;
    exit->y = 31;
    SET_FLAG(exit, FLAG_IS_FLOOR);
    exit = object_insert_map(exit, upper, NULL, 0);
    ck_assert_ptr_nonnull(exit);
    ck_assert_uint_ne(celestial_structure_faces(exit) & CELESTIAL_FACE_DOWN, 0);
    request_move_player(&pl, lower, 31, 31);
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    uint32_t under_exit = closure_cell(pl, &closure, 32, 31);
    ck_assert_uint_ne(under_exit, 0);
    ck_assert_uint_eq((under_exit >> CELESTIAL_CLOSURE_OVERHEAD_SHIFT) & 3U, 3);
    celestial_closure_free(&closure);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_is_resent_when_the_window_moves) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    /* A uniform map: the window-relative closure bytes are the same after a
     * step, but they describe other cells. */
    mapstruct *map = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(map->path, "/closure/uniform");
    closure_fixture_schema(map);
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            closure_structure(map, x, y, MISC_OBJECT, -1, NULL, NULL);
        }
    }
    request_move_player(&pl, map, 32, 32);
    closure_redraw(pl);
    celestial_closure_t before;
    ck_assert(closure_last(pl, &before));
    packet_struct *payload =
        queued_command_payload_last(CONTR(pl)->cs, CLIENT_CMD_CELESTIAL_STRUCTURE);
    size_t before_len = payload->len;
    uint8_t *before_bytes = xmalloc(before_len);
    memcpy(before_bytes, payload->data, before_len);
    request_move_player(&pl, map, 33, 32);
    closure_redraw(pl);
    celestial_closure_t after;
    ck_assert(closure_last(pl, &after));
    ck_assert_uint_eq(after.generation, before.generation + 1);
    payload = queued_command_payload_last(CONTR(pl)->cs, CLIENT_CMD_CELESTIAL_STRUCTURE);
    /* Byte for byte the same apart from the generation. */
    ck_assert_uint_eq(payload->len, before_len);
    ck_assert(memcmp(payload->data + 4, before_bytes + 4, before_len - 4) == 0);
    free(before_bytes);
    celestial_closure_free(&before);
    celestial_closure_free(&after);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_too_large_is_sent_as_open_air) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *map = closure_open_world("/closure/large");
    request_move_player(&pl, map, 32, 32);
    size_t limit = map2_closure_payload_max_exchange_for_test(64);
    closure_redraw(pl);
    (void)map2_closure_payload_max_exchange_for_test(limit);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    /* The depth is not dropped: every cell of it is sent as an outside
     * record, which the client solves as open air and still updates. */
    ck_assert_uint_gt(closure.count, 0);
    const celestial_closure_fragment_t *fragment = &closure.fragments[0];
    ck_assert_int_eq(fragment->depth, 0);
    uint32_t open_air = fragment->values[0];
    ck_assert_uint_eq(open_air, CELESTIAL_CLOSURE_OUTSIDE_RECORD);
    for (size_t i = 0; i < (size_t)fragment->width * fragment->height; i++) {
        ck_assert_uint_eq(fragment->values[i], open_air);
    }
    celestial_closure_free(&closure);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_view_prepares_every_shown_stack_for_the_next_hour) {
    unsigned long saved_hour = todtick;
    (void)celestial_override_clear();
    mapstruct *west = ready_map_name("/shattered_islands/world_0_68", NULL, 0);
    ck_assert_ptr_nonnull(west);
    mapstruct *east = get_map_from_tiled(west, TILED_EAST);
    ck_assert_ptr_nonnull(east);
    object *pl = player_get_dummy(NULL, NULL);
    todtick = 5 * HOURS_PER_MONTH + 10;
    /* The viewer stands at the seam: the update shows both stacks. */
    request_move_player(&pl, west, 23, 18);
    /* The view loads the stacks it shows a few maps a tick, and a job waits
     * for room on the budget; later updates admit the rest. */
    for (int update = 0; update < 12; update++) {
        pticks++;
        closure_redraw(pl);
        celestial_light_process_steps_for_test(10000000);
    }
    ck_assert_ptr_nonnull(east->tile_map[TILED_UP]);
    ck_assert(west->celestial_light_keyframe_valid);
    ck_assert(east->celestial_light_keyframe_valid);
    /* At the hour boundary both promote: no stack rebuilds inside MAP2. */
    uint64_t builds = celestial_light_rebuilds_for_test();
    todtick++;
    closure_redraw(pl);
    ck_assert_uint_eq(celestial_light_rebuilds_for_test(), builds);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_fallback_resends_membership_changes) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *map = closure_open_world("/closure/fallback-membership");
    request_move_player(&pl, map, 32, 32);
    socket_struct *cs = CONTR(pl)->cs;
    size_t limit = map2_closure_payload_max_exchange_for_test(64);
    closure_redraw(pl);
    ck_assert_ptr_nonnull(queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL_STRUCTURE));
    closure_redraw(pl);
    ck_assert_ptr_null(queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL_STRUCTURE));
    /* An interior cell loses its only object: as outside records the bytes
     * stay the same, but the cell left the closure, so a pair is sent. */
    object *structure = NULL;
    for (object *op = GET_MAP_OB(map, 30, 30); op != NULL; op = op->above) {
        if (op->type == MISC_OBJECT) {
            structure = op;
        }
    }
    ck_assert_ptr_nonnull(structure);
    object_remove(structure, 0);
    object_destroy(structure);
    closure_redraw(pl);
    ck_assert_ptr_nonnull(queued_command_payload_last(cs, CLIENT_CMD_CELESTIAL_STRUCTURE));
    (void)map2_closure_payload_max_exchange_for_test(limit);
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_seams_ignore_out_of_view_residency) {
    /* A seam cell whose neighbor across the seam is outside the MAP2 window:
     * whether that map is resident (perhaps for another player) or not, and
     * whatever its profile, the face fails closed. Inside the window the
     * view keeps the neighbor resident, and the real seam decides. */
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    mapstruct *west = get_empty_map(64, 64);
    mapstruct *east = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(west->path, "/closure/residency-west");
    FREE_AND_COPY_HASH(east->path, "/closure/residency-east");
    closure_fixture_schema(west);
    closure_fixture_schema(east);
    FREE_AND_COPY_HASH(west->tile_path[TILED_EAST], east->path);
    west->celestial_boundary[TILED_EAST] = CELESTIAL_BOUNDARY_CONTINUOUS;
    east->celestial_boundary[TILED_WEST] = CELESTIAL_BOUNDARY_CONTINUOUS;
    object *structure = closure_structure(west, 63, 32, MISC_OBJECT, -1, NULL, NULL);
    celestial_closure_accumulator_t sent;
    celestial_closure_begin(&sent);
    celestial_closure_accumulate(&sent, structure);
    uint8_t all = 0x3fU, east_outside = 0x3fU & ~(1U << 1);
    uint32_t values[2];
    for (int resident = 0; resident < 2; resident++) {
        west->tile_map[TILED_EAST] = resident ? east : NULL;
        east->tile_map[TILED_WEST] = resident ? west : NULL;
        values[resident] =
            celestial_closure_cell_value(&sent, west, 63, 32, pl, 16, 16, east_outside);
    }
    ck_assert_uint_eq(values[0], values[1]);
    ck_assert_uint_eq(values[0] & CELESTIAL_CLOSURE_CONTINUOUS_EAST, 0);
    /* Inside the window the resident neighbor's real seam is continuous. */
    west->tile_map[TILED_EAST] = east;
    east->tile_map[TILED_WEST] = west;
    ck_assert_uint_ne(celestial_closure_cell_value(&sent, west, 63, 32, pl, 16, 16, all) &
                          CELESTIAL_CLOSURE_CONTINUOUS_EAST,
                      0);
    /* A neighbor on the same map is continuous wherever it lies. */
    ck_assert_uint_ne(celestial_closure_cell_value(&sent, west, 63, 32, pl, 16, 16, 0) &
                          CELESTIAL_CLOSURE_CONTINUOUS_WEST,
                      0);
    west->tile_map[TILED_EAST] = NULL;
    east->tile_map[TILED_WEST] = NULL;
}
END_TEST

START_TEST(test_celestial_closure_splits_maps_repeated_by_a_link_cycle) {
    /* Two narrow maps linked east and west into a cycle alternate across the
     * window, so each map's bounding rectangle covers the other's cells:
     * the depth is sent as non-overlapping row runs, and MAP2 publishes. */
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *a = get_empty_map(3, 64);
    mapstruct *b = get_empty_map(3, 64);
    FREE_AND_COPY_HASH(a->path, "/closure/cycle-a");
    FREE_AND_COPY_HASH(b->path, "/closure/cycle-b");
    closure_fixture_schema(a);
    closure_fixture_schema(b);
    a->tile_map[TILED_EAST] = b;
    a->tile_map[TILED_WEST] = b;
    b->tile_map[TILED_EAST] = a;
    b->tile_map[TILED_WEST] = a;
    for (int y = 28; y <= 36; y++) {
        for (int x = 0; x < 3; x++) {
            closure_structure(a, x, y, MISC_OBJECT, -1, NULL, NULL);
            closure_structure(b, x, y, MISC_OBJECT, -1, NULL, NULL);
        }
    }
    request_move_player(&pl, a, 1, 32);
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    size_t depth0 = 0;
    for (size_t i = 0; i < closure.count; i++) {
        depth0 += closure.fragments[i].depth == 0;
    }
    /* More than one fragment per map: the placements are separated. */
    ck_assert_uint_gt(depth0, 2);
    celestial_closure_free(&closure);
    a->tile_map[TILED_EAST] = a->tile_map[TILED_WEST] = NULL;
    b->tile_map[TILED_EAST] = b->tile_map[TILED_WEST] = NULL;
    todtick = saved_hour;
}
END_TEST

START_TEST(test_celestial_closure_headers_too_large_coalesce_by_depth) {
    mapstruct *old_map;
    object *pl;
    check_setup_env_pl(&old_map, &pl);
    unsigned long saved_hour = todtick;
    todtick = 5 * HOURS_PER_MONTH + 12;
    mapstruct *west = get_empty_map(64, 64);
    mapstruct *east = get_empty_map(64, 64);
    FREE_AND_COPY_HASH(west->path, "/closure/coalesce-west");
    FREE_AND_COPY_HASH(east->path, "/closure/coalesce-east");
    closure_fixture_schema(west);
    closure_fixture_schema(east);
    west->tile_map[TILED_EAST] = east;
    east->tile_map[TILED_WEST] = west;
    /* Structure on both sides of the seam puts both maps in the closure. */
    for (int y = 28; y <= 36; y++) {
        for (int x = 56; x < 64; x++) {
            closure_structure(west, x, y, MISC_OBJECT, -1, NULL, NULL);
        }
        for (int x = 0; x < 4; x++) {
            closure_structure(east, x, y, MISC_OBJECT, -1, NULL, NULL);
        }
    }
    request_move_player(&pl, west, 60, 32);
    /* Normally each map is its own fragment. */
    closure_redraw(pl);
    celestial_closure_t closure;
    ck_assert(closure_last(pl, &closure));
    size_t depth0 = 0;
    for (size_t i = 0; i < closure.count; i++) {
        depth0 += closure.fragments[i].depth == 0;
    }
    ck_assert_uint_eq(depth0, 2);
    celestial_closure_free(&closure);
    /* With no room even for open-air fragment headers, each depth becomes one
     * open-air fragment over both maps, so every cell is still stored. */
    size_t limit = map2_closure_payload_max_exchange_for_test(1);
    closure_redraw(pl);
    (void)map2_closure_payload_max_exchange_for_test(limit);
    ck_assert(closure_last(pl, &closure));
    ck_assert_uint_gt(closure.count, 0);
    for (size_t i = 0; i < closure.count; i++) {
        const celestial_closure_fragment_t *fragment = &closure.fragments[i];
        for (size_t j = i + 1; j < closure.count; j++) {
            ck_assert_int_ne(closure.fragments[j].depth, fragment->depth);
        }
        if (fragment->depth == 0) {
            int east_x = 64 - pl->x + CONTR(pl)->cs->mapx_2;
            ck_assert_int_lt(fragment->x, east_x);
            ck_assert_int_ge(fragment->x + fragment->width, east_x + 1);
        }
        for (size_t cell = 0; cell < (size_t)fragment->width * fragment->height; cell++) {
            ck_assert_uint_eq(fragment->values[cell], fragment->values[0]);
        }
        ck_assert_uint_eq(fragment->values[0], CELESTIAL_CLOSURE_OUTSIDE_RECORD);
    }
    celestial_closure_free(&closure);
    /* Too many fragments coalesce the same way, whatever their size: after
     * an ordinary update restores both fragments, a cap of one merges them. */
    closure_redraw(pl);
    celestial_closure_t capped;
    size_t fragments_limit = map2_closure_fragments_max_exchange_for_test(1);
    closure_redraw(pl);
    (void)map2_closure_fragments_max_exchange_for_test(fragments_limit);
    ck_assert(closure_last(pl, &capped));
    /* Collection stops at the cap and describes each depth directly, the
     * same shape as the size fallback: one outside-record fragment per depth
     * over its closure cells. */
    size_t capped_depth0 = 0;
    for (size_t i = 0; i < capped.count; i++) {
        const celestial_closure_fragment_t *fragment = &capped.fragments[i];
        for (size_t j = 0; j < i; j++) {
            ck_assert_int_ne(capped.fragments[j].depth, fragment->depth);
        }
        for (size_t cell = 0; cell < (size_t)fragment->width * fragment->height; cell++) {
            ck_assert_uint_eq(fragment->values[cell], CELESTIAL_CLOSURE_OUTSIDE_RECORD);
        }
        if (fragment->depth == 0) {
            capped_depth0++;
            int east_x = 64 - pl->x + CONTR(pl)->cs->mapx_2;
            ck_assert_int_lt(fragment->x, east_x);
            ck_assert_int_ge(fragment->x + fragment->width, east_x + 1);
        }
    }
    ck_assert_uint_eq(capped_depth0, 1);
    celestial_closure_free(&capped);
    west->tile_map[TILED_EAST] = NULL;
    east->tile_map[TILED_WEST] = NULL;
    todtick = saved_hour;
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("request");
    TCase *tc_core = tcase_create("Core");
    tcase_set_timeout(tc_core, 30);

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    TCase *tc_closure = tcase_create("Celestial closure");
    /* Full-field server and client solves over authored Brynknot views. */
    tcase_set_timeout(tc_closure, 600);
    tcase_add_unchecked_fixture(tc_closure, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_closure, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_closure);
    tcase_add_test(tc_closure, test_celestial_closure_matches_server_solver_and_gameplay);
    tcase_add_test(tc_closure, test_celestial_closure_matches_server_solver_under_roofs);
    tcase_add_test(tc_closure, test_covered_wall_boundary_sends_its_floor);
    tcase_add_test(tc_closure, test_celestial_closure_matches_server_solver_in_brynknot);
    tcase_add_test(tc_closure, test_celestial_closure_discloses_only_sent_structure);
    tcase_add_test(tc_closure, test_celestial_closure_omits_plugin_controlled_static_faces);
    tcase_add_test(tc_closure, test_celestial_closure_applies_map2_direction_filtering);
    tcase_add_test(tc_closure, test_celestial_closure_static_faces_read_only_selected_objects);
    tcase_add_test(tc_closure, test_hidden_door_state_does_not_reach_base_radiance);
    tcase_add_test(tc_closure, test_view_prepares_every_shown_stack_for_the_next_hour);
    tcase_add_test(tc_closure, test_celestial_closure_static_faces_skip_camera_hidden_exits);
    tcase_add_test(tc_closure, test_celestial_closure_omits_cells_whose_objects_are_all_filtered);
    tcase_add_test(tc_closure, test_celestial_closure_is_resent_when_the_window_moves);
    tcase_add_test(tc_closure, test_celestial_closure_too_large_is_sent_as_open_air);
    tcase_add_test(tc_closure, test_celestial_closure_headers_too_large_coalesce_by_depth);
    tcase_add_test(tc_closure, test_celestial_closure_splits_maps_repeated_by_a_link_cycle);
    tcase_add_test(tc_closure, test_celestial_closure_seams_ignore_out_of_view_residency);
    tcase_add_test(tc_closure, test_celestial_closure_fallback_resends_membership_changes);
    tcase_add_test(tc_core, test_removed_player_connection_keeps_servicing_queued_output);
    tcase_add_test(tc_core, test_map_name_metadata_handles_transient_unnamed_maps);
    tcase_add_test(tc_core, test_talk_target_binds_actor_without_selection_acknowledgement);
    tcase_add_test(tc_core, test_talk_target_rejects_stale_identity_without_nearby_fallback);
    tcase_add_test(tc_core, test_talk_target_requires_complete_frame_before_admission);
    tcase_add_test(tc_core, test_talk_target_publication_range_and_replay_budget);
    tcase_add_test(tc_core, test_talk_target_message_bounds_are_transactional);
    tcase_add_test(tc_core, test_target_admission_is_reset_on_connection_initialization);
    tcase_add_test(tc_core, test_target_replays_are_bounded_per_connection_tick);
    tcase_add_test(tc_core, test_target_reclamation_skips_borrowed_layer_iterator_epilogue);
    tcase_add_test(tc_core, test_target_packet_includes_current_level_and_plain_name);
    tcase_add_test(tc_core, test_target_select_requires_exact_packet_before_mutation);
    tcase_add_test(tc_core, test_target_stale_forged_and_unavailable_depth_resolve_self);
    tcase_add_test(tc_core, test_target_exact_depth_and_count_authorize_upper_actor);
    tcase_add_test(tc_core, test_target_publication_tracks_each_living_sub_layer);
    tcase_add_test(tc_core, test_wizardry_level_change_refreshes_spell_cost_once);
    tcase_add_test(tc_core, test_setup_round_trip_uses_current_option_ids);
    tcase_add_test(tc_core, test_setup_rejects_unknown_option);
    tcase_add_test(tc_core, test_initial_setup_completion_is_transactional);
    tcase_add_test(tc_core, test_retired_join_password_setup_is_rejected);
    tcase_add_test(tc_core, test_command_policy_covers_every_connection_phase);
    tcase_add_test(tc_core, test_out_of_order_player_command_is_not_queued);
    tcase_add_test(tc_core, test_clear_immediately_discards_queued_commands_and_stops_run);
    tcase_add_test(tc_core, test_scoped_clear_replaces_only_queued_movement_stream);
    tcase_add_test(tc_core, test_scoped_clear_replaces_only_untagged_directional_fire);
    tcase_add_test(tc_core, test_zero_and_stale_scoped_clears_preserve_movement_state);
    tcase_add_test(tc_core, test_invalid_scoped_clear_preserves_queued_commands);
    tcase_add_test(tc_core, test_direction_zero_move_clears_deferred_path);
    tcase_add_test(tc_core, test_replacement_tombstones_do_not_delay_latest_direction);
    tcase_add_test(tc_core, test_quick_running_tap_executes_before_ordered_stop);
    tcase_add_test(tc_core, test_canceled_movement_bytes_do_not_exhaust_live_queue_limit);
    tcase_add_test(tc_core, test_opposite_scoped_clear_does_not_scan_near_limit_fire_index);
    tcase_add_test(tc_core, test_move_and_fire_require_exact_v1078_payloads);
    tcase_add_test(tc_core, test_malformed_tombstone_queue_is_discarded_safely);
    tcase_add_test(tc_core, test_only_valid_post_setup_activity_refreshes_login_deadline);
    tcase_add_test(tc_core, test_access_busy_retains_received_and_queued_frames);
#ifdef __linux__
    tcase_add_test(tc_core, test_invalid_access_attempts_do_not_lock_out_valid_codes);
    tcase_add_test(tc_core, test_access_completed_auth_waits_for_session_authority);
    tcase_add_test(tc_core, test_access_completed_auth_socket_defers_busy_result);
    tcase_add_test(tc_core, test_access_completed_auth_cannot_revive_expired_login);
    tcase_add_test(tc_core, test_access_completed_auth_reservations_cancel_and_shutdown);
#endif
    tcase_add_test(tc_core, test_access_permissions_follow_the_active_character);
    tcase_add_test(tc_core, test_access_revocation_denies_queued_private_result);
    tcase_add_test(tc_core, test_keepalive_echoes_identifier);
    tcase_add_test(tc_core, test_version_requires_exact_match);
    tcase_add_test(tc_core, test_move_path_walkable_target_reaches_exact_coordinate);
    tcase_add_test(tc_core, test_move_path_blocked_target_stops_at_deterministic_adjacent_tile);
    tcase_add_test(tc_core, test_move_path_occupied_target_stops_at_adjacent_tile);
    tcase_add_test(tc_core, test_move_path_blocks_opaque_passable_target);
    tcase_add_test(tc_core, test_move_path_adjacent_opaque_target_matches_direct_movement);
    tcase_add_test(tc_core, test_move_path_unreachable_request_clears_existing_queue);
    tcase_add_test(tc_core, test_move_path_center_request_clears_existing_queue);
    tcase_add_test(tc_core, test_move_path_unmapped_request_clears_existing_queue);
    tcase_add_test(tc_core, test_move_path_does_not_queue_partial_search_result);
    tcase_add_test(tc_core, test_move_path_opening_door_retains_queue_for_retry);
    tcase_add_test(tc_core, test_move_path_invalid_request_preserves_existing_queue);
    tcase_add_test(tc_core, test_move_path_new_blockage_stops_without_displacement);
    tcase_add_test(tc_core, test_new_and_connected_map_updates_synchronize_world_clock);
    tcase_add_test(tc_core, test_brynknot_east_seam_emits_valid_connected_map);
    tcase_add_test(tc_core, test_incuna_unchanged_roof_level_remains_present);
    tcase_add_test(tc_core, test_view_loads_upper_level_for_linked_sky_light);
    tcase_add_test(tc_core, test_local_player_remains_visible_without_disclosing_dark_actors);
    tcase_add_test(tc_core, test_zero_lit_roof_is_serialized_and_xray_vision_remains_authorized);
    tcase_add_test(tc_core, test_sealed_stack_sends_no_upper_story_through_floor_gaps);
    tcase_add_test(tc_core, test_underground_city_ii_hides_level_above);
    tcase_add_test(tc_core, test_retained_fow_reentry_resends_zero_light_state);
    tcase_add_test(tc_core, test_map_exit_semantic_not_disclosed_by_boundary_geometry);
    tcase_add_test(tc_core, test_greyton_roof_only_cover_hides_city_portal_face);
    tcase_add_test(tc_core, test_region_exploration_grants_only_visible_public_base_cells);
    tcase_add_test(tc_core, test_celestial_inputs_precede_map_and_resend_only_on_change);
    tcase_add_test(tc_core, test_celestial_profiles_come_only_from_authorized_cells);
    tcase_add_test(tc_core, test_celestial_generation_exhaustion_closes_the_connection);
    tcase_add_test(tc_core, test_aborted_celestial_publication_commits_no_exploration);
    tcase_add_test(tc_core, test_celestial_profiles_skip_maps_without_closure_records);
    tcase_add_test(tc_core, test_view_skips_preparation_of_stacks_it_renders_nothing_of);
    tcase_add_test(tc_core, test_remembered_fog_is_bound_to_its_map_cell);
    tcase_add_test(tc_core, test_local_light_color_stays_out_of_base_radiance);
    tcase_add_test(tc_core, test_map_exit_semantic_tracks_visible_layer_and_cache_changes);
    tcase_add_test(tc_core,
                   test_map_exit_semantic_accepts_usable_destination_forms_without_loading);
    tcase_add_test(tc_core, test_dense_colored_level_splits_at_tile_boundaries);
    tcase_add_test(tc_core, test_odd_view_los_matches_emitted_map_coordinates);
    tcase_add_test(tc_core, test_client_lighting_fields_follow_sent_objects_only);
    tcase_add_test(tc_core, test_client_lighting_cache_fields_add_no_padding);
    tcase_add_test(tc_core, test_client_lighting_remembered_tiles_keep_coarse_light);
    tcase_add_test(tc_core, test_closing_door_turns_lit_corridor_into_remembered_fog);
    tcase_add_test(tc_core, test_client_lighting_coarse_level_leaves_out_own_light);
    tcase_add_test(tc_core, test_remembered_light_records_split_at_tile_boundaries);
    return s;
}

void check_server_request(void) {
    check_run_suite(suite(), __FILE__);
}
