/*************************************************************************
 * Atrinik server item-socket update regression tests.
 ************************************************************************/

#include <global.h>
#include <server_main.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <arch.h>
#include <disease.h>
#include <object.h>
#include <object_methods.h>
#include <player.h>
#include <server.h>
#include <spells.h>
#include <player_status.h>
#include <toolkit/packet.h>

static packet_struct *queued_command_find(socket_struct *cs, uint8_t type) {
    packet_struct *found = NULL;
    for (packet_struct *packet = cs->packets; packet != NULL; packet = packet->next) {
        if (packet->type == type) {
            found = packet;
        }
    }
    return found;
}

static bool queued_drawinfo_has(socket_struct *cs, const char *expected) {
    for (packet_struct *packet = cs->packets; packet != NULL; packet = packet->next) {
        if (packet->type != CLIENT_CMD_DRAWINFO) {
            continue;
        }
        packet_reader_t reader;
        char color[64];
        char message[HUGE_BUF];
        packet_reader_init(&reader, packet->data, packet->len);
        (void)packet_reader_read_uint8(&reader);
        ck_assert(packet_reader_read_string(&reader, VS(color)));
        ck_assert(packet_reader_read_string(&reader, VS(message)));
        ck_assert_int_eq(packet_reader_error(&reader), PACKET_ERROR_NONE);
        if (strcmp(message, expected) == 0) {
            return true;
        }
    }
    return false;
}

static void assert_status_entry(packet_reader_t *reader,
                                const char *expected_key,
                                const char *expected_name,
                                int32_t expected_seconds) {
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    char name[ATRINIK_PLAYER_STATUS_NAME_SIZE + 1U];
    char tooltip[ATRINIK_PLAYER_STATUS_TOOLTIP_SIZE + 1U];
    ck_assert(packet_reader_read_string(reader, VS(key)));
    ck_assert_str_eq(key, expected_key);
    ck_assert_uint_gt(packet_reader_read_uint16(reader), 0);
    ck_assert(packet_reader_read_string(reader, VS(name)));
    ck_assert_str_eq(name, expected_name);
    ck_assert(packet_reader_read_string(reader, VS(tooltip)));
    ck_assert_int_eq(packet_reader_read_int32(reader), expected_seconds);
}

static void assert_status_entry_face(packet_reader_t *reader,
                                     const char *expected_key,
                                     const char *expected_face,
                                     const char *expected_name,
                                     int32_t expected_seconds) {
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    char name[ATRINIK_PLAYER_STATUS_NAME_SIZE + 1U];
    char tooltip[ATRINIK_PLAYER_STATUS_TOOLTIP_SIZE + 1U];
    ck_assert(packet_reader_read_string(reader, VS(key)));
    ck_assert_str_eq(key, expected_key);
    ck_assert_uint_eq(packet_reader_read_uint16(reader), (uint16_t)find_face(expected_face, 0));
    ck_assert(packet_reader_read_string(reader, VS(name)));
    ck_assert_str_eq(name, expected_name);
    ck_assert(packet_reader_read_string(reader, VS(tooltip)));
    ck_assert_int_eq(packet_reader_read_int32(reader), expected_seconds);
}

static void assert_spell_extra_message(const char *message, size_t expected_length) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);

    object *spell = arch_get("spell_transform_wealth");
    ck_assert_ptr_nonnull(spell);
    spell->stats.sp = SP_TRANSFORM_WEALTH;
    FREE_AND_COPY_HASH(spell->msg, message);

    packet_struct *packet = packet_new(0, 128, 64);
    add_object_to_packet(packet, spell, pl, CMD_APPLY_ACTION_NORMAL, UPD_TYPE | UPD_EXTRA, 0);

    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint32(&reader), spell->count);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), SPELL);
    (void)packet_reader_read_uint8(&reader);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), 255);
    (void)packet_reader_read_uint16(&reader);
    (void)packet_reader_read_uint32(&reader);
    (void)packet_reader_read_uint32(&reader);

    char received[ATRINIK_PROTOCOL_ITEM_EXTRA_MESSAGE_SIZE];
    ck_assert(packet_reader_read_string(&reader, VS(received)));
    ck_assert_uint_eq(strlen(received), expected_length);
    ck_assert(packet_reader_finish(&reader));

    packet_free(packet);
    object_destroy(spell);
    object_destroy(pl);
}

static void assert_skill_extra_message(const char *message, size_t expected_length) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->socket_version = 1065;

    object *skill = arch_get("skill_wizardry_spells");
    ck_assert_ptr_nonnull(skill);
    FREE_AND_COPY_HASH(skill->msg, message);

    packet_struct *packet = packet_new(0, 128, 64);
    add_object_to_packet(packet, skill, pl, CMD_APPLY_ACTION_NORMAL, UPD_TYPE | UPD_EXTRA, 0);

    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint32(&reader), skill->count);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), SKILL);
    (void)packet_reader_read_uint8(&reader);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), 255);
    (void)packet_reader_read_uint8(&reader);
    (void)packet_reader_read_int64(&reader);

    char received[ATRINIK_PROTOCOL_ITEM_EXTRA_MESSAGE_SIZE];
    ck_assert(packet_reader_read_string(&reader, VS(received)));
    ck_assert_uint_eq(strlen(received), expected_length);
    ck_assert(packet_reader_finish(&reader));

    packet_free(packet);
    object_destroy(skill);
    object_destroy(pl);
}

