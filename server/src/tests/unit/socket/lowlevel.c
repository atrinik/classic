/*************************************************************************
 * Atrinik server outbound socket queue accounting tests.
 *
 * Copyright 2026 The Atrinik Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 ************************************************************************/

#include <global.h>
#include <server_main.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <object.h>
#include <player.h>
#include <server.h>
#include <toolkit/packet.h>

static packet_struct *raw_packet(const char *data) {
    packet_struct *packet = packet_new(0, strlen(data), 0);
    packet_writer_write_bytes(packet, (const uint8_t *)data, strlen(data));
    return packet;
}

static void assert_queue(const socket_struct *cs, size_t count, size_t bytes) {
    size_t listed_count = 0, listed_bytes = 0;
    for (const packet_struct *packet = cs->packets; packet != NULL; packet = packet->next) {
        listed_count++;
        listed_bytes += packet->len - packet->pos;
    }
    ck_assert_uint_eq(listed_count, count);
    ck_assert_uint_eq(cs->packet_queue_count, count);
    ck_assert_uint_eq(listed_bytes, bytes);
    ck_assert_uint_eq(cs->packet_queue_bytes, bytes);
}

/* Plugins stage raw buffers with append and replace; socket_buffer_write()
 * asserts that the counters cover every queued byte and entry. */
START_TEST(test_append_replace_and_clear_keep_the_queue_counted) {
    object *pl = player_get_dummy(NULL, NULL);
    socket_struct *cs = CONTR(pl)->cs;
    socket_buffer_clear(cs);
    assert_queue(cs, 0, 0);

    packet_struct *first = raw_packet("abc");
    packet_struct *second = raw_packet("hello");
    socket_buffer_append(cs, first);
    socket_buffer_append(cs, second);
    assert_queue(cs, 2, 8);
    ck_assert_ptr_eq(cs->packets, first);
    ck_assert_uint_ne(cs->packet_queue_started_us, 0);

    packet_struct *replacement = raw_packet("1234567");
    socket_buffer_replace(cs, first, replacement);
    assert_queue(cs, 2, 12);
    ck_assert_ptr_eq(cs->packets, replacement);
    ck_assert_ptr_eq(replacement->next, second);

    /* A partly written head counts only its unwritten bytes, as
     * socket_buffer_write() leaves it. */
    replacement->pos = 3;
    cs->packet_queue_bytes -= 3;
    assert_queue(cs, 2, 9);
    packet_struct *last = raw_packet("xy");
    socket_buffer_replace(cs, second, last);
    assert_queue(cs, 2, 6);
    packet_struct *head = raw_packet("z");
    socket_buffer_replace(cs, replacement, head);
    assert_queue(cs, 2, 3);
    ck_assert_ptr_eq(cs->packets, head);
    ck_assert_ptr_eq(head->next, last);

    socket_buffer_clear(cs);
    assert_queue(cs, 0, 0);
    ck_assert_ptr_null(cs->packets);
    ck_assert_uint_eq(cs->packet_queue_started_us, 0);
    object_destroy(pl);
}
END_TEST

/* Clearing gives the queue's packet budget back to later sends. Without a
 * clear, the 3000 sends that python_unit_packets.py makes overflow it, so
 * that fixture fails if s_packets.clear() keeps the budget. */
START_TEST(test_clear_returns_the_send_budget) {
    object *pl = player_get_dummy(NULL, NULL);
    socket_struct *cs = CONTR(pl)->cs;
    socket_buffer_clear(cs);

    for (int index = 0; index < 3000; index++) {
        draw_info(COLOR_WHITE, pl, "packet budget");
        ck_assert_ptr_nonnull(cs->packets);
        socket_buffer_clear(cs);
    }
    ck_assert_int_ne(cs->state, ST_ZOMBIE);
    ck_assert_uint_eq(cs->packet_queue_rejected, 0);

    for (int index = 0; index < 3000; index++) {
        draw_info(COLOR_WHITE, pl, "packet budget");
    }
    ck_assert_int_eq(cs->state, ST_ZOMBIE);
    ck_assert_uint_ne(cs->packet_queue_rejected, 0);
    socket_buffer_clear(cs);
    cs->state = ST_PLAYING;
    cs->packet_queue_rejected = 0;
    object_destroy(pl);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("lowlevel");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_append_replace_and_clear_keep_the_queue_counted);
    tcase_add_test(tc_core, test_clear_returns_the_send_budget);

    return s;
}

void check_socket_lowlevel(void) {
    check_run_suite(suite(), __FILE__);
}
