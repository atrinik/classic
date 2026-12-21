/*************************************************************************
 *           Atrinik, a Multiplayer Online Role Playing Game             *
 *                                                                       *
 *   Copyright 2026 The Atrinik Project                                  *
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
 * Unit tests for the magic bonus of generated treasure, and for the
 * legacy-ignored magic_chance attribute.
 */

#include <global.h>
#include <server_main.h>
#include <initialization.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <arch.h>
#include <object.h>
#include <object_methods.h>

/** Number of RNG seeds tried for each case. */
#define NUM_SEEDS 500

/** Magic-related outcome of generating one item. */
typedef struct outcome {
    int magic;
    bool cursed;
    bool magical;
    bool artifact;
    int64_t value;
    uint32_t weight;
    shstr *title;
    /** Next value of the gameplay RNG, to detect extra or missing rolls. */
    uint64_t next_random;
} outcome_t;

/**
 * Load additional treasure lists through the real treasure parser.
 */
static void load_treasures(const char *contents) {
    /* The test runner points TMPDIR at a private directory, which also holds
     * the leftovers of tests that exit while parsing. */
    const char *tmpdir = getenv("TMPDIR");
    char directory[sizeof(settings.libpath)];
    int length = snprintf((directory),
                          sizeof((directory)),
                          "%s/atrinik-treasure-XXXXXX",
                          tmpdir != NULL ? tmpdir : "/tmp");
    ck_assert_int_lt(length, sizeof(directory));
    ck_assert_ptr_ne(mkdtemp(directory), NULL);

    char path[sizeof(directory) + sizeof("/treasures")];
    snprintf((path), sizeof((path)), "%s/treasures", directory);
    FILE *fp = fopen(path, "wb");
    ck_assert_ptr_ne(fp, NULL);
    ck_assert_int_ne(fputs(contents, fp), EOF);
    ck_assert_int_eq(fclose(fp), 0);

    char libpath[sizeof(settings.libpath)];
    snprintf((libpath), sizeof((libpath)), "%s", settings.libpath);
    snprintf((settings.libpath), sizeof((settings.libpath)), "%s", directory);
    treasure_init();
    snprintf((settings.libpath), sizeof((settings.libpath)), "%s", libpath);

    ck_assert_int_eq(unlink(path), 0);
    ck_assert_int_eq(rmdir(directory), 0);
}

/**
 * Load a treasure list with a single entry.
 *
 * @param keyword
 * "treasure" or "treasureone"; they use different generation functions.
 */
static treasure_list_t *
load_entry(const char *keyword, const char *name, const char *arch, const char *attributes) {
    char buf[HUGE_BUF];
    snprintf((buf),
             sizeof((buf)),
             "%s %s\narch %s\nchance 100\n%s\nend\n",
             keyword,
             name,
             arch,
             attributes);
    load_treasures(buf);

    treasure_list_t *list = treasure_list_find(name);
    ck_assert_ptr_ne(list, NULL);
    return list;
}

static outcome_t
generate(treasure_list_t *list, uint64_t seed, int creator_type, int difficulty, int flags) {
    object *creator = object_get();
    creator->type = creator_type;

    rndm_seed(seed);
    treasure_generate(list, creator, difficulty, flags);
    outcome_t outcome = {.next_random = rndm_u64()};

    object *op = creator->inv;
    ck_assert_ptr_ne(op, NULL);
    ck_assert_ptr_eq(op->below, NULL);
    outcome.magic = op->magic;
    outcome.cursed = QUERY_FLAG(op, FLAG_CURSED);
    outcome.magical = QUERY_FLAG(op, FLAG_IS_MAGICAL);
    outcome.artifact = op->artifact != NULL;
    outcome.value = op->value;
    outcome.weight = op->weight;
    outcome.title = op->title != NULL ? add_refcount(op->title) : NULL;

    object_destroy(creator);
    return outcome;
}

static void outcome_free(outcome_t *outcome) {
    if (outcome->title != NULL) {
        free_string_shared(outcome->title);
    }
}

