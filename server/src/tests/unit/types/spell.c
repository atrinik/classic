/*************************************************************************
 * Atrinik server spell level requirement regression tests.
 ************************************************************************/

#include <global.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <arch.h>
#include <metrics.h>
#include <object.h>
#include <object_methods.h>
#include <player.h>
#include <server.h>
#include <server_main.h>
#include <spells.h>
#include <toolkit/packet.h>

#define SPELL_TEST_TOO_LOW "Your wizardry spells skill is too low to use firestorm."

/* Set the wizardry level and refill mana. Firing recomputes the player, which
 * caps mana at the maximum for that level. */
static void set_wizardry(object *pl, int level) {
    CONTR(pl)->skill_ptr[SK_WIZARDRY_SPELLS]->level = level;
    living_update(pl);
    pl->stats.sp = pl->stats.maxsp;
}

static object *fixture(mapstruct **map, int wizardry_level) {
    object *pl;

    toolkit_import(packet);
    check_setup_env_pl(map, &pl);
    object_remove(pl, 0);
    pl->x = pl->y = 12;
    pl = object_insert_map(pl, *map, NULL, INS_NO_MERGE);
    ck_assert_ptr_nonnull(pl);
    init_spells();

    pl->path_denied = 0;
    set_wizardry(pl, wizardry_level);
    return pl;
}

/* Firestorm is level 15, the spell a merchant sells to anyone. */
static object *give_firestorm(object *pl) {
    object *spell = object_insert_into(arch_get("spell_firestorm"), pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(spell);
    ck_assert_int_eq(spell->type, SPELL);
    ck_assert_int_eq(spell->stats.sp, SP_FIRESTORM);
    ck_assert_int_eq(spell->level, 15);
    return spell;
}

/* Send a complete fire command, as the client does. A zero tag fires the
 * readied ranged item. */
static void fire(object *pl, uint8_t dir, tag_t tag) {
    player *controller = CONTR(pl);
    controller->action_attack = global_round_tag;
    socket_buffer_clear(controller->cs);

    packet_struct *packet = packet_new(SERVER_CMD_FIRE, 16, 0);
    packet_writer_write_uint8(packet, dir);
    packet_writer_write_uint32(packet, tag);
    packet_writer_write_uint32(packet, 0);
    socket_command_fire(controller->cs, controller, packet->data, packet->len, 0);
    packet_free(packet);
}

/* Send a fire command without first clearing the action timer. */
static void fire_now(object *pl, uint8_t dir, tag_t tag) {
    player *controller = CONTR(pl);
    socket_buffer_clear(controller->cs);

    packet_struct *packet = packet_new(SERVER_CMD_FIRE, 16, 0);
    packet_writer_write_uint8(packet, dir);
    packet_writer_write_uint32(packet, tag);
    packet_writer_write_uint32(packet, 0);
    socket_command_fire(controller->cs, controller, packet->data, packet->len, 0);
    packet_free(packet);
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

static void assert_refused(object *pl, int sp, uint64_t failed, uint64_t cast) {
    player *controller = CONTR(pl);
    ck_assert_int_eq(pl->stats.sp, sp);
    ck_assert(queued_drawinfo_has(controller->cs, SPELL_TEST_TOO_LOW));
    ck_assert_uint_eq(metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST), cast);
    ck_assert_uint_eq(metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED),
                      failed + 1);
    /* Like a cast refused for mana, it still costs the skill's action time. */
    ck_assert_uint_gt(controller->action_attack, global_round_tag);
}

static void assert_cast(object *pl, int sp, uint64_t failed, uint64_t cast) {
    player *controller = CONTR(pl);
    ck_assert_int_gt(SP_level_spellpoint_cost(pl, SP_FIRESTORM, -1), 0);
    ck_assert_int_eq(pl->stats.sp, sp - SP_level_spellpoint_cost(pl, SP_FIRESTORM, -1));
    ck_assert(!queued_drawinfo_has(controller->cs, SPELL_TEST_TOO_LOW));
    ck_assert_uint_eq(metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST), cast + 1);
    ck_assert_uint_eq(metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED), failed);
}

