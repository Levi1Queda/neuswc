/* swc: libswc/xdg_shell.c
 *
 * Copyright (c) 2014, 2018 Michael Forney
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "xdg_shell.h"
#include "compositor.h"
#include "internal.h"
#include "seat.h"
#include "surface.h"
#include "util.h"
#include "window.h"

#include "xdg-shell-server-protocol.h"
#include <assert.h>
#include <stdlib.h>
#include <wayland-server.h>

struct xdg_surface {
	struct wl_resource *resource, *role;
	struct surface *surface;
	struct wl_listener surface_destroy_listener, role_destroy_listener;
	uint32_t configure_serial;
};

struct xdg_positioner {
	int32_t width, height;
	int32_t anchor_x, anchor_y;
	int32_t anchor_width, anchor_height;
	enum xdg_positioner_anchor anchor;
	enum xdg_positioner_gravity gravity;
	enum xdg_positioner_constraint_adjustment constraint;
	int32_t offset_x, offset_y;
};

struct xdg_toplevel {
	struct window window;
	struct wl_resource *resource;
	struct wl_array states;
	struct wl_listener commit;
	int32_t min_width, min_height, max_width, max_height;
	struct xdg_surface *xdg_surface;
};

struct xdg_popup {
	struct wl_resource *resource;
	struct xdg_surface *xdg_surface;
	struct xdg_positioner positioner;
	struct wl_listener initial_commit, parent_destroy;
	struct view_handler parent_handler;
	bool parent_assigned;
	struct compositor_view *view;
};

/* xdg_positioner */
static void
destroy_positioner(struct wl_resource *resource)
{
	struct xdg_positioner *positioner = wl_resource_get_user_data(resource);

	free(positioner);
}

static void
set_size(struct wl_client *client, struct wl_resource *resource, int32_t width,
         int32_t height)
{
	struct xdg_positioner *positioner = wl_resource_get_user_data(resource);

	if (width <= 0 || height <= 0) {
		wl_resource_post_error(resource, XDG_POSITIONER_ERROR_INVALID_INPUT,
		                       "invalid size");
		return;
	}
	positioner->width = width;
	positioner->height = height;
}

static void
set_anchor_rect(struct wl_client *client, struct wl_resource *resource,
                int32_t x, int32_t y, int32_t width, int32_t height)
{
	struct xdg_positioner *positioner = wl_resource_get_user_data(resource);

	if (width <= 0 || height <= 0) {
		wl_resource_post_error(resource, XDG_POSITIONER_ERROR_INVALID_INPUT,
		                       "invalid anchor size");
		return;
	}
	positioner->anchor_x = x;
	positioner->anchor_y = y;
	positioner->anchor_width = width;
	positioner->anchor_height = height;
}

static void
set_anchor(struct wl_client *client, struct wl_resource *resource,
           uint32_t anchor)
{
	struct xdg_positioner *positioner = wl_resource_get_user_data(resource);

	positioner->anchor = anchor;
}

static void
set_gravity(struct wl_client *client, struct wl_resource *resource,
            uint32_t gravity)
{
	struct xdg_positioner *positioner = wl_resource_get_user_data(resource);

	positioner->gravity = gravity;
}

static void
set_constraint_adjustment(struct wl_client *client,
                          struct wl_resource *resource, uint32_t constraint)
{
	struct xdg_positioner *positioner = wl_resource_get_user_data(resource);

	positioner->constraint = constraint;
}

static void
set_offset(struct wl_client *client, struct wl_resource *resource, int32_t x,
           int32_t y)
{
	struct xdg_positioner *positioner = wl_resource_get_user_data(resource);

	positioner->offset_x = x;
	positioner->offset_y = y;
}

static const struct xdg_positioner_interface positioner_impl = {
    .destroy = destroy_resource,
    .set_size = set_size,
    .set_anchor_rect = set_anchor_rect,
    .set_anchor = set_anchor,
    .set_gravity = set_gravity,
    .set_constraint_adjustment = set_constraint_adjustment,
    .set_offset = set_offset,
};

