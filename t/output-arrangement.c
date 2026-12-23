// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <glib/gstdio.h>
#include "output-arrangement.h"

int
main(void)
{
	g_autofree char *dir = g_dir_make_tmp("layout-test-XXXXXX", NULL);
	g_assert_nonnull(dir);
	g_setenv("XDG_STATE_HOME", dir, TRUE);
	struct wlr_output a = {.name = "DP-1", .make = "A", .model = "Panel", .serial = "1"};
	struct wlr_output b = {.name = "DP-2", .make = "A", .model = "Panel", .serial = "2"};
	struct layout layout = {2, {{&a, {-800, -50, 800, 1200}}, {&b, {0, 0, 1600, 900}}}};
	struct wlr_box *box = &layout.monitors[1].box;
	arrangement_append(&layout, 1);
	g_assert_cmpint(box->x, ==, 0);
	g_assert_cmpint(box->y, ==, -50);
	g_assert_true(arrangement_valid(&layout));
	box->x = -1;
	g_assert_false(arrangement_valid(&layout));
	box->x = 0;
	box->y = 1150;
	g_assert_false(arrangement_valid(&layout));
	box->y = 1149;
	g_assert_true(arrangement_valid(&layout));
	g_assert_true(arrangement_file(&layout, true));
	box->y = 0;
	b.name = "HDMI-A-1";
	g_assert_true(arrangement_file(&layout, false));
	g_assert_cmpint(box->y, ==, 1149);
	box->width++;
	g_assert_false(arrangement_file(&layout, false));
	box->width--;
	b.serial = "1";
	g_assert_false(arrangement_file(&layout, false));
	g_assert_true(arrangement_file(&layout, true));
	b.name = "DP-1";
	g_assert_false(arrangement_file(&layout, false));
	b.name = "DP-2";
	b.serial = NULL;
	g_assert_true(arrangement_file(&layout, true));
	b.name = "DP-3";
	g_assert_false(arrangement_file(&layout, false));
	b.name = "DP-2";
	g_autofree char *root = g_build_filename(dir, "holonight", NULL);
	g_autofree char *path = g_build_filename(root, "outputs-v1", NULL);
	g_autoptr(GDir) files = g_dir_open(path, 0, NULL);
	const char *name;
	while ((name = g_dir_read_name(files))) {
		g_autofree char *file = g_build_filename(path, name, NULL);
		g_assert_true(g_file_set_contents(file, "corrupt", -1, NULL));
	}
	g_assert_false(arrangement_file(&layout, false));
	g_dir_rewind(files);
	while ((name = g_dir_read_name(files))) {
		g_autofree char *file = g_build_filename(path, name, NULL);
		g_assert_cmpint(g_remove(file), ==, 0);
	}
	g_assert_false(arrangement_file(&layout, false));
	g_rmdir(path);
	g_rmdir(root);
	g_rmdir(dir);
	return 0;
}