/* An unreadied spell fired by its tag used to skip the level requirement. */
START_TEST(test_fire_by_tag_below_spell_level_is_refused) {
    mapstruct *map;
    object *pl = fixture(&map, 14);
    object *spell = give_firestorm(pl);
    player *controller = CONTR(pl);
    uint64_t failed = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED);
    uint64_t cast = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST);
    int sp = pl->stats.sp;

    fire(pl, 3, spell->count);

    assert_refused(pl, sp, failed, cast);
    ck_assert(!QUERY_FLAG(spell, FLAG_APPLIED));
}
END_TEST

START_TEST(test_fire_by_tag_at_spell_level_casts) {
    mapstruct *map;
    object *pl = fixture(&map, 15);
    object *spell = give_firestorm(pl);
    player *controller = CONTR(pl);
    uint64_t failed = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED);
    uint64_t cast = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST);
    int sp = pl->stats.sp;

    fire(pl, 3, spell->count);

    assert_cast(pl, sp, failed, cast);
}
END_TEST

/* God mode skips the mana check but not the level requirement, which
 * readying never relaxed for it either. */
START_TEST(test_god_mode_below_spell_level_is_refused) {
    mapstruct *map;
    object *pl = fixture(&map, 14);
    object *spell = give_firestorm(pl);
    player *controller = CONTR(pl);
    controller->tgm = 1;
    pl->stats.sp = 0;
    uint64_t failed = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED);
    uint64_t cast = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST);

    fire(pl, 3, spell->count);
    assert_refused(pl, 0, failed, cast);

    /* At its level the same god mode cast goes through without mana. */
    set_wizardry(pl, 15);
    pl->stats.sp = 0;
    failed = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED);
    fire(pl, 3, spell->count);
    ck_assert(!queued_drawinfo_has(controller->cs, SPELL_TEST_TOO_LOW));
    ck_assert_uint_eq(metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST), cast + 1);
    ck_assert_uint_eq(metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED), failed);
}
END_TEST

/* Readying keeps its requirement and message. */
START_TEST(test_readying_below_spell_level_is_refused) {
    mapstruct *map;
    object *pl = fixture(&map, 14);
    object *spell = give_firestorm(pl);
    socket_buffer_clear(CONTR(pl)->cs);

    player_apply(pl, spell, 0, 0);

    ck_assert(!QUERY_FLAG(spell, FLAG_APPLIED));
    ck_assert_ptr_null(CONTR(pl)->equipment[PLAYER_EQUIP_WEAPON_RANGED]);
    ck_assert(queued_drawinfo_has(CONTR(pl)->cs, SPELL_TEST_TOO_LOW));
}
END_TEST

/* A spell readied at its level is checked again when the readied spell is
 * fired, so a later drop below its level cannot keep it castable. */
START_TEST(test_readied_spell_is_rechecked_when_fired) {
    mapstruct *map;
    object *pl = fixture(&map, 15);
    object *spell = give_firestorm(pl);
    player *controller = CONTR(pl);

    player_apply(pl, spell, 0, 0);
    ck_assert(QUERY_FLAG(spell, FLAG_APPLIED));
    ck_assert_ptr_eq(controller->equipment[PLAYER_EQUIP_WEAPON_RANGED], spell);

    set_wizardry(pl, 14);
    uint64_t failed = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED);
    uint64_t cast = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST);
    int sp = pl->stats.sp;
    fire(pl, 3, 0);
    assert_refused(pl, sp, failed, cast);

    /* The client can also name the readied spell by its tag. */
    failed = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED);
    fire(pl, 3, spell->count);
    assert_refused(pl, sp, failed, cast);

    set_wizardry(pl, 15);
    failed = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_FAILED);
    sp = pl->stats.sp;
    fire(pl, 3, 0);
    assert_cast(pl, sp, failed, cast);
}
END_TEST

/* Wands are not gated by the wizardry level. */
START_TEST(test_wand_cast_ignores_wizardry_level) {
    mapstruct *map;
    object *pl = fixture(&map, 1);
    object *wand = object_get();
    wand->type = WAND;
    FREE_AND_COPY_HASH(wand->name, "wand of firestorm");
    wand->stats.sp = SP_FIRESTORM;
    wand->stats.food = 3;
    wand->level = 2;
    SET_FLAG(wand, FLAG_IDENTIFIED);
    wand = object_insert_into(wand, pl, INS_NO_MERGE);
    SET_FLAG(wand, FLAG_APPLIED);
    CONTR(pl)->equipment[PLAYER_EQUIP_WEAPON_RANGED] = wand;
    int sp = pl->stats.sp;

    fire(pl, 3, 0);

    ck_assert_int_eq(wand->stats.food, 2);
    ck_assert_int_eq(pl->stats.sp, sp);
    ck_assert(!queued_drawinfo_has(CONTR(pl)->cs, SPELL_TEST_TOO_LOW));
}
END_TEST