static struct swc_rectangle
calculate_position(struct xdg_positioner *positioner)
{
	struct swc_rectangle r = {
	    .x = positioner->offset_x,
	    .y = positioner->offset_y,
	    .width = positioner->width,
	    .height = positioner->height,
	};

	switch (positioner->anchor) {
	case XDG_POSITIONER_ANCHOR_TOP:
	case XDG_POSITIONER_ANCHOR_TOP_LEFT:
	case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
		r.y += positioner->anchor_y;
		break;
	case XDG_POSITIONER_ANCHOR_BOTTOM:
	case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
	case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
		r.y += positioner->anchor_y + positioner->anchor_height;
		break;
	default:
		r.y += positioner->anchor_y + positioner->anchor_height / 2;
	}
	switch (positioner->anchor) {
	case XDG_POSITIONER_ANCHOR_LEFT:
	case XDG_POSITIONER_ANCHOR_TOP_LEFT:
	case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
		r.x += positioner->anchor_x;
		break;
	case XDG_POSITIONER_ANCHOR_RIGHT:
	case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
	case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
		r.x += positioner->anchor_x + positioner->anchor_width;
		break;
	default:
		r.x += positioner->anchor_x + positioner->anchor_width / 2;
	}

	switch (positioner->gravity) {
	case XDG_POSITIONER_GRAVITY_TOP:
	case XDG_POSITIONER_GRAVITY_TOP_LEFT:
	case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
		r.y -= r.height;
		break;
	case XDG_POSITIONER_GRAVITY_BOTTOM:
	case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
	case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
		break;
	default:
		r.y -= r.height / 2;
	}
	switch (positioner->gravity) {
	case XDG_POSITIONER_GRAVITY_LEFT:
	case XDG_POSITIONER_GRAVITY_TOP_LEFT:
	case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
		r.x -= r.width;
		break;
	case XDG_POSITIONER_GRAVITY_RIGHT:
	case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
	case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
		break;
	default:
		r.x -= r.width / 2;
	}

	return r;
}

/* xdg_toplevel */
static void
destroy_toplevel(struct wl_resource *resource)
{
	struct xdg_toplevel *toplevel = wl_resource_get_user_data(resource);

	wl_list_remove(&toplevel->commit.link);
	window_finalize(&toplevel->window);
	wl_array_release(&toplevel->states);
	free(toplevel);
}

static bool
add_state(struct xdg_toplevel *toplevel, uint32_t state)
{
	uint32_t *current_state;

	wl_array_for_each(current_state, &toplevel->states)
	{
		if (*current_state == state) {
			return false;
		}
	}

	if (!(current_state = wl_array_add(&toplevel->states, sizeof(state)))) {
		WARNING("xdg_toplevel: Failed to allocate new state\n");
		return false;
	}

	*current_state = state;
	return true;
}

static bool
remove_state(struct xdg_toplevel *toplevel, uint32_t state)
{
	uint32_t *current_state;

	wl_array_for_each(current_state, &toplevel->states)
	{
		if (*current_state == state) {
			array_remove(&toplevel->states, current_state, sizeof(state));
			return true;
		}
	}

	return false;
}

static void
send_configure(struct xdg_toplevel *toplevel, int32_t width, int32_t height)
{
	uint32_t serial = wl_display_next_serial(swc.display);

	if (width < 0) {
		width = toplevel->window.configure.width;
	}
	if (height < 0) {
		height = toplevel->window.configure.height;
	}

	toplevel->xdg_surface->configure_serial = serial;
	xdg_toplevel_send_configure(toplevel->resource, width, height,
	                            &toplevel->states);
	xdg_surface_send_configure(toplevel->xdg_surface->resource, serial);
}

static void
configure(struct window *window, uint32_t width, uint32_t height)
{
	struct xdg_toplevel *toplevel = wl_container_of(window, toplevel, window);

	window->configure.acknowledged = false;
	send_configure(toplevel, width, height);
}

