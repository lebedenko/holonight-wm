/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_MEMBERSHIP_H
#define LABWC_MEMBERSHIP_H

#include <stdbool.h>
struct view;
struct wl_client;
bool membership_can_list(struct wl_client *client);
void membership_init(void);
void membership_update(struct view *view);

#endif
