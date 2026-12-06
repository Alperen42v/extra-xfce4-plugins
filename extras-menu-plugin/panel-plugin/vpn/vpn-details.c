/*
 * The details dialog of a VPN connection: what its saved settings say, and,
 * while it is connected, its address and network interface, read from
 * NetworkManager while the dialog is open. See vpn-private.h.
 */

#include "vpn/vpn-private.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <sys/socket.h>

/* Name of the network interface that has `address` (the VPN's tunnel
 * address), or NULL. Asked of the kernel's own list instead of
 * NetworkManager's: how NetworkManager describes the devices of a VPN
 * differs between kinds of VPN, while the address is always on the tunnel. */
static gchar *
interface_for_address(const gchar *address)
{
    struct in_addr address4;
    struct in6_addr address6;
    gboolean is4 = inet_pton(AF_INET, address, &address4) == 1;
    gboolean is6 = !is4 && inet_pton(AF_INET6, address, &address6) == 1;
    struct ifaddrs *list = NULL;
    gchar *name = NULL;

    if (!is4 && !is6)
        return NULL;
    if (getifaddrs(&list) != 0)
        return NULL;

    for (const struct ifaddrs *ifa = list; ifa != NULL && name == NULL; ifa = ifa->ifa_next)
    {
        if (ifa->ifa_addr == NULL)
            continue;

        if (is4 && ifa->ifa_addr->sa_family == AF_INET &&
            ((const struct sockaddr_in *) ifa->ifa_addr)->sin_addr.s_addr == address4.s_addr)
            name = g_strdup(ifa->ifa_name);
        else if (is6 && ifa->ifa_addr->sa_family == AF_INET6 &&
                 memcmp(&((const struct sockaddr_in6 *) ifa->ifa_addr)->sin6_addr, &address6,
                        sizeof address6) == 0)
            name = g_strdup(ifa->ifa_name);
    }

    freeifaddrs(list);
    return name;
}

/* A connected VPN's addresses and interface are not part of its saved
 * settings: they are read from NetworkManager while the dialog is open.
 * Two steps: the active connection says which IP4Config/IP6Config
 * objects are its own, then each of those lists its addresses. */
typedef struct
{
    GDBusConnection *bus;
    GCancellable *cancellable;
    GtkWidget *address_label;    /* weak: the dialog may be closed before the answer */
    GtkWidget *interface_label;  /* weak, same */
    guint pending;
    gboolean aborted;            /* cancelled: nothing more to show */
    GPtrArray *addresses4;       /* "10.8.0.2/24" */
    GPtrArray *addresses6;
} DetailsFetch;

static void
details_fetch_free(DetailsFetch *fetch)
{
    if (fetch->address_label != NULL)
        g_object_remove_weak_pointer(G_OBJECT(fetch->address_label), (gpointer *) &fetch->address_label);
    if (fetch->interface_label != NULL)
        g_object_remove_weak_pointer(G_OBJECT(fetch->interface_label),
                                     (gpointer *) &fetch->interface_label);

    g_ptr_array_unref(fetch->addresses4);
    g_ptr_array_unref(fetch->addresses6);
    g_object_unref(fetch->bus);
    g_object_unref(fetch->cancellable);
    g_free(fetch);
}

/* Puts what was found into the dialog's two labels (if it is still there). */
static void
details_fetch_apply(DetailsFetch *fetch)
{
    GString *text = g_string_new(NULL);
    const gchar *first = NULL;

    GPtrArray *lists[] = { fetch->addresses4, fetch->addresses6 };
    for (guint l = 0; l < G_N_ELEMENTS(lists); l++)
    {
        for (guint i = 0; i < lists[l]->len; i++)
        {
            const gchar *address = g_ptr_array_index(lists[l], i);

            if (first == NULL)
                first = address;
            if (text->len > 0)
                g_string_append(text, ", ");
            g_string_append(text, address);
        }
    }

    gchar *interface_name = NULL;
    if (first != NULL)
    {
        gchar *plain = g_strdup(first);
        gchar *slash = strchr(plain, '/');

        if (slash != NULL)
            *slash = '\0';
        interface_name = interface_for_address(plain);
        g_free(plain);
    }

    if (fetch->address_label != NULL)
        gtk_label_set_text(GTK_LABEL(fetch->address_label), text->len > 0 ? text->str : "\xE2\x80\x94");
    if (fetch->interface_label != NULL)
        gtk_label_set_text(GTK_LABEL(fetch->interface_label),
                           interface_name != NULL ? interface_name : "\xE2\x80\x94");

    g_free(interface_name);
    g_string_free(text, TRUE);
}

