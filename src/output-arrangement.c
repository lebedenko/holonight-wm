// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <stdlib.h>
#include <string.h>
#include "output-arrangement.h"

void
arrangement_append(struct layout *layout, int index)
{
	int right = G_MININT, top = G_MAXINT, edge_top = G_MAXINT;
	for (int i = 0; i < layout->count; i++) {
		if (i == index) {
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
	box->x = layout->count == 1 ? 0 : right;
	box->y = layout->count == 1 ? 0 : top;
	/* Prefer the desktop top unless that would leave an unreachable island. */
	if (layout->count > 1 && top + box->height <= edge_top) {
		box->y = edge_top;
	}
}

bool
arrangement_valid(const struct layout *layout)
{
	/* Bound coordinate arithmetic, including wlroots' combined extents. */
	uint64_t adjacent[64] = {0};
	for (int i = 0; i < layout->count; i++) {
		struct wlr_box a = layout->monitors[i].box;
		if (a.x < -1000000 || a.x > 1000000 || a.y < -1000000
				|| a.y > 1000000 || a.width <= 0 || a.height <= 0) {
			return false;
		}
		for (int j = 0; j < i; j++) {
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
	uint64_t reached = 1, last;
	do {
		last = reached;
		for (int i = 0; i < layout->count; i++) {
			if (reached & (UINT64_C(1) << i)) {
				reached |= adjacent[i];
			}
		}
	} while (last != reached);
	return layout->count && reached == (UINT64_MAX >> (64 - layout->count));
}

static bool
same_identity(struct wlr_output *a, struct wlr_output *b)
{
	return !g_strcmp0(a->make, b->make) && !g_strcmp0(a->model, b->model)
		&& !g_strcmp0(a->serial, b->serial);
}

static char *
identity(const struct layout *layout, struct wlr_output *o)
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

/* One atomic file per combination, independent of discovery order. */
bool
arrangement_file(struct layout *layout, bool save)
{
	g_auto(GStrv) keys = g_new0(char *, layout->count + 1);
	for (int i = 0; i < layout->count; i++) {
		keys[i] = identity(layout, layout->monitors[i].output);
	}
	qsort(keys, layout->count, sizeof(*keys), compare_keys);
	for (int i = 1; i < layout->count; i++) {
		if (!strcmp(keys[i - 1], keys[i])) {
			return false;
		}
	}
	g_autofree char *joined = g_strjoinv("", keys);
	g_autofree char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA256, joined, -1);
	g_autofree char *dir = g_build_filename(g_get_user_state_dir(), "holonight", "outputs-v1", NULL);
	g_autofree char *path = g_build_filename(dir, key, NULL);
	g_autoptr(GKeyFile) file = g_key_file_new();
	if (!save && !g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL)) {
		return false;
	}
	for (int i = 0; i < layout->count; i++) {
		struct monitor *m = &layout->monitors[i];
		g_autofree char *id = identity(layout, m->output);
		if (save) {
			int values[] = {m->box.x, m->box.y, m->box.width, m->box.height};
			g_key_file_set_integer_list(file, "v1", id, values, 4);
		} else {
			gsize n = 0;
			g_autofree int *v = g_key_file_get_integer_list(file, "v1", id, &n, NULL);
			if (!v || n != 4 || v[2] != m->box.width || v[3] != m->box.height) {
				return false;
			}
			m->box.x = v[0];
			m->box.y = v[1];
		}
	}
	if (!save) {
		return arrangement_valid(layout);
	}
	g_autofree char *data = g_key_file_to_data(file, NULL, NULL);
	return !g_mkdir_with_parents(dir, 0700)
		&& g_file_set_contents_full(path, data, -1, G_FILE_SET_CONTENTS_CONSISTENT,
			0600, NULL);
}
