// SPDX-License-Identifier: GPL-2.0-only
#include "foreign-toplevel/membership.h"
#include <stdlib.h>
#include <string.h>
#include "session-lock.h"
#include <wlr/types/wlr_ext_workspace_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include "holonight-workspace-membership-v1-protocol.h"
#include "labwc.h"
#include "view.h"
#include "foreign-toplevel/foreign.h"
#include "workspaces.h"
#include "node.h"
#include "output.h"
#include "regions.h"
#include "ssd.h"
#include "common/border.h"
#include "window-rules.h"
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>

struct observation {
	struct wl_resource *resource;
	struct wl_listener destroy;
	struct wl_list link;
	struct view *view;
};

static struct wl_list observations;
static struct wl_global *membership_global;
static struct wl_list layouts;
static struct wl_event_source *layout_idle;

static uint32_t topology = 1;

void
membership_topology_changed(void)
{
	++topology;
	membership_layout_changed();
}

static uint32_t
policy(struct view *view)
{
	if (!view->mapped || view->minimized || view->visible_on_all_workspaces
			|| window_rules_get_property(view, "fixedPosition") == LAB_PROP_TRUE) {
		return HOLONIGHT_WORKSPACE_LAYOUT_V1_POLICY_FIXED;
	}
	if (view->fullscreen) {
		return HOLONIGHT_WORKSPACE_LAYOUT_V1_POLICY_FULLSCREEN;
	}
	if (view->maximized != VIEW_AXIS_NONE) {
		return HOLONIGHT_WORKSPACE_LAYOUT_V1_POLICY_MAXIMIZED;
	}
	return view_is_tiled(view) ? HOLONIGHT_WORKSPACE_LAYOUT_V1_POLICY_TILED
		: HOLONIGHT_WORKSPACE_LAYOUT_V1_POLICY_FLOATING;
}

static void
send_policy(struct wl_resource *layout, struct view *view)
{
	uint32_t mode = policy(view);
	holonight_workspace_layout_v1_send_placement_policy(layout, mode);
	if (mode != HOLONIGHT_WORKSPACE_LAYOUT_V1_POLICY_TILED) {
		return;
	}
	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (!output_is_usable(output)) {
			continue;
		}
		struct wlr_box box = { 0 };
		if (view->tiled) {
			box = view_get_edge_snap_box(view, output, view->tiled);
		} else if (view->tiled_region) {
			struct region *region = regions_from_name(
				view->tiled_region->name, output);
			if (region) {
				box = view_get_region_snap_box(view, region);
			}
		}
		if (!wlr_box_empty(&box)) {
			holonight_workspace_layout_v1_send_tile_target(layout,
				output->placement_id, box.x, box.y, box.width, box.height);
		}
	}
}

static void
send_layer(struct wl_resource *layout, struct workspace *workspace,
		enum view_layer layer)
{
	struct wlr_scene_node *node;
	wl_list_for_each(node, &workspace->view_trees[layer]->children, link) {
		struct view *view = node->data ? node_view_from_node(node) : NULL;
		if (!view || node != &view->scene_tree->node || !view->mapped
				|| view->minimized || view->visible_on_all_workspaces
				|| wlr_box_empty(&view->current)) {
			continue;
		}
		struct observation *obs;
		wl_list_for_each(obs, &observations, link) {
			if (obs->view == view && wl_resource_get_client(obs->resource)
					== wl_resource_get_client(layout)) {
				const struct wlr_box *box = &view->current;
				holonight_workspace_layout_v1_send_window(layout, obs->resource,
					workspace->ext_workspace->id, box->x, box->y,
					box->width, box->height);
				if (wl_resource_get_version(layout) >= 5) {
					send_policy(layout, view);
				}
			}
		}
	}
}

static void
send_layout(struct wl_resource *layout)
{
	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (!output_is_usable(output)) {
			continue;
		}
		struct wlr_box box;
		wlr_output_layout_get_box(server.output_layout, output->wlr_output, &box);
		if (!wlr_box_empty(&box)) {
			holonight_workspace_layout_v1_send_output(layout,
				box.x, box.y, box.width, box.height);
			if (wl_resource_get_version(layout) >= 5) {
				struct wlr_box area = output_usable_area_in_layout_coords(output);
				holonight_workspace_layout_v1_send_output_details(layout,
					output->placement_id, topology, area.x, area.y,
					area.width, area.height);
			}
		}
	}
	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		send_layer(layout, workspace, VIEW_LAYER_ALWAYS_ON_BOTTOM);
		send_layer(layout, workspace, VIEW_LAYER_NORMAL);
		send_layer(layout, workspace, VIEW_LAYER_ALWAYS_ON_TOP);
	}
}

