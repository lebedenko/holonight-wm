/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdbool.h>
#include <xkbcommon/xkbcommon.h>
#include "config/types.h"

#define KB_MAX 4
struct keyboard_config {
	char layouts[KB_MAX][64], variants[KB_MAX][64];
	unsigned count, initial;
	enum keyboard_scope scope;
	const char *shortcut;
};

extern const char *const keyboard_scopes[];
bool keyboard_parse(struct keyboard_config *c, const char *layouts,
	const char *variants, unsigned initial, const char *shortcut, const char *scope);
void keyboard_environment(struct keyboard_config *c, unsigned count, enum keyboard_scope scope);
char *keyboard_names(const struct keyboard_config *c, bool variants);
struct xkb_keymap *keyboard_compile(const struct keyboard_config *c);
unsigned keyboard_remap(const struct keyboard_config *before,
	const struct keyboard_config *after, unsigned index);
bool keyboard_load(struct keyboard_config *c);
bool keyboard_save(const struct keyboard_config *c);