static void
details_fetch_one_done(DetailsFetch *fetch)
{
    if (--fetch->pending > 0)
        return;

    if (!fetch->aborted)
        details_fetch_apply(fetch);

    details_fetch_free(fetch);
}

static void
on_details_config_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    gpointer *data = user_data; /* { DetailsFetch*, is IPv6 } */
    DetailsFetch *fetch = data[0];
    gboolean is_v6 = GPOINTER_TO_INT(data[1]);
    GError *error = NULL;

    g_free(data);

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
        fetch->aborted = TRUE;

    if (reply != NULL && !fetch->aborted)
    {
        GVariant *props = NULL;
        g_variant_get(reply, "(@a{sv})", &props);

        GVariant *addresses = g_variant_lookup_value(props, "AddressData", G_VARIANT_TYPE("aa{sv}"));
        if (addresses != NULL)
        {
            GVariantIter iter;
            GVariant *entry;

            g_variant_iter_init(&iter, addresses);
            while ((entry = g_variant_iter_next_value(&iter)) != NULL)
            {
                const gchar *address = NULL;
                guint32 prefix = 0;

                if (g_variant_lookup(entry, "address", "&s", &address) && address != NULL)
                {
                    g_variant_lookup(entry, "prefix", "u", &prefix);
                    g_ptr_array_add(is_v6 ? fetch->addresses6 : fetch->addresses4,
                                    g_strdup_printf("%s/%u", address, prefix));
                }
                g_variant_unref(entry);
            }
            g_variant_unref(addresses);
        }
        g_variant_unref(props);
    }

    if (reply != NULL)
        g_variant_unref(reply);
    g_clear_error(&error);

    details_fetch_one_done(fetch);
}

static void
on_details_active_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    DetailsFetch *fetch = user_data;
    GError *error = NULL;

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
        fetch->aborted = TRUE;

    if (reply == NULL || fetch->aborted)
    {
        g_clear_error(&error);
        details_fetch_one_done(fetch); /* pending is still the 1 it started with */
        return;
    }

    GVariant *props = NULL;
    g_variant_get(reply, "(@a{sv})", &props);

    const gchar *ip4 = NULL;
    const gchar *ip6 = NULL;
    g_variant_lookup(props, "Ip4Config", "&o", &ip4);
    g_variant_lookup(props, "Ip6Config", "&o", &ip6);

    /* "/" means there is no such configuration. */
    gboolean have4 = ip4 != NULL && strcmp(ip4, "/") != 0;
    gboolean have6 = ip6 != NULL && strcmp(ip6, "/") != 0;

    if (!have4 && !have6)
    {
        g_variant_unref(props);
        g_variant_unref(reply);
        details_fetch_one_done(fetch);
        return;
    }

    /* The number of answers to wait for, set before the first call. */
    fetch->pending = (have4 ? 1 : 0) + (have6 ? 1 : 0);

    for (guint v6 = 0; v6 < 2; v6++)
    {
        const gchar *config_path = v6 ? ip6 : ip4;

        if (!(v6 ? have6 : have4))
            continue;

        gpointer *data = g_new0(gpointer, 2);
        data[0] = fetch;
        data[1] = GINT_TO_POINTER(v6);

        g_dbus_connection_call(fetch->bus, VPN_NM_BUS, config_path, "org.freedesktop.DBus.Properties",
                               "GetAll",
                               g_variant_new("(s)", v6 ? "org.freedesktop.NetworkManager.IP6Config"
                                                       : "org.freedesktop.NetworkManager.IP4Config"),
                               G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, -1,
                               fetch->cancellable, on_details_config_finished, data);
    }

    g_variant_unref(props);
    g_variant_unref(reply);
}

/* Starts reading the addresses of the running connection `active_path`
 * into the two labels. */
