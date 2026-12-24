// SPDX-License-Identifier: GPL-2.0-only
#include <glib.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_group.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>
#include "config/keybind.h"
#include "config/rcxml.h"
#include "foreign-toplevel/membership.h"
#include "input/keyboard.h"
#include "keyboard-config.h"
#include "keyboard-layout.h"
#include "labwc.h"
#include "session-lock.h"
#include "view.h"
#include "holonight-keyboard-layout-v1-protocol.h"

static struct keyboard_config current;
static GHashTable *apps;
static struct wl_list resources;
static struct wl_global *global;
static uint32_t generation = 1;
static bool updating, managed;
static unsigned active;

/* A new, unfocused wl_keyboard receives a keymap but no initial modifiers
 * from wlroots. Supply the group after bind so a restarted bar can display
 * the current layout before the first keypress. */
struct keyboard_client {
	struct wl_listener resource, destroy;
};

struct pending_keyboard {
	struct wl_listener destroy;
	struct wl_resource *resource;
	struct wl_event_source *idle;
};

static void
cancel_initial(struct wl_listener *listener, void *data)
{
	struct pending_keyboard *pending = wl_container_of(listener, pending, destroy);
	wl_event_source_remove(pending->idle);
	wl_list_remove(&listener->link);
	g_free(pending);
}

static void
send_initial(void *data)
{
	struct pending_keyboard *pending = data;
	struct wlr_seat_client *client = wl_resource_get_user_data(pending->resource);
	if (client && client->seat == server.seat.wlr_seat
			&& client != client->seat->keyboard_state.focused_client) {
		struct wlr_keyboard_modifiers mods = server.seat.keyboard_group->keyboard.modifiers;
		wl_keyboard_send_modifiers(pending->resource, wlr_seat_client_next_serial(client),
			mods.depressed, mods.latched, mods.locked, mods.group);
	}
	wl_list_remove(&pending->destroy.link);
	g_free(pending);
}

static void
resource_created(struct wl_listener *listener, void *data)
{
	struct wl_resource *resource = data;
	if (strcmp(wl_resource_get_class(resource), "wl_keyboard")) {
		return;
	}
	struct pending_keyboard *pending = g_new0(struct pending_keyboard, 1);
	pending->resource = resource;
	pending->idle = wl_event_loop_add_idle(server.wl_event_loop, send_initial, pending);
	if (!pending->idle) {
		g_free(pending);
		return;
	}
	pending->destroy.notify = cancel_initial;
	wl_resource_add_destroy_listener(resource, &pending->destroy);
}

static void
client_destroyed(struct wl_listener *listener, void *data)
{
	struct keyboard_client *client = wl_container_of(listener, client, destroy);
	wl_list_remove(&client->resource.link);
	wl_list_remove(&client->destroy.link);
	g_free(client);
}

static void
client_created(struct wl_listener *listener, void *data)
{
	struct keyboard_client *client = g_new0(struct keyboard_client, 1);
	client->resource.notify = resource_created;
	client->destroy.notify = client_destroyed;
	wl_client_add_resource_created_listener(data, &client->resource);
	wl_client_add_destroy_listener(data, &client->destroy);
}

static struct wl_listener new_client = { .notify = client_created };

static struct wlr_keyboard *
group(void)
{
	return &server.seat.keyboard_group->keyboard;
}

static bool
has_identity(struct view *view)
{
	return current.scope == KB_APPLICATION && view->app_id && *view->app_id;
}

static void
remember(struct view *view, unsigned index)
{
	if (!view || current.scope == KB_GLOBAL) {
		return;
	}
	if (has_identity(view)) {
		g_hash_table_replace(apps, g_strdup(view->app_id), GUINT_TO_POINTER(index + 1));
	} else {
		view->keyboard_layout = index;
	}
}

void
keyboard_layout_changed(unsigned index)
{
	if (updating || active == index || index >= current.count) {
		return;
	}
	active = index;
	struct view *view = server.active_view;
	if (view && !server.session_lock_manager->locked
			&& server.seat.wlr_seat->keyboard_state.focused_surface == view->surface) {
		remember(view, index);
	}
}