/* A cast dropped while the action timer runs is told so, once per window;
 * a held fire key (no tag) stays silent. */
START_TEST(test_fire_while_recovering_is_refused_with_a_word) {
    mapstruct *map;
    object *pl = fixture(&map, 15);
    object *spell = give_firestorm(pl);
    player *controller = CONTR(pl);
    uint64_t cast = metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST);

    controller->action_attack = global_round_tag + 10;
    controller->fire_refused_until = 0;
    int sp = pl->stats.sp;
    fire_now(pl, 3, spell->count);
    ck_assert(queued_drawinfo_has(controller->cs, "You are still recovering."));
    ck_assert_int_eq(pl->stats.sp, sp);
    ck_assert_uint_eq(metrics_get(&controller->metrics, METRIC_CHARACTER_SPELLS_CAST), cast);
    ck_assert_uint_eq(controller->action_attack, global_round_tag + 10);

    /* The same window says it once. */
    fire_now(pl, 3, spell->count);
    ck_assert(!queued_drawinfo_has(controller->cs, "You are still recovering."));

    /* A held fire key with the spell readied is not told. */
    player_apply(pl, spell, 0, 0);
    ck_assert_ptr_eq(controller->equipment[PLAYER_EQUIP_WEAPON_RANGED], spell);
    controller->fire_refused_until = 0;
    fire_now(pl, 3, 0);
    ck_assert(!queued_drawinfo_has(controller->cs, "You are still recovering."));
    ck_assert_int_eq(pl->stats.sp, sp);
}
END_TEST

/* A FIRE naming nothing she has, or with nothing readied, is told so. */
START_TEST(test_fire_with_nothing_to_fire_is_refused_with_a_word) {
    mapstruct *map;
    object *pl = fixture(&map, 15);
    player *controller = CONTR(pl);

    controller->fire_refused_until = 0;
    fire(pl, 3, UINT32_MAX);
    ck_assert(queued_drawinfo_has(controller->cs, "You don't have that spell or skill."));
    ck_assert_uint_eq(controller->action_attack, global_round_tag);

    controller->fire_refused_until = 0;
    ck_assert_ptr_null(controller->equipment[PLAYER_EQUIP_WEAPON_RANGED]);
    fire(pl, 3, 0);
    ck_assert(queued_drawinfo_has(controller->cs, "You have nothing readied to fire."));

    /* A ranged slot holding something no skill fires fails the skill
     * check, and is told so. */
    object *ring = object_get();
    ring->type = RING;
    FREE_AND_COPY_HASH(ring->name, "ring");
    ring = object_insert_into(ring, pl, INS_NO_MERGE);
    controller->equipment[PLAYER_EQUIP_WEAPON_RANGED] = ring;
    controller->fire_refused_until = 0;
    fire(pl, 3, 0);
    ck_assert(queued_drawinfo_has(controller->cs, "You lack the skill to use that."));
    ck_assert_uint_eq(controller->action_attack, global_round_tag);

    /* Asked again within the second, it adds no line. */
    fire(pl, 3, 0);
    ck_assert(!queued_drawinfo_has(controller->cs, "You lack the skill to use that."));
    controller->equipment[PLAYER_EQUIP_WEAPON_RANGED] = NULL;
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("spell");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_fire_by_tag_below_spell_level_is_refused);
    tcase_add_test(tc_core, test_fire_by_tag_at_spell_level_casts);
    tcase_add_test(tc_core, test_god_mode_below_spell_level_is_refused);
    tcase_add_test(tc_core, test_readying_below_spell_level_is_refused);
    tcase_add_test(tc_core, test_readied_spell_is_rechecked_when_fired);
    tcase_add_test(tc_core, test_wand_cast_ignores_wizardry_level);
    tcase_add_test(tc_core, test_fire_while_recovering_is_refused_with_a_word);
    tcase_add_test(tc_core, test_fire_with_nothing_to_fire_is_refused_with_a_word);

    return s;
}

void check_types_spell(void) {
    check_run_suite(suite(), __FILE__);
}
