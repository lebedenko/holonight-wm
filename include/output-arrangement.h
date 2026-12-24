/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <wlr/types/wlr_output.h>
#include <wlr/util/box.h>

struct display_state {
	int width, height, refresh;
	int mode; /* 1-based list index, zero for custom */
	float scale;
	enum wl_output_transform transform;
	uint64_t modes_hash;
};

struct monitor {
	struct wlr_output *output;
	struct wlr_box box;
	struct display_state state;
	bool disabled;
};

struct layout {
	int count;
	struct monitor monitors[64]; /* same limit as scene outputs */
};

bool arrangement_valid(const struct layout *layout);
bool arrangement_file(struct layout *layout, bool save);
void arrangement_append(struct layout *layout, int index);

char *arrangement_identity(const struct layout *layout, struct wlr_output *output);
void monitor_read(struct monitor *monitor);
bool monitor_configure(struct monitor *monitor, int mode, int scale120);
bool monitor_matches(const struct monitor *monitor);
struct wlr_backend;
bool arrangement_commit(struct wlr_backend *backend, const struct layout *layout);
void arrangement_connect(struct layout *layout);
void arrangement_ensure_active(struct wlr_backend *backend, struct layout *layout);
bool arrangement_recover(struct wlr_backend *backend, struct layout *layout);
