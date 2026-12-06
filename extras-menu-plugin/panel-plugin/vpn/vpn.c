/*
 * The VPN pill (see vpn.h): the glue of the module. Connects to
 * NetworkManager's bus, subscribes to the signals that say a connection
 * changed, wires the pill's widgets to the handlers, and tears it all down
 * again. The real work is in the other files of this folder:
 *
 *   vpn-profiles.c   the saved VPN connections, and the default VPN
 *   vpn-active.c     the running connections
 *   vpn-connect.c    connecting, disconnecting, and why an attempt failed
 *   vpn-ui.c         the pill and the list, kept in step with the state
 *   vpn-subtitle.c   the line under "VPN" and its sideways-scrolling text
 *   vpn-menu.c       the right-click menu of a row
 *   vpn-details.c    the details dialog
 *   vpn-apps.c       the VPN providers' own apps ("Open Proton VPN")
 *
 * What they share is declared in vpn-private.h.
 */

#include "vpn/vpn-private.h"

void
vpn_token_unref(gpointer data)
{
    VpnToken *token = data;

    if (g_atomic_int_dec_and_test(&token->ref_count))
        g_free(token);
}

static void
on_nm_signal(GDBusConnection *connection, const gchar *sender_name, const gchar *object_path,
             const gchar *interface_name, const gchar *signal_name, GVariant *parameters,
             gpointer user_data)
{
    (void) connection;
    (void) sender_name;

    VpnToken *token = user_data;
    ExtrasMenuVpn *vpn = token->vpn;

    if (vpn == NULL)
        return; /* the module was freed while this was on its way */

    if (g_strcmp0(interface_name, "org.freedesktop.DBus.Properties") == 0)
    {
        /* Subscribed for NetworkManager's own properties only; the one
         * that matters is the list of running connections. */
        GVariant *changed = g_variant_get_child_value(parameters, 1);
        GVariant *value = g_variant_lookup_value(changed, "ActiveConnections", NULL);

        if (value != NULL)
        {
            vpn_schedule_active_refresh(vpn);
            g_variant_unref(value);
        }
        g_variant_unref(changed);
    }
    else if (g_strcmp0(interface_name, VPN_NM_ACTIVE_IFACE) == 0)
    {
        guint32 state = 0;
        guint32 reason = 0;

        g_variant_get(parameters, "(uu)", &state, &reason);
        vpn_handle_active_state_changed(vpn, object_path, state, reason);
    }
    else if (g_strcmp0(interface_name, VPN_NM_SETTINGS_IFACE) == 0)
    {
        if (g_strcmp0(signal_name, "ConnectionRemoved") == 0)
        {
            const gchar *removed = NULL;

            g_variant_get(parameters, "(&o)", &removed);
            g_hash_table_remove(vpn->profiles, removed);
            g_hash_table_remove(vpn->not_vpn, removed);
        }
        vpn_schedule_profile_refresh(vpn); /* a new one, or one fewer */
    }
    else if (g_strcmp0(interface_name, VPN_NM_CONN_IFACE) == 0)
    {
        /* A connection was edited (or just used: NetworkManager records
         * the time in it): read that one again. */
        g_hash_table_remove(vpn->profiles, object_path);
        g_hash_table_remove(vpn->not_vpn, object_path);
        vpn_schedule_profile_refresh(vpn);
    }
    else if (g_strcmp0(interface_name, "org.freedesktop.DBus") == 0)
    {
        /* NetworkManager started, stopped or restarted. */
        const gchar *name = NULL;
        const gchar *old_owner = NULL;
        const gchar *new_owner = NULL;

        g_variant_get(parameters, "(&s&s&s)", &name, &old_owner, &new_owner);

        if (new_owner[0] == '\0')
        {
            vpn->nm_available = FALSE;
            g_hash_table_remove_all(vpn->profiles);
            g_hash_table_remove_all(vpn->not_vpn);
            g_hash_table_remove_all(vpn->active);
            vpn->profile_generation++;
            vpn->active_generation++;
            vpn_update_ui(vpn);
        }
        else
        {
            vpn_schedule_profile_refresh(vpn);
            vpn_schedule_active_refresh(vpn);
        }
    }
}

static void
subscribe(ExtrasMenuVpn *vpn, guint slot, const gchar *sender, const gchar *interface_name,
          const gchar *member, const gchar *object_path, const gchar *arg0)
{
    g_atomic_int_inc(&vpn->token->ref_count);

    vpn->subscriptions[slot] = g_dbus_connection_signal_subscribe(
        vpn->bus, sender, interface_name, member, object_path, arg0, G_DBUS_SIGNAL_FLAGS_NONE,
        on_nm_signal, vpn->token, vpn_token_unref);
}

static void
on_toggle_toggled(GtkToggleButton *toggle, ExtrasMenuVpn *vpn)
{
    if (vpn->updating_from_backend)
        return;

    if (!gtk_toggle_button_get_active(toggle))
    {
        vpn_deactivate_all(vpn);
        return;
    }

    const VpnProfile *profile = vpn_pick_default_profile(vpn);

    if (profile != NULL)
    {
        vpn_activate_profile(vpn, profile->path);
        return;
    }

    /* Nothing to connect without asking: no VPN saved, or several and
     * none ever used. Put the switch back and let the user choose. */
    vpn_set_toggle_active(vpn, FALSE);
    vpn_set_list_open(vpn, TRUE);
}

