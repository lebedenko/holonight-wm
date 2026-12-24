// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include "keyboard-config.h"

const char *const keyboard_scopes[] = { "global", "application", "window", NULL };
static const char *const shortcuts[] = {
	"grp:win_space_toggle", "grp:alt_shift_toggle",
	"grp:ctrl_shift_toggle", "grp:shifts_toggle", NULL
};

static bool
valid_name(const char *name)
{
	for (; *name; ++name) {
		if (!g_ascii_isalnum(*name) && *name != '-' && *name != '_') {
			return false;
		}
	}
	return true;
}

static int
find_pair(const struct keyboard_config *c, const char *layout, const char *variant)
{
	for (unsigned i = 0; i < c->count; ++i) {
		if (!strcmp(layout, c->layouts[i]) && !strcmp(variant, c->variants[i])) {
			return i;
		}
	}
	return -1;
}

unsigned
keyboard_remap(const struct keyboard_config *before,
	const struct keyboard_config *after, unsigned index)
{
	if (index < before->count) {
		int i = find_pair(after, before->layouts[index], before->variants[index]);
		if (i >= 0) {
			return i;
		}
	}
	return after->initial;
}

bool
keyboard_parse(struct keyboard_config *c, const char *layouts,
	const char *variants, unsigned initial, const char *shortcut, const char *scope)
{
	*c = (struct keyboard_config){ .initial = initial };
	unsigned s = 0;
	while (keyboard_scopes[s] && strcmp(keyboard_scopes[s], scope)) {
		++s;
	}
	if (!keyboard_scopes[s]) {
		return false;
	}
	c->scope = s;
	for (int i = 0; shortcuts[i]; ++i) {
		if (!strcmp(shortcuts[i], shortcut)) {
			c->shortcut = shortcuts[i];
		}
	}
	g_auto(GStrv) names = g_strsplit(layouts, ",", KB_MAX + 1);
	/* g_strsplit("", ...) returns no elements, but one empty variant is valid. */
	g_auto(GStrv) fields = g_strsplit(variants, ",", KB_MAX + 1);
	char *empty_variant[] = { "", NULL };
	char **vars = *variants ? fields : empty_variant;
	if (!c->shortcut || g_strv_length(names) > KB_MAX
			|| g_strv_length(vars) != g_strv_length(names)) {
		return false;
	}
	for (unsigned i = 0; names[i]; ++i) {
		if (!*names[i] || !valid_name(names[i]) || !valid_name(vars[i])
				|| strlen(names[i]) >= sizeof(c->layouts[i])
				|| strlen(vars[i]) >= sizeof(c->variants[i])
				|| find_pair(c, names[i], vars[i]) >= 0) {
			return false;
		}
		strcpy(c->layouts[i], names[i]);
		strcpy(c->variants[i], vars[i]);
		++c->count;
	}
	return initial < c->count;
}

void
keyboard_environment(struct keyboard_config *c, unsigned count, enum keyboard_scope scope)
{
	const char *layouts = g_getenv("XKB_DEFAULT_LAYOUT");
	const char *variants = g_getenv("XKB_DEFAULT_VARIANT");
	const char *options = g_getenv("XKB_DEFAULT_OPTIONS");
	g_auto(GStrv) names = g_strsplit(layouts && *layouts ? layouts : "us", ",", -1);
	g_auto(GStrv) vars = g_strsplit(variants ? variants : "", ",", -1);
	g_auto(GStrv) opts = g_strsplit(options ? options : "", ",", -1);
	*c = (struct keyboard_config){ .scope = scope, .shortcut = shortcuts[0] };
	for (int i = 0; shortcuts[i]; ++i) {
		if (g_strv_contains((const char *const *)opts, shortcuts[i])) {
			c->shortcut = shortcuts[i];
		}
	}
	for (unsigned i = 0; i < MIN(count, KB_MAX) && names[i]; ++i) {
		g_strlcpy(c->layouts[i], names[i], sizeof(c->layouts[i]));
		if (i < g_strv_length(vars)) {
			g_strlcpy(c->variants[i], vars[i], sizeof(c->variants[i]));
		}
		++c->count;
	}
}

char *
keyboard_names(const struct keyboard_config *c, bool variants)
{
	const char *items[KB_MAX + 1] = { 0 };
	for (unsigned i = 0; i < c->count; ++i) {
		items[i] = variants ? c->variants[i] : c->layouts[i];
	}
	return g_strjoinv(",", (char **)items);
}

