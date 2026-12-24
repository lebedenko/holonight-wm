// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <glib/gstdio.h>
#include <wlr/backend.h>
#include "output-arrangement.h"

/* Inject non-atomic backend behavior without a DRM device. */
static bool test_ok, partial;
static int commits;
static int enable_commits;
static struct wlr_output *failed;

/* Model a DRM panel which needs the per-output modeset path to
 * prepare its first frame after losing its scanout buffer. */
bool
wlr_output_test_state(struct wlr_output *output, const struct wlr_output_state *state)
{
	g_assert_false(output->enabled);
	g_assert_true(state->committed & WLR_OUTPUT_STATE_ENABLED);
	g_assert_true(state->enabled);
	g_assert_true(state->committed & WLR_OUTPUT_STATE_MODE);
	return test_ok && output != failed;
}

bool
wlr_output_commit_state(struct wlr_output *output, const struct wlr_output_state *state)
{
	g_assert_true(output != failed);
	enable_commits++;
	output->enabled = state->enabled;
	if (state->mode) {
		output->current_mode = state->mode;
		output->width = state->mode->width;
		output->height = state->mode->height;
		output->refresh = state->mode->refresh;
	}
	if (state->committed & WLR_OUTPUT_STATE_SCALE) {
		output->scale = state->scale;
	}
	return true;
}

bool
wlr_backend_test(struct wlr_backend *backend,
		const struct wlr_backend_output_state *states, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		if (states[i].output == failed || (states[i].base.enabled && states[i].base.mode)) {
			return false;
		}
	}
	return test_ok;
}

bool
wlr_backend_commit(struct wlr_backend *backend,
		const struct wlr_backend_output_state *states, size_t count)
{
	commits++;
	for (size_t i = 0; i < count; i++) {
		if (states[i].base.committed & WLR_OUTPUT_STATE_ENABLED) {
			states[i].output->enabled = states[i].base.enabled;
		}
		if (states[i].base.committed & WLR_OUTPUT_STATE_SCALE) {
			states[i].output->scale = states[i].base.scale;
		}
		if (partial) {
			return false;
		}
	}
	return true;
}

static void
test_panel_resume(void)
{
	struct wlr_output panel = {.name = "eDP-1", .scale = 1};
	struct wlr_output external = {.name = "DP-3", .enabled = true,
		.width = 3840, .height = 2160, .scale = 1.5f};
	struct wlr_output_mode mode = {.width = 2560, .height = 1600, .refresh = 240001};
	wl_list_init(&panel.modes);
	wl_list_insert(&panel.modes, &mode.link);
	wl_list_init(&external.modes);
	struct layout layout = {2, {{.output = &external, .box = {2048, 0}}, {.output = &panel}}};
	monitor_read(&layout.monitors[0]);
	monitor_read(&layout.monitors[1]);
	g_assert_true(monitor_configure(&layout.monitors[1], 1, 150));
	g_assert_true(arrangement_valid(&layout));

	int before = commits, enables_before = enable_commits;
	failed = &panel;
	g_assert_false(arrangement_commit(NULL, &layout));
	g_assert_false(panel.enabled);
	g_assert_true(external.enabled);
	failed = NULL;
	g_assert_true(arrangement_commit(NULL, &layout));
	g_assert_cmpint(commits, ==, before);
	g_assert_cmpint(enable_commits, ==, enables_before + 1);
	g_assert_true(panel.enabled);
	g_assert_true(panel.current_mode == &mode);
	g_assert_cmpfloat(panel.scale, ==, 1.25f);
}

int
main(void)
{
	g_autofree char *dir = g_dir_make_tmp("layout-test-XXXXXX", NULL);
	g_assert_nonnull(dir);
	g_setenv("XDG_STATE_HOME", dir, TRUE);
	struct wlr_output a = {.name = "DP-1", .make = "A", .model = "Panel", .serial = "1"};
	struct wlr_output b = {.name = "DP-2", .make = "A", .model = "Panel", .serial = "2"};
	a.enabled = b.enabled = true;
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
	test_panel_resume();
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
	draft = layout;
	draft.monitors[0].disabled = true;
	draft.monitors[0].box = draft.monitors[1].box;
	g_assert_true(arrangement_valid(&draft));
	g_assert_true(arrangement_commit(NULL, &draft));
	g_assert_false(a.enabled);
	g_assert_true(arrangement_file(&draft, true));
	draft.monitors[1].disabled = true;
	g_assert_false(arrangement_valid(&draft));
	draft = layout;
	g_assert_true(arrangement_file(&draft, false));
	g_assert_true(draft.monitors[0].disabled);
	g_assert_true(arrangement_commit(NULL, &layout));
	g_assert_true(a.enabled);
	/* A partially committed disable and a failed panel rollback must
	 * still leave an accessible desktop on the second connector. */
	draft = layout;
	draft.monitors[1].disabled = true;
	a.name = "eDP-1";
	a.enabled = b.enabled = false;
	failed = &a;
	g_assert_false(arrangement_recover(NULL, &draft));
	g_assert_true(draft.monitors[0].disabled);
	g_assert_true(b.enabled);
	failed = NULL;
	b.enabled = false;
	draft.monitors[1].disabled = true;
	arrangement_ensure_active(NULL, &draft);
	g_assert_true(a.enabled);
	g_assert_false(b.enabled);
	a.name = "DP-1";
	g_assert_true(arrangement_commit(NULL, &layout));
	draft = layout;
	draft.count = 3;
	draft.monitors[2].box = (struct wlr_box){1600, 0, 640, 480};
	draft.monitors[1].disabled = true;
	g_assert_false(arrangement_valid(&draft));
	arrangement_connect(&draft);
	g_assert_true(arrangement_valid(&draft));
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
	g_autofree char *path = g_build_filename(root, "outputs-v3", NULL);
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
	g_autofree char *v2 = g_build_filename(root, "outputs-v2", NULL);
	g_mkdir(v2, 0700);
	g_autofree char *modes = g_strdup_printf(
		"[v2]\n%s=-640;0;800;1200;0;0;\n%s=0;0;1600;900;0;0;\n[scale]\n%s=1.25\n%s=1\n",
		ida, idb, ida, idb);
	g_autoptr(GDir) old_files = g_dir_open(legacy, 0, NULL);
	while ((name = g_dir_read_name(old_files))) {
		g_autofree char *file = g_build_filename(legacy, name, NULL);
		g_autofree char *profile = g_build_filename(v2, name, NULL);
		g_assert_true(g_file_set_contents(profile, modes, -1, NULL));
		g_remove(file);
	}
	layout.monitors[0].disabled = true;
	g_assert_true(arrangement_file(&layout, false));
	g_assert_false(layout.monitors[0].disabled);
	g_assert_cmpfloat(layout.monitors[0].state.scale, ==, 1.25);
	g_assert_null(g_dir_read_name(files));
	g_assert_true(arrangement_file(&layout, true));
	g_autoptr(GDir) profiles = g_dir_open(v2, 0, NULL);
	while ((name = g_dir_read_name(profiles))) {
		g_autofree char *file = g_build_filename(v2, name, NULL);
		g_autofree char *saved = g_build_filename(path, name, NULL);
		g_remove(file);
		if (g_file_test(saved, G_FILE_TEST_EXISTS)) {
			g_remove(saved);
		}
	}
	g_rmdir(v2);
	g_rmdir(legacy);
	g_rmdir(path);
	g_rmdir(root);
	g_rmdir(dir);
	return 0;
}
