// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include <wlr/backend.h>
#include <wlr/util/log.h>
#include <string.h>
#include "output-arrangement.h"

void
arrangement_append(struct layout *layout, int index)
{
	int right = G_MININT, top = G_MAXINT, edge_top = G_MAXINT;
	for (int i = 0; i < layout->count; i++) {
		if (i == index || layout->monitors[i].disabled) {
			continue;
		}
		struct wlr_box box = layout->monitors[i].box;
		top = MIN(top, box.y);
		if (box.x + box.width > right) {
			right = box.x + box.width;
			edge_top = box.y;
		} else if (box.x + box.width == right) {
			edge_top = MIN(edge_top, box.y);
		}
	}
	struct wlr_box *box = &layout->monitors[index].box;
	box->x = right == G_MININT ? 0 : right;
	box->y = right == G_MININT ? 0 : top;
	/* Prefer the desktop top unless that would leave an unreachable island. */
	if (right != G_MININT && top + box->height <= edge_top) {
		box->y = edge_top;
	}
}

bool
arrangement_valid(const struct layout *layout)
{
	/* Bound coordinate arithmetic, including wlroots' combined extents. */
	uint64_t active = 0;
	uint64_t adjacent[64] = {0};
	for (int i = 0; i < layout->count; i++) {
		struct wlr_box a = layout->monitors[i].box;
		if (a.x < -1000000 || a.x > 1000000 || a.y < -1000000
				|| a.y > 1000000 || a.width <= 0 || a.height <= 0) {
			return false;
		}
		if (layout->monitors[i].disabled) {
			continue;
		}
		active |= UINT64_C(1) << i;
		for (int j = 0; j < i; j++) {
			if (layout->monitors[j].disabled) {
				continue;
			}
			struct wlr_box b = layout->monitors[j].box;
			int x = MIN(a.x + a.width, b.x + b.width) - MAX(a.x, b.x);
			int y = MIN(a.y + a.height, b.y + b.height) - MAX(a.y, b.y);
			if (x > 0 && y > 0) {
				return false;
			}
			if ((!x && y > 0) || (!y && x > 0)) {
				adjacent[i] |= UINT64_C(1) << j;
				adjacent[j] |= UINT64_C(1) << i;
			}
		}
	}
	uint64_t reached = active & -active, last;
	do {
		last = reached;
		for (int i = 0; i < layout->count; i++) {
			if (reached & (UINT64_C(1) << i)) {
				reached |= adjacent[i];
			}
		}
	} while (last != reached);
	return active && reached == active;
}

static bool
same_identity(struct wlr_output *a, struct wlr_output *b)
{
	return !g_strcmp0(a->make, b->make) && !g_strcmp0(a->model, b->model)
		&& !g_strcmp0(a->serial, b->serial);
}

char *
arrangement_identity(const struct layout *layout, struct wlr_output *o)
{
	bool connector = !o->serial || !*o->serial;
	for (int i = 0; i < layout->count; i++) {
		struct wlr_output *other = layout->monitors[i].output;
		if (o != other && same_identity(o, other)) {
			connector = true;
		}
	}
	g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
	const char *parts[] = { o->make, o->model, o->serial, connector ? o->name : NULL };
	for (size_t i = 0; i < G_N_ELEMENTS(parts); i++) {
		const char *part = parts[i] ? parts[i] : "";
		g_checksum_update(sum, (const guchar *)part, strlen(part) + 1);
	}
	return g_strdup(g_checksum_get_string(sum));
}