struct xkb_keymap *
keyboard_compile(const struct keyboard_config *c)
{
	const char *env = g_getenv("XKB_DEFAULT_OPTIONS");
	g_auto(GStrv) opts = g_strsplit(env ? env : "", ",", -1);
	g_autoptr(GString) options = g_string_new("");
	for (int i = 0; opts[i]; ++i) {
		if (*opts[i] && !g_str_has_prefix(opts[i], "grp:")) {
			if (options->len) {
				g_string_append_c(options, ',');
			}
			g_string_append(options, opts[i]);
		}
	}
	if (c->count > 1) {
		if (options->len) {
			g_string_append_c(options, ',');
		}
		g_string_append(options, c->shortcut);
	}
	g_autofree char *layouts = keyboard_names(c, false);
	g_autofree char *variants = keyboard_names(c, true);
	struct xkb_rule_names rules = {
		.rules = g_getenv("XKB_DEFAULT_RULES"),
		.model = g_getenv("XKB_DEFAULT_MODEL"),
		.layout = layouts, .variant = variants, .options = options->str,
	};
	struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
	if (!ctx) {
		return NULL;
	}
	struct xkb_keymap *map = xkb_keymap_new_from_names(ctx, &rules, 0);
	xkb_context_unref(ctx);
	if (map && xkb_keymap_num_layouts(map) != c->count) {
		xkb_keymap_unref(map);
		return NULL;
	}
	return map;
}

static char *
config_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "holonight", "keyboard.ini", NULL);
}

bool
keyboard_save(const struct keyboard_config *c)
{
	g_autoptr(GKeyFile) file = g_key_file_new();
	const char *names[KB_MAX], *vars[KB_MAX];
	for (unsigned i = 0; i < c->count; ++i) {
		names[i] = c->layouts[i];
		vars[i] = c->variants[i];
	}
	g_key_file_set_string_list(file, "keyboard", "layouts", names, c->count);
	g_key_file_set_string_list(file, "keyboard", "variants", vars, c->count);
	g_key_file_set_string(file, "keyboard", "default_layout", names[c->initial]);
	g_key_file_set_string(file, "keyboard", "default_variant", vars[c->initial]);
	g_key_file_set_string(file, "keyboard", "scope", keyboard_scopes[c->scope]);
	g_key_file_set_string(file, "keyboard", "shortcut", c->shortcut);
	g_autofree char *path = config_path();
	g_autofree char *dir = g_path_get_dirname(path);
	g_autofree char *data = g_key_file_to_data(file, NULL, NULL);
	return !g_mkdir_with_parents(dir, 0700)
		&& g_file_set_contents_full(path, data, -1,
			G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE, 0600, NULL);
}

bool
keyboard_load(struct keyboard_config *c)
{
	g_autoptr(GKeyFile) file = g_key_file_new();
	g_autofree char *path = config_path();
	if (!g_key_file_load_from_file(file, path, 0, NULL)) {
		return false;
	}
	g_auto(GStrv) names = g_key_file_get_string_list(file, "keyboard", "layouts", NULL, NULL);
	g_auto(GStrv) vars = g_key_file_get_string_list(file, "keyboard", "variants", NULL, NULL);
	g_autofree char *layout = g_key_file_get_string(file, "keyboard", "default_layout", NULL);
	g_autofree char *variant = g_key_file_get_string(file, "keyboard", "default_variant", NULL);
	g_autofree char *scope = g_key_file_get_string(file, "keyboard", "scope", NULL);
	g_autofree char *shortcut = g_key_file_get_string(file, "keyboard", "shortcut", NULL);
	if (!names || !vars || !layout || !variant || !scope || !shortcut
			|| g_strv_length(names) != g_strv_length(vars)) {
		return false;
	}
	g_autofree char *layouts = g_strjoinv(",", names);
	g_autofree char *variants = g_strjoinv(",", vars);
	if (!keyboard_parse(c, layouts, variants, 0, shortcut, scope)
			|| c->count != g_strv_length(names)) {
		return false;
	}
	int initial = find_pair(c, layout, variant);
	if (initial < 0) {
		return false;
	}
	c->initial = initial;
	return true;
}