void
keyboard_layout_focus(struct view *view)
{
	if (!view || current.scope == KB_GLOBAL || server.session_lock_manager->locked) {
		return;
	}
	unsigned index = view->keyboard_layout;
	if (has_identity(view)) {
		unsigned stored = GPOINTER_TO_UINT(g_hash_table_lookup(apps, view->app_id));
		index = stored ? stored - 1 : current.initial;
	} else if (index == XKB_LAYOUT_INVALID) {
		index = current.initial;
	}
	remember(view, index);
	active = index;
	keyboard_update_layout(&server.seat, index);
}

void
keyboard_layout_identity(struct view *view)
{
	if (current.scope != KB_APPLICATION) {
		return;
	}
	if (has_identity(view) && view->keyboard_layout != XKB_LAYOUT_INVALID
			&& !g_hash_table_contains(apps, view->app_id)) {
		remember(view, view->keyboard_layout);
	}
	view->keyboard_layout = XKB_LAYOUT_INVALID;
	if (server.active_view == view
			&& server.seat.wlr_seat->keyboard_state.focused_surface == view->surface) {
		keyboard_layout_focus(view);
	}
}

static void
snapshot(struct wl_resource *r)
{
	g_autofree char *layouts = keyboard_names(&current, false);
	g_autofree char *variants = keyboard_names(&current, true);
	holonight_keyboard_layout_v1_send_snapshot(r, generation, layouts, variants,
		current.initial, current.shortcut, keyboard_scopes[current.scope]);
}

static void
commit(const struct keyboard_config *next)
{
	bool reset = current.scope != next->scope;
	active = keyboard_remap(&current, next, active);
	struct view *view;
	for_each_view(view, &server.views, LAB_VIEW_CRITERIA_NONE) {
		if (view->keyboard_layout != XKB_LAYOUT_INVALID) {
			view->keyboard_layout = reset ? XKB_LAYOUT_INVALID
				: keyboard_remap(&current, next, view->keyboard_layout);
		}
	}
	if (reset) {
		g_hash_table_remove_all(apps);
	} else {
		GHashTableIter iter;
		gpointer value;
		g_hash_table_iter_init(&iter, apps);
		while (g_hash_table_iter_next(&iter, NULL, &value)) {
			unsigned index = keyboard_remap(&current, next, GPOINTER_TO_UINT(value) - 1);
			g_hash_table_iter_replace(&iter, GUINT_TO_POINTER(index + 1));
		}
	}
	current = *next;
	if (reset && server.active_view && server.active_view->surface
			== server.seat.wlr_seat->keyboard_state.focused_surface) {
		remember(server.active_view, active);
	}
	++generation;
	struct wl_resource *r;
	wl_resource_for_each(r, &resources) {
		snapshot(r);
	}
}

static bool
install_map(struct xkb_keymap *map)
{
	if (!wlr_keyboard_keymaps_match(group()->keymap, map)
			&& !wlr_keyboard_set_keymap(group(), map)) {
		return false;
	}
	struct input *input;
	wl_list_for_each(input, &server.seat.inputs, link) {
		if (input->wlr_input_device->type != WLR_INPUT_DEVICE_KEYBOARD) {
			continue;
		}
		struct keyboard *kb = (struct keyboard *)input;
		if (!kb->is_virtual && !wlr_keyboard_keymaps_match(kb->wlr_keyboard->keymap, map)
				&& !wlr_keyboard_set_keymap(kb->wlr_keyboard, map)) {
			return false;
		}
	}
	return true;
}

static uint32_t
replace(const struct keyboard_config *next, struct xkb_keymap *map, bool persist)
{
	struct xkb_keymap *old = xkb_keymap_ref(group()->keymap);
	struct wlr_keyboard_modifiers mods = group()->modifiers;
	updating = true;
	uint32_t status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_SUCCESS;
	if (!install_map(map)) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_FAILED;
	} else if (persist && !keyboard_save(next)) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_PERSISTENCE;
	}
	if (status) {
		if (!install_map(old)) {
			wlr_log(WLR_ERROR, "Failed to restore keyboard map");
		}
	} else {
		managed |= persist;
		commit(next);
	}
	xkb_keymap_unref(old);
	wlr_keyboard_notify_modifiers(group(), mods.depressed, mods.latched, mods.locked, active);
	struct input *input;
	wl_list_for_each(input, &server.seat.inputs, link) {
		if (input->wlr_input_device->type == WLR_INPUT_DEVICE_KEYBOARD) {
			struct keyboard *kb = (struct keyboard *)input;
			if (!kb->is_virtual) {
				wlr_keyboard_notify_modifiers(kb->wlr_keyboard,
					mods.depressed, mods.latched, mods.locked, active);
			}
		}
	}
	keybind_update_keycodes();
	keyboard_publish_modifiers();
	updating = false;
	return status;
}