START_TEST(test_magic_chance_never_changes_loot) {
    static const char *const values[] = {
        "0",
        "1",
        "3",
        "25",
        "100",
        "1000",
        "-1",
        "2147483647",
        "2147483648",
        "-99999999999999999999",
        "99999999999999999999",
    };
    static const char *const keywords[] = {"treasure", "treasureone"};
    static const int difficulties[] = {1, 50, 201};
    const char *keyword = keywords[_i];

    treasure_list_t *plain = load_entry(keyword, "test_magic_plain", "arrow", "magic 4");
    for (size_t i = 0; i < arraysize(values); i++) {
        char name[MAX_BUF], attributes[MAX_BUF];
        snprintf((name), sizeof((name)), "test_magic_chance_%" PRIu64, (uint64_t)i);
        snprintf((attributes), sizeof((attributes)), "magic_chance %s\nmagic 4", values[i]);
        treasure_list_t *list = load_entry(keyword, name, "arrow", attributes);

        for (size_t j = 0; j < arraysize(difficulties); j++) {
            bool any_magic = false;
            for (uint64_t seed = 0; seed < NUM_SEEDS; seed++) {
                outcome_t expected = generate(plain, seed, TREASURE, difficulties[j], 0);
                outcome_t actual = generate(list, seed, TREASURE, difficulties[j], 0);
                ck_assert_int_eq(actual.magic, expected.magic);
                ck_assert_int_eq(actual.cursed, expected.cursed);
                ck_assert_int_eq(actual.magical, expected.magical);
                ck_assert_int_eq(actual.artifact, expected.artifact);
                ck_assert_int_eq(actual.value, expected.value);
                ck_assert_uint_eq(actual.weight, expected.weight);
                ck_assert_ptr_eq(actual.title, expected.title);
                ck_assert_uint_eq(actual.next_random, expected.next_random);
                any_magic = any_magic || expected.magic != 0;
                outcome_free(&expected);
                outcome_free(&actual);
            }
            ck_assert(any_magic);
        }
    }
}
END_TEST

START_TEST(test_magic_chance_without_magic_gives_no_bonus) {
    treasure_list_t *list =
        load_entry("treasureone", "test_no_magic", "arrow", "magic_chance 100\nartifact_chance 0");
    for (uint64_t seed = 0; seed < NUM_SEEDS; seed++) {
        outcome_t outcome = generate(list, seed, TREASURE, 201, 0);
        ck_assert_int_eq(outcome.magic, 0);
        ck_assert(!outcome.magical);
        outcome_free(&outcome);
    }
}
END_TEST

START_TEST(test_malformed_magic_chance_is_fatal) {
    static const char *const attributes[] = {
        "magic_chance many",
        "magic_chance 25%",
        "magic_chance 2.5",
        "magic_chance",
    };
    load_entry("treasureone", "test_malformed", "arrow", attributes[_i]);
}
END_TEST

START_TEST(test_roll_magic_uses_difficulty_table_and_cap) {
    /* Cumulative chances of +0 to +3 from the first, eleventh and last rows of
     * the difficulty table; difficulties above the table use the last row. */
    static const struct {
        int difficulty;
        int limits[MAXMAGIC];
    } rows[] = {
        {1, {94, 97, 99, 100}},
        {11, {85, 91, 95, 98}},
        {201, {70, 72, 75, 81}},
        {999, {70, 72, 75, 81}},
    };

    for (size_t i = 0; i < arraysize(rows); i++) {
        for (int max_magic = -2; max_magic <= MAXMAGIC; max_magic++) {
            for (uint64_t seed = 0; seed < NUM_SEEDS; seed++) {
                rng_state_t rng;
                rng_seed(&rng, seed);
                int roll = rng_range(&rng, 0, 99);
                int expected = 0;
                while (expected < MAXMAGIC && roll >= rows[i].limits[expected]) {
                    expected++;
                }
                if (rng_chance(&rng, 20)) {
                    expected = -expected;
                }
                expected = MIN(expected, max_magic);

                rndm_seed(seed);
                ck_assert_int_eq(treasure_roll_magic(rows[i].difficulty, max_magic, 0, 0),
                                 expected);
                /* Exactly the two rolls above were consumed. */
                ck_assert_uint_eq(rndm_u64(), rng_u64(&rng));

                rndm_seed(seed);
                ck_assert_int_eq(
                    treasure_roll_magic(rows[i].difficulty, max_magic, 0, GT_ONLY_GOOD),
                    MAX(expected, 0));
            }
        }
    }
}
END_TEST