static void
flush_layouts(void *data)
{
	layout_idle = NULL;
	struct wl_resource *layout;
	wl_resource_for_each(layout, &layouts) {
		if (!server.session_lock_manager->locked
				&& membership_allowed(wl_resource_get_client(layout), membership_global)) {
			send_layout(layout);
		}
		holonight_workspace_layout_v1_send_done(layout);
	}
}

void
membership_layout_changed(void)
{
	if (membership_global && !layout_idle && !wl_list_empty(&layouts)) {
		layout_idle = wl_event_loop_add_idle(server.wl_event_loop, flush_layouts, NULL);
	}
}

static void
send_state(struct observation *obs)
{
	struct view *view = obs->view;
	holonight_workspace_observation_v1_send_assignment(obs->resource,
		view->workspace->ext_workspace->id, view->visible_on_all_workspaces);
	if (wl_resource_get_version(obs->resource) >= 2) {
		const char *identifier = membership_can_list(wl_resource_get_client(obs->resource))
			? foreign_toplevel_identifier(view->foreign_toplevel) : "";
		holonight_workspace_observation_v1_send_capture_identifier(
			obs->resource, identifier);
	}
	holonight_workspace_observation_v1_send_done(obs->resource);
}

void
membership_update(struct view *view)
{
	membership_layout_changed();
	struct observation *obs;
	wl_list_for_each(obs, &observations, link) {
		if (obs->view == view) {
			send_state(obs);
		}
	}
}

static void
detach(struct wl_resource *resource)
{
	struct observation *obs = wl_resource_get_user_data(resource);
	if (obs) {
		wl_list_remove(&obs->destroy.link);
		wl_list_remove(&obs->link);
		wl_resource_set_user_data(resource, NULL);
		free(obs);
		membership_layout_changed();
	}
}

static void
handle_destroy(struct wl_listener *listener, void *data)
{
	struct observation *obs = wl_container_of(listener, obs, destroy);
	holonight_workspace_observation_v1_send_closed(obs->resource);
	detach(obs->resource);
}

static void
destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
move_to_workspace(struct wl_client *client, struct wl_resource *resource,
		const char *source, const char *destination, uint32_t serial)
{
	struct observation *obs = wl_resource_get_user_data(resource);
	if (!obs) {
		/* closed already terminated this observation */
		return;
	}
	struct view *view = obs->view;
	if (!server.session_lock_manager->locked && !view->visible_on_all_workspaces
			&& membership_allowed(client, membership_global)
			&& !strcmp(source, view->workspace->ext_workspace->id)) {
		struct workspace *target;
		wl_list_for_each(target, &server.workspaces.all, link) {
			if (target != view->workspace
					&& !strcmp(destination, target->ext_workspace->id)) {
				view_move_to_workspace(view, target);
				if (server.active_view == view) {
					desktop_focus_topmost_view();
				}
				return;
			}
		}
	}
	holonight_workspace_observation_v1_send_move_rejected(resource, serial);
}

static bool
apply_placement(struct view *view, const char *destination,
		uint32_t output_id, int x, int y)
{
	struct workspace *target = NULL, *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		if (!strcmp(destination, workspace->ext_workspace->id)) {
			target = workspace;
			break;
		}
	}
	if (!target || !policy(view) || wlr_box_empty(&view->current)) {
		return false;
	}

	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (output->placement_id != output_id || !output_is_usable(output)) {
			continue;
		}
		struct wlr_box area = output_usable_area_in_layout_coords(output);
		if (wlr_box_empty(&area) || (view->tiled_region
				&& !regions_from_name(view->tiled_region->name, output))) {
			return false;
		}
		/* Reject unrelated coordinates before any workspace mutation. */
		struct wlr_box box;
		wlr_output_layout_get_box(server.output_layout, output->wlr_output, &box);
		if ((int64_t)x + view->current.width <= box.x
				|| (int64_t)y + view->current.height <= box.y
				|| x >= box.x + box.width || y >= box.y + box.height) {
			return false;
		}
		bool transfer = target != view->workspace;
		if (transfer) {
			view_move_to_workspace(view, target);
		}
		if (view_is_floating(view)) {
			struct border margin = ssd_get_margin(view->ssd);
			int right = area.x + area.width - view->current.width - margin.right;
			int bottom = area.y + area.height - view->current.height - margin.bottom;
			x = x > right ? right : x;
			y = y > bottom ? bottom : y;
			view_set_output(view, output);
			view_move(view, x < area.x + margin.left ? area.x + margin.left : x,
				y < area.y + margin.top ? area.y + margin.top : y);
		} else if (view->output != output) {
			view_move_to_output(view, output);
		}
		if (transfer && server.active_view == view) {
			desktop_focus_topmost_view();
		}
		membership_layout_changed();
		return true;
	}
	return false;
}