START_TEST(test_spell_extra_message_wire_limit) {
    char exact[ATRINIK_PROTOCOL_ITEM_EXTRA_MESSAGE_SIZE];
    memset(exact, 'x', 252);
    memcpy(exact + 252, "\xE2\x82\xAC", 3);
    exact[255] = '\0';
    assert_spell_extra_message(exact, 255);

    char oversized_ascii[ATRINIK_PROTOCOL_ITEM_EXTRA_MESSAGE_SIZE + 1U];
    memset(oversized_ascii, 'x', sizeof(oversized_ascii) - 1U);
    oversized_ascii[sizeof(oversized_ascii) - 1U] = '\0';
    assert_spell_extra_message(oversized_ascii, 255);

    char oversized_utf8[ATRINIK_PROTOCOL_ITEM_EXTRA_MESSAGE_SIZE + 1U];
    memset(oversized_utf8, 'x', 253);
    memcpy(oversized_utf8 + 253, "\xE2\x82\xAC", 3);
    oversized_utf8[256] = '\0';
    assert_spell_extra_message(oversized_utf8, 253);
    assert_skill_extra_message(oversized_ascii, 255);
}
END_TEST

START_TEST(test_update_map_item_name_and_count_marks_look_stale) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);

    object *stack = arch_get("torch");
    stack->x = pl->x;
    stack->y = pl->y;
    stack = object_insert_map(stack, map, NULL, INS_NO_MERGE);

    uint8_t old_update = GET_MAP_UPDATE_COUNTER(map, stack->x, stack->y);
    stack->nrof = 2;
    esrv_update_item(UPD_NAME | UPD_NROF, stack);

    ck_assert_uint_eq(GET_MAP_UPDATE_COUNTER(map, stack->x, stack->y), (uint8_t)(old_update + 1));

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_disease_infection_duplicate_and_cure) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    socket_buffer_clear(CONTR(pl)->cs);

    object *carrier = arch_get("flu");
    ck_assert_ptr_nonnull(carrier);
    ck_assert(disease_infect(carrier, pl, true));

    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry(&reader, "disease:flu", "flu", -1);
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    ck_assert(!disease_infect(carrier, pl, true));
    ck_assert_ptr_null(queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS));

    object *stronger = arch_get("flu");
    ck_assert_ptr_nonnull(stronger);
    stronger->level = carrier->level + 1;
    socket_buffer_clear(CONTR(pl)->cs);
    ck_assert(disease_infect(stronger, pl, true));
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry(&reader, "disease:flu", "flu", -1);
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    player_status_send_snapshot(pl);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_SNAPSHOT);
    ck_assert_uint_eq(packet_reader_read_uint16(&reader), 1);
    assert_status_entry(&reader, "disease:flu", "flu", -1);
    ck_assert(packet_reader_finish(&reader));

    object *removed = NULL;
    FOR_INV_PREPARE(pl, tmp) {
        if (tmp->type == DISEASE) {
            removed = tmp;
            break;
        }
    }
    FOR_INV_FINISH();
    ck_assert_ptr_nonnull(removed);
    socket_buffer_clear(CONTR(pl)->cs);
    object_remove(removed, 0);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry(&reader, "disease:flu", "flu", -1);
    ck_assert(packet_reader_finish(&reader));
    object_destroy(removed);

    socket_buffer_clear(CONTR(pl)->cs);
    ck_assert(disease_cure(pl, NULL));
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_str_eq(key, "disease:flu");
    ck_assert(packet_reader_finish(&reader));

    object_destroy(carrier);
    object_destroy(stronger);
    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_hidden_disease_lifecycle_and_snapshot) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    socket_buffer_clear(CONTR(pl)->cs);

    object *disease = arch_get("flu");
    ck_assert_ptr_nonnull(disease);
    disease = object_insert_into(disease, pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(disease);
    ck_assert(player_status_should_publish(disease));

    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry(&reader, "disease:flu", "flu", -1);
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    esrv_send_inventory(pl, pl);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_SNAPSHOT);
    ck_assert_uint_eq(packet_reader_read_uint16(&reader), 1);
    assert_status_entry(&reader, "disease:flu", "flu", -1);
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    object_remove(disease, 0);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_str_eq(key, "disease:flu");
    ck_assert(packet_reader_finish(&reader));
    object_destroy(disease);

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_explicit_force_allowlist) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    socket_buffer_clear(CONTR(pl)->cs);

    static const char *const published[] = {
        "blindness",
        "confusion",
        "depletion",
        "force_effect",
        "slowness",
        "soul_depletion",
    };
    for (size_t i = 0; i < arraysize(published); i++) {
        socket_buffer_clear(CONTR(pl)->cs);
        object *effect = arch_get(published[i]);
        ck_assert_ptr_nonnull(effect);
        SET_FLAG(effect, FLAG_APPLIED);
        effect = object_insert_into(effect, pl, INS_NO_MERGE);
        ck_assert_ptr_nonnull(effect);
        ck_assert(player_status_should_publish(effect));
        ck_assert_ptr_nonnull(queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS));
    }

    static const char *const excluded[] = {
        "force",
        "immunity",
        "player_force",
        "town_portal",
        "marker",
        "ability_stone_throw",
        "symptom",
    };
    for (size_t i = 0; i < arraysize(excluded); i++) {
        socket_buffer_clear(CONTR(pl)->cs);
        object *effect = arch_get(excluded[i]);
        ck_assert_ptr_nonnull(effect);
        SET_FLAG(effect, FLAG_APPLIED);
        effect = object_insert_into(effect, pl, INS_NO_MERGE);
        ck_assert_ptr_nonnull(effect);
        ck_assert(!player_status_should_publish(effect));
        ck_assert_ptr_null(queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS));
    }

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_poison_and_timed_force_refresh_and_remove) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    socket_buffer_clear(CONTR(pl)->cs);

    object *poison = arch_get("poisoning");
    ck_assert_ptr_nonnull(poison);
    poison = object_insert_into(poison, pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(poison);
    ck_assert(player_status_should_publish(poison));
    ck_assert_ptr_nonnull(queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS));

    socket_buffer_clear(CONTR(pl)->cs);
    object *effect = arch_get("force_effect");
    ck_assert_ptr_nonnull(effect);
    SET_FLAG(effect, FLAG_APPLIED);
    SET_FLAG(effect, FLAG_IS_USED_UP);
    effect->speed = 0.05;
    effect->speed_left = -1.0;
    effect->stats.food = 10;
    effect = object_insert_into(effect, pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(effect);

    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    char name[ATRINIK_PLAYER_STATUS_NAME_SIZE + 1U];
    char tooltip[ATRINIK_PLAYER_STATUS_TOOLTIP_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_uint_gt(packet_reader_read_uint16(&reader), 0);
    ck_assert(packet_reader_read_string(&reader, VS(name)));
    ck_assert(packet_reader_read_string(&reader, VS(tooltip)));
    ck_assert_int_gt(packet_reader_read_int32(&reader), 0);
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    effect->stats.food = 20;
    esrv_update_item(UPD_EXTRA, effect);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);

    socket_buffer_clear(CONTR(pl)->cs);
    CLEAR_FLAG(effect, FLAG_APPLIED);
    esrv_update_item(UPD_FLAGS, effect);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    char removed_key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(removed_key)));
    ck_assert_str_eq(removed_key, key);
    ck_assert(packet_reader_finish(&reader));

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_capacity_resnapshots_membership_changes) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;

    pl->speed = 0.1;
    attack_peform_paralyze(pl, 1.0);
    ck_assert(QUERY_FLAG(pl, FLAG_PARALYZED));

    for (size_t i = 0; i < ATRINIK_PLAYER_STATUS_MAX_STATUSES + 1U; i++) {
        socket_buffer_clear(CONTR(pl)->cs);
        object *effect = arch_get("force_effect");
        ck_assert_ptr_nonnull(effect);
        SET_FLAG(effect, FLAG_APPLIED);
        if (i % 2U == 0U) {
            char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
            snprintf((key), sizeof((key)), "capacity:%zu", i);
            ck_assert(player_status_set(effect, key, "capacity", "Capacity test.", effect->face));
        }
        effect = object_insert_into(effect, pl, INS_NO_MERGE);
        ck_assert_ptr_nonnull(effect);
    }

    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_SNAPSHOT);
    ck_assert_uint_eq(packet_reader_read_uint16(&reader), ATRINIK_PLAYER_STATUS_MAX_STATUSES);
    assert_status_entry_face(&reader,
                             "condition:paralysis",
                             "paralysis.101",
                             "paralysis",
                             (int32_t)ceil(-pl->speed_left / FABS(pl->speed) / MAX_TICKS));
    char keys[ATRINIK_PLAYER_STATUS_MAX_STATUSES - 1U][ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    for (size_t i = 0; i < arraysize(keys); i++) {
        char name[ATRINIK_PLAYER_STATUS_NAME_SIZE + 1U];
        char tooltip[ATRINIK_PLAYER_STATUS_TOOLTIP_SIZE + 1U];
        ck_assert(packet_reader_read_string(&reader, VS(keys[i])));
        ck_assert_uint_gt(packet_reader_read_uint16(&reader), 0);
        ck_assert(packet_reader_read_string(&reader, VS(name)));
        ck_assert(packet_reader_read_string(&reader, VS(tooltip)));
        (void)packet_reader_read_int32(&reader);
        for (size_t j = 0; j < i; j++) {
            ck_assert_str_ne(keys[i], keys[j]);
        }
    }
    ck_assert(packet_reader_finish(&reader));

    object *removed = pl->inv;
    ck_assert_ptr_nonnull(removed);
    socket_buffer_clear(CONTR(pl)->cs);
    object_remove(removed, 0);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_SNAPSHOT);
    ck_assert_uint_eq(packet_reader_read_uint16(&reader), ATRINIK_PLAYER_STATUS_MAX_STATUSES);
    object_destroy(removed);

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_explicit_opt_in_lifecycle) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    socket_buffer_clear(CONTR(pl)->cs);

    object *effect = arch_get("force");
    ck_assert_ptr_nonnull(effect);
    effect = object_insert_into(effect, pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(effect);
    ck_assert(!player_status_should_publish(effect));
    ck_assert_ptr_null(queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS));

    ck_assert(player_status_set(effect,
                                "condition:test",
                                "test condition",
                                "An explicitly published test condition.",
                                effect->face));
    ck_assert(player_status_should_publish(effect));
    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry(&reader, "condition:test", "test condition", -1);
    ck_assert(packet_reader_finish(&reader));

    StringBuffer *serialized = stringbuffer_new();
    object_dump_rec(effect, serialized);
    char *serialized_string = stringbuffer_finish(serialized);
    object *roundtrip = object_load_str(serialized_string);
    ck_assert_ptr_nonnull(roundtrip);
    ck_assert_msg(object_get_value(roundtrip, "player_status_key") != NULL,
                  "%s",
                  serialized_string);
    ck_assert_str_eq(object_get_value(roundtrip, "player_status_key"), "condition:test");
    ck_assert_str_eq(object_get_value(roundtrip, "player_status_name"), "test condition");
    ck_assert_str_eq(object_get_value(roundtrip, "player_status_tooltip"),
                     "An explicitly published test condition.");
    ck_assert_uint_eq(roundtrip->face->number, effect->face->number);
    ck_assert_uint_gt(roundtrip->face->number, 0);
    ck_assert_ptr_nonnull(roundtrip->name);
    roundtrip = object_insert_into(roundtrip, pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(roundtrip);
    ck_assert(player_status_should_publish(roundtrip));
    free(serialized_string);

    socket_buffer_clear(CONTR(pl)->cs);
    player_status_send_snapshot(pl);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_SNAPSHOT);
    ck_assert_uint_eq(packet_reader_read_uint16(&reader), 1);
    assert_status_entry(&reader, "condition:test", "test condition", -1);
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    object_remove(effect, 0);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry(&reader, "condition:test", "test condition", -1);
    ck_assert(packet_reader_finish(&reader));
    object_destroy(effect);

    socket_buffer_clear(CONTR(pl)->cs);
    object_remove(roundtrip, 0);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_str_eq(key, "condition:test");
    ck_assert(packet_reader_finish(&reader));
    object_destroy(roundtrip);
    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_source_presentation_and_stable_key) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;

    object *source = arch_get("apple");
    object *effect = arch_get("force");
    ck_assert_ptr_nonnull(source);
    ck_assert_ptr_nonnull(effect);
    set_attr_value(&effect->stats, STR, 2);
    effect->protection[ATNR_FIRE] = 15;
    effect->attack[ATNR_COLD] = 20;
    effect->stats.food = 10;
    effect->speed = 0.002;
    effect->speed_left = -1.0;
    SET_FLAG(effect, FLAG_IS_USED_UP);
    ck_assert(player_status_set_from_source(effect, source, "food"));
    effect = object_insert_into(effect, pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(effect);

    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    char name[ATRINIK_PLAYER_STATUS_NAME_SIZE + 1U];
    char tooltip[ATRINIK_PLAYER_STATUS_TOOLTIP_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert(strncmp(key, "food:", strlen("food:")) == 0);
    ck_assert_uint_gt(packet_reader_read_uint16(&reader), 0);
    ck_assert(packet_reader_read_string(&reader, VS(name)));
    ck_assert_str_eq(name, "red apple");
    ck_assert(packet_reader_read_string(&reader, VS(tooltip)));
    ck_assert_ptr_nonnull(strstr(tooltip, "Str +2"));
    ck_assert_ptr_nonnull(strstr(tooltip, "fire protection 15%"));
    ck_assert_ptr_nonnull(strstr(tooltip, "cold attack 20%"));
    ck_assert_int_eq(packet_reader_read_int32(&reader), 625);
    ck_assert(packet_reader_finish(&reader));

    object *same_effect = arch_get("force");
    set_attr_value(&same_effect->stats, STR, 2);
    same_effect->protection[ATNR_FIRE] = 15;
    same_effect->attack[ATNR_COLD] = 20;
    same_effect->stats.food = 50;
    ck_assert(player_status_set_from_source(same_effect, source, "food"));
    ck_assert_str_eq(object_get_value(effect, "player_status_key"),
                     object_get_value(same_effect, "player_status_key"));

    New_Face same_face = *source->face;
    same_face.number++;
    source->face = &same_face;
    object *renumbered_effect = arch_get("force");
    set_attr_value(&renumbered_effect->stats, STR, 2);
    renumbered_effect->protection[ATNR_FIRE] = 15;
    renumbered_effect->attack[ATNR_COLD] = 20;
    ck_assert(player_status_set_from_source(renumbered_effect, source, "food"));
    ck_assert_str_eq(object_get_value(effect, "player_status_key"),
                     object_get_value(renumbered_effect, "player_status_key"));

    FREE_AND_COPY_HASH(source->title, "hidden title");
    FREE_AND_COPY_HASH(source->artifact, "hidden_artifact");
    object *hidden_identity_effect = arch_get("force");
    set_attr_value(&hidden_identity_effect->stats, STR, 2);
    hidden_identity_effect->protection[ATNR_FIRE] = 15;
    hidden_identity_effect->attack[ATNR_COLD] = 20;
    ck_assert(player_status_set_from_source(hidden_identity_effect, source, "food"));
    ck_assert_str_eq(object_get_value(effect, "player_status_key"),
                     object_get_value(hidden_identity_effect, "player_status_key"));

    object_destroy(hidden_identity_effect);
    object_destroy(renumbered_effect);
    object_destroy(same_effect);
    object_destroy(source);
    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_paralysis_refresh_snapshot_and_cure) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    socket_buffer_clear(CONTR(pl)->cs);

    pl->speed = 0.1;
    pl->speed_left = 0.0;
    attack_peform_paralyze(pl, 1.0);
    ck_assert(QUERY_FLAG(pl, FLAG_PARALYZED));
    ck_assert(pl->speed_left < 0.0);

    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry_face(&reader,
                             "condition:paralysis",
                             "paralysis.101",
                             "paralysis",
                             (int32_t)ceil(-pl->speed_left / FABS(pl->speed) / MAX_TICKS));
    ck_assert(packet_reader_finish(&reader));

    double first_debt = pl->speed_left;
    socket_buffer_clear(CONTR(pl)->cs);
    attack_peform_paralyze(pl, 1.0);
    ck_assert(pl->speed_left < first_debt);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry_face(&reader,
                             "condition:paralysis",
                             "paralysis.101",
                             "paralysis",
                             (int32_t)ceil(-pl->speed_left / FABS(pl->speed) / MAX_TICKS));
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    pl->speed = 1.0;
    living_update_player(pl);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry_face(&reader,
                             "condition:paralysis",
                             "paralysis.101",
                             "paralysis",
                             (int32_t)ceil(-pl->speed_left / FABS(pl->speed) / MAX_TICKS));
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    player_status_send_snapshot(pl);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_SNAPSHOT);
    ck_assert_uint_eq(packet_reader_read_uint16(&reader), 1);
    assert_status_entry_face(&reader,
                             "condition:paralysis",
                             "paralysis.101",
                             "paralysis",
                             (int32_t)ceil(-pl->speed_left / FABS(pl->speed) / MAX_TICKS));
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    pl->speed_left = 0.0;
    pl->direction = 1;
    const uint8_t push[] = {SERVER_CMD_PLAYER_CMD, '/', 'p', 'u', 's', 'h', '\0'};
    ck_assert(socket_server_command_queue_append(CONTR(pl)->cs, push, sizeof(push)));
    ck_assert_int_eq(handle_newcs_player(CONTR(pl)), 0);
    ck_assert(!QUERY_FLAG(pl, FLAG_PARALYZED));
    ck_assert(queued_drawinfo_has(CONTR(pl)->cs, "You fail to push anything."));
    ck_assert(!queued_drawinfo_has(CONTR(pl)->cs, "You are unable to push anything."));
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_str_eq(key, "condition:paralysis");
    ck_assert(packet_reader_finish(&reader));

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_paralysis_pvp_death_clear) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    pl->speed = 0.1;
    attack_peform_paralyze(pl, 1.0);
    ck_assert(QUERY_FLAG(pl, FLAG_PARALYZED));

    map->map_flags |= MAP_FLAG_PVP;
    socket_buffer_clear(CONTR(pl)->cs);
    kill_player(pl, true, false);
    ck_assert(!QUERY_FLAG(pl, FLAG_PARALYZED));
    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_str_eq(key, "condition:paralysis");
    ck_assert(packet_reader_finish(&reader));

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_native_consumable_producers) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;

    object *food = arch_get("apple");
    ck_assert_ptr_nonnull(food);
    FREE_AND_COPY_HASH(food->title, "of might");
    set_attr_value(&food->stats, STR, 2);
    food->speed_left = 0.1;
    SET_FLAG(food, FLAG_CURSED);
    food = object_insert_into(food, pl, INS_NO_MERGE);
    socket_buffer_clear(CONTR(pl)->cs);
    manual_apply(pl, food, 0);
    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    char name[ATRINIK_PLAYER_STATUS_NAME_SIZE + 1U];
    char tooltip[ATRINIK_PLAYER_STATUS_TOOLTIP_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert(strncmp(key, "food:", strlen("food:")) == 0);
    (void)packet_reader_read_uint16(&reader);
    ck_assert(packet_reader_read_string(&reader, VS(name)));
    /* Eating magical food identifies it, so its title shows. */
    ck_assert_str_eq(name, "cursed red apple of might");
    ck_assert(packet_reader_read_string(&reader, VS(tooltip)));
    ck_assert_ptr_nonnull(strstr(tooltip, "Str -4"));
    ck_assert_int_gt(packet_reader_read_int32(&reader), 0);
    ck_assert(packet_reader_finish(&reader));

    object *potion = arch_get("potion_generic");
    ck_assert_ptr_nonnull(potion);
    potion->stats.food = 1;
    set_attr_value(&potion->stats, DEX, 1);
    potion->protection[ATNR_COLD] = 10;
    SET_FLAG(potion, FLAG_DAMNED);
    potion = object_insert_into(potion, pl, INS_NO_MERGE);
    socket_buffer_clear(CONTR(pl)->cs);
    manual_apply(pl, potion, 0);
    object *potion_effect = NULL;
    FOR_INV_PREPARE(pl, tmp) {
        const char *status_key = object_get_value(tmp, "player_status_key");
        if (status_key != NULL && strncmp(status_key, "potion:", strlen("potion:")) == 0) {
            potion_effect = tmp;
            break;
        }
    }
    FOR_INV_FINISH();
    ck_assert_ptr_nonnull(potion_effect);
    ck_assert(QUERY_FLAG(potion_effect, FLAG_IS_USED_UP));
    ck_assert(FABS(potion_effect->speed) >= 0.000001);
    ck_assert_int_gt(potion_effect->stats.food, 0);
    ck_assert_int_eq(get_attr_value(&potion_effect->stats, DEX), -2);
    ck_assert_int_eq(potion_effect->protection[ATNR_COLD], -20);
    ck_assert_ptr_nonnull(strstr(object_get_value(potion_effect, "player_status_name"), "damned"));
    ck_assert_ptr_nonnull(
        strstr(object_get_value(potion_effect, "player_status_tooltip"), "Dex -2"));
    ck_assert_ptr_nonnull(
        strstr(object_get_value(potion_effect, "player_status_tooltip"), "cold protection -20%"));
    socket_buffer_clear(CONTR(pl)->cs);
    player_status_update(potion_effect);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);

    object_destroy(pl);
}
END_TEST

