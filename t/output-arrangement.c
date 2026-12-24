// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <glib/gstdio.h>
#include <wlr/backend.h>
#include "output-arrangement.h"

/* Inject non-atomic backend behavior without a DRM device. */
static bool test_ok, partial;
static int commits;

bool
wlr_backend_test(struct wlr_backend *backend,
		const struct wlr_backend_output_state *states, size_t count)
{
	return test_ok;
}

bool
wlr_backend_commit(struct wlr_backend *backend,
		const struct wlr_backend_output_state *states, size_t count)
{
	commits++;
	for (size_t i = 0; i < count; i++) {
		if (states[i].base.committed & WLR_OUTPUT_STATE_SCALE) {
			states[i].output->scale = states[i].base.scale;
		}
		if (partial) {
			return false;
		}
	}
	return true;
}

int
main(void)
{
	g_autofree char *dir = g_dir_make_tmp("layout-test-XXXXXX", NULL);
	g_assert_nonnull(dir);
	g_setenv("XDG_STATE_HOME", dir, TRUE);
	struct wlr_output a = {.name = "DP-1", .make = "A", .model = "Panel", .serial = "1"};
	struct wlr_output b = {.name = "DP-2", .make = "A", .model = "Panel", .serial = "2"};
	a.width = 800;
	a.height = 1200;
	b.width = 1600;
	b.height = 900;
	a.scale = b.scale = 1;
	wl_list_init(&a.modes);
	wl_list_init(&b.modes);
	struct layout layout = {2, {{.output = &a, .box = {-800, -50}}, {.output = &b}}};
	monitor_read(&layout.monitors[0]);
	monitor_read(&layout.monitors[1]);
	struct layout draft = layout;
	g_assert_false(monitor_configure(&draft.monitors[0], 1, 0));
	g_assert_false(monitor_configure(&draft.monitors[0], 0, 119));
	g_assert_true(monitor_configure(&draft.monitors[0], 0, 150));
	g_assert_true(monitor_configure(&draft.monitors[1], 0, 180));
	g_assert_false(arrangement_commit(NULL, &draft));
	g_assert_cmpint(commits, ==, 0);
	test_ok = partial = true;
	g_assert_false(arrangement_commit(NULL, &draft));
	g_assert_cmpfloat(a.scale, ==, 1.25);
	g_assert_cmpfloat(b.scale, ==, 1);
	g_assert_false(arrangement_commit(NULL, &layout));
	partial = false;
	g_assert_true(arrangement_commit(NULL, &layout));
	struct wlr_output_mode mode = {.width = 2560, .height = 1600, .refresh = 59940};
	wl_list_insert(&a.modes, &mode.link);
	draft.monitors[0].state.transform = WL_OUTPUT_TRANSFORM_90;
	g_assert_true(monitor_configure(&draft.monitors[0], 1, 150));
	g_assert_cmpint(draft.monitors[0].box.width, ==, 1280);
	g_assert_cmpint(draft.monitors[0].box.height, ==, 2048);
	g_assert_cmpint(draft.monitors[0].state.refresh, ==, 59940);
	draft.count = 1;
	g_assert_true(arrangement_file(&draft, true));
	mode.refresh = 60000;
	g_assert_false(arrangement_file(&draft, false));
	wl_list_remove(&mode.link);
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
	layout.monitors[1].state.width++;
	g_assert_false(arrangement_file(&layout, false));
	layout.monitors[1].state.width--;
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
	g_autofree char *path = g_build_filename(root, "outputs-v2", NULL);
	g_autoptr(GDir) files = g_dir_open(path, 0, NULL);
	const char *name;
	while ((name = g_dir_read_name(files))) {
		g_autofree char *file = g_build_filename(path, name, NULL);
		g_assert_true(g_file_set_contents(file, "corrupt", -1, NULL));
	}
	g_assert_false(arrangement_file(&layout, false));
	g_dir_rewind(files);
	g_autofree char *legacy = g_build_filename(root, "outputs-v1", NULL);
	g_mkdir(legacy, 0700);
	g_autofree char *ida = arrangement_identity(&layout, &a);
	g_autofree char *idb = arrangement_identity(&layout, &b);
	g_autofree char *contents = g_strdup_printf("[v1]\n%s=-800;0;800;1200;\n%s=0;0;1600;900;\n", ida, idb);
	while ((name = g_dir_read_name(files))) {
		g_autofree char *file = g_build_filename(path, name, NULL);
		g_autofree char *old = g_build_filename(legacy, name, NULL);
		g_assert_true(g_file_set_contents(old, contents, -1, NULL));
		g_assert_cmpint(g_remove(file), ==, 0);
	}
	g_assert_true(arrangement_file(&layout, false));
	g_dir_rewind(files);
	g_autoptr(GDir) old_files = g_dir_open(legacy, 0, NULL);
	while ((name = g_dir_read_name(old_files))) {
		g_autofree char *file = g_build_filename(legacy, name, NULL);
		g_remove(file);
	}
	g_rmdir(legacy);
	g_rmdir(path);
	g_rmdir(root);
	g_rmdir(dir);
	return 0;
}