static int
compare_keys(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static bool restore_mode(struct monitor *m, int w, int h, int refresh, int fixed, float scale);

/* One atomic file per combination, independent of discovery order. */
bool
arrangement_file(struct layout *destination, bool save)
{
	struct layout candidate = *destination;
	struct layout *layout = &candidate;
	if (save && !arrangement_valid(layout)) {
		return false;
	}
	g_auto(GStrv) keys = g_new0(char *, layout->count + 1);
	for (int i = 0; i < layout->count; i++) {
		keys[i] = arrangement_identity(layout, layout->monitors[i].output);
	}
	qsort(keys, layout->count, sizeof(*keys), compare_keys);
	for (int i = 1; i < layout->count; i++) {
		if (!strcmp(keys[i - 1], keys[i])) {
			return false;
		}
	}
	g_autofree char *joined = g_strjoinv("", keys);
	g_autofree char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA256, joined, -1);
	g_autofree char *dir = g_build_filename(g_get_user_state_dir(), "holonight", "outputs-v3", NULL);
	g_autofree char *path = g_build_filename(dir, key, NULL);
	g_autoptr(GKeyFile) file = g_key_file_new();
	int version = 3;
	if (!save) {
		const char *directories[] = {NULL, "outputs-v1", "outputs-v2", "outputs-v3"};
		for (; version; --version) {
			g_autofree char *profile = g_build_filename(g_get_user_state_dir(),
				"holonight", directories[version], key, NULL);
			g_autoptr(GError) error = NULL;
			if (g_key_file_load_from_file(file, profile, G_KEY_FILE_NONE, &error)) {
				break;
			}
			if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
				return false;
			}
		}
		if (!version) {
			return false;
		}
	}
	for (int i = 0; i < layout->count; i++) {
		struct monitor *m = &layout->monitors[i];
		g_autofree char *id = arrangement_identity(layout, m->output);
		struct display_state *state = &m->state;
		if (save) {
			int values[] = {m->box.x, m->box.y, state->width, state->height,
				state->refresh, !!state->mode, !m->disabled};
			g_key_file_set_integer_list(file, "v3", id, values, G_N_ELEMENTS(values));
			g_key_file_set_double(file, "scale", id, state->scale);
		} else {
			gsize n = 0;
			g_autofree int *v = g_key_file_get_integer_list(file,
				version == 1 ? "v1" : version == 2 ? "v2" : "v3", id, &n, NULL);
			if (!v || n != (version == 1 ? 4 : version == 2 ? 6 : 7)
					|| (version == 3 && v[6] != 0 && v[6] != 1)) {
				return false;
			}
			m->disabled = version == 3 && !v[6];
			if (version == 1) {
				if (v[2] != m->box.width || v[3] != m->box.height) {
					return false;
				}
			} else {
				float scale = g_key_file_get_double(file, "scale", id, NULL);
				if (!restore_mode(m, v[2], v[3], v[4], v[5], scale)) {
					return false;
				}
			}
			m->box.x = v[0];
			m->box.y = v[1];
		}
	}
	if (!save) {
		if (!arrangement_valid(layout)) {
			return false;
		}
		*destination = candidate;
		return true;
	}
	g_autofree char *data = g_key_file_to_data(file, NULL, NULL);
	return !g_mkdir_with_parents(dir, 0700)
		&& g_file_set_contents_full(path, data, -1, G_FILE_SET_CONTENTS_CONSISTENT,
			0600, NULL);
}

static struct wlr_output_mode *
mode_at(struct wlr_output *output, int index)
{
	struct wlr_output_mode *mode;
	wl_list_for_each(mode, &output->modes, link) {
		if (!--index) {
			return mode;
		}
	}
	return NULL;
}

void
monitor_read(struct monitor *m)
{
	struct wlr_output *o = m->output;
	struct display_state s = {o->width, o->height, o->refresh, 0,
		o->scale, o->transform, 0};
	struct wlr_output_mode *mode;
	int index = 0;
	wl_list_for_each(mode, &o->modes, link) {
		index++;
		if (o->current_mode == mode) {
			s.mode = index;
		}
		int fields[] = {mode->width, mode->height, mode->refresh, mode->preferred};
		for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
			s.modes_hash = s.modes_hash * 1099511628211ULL + fields[i];
		}
	}
	m->state = s;
	wlr_output_effective_resolution(o, &m->box.width, &m->box.height);
}

