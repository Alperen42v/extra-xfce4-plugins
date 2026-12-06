/*
 * The right-click menu of a VPN row (connect or disconnect, default,
 * details, edit), and starting the network settings editor. See
 * vpn-private.h.
 */

#include "vpn/vpn-private.h"

/* The program that edits, adds and imports connections. */
#define EDITOR_PROGRAM "nm-connection-editor"

/* Starts nm-connection-editor with up to two arguments and closes the
 * dropdown, which would only be in the way of the editor's window. If the
 * editor can't be started (it is a separate package), says so and leaves
 * the dropdown open. */
void
vpn_open_connection_editor(ExtrasMenuVpn *vpn, const gchar *arg1, const gchar *arg2)
{
    gchar *argv[] = { (gchar *) EDITOR_PROGRAM, (gchar *) arg1, (gchar *) arg2, NULL };
    GError *error = NULL;

    if (!g_spawn_async(NULL, argv, NULL,
                       G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                       NULL, NULL, NULL, &error))
    {
        gchar *secondary = g_strdup_printf("%s\n\nIs %s installed?",
                                           error != NULL ? error->message : "Unknown error.",
                                           EDITOR_PROGRAM);

        extras_menu_dropdown_show_message(vpn->plugin, GTK_MESSAGE_ERROR,
                                          "Couldn't open the network settings", secondary);
        g_free(secondary);
        g_clear_error(&error);
        return;
    }

    extras_menu_dropdown_close(vpn->plugin);
}

/* What the menu's items get as user data. It holds a reference to the
 * module's token instead of the module itself: the plugin can be torn
 * down while the menu is still open. */
typedef struct
{
    VpnToken *token;
    gchar *path;   /* the connection the menu was opened for */
} MenuCtx;

static void
menu_ctx_free(gpointer data)
{
    MenuCtx *ctx = data;

    vpn_token_unref(ctx->token);
    g_free(ctx->path);
    g_free(ctx);
}

/* The module, or NULL if it is gone. */
static ExtrasMenuVpn *
menu_ctx_vpn(const MenuCtx *ctx)
{
    return ctx->token->vpn;
}

static void
on_menu_connect(GtkMenuItem *item, MenuCtx *ctx)
{
    (void) item;

    ExtrasMenuVpn *vpn = menu_ctx_vpn(ctx);

    if (vpn == NULL || vpn->calls_in_flight > 0)
        return;

    vpn_activate_profile(vpn, ctx->path);
}

/* Switches off this one connection (not every VPN, as the main button does). */
static void
on_menu_disconnect(GtkMenuItem *item, MenuCtx *ctx)
{
    (void) item;

    ExtrasMenuVpn *vpn = menu_ctx_vpn(ctx);
    if (vpn == NULL)
        return;

    VpnActive *active = vpn_find_active_for_profile(vpn, ctx->path);
    if (active == NULL || active->state == ACTIVE_STATE_DEACTIVATING)
        return;

    vpn_deactivate_active(vpn, active);
    vpn_update_ui(vpn);
}

static void
on_menu_default(GtkMenuItem *item, MenuCtx *ctx)
{
    (void) item;

    ExtrasMenuVpn *vpn = menu_ctx_vpn(ctx);
    if (vpn == NULL)
        return;

    const VpnProfile *profile = g_hash_table_lookup(vpn->profiles, ctx->path);
    if (profile == NULL)
        return;

    /* On the default already: the same item takes the choice back. */
    vpn_set_default_profile(vpn, vpn_profile_is_default(vpn, profile) ? NULL : profile);
}

static void
on_menu_details(GtkMenuItem *item, MenuCtx *ctx)
{
    (void) item;

    ExtrasMenuVpn *vpn = menu_ctx_vpn(ctx);

    if (vpn != NULL)
        vpn_show_details(vpn, ctx->path);
}

static void
on_menu_edit(GtkMenuItem *item, MenuCtx *ctx)
{
    (void) item;

    ExtrasMenuVpn *vpn = menu_ctx_vpn(ctx);
    if (vpn == NULL)
        return;

    const VpnProfile *profile = g_hash_table_lookup(vpn->profiles, ctx->path);
    gchar *option = (profile != NULL && profile->uuid != NULL)
                        ? g_strdup_printf("--edit=%s", profile->uuid)
                        : NULL;

    /* Without a UUID the editor just opens at its list of connections. */
    vpn_open_connection_editor(vpn, option, NULL);
    g_free(option);
}