static void
focus(struct window *window)
{
	struct xdg_toplevel *toplevel = wl_container_of(window, toplevel, window);
	uint32_t width = window->view->base.geometry.width;
	uint32_t height = window->view->base.geometry.height;

	add_state(toplevel, XDG_TOPLEVEL_STATE_ACTIVATED);
	/* dont send  0x0 on focus change */
	send_configure(toplevel, width && !window->configure.pending ? (int32_t)width : -1,
	               height && !window->configure.pending ? (int32_t)height : -1);
}

static void
unfocus(struct window *window)
{
	struct xdg_toplevel *toplevel = wl_container_of(window, toplevel, window);
	uint32_t width = window->view->base.geometry.width;
	uint32_t height = window->view->base.geometry.height;

	remove_state(toplevel, XDG_TOPLEVEL_STATE_ACTIVATED);
	send_configure(toplevel, width && !window->configure.pending ? (int32_t)width : -1,
	               height && !window->configure.pending ? (int32_t)height : -1);
}

static void
close_(struct window *window)
{
	struct xdg_toplevel *toplevel = wl_container_of(window, toplevel, window);

	xdg_toplevel_send_close(toplevel->resource);
}

static void
set_mode(struct window *window, unsigned mode)
{
	struct xdg_toplevel *toplevel = wl_container_of(window, toplevel, window);

	switch (window->mode) {
	case WINDOW_MODE_TILED:
		remove_state(toplevel, XDG_TOPLEVEL_STATE_MAXIMIZED);
		break;
	case WINDOW_MODE_FULLSCREEN:
		remove_state(toplevel, XDG_TOPLEVEL_STATE_FULLSCREEN);
		break;
	}

	switch (mode) {
	case WINDOW_MODE_TILED:
		add_state(toplevel, XDG_TOPLEVEL_STATE_MAXIMIZED);
		break;
	case WINDOW_MODE_FULLSCREEN:
		add_state(toplevel, XDG_TOPLEVEL_STATE_FULLSCREEN);
		break;
	}

	send_configure(toplevel, -1, -1);
}

static const struct window_impl toplevel_window_impl = {
    .configure = configure,
    .focus = focus,
    .unfocus = unfocus,
    .close = close_,
    .set_mode = set_mode,
};

static void
set_parent(struct wl_client *client, struct wl_resource *resource,
           struct wl_resource *parent_resource)
{
	struct xdg_toplevel *toplevel = wl_resource_get_user_data(resource),
	                    *parent = NULL;

	if (parent_resource) {
		parent = wl_resource_get_user_data(parent_resource);
	}
	window_set_parent(&toplevel->window, parent ? &parent->window : NULL);
}

static void
set_title(struct wl_client *client, struct wl_resource *resource,
          const char *title)
{
	struct xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
	window_set_title(&toplevel->window, title, -1);
}

static void
set_app_id(struct wl_client *client, struct wl_resource *resource,
           const char *app_id)
{
	struct xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
	window_set_app_id(&toplevel->window, app_id);
}

static void
show_window_menu(struct wl_client *client, struct wl_resource *resource,
                 struct wl_resource *seat, uint32_t serial, int32_t x,
                 int32_t y)
{
}

static void
move(struct wl_client *client, struct wl_resource *resource,
     struct wl_resource *seat, uint32_t serial)
{
	struct xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
	struct button *button;

	button = pointer_get_button(swc.seat->pointer, serial);
	if (button) {
		window_begin_move(&toplevel->window, button);
	}
}

static void
resize(struct wl_client *client, struct wl_resource *resource,
       struct wl_resource *seat, uint32_t serial, uint32_t edges)
{
	struct xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
	struct button *button;

	button = pointer_get_button(swc.seat->pointer, serial);
	if (button) {
		window_begin_resize(&toplevel->window, edges, button);
	}
}

