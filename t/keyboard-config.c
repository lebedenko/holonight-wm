// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <glib/gstdio.h>
#include "keyboard-config.h"

static void
press(struct xkb_state *state, const char *key, enum xkb_key_direction direction)
{
	xkb_state_update_key(state, xkb_keymap_key_by_name(xkb_state_get_keymap(state), key), direction);
}

int
main(void)
{
	g_autofree char *dir = g_dir_make_tmp("keyboard-test-XXXXXX", NULL);
	g_assert_nonnull(dir);
	g_setenv("XDG_CONFIG_HOME", dir, true);
	g_setenv("XKB_DEFAULT_OPTIONS", "caps:escape,grp:menu_toggle", true);
	struct keyboard_config c, other;
	const char *options[] = { "grp:win_space_toggle", "grp:alt_shift_toggle",
		"grp:ctrl_shift_toggle", "grp:shifts_toggle" };
	const char *first[] = { "LWIN", "LALT", "LCTL", "LFSH" };
	const char *second[] = { "SPCE", "LFSH", "LFSH", "RTSH" };
	for (int i = 0; i < 4; ++i) {
		g_assert_true(keyboard_parse(&c, "us,ua,us,de", ",,intl,", 2,
			options[i], "application"));
		struct xkb_keymap *map = keyboard_compile(&c);
		g_assert_nonnull(map);
		struct xkb_state *state = xkb_state_new(map);
		g_assert_cmpuint(xkb_state_key_get_one_sym(state,
			xkb_keymap_key_by_name(map, "CAPS")), ==, XKB_KEY_Escape);
		for (int j = 1; j <= 4; ++j) {
			press(state, first[i], XKB_KEY_DOWN);
			press(state, second[i], XKB_KEY_DOWN);
			press(state, second[i], XKB_KEY_UP);
			press(state, first[i], XKB_KEY_UP);
			g_assert_cmpuint(xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_EFFECTIVE), ==, j % 4);
		}
		xkb_state_unref(state);
		xkb_keymap_unref(map);
	}
	g_assert_true(keyboard_save(&c));
	g_assert_true(keyboard_load(&other));
	g_assert_cmpuint(other.initial, ==, 2);
	g_assert_cmpuint(other.scope, ==, KB_APPLICATION);
	g_assert_cmpstr(other.variants[2], ==, "intl");
	g_assert_true(keyboard_parse(&other, "de,us", ",intl", 0, options[0], "window"));
	g_assert_cmpuint(keyboard_remap(&c, &other, 2), ==, 1);
	g_assert_cmpuint(keyboard_remap(&c, &other, 0), ==, 0);
	g_assert_true(keyboard_parse(&c, "us", "", 0, options[1], "global"));
	g_assert_true(keyboard_save(&c));
	g_assert_true(keyboard_load(&other));
	g_assert_cmpuint(other.count, ==, 1);
	g_assert_cmpstr(other.shortcut, ==, options[1]);
	g_assert_cmpstr(other.variants[0], ==, "");
	g_assert_false(keyboard_parse(&c, "us,us", ",", 0, options[0], "global"));
	g_assert_false(keyboard_parse(&c, "us,de,fr,ua,gb", ",,,,", 0, options[0], "global"));
	g_assert_false(keyboard_parse(&c, "us", "", 1, options[0], "global"));
	g_assert_false(keyboard_parse(&c, "us", "", 0, "bad", "global"));
	g_assert_true(keyboard_parse(&c, "us,invalid", ",", 0, options[0], "global"));
	g_assert_null(keyboard_compile(&c));
	g_autofree char *folder = g_build_filename(dir, "holonight", NULL);
	g_autofree char *path = g_build_filename(folder, "keyboard.ini", NULL);
	g_assert_cmpint(g_remove(path), ==, 0);
	g_assert_cmpint(g_rmdir(folder), ==, 0);
	g_assert_cmpint(g_rmdir(dir), ==, 0);
	return 0;
}