START_TEST(test_player_status_word_of_recall_cancel) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    CONTR(pl)->cs->state = ST_PLAYING;
    socket_buffer_clear(CONTR(pl)->cs);

    ck_assert_ptr_nonnull(spells[SP_WOR].at);
    snprintf((CONTR(pl)->savebed_map), sizeof((CONTR(pl)->savebed_map)), "%s", "/emergency");
    ck_assert_int_eq(cast_wor(pl, pl), 1);
    object *recall = NULL;
    FOR_INV_PREPARE(pl, tmp) {
        if (tmp->type == WORD_OF_RECALL) {
            recall = tmp;
            break;
        }
    }
    FOR_INV_FINISH();
    ck_assert_ptr_nonnull(recall);
    ck_assert(player_status_should_publish(recall));
    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_t reader;
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_UPSERT);
    assert_status_entry(&reader,
                        "spell:word_of_recall",
                        "word of recall",
                        (int32_t)ceil(ABS(recall->speed_left / recall->speed / MAX_TICKS)));
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    object_remove(recall, 0);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    char key[ATRINIK_PLAYER_STATUS_KEY_SIZE + 1U];
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_str_eq(key, "spell:word_of_recall");
    ck_assert(packet_reader_finish(&reader));
    object_destroy(recall);

    socket_buffer_clear(CONTR(pl)->cs);
    ck_assert_int_eq(cast_wor(pl, pl), 1);
    FOR_INV_PREPARE(pl, tmp) {
        if (tmp->type == WORD_OF_RECALL) {
            recall = tmp;
            break;
        }
    }
    FOR_INV_FINISH();
    ck_assert_ptr_nonnull(recall);
    SET_MAP_FLAGS(map, pl->x, pl->y, GET_MAP_FLAGS(map, pl->x, pl->y) | P_NO_MAGIC);
    socket_buffer_clear(CONTR(pl)->cs);
    object_process(recall);
    packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS);
    ck_assert_ptr_nonnull(packet);
    packet_reader_init(&reader, packet->data, packet->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&reader), PLAYER_STATUS_REMOVE);
    ck_assert(packet_reader_read_string(&reader, VS(key)));
    ck_assert_str_eq(key, "spell:word_of_recall");
    ck_assert(packet_reader_finish(&reader));

    socket_buffer_clear(CONTR(pl)->cs);
    ck_assert_int_eq(cast_wor(pl, pl), 0);
    ck_assert_ptr_null(queued_command_find(CONTR(pl)->cs, CLIENT_CMD_PLAYER_STATUS));
    object_destroy(pl);
}
END_TEST