static void
start_details_fetch(ExtrasMenuVpn *vpn, const gchar *active_path, GtkWidget *address_label,
                    GtkWidget *interface_label)
{
    DetailsFetch *fetch = g_new0(DetailsFetch, 1);

    fetch->bus = g_object_ref(vpn->bus);
    fetch->cancellable = g_object_ref(vpn->cancellable);
    fetch->addresses4 = g_ptr_array_new_with_free_func(g_free);
    fetch->addresses6 = g_ptr_array_new_with_free_func(g_free);
    fetch->pending = 1;

    fetch->address_label = address_label;
    g_object_add_weak_pointer(G_OBJECT(address_label), (gpointer *) &fetch->address_label);
    fetch->interface_label = interface_label;
    g_object_add_weak_pointer(G_OBJECT(interface_label), (gpointer *) &fetch->interface_label);

    g_dbus_connection_call(vpn->bus, VPN_NM_BUS, active_path, "org.freedesktop.DBus.Properties",
                           "GetAll", g_variant_new("(s)", VPN_NM_ACTIVE_IFACE),
                           G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, -1, fetch->cancellable,
                           on_details_active_finished, fetch);
}

/* One "Name: value" line of the dialog; returns the value's label so that
 * it can be filled in later. */
static GtkWidget *
add_detail(GtkWidget *grid, gint row, const gchar *name, const gchar *value)
{
    GtkWidget *key = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(key), 0.0);
    gtk_widget_set_valign(key, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(key), "dim-label");

    GtkWidget *text = gtk_label_new(value);
    gtk_label_set_xalign(GTK_LABEL(text), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(text), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(text), 40);
    gtk_label_set_selectable(GTK_LABEL(text), TRUE);

    gtk_grid_attach(GTK_GRID(grid), key, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), text, 1, row, 1, 1);
    return text;
}

void
vpn_show_details(ExtrasMenuVpn *vpn, const gchar *path)
{
    const VpnProfile *profile = g_hash_table_lookup(vpn->profiles, path);
    if (profile == NULL)
        return;

    const VpnActive *active = vpn_find_active_for_profile(vpn, path);

    GtkWidget *dialog = gtk_dialog_new_with_buttons("VPN details", GTK_WINDOW(vpn->plugin->popover),
                                                    GTK_DIALOG_DESTROY_WITH_PARENT, "_Close",
                                                    GTK_RESPONSE_CLOSE, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CLOSE);

    /* Focus on the button, not on the first (selectable) line. */
    GtkWidget *close_button = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_CLOSE);
    if (close_button != NULL)
        gtk_widget_grab_focus(close_button);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid, TRUE, TRUE, 0);

    gint row = 0;

    add_detail(grid, row++, "Name", profile->id);

    gchar *kind = vpn_profile_kind(profile);
    add_detail(grid, row++, "Type", kind);
    g_free(kind);

    if (profile->server != NULL)
        add_detail(grid, row++, "Server", profile->server);

    const gchar *status = active != NULL ? vpn_state_text(active->state) : NULL;
    add_detail(grid, row++, "Status", status != NULL ? status : "Not connected");

    if (profile->timestamp > 0)
    {
        GDateTime *when = g_date_time_new_from_unix_local((gint64) profile->timestamp);

        if (when != NULL)
        {
            gchar *text = g_date_time_format(when, "%x %H:%M");

            add_detail(grid, row++, "Last connected", text != NULL ? text : "");
            g_free(text);
            g_date_time_unref(when);
        }
    }

    add_detail(grid, row++, "Default VPN", vpn_profile_is_default(vpn, profile) ? "Yes" : "No");

    /* Only a connected VPN has an address and an interface; they are
     * read from NetworkManager and filled in when the answer is there. */
    if (active != NULL && active->state == ACTIVE_STATE_ACTIVATED)
    {
        GtkWidget *address_label = add_detail(grid, row++, "IP address", "\xE2\x80\xA6");
        GtkWidget *interface_label = add_detail(grid, row++, "Interface", "\xE2\x80\xA6");

        if (vpn->bus != NULL)
        {
            start_details_fetch(vpn, active->path, address_label, interface_label);
        }
        else
        {
            gtk_label_set_text(GTK_LABEL(address_label), "\xE2\x80\x94");
            gtk_label_set_text(GTK_LABEL(interface_label), "\xE2\x80\x94");
        }
    }

    extras_menu_dropdown_track_dialog(vpn->plugin, dialog);
    g_signal_connect(dialog, "response", G_CALLBACK(extras_menu_dropdown_dialog_response_destroy), NULL);
    gtk_widget_show_all(dialog);
}
