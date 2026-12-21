/*
 * Atrinik server magical food policy.
 *
 * Copyright 2026 The Atrinik Project
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 */

#ifndef FOOD_H
#define FOOD_H

/** Name of the force that holds a magical food effect. */
#define FOOD_EFFECT_NAME "food effect"

/** Largest enchantment (positive or negative) generated food can roll. */
#define FOOD_MAGIC_MAX 3

/** Treasure difficulty needed for each enchantment step past the first. */
#define FOOD_MAGIC_DIFFICULTY_STEP 25

/** Lowest treasure difficulty at which cursed food can be damned instead. */
#define FOOD_DAMNED_MIN_DIFFICULTY 30

/** Seconds a level 0, unenchanted food effect lasts. */
#define FOOD_EFFECT_BASE_SECONDS 60

/** Extra seconds a food effect lasts per item level. */
#define FOOD_EFFECT_SECONDS_PER_LEVEL 2

/** Longest any food effect lasts, in seconds. */
#define FOOD_EFFECT_MAX_SECONDS 600

/** Protection and attack points added per point of enchantment. */
#define FOOD_MAGIC_PERCENT_STEP 5

int food_magic_limit(int difficulty);
int food_effect_seconds(const object *food);

#endif