/* Exercise the same persisted load and initialization sequence as player_login.
 * The socket is deliberately PLAYING before its initial snapshots, as in login. */
START_TEST(test_loaded_login_introduces_items_before_updates) {
    mapstruct *map;
    object *saved;
    check_setup_env_pl(&map, &saved);
    FREE_AND_COPY_HASH(saved->name, "Packet Ordering");
    object *bolts = arch_get("bolt");
    ck_assert_ptr_nonnull(bolts);
    bolts->nrof = 3;
    ck_assert_ptr_nonnull(object_insert_into(bolts, saved, INS_NO_MERGE));
    player_save(saved);
    char *path = player_make_path(saved->name, "player.dat");
    char *metrics_path = player_make_path(saved->name, "metrics.dat");
    FILE *fp = fopen(path, "rb");
    ck_assert_ptr_nonnull(fp);

    object *placeholder = player_get_dummy("Packet Restore", NULL);
    player *pl = CONTR(placeholder);
    object_remove(placeholder, 0);
    placeholder->custom_attrset = NULL;
    object_destroy(placeholder);
    pl->ob = object_get();
    pl->cs->state = ST_LOGIN;
    socket_buffer_clear(pl->cs);
    ck_assert(player_load_stream(pl, fp));
    ck_assert_int_eq(fclose(fp), 0);
    pl->ob->custom_attrset = pl;
    object_weight_sum(pl->ob);
    living_update_player(pl->ob);
    link_player_skills(pl->ob);
    ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_ITEM_UPDATE));
    object *item = NULL;
    for (object *tmp = pl->ob->inv; tmp != NULL; tmp = tmp->below) {
        if (tmp->arch == arch_find("bolt")) {
            item = tmp;
            break;
        }
    }
    ck_assert_ptr_nonnull(item);
    uint32_t count = item->nrof;
    object *added = arch_get("bolt");
    added->nrof = 1;
    ck_assert_ptr_eq(object_insert_into(added, pl->ob, 0), item);
    ck_assert_uint_eq(item->nrof, count + 1);
    ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_ITEM_UPDATE));

    pl->cs->state = ST_PLAYING;
    ck_assert(object_enter_map(pl->ob, NULL, map, 1, 1, true));
    added = arch_get("bolt");
    added->nrof = 1;
    ck_assert_ptr_eq(object_insert_into(added, pl->ob, 0), item);
    ck_assert_uint_eq(item->nrof, count + 2);
    object *new_item = object_insert_into(arch_get("sword"), pl->ob, INS_NO_MERGE);
    ck_assert_ptr_nonnull(new_item);
    esrv_update_item(UPD_FLAGS, item);
    esrv_update_item(UPD_WEIGHT, pl->ob);
    esrv_send_item(item);
    ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_ITEM_UPDATE));
    ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_ITEM));

    /* A different inventory must not enable deltas for the player. */
    object *container = object_get();
    container->type = CONTAINER;
    esrv_send_inventory(pl->ob, container);
    esrv_update_item(UPD_NROF, item);
    ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_ITEM_UPDATE));
    socket_buffer_clear(pl->cs);
    object_destroy(container);

    esrv_new_player(pl, pl->ob->weight + pl->ob->carrying);
    added = arch_get("bolt");
    added->nrof = 1;
    ck_assert_ptr_eq(object_insert_into(added, pl->ob, 0), item);
    ck_assert_uint_eq(item->nrof, count + 3);
    object *later_item = object_insert_into(arch_get("sword"), pl->ob, INS_NO_MERGE);
    ck_assert_ptr_nonnull(later_item);
    ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_ITEM_UPDATE));
    ck_assert_ptr_null(queued_command_find(pl->cs, CLIENT_CMD_ITEM));

    esrv_send_inventory(pl->ob, pl->ob);
    packet_struct *snapshot = queued_command_find(pl->cs, CLIENT_CMD_ITEM);
    ck_assert_ptr_nonnull(snapshot);
    packet_reader_t baseline;
    packet_reader_init(&baseline, snapshot->data, snapshot->len);
    ck_assert_uint_eq(packet_reader_read_uint8(&baseline), 1);
    ck_assert_uint_eq(packet_reader_read_uint32(&baseline), pl->ob->count);
    ck_assert_uint_eq(packet_reader_read_uint32(&baseline), pl->ob->count);
    ck_assert_uint_eq(packet_reader_read_uint8(&baseline), 1);
    bool found_stack = false, found_new = false, found_later = false;
    for (object *tmp = pl->ob->inv; tmp != NULL; tmp = tmp->below) {
        if (IS_INVISIBLE(tmp, pl->ob)) {
            continue;
        }
        packet_struct *record = packet_new(0, 128, 256);
        add_object_to_packet(record,
                             tmp,
                             pl->ob,
                             CMD_APPLY_ACTION_NORMAL,
                             UPD_FLAGS | UPD_WEIGHT | UPD_FACE | UPD_DIRECTION | UPD_TYPE |
                                 UPD_NAME | UPD_ANIM | UPD_ANIMSPEED | UPD_NROF | UPD_EXTRA |
                                 UPD_GLOW,
                             0);
        packet_view_t received = packet_reader_read_view(&baseline, record->len);
        ck_assert_ptr_nonnull(received.data);
        ck_assert_uint_eq(received.len, record->len);
        ck_assert_int_eq(memcmp(received.data, record->data, record->len), 0);
        found_stack |= tmp == item;
        found_new |= tmp == new_item;
        found_later |= tmp == later_item;
        packet_free(record);
    }
    ck_assert(found_stack && found_new && found_later);
    ck_assert(packet_reader_finish(&baseline));
    added = arch_get("bolt");
    added->nrof = 1;
    ck_assert_ptr_eq(object_insert_into(added, pl->ob, 0), item);
    ck_assert_uint_eq(item->nrof, count + 4);
    bool introduced_player = false;
    bool introduced_inventory = false;
    unsigned updates = 0;
    for (packet_struct *packet = pl->cs->packets; packet != NULL; packet = packet->next) {
        if (packet->type == CLIENT_CMD_PLAYER) {
            introduced_player = true;
        } else if (packet->type == CLIENT_CMD_ITEM) {
            ck_assert(introduced_player);
            introduced_inventory = true;
        } else if (packet->type == CLIENT_CMD_ITEM_UPDATE) {
            ck_assert(introduced_player && introduced_inventory);
            packet_reader_t reader;
            packet_reader_init(&reader, packet->data, packet->len);
            uint16_t flags = packet_reader_read_uint16(&reader);
            uint32_t tag = packet_reader_read_uint32(&reader);
            if (tag == item->count) {
                ck_assert((flags & UPD_NROF) != 0);
                if (flags & UPD_NAME) {
                    char name[MAX_BUF];
                    ck_assert(packet_reader_read_string(&reader, VS(name)));
                }
                ck_assert_uint_eq(packet_reader_read_uint32(&reader), count + 4);
                ck_assert(packet_reader_finish(&reader));
                updates++;
            } else {
                ck_assert_uint_eq(tag, pl->ob->count);
                ck_assert_uint_eq(flags, UPD_WEIGHT);
            }
        }
    }
    ck_assert(introduced_player && introduced_inventory);
    ck_assert_uint_eq(updates, 1);
    socket_buffer_clear(pl->cs);
    esrv_send_item(item);
    ck_assert_ptr_nonnull(queued_command_find(pl->cs, CLIENT_CMD_ITEM));
    ck_assert_int_eq(unlink(path), 0);
    ck_assert_int_eq(unlink(metrics_path), 0);
    free(path);
    free(metrics_path);
    object_destroy(pl->ob);
    object_destroy(saved);
}
END_TEST

