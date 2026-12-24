// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <wlr/util/log.h>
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
		if (wl_resource_get_version(resource) >= 3) {
			struct wlr_output_mode *mode;
			uint32_t id = 0;
			wl_list_for_each(mode, &o->modes, link) {
				holonight_output_layout_v1_send_mode(resource, ++id,
					mode->width, mode->height, mode->refresh, mode->preferred);
			}
			g_autofree char *key = arrangement_identity(&current, o);
			char scale[G_ASCII_DTOSTR_BUF_SIZE];
			const struct display_state *s = &m->state;
			holonight_output_layout_v1_send_configuration(resource, key, s->mode,
				s->width, s->height, s->refresh,
				g_ascii_dtostr(scale, sizeof(scale), s->scale), s->transform);
		}
	}
	if (wl_resource_get_version(resource) >= 3) {
		holonight_output_layout_v1_send_ownership(resource, owner == resource);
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

static bool
commit(const struct layout *layout)
{
	server.pending_output_layout_change++;
	bool ok = arrangement_commit(server.backend, layout);
	server.pending_output_layout_change--;
	return ok;
}

static void
connect_outputs(struct layout *layout)
{
	if (arrangement_valid(layout)) {
		return;
	}
	int x = 0;
	for (int i = 0; i < layout->count; i++) {
		struct wlr_box *box = &layout->monitors[i].box;
		box->x = x;
		box->y = 0;
		x += box->width;
	}
}

static bool
recover(struct layout *layout)
{
	if (commit(layout)) {
		return true;
	}
	/* A partial backend commit may leave some displays at their new
	 * modes. Keep working timings and retry failed heads individually. */
	wlr_log(WLR_ERROR, "Output rollback failed, recovering active outputs");
	for (int i = 0; i < layout->count; i++) {
		struct monitor *m = &layout->monitors[i];
		if (!monitor_matches(m)) {
			struct layout single = {1, {*m}};
			if (!commit(&single)) {
				/* Prefer a known supported timing if the captured mode
				 * disappeared or cannot be set on its own. */
				struct monitor *candidate = &single.monitors[0];
				monitor_read(candidate);
				struct wlr_output_mode *mode;
				int index = 0;
				wl_list_for_each(mode, &m->output->modes, link) {
					index++;
					if (mode->preferred && monitor_configure(candidate, index, 120)
							&& commit(&single)) {
						break;
					}
				}
			}
			monitor_read(m);
		}
	}
	connect_outputs(layout);
	return false;
}

static void
send_result(struct wl_resource *r, uint32_t status)
{
	if (wl_resource_get_version(r) < 3 && status > HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_SAVE_FAILED) {
		status = HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CANCELLED;
	}
	holonight_output_layout_v1_send_result(r, status);
}

static void
finish(uint32_t status)
{
	if (status) {
		send_result(owner, status);
	}
	wl_event_source_remove(timer);
	timer = NULL;
	owner = NULL;
}

static void
rollback(uint32_t status)
{
	if (!recover(&previous) && status) {
		status = HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_DEGRADED;
	}
	finish(status);
	apply(previous);
	do_output_layout_change();
}

bool
output_layout_busy(void)
{
	return owner != NULL;
}

void
output_layout_cancel(void)
{
	if (owner) {
		rollback(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CANCELLED);
	}
}

static int
timeout(void *data)
{
	rollback(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CANCELLED);
	return 0;
}

static struct wl_event_source *discovery;

static void
restore_profile(void *data)
{
	discovery = NULL;
	struct layout saved = current;
	if (!owner && saved.count && arrangement_file(&saved, false)) {
		if (!commit(&saved)) {
			saved = current;
			recover(&saved);
		}
		apply(saved);
		do_output_layout_change();
	}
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
		monitor_read(m);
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
		resized |= a.output != b.output || !monitor_matches(&a)
			|| a.box.width != b.box.width
			|| a.box.height != b.box.height;
		moved |= a.box.x != b.box.x || a.box.y != b.box.y;
	}
	if (!topology && !resized && !moved) {
		return;
	}
	bool interrupted = owner != NULL;
	if (owner) {
		for (int i = 0; i < next.count; i++) {
			for (int j = 0; j < previous.count; j++) {
				if (next.monitors[i].output == previous.monitors[j].output) {
					next.monitors[i] = previous.monitors[j];
				}
			}
		}
		finish(recover(&next) ? HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CANCELLED
			: HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_DEGRADED);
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
	if (topology || interrupted || (resized && !moved)) {
		connect_outputs(&next);
	}
	/* Coalesce initial backend discovery before resolving a monitor set. */
	if (topology && !discovery) {
		discovery = wl_event_loop_add_idle(server.wl_event_loop, restore_profile, NULL);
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
start_preview(struct wl_client *client, struct wl_resource *r, uint32_t serial,
		struct wl_array *data, bool combined)
{
	struct layout draft = current;
	size_t stride = combined ? 4 : 2;
	if (owner || discovery || !allowed(client, serial)
			|| data->size != draft.count * stride * sizeof(int32_t)) {
		goto rejected;
	}
	const int32_t *tuple = data->data;
	for (int i = 0; i < draft.count; i++, tuple += stride) {
		struct monitor *m = &draft.monitors[i];
		m->box.x = tuple[0];
		m->box.y = tuple[1];
		if (!monitor_matches(m)) {
			output_layout_sync();
			goto rejected;
		}
		if (combined && !monitor_configure(m, tuple[2], tuple[3])) {
			goto rejected;
		}
	}
	if (!arrangement_valid(&draft)) {
		goto rejected;
	}
	timer = wl_event_loop_add_timer(server.wl_event_loop, timeout, NULL);
	if (!timer) {
		goto rejected;
	}
	previous = current;
	owner = r;
	if (!commit(&draft) || wl_event_source_timer_update(timer, 15000)) {
		rollback(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_HARDWARE_FAILED);
		return;
	}
	send_result(r, HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_PREVIEWING);
	apply(draft);
	do_output_layout_change();
	return;

rejected:
	send_result(r, HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_REJECTED);
}

static void
preview(struct wl_client *client, struct wl_resource *r, uint32_t serial,
		struct wl_array *positions)
{
	start_preview(client, r, serial, positions, false);
}

static void
configure(struct wl_client *client, struct wl_resource *r, uint32_t serial,
		struct wl_array *configuration)
{
	start_preview(client, r, serial, configuration, true);
}

static void
confirm(struct wl_client *client, struct wl_resource *r, uint32_t serial)
{
	output_layout_sync();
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
	.configure = configure,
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
	output_layout_sync();
	wl_list_insert(&resources, wl_resource_get_link(r));
	send_snapshot(r);
}

void
output_layout_init(void)
{
	wl_list_init(&resources);
	global = wl_global_create(server.wl_display,
		&holonight_output_layout_v1_interface, 3, NULL, bind_layout);
}