static void
commit_constraints(struct wl_listener *listener, void *data)
{
	struct xdg_toplevel *top = wl_container_of(listener, top, commit);
	struct window *w = &top->window;

	wl_list_remove(&listener->link);
	wl_list_init(&listener->link);
	if ((top->max_width && top->min_width > top->max_width) ||
	    (top->max_height && top->min_height > top->max_height)) {
		wl_resource_post_error(top->resource, XDG_TOPLEVEL_ERROR_INVALID_SIZE,
		                       "minimum size exceeds maximum");
		return;
	}
	if (w->base.min_width == (uint32_t)top->min_width &&
	    w->base.min_height == (uint32_t)top->min_height)
		return;
	w->base.min_width = top->min_width;
	w->base.min_height = top->min_height;
	if (w->handler->constraints_changed)
		w->handler->constraints_changed(w->handler_data);
}

static void
set_constraint(struct wl_resource *resource, int32_t width, int32_t height, bool min)
{
	struct xdg_toplevel *top = wl_resource_get_user_data(resource);
	if (width < 0 || height < 0) {
		wl_resource_post_error(resource, XDG_TOPLEVEL_ERROR_INVALID_SIZE,
		                       "negative size constraint");
		return;
	}
	if (min) {
		top->min_width = width;
		top->min_height = height;
	} else {
		top->max_width = width;
		top->max_height = height;
	}
	if (wl_list_empty(&top->commit.link))
		wl_signal_add(&top->xdg_surface->surface->signal.commit, &top->commit);
}

static void
set_min_size(struct wl_client *client, struct wl_resource *resource,
             int32_t width, int32_t height)
{
	set_constraint(resource, width, height, true);
}

static void
set_max_size(struct wl_client *client, struct wl_resource *resource,
             int32_t width, int32_t height)
{
	set_constraint(resource, width, height, false);
}

static void
set_maximized(struct wl_client *client, struct wl_resource *resource)
{
}

static void
unset_maximized(struct wl_client *client, struct wl_resource *resource)
{
}

static void
request_fullscreen(struct wl_resource *resource, bool enabled)
{
	struct xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
	uint32_t serial = toplevel->xdg_surface->configure_serial;

	if (swc.extensions->fullscreen)
		swc.extensions->fullscreen(&toplevel->window.base, enabled);

	/* Even a repeated or declined request requires a configure reply. */
	if (serial == toplevel->xdg_surface->configure_serial)
		send_configure(toplevel, -1, -1);
}

static void
set_fullscreen(struct wl_client *client, struct wl_resource *resource,
               struct wl_resource *output)
{
	request_fullscreen(resource, true);
}

static void
unset_fullscreen(struct wl_client *client, struct wl_resource *resource)
{
	request_fullscreen(resource, false);
}

static void
set_minimized(struct wl_client *client, struct wl_resource *resource)
{
}

static const struct xdg_toplevel_interface toplevel_impl = {
    .destroy = destroy_resource,
    .set_parent = set_parent,
    .set_title = set_title,
    .set_app_id = set_app_id,
    .show_window_menu = show_window_menu,
    .move = move,
    .resize = resize,
    .set_max_size = set_max_size,
    .set_min_size = set_min_size,
    .set_maximized = set_maximized,
    .unset_maximized = unset_maximized,
    .set_fullscreen = set_fullscreen,
    .unset_fullscreen = unset_fullscreen,
    .set_minimized = set_minimized,
};

static struct xdg_toplevel *
xdg_toplevel_new(struct wl_client *client, uint32_t version, uint32_t id,
                 struct xdg_surface *xdg_surface)
{
	struct xdg_toplevel *toplevel;

	toplevel = calloc(1, sizeof(*toplevel));
	if (!toplevel) {
		goto error0;
	}
	toplevel->xdg_surface = xdg_surface;
	toplevel->resource =
	    wl_resource_create(client, &xdg_toplevel_interface, version, id);
	if (!toplevel->resource) {
		goto error1;
	}
	if (!surface_set_role(xdg_surface->surface, toplevel->resource)) {
		goto error2;
	}
	if (!window_initialize(&toplevel->window, &toplevel_window_impl,
	                       xdg_surface->surface)) {
		goto error2;
	}
	wl_list_init(&toplevel->commit.link);
	toplevel->commit.notify = commit_constraints;
	wl_array_init(&toplevel->states);
	wl_resource_set_implementation(toplevel->resource, &toplevel_impl, toplevel,
	                               &destroy_toplevel);
	window_manage(&toplevel->window);