/* The optional output is a synthetic production packet for the client replay
 * fixture. It contains no account, network or authored content data. */
START_TEST(test_sign_notification_wire_fixture) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    object *sign = object_get();
    sign->type = SIGN;
    object_set_value(sign, "notification_message", "A sign", 1);
    object_set_value(sign, "notification_delay", "120000", 1);
    socket_buffer_clear(CONTR(pl)->cs);
    manual_apply(pl, sign, 0);
    packet_struct *packet = queued_command_find(CONTR(pl)->cs, CLIENT_CMD_NOTIFICATION);
    ck_assert_ptr_nonnull(packet);
    const uint8_t expected[] = {0, 'A', ' ', 's', 'i', 'g', 'n', 0, 3, 0, 1, 0xd4, 0xc0};
    ck_assert_uint_eq(packet->len, sizeof(expected));
    ck_assert_int_eq(memcmp(packet->data, expected, sizeof(expected)), 0);
    const char *output = getenv("ATRINIK_TEST_NOTIFICATION_PACKET");
    if (output != NULL) {
        FILE *fp = fopen(output, "wb");
        ck_assert_ptr_nonnull(fp);
        ck_assert_uint_eq(fwrite(packet->data, 1, packet->len, fp), packet->len);
        ck_assert_int_eq(fclose(fp), 0);
    }
    object_destroy(sign);
    object_destroy(pl);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("item");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_loaded_login_introduces_items_before_updates);
    tcase_add_test(tc_core, test_sign_notification_wire_fixture);
    tcase_add_test(tc_core, test_spell_extra_message_wire_limit);
    tcase_add_test(tc_core, test_update_map_item_name_and_count_marks_look_stale);
    tcase_add_test(tc_core, test_player_status_hidden_disease_lifecycle_and_snapshot);
    tcase_add_test(tc_core, test_player_status_disease_infection_duplicate_and_cure);
    tcase_add_test(tc_core, test_player_status_explicit_force_allowlist);
    tcase_add_test(tc_core, test_player_status_poison_and_timed_force_refresh_and_remove);
    tcase_add_test(tc_core, test_player_status_capacity_resnapshots_membership_changes);
    tcase_add_test(tc_core, test_player_status_explicit_opt_in_lifecycle);
    tcase_add_test(tc_core, test_player_status_source_presentation_and_stable_key);
    tcase_add_test(tc_core, test_player_status_paralysis_refresh_snapshot_and_cure);
    tcase_add_test(tc_core, test_player_status_paralysis_pvp_death_clear);
    tcase_add_test(tc_core, test_player_status_native_consumable_producers);
    tcase_add_test(tc_core, test_player_status_word_of_recall_cancel);

    return s;
}

void check_socket_item(void) {
    check_run_suite(suite(), __FILE__);
}
