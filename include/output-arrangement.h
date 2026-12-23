/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <wlr/types/wlr_output.h>
#include <wlr/util/box.h>

struct monitor {
	struct wlr_output *output;
	struct wlr_box box;
};

struct layout {
	int count;
	struct monitor monitors[64]; /* same limit as scene outputs */
};

bool arrangement_valid(const struct layout *layout);
bool arrangement_file(struct layout *layout, bool save);
void arrangement_append(struct layout *layout, int index);
