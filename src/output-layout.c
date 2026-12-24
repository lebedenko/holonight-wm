// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <wlr/util/log.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/util/box.h>
#include "labwc.h"
#include "output-layout.h"
#include "output.h"
#include "output-virtual.h"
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

/* A sleeping DisplayPort monitor can briefly drop its connection while
 * waking. Never retain the destroyed wlr_output across the gap. */
static struct {
	char *identity;
	int index;
	struct monitor before, preview;
	struct wl_event_source *timer;
} wake;

static void
send_snapshot(struct wl_resource *resource)
{
	for (int i = 0; i < current.count; i++) {
		struct monitor *m = &current.monitors[i];
		struct wlr_output *o = m->output;
		if (m->disabled && wl_resource_get_version(resource) < 4) {
			continue;
		}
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
			if (wl_resource_get_version(resource) >= 4) {
				holonight_output_layout_v1_send_enablement(resource, !m->disabled);
			}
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
		if (m->disabled) {
			continue;
		}
		output_set_layout_membership(output_from_wlr_output(m->output), true);
		struct wlr_output_layout_output *pos =
			wlr_output_layout_get(server.output_layout, m->output);
		if (pos && (pos->x != m->box.x || pos->y != m->box.y)) {
			wlr_output_layout_add(server.output_layout, m->output, m->box.x, m->box.y);
		}
	}
	/* Attach replacements before evacuating the old desktop. */
	for (int i = 0; i < layout.count; i++) {
		struct monitor *m = &layout.monitors[i];
		if (m->disabled) {
			output_set_layout_membership(output_from_wlr_output(m->output), false);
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

static bool
recover(struct layout *layout)
{
	server.pending_output_layout_change++;
	bool restored = arrangement_recover(server.backend, layout);
	server.pending_output_layout_change--;
	return restored;
}

static void
send_result(struct wl_resource *r, uint32_t status)
{
	if (wl_resource_get_version(r) < 3 && status > HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_SAVE_FAILED) {
		status = HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_CANCELLED;
	}
	holonight_output_layout_v1_send_result(r, status);
}

static struct wl_event_source *discovery;
static void restore_profile(void *data);

static void
finish(uint32_t status)
{
	if (status) {
		send_result(owner, status);
	}
	if (wake.timer) {
		wl_event_source_remove(wake.timer);
		wake.timer = NULL;
		/* Resolve the surviving set if the monitor stayed disconnected. */
		if (!discovery) {
			discovery = wl_event_loop_add_idle(server.wl_event_loop, restore_profile, NULL);
		}
	}
	g_clear_pointer(&wake.identity, g_free);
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

/* Only tolerate loss of the newly enabled monitor. Other outputs must
 * still have their preview geometry, timings and layout membership. */
static bool
handle_wake(struct layout *next)
{
	bool returning = wake.timer != NULL;
	if (next->count != current.count + (returning ? 1 : -1)) {
		return false;
	}
	struct layout baseline = {.count = next->count};
	int added = -1;
	for (int i = 0; i < next->count; i++) {
		struct monitor *m = &next->monitors[i];
		int j = 0;
		while (j < current.count && current.monitors[j].output != m->output) {
			j++;
		}
		if (j == current.count) {
			if (!returning || added >= 0) {
				return false;
			}
			added = i;
			continue;
		}
		struct monitor *old = &current.monitors[j];
		if ((!returning && j == wake.index) || old->disabled != m->disabled
				|| !wlr_box_equal(&old->box, &m->box) || !monitor_matches(old)) {
			return false;
		}
		baseline.monitors[i] = previous.monitors[j];
	}
	if (!returning) {
		if (!arrangement_valid(next) || !arrangement_valid(&baseline)) {
			return false;
		}
		struct wl_event_source *grace = wl_event_loop_add_timer(server.wl_event_loop, timeout, NULL);
		if (!grace || wl_event_source_timer_update(grace, 3000)) {
			if (grace) {
				wl_event_source_remove(grace);
			}
			return false;
		}
		wake.timer = grace;
		wake.preview = current.monitors[wake.index];
		wake.before = previous.monitors[wake.index];
		wake.preview.output = wake.before.output = NULL;
		previous = baseline;
		apply(*next);
		return true;
	}

	if (added < 0) {
		return false;
	}
	struct monitor *m = &next->monitors[added];
	g_autofree char *identity = arrangement_identity(next, m->output);
	if (strcmp(identity, wake.identity) || m->state.transform != wake.preview.state.transform
			|| m->state.modes_hash != wake.preview.state.modes_hash
			|| (!wake.preview.state.mode && (m->state.mode
				|| m->state.width != wake.preview.state.width
				|| m->state.height != wake.preview.state.height
				|| m->state.refresh != wake.preview.state.refresh))) {
		return false;
	}

	/* Rebind both snapshots to the replacement output. Discovery order
	 * can change, and the backend may start at a different scale. */
	struct wlr_output *replacement = m->output;
	*m = wake.preview;
	m->output = replacement;
	baseline.monitors[added] = wake.before;
	baseline.monitors[added].output = replacement;
	previous = baseline;
	wl_event_source_remove(wake.timer);
	wake.timer = NULL;
	g_clear_pointer(&wake.identity, g_free);
	if (!commit(next)) {
		rollback(HOLONIGHT_OUTPUT_LAYOUT_V1_STATUS_HARDWARE_FAILED);
	} else {
		apply(*next);
	}
	return true;
}

void
output_layout_sync(void)
{
	if (!global) {
		return;
	}
	struct layout next = {0};
	struct output *output;
	wl_list_for_each_reverse(output, &server.outputs, link) {
		struct wlr_output *o = output->wlr_output;
		if (o->non_desktop || output_virtual_is_fallback(o)) {
			continue;
		}
		struct monitor *m = &next.monitors[next.count++];
		m->output = o;
		monitor_read(m);
		m->disabled = !wlr_output_layout_get(server.output_layout, o);
		if (m->disabled) {
			/* A disabled DRM connector can lose its current mode. */
			for (int j = 0; j < current.count; j++) {
				const struct monitor *old = &current.monitors[j];
				if (old->output == o && old->state.modes_hash == m->state.modes_hash) {
					*m = *old;
					m->disabled = true;
					break;
				}
			}
			if (wlr_box_empty(&m->box)) {
				struct wlr_output_mode *mode;
				int id = 0;
				wl_list_for_each(mode, &o->modes, link) {
					++id;
					if (mode->preferred || id == 1) {
						monitor_configure(m, id, 0);
					}
				}
			}
		} else {
			wlr_output_layout_get_box(server.output_layout, o, &m->box);
			if (wlr_box_empty(&m->box)) {
				return; /* Wait for the initial modeset. */
			}
		}
	}
	bool topology = next.count != current.count;
	bool reenabled = false;
	bool resized = false, moved = false;
	for (int i = 0; i < next.count; i++) {
		struct monitor a = current.monitors[i], b = next.monitors[i];
		topology |= a.output != b.output;
		reenabled |= a.disabled && !b.disabled;
		resized |= a.output != b.output || a.disabled != b.disabled
			|| a.state.modes_hash != b.state.modes_hash || (!b.disabled && !monitor_matches(&a))
			|| a.box.width != b.box.width
			|| a.box.height != b.box.height;
		moved |= a.box.x != b.box.x || a.box.y != b.box.y;
	}
	if (!topology && !resized && !moved) {
		return;
	}
	if (owner && topology && wake.identity && handle_wake(&next)) {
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
	if (topology) {
		server.pending_output_layout_change++;
		arrangement_ensure_active(server.backend, &next);
		server.pending_output_layout_change--;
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
		arrangement_connect(&next);
	}
	/* Coalesce initial backend discovery before resolving a monitor set. */
	if ((topology || reenabled) && !discovery) {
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
		struct wl_array *data, size_t stride)
{
	struct layout draft = current;
	size_t count = 0;
	for (int i = 0; i < draft.count; i++) {
		if (!draft.monitors[i].disabled || wl_resource_get_version(r) >= 4) {
			count++;
		}
	}
	if (owner || discovery || !allowed(client, serial)
			|| data->size != count * stride * sizeof(int32_t)) {
		goto rejected;
	}
	const int32_t *tuple = data->data;
	for (int i = 0; i < draft.count; i++) {
		struct monitor *m = &draft.monitors[i];
		if (m->disabled && wl_resource_get_version(r) < 4) {
			continue;
		}
		m->box.x = tuple[0];
		m->box.y = tuple[1];
		/* An active but unpowered head belongs to DPMS. */
		if ((!m->disabled && !m->output->enabled) || !monitor_matches(m)) {
			output_layout_sync();
			goto rejected;
		}
		if (stride >= 4 && !monitor_configure(m, tuple[2], tuple[3])) {
			goto rejected;
		}
		if (stride == 5) {
			if (tuple[4] != 0 && tuple[4] != 1) {
				goto rejected;
			}
			m->disabled = !tuple[4];
		}
		tuple += stride;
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
	for (int i = 0; i < draft.count; i++) {
		if (previous.monitors[i].disabled && !draft.monitors[i].disabled) {
			if (wake.identity) {
				/* Multiple new outputs use normal hotplug cancellation. */
				g_clear_pointer(&wake.identity, g_free);
				break;
			}
			wake.index = i;
			wake.identity = arrangement_identity(&draft, draft.monitors[i].output);
		}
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
	start_preview(client, r, serial, positions, 2);
}

static void
configure(struct wl_client *client, struct wl_resource *r, uint32_t serial,
		struct wl_array *configuration)
{
	start_preview(client, r, serial, configuration, 4);
}

static void
configure_outputs(struct wl_client *client, struct wl_resource *r, uint32_t serial,
		struct wl_array *configuration)
{
	start_preview(client, r, serial, configuration, 5);
}

static void
confirm(struct wl_client *client, struct wl_resource *r, uint32_t serial)
{
	output_layout_sync();
	if (owner != r || wake.timer || !allowed(client, serial)) {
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
	.configure_outputs = configure_outputs,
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
		&holonight_output_layout_v1_interface, 4, NULL, bind_layout);
}
