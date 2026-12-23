/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_MEMBERSHIP_H
#define LABWC_MEMBERSHIP_H

#include <stdbool.h>
struct view;
struct wl_client;
struct wl_global;
bool membership_allowed(struct wl_client *client, struct wl_global *global);
bool membership_can_list(struct wl_client *client);
void membership_topology_changed(void);
void membership_layout_changed(void);
void membership_init(void);
void membership_update(struct view *view);

#endif