static void
on_expand_clicked(GtkButton *button, ExtrasMenuVpn *vpn)
{
    (void) button;
    vpn_set_list_open(vpn, !vpn->list_open);
}

static void
on_row_activated(GtkListBox *list_box, GtkListBoxRow *row, ExtrasMenuVpn *vpn)
{
    (void) list_box;

    ExtrasMenuVpnApp *app = g_object_get_data(G_OBJECT(row), ROW_APP_KEY);
    if (app != NULL)
    {
        /* "Open <provider>": its app, or a terminal with its help. */
        GError *error = NULL;

        if (extras_menu_vpn_app_launch(app, &error))
        {
            extras_menu_dropdown_close(vpn->plugin);
        }
        else
        {
            gchar *primary = g_strdup_printf("Couldn't open %s", extras_menu_vpn_app_get_name(app));

            extras_menu_dropdown_show_message(vpn->plugin, GTK_MESSAGE_ERROR, primary,
                                              error != NULL ? error->message : NULL);
            g_free(primary);
            g_clear_error(&error);
        }
        return;
    }

    if (g_object_get_data(G_OBJECT(row), ROW_ADD_KEY) != NULL)
    {
        /* "Add VPN...": the editor's dialog for a new VPN connection. */
        vpn_open_connection_editor(vpn, "--create", "--type=vpn");
        return;
    }

    const gchar *path = g_object_get_data(G_OBJECT(row), ROW_PATH_KEY);
    if (path == NULL || vpn->calls_in_flight > 0)
        return;

    VpnActive *active = vpn_find_active_for_profile(vpn, path);

    if (active != NULL)
    {
        /* Connected or connecting: a click switches it off. */
        vpn_deactivate_all(vpn);
    }
    else
    {
        vpn_activate_profile(vpn, path);
    }
}

/* The Wi-Fi or Bluetooth list opened or closed. */
static void
on_other_list_toggled(GObject *revealer, GParamSpec *pspec, ExtrasMenuVpn *vpn)
{
    (void) pspec;

    if (vpn->list_open && gtk_revealer_get_reveal_child(GTK_REVEALER(revealer)))
        vpn_set_list_open(vpn, FALSE);
}

/* The dropdown closed, or the pill was taken out of the menu in the
 * preferences: an open list would have nothing to close it. */
static void
on_close_list(GtkWidget *widget, ExtrasMenuVpn *vpn)
{
    (void) widget;

    if (vpn->list_open)
        vpn_set_list_open(vpn, FALSE);
}

static void
on_bus_ready(GObject *source, GAsyncResult *result, gpointer user_data)
{
    (void) source;

    ExtrasMenuVpn *vpn = user_data;
    GError *error = NULL;

    GDBusConnection *bus = g_bus_get_finish(result, &error);
    if (bus == NULL)
    {
        /* Cancelled (the module is gone: touch nothing), or no system
         * bus, in which case the list stays as it is. */
        g_clear_error(&error);
        return;
    }

    vpn->bus = bus;

    subscribe(vpn, SUB_NM_PROPERTIES, VPN_NM_BUS, "org.freedesktop.DBus.Properties",
              "PropertiesChanged", VPN_NM_PATH, VPN_NM_IFACE);
    subscribe(vpn, SUB_ACTIVE_STATE, VPN_NM_BUS, VPN_NM_ACTIVE_IFACE, "StateChanged", NULL, NULL);
    subscribe(vpn, SUB_NEW_CONNECTION, VPN_NM_BUS, VPN_NM_SETTINGS_IFACE, "NewConnection",
              VPN_NM_SETTINGS_PATH, NULL);
    subscribe(vpn, SUB_REMOVED_CONNECTION, VPN_NM_BUS, VPN_NM_SETTINGS_IFACE, "ConnectionRemoved",
              VPN_NM_SETTINGS_PATH, NULL);
    subscribe(vpn, SUB_CONNECTION_UPDATED, VPN_NM_BUS, VPN_NM_CONN_IFACE, "Updated", NULL, NULL);
    subscribe(vpn, SUB_NAME_OWNER, "org.freedesktop.DBus", "org.freedesktop.DBus",
              "NameOwnerChanged", "/org/freedesktop/DBus", VPN_NM_BUS);

    vpn_fetch_profiles(vpn);
    vpn_fetch_active(vpn);
}

