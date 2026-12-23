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

struct observation {
	struct wl_resource *resource;
	struct wl_listener destroy;
	struct wl_list link;
	struct view *view;
};

static struct wl_list observations;
static struct wl_global *membership_global;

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

static const struct holonight_workspace_observation_v1_interface observer = {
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
			send_state(obs);
			return;
		}
	}
	holonight_workspace_observation_v1_send_closed(resource);
}

static const struct holonight_workspace_membership_v1_interface manager_impl = {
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
	membership_global = wl_global_create(server.wl_display,
			&holonight_workspace_membership_v1_interface, 3, NULL, bind_manager);
	if (!membership_global) {
		wlr_log(WLR_ERROR, "Cannot advertise workspace membership");
	}
}