bool
monitor_matches(const struct monitor *m)
{
	if (m->disabled) {
		return !m->output->enabled;
	}
	struct monitor actual = {.output = m->output};
	monitor_read(&actual);
	const struct display_state *s = &m->state, *a = &actual.state;
	return s->mode == a->mode && s->width == a->width && s->height == a->height
		&& s->refresh == a->refresh && s->scale == a->scale
		&& s->transform == a->transform && s->modes_hash == a->modes_hash;
}

bool
monitor_configure(struct monitor *m, int mode, int scale120)
{
	struct display_state *s = &m->state;
	if (mode < 0 || (scale120 && (scale120 < 120 || scale120 > 360))) {
		return false;
	}
	if (mode) {
		struct wlr_output_mode *selected = mode_at(m->output, mode);
		if (!selected) {
			return false;
		}
		s->width = selected->width;
		s->height = selected->height;
		s->refresh = selected->refresh;
		s->mode = mode;
	}
	if (scale120) {
		s->scale = scale120 / 120.f;
	}
	struct wlr_output proposed = {.width = s->width, .height = s->height,
		.scale = s->scale, .transform = s->transform};
	wlr_output_effective_resolution(&proposed, &m->box.width, &m->box.height);
	return !wlr_box_empty(&m->box);
}

static bool
restore_mode(struct monitor *m, int w, int h, int refresh, int fixed, float scale)
{
	struct display_state *s = &m->state;
	if (!isfinite(scale) || (scale != s->scale && (scale < 1 || scale > 3))) {
		return false;
	}
	s->scale = scale;
	if (!fixed) {
		/* A custom mode can only be preserved, never created from disk. */
		return !s->mode && s->width == w && s->height == h && s->refresh == refresh
			&& monitor_configure(m, 0, 0);
	}
	int index = 0;
	struct wlr_output_mode *mode;
	wl_list_for_each(mode, &m->output->modes, link) {
		index++;
		if (fixed == 1 && mode->width == w && mode->height == h
				&& mode->refresh == refresh) {
			return monitor_configure(m, index, 0);
		}
	}
	return false;
}

/* Only touch changed fields. In particular a rollback to a custom mode
 * uses the compositor's own captured timings, never client-supplied ones. */
bool
arrangement_commit(struct wlr_backend *backend, const struct layout *layout)
{
	struct wlr_backend_output_state states[64] = {0};
	bool valid = true;
	for (int i = 0; i < layout->count; i++) {
		const struct monitor *m = &layout->monitors[i];
		struct wlr_output *o = states[i].output = m->output;
		struct wlr_output_state *state = &states[i].base;
		const struct display_state *s = &m->state;
		wlr_output_state_init(state);
		if (o->enabled == m->disabled) {
			wlr_output_state_set_enabled(state, !m->disabled);
		}
		if (m->disabled) {
			continue;
		}
		if (o->scale != s->scale) {
			wlr_output_state_set_scale(state, s->scale);
		}
		if (s->mode) {
			struct wlr_output_mode *mode = mode_at(o, s->mode);
			if (!mode || mode->width != s->width || mode->height != s->height
					|| mode->refresh != s->refresh) {
				valid = false;
			} else if (!o->enabled || mode != o->current_mode) {
				wlr_output_state_set_mode(state, mode);
			}
		} else if (!o->enabled || o->current_mode || o->width != s->width
				|| o->height != s->height || o->refresh != s->refresh) {
			wlr_output_state_set_custom_mode(state, s->width, s->height, s->refresh);
		}
	}

	/* A disabled DRM connector may have no scanout buffer. For a lone
	 * enable, use labwc's per-output path so wlroots can prepare the first
	 * frame without submitting unchanged outputs on other GPUs. */
	struct wlr_backend_output_state *single = NULL;
	int changed = 0;
	for (int i = 0; i < layout->count; i++) {
		if (states[i].base.committed) {
			single = &states[i];
			changed++;
		}
	}
	bool ok = valid;
	if (valid && changed == 1 && (single->base.committed & WLR_OUTPUT_STATE_ENABLED)
			&& single->base.enabled) {
		ok = wlr_output_test_state(single->output, &single->base)
			&& wlr_output_commit_state(single->output, &single->base);
		if (!ok) {
			wlr_log(WLR_ERROR, "Failed to enable %s", single->output->name);
		}
	} else if (valid && changed) {
		ok = wlr_backend_test(backend, states, layout->count)
			&& wlr_backend_commit(backend, states, layout->count);
	}
	for (int i = 0; i < layout->count; i++) {
		wlr_output_state_finish(&states[i].base);
		ok &= states[i].output->enabled != layout->monitors[i].disabled
			&& monitor_matches(&layout->monitors[i]);
	}
	return ok;
}