START_TEST(test_roll_magic_fixed_bonus_consumes_no_randomness) {
    rng_state_t rng;
    rng_seed(&rng, 353);
    rndm_seed(353);

    /* Neither the cap, the difficulty nor MAXMAGIC limits a fixed bonus. */
    ck_assert_int_eq(treasure_roll_magic(1, 0, 3, 0), 3);
    ck_assert_int_eq(treasure_roll_magic(1, 1, MAXMAGIC + 5, 0), MAXMAGIC + 5);
    ck_assert_int_eq(treasure_roll_magic(201, 4, -2, 0), -2);
    ck_assert_int_eq(treasure_roll_magic(201, 4, 2, GT_ONLY_GOOD), 2);
    ck_assert_int_eq(treasure_roll_magic(201, 4, -2, GT_ONLY_GOOD), 0);
    ck_assert_uint_eq(rndm_u64(), rng_u64(&rng));
}
END_TEST

START_TEST(test_fixed_bonus_is_applied_to_item) {
    treasure_list_t *good =
        load_entry("treasureone", "test_fix_good", "arrow", "magic_fix 3\nartifact_chance 0");
    treasure_list_t *bad =
        load_entry("treasureone", "test_fix_bad", "arrow", "magic_fix -2\nartifact_chance 0");

    outcome_t outcome = generate(good, 1, TREASURE, 1, 0);
    ck_assert_int_eq(outcome.magic, 3);
    ck_assert(outcome.magical);
    ck_assert(!outcome.cursed);
    outcome_free(&outcome);

    outcome = generate(bad, 1, TREASURE, 1, 0);
    ck_assert_int_eq(outcome.magic, -2);
    ck_assert(outcome.magical);
    ck_assert(outcome.cursed);
    outcome_free(&outcome);

    outcome = generate(bad, 1, TREASURE, 1, GT_ONLY_GOOD);
    ck_assert_int_eq(outcome.magic, 0);
    ck_assert(!outcome.magical);
    ck_assert(!outcome.cursed);
    outcome_free(&outcome);
}
END_TEST

START_TEST(test_archetype_magic_prevents_random_bonus) {
    treasure_list_t *random =
        load_entry("treasureone", "test_own_random", "arrow", "magic 4\nartifact_chance 0");
    treasure_list_t *fixed =
        load_entry("treasureone", "test_own_fixed", "arrow", "magic_fix 3\nartifact_chance 0");
    archetype_t *at = arch_find("arrow");
    ck_assert_ptr_ne(at, NULL);
    int8_t original_magic = at->clone.magic;
    at->clone.magic = 1;

    for (uint64_t seed = 0; seed < NUM_SEEDS; seed++) {
        outcome_t outcome = generate(random, seed, TREASURE, 201, 0);
        ck_assert_int_eq(outcome.magic, 1);
        outcome_free(&outcome);
    }

    outcome_t outcome = generate(fixed, 1, TREASURE, 201, 0);
    ck_assert_int_eq(outcome.magic, 3);
    outcome_free(&outcome);

    at->clone.magic = original_magic;
}
END_TEST