	return toplevel;

error2:
	wl_resource_destroy(toplevel->resource);
error1:
	free(toplevel);
error0:
	return NULL;
}

/* xdg_popup */
static void
detach_popup(struct wl_listener *listener, void *data)
{
	struct xdg_popup *popup = wl_container_of(listener, popup, parent_destroy);
	wl_list_remove(&popup->parent_handler.link);
	wl_list_remove(&listener->link);
	popup->parent_destroy.notify = NULL;
}

static void
move_popup(struct view_handler *handler)
{
	struct xdg_popup *popup = wl_container_of(handler, popup, parent_handler);
	struct swc_rectangle rect = calculate_position(&popup->positioner);
	struct view *parent = &popup->view->parent->base;
	view_move(&popup->view->base, parent->geometry.x + rect.x,
	          parent->geometry.y + rect.y);
}

static void
destroy_popup(struct wl_resource *resource)
{
	struct xdg_popup *popup = wl_resource_get_user_data(resource);

	if (popup->parent_destroy.notify)
		detach_popup(&popup->parent_destroy, NULL);
	wl_list_remove(&popup->initial_commit.link);
	compositor_view_destroy(popup->view);
	free(popup);
}

static void
grab(struct wl_client *client, struct wl_resource *resource,
     struct wl_resource *seat, uint32_t serial)
{
}

static const struct xdg_popup_interface popup_impl = {
    .destroy = destroy_resource,
    .grab = grab,
};

/* Layer-shell assigns its parent after get_popup, before the first commit. */
void
xdg_popup_set_parent(struct wl_resource *resource, struct compositor_view *parent)
{
	struct xdg_popup *popup = wl_resource_get_user_data(resource);
	if (popup->parent_assigned) {
		wl_resource_post_error(popup->xdg_surface->resource, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED,
		                       "popup already has a parent");
		return;
	}
	popup->parent_assigned = true;
	popup->view->always_top = parent->always_top;
	compositor_view_set_stack_layer(popup->view, parent->stack_layer, true);
	compositor_view_set_parent(popup->view, parent);
}

static void
popup_initial_commit(struct wl_listener *listener, void *data)
{
	struct xdg_popup *popup = wl_container_of(listener, popup, initial_commit);
	struct compositor_view *parent = popup->view->parent;
	struct swc_rectangle rect = calculate_position(&popup->positioner);

	wl_list_remove(&listener->link);
	wl_list_init(&listener->link);
	if (!parent) {
		wl_resource_post_error(popup->xdg_surface->resource,
		                       XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "popup needs a parent");
		return;
	}
	static const struct view_handler_impl handler = { .move = move_popup };
	popup->parent_handler.impl = &handler;
	wl_list_insert(&parent->base.handlers, &popup->parent_handler.link);
	popup->parent_destroy.notify = detach_popup;
	wl_signal_add(&parent->destroy_signal, &popup->parent_destroy);
	move_popup(&popup->parent_handler);
	xdg_popup_send_configure(popup->resource, rect.x, rect.y, rect.width, rect.height);
	xdg_surface_send_configure(popup->xdg_surface->resource,
	                           wl_display_next_serial(swc.display));
}

static struct xdg_popup *
xdg_popup_new(struct wl_client *client, uint32_t version, uint32_t id,
              struct xdg_surface *xdg_surface, struct xdg_surface *parent,
              struct xdg_positioner *positioner)
{
	struct xdg_popup *popup;

	popup = calloc(1, sizeof(*popup));
	if (!popup) {
		goto error0;
	}
	popup->xdg_surface = xdg_surface;
	popup->positioner = *positioner;
	popup->resource =
	    wl_resource_create(client, &xdg_popup_interface, version, id);
	if (!popup->resource) {
		goto error1;
	}
	if (!surface_set_role(xdg_surface->surface, popup->resource)) {
		goto error2;
	}
	popup->view = compositor_create_view(xdg_surface->surface);
	if (!popup->view) {
		goto error2;
	}
	wl_resource_set_implementation(popup->resource, &popup_impl, popup,
	                               &destroy_popup);