void
arrangement_connect(struct layout *layout)
{
	if (arrangement_valid(layout)) {
		return;
	}
	int x = 0;
	for (int i = 0; i < layout->count; i++) {
		if (layout->monitors[i].disabled) {
			continue;
		}
		struct wlr_box *box = &layout->monitors[i].box;
		box->x = x;
		box->y = 0;
		x += box->width;
	}
}

/* A disconnected display may have been the only enabled head.
 * Never save emergency choices over the confirmed profile. */
void
arrangement_ensure_active(struct wlr_backend *backend, struct layout *layout)
{
	for (int i = 0; i < layout->count; i++) {
		if (!layout->monitors[i].disabled) {
			return;
		}
	}
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < layout->count; i++) {
			struct monitor *m = &layout->monitors[i];
			const char *name = m->output->name;
			bool panel = g_str_has_prefix(name, "eDP-") || g_str_has_prefix(name, "LVDS-")
				|| g_str_has_prefix(name, "DSI-");
			if (panel != (pass == 0)) {
				continue;
			}
			struct layout single = {1, {*m}};
			struct monitor *candidate = &single.monitors[0];
			candidate->disabled = false;
			if (arrangement_commit(backend, &single)) {
				*m = *candidate;
				return;
			}
			struct wlr_output_mode *mode;
			int id = 0;
			wl_list_for_each(mode, &m->output->modes, link) {
				if (monitor_configure(candidate, ++id, 120) && arrangement_commit(backend, &single)) {
					*m = *candidate;
					return;
				}
			}
		}
	}
}

bool
arrangement_recover(struct wlr_backend *backend, struct layout *layout)
{
	arrangement_ensure_active(backend, layout);
	if (arrangement_commit(backend, layout)) {
		return true;
	}
	/* A partial backend commit may leave some displays at their new
	 * modes. Keep working timings and retry failed heads individually. */
	wlr_log(WLR_ERROR, "Output rollback failed, recovering active outputs");
	for (int i = 0; i < layout->count; i++) {
		struct monitor *m = &layout->monitors[i];
		if (!monitor_matches(m) || m->disabled == m->output->enabled) {
			struct layout single = {1, {*m}};
			if (!arrangement_commit(backend, &single) && !m->disabled) {
				/* Prefer a known supported timing if the captured mode
				 * disappeared or cannot be set on its own. */
				struct monitor *candidate = &single.monitors[0];
				struct wlr_output_mode *mode;
				int index = 0;
				wl_list_for_each(mode, &m->output->modes, link) {
					index++;
					if (mode->preferred && monitor_configure(candidate, index, 120)
							&& arrangement_commit(backend, &single)) {
						break;
					}
				}
			}
			m->disabled = !m->output->enabled;
			if (!m->disabled) {
				monitor_read(m);
			}
		}
	}
	arrangement_ensure_active(backend, layout);
	arrangement_connect(layout);
	return false;
}
