// SPDX-License-Identifier: GPL-2.0-only
#include <wlr/types/wlr_output_layout.h>
#include <wlr/util/box.h>
#include "labwc.h"
#include "output-layout.h"
#include "output.h"
#include "session-lock.h"
#include "foreign-toplevel/membership.h"
#include "holonight-output-layout-v1-protocol.h"
#include "output-arrangement.h"

static struct layout current, previous;
static struct wl_resource *owner;
static struct wl_global *global;
static struct wl_list resources;
static struct wl_event_source *timer;
static uint32_t generation = 1;

static void
send_snapshot(struct wl_resource *resource)
{
	for (int i = 0; i < current.count; i++) {
		struct monitor *m = &current.monitors[i];
		struct wlr_output *o = m->output;
		holonight_output_layout_v1_send_output(resource, o->name,
			o->description ? o->description : o->name,
			m->box.x, m->box.y, m->box.width, m->box.height);
	}
	holonight_output_layout_v1_send_done(resource, generation, owner != NULL);
}

static void
publish(void)
{
	if (!++generation) {
		generation = 1;
	}
	struct wl_resource *r;
	wl_resource_for_each(r, &resources) {
		if (membership_allowed(wl_resource_get_client(r), global)) {
			send_snapshot(r);
		}
	}
}

static void
apply(struct layout layout)
{
	server.pending_output_layout_change++;
	for (int i = 0; i < layout.count; i++) {
		struct monitor *m = &layout.monitors[i];
		struct wlr_output_layout_output *pos =
			wlr_output_layout_get(server.output_layout, m->output);
		if (pos->x != m->box.x || pos->y != m->box.y) {
			wlr_output_layout_add(server.output_layout, m->output, m->box.x, m->box.y);
		}
	}
	server.pending_output_layout_change--;
	current = layout;
	publish();
}

static void
finish(uint32_t status)
{
	if (status) {
		holonight_output_layout_v1_send_result(owner, status);
	}
	wl_event_source_remove(timer);
	timer = NULL;
	owner = NULL;
}

static void
rollback(uint32_t status)
{
	finish(status);
	apply(previous);
	do_output_layout_change();
}

static int
timeout(void *data)
{
	rollback(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CANCELLED);
	return 0;
}

void
output_layout_sync(void)
{
	if (!global) {
		return;
	}
	struct layout next = {0};
	struct wlr_output_layout_output *pos;
	wl_list_for_each(pos, &server.output_layout->outputs, link) {
		if (next.count == 64) {
			return;
		}
		struct monitor *m = &next.monitors[next.count++];
		m->output = pos->output;
		wlr_output_layout_get_box(server.output_layout, m->output, &m->box);
		if (wlr_box_empty(&m->box)) {
			return; /* Wait for the initial modeset. */
		}
	}
	bool topology = next.count != current.count;
	bool resized = false, moved = false;
	for (int i = 0; i < next.count; i++) {
		struct monitor a = current.monitors[i], b = next.monitors[i];
		topology |= a.output != b.output;
		resized |= a.box.width != b.box.width
			|| a.box.height != b.box.height;
		moved |= a.box.x != b.box.x || a.box.y != b.box.y;
	}
	if (!topology && !resized && !moved) {
		return;
	}
	bool interrupted = owner != NULL;
	if (owner) {
		finish(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CANCELLED);
		for (int i = 0; i < next.count; i++) {
			for (int j = 0; j < previous.count; j++) {
				if (next.monitors[i].output == previous.monitors[j].output) {
					next.monitors[i].box.x = previous.monitors[j].box.x;
					next.monitors[i].box.y = previous.monitors[j].box.y;
				}
			}
		}
	}
	if (next.count == current.count + 1) {
		for (int i = 0; i < next.count; i++) {
			int j = 0;
			while (j < current.count && current.monitors[j].output != next.monitors[i].output) {
				j++;
			}
			if (j == current.count) {
				arrangement_append(&next, i);
				break;
			}
		}
	}
	struct layout saved = next;
	/* Keep explicit mode/position requests from wlr-output-management
	 * intact when the connected set has not changed. */
	if ((topology || (resized && !moved)) && next.count && arrangement_file(&saved, false)) {
		next = saved;
	} else if ((topology || interrupted || (resized && !moved)) && !arrangement_valid(&next)) {
		/* Resizing or removing a bridge can strand other outputs. */
		int x = 0;
		for (int i = 0; i < next.count; i++) {
			next.monitors[i].box.x = x;
			next.monitors[i].box.y = 0;
			x += next.monitors[i].box.width;
		}
	}
	apply(next);
}

static bool
allowed(struct wl_client *client, uint32_t serial)
{
	return serial == generation && !server.session_lock_manager->locked
		&& membership_allowed(client, global);
}

static void
preview(struct wl_client *client, struct wl_resource *r, uint32_t serial,
		struct wl_array *positions)
{
	struct layout draft = current;
	if (!owner && allowed(client, serial)
			&& positions->size == draft.count * 2 * sizeof(int32_t)) {
		int32_t *xy = positions->data;
		for (int i = 0; i < draft.count; i++) {
			draft.monitors[i].box.x = *xy++;
			draft.monitors[i].box.y = *xy++;
		}
		if (arrangement_valid(&draft)) {
			timer = wl_event_loop_add_timer(server.wl_event_loop, timeout, NULL);
			if (timer && !wl_event_source_timer_update(timer, 15000)) {
				previous = current;
				owner = r;
				holonight_output_layout_v1_send_result(r,
					HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_PREVIEWING);
				apply(draft);
				do_output_layout_change();
				return;
			}
			if (timer) {
				wl_event_source_remove(timer);
				timer = NULL;
			}
		}
	}
	holonight_output_layout_v1_send_result(r, HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_REJECTED);
}

static void
confirm(struct wl_client *client, struct wl_resource *r, uint32_t serial)
{
	if (owner != r || !allowed(client, serial)) {
		holonight_output_layout_v1_send_result(r, HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_REJECTED);
	} else if (arrangement_file(&current, true)) {
		finish(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CONFIRMED);
		publish();
	} else {
		rollback(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_SAVE_FAILED);
	}
}

static void
revert(struct wl_client *client, struct wl_resource *r, uint32_t serial)
{
	if (owner == r && allowed(client, serial)) {
		rollback(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_REVERTED);
	} else {
		holonight_output_layout_v1_send_result(r, HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_REJECTED);
	}
}

static void
get_pointer_output(struct wl_client *client, struct wl_resource *r)
{
	struct output *output = NULL;
	if (!server.session_lock_manager->locked && membership_allowed(client, global)) {
		output = output_nearest_to_cursor();
	}
	holonight_output_layout_v1_send_pointer_output(r,
		output_is_usable(output) ? output->wlr_output->name : "");
}

static void
destroy(struct wl_client *client, struct wl_resource *r)
{
	wl_resource_destroy(r);
}

static void
unbind(struct wl_resource *r)
{
	wl_list_remove(wl_resource_get_link(r));
	if (owner == r) {
		rollback(0);
	}
}

static const struct holonight_output_layout_v1_interface implementation = {
	.get_pointer_output = get_pointer_output,
	.destroy = destroy, .preview = preview, .confirm = confirm, .revert = revert,
};

static void
bind_layout(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(client,
		&holonight_output_layout_v1_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(r, &implementation, NULL, unbind);
	wl_list_insert(&resources, wl_resource_get_link(r));
	send_snapshot(r);
}

void
output_layout_init(void)
{
	wl_list_init(&resources);
	global = wl_global_create(server.wl_display,
		&holonight_output_layout_v1_interface, 2, NULL, bind_layout);
}