static void
place(struct wl_client *client, struct wl_resource *resource,
		const char *source, const char *destination, uint32_t output_id,
		uint32_t generation, int32_t x, int32_t y, uint32_t serial)
{
	struct observation *obs = wl_resource_get_user_data(resource);
	if (!obs) {
		return; /* closed is terminal */
	}
	if (!server.session_lock_manager->locked && generation == topology
			&& membership_allowed(client, membership_global)
			&& !strcmp(source, obs->view->workspace->ext_workspace->id)
			&& apply_placement(obs->view, destination, output_id, x, y)) {
		holonight_workspace_observation_v1_send_placed(resource, serial);
	} else {
		holonight_workspace_observation_v1_send_placement_rejected(resource, serial);
	}
}

static const struct holonight_workspace_observation_v1_interface observer = {
	.place = place,
	.move_to_workspace = move_to_workspace,
	.destroy = destroy,
};

static void
observe(struct wl_client *client, struct wl_resource *manager, uint32_t id,
		struct wl_resource *target)
{
	struct wl_resource *resource = wl_resource_create(client,
		&holonight_workspace_observation_v1_interface, wl_resource_get_version(manager), id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &observer, NULL, detach);

	struct wlr_foreign_toplevel_handle_v1 *handle;
	wl_list_for_each(handle, &server.foreign_toplevel_manager->toplevels, link) {
		struct wl_resource *candidate;
		wl_resource_for_each(candidate, &handle->resources) {
			if (candidate != target || wl_resource_get_client(candidate) != client) {
				continue;
			}
			struct observation *obs = calloc(1, sizeof(*obs));
			if (!obs) {
				wl_client_post_no_memory(client);
				return;
			}
			obs->view = handle->data;
			obs->resource = resource;
			obs->destroy.notify = handle_destroy;
			wl_signal_add(&handle->events.destroy, &obs->destroy);
			wl_list_insert(&observations, &obs->link);
			wl_resource_set_user_data(resource, obs);
			membership_layout_changed();
			send_state(obs);
			return;
		}
	}
	holonight_workspace_observation_v1_send_closed(resource);
}

static void
detach_layout(struct wl_resource *resource)
{
	wl_list_remove(wl_resource_get_link(resource));
}

static void
subscribe_layout(struct wl_client *client, struct wl_resource *manager, uint32_t id)
{
	static const struct holonight_workspace_layout_v1_interface impl = {
		.destroy = destroy,
	};
	struct wl_resource *layout = wl_resource_create(client,
		&holonight_workspace_layout_v1_interface, wl_resource_get_version(manager), id);
	if (!layout) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(layout, &impl, NULL, detach_layout);
	wl_list_insert(&layouts, wl_resource_get_link(layout));
	membership_layout_changed();
}

static const struct holonight_workspace_membership_v1_interface manager_impl = {
	.subscribe_layout = subscribe_layout,
	.destroy = destroy,
	.observe = observe,
};

static void
bind_manager(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(client,
		&holonight_workspace_membership_v1_interface, version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_impl, NULL, NULL);
}

void
membership_init(void)
{
	wl_list_init(&observations);
	wl_list_init(&layouts);
	membership_global = wl_global_create(server.wl_display,
			&holonight_workspace_membership_v1_interface, 5, NULL, bind_manager);
	if (!membership_global) {
		wlr_log(WLR_ERROR, "Cannot advertise workspace membership");
	}
}