ExtrasMenuVpn *
extras_menu_vpn_new(ExtrasMenuPlugin *plugin)
{
    if (plugin == NULL || plugin->popover == NULL)
        return NULL;

    GtkWidget *content = gtk_bin_get_child(GTK_BIN(plugin->popover));

    ExtrasMenuVpn *vpn = g_new0(ExtrasMenuVpn, 1);
    vpn->plugin = plugin;
    vpn->popover = plugin->popover;
    vpn->network_revealer = plugin->network_revealer;
    vpn->bluetooth_revealer = plugin->bluetooth_revealer;

    if (!extras_menu_popover_get_vpn(content, &vpn->pill, &vpn->toggle, &vpn->label,
                                     &vpn->expand_button, &vpn->chevron, &vpn->icon_stack,
                                     &vpn->spinner, &vpn->revealer, &vpn->list_box) ||
        vpn->pill == NULL || vpn->toggle == NULL || vpn->label == NULL ||
        vpn->expand_button == NULL || vpn->chevron == NULL || vpn->icon_stack == NULL ||
        vpn->spinner == NULL || vpn->revealer == NULL || vpn->list_box == NULL)
    {
        g_free(vpn);
        return NULL;
    }

    vpn->cancellable = g_cancellable_new();
    vpn->token = g_new0(VpnToken, 1);
    vpn->token->vpn = vpn;
    vpn->token->ref_count = 1;

    vpn->profiles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, vpn_profile_free);
    vpn->not_vpn = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    vpn->active = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, vpn_active_free);
    vpn->nm_available = TRUE; /* until NetworkManager says otherwise */
    vpn->default_uuid = vpn_default_load();

    g_signal_connect(vpn->toggle, "toggled", G_CALLBACK(on_toggle_toggled), vpn);
    g_signal_connect(vpn->expand_button, "clicked", G_CALLBACK(on_expand_clicked), vpn);
    g_signal_connect(vpn->list_box, "row-activated", G_CALLBACK(on_row_activated), vpn);

    /* Right-click on a row: its menu. */
    gtk_widget_add_events(vpn->list_box, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(vpn->list_box, "button-press-event", G_CALLBACK(vpn_on_list_button_press), vpn);
    g_signal_connect(vpn->pill, "hide", G_CALLBACK(on_close_list), vpn);
    g_signal_connect(vpn->popover, "hide", G_CALLBACK(on_close_list), vpn);

    if (vpn->network_revealer != NULL)
        g_signal_connect(vpn->network_revealer, "notify::reveal-child",
                         G_CALLBACK(on_other_list_toggled), vpn);
    if (vpn->bluetooth_revealer != NULL)
        g_signal_connect(vpn->bluetooth_revealer, "notify::reveal-child",
                         G_CALLBACK(on_other_list_toggled), vpn);

    vpn_build_subtitle(vpn);
    vpn_update_ui(vpn);

    g_bus_get(G_BUS_TYPE_SYSTEM, vpn->cancellable, on_bus_ready, vpn);
    return vpn;
}

void
extras_menu_vpn_free(ExtrasMenuVpn *vpn)
{
    if (vpn == NULL)
        return;

    /* Every request still out comes back as "cancelled" and only frees
     * its own bookkeeping (see was_cancelled()). */
    g_cancellable_cancel(vpn->cancellable);

    /* Signals already queued for the callback find no module to touch. */
    vpn->token->vpn = NULL;

    for (guint i = 0; i < SUB_COUNT; i++)
    {
        if (vpn->subscriptions[i] != 0 && vpn->bus != NULL)
            g_dbus_connection_signal_unsubscribe(vpn->bus, vpn->subscriptions[i]);
    }

    if (vpn->profile_refresh_source != 0)
        g_source_remove(vpn->profile_refresh_source);
    if (vpn->active_refresh_source != 0)
        g_source_remove(vpn->active_refresh_source);

    if (vpn->marquee_tick_id != 0)
        gtk_widget_remove_tick_callback(vpn->subtitle_scroller, vpn->marquee_tick_id);

    /* The widgets belong to the dropdown and outlive this. */
    if (vpn->subtitle_scroller != NULL)
    {
        g_signal_handlers_disconnect_by_data(vpn->subtitle_scroller, vpn);
        g_signal_handlers_disconnect_by_data(
            gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller)), vpn);
    }
    g_signal_handlers_disconnect_by_data(vpn->toggle, vpn);
    g_signal_handlers_disconnect_by_data(vpn->expand_button, vpn);
    g_signal_handlers_disconnect_by_data(vpn->list_box, vpn);
    g_signal_handlers_disconnect_by_data(vpn->pill, vpn);
    g_signal_handlers_disconnect_by_data(vpn->popover, vpn);
    if (vpn->network_revealer != NULL)
        g_signal_handlers_disconnect_by_data(vpn->network_revealer, vpn);
    if (vpn->bluetooth_revealer != NULL)
        g_signal_handlers_disconnect_by_data(vpn->bluetooth_revealer, vpn);

    g_clear_object(&vpn->bus);
    g_object_unref(vpn->cancellable);
    vpn_token_unref(vpn->token);

    g_hash_table_unref(vpn->profiles);
    g_hash_table_unref(vpn->not_vpn);
    g_hash_table_unref(vpn->active);
    g_free(vpn->list_signature);
    g_free(vpn->default_uuid);
    g_clear_pointer(&vpn->apps, g_ptr_array_unref);
    g_free(vpn->requested_path);
    g_free(vpn);
}