	popup->initial_commit.notify = popup_initial_commit;
	wl_signal_add(&xdg_surface->surface->signal.commit, &popup->initial_commit);
	if (parent)
		xdg_popup_set_parent(popup->resource, compositor_view(parent->surface->view));

	return popup;

error2:
	wl_resource_destroy(popup->resource);
error1:
	free(popup);
error0:
	return NULL;
}

/* xdg_surface */
static void
get_toplevel(struct wl_client *client, struct wl_resource *resource,
             uint32_t id)
{
	struct xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
	struct xdg_toplevel *toplevel;

	if (xdg_surface->role) {
		wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE,
		                       "surface already has a role");
		return;
	}
	if (xdg_surface->surface->role) {
		wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE,
		                       "surface already has a role");
		return;
	}
	toplevel = xdg_toplevel_new(client, wl_resource_get_version(resource), id,
	                            xdg_surface);
	if (!toplevel) {
		wl_client_post_no_memory(client);
		return;
	}
	xdg_surface->role = toplevel->resource;
	wl_resource_add_destroy_listener(xdg_surface->role,
	                                 &xdg_surface->role_destroy_listener);
}

static void
get_popup(struct wl_client *client, struct wl_resource *resource, uint32_t id,
          struct wl_resource *parent_resource,
          struct wl_resource *positioner_resource)
{
	struct xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
	struct xdg_surface *parent = parent_resource ? wl_resource_get_user_data(parent_resource) : NULL;
	struct xdg_positioner *positioner =
	    wl_resource_get_user_data(positioner_resource);
	struct xdg_popup *popup;

	if (xdg_surface->role) {
		wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE,
		                       "surface already has a role");
		return;
	}
	if (xdg_surface->surface->role) {
		wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE,
		                       "surface already has a role");
		return;
	}
	if (parent && !compositor_view(parent->surface->view)) {
		wl_resource_post_error(resource, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
		                       "popup parent has no view");
		return;
	}
	popup = xdg_popup_new(client, wl_resource_get_version(resource), id,
	                      xdg_surface, parent, positioner);
	if (!popup) {
		wl_client_post_no_memory(client);
		return;
	}
	xdg_surface->role = popup->resource;
	wl_resource_add_destroy_listener(xdg_surface->role,
	                                 &xdg_surface->role_destroy_listener);
}

static void
ack_configure(struct wl_client *client, struct wl_resource *resource,
              uint32_t serial)
{
	struct xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
	struct window *window;

	if (!xdg_surface->role || !wl_resource_instance_of(xdg_surface->role,
	        &xdg_toplevel_interface, &toplevel_impl)) {
		return;
	}
	window = wl_resource_get_user_data(xdg_surface->role);
	if (window && serial == xdg_surface->configure_serial) {
		window->configure.acknowledged = true;
	}
}

static void
set_window_geometry(struct wl_client *client, struct wl_resource *resource,
                    int32_t x, int32_t y, int32_t width, int32_t height)
{
	(void)client;
	struct xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
	struct surface *surface = xdg_surface->surface;

	if (width <= 0 || height <= 0) {
		surface->has_window_geometry = false;
		return;
	}

	surface->has_window_geometry = true;
	surface->window_x = x;
	surface->window_y = y;
	surface->window_width = width;
	surface->window_height = height;
	if (!surface->window_geometry_applied && surface->view &&
	    (x != 0 || y != 0)) {
		struct swc_rectangle *geom = &surface->view->geometry;
		view_move(surface->view, geom->x - x, geom->y - y);
		surface->window_geometry_applied = true;
	}
}

static const struct xdg_surface_interface xdg_surface_impl = {
    .destroy = destroy_resource,
    .get_toplevel = get_toplevel,
    .get_popup = get_popup,
    .ack_configure = ack_configure,
    .set_window_geometry = set_window_geometry,
};