START_TEST(test_untyped_creator_halves_cap) {
    treasure_list_t *one =
        load_entry("treasureone", "test_cap_one", "arrow", "magic 1\nartifact_chance 0");
    treasure_list_t *four =
        load_entry("treasureone", "test_cap_four", "arrow", "magic 4\nartifact_chance 0");
    int best_typed = 0, best_untyped = 0;

    for (uint64_t seed = 0; seed < NUM_SEEDS; seed++) {
        /* 1 / 2 rounds to 0, which disables the random bonus altogether. */
        outcome_t outcome = generate(one, seed, 0, 201, 0);
        ck_assert_int_eq(outcome.magic, 0);
        outcome_free(&outcome);

        outcome = generate(four, seed, 0, 201, 0);
        best_untyped = MAX(best_untyped, outcome.magic);
        outcome_free(&outcome);

        outcome = generate(four, seed, TREASURE, 201, 0);
        best_typed = MAX(best_typed, outcome.magic);
        outcome_free(&outcome);
    }

    ck_assert_int_eq(best_untyped, 2);
    ck_assert_int_eq(best_typed, 4);
}
END_TEST

START_TEST(test_magic_is_rolled_before_artifact) {
    treasure_list_t *plain =
        load_entry("treasureone", "test_order_plain", "arrow", "magic 4\nartifact_chance 0");
    treasure_list_t *artifact =
        load_entry("treasureone", "test_order_artifact", "arrow", "magic 4\nartifact_chance 100");
    bool any_magic = false;

    for (uint64_t seed = 0; seed < NUM_SEEDS; seed++) {
        outcome_t expected = generate(plain, seed, TREASURE, 50, 0);
        outcome_t actual = generate(artifact, seed, TREASURE, 50, 0);
        ck_assert(!expected.artifact);
        ck_assert(actual.artifact);
        /* Artifact rolls come later in the stream, so they can't affect the
         * bonus. */
        ck_assert_int_eq(actual.magic, expected.magic);
        any_magic = any_magic || expected.magic != 0;
        outcome_free(&expected);
        outcome_free(&actual);
    }

    ck_assert(any_magic);
}
END_TEST

START_TEST(test_type_override_skips_ordinary_magic) {
    ck_assert(OBJECT_METHODS(FOOD)->override_treasure_processing);
    treasure_list_t *plain = load_entry("treasureone", "test_food_plain", "bread", "nrof 1");
    treasure_list_t *magic =
        load_entry("treasureone", "test_food_magic", "bread", "nrof 1\nmagic 4\nmagic_fix 3");

    for (uint64_t seed = 0; seed < NUM_SEEDS; seed++) {
        outcome_t expected = generate(plain, seed, TREASURE, 201, 0);
        outcome_t actual = generate(magic, seed, TREASURE, 201, 0);
        ck_assert_int_eq(actual.magic, expected.magic);
        ck_assert_uint_eq(actual.next_random, expected.next_random);
        outcome_free(&expected);
        outcome_free(&actual);
    }
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("treasure");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    /* Leave room for sanitizer and coverage builds. */
    tcase_set_timeout(tc_core, 60);

    suite_add_tcase(s, tc_core);
    tcase_add_loop_test(tc_core, test_magic_chance_never_changes_loot, 0, 2);
    tcase_add_test(tc_core, test_magic_chance_without_magic_gives_no_bonus);
    tcase_add_loop_exit_test(tc_core, test_malformed_magic_chance_is_fatal, EXIT_FAILURE, 0, 4);
    tcase_add_test(tc_core, test_roll_magic_uses_difficulty_table_and_cap);
    tcase_add_test(tc_core, test_roll_magic_fixed_bonus_consumes_no_randomness);
    tcase_add_test(tc_core, test_fixed_bonus_is_applied_to_item);
    tcase_add_test(tc_core, test_archetype_magic_prevents_random_bonus);
    tcase_add_test(tc_core, test_untyped_creator_halves_cap);
    tcase_add_test(tc_core, test_magic_is_rolled_before_artifact);
    tcase_add_test(tc_core, test_type_override_skips_ordinary_magic);

    return s;
}

void check_server_treasure(void) {
    check_run_suite(suite(), __FILE__);
}