static void
apply(struct wl_client *client, struct wl_resource *r, uint32_t serial,
		const char *layouts, const char *variants, uint32_t initial,
		const char *shortcut, const char *scope)
{
	struct keyboard_config next;
	uint32_t status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_INVALID;
	if (server.session_lock_manager->locked || !membership_allowed(client, global)) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_DENIED;
	} else if (serial != generation) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_STALE;
	} else if (keyboard_parse(&next, layouts, variants, initial, shortcut, scope)) {
		struct xkb_keymap *map = keyboard_compile(&next);
		if (map) {
			status = replace(&next, map, true);
			xkb_keymap_unref(map);
		}
	}
	holonight_keyboard_layout_v1_send_result(r, status);
}

static void
select_layout(struct wl_client *client, struct wl_resource *r,
		uint32_t serial, uint32_t index, const char *name)
{
	uint32_t status;
	if (server.session_lock_manager->locked || !membership_allowed(client, global)) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_DENIED;
	} else if (serial != generation) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_STALE;
	} else if (index >= current.count) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_INVALID;
	} else if (g_strcmp0(name, xkb_keymap_layout_get_name(group()->keymap, index))) {
		status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_STALE;
	} else {
		keyboard_update_layout(&server.seat, index);
		if (group()->modifiers.group == index) {
			/* The popup may own keyboard focus. An explicit selection
			 * belongs to the application underneath it. */
			active = index;
			remember(server.active_view, index);
			status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_SUCCESS;
		} else {
			status = HOLONIGHT_KEYBOARD_LAYOUT_V1_STATUS_FAILED;
		}
	}
	holonight_keyboard_layout_v1_send_result(r, status);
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
}

static void
bind_layout(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	static const struct holonight_keyboard_layout_v1_interface impl = {
		.destroy = destroy, .apply = apply, .select_layout = select_layout,
	};
	struct wl_resource *r = wl_resource_create(client,
		&holonight_keyboard_layout_v1_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(r, &impl, NULL, unbind);
	wl_list_insert(&resources, wl_resource_get_link(r));
	snapshot(r);
}

void
keyboard_layout_reload(void)
{
	if (managed) {
		struct xkb_keymap *map = keyboard_compile(&current);
		if (map && !wlr_keyboard_keymaps_match(group()->keymap, map)) {
			replace(&current, map, false);
		}
		xkb_keymap_unref(map);
		return;
	}
	struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_SECURE_GETENV);
	struct xkb_keymap *map = xkb_keymap_new_from_names(ctx, NULL, 0);
	xkb_context_unref(ctx);
	if (map) {
		struct keyboard_config next;
		keyboard_environment(&next, xkb_keymap_num_layouts(map), rc.kb_scope);
		if (next.scope != current.scope || next.shortcut != current.shortcut
				|| next.count != current.count
				|| memcmp(next.layouts, current.layouts, sizeof(next.layouts))
				|| memcmp(next.variants, current.variants, sizeof(next.variants))
				|| !wlr_keyboard_keymaps_match(group()->keymap, map)) {
			replace(&next, map, false);
		}
		xkb_keymap_unref(map);
	}
}

void
keyboard_layout_init(void)
{
	wl_list_init(&resources);
	wl_display_add_client_created_listener(server.wl_display, &new_client);
	apps = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	if (keyboard_load(&current)) {
		struct xkb_keymap *map = keyboard_compile(&current);
		if (map) {
			managed = wlr_keyboard_set_keymap(group(), map);
			xkb_keymap_unref(map);
		}
	}
	if (!managed) {
		keyboard_environment(&current, xkb_keymap_num_layouts(group()->keymap), rc.kb_scope);
	}
	active = current.initial;
	wlr_keyboard_notify_modifiers(group(), 0, 0, 0, active);
	keybind_update_keycodes();
	global = wl_global_create(server.wl_display,
		&holonight_keyboard_layout_v1_interface, 2, NULL, bind_layout);
}

void
keyboard_layout_finish(void)
{
	wl_list_remove(&new_client.link);
	g_hash_table_unref(apps);
}