static void
handle_surface_destroy(struct wl_listener *listener, void *data)
{
	struct xdg_surface *xdg_surface =
	    wl_container_of(listener, xdg_surface, surface_destroy_listener);

	wl_resource_destroy(xdg_surface->resource);
}

static void
handle_role_destroy(struct wl_listener *listener, void *data)
{
	struct xdg_surface *xdg_surface =
	    wl_container_of(listener, xdg_surface, role_destroy_listener);

	xdg_surface->role = NULL;
}

static void
destroy_xdg_surface(struct wl_resource *resource)
{
	struct xdg_surface *xdg_surface = wl_resource_get_user_data(resource);

	wl_list_remove(&xdg_surface->surface_destroy_listener.link);
	if (xdg_surface->role) {
		wl_resource_destroy(xdg_surface->role);
	}
	free(xdg_surface);
}

static struct xdg_surface *
xdg_surface_new(struct wl_client *client, uint32_t version, uint32_t id,
                struct surface *surface)
{
	struct xdg_surface *xdg_surface;

	xdg_surface = calloc(1, sizeof(*xdg_surface));
	if (!xdg_surface) {
		goto error0;
	}
	xdg_surface->resource =
	    wl_resource_create(client, &xdg_surface_interface, version, id);
	if (!xdg_surface->resource) {
		goto error1;
	}
	xdg_surface->surface = surface;
	xdg_surface->surface_destroy_listener.notify = &handle_surface_destroy;
	xdg_surface->role = NULL;
	xdg_surface->role_destroy_listener.notify = &handle_role_destroy;
	wl_resource_add_destroy_listener(surface->resource,
	                                 &xdg_surface->surface_destroy_listener);
	wl_resource_set_implementation(xdg_surface->resource, &xdg_surface_impl,
	                               xdg_surface, destroy_xdg_surface);

	return xdg_surface;

error1:
	free(xdg_surface);
error0:
	return NULL;
}

/* xdg_shell */
static void
create_positioner(struct wl_client *client, struct wl_resource *resource,
                  uint32_t id)
{
	struct xdg_positioner *positioner;
	struct wl_resource *positioner_resource;
	uint32_t version;

	positioner = calloc(1, sizeof(*positioner));
	if (!positioner) {
		goto error0;
	}

	version = wl_resource_get_version(resource);
	positioner_resource =
	    wl_resource_create(client, &xdg_positioner_interface, version, id);
	if (!positioner_resource) {
		goto error1;
	}
	wl_resource_set_implementation(positioner_resource, &positioner_impl,
	                               positioner, &destroy_positioner);
	return;

error1:
	free(positioner);
error0:
	wl_resource_post_no_memory(resource);
}

static void
get_xdg_surface(struct wl_client *client, struct wl_resource *resource,
                uint32_t id, struct wl_resource *surface_resource)
{
	struct xdg_surface *xdg_surface;
	struct surface *surface = wl_resource_get_user_data(surface_resource);

	xdg_surface =
	    xdg_surface_new(client, wl_resource_get_version(resource), id, surface);
	if (!xdg_surface) {
		wl_client_post_no_memory(client);
	}
}

static void
pong(struct wl_client *client, struct wl_resource *resource, uint32_t serial)
{
}

static const struct xdg_wm_base_interface wm_base_impl = {
    .destroy = destroy_resource,
    .create_positioner = create_positioner,
    .get_xdg_surface = get_xdg_surface,
    .pong = pong,
};

static void
bind_wm_base(struct wl_client *client, void *data, uint32_t version,
             uint32_t id)
{
	struct wl_resource *resource;

	resource = wl_resource_create(client, &xdg_wm_base_interface, version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &wm_base_impl, NULL, NULL);
}

struct wl_global *
xdg_shell_create(struct wl_display *display)
{
	return wl_global_create(display, &xdg_wm_base_interface, 1, NULL,
	                        &bind_wm_base);
}