/* A menu can't be destroyed while its own "selection-done" is running, and
 * the chosen item's "activate" only comes after that signal: so it goes
 * from an idle. This also lets go of the reference the menu was created
 * with (see vpn_on_list_button_press()). */
static gboolean
destroy_menu_idle(gpointer data)
{
    gtk_widget_destroy(GTK_WIDGET(data));
    g_object_unref(data);
    return G_SOURCE_REMOVE;
}

static void
on_menu_selection_done(GtkMenuShell *menu, gpointer user_data)
{
    (void) user_data;

    g_idle_add(destroy_menu_idle, menu);
}

static void
add_menu_item(GtkWidget *menu, const gchar *label, GCallback handler, MenuCtx *ctx)
{
    GtkWidget *item = gtk_menu_item_new_with_label(label);

    g_signal_connect(item, "activate", handler, ctx);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

/* Right-click on a VPN row: connect or disconnect it, make it the default,
 * show its details, edit it. */
gboolean
vpn_on_list_button_press(GtkWidget *list_box, GdkEventButton *event, ExtrasMenuVpn *vpn)
{
    if (event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_SECONDARY)
        return GDK_EVENT_PROPAGATE;

    GdkWindow *window = gtk_widget_get_window(list_box);
    if (window == NULL)
        return GDK_EVENT_PROPAGATE;

    /* The row under the pointer, from the pointer's screen position and
     * the list's own: independent of which window the event is reported
     * against, and of how far the list is scrolled. */
    gint origin_x = 0, origin_y = 0;
    GtkAllocation allocation;

    gdk_window_get_origin(window, &origin_x, &origin_y);
    gtk_widget_get_allocation(list_box, &allocation);

    GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(list_box),
                                                   (gint) event->y_root - origin_y - allocation.y);
    if (row == NULL)
        return GDK_EVENT_PROPAGATE;

    const gchar *path = g_object_get_data(G_OBJECT(row), ROW_PATH_KEY);
    const VpnProfile *profile = path != NULL ? g_hash_table_lookup(vpn->profiles, path) : NULL;
    if (profile == NULL)
        return GDK_EVENT_PROPAGATE; /* the hint row and the "Add VPN" row have no menu */

    MenuCtx *ctx = g_new0(MenuCtx, 1);
    ctx->token = vpn->token;
    g_atomic_int_inc(&ctx->token->ref_count);
    ctx->path = g_strdup(path);

    GtkWidget *menu = gtk_menu_new();
    g_object_ref_sink(menu);
    g_object_set_data_full(G_OBJECT(menu), "extras-menu-vpn-menu-ctx", ctx, menu_ctx_free);
    gtk_menu_attach_to_widget(GTK_MENU(menu), list_box, NULL);

    VpnActive *active = vpn_find_active_for_profile(vpn, path);
    gboolean running = active != NULL && active->state != ACTIVE_STATE_DEACTIVATING;

    if (running)
        add_menu_item(menu, "Disconnect", G_CALLBACK(on_menu_disconnect), ctx);
    else if (active == NULL)
        add_menu_item(menu, "Connect", G_CALLBACK(on_menu_connect), ctx);

    if (running || active == NULL)
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    add_menu_item(menu, vpn_profile_is_default(vpn, profile) ? "Clear default" : "Set as default",
                  G_CALLBACK(on_menu_default), ctx);
    add_menu_item(menu, "Details\xE2\x80\xA6", G_CALLBACK(on_menu_details), ctx);
    add_menu_item(menu, "Edit\xE2\x80\xA6", G_CALLBACK(on_menu_edit), ctx);

    /* The dropdown holds a pointer grab that a menu takes over; the first
     * handler gives it back once the menu is gone. */
    g_signal_connect(menu, "selection-done", G_CALLBACK(extras_menu_dropdown_context_menu_done),
                     vpn->plugin);
    g_signal_connect(menu, "selection-done", G_CALLBACK(on_menu_selection_done), NULL);

    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (const GdkEvent *) event);

    return GDK_EVENT_STOP;
}
